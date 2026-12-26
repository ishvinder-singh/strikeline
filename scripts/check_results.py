"""Checks that sl_sim and the Python analysis calculate the same results from the same journal.

  check_results.py SL_SIM
"""

import json
import math
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "analysis"))

from journal import Journal  # noqa: E402
from results import calculate  # noqa: E402

RUNS = {
    "worked example": ["scenarios/w1.ini"],
    "default market": ["scenarios/base.ini", "--set", "world.duration=10s", "--set", "world.sniper_latency=10us"],
    "moving volatility": ["scenarios/base.ini", "--set", "world.duration=5s", "--set", "world.surface_sd=0.02",
                          "--set", "world.surface_shape=bumped", "--set", "world.move_rate=100"],
    "fitted volatility": ["scenarios/default.ini", "--set", "world.duration=10s", "--set", "world.quoter_noise=0.02"],
    "faults": ["scenarios/stress.ini", "--set", "world.duration=8s", "--set", "sim.profile=hostile", "--draw",
               "--seeds", "3-3"],
}  # fmt: skip


def check(program, name, arguments):
    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory) / "journal"
        command = [program, *arguments, "--set", f"sim.journal={path}", "--results"]
        output = subprocess.run(command, cwd=ROOT, capture_output=True, text=True, check=True).stdout
        expected = json.loads(output)["results"]
        found = calculate(Journal(path.read_bytes()))
    errors = [] if found.keys() == expected.keys() else ["other names"]
    for key, value in expected.items():
        other = found.get(key, math.nan)
        same = value == other if isinstance(value, int) else math.isclose(value, other, rel_tol=1e-9)
        if not same:
            errors.append(f"{key}: sl_sim {value}, Python {other}")
    trades = expected["ordinary_trades"] + expected["sniper_trades"]
    return f"{name}: {trades} trades, {expected['episodes']} episodes", errors


def main():
    program = Path(sys.argv[1]).resolve()
    with ThreadPoolExecutor() as pool:
        checks = list(pool.map(lambda run: check(program, *run), RUNS.items()))
    for summary, errors in checks:
        print(summary, *errors, sep="\n  ")
    sys.exit(any(errors for _, errors in checks))


if __name__ == "__main__":
    main()
