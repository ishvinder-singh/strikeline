"""Experiment 3: what does it bring to receive the market data around the kernel's network stack?

  python3 xp3.py BUILD_DIR --cpus HOT,FIT,RECORD,WORLD [--runs 5] [--seconds 42]

Compares the kernel's sockets, the same with busy polling, and AF_XDP, on a quiet machine and on one where a program
copies memory on each processor that shares no core with one in --cpus. Both programs run on this machine, in network
namespaces that a virtual cable connects. So AF_XDP copies each packet: without a copy, it needs a network card. Orders
always go over the kernel's TCP. Needs Linux and root. Uses only the standard library.

Expected before the first run: AF_XDP makes the way of the market data shorter, but the way of the orders takes most of
what remains.

In a first try, the load also ran on the other halves of the cores in --cpus. The world then sent too late, and none of
the runs with load counted.

Writes results/xp3.json, everything that analysis/latency.py measures, and results/xp3.md, the round trips.
"""

import argparse
import json
import os
import subprocess
import sys
from pathlib import Path

import latency
from cable import Cable

RESULTS = Path(__file__).resolve().parent.parent / "results"
RECEIVERS = {
    "kernel": [],
    "kernel, busy polling": ["live.busy_poll=50us"],
    "AF_XDP with a copy": ["live.receiver=afxdp"],
}
COPY_MEMORY = "a, b = bytearray(1 << 26), bytearray(1 << 26)\nwhile True: a[:] = b"


def on_the_same_core(cpu):
    """The processors of its core, itself included. The kernel writes them as "0-1" or "0,8"."""
    text = Path(f"/sys/devices/system/cpu/cpu{cpu}/topology/thread_siblings_list").read_text()
    ranges = [[int(end) for end in part.split("-")] for part in text.split(",")]
    return {cpu for ends in ranges for cpu in range(ends[0], ends[-1] + 1)}


def start_load(cpus):
    others = os.sched_getaffinity(0).difference(*(on_the_same_core(cpu) for cpu in cpus.split(",")))
    print(f"load on the processors {sorted(others)}")
    return [subprocess.Popen(["taskset", "-c", str(cpu), sys.executable, "-c", COPY_MEMORY]) for cpu in sorted(others)]


def table(results):
    lines = ["| Machine | Receiver | Time | p50 | p90 | p99 | p99.9 | Maximum | Runs that count |",
             "|---|---|---|---|---|---|---|---|---|"]  # fmt: skip
    for (machine, receiver), summary in results.items():
        valid = sum(run["valid"] for run in summary["runs"])
        for name, title in (("round_trip", "round trip"), ("outside", "outside the market maker")):
            times = summary["all_runs"].get(name, {})
            values = " | ".join(f"{times[p] / 1000:.1f}" if times else "" for p in ("50", "90", "99", "99.9", "100"))
            lines.append(f"| {machine} | {receiver} | {title} | {values} | {valid} of {len(summary['runs'])} |")
    return "\n".join(lines)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("build", type=Path)
    parser.add_argument("--cpus", required=True)
    parser.add_argument("--runs", type=int, default=5)
    parser.add_argument("--seconds", type=int, default=42)
    parser.add_argument("--output", type=Path, default=RESULTS)
    options = parser.parse_args()

    results = {}
    for machine in ("quiet", "busy"):
        load = start_load(options.cpus) if machine == "busy" else []
        try:
            for receiver, settings in RECEIVERS.items():
                print(f"{machine}, {receiver}")
                with Cable() as network:
                    network.finish_checksums()
                    network.allow_busy_polling()
                    options.set, options.cable = settings, True
                    results[machine, receiver] = latency.measure_runs(options)
        finally:
            for process in load:
                process.kill()
    options.output.mkdir(parents=True, exist_ok=True)
    raw = [{"machine": machine, "receiver": receiver, **summary} for (machine, receiver), summary in results.items()]
    (options.output / "xp3.json").write_text(json.dumps(raw, indent=2) + "\n")
    origin = raw[0]["context"]
    heading = (
        f"# Experiment 3\n\nAll times in microseconds, with order entry over kernel TCP. Commit {origin['commit']}, "
    )
    heading += f"{origin['cpu']}, Linux {origin['kernel']}, {options.runs} runs of {options.seconds} s each.\n\n"
    (options.output / "xp3.md").write_text(heading + table(results) + "\n")


if __name__ == "__main__":
    main()
