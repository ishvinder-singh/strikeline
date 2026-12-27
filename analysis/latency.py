"""Measures how fast the market maker reacts, with both programs on this machine. Needs Linux.

  python3 latency.py BUILD_DIR --cpus HOT,FIT,RECORD,WORLD [--runs 5] [--seconds 42] [--set KEY=VALUE]... [--cable]
    --output FILE

With --cable, the programs run in two network namespaces that a virtual cable connects, which needs root. AF_XDP
(--set live.receiver=afxdp) needs that, because the loopback interface never finishes checksums.
All latencies are with order entry over kernel TCP. Uses only the standard library.
"""

import argparse
import contextlib
import json
import platform
import random
import re
import signal
import subprocess
import tempfile
import time
from pathlib import Path

import cable
from journal import Journal
from results import calculate

ROOT = Path(__file__).resolve().parent.parent
MAKER = 1
AFXDP_MODES = ["none, kernel sockets", "copy", "zero-copy", "copy, filter in the kernel"]  # ReceiverKind
MOVE_INTERVAL_US = 2_000
LATEST_SEND = 10_000  # nanoseconds: with a larger p99 of the lateness, a run does not count
PERCENTILES = (50, 90, 99, 99.9, 100)


def write_moves(path, seconds, seed):
    """Moves of 100 to 300 price units, which stay near the start."""
    rng = random.Random(seed)
    start = value = 500_025  # in the middle between two prices of the future
    with path.open("w") as file:
        for i in range(1, seconds * 1_000_000 // MOVE_INTERVAL_US):
            up = rng.random() < 0.5 - (value - start) / 20_000
            value += rng.randrange(100, 301, 50) * (1 if up else -1)
            file.write(f"{i * MOVE_INTERVAL_US}us, {value}\n")


def run(build, directory, options, seed):
    """Returns the journals of both programs."""
    write_moves(directory / "moves.csv", options.seconds, seed)
    hot, fit, record, world = options.cpus.split(",")
    settings = [f"world.moves_file={directory / 'moves.csv'}", f"world.duration={options.seconds}s",
                f"world.seed={seed}", f"live.cpu_hot={hot}", f"live.cpu_fit={fit}", f"live.cpu_record={record}",
                f"live.cpu_world={world}", *options.set]  # fmt: skip
    processes = {}
    for program in ("world", "maker"):
        own = [
            *settings,
            f"live.journal={directory / program}.slj",
            *(cable.settings(program) if options.cable else []),
        ]
        words = [
            *(cable.inside(program) if options.cable else []),
            str(build / f"apps/sl_{program}"),
            str(ROOT / "scenarios/latency.ini"),
        ]
        words += [word for setting in own for word in ("--set", setting)]
        processes[program] = subprocess.Popen(words, stdout=subprocess.DEVNULL)
        time.sleep(0.2)
    try:
        time.sleep(options.seconds - 1)
        processes["maker"].send_signal(signal.SIGTERM)
        for program, process in processes.items():
            if process.wait(timeout=10) != 0:
                raise SystemExit(f"sl_{program} has failed")
    finally:
        for process in processes.values():
            process.kill()
    return [Journal((directory / f"{program}.slj").read_bytes()) for program in processes]


def measure(world, maker):
    """All durations in nanoseconds."""
    sent, handled, lateness, moves = {}, {}, [], []
    losses = {}
    for record in world:
        fields = record.fields
        if record.name == "PacketTiming":
            sent[fields["seq"]] = fields["sending"]
            lateness.append(fields["sending"] - fields["due"])
        elif record.name == "RequestHandled" and fields["participant"] == MAKER:
            handled[fields["seq"]] = record.time
        elif record.name == "FutureMove":
            moves.append(record.time)
        elif record.name == "Losses":
            losses["world"] = fields
    # "outside" is the part of the round trip that the market maker does not see: both kernels and the network.
    samples = {name: [] for name in ("priced", "first_sent", "reaction", "round_trip", "outside")}
    reactions = []  # when the exchange sent the packet
    messages = 0
    for record in maker:
        fields = record.fields
        if record.name == "ReactionTiming":
            reactions.append(sent[fields["packet"]])
            samples["priced"].append(fields["priced"])
            samples["first_sent"].append(fields["first_sent"])
            samples["reaction"].append(fields["last_sent"])
            samples["round_trip"].append(handled[fields["last_request"]] - sent[fields["packet"]])
            samples["outside"].append(samples["round_trip"][-1] - fields["last_sent"])
            messages += fields["messages"]
        elif record.name == "Losses":
            losses["maker"] = fields
        elif record.name == "FeedReceived":
            afxdp_mode = AFXDP_MODES[fields["receiver"]]
    exchange = calculate(world)
    result = {name: percentiles(values) for name, values in samples.items()}
    result["time_to_safe"] = {"50": exchange["median_episode"], "99": exchange["p99_episode"],
                              "100": exchange["longest_episode"]}  # fmt: skip
    return result | {
        "lateness": percentiles(lateness),
        "reactions": len(samples["reaction"]),
        "protective_messages": messages,
        "unprotected_moves": without_reaction(moves, reactions),
        "losses": losses,
        "afxdp_mode": afxdp_mode,
    }, samples


def without_reaction(moves, reactions):
    """How many moves between the first reaction and the last one had none.

    Each move sends one packet. A move while the market maker has no quotes counts too, although nothing loses money.
    """
    if not reactions:
        return len(moves)
    return sum(reactions[0] < time <= reactions[-1] for time in moves) + 1 - len(reactions)


def percentiles(values):
    """The smallest value that at least this share does not exceed."""
    values = sorted(values)
    return {f"{p:g}": values[max(0, -int(-len(values) * p // 100) - 1)] for p in PERCENTILES} if values else {}


def read(path):
    try:
        return Path(path).read_text().strip()
    except OSError:
        return "unknown"


def context(build, options):
    """What a result depends on besides the program."""
    cache = read(build / "CMakeCache.txt")

    def cached(name):
        found = re.search(rf"^{name}:\w+=(.*)$", cache, re.MULTILINE)
        return found[1] if found else "unknown"

    compiler = subprocess.run([cached("CMAKE_CXX_COMPILER"), "--version"], capture_output=True, text=True, check=True)
    cpu = re.search(r"^(?:model name|Model name)\s*:\s*(.*)$", read("/proc/cpuinfo"), re.MULTILINE)
    hot = options.cpus.split(",")[0]
    flags = [cached(f"CMAKE_{name}") for name in ("BUILD_TYPE", "CXX_FLAGS", "CXX_FLAGS_RELEASE")]
    if cached("CMAKE_INTERPROCEDURAL_OPTIMIZATION") == "ON":
        flags.append("-flto")
    return {
        "machine": platform.machine(),
        "compiler": compiler.stdout.splitlines()[0],
        "flags": " ".join(flags),
        "sanitizer": cached("SL_SANITIZE") or "none",
        "cpu": cpu[1] if cpu else "unknown",
        "kernel": platform.release(),
        "network_card": "none, virtual cable (veth)" if options.cable else "none, loopback interface",
        "isolated_cpus": read("/sys/devices/system/cpu/isolated") or "none",
        "frequency_governor": read(f"/sys/devices/system/cpu/cpu{hot}/cpufreq/scaling_governor"),
        "hyper_threading": read("/sys/devices/system/cpu/smt/active"),
        "cpus": options.cpus,
        "order_entry": "kernel TCP",
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("build", type=Path)
    parser.add_argument("--cpus", required=True)
    parser.add_argument("--runs", type=int, default=5)
    parser.add_argument("--seconds", type=int, default=42)
    parser.add_argument("--set", action="append", default=[])
    parser.add_argument("--cable", action="store_true")
    parser.add_argument("--output", type=Path, required=True)
    options = parser.parse_args()

    with cable.Cable() if options.cable else contextlib.nullcontext() as network:
        if network:
            network.finish_checksums()
        summary = measure_runs(options)
    options.output.parent.mkdir(parents=True, exist_ok=True)
    options.output.write_text(json.dumps(summary, indent=2) + "\n")
    print(json.dumps(summary["all_runs"], indent=2))


def measure_runs(options):
    runs, together = [], {}  # together: only of the runs that are valid
    for seed in range(1, options.runs + 1):
        with tempfile.TemporaryDirectory() as directory:
            world, maker = run(options.build, Path(directory), options, seed)
        result, samples = measure(world, maker)
        afxdp_mode = result.pop("afxdp_mode")
        result["valid"] = result["lateness"]["99"] <= LATEST_SEND
        runs.append(result)
        if result["valid"]:
            for name, values in samples.items():
                together.setdefault(name, []).extend(values)
        print(f"run {seed}: valid {result['valid']}, lateness p99 {result['lateness']['99']} ns,",
              f"reaction {result['reaction']}, round trip {result['round_trip']},",
              f"unprotected {result['unprotected_moves']}")  # fmt: skip
    origin = {"commit": world.commit, "config": maker.config, "afxdp_mode": afxdp_mode}
    return {
        "context": origin | context(options.build, options),
        "all_runs": {name: percentiles(values) for name, values in together.items()},
        "protective_messages": sum(result["protective_messages"] for result in runs if result["valid"]),
        "runs": runs,
    }


if __name__ == "__main__":
    main()
