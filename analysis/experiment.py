"""What the experiments share: many simulations at the same time, raw results as CSV, and intervals."""

import csv
import json
import os
import subprocess
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

import matplotlib
import numpy as np

matplotlib.use("Agg")

ROOT = Path(__file__).resolve().parent.parent
RESULTS = ROOT / "results"

matplotlib.rcParams |= {
    "text.color": "#191919",
    "axes.labelcolor": "#666666",
    "axes.edgecolor": "#d0d0d0",
    "xtick.color": "#666666",
    "ytick.color": "#666666",
    "axes.spines.top": False,
    "axes.spines.right": False,
    "font.size": 9,
}
SL_SIM = ROOT / "build/release/apps/sl_sim"


def build():
    """Results name the commit, so the program must be the one of that commit."""
    subprocess.run(["cmake", "--preset", "release"], cwd=ROOT, stdout=subprocess.DEVNULL, check=True)
    subprocess.run(
        ["cmake", "--build", "--preset", "release", "--target", "sl_sim_app"],
        cwd=ROOT, stdout=subprocess.DEVNULL, check=True,
    )  # fmt: skip


def run_simulator(arguments):
    """Returns what it prints. Its error messages go to the terminal."""
    return subprocess.run([SL_SIM, *arguments], cwd=ROOT, stdout=subprocess.PIPE, text=True, check=True).stdout


def simulate(settings, seeds, scenario="scenarios/base.ini"):
    """Runs the scenario once with each seed, like (1, 20). Returns one dictionary per run."""
    arguments = [scenario, "--results", "--seeds", f"{seeds[0]}-{seeds[1]}"]
    for key, value in settings.items():
        arguments += ["--set", f"{key}={value}"]
    return [{"seed": run["seed"], **run["results"]} for run in map(json.loads, run_simulator(arguments).splitlines())]


def in_parallel(function, items):
    """Leaves one processor free."""
    with ThreadPoolExecutor(max(1, os.cpu_count() - 1)) as pool:
        return list(pool.map(function, items))


def captured_edge(run):
    """In price units per second."""
    return (run["ordinary_edge"] + run["sniper_edge"]) / (run["duration"] / 1e9)


def shares(runs):
    """How much of the time a side had a quote that was not stale, and how much of it any quote was stale."""
    live = np.mean([run["good_live_time"] / run["sides"] / run["duration"] for run in runs])
    stale = np.mean([run["stale_time"] / run["duration"] for run in runs])
    return live, stale


def interval(differences):
    """A 95% bootstrap interval of the mean."""
    values = np.asarray(differences, dtype=float)
    random = np.random.default_rng(1)
    means = values[random.integers(0, len(values), (10_000, len(values)))].mean(axis=1)
    return tuple(np.quantile(means, [0.025, 0.975]))


def commit():
    """With "-dirty" if a file differs from the commit. Results do not count, because they do not change results."""
    name = subprocess.run(["git", "rev-parse", "--short", "HEAD"], cwd=ROOT, stdout=subprocess.PIPE, text=True, check=True)
    changes = subprocess.run(["git", "diff", "--quiet", "HEAD", "--", ".", ":(exclude)results"], cwd=ROOT)
    return name.stdout.strip() + ("-dirty" if changes.returncode else "")


def write_csv(name, rows):
    """The first line names the commit that made the results."""
    RESULTS.mkdir(exist_ok=True)
    with (RESULTS / name).open("w", newline="") as file:
        file.write(f"# commit {commit()}\n")
        writer = csv.DictWriter(file, rows[0].keys(), lineterminator="\n")
        writer.writeheader()
        writer.writerows(rows)
