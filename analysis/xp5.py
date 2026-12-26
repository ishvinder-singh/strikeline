"""Experiment 5: what does it cost a market maker that it has to find the volatility itself?

  uv run xp5.py [SEEDS [DURATION]]   by default 20 seeds of 60s

The market maker with "true" is told the volatility of the world and each of its changes. The one with "fitted" fits an
SVI curve to the prices of the others, and the one with "fixed" uses one volatility per expiry that never changes.

Expected before the first run:
  a. If the world's volatility has the shape of an SVI curve, "fitted" costs little against "true".
  b. If it is bumped, which no SVI curve can follow, "fitted" costs more.
  c. "fixed" loses most, or trades least, because many of its quotes would cross the market.

Expectation a was wrong. The side runs, added after the first run, look for the reason: they repeat the runs without
noise with a volatility that stands still, and with a fit every 20 ms instead of every 100 ms.

Writes results/xp5.csv, the raw results, and results/xp5.md and results/xp5.png, what they show.
"""

import itertools
import sys

import matplotlib.pyplot as plt
import numpy as np
from experiment import RESULTS, build, captured_edge, in_parallel, interval, shares, simulate, write_csv

SHAPES = ["svi", "bumped"]
# How far the volatilities of the others are from the true one: the standard deviation, as a share of the true one.
NOISES = [0, 0.0025, 0.01, 0.02]
SOURCES = {"true": "#257de0", "fitted": "#f47230", "fixed": "#00b894"}
# Without noise: settings that differ from the main runs, and what the table calls them.
SIDE_RUNS = {
    "volatility stands still": {"world.surface_sd": 0},
    "fit every 20 ms": {"maker.fit_interval": "20ms"},
}
KEPT = ["ordinary_trades", "ordinary_edge", "sniper_trades", "sniper_edge", "duration", "sides", "good_live_time",
        "stale_time", "sent_sides", "rejected_sides", "fits", "rejected_fits", "mean_vol_error",
        "largest_vol_error"]  # fmt: skip


def run_cell(cell, seeds, duration):
    shape, noise, source, side_run = cell
    settings = {
        "world.surface_shape": shape,
        "world.quoter_noise": noise,
        "maker.vol_source": source,
        "world.duration": duration,
    }
    settings |= SIDE_RUNS.get(side_run, {})
    names = {"shape": shape, "noise": noise, "vol_source": source, "side_run": side_run}
    runs = simulate(settings, (1, seeds), "scenarios/default.ini")
    return [names | {"seed": run["seed"]} | {key: run[key] for key in KEPT} for run in runs]


def share(runs, part, whole):
    total = sum(run[whole] for run in runs)
    return f"{sum(run[part] for run in runs) / total:.1%}" if total else ""


def report(cells):
    lines = [
        "| Shape | Noise | Source | Captured edge | Less than `true` | Flow edge | Pick-off loss | Rejected sides | Good live share |",
        "|---|---:|---|---:|---:|---:|---:|---:|---:|",
    ]
    fits = [
        "| Shape | Noise | Mean error | Largest error | Rejected fits |",
        "|---|---:|---:|---:|---:|",
    ]
    for shape, noise in itertools.product(SHAPES, NOISES):
        best = [captured_edge(run) for run in cells[(shape, noise, "true", "")]]
        for source in SOURCES:
            runs = cells[(shape, noise, source, "")]
            seconds = sum(run["duration"] for run in runs) / 1e9
            edges = [captured_edge(run) for run in runs]
            cost = np.subtract(best, edges)
            low, high = interval(cost)
            lost = "" if source == "true" else f"{cost.mean():,.0f} ({low:,.0f} to {high:,.0f})"
            flow = sum(run["ordinary_edge"] for run in runs) / seconds
            loss = -sum(run["sniper_edge"] for run in runs) / seconds
            lines.append(
                f"| {shape} | {noise:.2%} | {source} | {np.mean(edges):,.0f} | {lost} | {flow:,.0f} | {loss:,.0f} "
                f"| {share(runs, 'rejected_sides', 'sent_sides')} | {shares(runs)[0]:.1%} |"
            )
        runs = cells[(shape, noise, "fitted", "")]
        fits.append(
            f"| {shape} | {noise:.2%} | {np.mean([run['mean_vol_error'] for run in runs]):.3f} "
            f"| {max(run['largest_vol_error'] for run in runs):.3f} | {share(runs, 'rejected_fits', 'fits')} |"
        )
    sides = [
        "| Change | `true` | `fitted` | Less than `true` |",
        "|---|---:|---:|---:|",
    ]
    for side_run in ["", *SIDE_RUNS]:
        best, edges = ([captured_edge(run) for run in cells[("svi", 0, source, side_run)]] for source in ("true", "fitted"))
        cost = np.subtract(best, edges)
        low, high = interval(cost)
        sides.append(
            f"| {side_run or 'none'} | {np.mean(best):,.0f} | {np.mean(edges):,.0f} "
            f"| {cost.mean():,.0f} ({low:,.0f} to {high:,.0f}) |"
        )
    return lines, fits, sides


def draw(cells):
    """A panel per shape: what each source captures at each level of noise."""
    figure, axes = plt.subplots(1, len(SHAPES), figsize=(9, 3.6), sharey=True, layout="constrained")
    for shape, axis in zip(SHAPES, axes, strict=True):
        for i, (source, colour) in enumerate(SOURCES.items()):
            for j, noise in enumerate(NOISES):
                edges = [captured_edge(run) for run in cells[(shape, noise, source, "")]]
                low, high = interval(edges)
                x = j + (i - 1) * 0.2
                axis.plot([x, x], [low, high], color=colour, linewidth=2)
                axis.plot(x, np.mean(edges), "o", color=colour, markersize=8, label=source if j == 0 else None)
        axis.axhline(0, color="#d0d0d0", linewidth=0.8, zorder=0)
        axis.grid(axis="y", color="#ececec", linewidth=0.8)
        axis.set_axisbelow(True)
        axis.set_title({"svi": "true volatility is an SVI curve", "bumped": "true volatility is bumped"}[shape], fontsize=9)
        axis.set_xticks(range(len(NOISES)), [f"{100 * noise:g}" for noise in NOISES])
        axis.tick_params(axis="x", length=0)
    axes[0].legend(title="market maker's volatility", frameon=False)
    axes[0].set_ylabel("captured edge, price units per second")
    figure.supxlabel("noise in the others' volatilities, % of the true one", fontsize=9, color="#666666")
    figure.savefig(RESULTS / "xp5.png", dpi=120)


def main():
    seeds = int(sys.argv[1]) if len(sys.argv) > 1 else 20
    duration = sys.argv[2] if len(sys.argv) > 2 else "60s"
    build()
    keys = list(itertools.product(SHAPES, NOISES, SOURCES, [""]))
    keys += itertools.product(["svi"], [0], ["true", "fitted"], SIDE_RUNS)
    cells = dict(zip(keys, in_parallel(lambda key: run_cell(key, seeds, duration), keys), strict=True))
    write_csv("xp5.csv", [run for key in keys for run in cells[key]])
    lines, fits, sides = report(cells)
    text = [
        f"Edges in price units per second, the mean of {seeds} seeds of {duration}, and the 95% bootstrap interval over the",
        "seeds for the difference to `true`. The noise is the standard deviation of the volatilities in the others' quotes,",
        "as a share of the true one: 1% of a volatility of 20% is 0.2 percentage points.",
        "A rejected side is one side of a quote that the exchange does not accept, mostly because it would trade at once.",
        "",
        *lines,
        "",
        "How good the accepted fits are: their distance from the true volatility at the strikes, in percentage points.",
        "",
        *fits,
        "",
        "Side runs without noise, with an SVI curve:",
        "",
        *sides,
    ]
    (RESULTS / "xp5.md").write_text("\n".join(text) + "\n")
    draw(cells)


if __name__ == "__main__":
    main()
