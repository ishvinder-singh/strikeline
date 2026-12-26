"""Reads journals. The layouts come from journal_format.json, which the C++ code generates.

python3 journal.py FILE   prints every record
"""

import json
import struct
import sys
from dataclasses import dataclass
from pathlib import Path

FORMAT_FILE = Path(__file__).resolve().parent / "journal_format.json"


@dataclass
class Record:
    time: int  # nanoseconds
    actor: str
    number: int  # counts the records of the actor
    name: str
    fields: dict

    def __str__(self):
        fields = "".join(f" {name}={value}" for name, value in self.fields.items())
        return f"{self.time} {self.actor} #{self.number} {self.name}{fields}"


class Journal:
    def __init__(self, data):
        format = json.loads(FORMAT_FILE.read_text())
        header = struct.Struct(format["header"])
        magic, version, self.program, config_length, self.seed, commit = header.unpack_from(data)
        if magic.decode("latin-1") != format["magic"] or version != format["version"]:
            raise ValueError("not a journal of this version")
        self.commit = commit.rstrip(b"\0").decode()
        start = header.size + config_length
        self.config = data[header.size : start].decode()
        self._data = data
        self._start = start
        self._record = struct.Struct(format["record"])
        self._actors = format["actors"]
        self._layouts = {}
        for number, record in format["records"].items():
            fields = [(name, struct.Struct("<" + code), offset) for name, code, offset in record["fields"]]
            self._layouts[int(number)] = (record["name"], fields)

    def __len__(self):
        return (len(self._data) - self._start) // self._record.size

    def __iter__(self):
        end = self._start + len(self) * self._record.size
        for time, type, actor, number, body in self._record.iter_unpack(self._data[self._start : end]):
            name, fields = self._layouts[type]
            values = {field: code.unpack_from(body, offset)[0] for field, code, offset in fields}
            yield Record(time, self._actors[str(actor)], number, name, values)


def feed_packets(data):
    """Yields the number of the stream and the bytes of each packet of the feed in a wire log. src/live/wire_log.h
    describes the format."""
    header = struct.Struct(json.loads(FORMAT_FILE.read_text())["header"])
    place = header.size + header.unpack_from(data)[3]  # the settings
    entry = struct.Struct("<qIHBB")
    cell = 64
    feed_packet = 2
    while place + entry.size <= len(data):
        _, _, size, kind, stream = entry.unpack_from(data, place)
        start = place + entry.size
        if kind == feed_packet:
            yield stream, data[start : start + size]
        place += -(-(entry.size + size) // cell) * cell


if __name__ == "__main__":
    for record in Journal(Path(sys.argv[1]).read_bytes()):
        print(record)
