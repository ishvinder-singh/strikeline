"""Calculates how well the market maker did, from the journal alone. Uses only the standard library.

  python3 results.py FILE   prints the same numbers as sl_sim --results
"""

import configparser
import json
import math
import sys
from pathlib import Path

from journal import Journal

MAKER, TAKERS = 1, 2
BUY = 0
DELETE_ALL = 4
FUTURE_TICK = 50
QUOTING = 6  # a state of the market maker
HOT_PATH = "hot path"  # the part that follows the future


class Options:
    """The options of a run and their true values."""

    def __init__(self, world):
        numbers = {key: [float(v) for v in value.split(",")] for key, value in world.items() if is_numbers(value)}
        self.bumped = world["surface_shape"] == "bumped"
        self.factor = 1.0
        self.contracts = []  # strike, years, curve, whether it is a call
        start, steps = int(world["start_price"]), [int(s) for s in numbers["strike_step"]]
        centre = (start + steps[0] // 2) // steps[0] * steps[0]
        half = int(world["strikes"]) // 2
        self.years = [days / 365 for days in numbers["expiry_days"]]
        for i, (days, step) in enumerate(zip(numbers["expiry_days"], steps, strict=True)):
            for j in range(-half, half + 1):
                for is_call in (True, False):
                    self.contracts.append((centre + j * step, days / 365, numbers[f"surface_{i + 1}"], is_call))

    def volatility_errors(self, future, expiry, curve):
        """At each strike, in percentage points."""
        for strike, years, true_curve, is_call in self.contracts:
            if is_call and years == self.years[expiry]:
                k = math.log(strike / future)
                found = math.sqrt(svi(curve, k) / years)
                yield 100 * abs(found - math.sqrt(self._variance(true_curve, years, k) / years))

    def values(self, future):
        """In the order of the IDs, which start at 1."""
        return [None] + [self._value(future, *contract) for contract in self.contracts]

    def _value(self, future, strike, years, curve, is_call):
        k = math.log(strike / future)
        deviation = math.sqrt(self._variance(curve, years, k))
        d1 = -k / deviation + deviation / 2
        d2 = d1 - deviation
        if is_call:
            return future * normal(d1) - strike * normal(d2)
        return strike * normal(-d2) - future * normal(-d1)

    def _variance(self, curve, years, k):
        variance = self.factor * svi(curve, k)
        if self.bumped:
            variance = (math.sqrt(variance / years) + 0.01 * math.tanh(k / 0.1)) ** 2 * years
        return variance


def svi(curve, k):
    a, b, rho, m, sigma = curve
    return a + b * (rho * (k - m) + math.hypot(k - m, sigma))


def is_numbers(text):
    try:
        return bool([float(v) for v in text.split(",")])
    except ValueError:
        return False


def normal(x):
    return math.erfc(-x / math.sqrt(2)) / 2


def edge(buys, value, price):
    """What one contract gains."""
    return value - price if buys else price - value


def calculate(journal):
    config = configparser.ConfigParser()
    config.read_string(journal.config)
    options = Options(config["world"])
    duration = parse_time(config["world"]["duration"])
    result = dict.fromkeys(
        ["ordinary_trades", "ordinary_contracts", "ordinary_edge", "sniper_trades", "sniper_contracts", "sniper_edge"], 0
    )
    result |= {"sent_sides": 0, "rejected_sides": 0, "fits": 0, "rejected_fits": 0}
    vol_errors = []
    result |= {"hedge_contracts": 0, "hedge_ticks": 0, "gaps": 0, "gaps_while_quoting": 0}
    result |= {"duration": duration, "sides": 2 * len(options.contracts)}
    result |= {"live_time": 0, "good_live_time": 0}
    future, values = None, None
    quotes = {}  # (option, whether it buys): price
    stale = set()
    episodes, hits, start, is_hit = [], 0, None, False
    now = 0
    is_quoting = False

    def is_stale(quote):
        return edge(quote[1], values[quote[0]], quotes[quote]) < 0

    for record in journal:
        fields = record.fields
        if record.name == "RequestHandled" and fields["participant"] == MAKER and fields["reject_reason"] == 0:
            result["rejected_sides"] += fields["rejected_sides"]
        result["live_time"] += (record.time - now) * len(quotes)
        result["good_live_time"] += (record.time - now) * (len(quotes) - len(stale))
        now = record.time
        if record.name in ("FutureMove", "SurfaceChange"):
            if record.name == "FutureMove":
                future = fields["new_value"]
            else:
                options.factor = fields["factor"]
            if future is not None:
                values = options.values(future)
            stale = {quote for quote in quotes if is_stale(quote)}
        elif record.name == "QuoteChange" and fields["participant"] == MAKER:
            quote = (fields["instrument"], fields["side"] == BUY)
            quotes.pop(quote, None)
            stale.discard(quote)
            if fields["order_id"] != 0:
                quotes[quote] = fields["price"]
                if is_stale(quote):
                    stale.add(quote)
        elif record.name == "QuoteSent":
            result["sent_sides"] += (fields["bid_qty"] > 0) + (fields["ask_qty"] > 0)
        elif record.name == "FitDone":
            result["fits"] += 1
            result["rejected_fits"] += fields["outcome"] != 0
        elif record.name == "CurveAccepted":
            curve = [fields[name] for name in ("a", "b", "rho", "m", "sigma")]
            vol_errors += options.volatility_errors(future, fields["expiry"], curve)
        elif record.name == "MakerStateChange":
            is_quoting = fields["state"] == QUOTING
        elif record.name == "GapOpened" and record.actor == HOT_PATH:
            result["gaps"] += 1
            result["gaps_while_quoting"] += is_quoting
        elif record.name in ("ProtectionActed", "ConnectionChange", "EpochStarted") or (
            record.name == "RequestHandled"
            and (fields["participant"], fields["message_type"], fields["reject_reason"]) == (MAKER, DELETE_ALL, 0)
        ):
            quotes.clear()
            stale.clear()
        elif record.name == "MatchMade":
            aggressor_buys, qty, price = fields["incoming_side"] == BUY, fields["qty"], fields["price"]
            if fields["incoming_participant"] == MAKER:
                result["hedge_contracts"] += qty
                result["hedge_ticks"] -= edge(aggressor_buys, future, price) / FUTURE_TICK * qty
            elif fields["resting_participant"] == MAKER:
                kind = "ordinary" if fields["incoming_participant"] == TAKERS else "sniper"
                result[f"{kind}_trades"] += 1
                result[f"{kind}_contracts"] += qty
                result[f"{kind}_edge"] += edge(not aggressor_buys, values[fields["instrument"]], price) * qty
                is_hit |= kind == "sniper"
        if stale and start is None:
            start, is_hit = now, False
        elif not stale and start is not None:
            episodes.append(now - start)
            hits += is_hit
            start = None
    result["live_time"] += (duration - now) * len(quotes)
    result["good_live_time"] += (duration - now) * (len(quotes) - len(stale))
    if start is not None:
        episodes.append(duration - start)
        hits += is_hit

    result |= {"mean_vol_error": sum(vol_errors) / len(vol_errors) if vol_errors else 0.0}
    result |= {"largest_vol_error": max(vol_errors, default=0.0)}
    episodes.sort()
    result |= {"stale_time": sum(episodes), "episodes": len(episodes), "hit_episodes": hits}
    for name, percent in (("median_episode", 50), ("p99_episode", 99), ("longest_episode", 100)):
        # The smallest length that at least this share does not exceed.
        result[name] = episodes[(len(episodes) * percent + 99) // 100 - 1] if episodes else 0
    return result


def parse_time(text):
    """Like "60s" or "310ms", in nanoseconds."""
    for unit, factor in (("ns", 1), ("us", 10**3), ("ms", 10**6), ("s", 10**9)):
        if text.endswith(unit):
            return int(text.removesuffix(unit)) * factor
    raise ValueError(f"not a time: {text}")


if __name__ == "__main__":
    print(json.dumps(calculate(Journal(Path(sys.argv[1]).read_bytes()))))
