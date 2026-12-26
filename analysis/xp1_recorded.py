"""Experiment 1 again, with the price moves of a real stock instead of random ones.

  python3 moves_from_itch.py FILE SYMBOL DIRECTORY
  uv run xp1_recorded.py DIRECTORY NAME [DURATION]   by default 60s

DIRECTORY has one file of moves for each seed: 1.csv, 2.csv and so on. Only the two policies that were the best in most
markets run. Writes results/NAME.csv, the raw results, and results/NAME.md, what they show.

xp1_recorded is SPY on Nasdaq on 30 December 2019, a calm day. Expected before the first run, and both wrong:
  a. With 15 or 25 messages per second, the same policy wins as with random moves: reserve_delete if the sniper may send
     500, and worst_first if it may send 20.
  b. Real moves come in groups, so the messages run out more often. With 50 messages per second and 500 for the sniper,
     where the two policies are equal with random moves, reserve_delete wins.

xp1_recorded_turbulent is SPY on Nasdaq BX on 2 March 2020, with --widest 6. Expected when I knew how often and how far
the price moves, but before any run:
  c. With 15 or 25 messages per second, the same policy wins as with random moves, but by less.
  d. With 50 or 200 messages per second, the two policies are equal to within 1%.
"""

import itertools
import sys
from pathlib import Path

import numpy as np
from experiment import RESULTS, build, captured_edge, in_parallel, interval, simulate, write_csv
from xp1 import DEFERRALS, KEPT, LATENCIES, LIMITS, SNIPER_LIMITS, describe

POLICIES = ["worst_first", "reserve_delete"]
KEYS = ["exchange.throttle_limit", "world.sniper_limit", "world.sniper_latency", "exchange.deferral", "maker.policy"]
SECOND = 10**9
CLOSE = 10**7  # nanoseconds


def run_cell(key, files, duration):
    settings = dict(zip(KEYS, key, strict=True)) | {"world.duration": duration}
    names = {name.split(".")[1]: value for name, value in zip(KEYS, key, strict=True)}
    runs = []
    for seed, file in enumerate(files, 1):
        [run] = simulate(settings | {"world.moves_file": file}, (seed, seed))
        runs.append(names | {"seed": seed} | {kept: run[kept] for kept in KEPT})
    return runs


def describe_moves(files, seconds):
    """How often the price moves, and how often shortly after the move before."""
    rates, close = [], []
    for file in files:
        times = [int(line.split("ns")[0]) for line in file.read_text().splitlines()]
        gaps = np.diff([time for time in times if time < seconds * SECOND])
        rates.append((len(gaps) + 1) / seconds if times else 0)
        close += list(gaps < CLOSE)
    return [
        f"The price changes {min(rates):.1f} to {max(rates):.1f} times per second, {np.mean(rates):.1f} on average, and",
        f"{np.mean(close):.0%} of the changes come within 10 ms of the one before. With the random moves of experiment 1, it",
        "changes 6.2 times per second, and 6% come within 10 ms.",
    ]


def report(cells):
    lines = [
        "| Limit | Sniper limit | Latency | Deferral | worst_first | reserve_delete | Lead of reserve_delete |",
        "|---:|---:|---:|---:|---:|---:|---:|",
    ]
    details = [
        "| Limit | Sniper limit | Latency | Deferral | Policy | Flow edge | Pick-off loss | Hedging | Good live share | Stale share |",
        "|---:|---:|---:|---:|---|---:|---:|---:|---:|---:|",
    ]
    for market in itertools.product(LIMITS, SNIPER_LIMITS, LATENCIES, DEFERRALS):
        first, second = ([captured_edge(run) for run in cells[(*market, policy)]] for policy in POLICIES)
        low, high = interval(np.subtract(second, first))
        columns = " | ".join(map(str, market))
        lead = np.mean(second) - np.mean(first)
        lines.append(
            f"| {columns} | {np.mean(first):,.0f} | {np.mean(second):,.0f} | {lead:+,.0f} ({low:+,.0f} to {high:+,.0f}) |"
        )
        for policy in POLICIES:
            earned, lost, hedging, live, stale = describe(cells[(*market, policy)])
            details.append(
                f"| {columns} | {policy} | {earned:,.0f} | {lost:,.0f} | {hedging:,.0f} | {live:.1%} | {stale:.3%} |"
            )
    return lines, details


def main():
    directory = Path(sys.argv[1]).resolve()
    name = sys.argv[2]
    duration = sys.argv[3] if len(sys.argv) > 3 else "60s"
    files = [directory / f"{i + 1}.csv" for i in range(len(list(directory.glob("*.csv"))))]
    build()
    keys = list(itertools.product(LIMITS, SNIPER_LIMITS, LATENCIES, DEFERRALS, POLICIES))
    cells = dict(zip(keys, in_parallel(lambda key: run_cell(key, files, duration), keys), strict=True))
    write_csv(f"{name}.csv", [run for key in keys for run in cells[key]])
    lines, details = report(cells)
    text = [
        f"Captured edge in price units per second, the mean of {len(files)} runs of {duration}, each with other moves. In",
        "brackets: the 95% bootstrap interval of the lead, over the runs.",
        "",
        *describe_moves(files, int(duration.removesuffix("s"))),
        "",
        *lines,
        "",
        "Where the captured edge comes from. The cost of hedging, measured from the middle of the future's prices, is not",
        "part of it.",
        "",
        *details,
    ]
    (RESULTS / f"{name}.md").write_text("\n".join(text) + "\n")


if __name__ == "__main__":
    main()
