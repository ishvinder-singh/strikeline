"""Writes tests/data/svi_reference.txt: 200 noisy volatility curves, and how close an SVI curve can come to each.

Run: uv run --project analysis analysis/make_svi_reference.py

Each curve is one line: the least weighted mean of the squared errors that SciPy has found, then k, variance and weight
of each point. For a given m and sigma, a linear solver finds the other three parameters: with y = (k - m) / sigma and
z = sqrt(y^2 + 1), the curve is w = a + right * (z + y) / 2 + left * (z - y) / 2, where right / sigma and left / sigma
are the slopes of the wings, between 0 and 2. The global search of "differential_evolution" is over m and sigma alone.
"""

from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

import numpy as np
from scipy.optimize import differential_evolution, least_squares, lsq_linear, nnls

CURVES = 200
STRIKES = 33
BOUNDS = [(-1, 1), (np.log(0.005), np.log(2))]


def svi(k, a, b, rho, m, sigma):
    return a + b * (rho * (k - m) + np.sqrt((k - m) ** 2 + sigma**2))


def random_points(seed):
    """As in the market: a curve, on half of the inputs with a bump that SVI cannot follow, and noise."""
    rng = np.random.default_rng(seed)
    years = rng.uniform(0.02, 0.52)
    k = (np.arange(STRIKES) - STRIKES // 2) * 0.0125
    middle = rng.uniform(0.12, 0.32) ** 2 * years
    b, rho = middle * rng.uniform(0.8, 2.8), rng.uniform(-0.8, -0.1)
    m, sigma = rng.uniform(-0.05, 0.05), rng.uniform(0.05, 0.2)
    a = max(0, middle - svi(0, 0, b, rho, m, sigma))
    volatility = np.sqrt(svi(k, a, b, rho, m, sigma) / years)
    if seed % 2 == 1:
        volatility += 0.01 * np.tanh(k / 0.1)
    volatility *= 1 + rng.choice([0.0025, 0.01]) * rng.standard_normal(STRIKES)
    variance = volatility**2 * years
    # The square of vega / (2 * volatility * years), without the factors that all points share.
    d1 = -k / np.sqrt(variance) + np.sqrt(variance) / 2
    weight = np.exp(-(d1**2)) / volatility**2
    return k, variance, weight / weight.sum()


def solve(seed):
    k, variance, weight = random_points(seed)
    root = np.sqrt(weight)

    def best_at(x):
        y = (k - x[0]) / np.exp(x[1])
        z = np.sqrt(y * y + 1)
        columns = np.column_stack((np.ones(STRIKES), (z + y) / 2, (z - y) / 2))
        solution, error = nnls(columns * root[:, None], variance * root)
        if max(solution[1:]) > 2 * np.exp(x[1]):  # "nnls" has no upper bounds, but is faster
            bounds = (0, (np.inf, 2 * np.exp(x[1]), 2 * np.exp(x[1])))
            bounded = lsq_linear(columns * root[:, None], variance * root, bounds, method="bvls")
            return bounded.x, np.sqrt(2 * bounded.cost)
        return solution, error

    result = differential_evolution(
        lambda x: best_at(x)[1] ** 2, BOUNDS, rng=seed, popsize=20, tol=1e-10, atol=0, maxiter=400
    )
    m, sigma = result.x[0], np.exp(result.x[1])
    (a, right, left), _ = best_at(result.x)
    b, rho = (right + left) / 2 / sigma, (right - left) / (right + left)
    if b * (1 + abs(rho)) > 1.99:  # the search below does not know this bound
        return result.fun, np.column_stack((k, variance, weight)).ravel()

    # A search from there in all five parameters at once must not find anything better.
    scale = variance.max()
    polished = least_squares(
        lambda x: (svi(k, x[0] * scale, x[1] * scale, *x[2:]) - variance) * root / scale,
        np.clip((a / scale, b / scale, rho, m, sigma), (0, 0, -1, -1, 0.005), (1, np.inf, 1, 1, 2)),
        bounds=((0, 0, -1, -1, 0.005), (1, np.inf, 1, 1, 2)),
        x_scale=(0.1, 1, 0.1, 0.01, 0.01),
        xtol=1e-14,
        ftol=1e-14,
        gtol=1e-14,
    )
    error = 2 * polished.cost * scale**2
    assert error > result.fun * 0.9999, f"curve {seed}: {result.fun} is not the least error, {error} is less"
    return min(result.fun, error), np.column_stack((k, variance, weight)).ravel()


def main():
    path = Path(__file__).resolve().parent.parent / "tests" / "data" / "svi_reference.txt"
    with ProcessPoolExecutor(4) as pool, path.open("w") as file:
        for error, points in pool.map(solve, range(CURVES)):
            file.write(f"{error:.10g} " + " ".join(f"{x:.12g}" for x in points) + "\n")


if __name__ == "__main__":
    main()
