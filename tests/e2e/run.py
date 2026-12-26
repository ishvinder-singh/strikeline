"""Runs the exchange and the market maker as two processes, in network namespaces that a virtual cable connects.
Then sl_verify compares what they have written.

  python3 tests/e2e/run.py BUILD_DIR [--output DIR] [--soak SECONDS] [--tests NAME...]

Needs Linux and root. Without --tests, all tests run, and "soak" only with --soak.
"""

import argparse
import collections
import json
import resource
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
# The processor of each thread. The one of the fit path is often idle, so everything else may use it too.
FIT_CPU, HOT_CPU, RECORD_CPU, WORLD_CPU = 0, 1, 2, 3
CPUS = [f"live.cpu_fit={FIT_CPU}", f"live.cpu_hot={HOT_CPU}", f"live.cpu_record={RECORD_CPU}",
        f"live.cpu_world={WORLD_CPU}"]  # fmt: skip
PAUSE = 1  # seconds without a world, when it starts again
STATE_ENTRY = 72  # bytes in the exchange's state file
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
        # On a busy machine, acknowledgements can be late. Then the usual buffer fills up, and the market maker begins a
        # new connection. That is right, but here it would happen by chance.
        self.limit_send_buffer(4 << 20)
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

    def delay(self, milliseconds):
        """In each direction, for all packets."""
        for name in ("sl_world", "sl_maker"):
            command(f"tc -n {name} qdisc add dev cable root netem delay {milliseconds}ms")

    def cut(self, seconds):
        """Nothing gets through, and neither side is told."""
        for name in ("sl_world", "sl_maker"):
            command(f"tc -n {name} qdisc add dev cable root netem loss 100%")
        time.sleep(seconds)
        for name in ("sl_world", "sl_maker"):
            command(f"tc -n {name} qdisc del dev cable root")

    def limit_send_buffer(self, size):
        """That of the market maker's connections."""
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
        self.files = {"world": [], "maker": [], "wire-log": [], "fit-log": []}

    def __enter__(self):
        return self

    def __exit__(self, *_):
        for process in self.processes:
            process.kill()
            process.wait()

    def _start(self, program, settings, prepare=None):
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
            process = subprocess.Popen(words, stdout=output, stderr=subprocess.STDOUT, preexec_fn=prepare)
        self.processes.append(process)
        return process

    def start_world(self, seconds, *settings, prepare=None):
        state = f"live.state_file={self.directory / 'state'}"
        return self._start("world", [f"world.duration={seconds}s", state, *settings], prepare)

    def start_maker(self):
        number = len(self.files["maker"]) + 1
        logs = [self.directory / f"maker{number}.slw", self.directory / f"fit{number}.slw"]
        self.files["wire-log"].append(logs[0])
        self.files["fit-log"].append(logs[1])
        return self._start("maker", [f"live.wire_log={logs[0]}", f"live.fit_log={logs[1]}"])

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


def check_activity(found, needed=("trades", "hedges", "mass_quotes", "audits", "replayed_messages", "accepted_fits",
                                 "own_orders", "replayed_surfaces")):  # fmt: skip
    for name in needed:
        check(found[name] > 0, f"no {name}")
    check(found["killed_processes"] == 0, "a process has not ended in order")
    check(found["packets_dropped"] == 0, "the hot path or the fit path was too slow for the feed")
    # A few are possible when a busy machine stops the hot thread for longer than orders need to settle. A doubtful one
    # counts once for its three expiries, so this allows 10%.
    check(found["doubtful_fits"] * 30 <= found["fits"], "the fit path often learns of own orders too late")


def fills_of(records):
    """What the exchange has told the market maker, by number."""
    fills = [r.fields for r in records if r.name == "ResponseReceived" and r.fields["message_type"] == FILL]
    numbers = [fill["seq"] for fill in fills]
    check(numbers == sorted(set(numbers)), "a fill came twice or in the wrong order")
    return {fill["seq"]: fill for fill in fills}


def status_of(process, key):
    """What the kernel says about the program that "ip netns exec" has become."""
    status = Path(f"/proc/{process.pid}/status").read_text()
    return next(line for line in status.splitlines() if line.startswith(key + ":")).split()[1]


def processors_of(process):
    """Those that each of its threads may use."""
    threads = Path(f"/proc/{process.pid}/task").glob("*/status")
    lines = [line for thread in threads for line in thread.read_text().splitlines()]
    return sorted(line.split()[1] for line in lines if line.startswith("Cpus_allowed_list:"))


def kernel_loopback(run, network):
    # Neither program needs to know what concerns only the other one.
    world = run.start_world(32, "maker.max_position=1", "maker.quote_size=1", "world.snipers=3")
    maker = run.start_maker()
    time.sleep(30)
    # The numbers of a process are those of its main thread, which is the hot one.
    check(status_of(maker, "Cpus_allowed_list") == str(HOT_CPU), "the hot thread is not bound to its processor")
    check(processors_of(maker) == sorted(map(str, (FIT_CPU, HOT_CPU, RECORD_CPU))), "a thread is not bound to its own")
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
    _, records = run.journals("world")
    start = next(record.time for record in records if record.name == "EpochStarted")
    logon = next(record.time for record in records if record.name == "ConnectionChange")
    print(f"    logon after {(logon - start) / 1e6:.0f} ms")
    check(logon - start < 300e6, "the market maker does not try to connect every 100 ms")
    # The first world has ended in order, so the second one continues its numbers.
    # Fills may come again.
    [records] = run.journals("maker")
    numbers = [r.fields["seq"] for r in records if r.name == "ResponseReceived" and r.fields["message_type"] != FILL]
    check(numbers == sorted(set(numbers)), "the exchange has used the number of a message twice")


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
    silent = {record.fields["channel"] for record in records if record.name == "SilenceStarted"}
    check(silent == {1, 2}, "the hot path or the fit path has not noticed that its feed was silent")


def world_crash(run, network):
    """The new exchange still knows the fills of the old one. The journal of the first world has no end, so sl_verify
    cannot compare the fills."""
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
    check(len(fills_of(records)) > 0, "it has not traded")


def restart_both(run, network):
    """The new market maker learns its positions from the new exchange, which has them from its state file."""
    run.settings = BUSY
    for _ in range(2):
        world = run.start_world(20)
        maker = run.start_maker()
        time.sleep(3)
        stop(maker)
        stop(world)
    # 3 s may be too short for a hedge.
    check_activity(run.verify(), needed=("trades", "mass_quotes", "replayed_messages", "own_orders"))
    first, second = map(fills_of, run.journals("maker"))
    check(len(first) > 0, "the first market maker has not traded")
    check(first.items() <= second.items(), "the second one has not heard of all fills")


def full_disk(run, network):
    """There is no room for the fifth fill in the state file, so nobody may hear of it. The rest of the file must be of
    use to all later processes, although it ends within an entry."""
    run.settings = BUSY
    room = 6 * STATE_ENTRY + 60  # epoch, session and four fills

    def limit():
        resource.setrlimit(resource.RLIMIT_FSIZE, (room, room))
        # Then a write beyond the limit fails, as on a full disk, and no signal ends the program.
        signal.signal(signal.SIGXFSZ, signal.SIG_IGN)

    world = run.start_world(20, "live.journal=", prepare=limit)
    maker = run.start_maker()
    check(world.wait(timeout=15) == 2, "the first world has not reported the failure")
    check((run.directory / "state").stat().st_size == room, "the state file has no partial entry")
    time.sleep(PAUSE)
    for _ in range(2):
        world = run.start_world(20)
        time.sleep(3)
        stop(world)
        time.sleep(PAUSE)
    stop(maker)
    world = run.start_world(20)
    maker = run.start_maker()
    time.sleep(2)
    stop(maker)
    stop(world)
    first, second = run.journals("maker")
    offline = [r.time for r in first if r.name == "MakerStateChange" and r.fields["state"] == OFFLINE][1]
    check(len(fills_of(r for r in first if r.time <= offline)) == 4, "a fill was sent that is not in the file")
    check(len(fills_of(first)) > 4, "it has not traded with the later worlds")
    check(fills_of(first).items() <= fills_of(second).items(), "the exchange has lost fills")


def world_forgets(run, network):
    """Without a state file, a new exchange numbers its fills and packets from 1. The market maker would take them for
    old ones, so it must not trade there, whether it has fills or not."""
    run.settings = BUSY
    for flow in (["world.taker_rate=0", "world.snipers=0"], []):
        world = run.start_world(20, "live.state_file=", *flow)
        maker = run.start_maker()
        time.sleep(3)
        stop(world)
        world = run.start_world(20, "live.state_file=")
        check(maker.wait(timeout=5) == 1, "the kill switch has not acted")
        stop(world)
        records = run.journals("maker")[-1]
        check(any(record.name == "QuoteSent" for record in records), "it has not quoted")
        check((len(fills_of(records)) > 0) == (not flow), "the first world had the wrong traders")


def network_outage(run, network):
    """The kernel repeats the start of a connection after 1, 2, 4 and 8 s. The market maker must be faster."""
    outage = 11
    world = run.start_world(30)
    maker = run.start_maker()
    time.sleep(2)
    network.cut(outage)
    time.sleep(3)
    stop(maker)
    stop(world)
    [records] = run.journals("maker")
    states = [(record.time, record.fields["state"]) for record in records if record.name == "MakerStateChange"]
    offline = next(time for time, state in states[1:] if state == OFFLINE)
    back = next((time for time, state in states if time > offline and state == QUOTING), None)
    check(back is not None, "it does not quote again")
    away = (back - offline) / 1e9
    print(f"    offline for {away:.2f} s")
    # It takes 3 s to notice that the exchange is silent. An attempt to connect may wait for 1 s.
    check(outage - 4 < away < outage - 3 + 1.5, "it came back too late")
    run.verify()


def slow_network(run, network):
    """An answer takes longer than the time between two attempts to connect. It also takes longer than the market maker
    waits at its end. So it does not trade here, because it might miss the last fills."""
    network.delay(60)
    world = run.start_world(10, "world.taker_rate=0", "world.snipers=0")
    maker = run.start_maker()
    time.sleep(6)
    stop(maker)
    stop(world)
    found = run.verify()
    check(found["logons"] == 1, f"{found['logons']} logons")
    check(found["mass_quotes"] > 0, "it has not quoted")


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
    # The orders of a message whose answer was lost may have been in the last fit.
    check(found["doubtful_fits"] > 0, "the fit path does not hear of lost answers")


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


def latency_measurement(run, network):
    """analysis/latency.py works. Its numbers mean nothing here."""
    result = run.directory / "latency.json"
    script = [sys.executable, str(ROOT / "analysis/latency.py"), str(run.build)]
    options = ["--cpus", f"{HOT_CPU},{FIT_CPU},{RECORD_CPU},{WORLD_CPU}", "--runs", "1", "--seconds", "5"]
    subprocess.run([*script, *options, "--output", str(result)], check=True, stdout=subprocess.DEVNULL)
    [measured] = json.loads(result.read_text())["runs"]
    print(f"    {measured['reactions']} reactions, {measured['unprotected_moves']} moves without one")
    check(measured["reactions"] > 1000, "too few reactions")
    check(set(measured["losses"]) == {"world", "maker"}, "a journal has no end")


def soak(run, network):
    network.lose_packets()
    run.settings = BUSY
    world = run.start_world(run.soak + 2)
    maker = run.start_maker()
    time.sleep(min(60, run.soak / 2))
    # All memory that a program has asked for. The part in use grows without a leak, for example with each fill.
    before = {process.pid: int(status_of(process, "VmData")) for process in (world, maker)}
    time.sleep(max(run.soak - 60, run.soak / 2))
    for process in (world, maker):
        grown = int(status_of(process, "VmData")) - before[process.pid]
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
        restart_both,
        full_disk,
        world_forgets,
        network_outage,
        slow_network,
        tiny_send_buffer,
        clean_shutdown,
        hot_thread_syscalls,
        latency_measurement,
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
