"""Checks that analysis/moves_from_itch.py finds the moves in a small file made by hand, and that sl_sim replays them.

  check_moves.py SL_SIM
"""

import gzip
import io
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "analysis"))

import moves_from_itch  # noqa: E402
from journal import Journal  # noqa: E402

MILLISECOND = 10**6
START = 10 * 3600 * 1000 * MILLISECOND  # 10:00
STOCK, OTHER = 7, 8  # the numbers of the two stocks on this day


def message(kind, stock, milliseconds, layout="", *fields):
    """`milliseconds` counts from 10:00."""
    time = (START + milliseconds * MILLISECOND).to_bytes(6, "big")
    text = kind.encode() + struct.pack(">HH", stock, 0) + time + struct.pack(">" + layout, *fields)
    return len(text).to_bytes(2, "big") + text


def directory(stock, name):
    return message("R", stock, -9000, "8s20x", name.ljust(8).encode())


def add(stock, milliseconds, order, side, shares, dollars, kind="A"):
    attribution = b"MMID" if kind == "F" else b""
    price = round(dollars * 10_000)
    layout = f"QcI8sI{len(attribution)}s"
    return message(kind, stock, milliseconds, layout, order, side.encode(), shares, b"", price, attribution)


def replace(milliseconds, old, new, dollars):
    return message("U", STOCK, milliseconds, "QQII", old, new, 100, round(dollars * 10_000))


# One cent of a stock at 100 dollars is one tick of the future.
DAY = [
    directory(OTHER, "ABCD"),
    directory(STOCK, "ABC"),
    add(STOCK, -8000, 1, "B", 100, 99.99),
    add(STOCK, -8000, 2, "S", 100, 100.01, kind="F"),
    add(OTHER, -7000, 3, "B", 100, 100.00),
    # Half a cent is not enough.
    add(STOCK, 1, 4, "B", 50, 100.00),
    # While nobody sells, there is no middle.
    message("E", STOCK, 2, "QIQ", 2, 100, 0),
    add(STOCK, 3, 5, "S", 200, 100.02),  # up by one tick
    message("X", STOCK, 4, "QI", 4, 20),
    # The rest of the order. Half a cent back is not enough either.
    message("C", STOCK, 5, "QIQcI", 4, 30, 0, b"Y", 1_000_100),
    replace(6, 5, 6, 100.01),  # down by one tick
    # A bid above the ask says nothing.
    replace(7, 1, 7, 100.03),
    message("D", STOCK, 8, "Q", 6),
    add(STOCK, 9, 8, "S", 100, 100.05),  # up by four ticks at once
    # The second file begins at the start price again, now for 100.04 dollars.
    replace(1500, 8, 9, 100.09),
    add(STOCK, 2000, 10, "S", 100, 100.04),
]
EXPECTED = [
    [(3 * MILLISECOND, 500_075), (6 * MILLISECOND, 500_025), (9 * MILLISECOND, 500_225)],
    [(500 * MILLISECOND, 500_125)],
]


def convert(day, name="ABC", **options):
    stream = io.BytesIO(b"".join(day))
    return moves_from_itch.convert(stream, name, START, windows=2, length=1000 * MILLISECOND, **options)


def fails(*arguments):
    try:
        convert(*arguments)
    except ValueError:
        return True
    return False


def replayed(program, path):
    """The moves in the journal of a simulation that gets this file."""
    journal = path.with_suffix(".journal")
    settings = [f"world.moves_file={path}", "world.duration=1s", f"sim.journal={journal}"]
    arguments = [word for setting in settings for word in ("--set", setting)]
    subprocess.run([program, "scenarios/base.ini", *arguments], cwd=ROOT, stdout=subprocess.DEVNULL, check=True)
    moves = [record for record in Journal(journal.read_bytes()) if record.name == "FutureMove"]
    return [(record.time, record.fields["new_value"]) for record in moves if record.time > 0]


def main():
    program = Path(sys.argv[1]).resolve()
    for size in (moves_from_itch.CHUNK, 7):  # with 7 bytes at a time, every message comes in pieces
        moves_from_itch.CHUNK = size
        found = convert(DAY)
        if found != EXPECTED:
            sys.exit(f"expected {EXPECTED}\nfound    {found}")
    # At the only move of the second file, the prices are six cents apart.
    if convert(DAY, widest=600) != EXPECTED or convert(DAY, widest=599) != [EXPECTED[0], []]:
        sys.exit("the limit for the distance of the prices does not work")
    if not fails(DAY[:-1]) or not fails(DAY, "XYZ"):
        sys.exit("a file that ends too early or does not have the stock is no error")

    with tempfile.TemporaryDirectory() as name:
        day = Path(name) / "day.gz"
        day.write_bytes(gzip.compress(b"".join(DAY)))
        script = [sys.executable, ROOT / "analysis/moves_from_itch.py", day, "ABC", name]
        options = ["--start", "10:00", "--windows", "2", "--seconds", "1"]
        subprocess.run([*script, *options], stdout=subprocess.DEVNULL, check=True)
        for i, moves in enumerate(EXPECTED):
            found = replayed(program, Path(name) / f"{i + 1}.csv")
            if found != moves:
                sys.exit(f"the simulator replays {found} instead of {moves}")
    print(f"{sum(map(len, EXPECTED))} moves agree")


if __name__ == "__main__":
    main()
