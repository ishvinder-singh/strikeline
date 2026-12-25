"""Experiment 2: what should a market maker do while it cannot see the market?

  uv run xp2.py [SEEDS [SECONDS]]   by default 20 seeds of 60 s

Once per second, the packet of one move is lost on both lines. The next packet or heartbeat shows the gap at most
0.1 ms later, and from then on the length of the gap counts. At its end, one snapshot closes it. The cost of a gap is
the captured edge that the same run has without gaps, minus that with them, per gap that began in quoting.

Writes results/xp2.csv, the raw results, and results/xp2.md and results/xp2.png, what they show.
"""

import itertools
import subprocess
import sys
import tempfile
from pathlib import Path

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt
import numpy as np
from experiment import RESULTS, ROOT, SL_SIM, in_parallel, interval, simulate, write_csv
from journal import Journal

LENGTHS = [50, 100, 200, 500, 1_000, 2_000, 5_000, 10_000, 20_000, 50_000]  # microseconds
GRACES = [0, 50, 200, 1_000]
MOVE_RATES = [10, 100]
# The time before the market maker acts does not matter if it does nothing.
ACTIONS = [("keep", 0), *itertools.product(["widen", "delete"], GRACES)]
KEPT = ["ordinary_edge", "sniper_edge", "sniper_trades", "gaps", "gaps_while_quoting", "good_live_time", "stale_time"]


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
    command = [SL_SIM, "scenarios/base.ini", "--results", "--seeds", f"{seed}-{seed}", "--set", f"sim.journal={path}"]
    for key, value in market(move_rate, seconds).items():
        command += ["--set", f"{key}={value}"]
    subprocess.run(command, cwd=ROOT, stdout=subprocess.DEVNULL, check=True)
    times = [record.time for record in Journal(path.read_bytes()) if record.name == "FutureMove"]
    path.unlink()
    lost = []
    for second in range(1, seconds - 1):
        lost += [time for time in times if second * 10**9 <= time < (second + 1) * 10**9][:1]
    return lost


def captured(run):
    return run["ordinary_edge"] + run["sniper_edge"]


def main():
    seeds = int(sys.argv[1]) if len(sys.argv) > 1 else 20
    seconds = int(sys.argv[2]) if len(sys.argv) > 2 else 60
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
            return names | {key: result[key] for key in KEPT}

        # Without a gap, no action is ever taken.
        keys = [(world, 0, ACTIONS[0]) for world in worlds] + list(itertools.product(worlds, LENGTHS, ACTIONS))
        runs = dict(zip(keys, in_parallel(run, keys), strict=True))
    write_csv("xp2.csv", [runs[key] for key in keys])

    text = [
        f"The cost of a gap in price units, by its length in microseconds: the mean of {seeds} seeds of {seconds} s, and a",
        "95% bootstrap interval over the seeds.",
    ]
    figure, axes = plt.subplots(1, len(MOVE_RATES), figsize=(13, 5), layout="constrained")
    for move_rate, axis in zip(MOVE_RATES, axes, strict=True):
        gaps = [runs[(world, length, action)] for world, length, action in keys if length and world[0] == move_rate]
        share = sum(r["gaps_while_quoting"] for r in gaps) / sum(r["gaps"] for r in gaps)
        text += ["", f"**{move_rate} moves per second.** {share:.0%} of the gaps began while the market maker was quoting.", ""]
        text += ["| Action | Grace | " + " | ".join(f"{length:,}" for length in LENGTHS) + " |"]
        text += ["|---|---:|" + "---:|" * len(LENGTHS)]
        for action in ACTIONS:
            means, cells = [], []
            for length in LENGTHS:
                costs = []
                for seed in range(1, seeds + 1):
                    world = (move_rate, seed)
                    result = runs[(world, length, action)]
                    loss = captured(runs[(world, 0, ACTIONS[0])]) - captured(result)
                    costs.append(loss / max(1, result["gaps_while_quoting"]))
                low, high = interval(costs)
                means.append(np.mean(costs))
                cells.append(f"{means[-1]:,.0f} ({low:,.0f} to {high:,.0f})")
            text.append(f"| {action[0]} | {action[1]} | " + " | ".join(cells) + " |")
            style = {"keep": "-", "widen": "--", "delete": ":"}[action[0]]
            axis.plot(LENGTHS, means, style, marker=".", label=f"{action[0]}, {action[1]} us")
        axis.set(xscale="log", xlabel="length of the gap, microseconds", ylabel="cost per gap, price units")
        axis.set_title(f"{move_rate} moves per second")
        axis.legend(fontsize=7)
    (RESULTS / "xp2.md").write_text("\n".join(text) + "\n")
    figure.savefig(RESULTS / "xp2.png", dpi=110)


if __name__ == "__main__":
    main()
