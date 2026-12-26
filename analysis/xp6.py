"""Experiment 6: does the simulator predict the live programs, if it is told how long they need?

  uv run xp6.py

Runs scenarios/latency.ini in the simulator with the same moves as the live measurements in results/latency.json and
results/latency_before.json, and compares the time to safe: from a move of the price until no quote loses money any more.
The costs of the simulator come from the medians of the same measurements.

Expected before the first run:
  a. The medians differ by less than 10%. That mostly shows that the simulator adds up the parts correctly, because the
     parts are measured medians themselves.
  b. The p99 of the simulator is at least 20% lower. It has no operating system that interrupts a program, and each kind
     of work always takes the same time.
  c. The longest time of the simulator is less than half of the live one.

Writes results/xp6.csv and results/xp6.md.
"""

import configparser
import json
import tempfile
from pathlib import Path

import numpy as np
from experiment import RESULTS, ROOT, build, in_parallel, simulate, write_csv
from latency import write_moves

SECONDS = 42
VERSIONS = {"before the optimisations": "latency_before", "now": "latency"}
PERCENTILES = {"median_episode": "50", "p99_episode": "99", "longest_episode": "100"}
JITTER = 1_000  # nanoseconds, the mean of the random part of each delay
# The median of the sum of two such parts.
MEDIAN_OF_TWO = 1.678 * JITTER


def costs(live):
    """In nanoseconds. The simulator sends the first message after cost_event, cost_reprice and one cost_message."""
    median = {name: values["50"] for name, values in live["all_runs"].items()}
    messages = live["protective_messages"] / sum(run["reactions"] for run in live["runs"])
    message = (median["reaction"] - median["first_sent"]) / (messages - 1)
    event = 1_000  # as in the other experiments. Only the sum with cost_reprice matters here.
    # Nobody has measured the two ways one by one.
    delay = (median["outside"] - MEDIAN_OF_TWO) / 2
    found = {"sim.cost_event": event, "sim.cost_reprice": median["first_sent"] - event - message,
             "sim.cost_message": message, "sim.delay_line_a": delay, "sim.delay_line_b": delay + 2_000,
             "sim.delay_tcp": delay, "sim.delay_jitter": JITTER,
             # A live request counts from the moment at which the exchange reads it.
             "exchange.exchange_cost": 0}  # fmt: skip
    return {name: f"{round(value)}ns" for name, value in found.items()}


def scenario():
    """scenarios/latency.ini without the section that only the live programs know."""
    config = configparser.ConfigParser()
    config.read(ROOT / "scenarios/latency.ini")
    return {f"{name}.{key}": value for name in ("world", "exchange", "maker") for key, value in config[name].items()}


def run(settings, seed):
    with tempfile.TemporaryDirectory() as directory:
        moves = Path(directory) / "moves.csv"
        write_moves(moves, SECONDS, seed)
        settings = scenario() | settings | {"world.moves_file": moves, "world.duration": f"{SECONDS}s"}
        return simulate(settings, (seed, seed))[0]


def main():
    build()
    rows, lines, details = [], [], []
    for version, name in VERSIONS.items():
        live = json.loads((RESULTS / f"{name}.json").read_text())
        settings = costs(live)
        seeds = range(1, len(live["runs"]) + 1)
        simulated = in_parallel(lambda seed, settings=settings: run(settings, seed), seeds)
        details.append(
            f"- {version}: " + ", ".join(f"`{key.split('.')[1]}` {value}" for key, value in settings.items())
        )
        for metric, percentile in PERCENTILES.items():
            found = [result[metric] / 1000 for result in simulated]
            measured = [result["time_to_safe"][percentile] / 1000 for result in live["runs"]]
            rows += [
                {"version": version, "percentile": percentile, "seed": seed, "sim_us": a, "live_us": b}
                for seed, a, b in zip(seeds, found, measured, strict=True)
            ]
            difference = np.median(found) / np.median(measured) - 1
            cells = [
                f"{np.median(values):,.1f} ({min(values):,.1f} to {max(values):,.1f})" for values in (found, measured)
            ]
            label = {"50": "p50", "99": "p99", "100": "longest"}[percentile]
            lines.append(f"| {version} | {label} | {cells[0]} | {cells[1]} | {difference:+.0%} |")
    write_csv("xp6.csv", rows)
    text = [
        "Time to safe in µs: from a move of the price until no quote loses money any more. The median of 5 runs of 42 s with",
        "the same moves, and in brackets the lowest and the highest run. Live: order entry over kernel TCP.",
        "",
        "| Version | | Simulator | Live | Difference |",
        "|---|---|---:|---:|---:|",
        *lines,
        "",
        "Settings of the simulator, from the medians of the live measurements:",
        "",
        *details,
    ]
    (RESULTS / "xp6.md").write_text("\n".join(text) + "\n")


if __name__ == "__main__":
    main()
