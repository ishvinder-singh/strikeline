"""Checks that the Python reader finds the same in a journal as the C++ code.

  check_journal_reader.py PROGRAM           lets PROGRAM, the journal tests, write a journal, and reads it
  check_journal_reader.py --update PROGRAM  also stores the current format in analysis/journal_format.json
"""

import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ANALYSIS = Path(__file__).resolve().parent.parent / "analysis"
sys.path.insert(0, str(ANALYSIS))

from journal import FORMAT_FILE, Journal  # noqa: E402


def same(line, record):
    """Numbers may be written in different ways, such as 1e-05 and 0.00001."""
    words, expected = str(record).split(" "), line.split(" ")
    if len(words) != len(expected):
        return False
    for word, other in zip(words, expected):
        name, _, value = word.partition("=")
        other_name, _, other_value = other.partition("=")
        if name != other_name or (value != other_value and float(value) != float(other_value)):
            return False
    return True


def main():
    program = sys.argv[-1]
    with tempfile.TemporaryDirectory() as directory:
        environment = os.environ | {"SL_JOURNAL_DUMP": directory}
        subprocess.run([program], env=environment, stdout=subprocess.DEVNULL, check=True)
        files = Path(directory)
        format_text = (files / "format.json").read_text()
        if "--update" in sys.argv:
            FORMAT_FILE.write_text(format_text)
        if not FORMAT_FILE.exists() or FORMAT_FILE.read_text() != format_text:
            sys.exit(f"{FORMAT_FILE.name} is out of date; run this script with --update")
        lines = (files / "sample.txt").read_text().splitlines()
        records = list(Journal((files / "sample.journal").read_bytes()))
    for line, record in zip(lines, records, strict=True):
        if not same(line, record):
            sys.exit(f"C++:    {line}\nPython: {record}")
    missing = {layout["name"] for layout in json.loads(format_text)["records"].values()} - {r.name for r in records}
    if missing:
        sys.exit(f"the sample has no record of the types {sorted(missing)}")
    print(f"{len(records)} records agree")


if __name__ == "__main__":
    main()
