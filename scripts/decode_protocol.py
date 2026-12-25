"""Decodes recorded messages with the layouts in docs/protocol.md, and compares the result with the C++ decoder.

  decode_protocol.py DIRECTORY         reads messages.bin and messages.txt from there
  decode_protocol.py --record PROGRAM  first lets PROGRAM, the exchange tests, write them; random tests run one seed

This program takes every offset, type and size from the tables of the document, so a difference means that the document
or the C++ code is wrong.
"""

import os
import re
import struct
import subprocess
import sys
import tempfile
from dataclasses import dataclass
from pathlib import Path

DOCUMENT = Path(__file__).resolve().parent.parent / "docs" / "protocol.md"
FORMATS = {"u8": "B", "u16": "H", "u32": "I", "u64": "Q", "i32": "i"}


@dataclass
class Layout:
    name: str
    type: int | None
    size: int
    fields: list  # (offset, format character, name)

    def values(self, data):
        if len(data) < self.size:
            raise ValueError(f"{self.name}: {len(data)} of {self.size} bytes")
        return [(name, struct.unpack_from("<" + code, data, offset)[0]) for offset, code, name in self.fields]


def read_layouts(text):
    """Finds "`Name`, type 5, 40 bytes" or "### Name, 16 bytes" and the table that follows."""
    layouts, waiting, table = [], [], None
    for line in text.splitlines():
        if line.startswith("|"):
            cells = [c.strip().strip("`") for c in line.strip("|").split("|")]
            if cells[:3] == ["Offset", "Type", "Field"]:
                table, waiting = waiting, []
            elif table and cells[0].isdigit():
                for layout in table:
                    layout.fields.append((int(cells[0]), FORMATS[cells[1]], cells[2]))
            continue
        table = None
        for name, kind, size in re.findall(r"(?:`|^### )(\w+)`?, (?:type (\d+), )?(\d+) bytes", line):
            layouts.append(Layout(name, int(kind) if kind else None, int(size), []))
            waiting.append(layouts[-1])
        if "the header alone" in line:
            waiting.pop()
    if waiting:
        raise ValueError(f"no table for {[layout.name for layout in waiting]}")
    return layouts


def check_no_holes(layout, start):
    end = start
    for offset, code, name in layout.fields:
        if offset != end:
            raise ValueError(f"{layout.name}.{name} starts at {offset}, but the field before it ends at {end}")
        end += struct.calcsize("<" + code)
    if end != layout.size:
        raise ValueError(f"the fields of {layout.name} end at {end}, but its size is {layout.size}")


class Decoder:
    def __init__(self, text):
        market_data, order_entry = text.split("\n## Order entry\n")
        feed = read_layouts(market_data)
        orders = read_layouts(order_entry)
        for layout in feed:
            check_no_holes(layout, 0)
        for layout in orders:
            check_no_holes(layout, 0 if layout.name in ("Header", "QuoteEntry") else 16)
        self.packet_header = feed[0]
        # The type of a feed message stands in the "Meaning" column of its table.
        numbers = map(int, re.findall(r"^\| 2 \| `u8` \| `type` \| (\d+) \|$", market_data, re.M))
        self.feed = dict(zip(numbers, feed[1:], strict=True))
        self.header = next(layout for layout in orders if layout.name == "Header")
        self.entry = next(layout for layout in orders if layout.name == "QuoteEntry")
        self.orders = {layout.type: layout for layout in orders if layout.type is not None}

    @staticmethod
    def line(name, values, leave_out=()):
        for field, value in values:
            if field == "zero" and value != 0:
                raise ValueError(f"{name}: a reserved field is {value}")
        return " ".join([name] + [f"{f}={v}" for f, v in values if f != "zero" and f not in leave_out])

    def packet(self, data):
        values = self.packet_header.values(data)
        header = dict(values)
        if header["length"] != len(data):
            raise ValueError("wrong packet length")
        yield self.line("PacketHeader", values)
        rest = data[self.packet_header.size :]
        for _ in range(header["msg_count"]):
            layout = self.feed[rest[2]]
            values = layout.values(rest)
            if dict(values)["size"] != layout.size:
                raise ValueError(f"{layout.name}: wrong size")
            yield self.line(layout.name, values, leave_out=("size", "type"))
            rest = rest[layout.size :]
        if rest:
            raise ValueError("bytes after the last message")

    def message(self, data):
        header = self.header.values(data)
        layout = self.orders[dict(header)["type"]]
        values = header + layout.values(data)
        line = self.line(layout.name, values)
        rest = data[layout.size :]
        count = dict(values).get("entry_count", 0)
        if layout.name == "MassQuote":
            yield line
            for _ in range(count):
                yield self.line("QuoteEntry", self.entry.values(rest))
                rest = rest[self.entry.size :]
        elif layout.name == "MassQuoteAck":
            yield f"{line} status={','.join(map(str, rest[:count]))}"
            if any(rest[count:]) or len(rest) != (count + 7) // 8 * 8:
                raise ValueError("MassQuoteAck: wrong padding")
            rest = b""
        else:
            yield line
        if rest or dict(header)["length"] != len(data):
            raise ValueError(f"{layout.name}: wrong length")


def main():
    if sys.argv[1] != "--record":
        return compare(Path(sys.argv[1]))
    with tempfile.TemporaryDirectory() as directory:
        environment = os.environ | {"SL_MESSAGE_DUMP": directory, "SL_SEED": "1"}
        subprocess.run([sys.argv[2]], env=environment, stdout=subprocess.DEVNULL, check=True)
        return compare(Path(directory))


def compare(directory):
    decoder = Decoder(DOCUMENT.read_text())
    data = (directory / "messages.bin").read_bytes()
    expected = (directory / "messages.txt").read_text().splitlines()
    position = lines = 0
    seen = set()
    while position < len(data):
        kind, length = struct.unpack_from("<BI", data, position)
        body = data[position + 5 : position + 5 + length]
        position += 5 + length
        for line in decoder.packet(body) if kind == 0 else decoder.message(body):
            if lines >= len(expected) or line != expected[lines]:
                print(f"line {lines + 1}\n  C++:    {expected[lines : lines + 1]}\n  Python: {line}", file=sys.stderr)
                return 1
            seen.add(line.split(" ", 1)[0])
            lines += 1
    names = {layout.name for layout in [*decoder.feed.values(), *decoder.orders.values()]}
    print(f"{lines} lines agree")
    if lines != len(expected) or names - seen:
        print(f"{len(expected)} lines expected; never seen: {sorted(names - seen)}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
