"""Checks that a simulation with all its checks runs at least 20 times faster than real time.

  check_sim_speed.py SL_SIM
"""

import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SIMULATED_SECONDS = 60
REQUIRED = 20


def main():
    command = [sys.argv[1], "scenarios/default.ini", "--set", f"world.duration={SIMULATED_SECONDS}s"]
    fastest = float("inf")
    for _ in range(3):
        start = time.perf_counter()
        subprocess.run(command, cwd=ROOT, stdout=subprocess.DEVNULL, check=True)
        fastest = min(fastest, time.perf_counter() - start)
    speed = SIMULATED_SECONDS / fastest
    print(f"{speed:.1f} times faster than real time (the fastest of 3 runs)")
    sys.exit(speed < REQUIRED)


if __name__ == "__main__":
    main()
