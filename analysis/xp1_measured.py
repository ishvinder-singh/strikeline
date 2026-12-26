"""Experiment 1 again, with the times that the live market maker needs.

  uv run xp1_measured.py [SEEDS [DURATION]]   by default 20 seeds of 60s

The simulator usually assumes 1 us for an event, 5 us to price all options and 1 us for each message. Here, the first two
together take 12.9 us, from the medians in results/latency.json. Everything else stays the same, also the network.

Expected before the first run:
  a. Against a sniper that needs 20 us, no policy changes by more than 5%: even the first message came too late before.
  b. Against one that needs 40 us, the first message still arrives in time, after about 34 us, but the seventh does not.
     So without a deferral, the policies capture less if there are enough messages for that: with 200 per second against a
     sniper with 500, worst_first loses up to 10%.
  c. If the exchange holds back the sniper's orders for 100 us or 1 ms, nothing changes by more than 2%.
  d. In at least 44 of the 48 markets, one of the policies that were the best before still is.

Writes results/xp1_measured.csv, the raw results, and results/xp1_measured.md, what they show.
"""

import csv
import itertools
import json
import sys

import numpy as np
from experiment import RESULTS, build, captured_edge, in_parallel, interval, write_csv
from xp1 import DEFERRALS, LATENCIES, LIMITS, POLICIES, SNIPER_LIMITS, report, run_cell
from xp6 import costs


def usual_cells():
    """The runs of xp1.py, in the form of its cells."""
    cells = {}
    with (RESULTS / "xp1.csv").open() as file:
        for run in csv.DictReader(line for line in file if not line.startswith("#")):
            key = (int(run["limit"]), int(run["sniper_limit"]), run["latency"], run["deferral"], run["policy"])
            numbers = {name: float(run[name]) for name in ("ordinary_edge", "sniper_edge", "duration")}
            cells.setdefault(key, []).append(numbers)
    return cells


def best(cells, market):
    """The policy with the highest mean, and all that may be equal to it."""
    edges = {policy: [captured_edge(run) for run in cells[(*market, policy)]] for policy in POLICIES}
    first = max(POLICIES, key=lambda policy: np.mean(edges[policy]))
    return {policy for policy in POLICIES if interval(np.subtract(edges[first], edges[policy]))[0] <= 0}


def changes(cells, usual):
    lines = [
        "| Limit | Sniper limit | Latency | Deferral | " + " | ".join(POLICIES) + " | Best before |",
        "|---:|---:|---:|---:|" + "---:|" * len(POLICIES) + "---|",
    ]
    for market in itertools.product(LIMITS, SNIPER_LIMITS, LATENCIES, DEFERRALS):
        columns = [*market]
        for policy in POLICIES:
            now, before = ([captured_edge(run) for run in runs[(*market, policy)]] for runs in (cells, usual))
            low, high = interval(np.subtract(now, before))
            columns.append(f"{np.mean(now) - np.mean(before):+,.0f} ({low:+,.0f} to {high:+,.0f})")
        old = best(usual, market)
        columns.append(", ".join(sorted(old)) + ("" if old & best(cells, market) else ", no longer"))
        lines.append("| " + " | ".join(map(str, columns)) + " |")
    return lines


def main():
    seeds = int(sys.argv[1]) if len(sys.argv) > 1 else 20
    duration = sys.argv[2] if len(sys.argv) > 2 else "60s"
    build()
    measured = costs(json.loads((RESULTS / "latency.json").read_text()))
    settings = {name: value for name, value in measured.items() if name.startswith("sim.cost_")}
    keys = list(itertools.product(LIMITS, SNIPER_LIMITS, LATENCIES, DEFERRALS, POLICIES))
    cells = dict(zip(keys, in_parallel(lambda key: run_cell(key, seeds, duration, settings), keys), strict=True))
    write_csv("xp1_measured.csv", [run for key in keys for run in cells[key]])
    _, _, lines, details = report(cells)
    text = [
        f"Captured edge in price units per second, the mean of {seeds} seeds of {duration}, with "
        + ", ".join(f"`{name.split('.')[1]}` {value}" for name, value in settings.items())
        + ".",
        "`Best` names the policy with the highest mean, and every other one if the 95% bootstrap interval of the difference to",
        "it, over the seeds, includes 0.",
        "",
        *lines,
        "",
        "The difference to the same seeds with the usual times of the simulator, and its 95% bootstrap interval.",
        "",
        *changes(cells, usual_cells()),
        "",
        "Where the captured edge comes from.",
        "",
        *details,
    ]
    (RESULTS / "xp1_measured.md").write_text("\n".join(text) + "\n")


if __name__ == "__main__":
    main()
