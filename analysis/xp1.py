"""Experiment 1: how should a market maker spend its message budget?

  uv run xp1.py [SEEDS [DURATION]]   by default 20 seeds of 60s

Writes results/xp1.csv, the raw results, and results/xp1.md and results/xp1.png, what they show.
"""

import itertools
import sys

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt
import numpy as np
from experiment import RESULTS, captured_edge, in_parallel, interval, simulate, write_csv

POLICIES = ["batch", "worst_first", "delete_requote", "reserve_delete", "cost_based"]
# The messages per second that the market maker and each sniper may send, how fast the sniper is, and how long
# the exchange holds back orders that would trade.
LIMITS = [15, 25, 50, 200]
SNIPER_LIMITS = [20, 500]
LATENCIES = ["20us", "40us"]
DEFERRALS = ["0us", "100us", "1ms"]
KEPT = ["ordinary_trades", "ordinary_edge", "sniper_trades", "sniper_edge", "duration", "sides", "live_time",
        "good_live_time", "stale_time", "episodes", "hit_episodes", "median_episode", "p99_episode"]  # fmt: skip


def run_cell(cell, seeds, duration):
    limit, sniper_limit, latency, deferral, policy = cell
    settings = {
        "exchange.throttle_limit": limit,
        "world.sniper_limit": sniper_limit,
        "world.sniper_latency": latency,
        "exchange.deferral": deferral,
        "maker.policy": policy,
        "world.duration": duration,
    }
    names = {"limit": limit, "sniper_limit": sniper_limit, "latency": latency, "deferral": deferral, "policy": policy}
    return [names | {"seed": run["seed"]} | {key: run[key] for key in KEPT} for run in simulate(settings, (1, seeds))]


def describe(runs):
    """The sources of the captured edge, because a market maker that never quotes loses nothing."""
    seconds = sum(run["duration"] for run in runs) / 1e9
    earned = sum(run["ordinary_edge"] for run in runs) / seconds
    lost = -sum(run["sniper_edge"] for run in runs) / seconds
    live = np.mean([run["good_live_time"] / run["sides"] / run["duration"] for run in runs])
    stale = np.mean([run["stale_time"] / run["duration"] for run in runs])
    return earned, lost, live, stale


def report(cells):
    markets = list(itertools.product(LIMITS, SNIPER_LIMITS, LATENCIES, DEFERRALS))
    lines = [
        "| Limit | Sniper limit | Latency | Deferral | " + " | ".join(POLICIES) + " | Best | Lead over the second |",
        "|---:|---:|---:|---:|" + "---:|" * len(POLICIES) + "---|---|",
    ]
    details = [
        "| Limit | Sniper limit | Latency | Deferral | Policy | Flow edge | Pick-off loss | Good live share | Stale share |",
        "|---:|---:|---:|---:|---|---:|---:|---:|---:|",
    ]
    means = np.empty((len(markets), len(POLICIES)))
    for row, market in enumerate(markets):
        edges = {policy: [captured_edge(run) for run in cells[(*market, policy)]] for policy in POLICIES}
        means[row] = [np.mean(edges[policy]) for policy in POLICIES]
        second, best = [POLICIES[i] for i in np.argsort(means[row], kind="stable")[-2:]]
        low, high = interval(np.subtract(edges[best], edges[second]))
        name = best if low > 0 else f"{best} or {second}"
        columns = " | ".join(str(part) for part in market)
        lines.append(
            f"| {columns} | " + " | ".join(f"{mean:,.0f}" for mean in means[row]) + f" | {name} | {low:,.0f} to {high:,.0f} |"
        )
        for policy in POLICIES:
            earned, lost, live, stale = describe(cells[(*market, policy)])
            details.append(f"| {columns} | {policy} | {earned:,.0f} | {lost:,.0f} | {live:.1%} | {stale:.3%} |")
    return markets, means, lines, details


def draw(markets, means):
    """One panel per policy: what it captures in each market."""
    rows = list(itertools.product(LIMITS, SNIPER_LIMITS))
    columns = list(itertools.product(LATENCIES, DEFERRALS))
    figure, axes = plt.subplots(1, len(POLICIES), figsize=(16, 5), sharey=True, layout="constrained")
    for i, (policy, axis) in enumerate(zip(POLICIES, axes, strict=True)):
        grid = np.empty((len(rows), len(columns)))
        for (limit, sniper_limit, latency, deferral), mean in zip(markets, means[:, i], strict=True):
            grid[rows.index((limit, sniper_limit)), columns.index((latency, deferral))] = mean
        image = axis.imshow(grid, vmin=means.min(), vmax=means.max(), cmap="viridis", aspect="auto")
        for (y, x), value in np.ndenumerate(grid):
            dark = value < (means.min() + means.max()) / 2
            axis.text(x, y, f"{value / 1000:.1f}", ha="center", va="center", color="white" if dark else "black", fontsize=8)
        axis.set_title(policy)
        axis.set_xticks(range(len(columns)), [f"{latency}\n{deferral}" for latency, deferral in columns], fontsize=7)
        axis.set_yticks(range(len(rows)), [f"{limit}, {sniper}" for limit, sniper in rows])
    axes[0].set_ylabel("messages per second: market maker, sniper")
    figure.supxlabel("latency of the sniper, deferral of the exchange")
    figure.colorbar(image, ax=axes, label="captured edge, price units per second (labels in thousands)")
    figure.savefig(RESULTS / "xp1.png", dpi=110)


def main():
    seeds = int(sys.argv[1]) if len(sys.argv) > 1 else 20
    duration = sys.argv[2] if len(sys.argv) > 2 else "60s"
    keys = list(itertools.product(LIMITS, SNIPER_LIMITS, LATENCIES, DEFERRALS, POLICIES))
    cells = dict(zip(keys, in_parallel(lambda key: run_cell(key, seeds, duration), keys), strict=True))
    write_csv("xp1.csv", [run for key in keys for run in cells[key]])
    markets, means, lines, details = report(cells)
    text = [
        f"Captured edge in price units per second, the mean of {seeds} seeds of {duration}. The lead is a 95% bootstrap",
        "interval over the seeds. If it includes 0, both policies are named.",
        "",
        *lines,
        "",
        "Where the captured edge comes from:",
        "",
        *details,
    ]
    (RESULTS / "xp1.md").write_text("\n".join(text) + "\n")
    draw(markets, means)


if __name__ == "__main__":
    main()
