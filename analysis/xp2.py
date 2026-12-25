"""Experiment 2: what should a market maker do while it cannot see the market?

  uv run xp2.py [SEEDS [SECONDS]]   by default 20 seeds of 60 s

Once per second, the packet of one move is lost on both lines. The next packet or heartbeat shows the gap at most
0.1 ms later, and from then on the length of the gap counts. At its end, one snapshot closes it. The cost of a gap is
the captured edge that the same run has without gaps, minus that with them, per lost packet. It is not per gap that
began while the market maker was quoting, because how often it quotes depends on what it does in a gap.

Expected before the first run: "keep" is best for short gaps and "delete" for long ones, and where they cross depends on
the rate of moves.

Writes results/xp2.csv, the raw results, and results/xp2.md and results/xp2.png, what they show.
"""

import itertools
import sys
import tempfile
from pathlib import Path

import matplotlib.pyplot as plt
import numpy as np
from experiment import RESULTS, build, in_parallel, interval, run_simulator, shares, simulate, write_csv
from journal import Journal

LENGTHS = [50, 100, 200, 500, 1_000, 2_000, 5_000, 10_000, 20_000, 50_000]  # microseconds
GRACES = [0, 50, 200, 1_000]
MOVE_RATES = [10, 100]
# With "keep", the market maker does nothing, so there is no time to wait before it acts.
ACTIONS = [("keep", 0), *itertools.product(["widen", "delete"], GRACES)]
KEPT = ["ordinary_edge", "sniper_edge", "sniper_trades", "gaps", "gaps_while_quoting", "duration", "sides",
        "good_live_time", "stale_time"]  # fmt: skip


def market(move_rate, seconds):
    return {
        "world.move_rate": move_rate,
        "world.duration": f"{seconds}s",
        "exchange.throttle_limit": 50,
        "exchange.heartbeat_interval": "100us",
        "exchange.snapshot_interval_fut": "0s",
    }


def moves_to_lose(move_rate, seed, seconds, directory):
    """The first move in each second. The moves do not depend on what the market maker does."""
    path = directory / f"{move_rate}-{seed}.journal"
    arguments = ["scenarios/base.ini", "--results", "--seeds", f"{seed}-{seed}", "--set", f"sim.journal={path}"]
    for key, value in market(move_rate, seconds).items():
        arguments += ["--set", f"{key}={value}"]
    run_simulator(arguments)
    times = [record.time for record in Journal(path.read_bytes()) if record.name == "FutureMove"]
    path.unlink()
    lost = []
    for second in range(1, seconds - 1):
        lost += [time for time in times if second * 10**9 <= time < (second + 1) * 10**9][:1]
    return lost


def costs_of(runs, move_rate, length, action, seeds, sources=("ordinary_edge", "sniper_edge")):
    """Per seed, what one gap costs, in edge from all or some of the sources."""
    costs = []
    for seed in range(1, seeds + 1):
        world = (move_rate, seed)
        without, result = runs[(world, 0, ACTIONS[0])], runs[(world, length, action)]
        lost = sum(without[key] - result[key] for key in sources)
        costs.append(lost / result["lost_packets"])
    return np.array(costs)


def describe(runs, move_rate, seeds):
    """A table for one rate of moves: the cost with "keep", and how much more the other actions cost."""
    lines = ["| Action | Wait | " + " | ".join(f"{length:,}" for length in LENGTHS) + " |"]
    lines += ["|---|---:|" + "---:|" * len(LENGTHS)]
    for action in ACTIONS:
        cells = []
        for length in LENGTHS:
            costs = costs_of(runs, move_rate, length, action, seeds)
            if action != ACTIONS[0]:
                costs = costs - costs_of(runs, move_rate, length, ACTIONS[0], seeds)
            low, high = interval(costs)
            sign = "" if action == ACTIONS[0] else "+"
            cells.append(f"{costs.mean():{sign},.0f} ({low:{sign},.0f} to {high:{sign},.0f})")
        lines.append(f"| {action[0]} | {action[1]} | " + " | ".join(cells) + " |")
    return lines


def explain(runs, seeds):
    """A table of where the costs come from. A market maker that never quotes loses nothing to snipers."""
    lines = [
        "| Moves | Length | Action | Wait | Lost flow edge | Added pick-off loss | Gaps while quoting | Good live share | Stale share |",
        "|---:|---:|---|---:|---:|---:|---:|---:|---:|",
    ]
    for move_rate, length, action in itertools.product(MOVE_RATES, LENGTHS, ACTIONS):
        flow, loss = [costs_of(runs, move_rate, length, action, seeds, [key]).mean() for key in ("ordinary_edge", "sniper_edge")]
        chosen = [runs[((move_rate, seed), length, action)] for seed in range(1, seeds + 1)]
        quoting = sum(run["gaps_while_quoting"] for run in chosen) / sum(run["lost_packets"] for run in chosen)
        live, stale = shares(chosen)
        lines.append(
            f"| {move_rate} | {length:,} | {action[0]} | {action[1]} | {flow:,.0f} | {loss:,.0f} | {quoting:.0%} "
            f"| {live:.1%} | {stale:.3%} |"
        )
    return lines


def draw(runs, seeds):
    """A row per rate of moves, and a column per time that the market maker waits."""
    figure, axes = plt.subplots(
        len(MOVE_RATES), len(GRACES), figsize=(13, 6), sharex=True, sharey="row", layout="constrained", squeeze=False
    )
    for (row, move_rate), (column, grace) in itertools.product(enumerate(MOVE_RATES), enumerate(GRACES)):
        axis = axes[row][column]
        lines = [("keep", 0, "#257de0"), ("widen", grace, "#f47230"), ("delete", grace, "#00b894")]
        for name, wait, colour in lines:
            costs = [costs_of(runs, move_rate, length, (name, wait), seeds).mean() for length in LENGTHS]
            axis.plot(LENGTHS, costs, color=colour, linewidth=2, label=name)
        axis.set_xscale("log")
        axis.grid(axis="y", color="#ececec", linewidth=0.8)
        axis.set_axisbelow(True)
        axis.set_title(f"{move_rate} moves per second, waits {grace:,} µs", fontsize=9)
    axes[0][0].legend(frameon=False)
    figure.supxlabel("length of the gap, µs", fontsize=9, color="#666666")
    figure.supylabel("cost per lost packet, price units", fontsize=9, color="#666666")
    figure.savefig(RESULTS / "xp2.png", dpi=120)


def main():
    seeds = int(sys.argv[1]) if len(sys.argv) > 1 else 20
    seconds = int(sys.argv[2]) if len(sys.argv) > 2 else 60
    build()
    worlds = list(itertools.product(MOVE_RATES, range(1, seeds + 1)))
    with tempfile.TemporaryDirectory() as name:
        directory = Path(name)
        lost = dict(zip(worlds, in_parallel(lambda world: moves_to_lose(*world, seconds, directory), worlds), strict=True))
        for (move_rate, seed), length in itertools.product(worlds, LENGTHS):
            lines = []
            for time in lost[(move_rate, seed)]:
                lines += [f"{time}ns, F2, ab, 1", f"{time + (100 + length) * 1000}ns, snapshot, -, -"]
            (directory / f"{move_rate}-{seed}-{length}.csv").write_text("\n".join(lines) + "\n")

        def run(key):
            (move_rate, seed), length, (action, grace) = key
            settings = market(move_rate, seconds) | {"maker.gap_action": action, "maker.gap_grace": f"{grace}us"}
            if length:
                settings["sim.faults_file"] = directory / f"{move_rate}-{seed}-{length}.csv"
            [result] = simulate(settings, (seed, seed))
            names = {"move_rate": move_rate, "seed": seed, "length_us": length, "action": action, "grace_us": grace}
            packets = len(lost[(move_rate, seed)]) if length else 0
            return names | {"lost_packets": packets} | {key: result[key] for key in KEPT}

        # Without a gap, no action is ever taken.
        keys = [(world, 0, ACTIONS[0]) for world in worlds] + list(itertools.product(worlds, LENGTHS, ACTIONS))
        runs = dict(zip(keys, in_parallel(run, keys), strict=True))
    write_csv("xp2.csv", [runs[key] for key in keys])

    text = [
        f"The cost of a gap in price units, by its length in microseconds: the mean of {seeds} seeds of {seconds} s, and a",
        "95% bootstrap interval over the seeds. The rows below `keep` show how much more an action costs than `keep` in the",
        "same markets. The market maker acts after it has waited for the time in the second column, in microseconds.",
    ]
    for move_rate in MOVE_RATES:
        text += ["", f"**{move_rate} moves per second:**", ""]
        text += describe(runs, move_rate, seeds)
    text += ["", "Where the costs come from, per lost packet:", "", *explain(runs, seeds)]
    (RESULTS / "xp2.md").write_text("\n".join(text) + "\n")
    draw(runs, seeds)


if __name__ == "__main__":
    main()
