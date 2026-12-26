"""Runs the exchange and the market maker as two processes, in network namespaces that a virtual cable connects.
Then sl_verify compares what they have written.

  python3 tests/e2e/run.py BUILD_DIR [--output DIR] [--soak SECONDS] [--tests NAME...]

Needs Linux and root. Without --tests, all tests run, but the two that soak only with --soak.
"""

import argparse
import collections
import contextlib
import json
import os
import resource
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(ROOT / "analysis"))
import cable  # noqa: E402
from cable import command  # noqa: E402
from journal import Journal, feed_packets  # noqa: E402

# MakerState
QUOTING = 6
OFFLINE = 1
# MessageType
DELETE_ALL_QUOTES = 4
FILL = 72
WORLD_ADDRESS, MAKER_ADDRESS = cable.ADDRESSES["world"], cable.ADDRESSES["maker"]
# The processor of each thread. The one of the fit path is often idle, so everything else may use it too.
FIT_CPU, HOT_CPU, RECORD_CPU, WORLD_CPU = 0, 1, 2, 3
CPUS = [f"live.cpu_fit={FIT_CPU}", f"live.cpu_hot={HOT_CPU}", f"live.cpu_record={RECORD_CPU}",
        f"live.cpu_world={WORLD_CPU}"]  # fmt: skip
FEED_GROUP, FEED_PORT = "239.255.0.1", 21000  # line A of the future, see scenarios/live.ini
PAUSE = 1  # seconds without a world, when it starts again
STATE_ENTRY = 72  # bytes in the exchange's state file
# 500 moves per second, so that 5% loss on each line hits some packets twice.
BUSY = ["world.move_rate=500", "exchange.throttle_limit=10000"]


class Network(cable.Cable):
    """What can go wrong between the two programs."""

    def __enter__(self):
        super().__enter__()
        # On a busy machine, acknowledgements can be late. Then the usual buffer fills up, and the market maker begins a
        # new connection. That is right, but here it would happen by chance.
        self.limit_send_buffer(4 << 20)
        return self

    def use_queue(self, queue):
        """The market maker's end of the cable gets two receive queues, and all packets arrive at this one."""
        command("ip netns exec sl_maker ethtool -L cable rx 2")
        command("ip netns exec sl_world ethtool -L cable tx 2")
        every_cpu = f"{(1 << os.cpu_count()) - 1:x}"
        for i in range(2):
            file = f"/sys/class/net/cable/queues/tx-{i}/xps_cpus"
            words = f"echo {every_cpu if i == queue else 0} > {file}"
            subprocess.run(["ip", "netns", "exec", "sl_world", "sh", "-c", words], check=True)

    def move_address(self, *words):
        """Takes the market maker's address from the cable and adds it again like this."""
        command(f"ip -n sl_maker addr del {MAKER_ADDRESS}/24 dev cable")
        command(f"ip -n sl_maker addr add {MAKER_ADDRESS}/24 {' '.join(words)}")

    def filter_is_attached(self):
        words = "ip -n sl_maker link show cable"
        return "prog/xdp" in subprocess.run(words.split(), check=True, capture_output=True, text=True).stdout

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


@contextlib.contextmanager
def namespace(name):
    """Sockets that are made here belong to this network namespace."""
    with open("/proc/self/ns/net") as own, open(f"/run/netns/{name}") as other:
        os.setns(other.fileno(), os.CLONE_NEWNET)
        try:
            yield
        finally:
            os.setns(own.fileno(), os.CLONE_NEWNET)


class Run:
    """The files and processes of one test."""

    def __init__(self, build, directory):
        self.build = Path(build).resolve()
        self.directory = directory
        self.directory.mkdir(parents=True)
        self.settings = []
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
        arguments = [*cable.settings(program), f"live.journal={journal}", *CPUS, *self.settings, *settings]
        words = [*cable.inside(program), str(self.build / f"apps/sl_{program}")]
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

    def output(self, program):
        """What its last process has printed up to now."""
        return (self.directory / f"{program}{len(self.files[program])}.txt").read_text()

    def wait_until(self, program, happened, what):
        """Until the last journal of a program shows it. The journal may still grow."""
        path = self.files[program][-1]

        def shows():
            try:
                return happened(list(Journal(path.read_bytes())))
            except (FileNotFoundError, struct.error):  # it has not begun
                return False

        wait_until(shows, what)

    def wait_for_quotes(self):
        self.wait_until("maker", quotes, "the market maker does not quote")

    def wait_for_trade(self):
        self.wait_until("maker", trades, "the market maker does not trade")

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


def wait_until(happened, otherwise):
    limit = time.monotonic() + 15
    while not happened():
        check(time.monotonic() < limit, otherwise)
        time.sleep(0.1)


def since_last_connection(records):
    """The records of the market maker since it was offline, beginning with its first quotes."""
    states = [(i, record.fields["state"]) for i, record in enumerate(records) if record.name == "MakerStateChange"]
    offline = max((i for i, state in states if state == OFFLINE), default=0)
    begin = next((i for i, state in states if i > offline and state == QUOTING), len(records))
    return records[begin:]


def quotes(records):
    return len(since_last_connection(records)) > 0


def trades(records):
    return any(is_fill(record) for record in since_last_connection(records))


def is_silent(records):
    """Whether a feed has been silent since then."""
    return any(record.name == "SilenceStarted" for record in since_last_connection(records))


def is_fill(record):
    return record.name == "ResponseReceived" and record.fields["message_type"] == FILL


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
    fills = [record.fields for record in records if is_fill(record)]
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
    run.settings += BUSY
    world = run.start_world(32)
    maker = run.start_maker()
    time.sleep(30)
    stop(maker)
    stop(world)
    found = run.verify()
    check_activity(found)
    check(found["only_on_line_b"] > 0, "line A has lost nothing")
    check(found["gaps_closed_by_snapshot"] > 0, "no packet was lost on both lines")
    return found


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


def connection_changes(records):
    """Their places."""
    return [i for i, record in enumerate(records) if record.name == "ConnectionChange"]


def maker_kill(run, network):
    run.settings += BUSY
    world = run.start_world(20)
    maker = run.start_maker()
    run.wait_for_trade()
    maker.kill()
    maker.wait()
    run.wait_until("world", lambda records: len(connection_changes(records)) == 2, "the exchange has not noticed")
    maker = run.start_maker()
    run.wait_for_trade()
    stop(maker)
    stop(world)
    found = run.verify()
    check(found["killed_processes"] == 1, "the first market maker has ended in order")
    check(found["logons"] == 2, f"{found['logons']} logons")

    [records] = run.journals("world")
    closed = connection_changes(records)[1]
    check(resting_quotes(records[:closed]) > 0, "it had no quotes when it was killed")
    first, second = run.journals("maker")
    check(fills_of(first).items() <= fills_of(second).items(), "the second market maker has not heard of all fills")


def world_restart(run, network):
    run.settings += BUSY
    world = run.start_world(20)
    maker = run.start_maker()
    run.wait_for_trade()
    stop(world)
    time.sleep(PAUSE)
    world = run.start_world(20)
    run.wait_for_trade()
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
    run.settings += BUSY
    world = run.start_world(20)
    maker = run.start_maker()
    run.wait_for_trade()
    world.kill()
    world.wait()
    time.sleep(PAUSE)
    world = run.start_world(20)
    run.wait_for_trade()
    stop(maker)
    stop(world)
    check_return(run)
    [records] = run.journals("maker")
    check(len(fills_of(records)) > 0, "it has not traded")


def restart_both(run, network):
    """The new market maker learns its positions from the new exchange, which has them from its state file."""
    run.settings += BUSY
    for _ in range(2):
        world = run.start_world(20)
        maker = run.start_maker()
        run.wait_for_trade()
        stop(maker)
        stop(world)
    # The first trades may need no hedge.
    check_activity(run.verify(), needed=("trades", "mass_quotes", "replayed_messages", "own_orders"))
    first, second = map(fills_of, run.journals("maker"))
    check(len(first) > 0, "the first market maker has not traded")
    check(first.items() <= second.items(), "the second one has not heard of all fills")


def full_disk(run, network):
    """There is no room for the fifth fill in the state file, so nobody may hear of it. The rest of the file must be of
    use to all later processes, although it ends within an entry."""
    run.settings += BUSY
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
        run.wait_for_trade()
        stop(world)
        time.sleep(PAUSE)
    stop(maker)
    world = run.start_world(20)
    maker = run.start_maker()
    run.wait_for_quotes()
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
    run.settings += BUSY
    for flow in (["world.taker_rate=0", "world.snipers=0"], []):
        world = run.start_world(20, "live.state_file=", *flow)
        maker = run.start_maker()
        if flow:
            run.wait_for_quotes()
        else:
            run.wait_for_trade()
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
    run.wait_for_quotes()
    network.cut(outage)
    run.wait_for_quotes()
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
    time.sleep(6)  # it must not connect again in this time
    stop(maker)
    stop(world)
    found = run.verify()
    check(found["logons"] == 1, f"{found['logons']} logons")
    check(found["mass_quotes"] > 0, "it has not quoted")


def tiny_send_buffer(run, network):
    """After two moves in a row, the kernel's buffer still holds quotes for the first one, so it takes only a part of some
    message. The exchange could not read the next one, so the market maker must begin a new connection each time."""
    network.limit_send_buffer(4608)
    network.delay(1)
    run.settings += ["world.move_rate=20", "exchange.throttle_limit=10000"]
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
    run.wait_for_quotes()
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
    closed = connection_changes(records)[1]
    check(resting_quotes(records[:closed]) == 0, "quotes were left when the market maker went")


def hot_thread_syscalls(run, network):
    """While it is connected, the hot path's thread only receives and sends. A clock that needs no system call does not
    show up."""
    world = run.start_world(10)
    maker = run.start_maker()
    run.wait_for_quotes()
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
    return calls


def latency_measurement(run, network, *more):
    """analysis/latency.py works. Its numbers mean nothing here."""
    result = run.directory / "latency.json"
    script = [sys.executable, str(ROOT / "analysis/latency.py"), str(run.build)]
    options = ["--cpus", f"{HOT_CPU},{FIT_CPU},{RECORD_CPU},{WORLD_CPU}", "--runs", "1", "--seconds", "5", *more]
    subprocess.run([*script, *options, "--output", str(result)], check=True, stdout=subprocess.DEVNULL)
    summary = json.loads(result.read_text())
    [measured] = summary["runs"]
    print(f"    {measured['reactions']} reactions, {measured['unprotected_moves']} moves without one")
    check(measured["reactions"] > 1000, "too few reactions")
    check(set(measured["losses"]) == {"world", "maker"}, "a journal has no end")
    return summary["context"]


def use_afxdp(run, network):
    network.finish_checksums()
    run.settings += ["live.receiver=afxdp"]


def wait_for_receiver(run, maker):
    """Until the market maker has its receiver, or has given up."""
    limit = time.monotonic() + 5
    while "the future's feed comes through AF_XDP" not in run.output("maker"):
        check(maker.poll() is None, "it did not start")
        check(time.monotonic() < limit, "it takes too long to start")
        time.sleep(0.01)


def afxdp_loopback(run, network):
    """Packet loss with AF_XDP. sl_verify also compares the packets that the filter has seen with those that the hot
    path has logged."""
    use_afxdp(run, network)
    found = packet_loss(run, network)
    check(found["bypassed"] > 0, "no packet has bypassed the kernel's network stack")
    feed = feed_received(run)
    check(feed["receiver"] == 1, "a virtual cable needs the copy mode")
    check(feed["rejected"] == 0, "it has rejected packets of the feed")


# A packet that Linux sent to line A of the future.
FRAME = bytes.fromhex(
    "01005e7f0001ae4e1dfb8bc80800450000276d824000011111f60a4d0001efff00019c4052080013ca1e737472696b656c696e6521"
)


def receiver_of(port, address):
    """A socket for the packets of the feed that go to this port. It has room for 100,000 of them."""
    result = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    result.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    so_rcvbufforce = 33
    result.setsockopt(socket.SOL_SOCKET, so_rcvbufforce, 64 << 20)
    member = socket.inet_aton(FEED_GROUP) + socket.inet_aton(address)
    result.setsockopt(socket.IPPROTO_IP, socket.IP_ADD_MEMBERSHIP, member)
    result.bind((FEED_GROUP, port))
    return result


def waiting(receiver):
    """The packets that wait in a socket."""
    receiver.setblocking(False)
    packets = []
    with contextlib.suppress(BlockingIOError):
        while True:
            packets.append(receiver.recv(4000))
    return packets


def feed_received(run):
    """What the last market maker says about its receiver."""
    [feed] = [record.fields for record in run.journals("maker")[-1] if record.name == "FeedReceived"]
    print("   ", ", ".join(f"{name} {value}" for name, value in feed.items()))
    return feed


def afxdp_passes_other_traffic(run, network):
    use_afxdp(run, network)
    world = run.start_world(20)
    maker = run.start_maker()
    wait_for_receiver(run, maker)
    udp = (socket.AF_INET, socket.SOCK_DGRAM)
    with namespace("sl_maker"):
        group = receiver_of(FEED_PORT, MAKER_ADDRESS)
        single, other = socket.socket(*udp), socket.socket(*udp)
        single.bind((MAKER_ADDRESS, FEED_PORT))
        other.bind((MAKER_ADDRESS, FEED_PORT + 100))
        server = socket.create_server((MAKER_ADDRESS, FEED_PORT + 100))
    for each in (group, single, other, server):
        each.settimeout(2)
    # Another network on the same cable.
    for program in cable.ADDRESSES:
        command(f"ip -n sl_{program} link add link cable name other_network type vlan id 5")
        command(f"ip -n sl_{program} link set other_network up")
    command("ip netns exec sl_world ethtool -K cable txvlan off")
    with namespace("sl_maker"):
        tagged = socket.socket(socket.AF_PACKET, socket.SOCK_RAW, socket.htons(0x0800))
        tagged.bind(("other_network", 0x0800))
        tagged.settimeout(2)
    with namespace("sl_world"):
        sender = socket.socket(*udp)
        sender.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_IF, socket.inet_aton(WORLD_ADDRESS))
        sender.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_LOOP, 0)  # so they are not among the copies below
        raw = socket.socket(socket.AF_PACKET, socket.SOCK_RAW)
        raw.bind(("cable", 0))
        client = socket.create_connection((MAKER_ADDRESS, FEED_PORT + 100), timeout=2)
        # Copies of what the exchange sends from now on. They wait in the sockets until the end.
        copies = [receiver_of(FEED_PORT + i, WORLD_ADDRESS) for i in range(3)]
        command(f"ping -q -c 3 -i 0.2 -W 1 {MAKER_ADDRESS}")
    # The number of members of each group, the group with its lowest byte first. One is the socket "group".
    groups = Path(f"/proc/{maker.pid}/net/igmp").read_text().split()
    check(groups[groups.index("0100FFEF") + 1] == "5", "not three sockets for the options and one for the future")
    connection, _ = server.accept()
    client.sendall(b"tcp")
    check(connection.recv(100) == b"tcp", "TCP does not get through")
    sender.sendto(b"another port", (MAKER_ADDRESS, FEED_PORT + 100))
    check(other.recv(100) == b"another port", "another port does not get through")
    sender.sendto(b"another address", (MAKER_ADDRESS, FEED_PORT))
    check(single.recv(100) == b"another address", "another address does not get through")

    # Until now, no packet of the feed should have reached the kernel's network stack. Then come two for the same port
    # that are not for the filter: one in fragments and one with IP options.
    fragments = b"f" * 3000
    sender.sendto(fragments, (FEED_GROUP, FEED_PORT))
    check(group.recv(4000) == fragments, "the kernel has got a packet of the feed, or no fragments")
    # The place of the port in packets without options holds the same number here: an option of type 0x52 and length 8.
    options = b"\x01\x01" + FEED_PORT.to_bytes(2, "big") + bytes(8)
    sender.setsockopt(socket.IPPROTO_IP, socket.IP_OPTIONS, options)
    sender.sendto(b"options", (FEED_GROUP, FEED_PORT))
    check(group.recv(100) == b"options", "the kernel has got a packet of the feed, or none with options")

    with namespace("sl_world"):
        other_network = socket.socket(socket.AF_PACKET, socket.SOCK_RAW)
        other_network.bind(("other_network", 0))
    other_network.send(FRAME)
    check(tagged.recv(4000)[: len(FRAME)] == FRAME, "the kernel has not got the packet of another network")

    # As many would end the program at its start.
    damaged = 60
    for _ in range(damaged):
        raw.send(FRAME[:-1] + b"?")
    time.sleep(1)
    sent = {(stream, packet) for stream, receiver in enumerate(copies) for packet in waiting(receiver)}
    time.sleep(0.1)
    stop(maker)
    stop(world)
    run.verify()
    feed = feed_received(run)
    check(feed["rejected"] == damaged, f"it has rejected {feed['rejected']} of {damaged} damaged packets")
    missing = sent - set(feed_packets((run.directory / "maker1.slw").read_bytes()))
    check(len(sent) > 1000 and not missing, f"{len(missing)} of {len(sent)} packets are missing")


def afxdp_kill_leaves_no_program(run, network):
    use_afxdp(run, network)
    world = run.start_world(20)
    maker = run.start_maker()
    wait_for_receiver(run, maker)
    check(network.filter_is_attached(), "there was no filter while the market maker ran")
    maker.kill()
    maker.wait()
    wait_until(lambda: not network.filter_is_attached(), "the filter is still there")
    stop(world)


def afxdp_restart(run, network):
    """Ten times without a pause. Every second time, the next market maker starts before the last one ends, so it finds
    the network interface busy."""
    use_afxdp(run, network)
    world = run.start_world(60)
    maker = run.start_maker()
    wait_for_receiver(run, maker)
    for i in range(10):
        overlaps = i % 2 == 1
        if not overlaps:
            maker.kill()
        following = run.start_maker()
        if overlaps:
            time.sleep(0.5)
            check("AF_XDP" not in run.output("maker"), "two market makers have the same queue")
            maker.kill()
        wait_for_receiver(run, following)
        maker = following
    second = run.start_maker()
    check(second.wait(timeout=5) == 2, "a second market maker has started")
    check("Device or resource busy" in run.output("maker"), "it does not say why")
    stop(maker)
    stop(world)


def afxdp_checks_queues(run, network):
    use_afxdp(run, network)
    network.use_queue(0)
    maker = run.start_maker()
    check(maker.wait(timeout=5) == 2, "it has started without a feed")
    check("no packet of the feed has arrived" in run.output("maker"), "it does not say why")
    world = run.start_world(20)
    maker = run.start_maker()
    wait_for_receiver(run, maker)
    run.wait_for_quotes()
    stop(maker)
    stop(world)

    # The address may have a label, which is not the name of the interface.
    network.move_address("dev", "cable", "label", "cable:1")
    network.use_queue(1)
    world = run.start_world(20)
    maker = run.start_maker()
    check(maker.wait(timeout=5) == 2, "it has started with a feed on the wrong queue")
    reason = "queue 1 of cable receives packets of the feed"
    check(reason in run.output("maker"), "it does not say why")
    # Without "ip netns exec", /sys still shows the interfaces of another namespace.
    words = [str(run.build / "apps/sl_maker"), str(ROOT / "scenarios/live.ini")]
    words += [word for setting in [*cable.settings("maker"), *run.settings] for word in ("--set", setting)]
    with namespace("sl_maker"):
        entered = subprocess.run(words, cwd=run.directory, capture_output=True, text=True, check=False, timeout=5)
    check(reason in entered.stderr, f"it does not say why: {entered.stderr}")
    stop(world)


def afxdp_notices_a_moved_feed(run, network):
    """The network card begins to use another queue while the market maker runs. sl_verify must say that packets are
    missing."""
    use_afxdp(run, network)
    network.use_queue(0)
    world = run.start_world(20)
    maker = run.start_maker()
    wait_for_receiver(run, maker)
    run.wait_for_quotes()
    network.use_queue(1)
    run.wait_until("maker", is_silent, "it still gets the feed")
    stop(maker)
    stop(world)
    try:
        run.verify()
    except AssertionError as error:
        check("feed: " in str(error), f"it has found something else: {error}")
    else:
        raise AssertionError("sl_verify has found nothing")


def afxdp_without_driver(run, network):
    """The driver of this interface knows no XDP, so the kernel itself runs the filter."""
    use_afxdp(run, network)
    command("ip -n sl_maker link add link cable name over_cable type macvlan")
    command("ip -n sl_maker link set over_cable up")
    network.move_address("dev", "over_cable")
    network.lose_packets()
    run.settings += BUSY
    world = run.start_world(20)
    maker = run.start_maker()
    run.wait_for_trade()
    stop(maker)
    stop(world)
    found = run.verify()
    check(found["trades"] > 0 and found["bypassed"] > 0, "it has not traded with AF_XDP")
    check(feed_received(run)["receiver"] == 3, "the journal does not say where the filter ran")


def afxdp_refuses_zerocopy(run, network):
    """A virtual cable cannot do that."""
    use_afxdp(run, network)
    run.settings += ["live.bind_mode=zerocopy"]
    check(run.start_maker().wait(timeout=5) == 2, "it has started")
    check("in mode zerocopy: Operation not supported" in run.output("maker"), "it does not say why")


def afxdp_names_transmit_offload(run, network):
    run.settings += [*BUSY, "live.receiver=afxdp"]
    world = run.start_world(20)
    maker = run.start_maker()
    check(maker.wait(timeout=5) == 2, "it goes on without a feed")
    check("transmit offload" in run.output("maker"), "it does not say why")
    stop(world)


def afxdp_syscalls(run, network):
    """The hot path's thread gets the feed without any system call."""
    use_afxdp(run, network)
    check("recvmsg" not in hot_thread_syscalls(run, network), "it has read from a UDP socket")


def afxdp_overflow(run, network):
    """The market maker stands still for so long that the kernel runs out of room for the feed. Each packet must still
    be counted, which sl_verify checks: as received, as dropped or, at the end, as unread."""
    use_afxdp(run, network)
    run.settings += BUSY
    world = run.start_world(20)
    maker = run.start_maker()
    run.wait_for_trade()
    for seconds in (4, 1):
        maker.send_signal(signal.SIGSTOP)
        time.sleep(seconds)
        # The second time, it ends with a full ring.
        if seconds == 1:
            maker.send_signal(signal.SIGTERM)
        maker.send_signal(signal.SIGCONT)
        time.sleep(1)
    check(maker.wait(timeout=5) == 0, f"exit status {maker.returncode}")
    stop(world)
    run.verify()
    feed = feed_received(run)
    check(feed["dropped"] > 0, "there was always room")
    check(feed["unread"] > 0, "it has read everything")


def afxdp_latency_measurement(run, network):
    context = latency_measurement(run, network, "--cable", "--set", "live.receiver=afxdp")
    check(context["afxdp_mode"] == "copy", "the result has the wrong mode")
    check("virtual" in context["network_card"], "the result has the wrong network card")


def afxdp_soak(run, network):
    use_afxdp(run, network)
    soak(run, network)


def soak(run, network):
    network.lose_packets()
    run.settings += BUSY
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
        afxdp_loopback,
        afxdp_passes_other_traffic,
        afxdp_kill_leaves_no_program,
        afxdp_restart,
        afxdp_checks_queues,
        afxdp_notices_a_moved_feed,
        afxdp_without_driver,
        afxdp_refuses_zerocopy,
        afxdp_names_transmit_offload,
        afxdp_syscalls,
        afxdp_overflow,
        afxdp_latency_measurement,
        soak,
        afxdp_soak,
    )
}


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("build")
    parser.add_argument("--output", type=Path, help="keeps the files there")
    parser.add_argument("--soak", type=int, default=0, metavar="SECONDS")
    parser.add_argument("--tests", nargs="+", choices=TESTS)
    options = parser.parse_args()
    names = options.tests or [name for name in TESTS if "soak" not in name or options.soak]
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
                except (AssertionError, TimeoutError, subprocess.TimeoutExpired) as error:
                    results["failed"] += 1
                    print(f"    FAILED: {error}", flush=True)
                    for file in sorted(directory.glob("*.txt")):
                        print(f"    {file.name}: {file.read_text().strip()}")
    print(", ".join(f"{count} {result}" for result, count in results.items()))
    sys.exit(results["failed"] > 0)


if __name__ == "__main__":
    main()
