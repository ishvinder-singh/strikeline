"""Turns the prices of a stock into moves of the future, one file for each window of time.

  python3 moves_from_itch.py FILE SYMBOL DIRECTORY [--start 10:00] [--windows 20] [--seconds 60]
    [--widest CENTS]

FILE is a day of Nasdaq TotalView-ITCH 5.0, compressed with gzip, as on https://emi.nasdaq.com/ITCH/. With "-", it comes
from the standard input, and the program stops reading after the last window:

  curl URL | python3 moves_from_itch.py - SPY moves

The future follows the middle between the best bid and ask that Nasdaq shows. Each window begins at the future's usual
start price. The future moves to the nearest price of its own as soon as the stock has moved by a tick of the future.
On a small exchange, the best prices are often far apart, and the middle flickers although the stock is still. With
--widest, the middle counts only while they are at most so many cents apart.

Use the files as world.moves_file. The data belongs to Nasdaq, so this repository does not contain any.
"""

import argparse
import gzip
import statistics
import struct
import sys
from pathlib import Path

START_PRICE = 500_025  # price units, as in the scenarios
TICK = 50
SECOND = 10**9
CHUNK = 1 << 20  # bytes

# What follows the type, the number of the stock, a tracking number and the time.
BODY = 11
ADD = struct.Struct(">QcI8xI")  # order, side, shares, price
CHANGE = struct.Struct(">QI")  # order, shares that are gone
DELETE = struct.Struct(">Q")
REPLACE = struct.Struct(">QQII")  # old order, new order, shares, price


def messages_of(stream, symbol):
    """Yields the messages about one stock. In the file, each has its length in two bytes in front of it. On each day,
    every stock gets a number, which a message of type R announces."""
    name = symbol.ljust(8).encode()
    number = None
    rest = b""
    while chunk := stream.read(CHUNK):
        data = rest + chunk
        place = 0
        while place + 2 <= len(data):
            begin = place + 2
            end = begin + (data[place] << 8 | data[place + 1])
            if end > len(data):
                break
            if data[begin + 1 : begin + 3] == number:
                yield data[begin:end]
            elif data[begin] == ord("R") and data[begin + BODY : begin + BODY + 8] == name:
                number = data[begin + 1 : begin + 3]
            place = end
        rest = data[place:]


class Book:
    """The orders of one stock."""

    def __init__(self):
        self._orders = {}  # number: [side, price, shares]
        self._shares = {b"B": {}, b"S": {}}  # by price
        self._best = {b"B": None, b"S": None}

    def apply(self, message):
        kind = message[:1]
        if kind in (b"A", b"F"):
            self._add(*ADD.unpack_from(message, BODY))
        elif kind in (b"E", b"C", b"X"):
            self._remove(*CHANGE.unpack_from(message, BODY))
        elif kind == b"D":
            [order] = DELETE.unpack_from(message, BODY)
            self._remove(order, self._orders[order][2])
        elif kind == b"U":
            old, new, shares, price = REPLACE.unpack_from(message, BODY)
            side, _, left = self._orders[old]
            self._remove(old, left)
            self._add(new, side, shares, price)

    def middle(self, widest):
        """Twice the middle, so that it is a whole number. None if there is none, or if the prices are further apart."""
        bid, ask = self._best[b"B"], self._best[b"S"]
        return bid + ask if bid is not None and ask is not None and 0 < ask - bid <= widest else None

    def _add(self, order, side, shares, price):
        self._orders[order] = [side, price, shares]
        prices = self._shares[side]
        prices[price] = prices.get(price, 0) + shares
        best, better = self._best[side], max if side == b"B" else min
        self._best[side] = price if best is None else better(best, price)

    def _remove(self, order, shares):
        entry = self._orders[order]
        side, price, _ = entry
        entry[2] -= shares
        if entry[2] == 0:
            del self._orders[order]
        prices = self._shares[side]
        prices[price] -= shares
        if prices[price] == 0:
            del prices[price]
            if price == self._best[side]:
                better = max if side == b"B" else min
                self._best[side] = better(prices, default=None)


def convert(stream, symbol, start, windows, length, widest=float("inf")):
    """Returns the moves of each window, as pairs of the time since its start and the new price. Times are in
    nanoseconds, and `start` counts from midnight. `widest` is in units of 1/10,000 dollar."""
    book = Book()
    result = []
    middle = first = value = None
    for message in messages_of(stream, symbol):
        time = int.from_bytes(message[5:11], "big") - start
        while time >= len(result) * length:
            if len(result) == windows:
                return result
            if middle is None:
                raise ValueError(f"{symbol} has no price at the start of window {len(result) + 1}")
            first, value = middle, START_PRICE
            result.append([])
        book.apply(message)
        middle = book.middle(widest) or middle
        if result:
            price = START_PRICE * middle / first
            if abs(price - value) >= TICK:
                value = round((price - START_PRICE) / TICK) * TICK + START_PRICE
                result[-1].append((time - (len(result) - 1) * length, value))
    raise ValueError(f"the file ends before the last window, or has no stock {symbol}")


def main():
    parser = argparse.ArgumentParser(usage=__doc__)
    parser.add_argument("file")
    parser.add_argument("symbol")
    parser.add_argument("directory", type=Path)
    parser.add_argument("--start", default="10:00")
    parser.add_argument("--windows", type=int, default=20)
    parser.add_argument("--seconds", type=int, default=60)
    parser.add_argument("--widest", type=int, metavar="CENTS")
    options = parser.parse_args()
    hours, minutes = map(int, options.start.split(":"))
    start = (hours * 60 + minutes) * 60 * SECOND

    with gzip.open(sys.stdin.buffer if options.file == "-" else options.file) as stream:
        widest = float("inf") if options.widest is None else options.widest * 100
        windows = convert(stream, options.symbol, start, options.windows, options.seconds * SECOND, widest)
    options.directory.mkdir(parents=True, exist_ok=True)
    for i, moves in enumerate(windows):
        lines = [f"{time}ns, {value}\n" for time, value in moves]
        (options.directory / f"{i + 1}.csv").write_text("".join(lines))
        values = [START_PRICE, *(value for _, value in moves)]
        sizes = [abs(new - old) for old, new in zip(values, values[1:])]
        mean = f", {statistics.fmean(sizes):.0f} price units on average" if sizes else ""
        print(f"window {i + 1}: {len(moves) / options.seconds:.1f} moves per second{mean}")


if __name__ == "__main__":
    main()
