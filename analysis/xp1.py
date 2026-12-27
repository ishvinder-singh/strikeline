"""Experiment 1: how should a market maker spend its message budget?

  uv run xp1.py [SEEDS [DURATION]]   by default 20 seeds of 60s

Expected before the first run, from a plan of the day before. After it, only the words of b changed: the plan called
snipers with many messages "fast" and those with few "slow".
  a. No policy wins everywhere.
  b. If the sniper may send many messages and the market maker few, reserve_delete beats worst_first. If the sniper
     may send few, it loses to it.
  c. If the messages suffice to replace all quotes after each move, worst_first, reserve_delete and cost_based differ
     little.
  d. A deferral takes away most of the loss to snipers if the market maker has many messages and the sniper is faster,
     and little of it if the market maker has none left.

Writes results/xp1.csv, the raw results, and results/xp1.md and results/xp1.png, what they show.
"""

import itertools
import sys

import matplotlib.pyplot as plt
import numpy as np
from experiment import RESULTS, build, captured_edge, in_parallel, interval, shares, simulate, write_csv
from matplotlib.colors import LinearSegmentedColormap

POLICIES = ["batch", "worst_first", "delete_requote", "reserve_delete", "cost_based"]
# The messages per second that the market maker and each sniper may send, how fast the sniper is, and how long
# the exchange holds back orders that would trade.
LIMITS = [15, 25, 50, 200]
SNIPER_LIMITS = [20, 500]
LATENCIES = ["20us", "40us"]
DEFERRALS = ["0us", "100us", "1ms"]
FUTURE_TICK = 50
KEPT = ["ordinary_trades", "ordinary_edge", "sniper_trades", "sniper_edge", "duration", "sides", "live_time",
        "good_live_time", "stale_time", "episodes", "hit_episodes", "median_episode", "p99_episode",
        "hedge_contracts", "hedge_ticks"]  # fmt: skip


def run_cell(cell, seeds, duration, more=None):
    """`more` are other settings of the simulator."""
    limit, sniper_limit, latency, deferral, policy = cell
    settings = {
        "exchange.throttle_limit": limit,
        "world.sniper_limit": sniper_limit,
        "world.sniper_latency": latency,
        "exchange.deferral": deferral,
        "maker.policy": policy,
        "world.duration": duration,
    } | (more or {})
    names = {"limit": limit, "sniper_limit": sniper_limit, "latency": latency, "deferral": deferral, "policy": policy}
    return [names | {"seed": run["seed"]} | {key: run[key] for key in KEPT} for run in simulate(settings, (1, seeds))]


def describe(runs):
    """The sources of the captured edge, as cells of a table: a market maker that never quotes loses nothing."""
    seconds = sum(run["duration"] for run in runs) / 1e9
    earned = sum(run["ordinary_edge"] for run in runs) / seconds
    lost = -sum(run["sniper_edge"] for run in runs) / seconds
    hedging = FUTURE_TICK * sum(run["hedge_ticks"] for run in runs) / seconds
    live, stale = shares(runs)
    return f"{earned:,.0f} | {lost:,.0f} | {hedging:,.0f} | {live:.1%} | {stale:.3%}"


def best(edges):
    """The policy with the highest mean, and every other one that may be equal to it. `edges` are those of each."""
    first = max(edges, key=lambda policy: np.mean(edges[policy]))
    # Its lead over itself is 0.
    return [policy for policy in edges if interval(np.subtract(edges[first], edges[policy]))[0] <= 0]


def report(cells):
    markets = list(itertools.product(LIMITS, SNIPER_LIMITS, LATENCIES, DEFERRALS))
    lines = [
        "| Limit | Sniper limit | Latency | Deferral | " + " | ".join(POLICIES) + " | Best |",
        "|---:|---:|---:|---:|" + "---:|" * len(POLICIES) + "---|",
    ]
    details = [
        "| Limit | Sniper limit | Latency | Deferral | Policy | Flow edge | Pick-off loss | Hedging | Good live share | Stale share |",
        "|---:|---:|---:|---:|---|---:|---:|---:|---:|---:|",
    ]
    means = np.empty((len(markets), len(POLICIES)))
    for row, market in enumerate(markets):
        edges = {policy: [captured_edge(run) for run in cells[(*market, policy)]] for policy in POLICIES}
        means[row] = [np.mean(edges[policy]) for policy in POLICIES]
        columns = " | ".join(str(part) for part in market)
        numbers = " | ".join(f"{mean:,.0f}" for mean in means[row])
        lines.append(f"| {columns} | {numbers} | {', '.join(best(edges))} |")
        details += [f"| {columns} | {policy} | {describe(cells[(*market, policy)])} |" for policy in POLICIES]
    return markets, means, lines, details


def draw(markets, means):
    """One panel per policy: what it captures in each market. Blue is a gain, red a loss."""
    rows = list(itertools.product(LIMITS, SNIPER_LIMITS))
    columns = list(itertools.product(LATENCIES, DEFERRALS))
    colours = LinearSegmentedColormap.from_list("gain", ["#a3282a", "#ec4647", "#efefef", "#338ced", "#0e3d7e"])
    largest = np.abs(means).max()
    figure, axes = plt.subplots(1, len(POLICIES), figsize=(15, 4.6), sharey=True, layout="constrained")
    for i, (policy, axis) in enumerate(zip(POLICIES, axes, strict=True)):
        grid = np.empty((len(rows), len(columns)))
        for (limit, sniper_limit, latency, deferral), mean in zip(markets, means[:, i], strict=True):
            grid[rows.index((limit, sniper_limit)), columns.index((latency, deferral))] = mean
        image = axis.pcolormesh(grid, vmin=-largest, vmax=largest, cmap=colours, edgecolors="white", linewidth=2)
        for (y, x), value in np.ndenumerate(grid):
            ink = "white" if abs(value) > largest / 3 else "#191919"
            axis.text(x + 0.5, y + 0.5, f"{value / 1000:.1f}", ha="center", va="center", color=ink, fontsize=8)
        axis.set_title(policy)
        axis.set_xticks(np.arange(len(columns)) + 0.5, [f"{latency}\n{deferral}" for latency, deferral in columns])
        axis.set_yticks(np.arange(len(rows)) + 0.5, [f"{limit}, {sniper}" for limit, sniper in rows])
        axis.tick_params(length=0, labelsize=7)
        axis.invert_yaxis()
    axes[0].set_ylabel("messages per second: market maker, sniper")
    figure.supxlabel("latency of the sniper, deferral of the exchange", fontsize=9, color="#666666")
    figure.colorbar(image, ax=axes, label="captured edge, thousand price units per second",
                    format=lambda value, _: f"{value / 1000:.0f}")  # fmt: skip
    figure.savefig(RESULTS / "xp1.png", dpi=120)


def main():
    seeds = int(sys.argv[1]) if len(sys.argv) > 1 else 20
    duration = sys.argv[2] if len(sys.argv) > 2 else "60s"
    build()
    keys = list(itertools.product(LIMITS, SNIPER_LIMITS, LATENCIES, DEFERRALS, POLICIES))
    cells = dict(zip(keys, in_parallel(lambda key: run_cell(key, seeds, duration), keys), strict=True))
    write_csv("xp1.csv", [run for key in keys for run in cells[key]])
    markets, means, lines, details = report(cells)
    text = [
        f"Captured edge in price units per second, the mean of {seeds} seeds of {duration}. `Best` names the policy with",
        "the highest mean, and every other one if the 95% bootstrap interval of the difference to it, over the seeds,",
        f"includes 0. In {len(markets)} markets, some of the single names will be chance.",
        "",
        *lines,
        "",
        "Where the captured edge comes from. The cost of hedging, measured from the middle of the future's prices, is not",
        "part of it.",
        "",
        *details,
    ]
    (RESULTS / "xp1.md").write_text("\n".join(text) + "\n")
    draw(markets, means)


if __name__ == "__main__":
    main()
