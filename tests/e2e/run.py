"""Runs the exchange and the market maker as two processes, in network namespaces that a virtual cable connects.
Then sl_verify compares what they have written.

  python3 tests/e2e/run.py BUILD_DIR [--output DIR] [--soak SECONDS] [--tests NAME...]

Needs Linux and root. Without --tests, all tests run, and "soak" only with --soak.
"""

import argparse
import collections
import json
import signal
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(ROOT / "analysis"))
from journal import Journal  # noqa: E402

# MakerState
QUOTING = 6
OFFLINE = 1
# MessageType
DELETE_ALL_QUOTES = 4
FILL = 72
WORLD_ADDRESS = "10.77.0.1"
MAKER_ADDRESS = "10.77.0.2"
# The processor of each thread. Needs four, one of them for everything else.
HOT_CPU = 1
CPUS = [f"live.cpu_hot={HOT_CPU}", "live.cpu_record=2", "live.cpu_world=3"]
PAUSE = 1  # seconds without a world, when it starts again
# 500 moves per second, so that 5% loss on each line hits some packets twice.
BUSY = ["world.move_rate=500", "exchange.throttle_limit=10000"]


def command(line):
    subprocess.run(line.split(), check=True)


class Network:
    """Two network namespaces, "sl_world" and "sl_maker". The packets of the feed may get lost between them."""

    def __enter__(self):
        self.__exit__()
        for name in ("sl_world", "sl_maker"):
            command(f"ip netns add {name}")
        command("ip link add cable netns sl_world type veth peer name cable netns sl_maker")
        for name, address in (("sl_world", WORLD_ADDRESS), ("sl_maker", MAKER_ADDRESS)):
            command(f"ip -n {name} addr add {address}/24 dev cable")
            command(f"ip -n {name} link set cable up")
            command(f"ip -n {name} link set lo up")
        return self

    def __exit__(self, *_):
        for name in ("sl_world", "sl_maker"):
            subprocess.run(["ip", "netns", "del", name], stderr=subprocess.DEVNULL, check=False)

    def lose_packets(self):
        """Only UDP: the kernel would repeat lost TCP segments, which takes 200 ms."""
        tc = "tc -n sl_world"
        command(f"{tc} qdisc add dev cable root handle 1: prio bands 4")
        command(f"{tc} qdisc add dev cable parent 1:4 handle 40: netem delay 200us reorder 99% loss 5% duplicate 0.5%")
        command(f"{tc} filter add dev cable parent 1: protocol ip u32 match ip protocol 17 0xff flowid 1:4")


    def limit_send_buffer(self, size):
        words = f"ip netns exec sl_maker sysctl -qw net.ipv4.tcp_wmem=4096\t{size}\t{size}"
        subprocess.run(words.split(" "), check=True)


class Run:
    """The files and processes of one test."""

    def __init__(self, build, directory, settings=()):
        self.build = Path(build).resolve()
        self.directory = directory
        self.directory.mkdir(parents=True)
        self.settings = settings
        self.processes = []
        self.files = {"world": [], "maker": [], "wire-log": []}

    def __enter__(self):
        return self

    def __exit__(self, *_):
        for process in self.processes:
            process.kill()
            process.wait()

    def _start(self, program, settings):
        number = len(self.files[program]) + 1
        journal = self.directory / f"{program}{number}.slj"
        self.files[program].append(journal)
        arguments = [f"live.interface={WORLD_ADDRESS if program == 'world' else MAKER_ADDRESS}"]
        arguments += [f"live.order_address={WORLD_ADDRESS}", f"live.journal={journal}", *CPUS]
        arguments += [*self.settings, *settings]
        words = ["ip", "netns", "exec", f"sl_{program}", str(self.build / f"apps/sl_{program}")]
        words += [str(ROOT / "scenarios/live.ini")]
        words += [word for argument in arguments for word in ("--set", argument)]
        with (self.directory / f"{program}{number}.txt").open("w") as output:
            process = subprocess.Popen(words, stdout=output, stderr=subprocess.STDOUT)
        self.processes.append(process)
        return process

    def start_world(self, seconds):
        return self._start(
            "world", [f"world.duration={seconds}s", f"live.state_file={self.directory / 'state'}"]
        )

    def start_maker(self):
        wire_log = self.directory / f"maker{len(self.files['maker']) + 1}.slw"
        self.files["wire-log"].append(wire_log)
        return self._start("maker", [f"live.wire_log={wire_log}"])

    def journals(self, program):
        return [list(Journal(path.read_bytes())) for path in self.files[program]]

    def verify(self):
        words = [str(self.build / "apps/sl_verify")]
        for name, files in self.files.items():
            words += [f"--{name}", *map(str, files)]
        result = subprocess.run(words, capture_output=True, text=True, check=False)
        if result.returncode == 2:
            raise AssertionError(result.stderr)
        found = json.loads(result.stdout)
        print("   ", ", ".join(f"{name} {value}" for name, value in found.items() if name != "errors"))
        assert found["errors"] == [], "\n".join(found["errors"])
        return found


def stop(process):
    """The way to end a program in order."""
    process.send_signal(signal.SIGTERM)
    assert process.wait(timeout=5) == 0, f"exit status {process.returncode}"


def check(condition, what):
    if not condition:
        raise AssertionError(what)


def check_activity(found):
    for name in ("trades", "hedges", "mass_quotes", "audits", "replayed_messages"):
        check(found[name] > 0, f"no {name}")
    check(found["killed_processes"] == 0, "a process has not ended in order")


def status_of(process, key):
    """What the kernel says about the program that "ip netns exec" has become."""
    status = Path(f"/proc/{process.pid}/status").read_text()
    return next(line for line in status.splitlines() if line.startswith(key + ":")).split()[1]


def kernel_loopback(run, network):
    world = run.start_world(32)
    maker = run.start_maker()
    time.sleep(30)
    # The numbers of a process are those of its main thread, which is the hot one.
    check(status_of(maker, "Cpus_allowed_list") == str(HOT_CPU), "the hot thread is not bound to its processor")
    stop(maker)
    stop(world)
    check_activity(run.verify())


def packet_loss(run, network):
    """Also e2e.replay_is_exact: sl_verify gives the maker's input to a new one, which must send the same bytes."""
    network.lose_packets()
    run.settings = BUSY
    world = run.start_world(32)
    maker = run.start_maker()
    time.sleep(30)
    stop(maker)
    stop(world)
    found = run.verify()
    check_activity(found)
    check(found["only_on_line_b"] > 0, "line A has lost nothing")
    check(found["gaps_closed_by_snapshot"] > 0, "no packet was lost on both lines")


def resting_quotes(records):
    """The quotes of the market maker after these records of the exchange."""
    quotes = {}
    for record in records:
        fields = record.fields
        all_deleted = record.name == "RequestHandled" and (
            fields["message_type"] == DELETE_ALL_QUOTES and fields["reject_reason"] == 0
        )
        if all_deleted or record.name in ("ConnectionChange", "ProtectionActed", "EpochStarted"):
            quotes.clear()
        elif record.name == "QuoteChange":
            quotes[fields["instrument"], fields["side"]] = fields["open_qty"]
    return sum(qty > 0 for qty in quotes.values())


def maker_kill(run, network):
    run.settings = BUSY
    world = run.start_world(20)
    maker = run.start_maker()
    time.sleep(3)
    maker.kill()
    maker.wait()
    time.sleep(1)
    maker = run.start_maker()
    time.sleep(4)
    stop(maker)
    stop(world)
    found = run.verify()
    check(found["killed_processes"] == 1, "the first market maker has ended in order")
    check(found["logons"] == 2, f"{found['logons']} logons")

    [records] = run.journals("world")
    closed = [i for i, record in enumerate(records) if record.name == "ConnectionChange"][1]
    check(resting_quotes(records[:closed]) > 0, "it had no quotes when it was killed")
    first, second = run.journals("maker")
    fills = [record for record in second if record.name == "ResponseReceived" and record.fields["message_type"] == FILL]
    check(len(fills) > 0, "the second market maker has heard of no fill")
    states = [record.fields["state"] for record in second if record.name == "MakerStateChange"]
    check(QUOTING in states, "the second market maker does not quote")


def world_restart(run, network):
    run.settings = BUSY
    world = run.start_world(20)
    maker = run.start_maker()
    time.sleep(3)
    stop(world)
    time.sleep(PAUSE)
    world = run.start_world(20)
    time.sleep(5)
    stop(maker)
    stop(world)
    found = run.verify()
    check(found["epochs"] == 2 and found["logons"] == 2, "the market maker has not come back")
    check_return(run)


def check_return(run):
    """The market maker went offline as soon as the world ended, and quoted again within 5 s after its return."""
    [records] = run.journals("maker")
    states = [(record.time, record.fields["state"]) for record in records if record.name == "MakerStateChange"]
    offline = next(time for time, state in states[1:] if state == OFFLINE)
    back = next((time for time, state in states if time > offline and state == QUOTING), None)
    check(back is not None, "it does not quote again")
    away = (back - offline) / 1e9
    print(f"    offline for {away:.2f} s")
    check(PAUSE - 0.2 < away < PAUSE + 5, "it noticed the end or the return of the world too late")


def world_crash(run, network):
    """The market maker knows fills that the exchange has forgotten, unless they were in the file before it sent them.
    The journal of the first world has no end, so sl_verify cannot compare the fills."""
    run.settings = BUSY
    world = run.start_world(20)
    maker = run.start_maker()
    time.sleep(3)
    world.kill()
    world.wait()
    time.sleep(PAUSE)
    world = run.start_world(20)
    time.sleep(3)
    stop(maker)
    stop(world)
    check_return(run)
    [records] = run.journals("maker")
    fills = [r.fields["seq"] for r in records if r.name == "ResponseReceived" and r.fields["message_type"] == FILL]
    check(len(fills) > 0 and fills == sorted(set(fills)), "a fill came twice or in the wrong order")


def tiny_send_buffer(run, network):
    """All quotes together do not fit into the kernel's buffer, so it takes only a part of some message. The exchange
    could not read the next one, so the market maker must begin a new connection each time."""
    network.limit_send_buffer(4608)
    run.settings = BUSY
    world = run.start_world(20)
    maker = run.start_maker()
    time.sleep(5)
    stop(maker)
    stop(world)
    found = run.verify()
    check(found["logons"] > 1, "the kernel has taken every message")
    check(found["trades"] > 0, "it has not traded")


def clean_shutdown(run, network):
    world = run.start_world(10)
    maker = run.start_maker()
    time.sleep(3)
    stop(maker)
    stop(world)
    found = run.verify()
    check(found["killed_processes"] == 0, "a journal has no end")
    [records] = run.journals("maker")
    killed_at = next(record.time for record in records if record.name == "KillSwitch")
    last = [record for record in records if record.time >= killed_at]
    deletions = {
        record.fields["seq"]
        for record in last
        if record.name == "RequestSent" and record.fields["message_type"] == DELETE_ALL_QUOTES
    }
    answers = {record.fields["request_seq"] for record in last if record.name == "ResponseReceived"}
    check(deletions & answers, "it has not waited for the confirmation of the deletion")
    [records] = run.journals("world")
    closed = [i for i, record in enumerate(records) if record.name == "ConnectionChange"][1]
    check(resting_quotes(records[:closed]) == 0, "quotes were left when the market maker went")


def hot_thread_syscalls(run, network):
    """While it is connected, the hot path's thread only receives and sends. A clock that needs no system call does not
    show up."""
    world = run.start_world(10)
    maker = run.start_maker()
    time.sleep(1)
    counts = run.directory / "strace.txt"
    # Without "-f", it follows only the thread with this number, which is the main one.
    tracer = subprocess.Popen(["strace", "-c", "-o", str(counts), "-p", str(maker.pid)], stderr=subprocess.DEVNULL)
    time.sleep(4)
    tracer.send_signal(signal.SIGINT)
    tracer.wait(timeout=5)
    maker.kill()
    stop(world)
    calls = {}
    for line in counts.read_text().splitlines():
        words = line.split()
        if len(words) >= 5 and words[3].isdigit() and words[-1] != "total":
            calls[words[-1]] = int(words[3])
    print("   ", ", ".join(f"{name} {count}" for name, count in calls.items()))
    allowed = {"recvmsg", "recvfrom", "sendto", "clock_gettime"}
    check(set(calls) <= allowed, f"other system calls: {set(calls) - allowed}")
    check(calls.get("sendto", 0) > 0, "it has sent nothing")


def soak(run, network):
    network.lose_packets()
    run.settings = BUSY
    world = run.start_world(run.soak + 2)
    maker = run.start_maker()
    time.sleep(min(60, run.soak / 2))
    before = {process.pid: int(status_of(process, "VmRSS")) for process in (world, maker)}
    time.sleep(max(run.soak - 60, run.soak / 2))
    for process in (world, maker):
        grown = int(status_of(process, "VmRSS")) - before[process.pid]
        print(f"    memory: {before[process.pid]} KiB, grown by {grown} KiB")
        check(grown < 1024, "the memory grows")
    stop(maker)
    stop(world)
    check_activity(run.verify())


TESTS = {
    test.__name__: test
    for test in (
        kernel_loopback,
        packet_loss,
        maker_kill,
        world_restart,
        world_crash,
        tiny_send_buffer,
        clean_shutdown,
        hot_thread_syscalls,
        soak,
    )
}


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("build")
    parser.add_argument("--output", type=Path, help="keeps the files there")
    parser.add_argument("--soak", type=int, default=0, metavar="SECONDS")
    parser.add_argument("--tests", nargs="+", choices=TESTS)
    options = parser.parse_args()
    names = options.tests or [name for name in TESTS if name != "soak" or options.soak]
    results = collections.Counter()
    with tempfile.TemporaryDirectory() as temporary:
        for name in names:
            directory = (options.output or Path(temporary)) / name
            print(f"e2e.{name}", flush=True)
            with Network() as network, Run(options.build, directory) as run:
                run.soak = options.soak
                try:
                    TESTS[name](run, network)
                    results["ok"] += 1
                    print("    ok", flush=True)
                except (AssertionError, subprocess.TimeoutExpired) as error:
                    results["failed"] += 1
                    print(f"    FAILED: {error}", flush=True)
                    for file in sorted(directory.glob("*.txt")):
                        print(f"    {file.name}: {file.read_text().strip()}")
    print(", ".join(f"{count} {result}" for result, count in results.items()))
    sys.exit(results["failed"] > 0)


if __name__ == "__main__":
    main()
