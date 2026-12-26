"""Side runs of experiment 1: do its answers depend on settings that it keeps fixed?

  uv run xp1_side.py [SEEDS [DURATION]]   by default 20 seeds of 60s

The sniper needs 40us, and the exchange holds back no orders. Each part changes one thing.

Expected before the first run:
  a. hit_rate is the share of the possible loss that cost_based expects. If the sniper may send 500 messages, a lower
     share costs money, because the sniper takes nearly every old quote. If it may send 20, a lower share earns more.
  b. pace_share is the part of the messages that may not improve quotes that lose nothing. With 15 or 25 messages per
     second, 0 is worse than 0.5, because the messages are gone when the price moves. With 200, it changes little.
  c. If the price moves further or more often, every policy captures less, but the best policy stays the same.

Writes results/xp1_side.csv, the raw results, and results/xp1_side.md, what they show.
"""

import itertools
import sys

import numpy as np
from experiment import RESULTS, build, captured_edge, in_parallel, interval, simulate, write_csv
from xp1 import KEPT, LIMITS, POLICIES, SNIPER_LIMITS, describe

HIT_RATES = [0.25, 0.5, 1]
PACE_SHARES = [0, 0.5, 0.8]
PACED = ["worst_first", "reserve_delete", "cost_based"]
MOVE_SIZES = [50, 100]
MOVE_RATES = [10, 40]
MARKETS = list(itertools.product(LIMITS, SNIPER_LIMITS))
KEYS = ["exchange.throttle_limit", "world.sniper_limit", "maker.policy", "maker.hit_rate", "maker.pace_share",
        "world.move_size", "world.move_rate"]  # fmt: skip


def cell(market, policy, hit_rate=1, pace_share=0.5, move_size=50, move_rate=10):
    return (*market, policy, hit_rate, pace_share, move_size, move_rate)


def run_cell(key, seeds, duration):
    settings = dict(zip(KEYS, key, strict=True))
    names = {name.split(".")[1]: value for name, value in settings.items()}
    runs = simulate(settings | {"world.duration": duration}, (1, seeds))
    return [names | {"seed": run["seed"]} | {kept: run[kept] for kept in KEPT} for run in runs]


def edges(runs):
    return [captured_edge(run) for run in runs]


def compare(rows, first_columns, values, usual):
    """A row per market and policy, and a column per value. The other values show their lead over the usual one."""
    lines = [
        "| " + " | ".join([*first_columns, *(f"{value}" for value in values)]) + " |",
        "|" + "---:|" * (len(first_columns) + len(values)),
    ]
    for names, runs in rows:
        cells = []
        for value in values:
            text = f"{np.mean(edges(runs[value])):,.0f}"
            if value != usual:
                low, high = interval(np.subtract(edges(runs[value]), edges(runs[usual])))
                text += f" ({low:+,.0f} to {high:+,.0f})"
            cells.append(text)
        lines.append("| " + " | ".join([*map(str, names), *cells]) + " |")
    return lines


def compare_moves(cells):
    lines = [
        "| Limit | Sniper limit | Size | Moves per second | " + " | ".join(POLICIES) + " | Best |",
        "|---:|---:|---:|---:|" + "---:|" * len(POLICIES) + "---|",
    ]
    for market, size, rate in itertools.product(MARKETS, MOVE_SIZES, MOVE_RATES):
        found = {policy: edges(cells[cell(market, policy, move_size=size, move_rate=rate)]) for policy in POLICIES}
        best = max(POLICIES, key=lambda policy: np.mean(found[policy]))
        equal = [policy for policy in POLICIES if interval(np.subtract(found[best], found[policy]))[0] <= 0]
        columns = [*market, size, rate, *(f"{np.mean(found[policy]):,.0f}" for policy in POLICIES), ", ".join(equal)]
        lines.append("| " + " | ".join(map(str, columns)) + " |")
    return lines


def explain(cells):
    lines = [
        "| Limit | Sniper limit | Policy | hit_rate | pace_share | Size | Moves per second | Flow edge | Pick-off loss | Hedging | Good live share | Stale share |",
        "|---:|---:|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|",
    ]
    for key, runs in cells.items():
        earned, lost, hedging, live, stale = describe(runs)
        columns = " | ".join(map(str, key))
        lines.append(f"| {columns} | {earned:,.0f} | {lost:,.0f} | {hedging:,.0f} | {live:.1%} | {stale:.3%} |")
    return lines


def main():
    seeds = int(sys.argv[1]) if len(sys.argv) > 1 else 20
    duration = sys.argv[2] if len(sys.argv) > 2 else "60s"
    build()
    keys = [cell(market, "cost_based", hit_rate=rate) for market in MARKETS for rate in HIT_RATES]
    keys += [cell(*names, pace_share=share) for names in itertools.product(MARKETS, PACED) for share in PACE_SHARES]
    moves = itertools.product(MARKETS, POLICIES, MOVE_SIZES, MOVE_RATES)
    keys += [cell(market, policy, move_size=size, move_rate=rate) for market, policy, size, rate in moves]
    keys = list(dict.fromkeys(keys))  # the parts share the usual settings
    cells = dict(zip(keys, in_parallel(lambda key: run_cell(key, seeds, duration), keys), strict=True))
    write_csv("xp1_side.csv", [run for key in keys for run in cells[key]])

    hits = [
        (market, {rate: cells[cell(market, "cost_based", hit_rate=rate)] for rate in HIT_RATES}) for market in MARKETS
    ]
    paces = [
        ((*market, policy), {share: cells[cell(market, policy, pace_share=share)] for share in PACE_SHARES})
        for market, policy in itertools.product(MARKETS, PACED)
    ]
    text = [
        f"Captured edge in price units per second, the mean of {seeds} seeds of {duration}. In brackets: the 95% bootstrap",
        "interval, over the seeds, of the difference to the usual setting. The sniper needs 40us, and the exchange defers",
        "nothing.",
        "",
        "`cost_based` with other values of `hit_rate`, the share of the possible loss that it expects. Usual: 1.",
        "",
        *compare(hits, ["Limit", "Sniper limit"], HIT_RATES, 1),
        "",
        "Other values of `pace_share`, the part of the messages that may not improve quotes that lose nothing. Usual: 0.5.",
        "`batch` and `delete_requote` do not have it.",
        "",
        *compare(paces, ["Limit", "Sniper limit", "Policy"], PACE_SHARES, 0.5),
        "",
        "Larger and more frequent moves. The size is the standard deviation of the usual moves in price units; 3% of the",
        "moves are four times as large. Usual: 50 and 10 per second.",
        "`Best` names the policy with the highest mean, and every other one if the interval of the difference to it",
        "includes 0.",
        "",
        *compare_moves(cells),
        "",
        "Where the captured edge comes from. The cost of hedging, measured from the middle of the future's prices, is not",
        "part of it.",
        "",
        *explain(cells),
    ]
    (RESULTS / "xp1_side.md").write_text("\n".join(text) + "\n")


if __name__ == "__main__":
    main()
