"""Writes tests/data/pricing_reference.txt: 10,000 options, valued with SciPy.

Run: uv run --project analysis analysis/make_pricing_reference.py

Each line has the future, strike, days to expiry and volatility, then the values of call and put, the call's delta,
gamma and vega.
"""

from itertools import product
from math import log, sqrt
from pathlib import Path

from scipy.special import ndtr
from scipy.stats import norm

FUTURES = [50_000, 380_025, 500_025, 512_375, 2_000_000]
MONEYNESS = [0.5, 0.6, 0.7, 0.8, 0.85, 0.9, 0.93, 0.96, 0.98, 0.99, 1.0, 1.01, 1.02, 1.04, 1.07, 1.1, 1.2, 1.4, 1.7, 2.0]
DAYS = [1, 2, 7, 14, 30, 60, 90, 180, 365, 1000]
VOLATILITIES = [0.01, 0.05, 0.1, 0.15, 0.18, 0.2, 0.3, 0.5, 1.0, 3.0]


def main():
    path = Path(__file__).resolve().parent.parent / "tests" / "data" / "pricing_reference.txt"
    with path.open("w") as file:
        for future, moneyness, days, volatility in product(FUTURES, MONEYNESS, DAYS, VOLATILITIES):
            strike = round(future * moneyness / 10) * 10
            years = days / 365
            deviation = volatility * sqrt(years)
            d1 = log(future / strike) / deviation + deviation / 2
            d2 = d1 - deviation
            results = (
                future * ndtr(d1) - strike * ndtr(d2),
                strike * ndtr(-d2) - future * ndtr(-d1),
                ndtr(d1),
                norm.pdf(d1) / (future * deviation),
                future * norm.pdf(d1) * sqrt(years),
            )
            # Some C++ libraries refuse to read numbers too small for a normal double.
            numbers = " ".join(f"{x:.14g}" if x > 1e-300 else "0" for x in results)
            file.write(f"{future} {strike} {days} {volatility} {numbers}\n")


if __name__ == "__main__":
    main()
