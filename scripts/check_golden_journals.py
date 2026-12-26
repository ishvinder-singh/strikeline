"""Checks that sl_sim still writes the same journals, byte for byte, on this platform as on every other.

  check_golden_journals.py SL_SIM...           compares the hashes with tests/data/golden_journals.json
  check_golden_journals.py --update SL_SIM...  stores the hashes of this build

SL_SIM may be several words, such as "node sl_sim.js". A change of the simulator, the market maker or the
configuration changes the hashes. The same commit must then update them.
"""

import json
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
FILE = ROOT / "tests/data/golden_journals.json"

RUNS = [
    "scenarios/w1.ini",
    *(f"scenarios/default.ini --set world.duration=3s --set maker.policy={policy}"
      for policy in ("batch", "worst_first", "delete_requote", "reserve_delete", "cost_based")),
    "scenarios/base.ini --set world.duration=3s --set world.surface_sd=0.02 --set world.surface_shape=bumped",
    "scenarios/default.ini --set world.duration=3s --set sim.profile=hostile --draw --seeds 1-4",
    "scenarios/stress.ini --set world.duration=2s --set sim.profile=hostile --draw --seeds 1-4",
]  # fmt: skip


def hashes(program, arguments):
    result = subprocess.run(
        [*program, *arguments.split(), "--results"], cwd=ROOT, capture_output=True, text=True, check=True
    )
    return [json.loads(line)["hash"] for line in result.stdout.splitlines()]


def main():
    program = [word for word in sys.argv[1:] if word != "--update"]
    with ThreadPoolExecutor() as pool:
        found = dict(zip(RUNS, pool.map(lambda run: hashes(program, run), RUNS), strict=True))
    if "--update" in sys.argv:
        FILE.write_text(json.dumps(found, indent=2) + "\n")
        return
    expected = json.loads(FILE.read_text())
    different = [run for run in RUNS if found[run] != expected.get(run)]
    for run in different:
        print(f"{run}\n  expected {expected.get(run)}\n  found    {found[run]}")
    print(f"{len(RUNS) - len(different)} of {len(RUNS)} runs are the same")
    # A run depends on its seed, and not on the runs before it.
    *_, together = found[RUNS[-1]]
    [alone] = hashes(program, RUNS[-1].replace("1-4", "4-4"))
    if alone != together:
        print("seed 4 gives another journal without the seeds before it")
    sys.exit(bool(different) or alone != together)


if __name__ == "__main__":
    main()
