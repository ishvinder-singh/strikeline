"""Checks that each library includes only the libraries below it, and that none outgrows its size limit."""

import re
import sys
from pathlib import Path

SOURCE = Path(__file__).resolve().parent.parent / "src"

# Library: (libraries it may include, limit in lines of code)
RULES = {
    "base": (set(), 900),
    "protocol": ({"base"}, 600),
    "book": ({"base"}, 400),
    "exchange": ({"base", "protocol", "book", "journal"}, 1400),
    "feed": ({"base", "protocol", "book"}, 450),
    "pricing": ({"base"}, 700),
    "journal": ({"base"}, 700),
    "world": ({"base", "protocol", "book", "exchange", "pricing", "journal"}, 900),
    "maker": ({"base", "protocol", "book", "feed", "pricing", "journal"}, 2500),
    "live": ({"base", "protocol", "book", "exchange", "feed", "pricing", "journal", "maker", "world"}, 2000),
    "bypass": ({"base", "protocol", "journal", "live", "bpf"}, 400),
    "view": ({"base", "protocol", "feed", "pricing", "journal", "maker", "world", "sim"}, 1000),
    "sim": ({"base", "protocol", "book", "exchange", "feed", "pricing", "journal", "maker", "world"}, 2000),
}


def lines_of_code(text):
    return sum(1 for line in text.splitlines() if line.strip() and not line.strip().startswith("//"))


def main():
    errors = []
    for folder in sorted(p for p in SOURCE.iterdir() if p.is_dir()):
        library = folder.name
        if library not in RULES:
            errors.append(f"src/{library} has no rule in {Path(__file__).name}")
            continue
        allowed, limit = RULES[library]
        size = 0
        for path in sorted(folder.rglob("*.*")):
            text = path.read_text()
            size += lines_of_code(text)
            for used in re.findall(r'^#include "(\w+)/', text, re.M):
                if used != library and used not in allowed:
                    errors.append(f"{path.relative_to(SOURCE)} must not include {used}")
        print(f"{library}: {size} of {limit} lines")
        if size > limit * 1.25:
            errors.append(f"src/{library} is more than 25% over its limit")
    print("\n".join(errors), file=sys.stderr)
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())
