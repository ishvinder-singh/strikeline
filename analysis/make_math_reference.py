"""Writes tests/data/math_reference.txt: function, argument, value, computed with 50 digits.

Run: uv run --project analysis analysis/make_math_reference.py
"""

import random
from pathlib import Path

from mpmath import erfc, erfinv, exp, log, mp, mpf, pi, sqrt

mp.dps = 50
POINTS = 1000


def cdf(x):
    return erfc(-x / sqrt(mpf(2))) / 2


def inv(p):
    x = sqrt(mpf(2)) * erfinv(2 * p - 1)
    assert abs(cdf(x) / p - 1) < mpf(10) ** -30
    return x


def main():
    rng = random.Random(1)
    uniform = lambda low, high: [low, high] + [rng.uniform(low, high) for _ in range(POINTS)]
    # A uniform draw of the simulator can be as small as 2^-53, about 1e-16.
    tails = [10 ** rng.uniform(-16, -1) for _ in range(POINTS)]
    cases = {
        "exp": (exp, uniform(-50, 50)),
        "log": (log, uniform(1e-6, 20) + [1 + rng.uniform(-1e-3, 1e-3) for _ in range(100)]),
        "cdf": (cdf, uniform(-10, 10)),
        "pdf": (lambda x: exp(-x * x / 2) / sqrt(2 * pi), uniform(-10, 10)),
        "inv": (inv, uniform(1e-12, 1 - 1e-12) + tails + [1 - t for t in tails]),
    }
    path = Path(__file__).resolve().parent.parent / "tests" / "data" / "math_reference.txt"
    with path.open("w") as file:
        for name, (function, arguments) in cases.items():
            for x in arguments:
                file.write(f"{name} {x!r} {mp.nstr(function(mpf(x)), 20)}\n")


if __name__ == "__main__":
    main()
