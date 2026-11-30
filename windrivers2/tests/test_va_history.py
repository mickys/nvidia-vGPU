#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""tools/va_history.py against a history built to the layout the miniport
asserts in osvgpu_wddm_va_history.inc."""
import contextlib
import io
import struct
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import va_history

CAPACITY = 4


def record(va, serial, operation, queued=0, first=0, last=0):
    return struct.pack("<4Q6I", va, 0x8000, serial * 10_000_000, serial,
                       operation, queued, first, last, 0, 0)


# Six records through a ring of four: the first two are overwritten.
written = [record(0x100000000, 1, 1), record(0x100000000, 2, 2),
           record(0x103f10000, 3, 1), record(0x200000000, 4, 1),
           record(0x103f10000, 5, 2, 3, 7799, 7801), record(0x103f10000, 6, 1)]
ring = [None] * CAPACITY
for index, one in enumerate(written):
    ring[index % CAPACITY] = one
blob = struct.pack("<4I2Q", 1, CAPACITY, 56, 0, len(written), 1) + written[4] + b"".join(ring)

total, queued_frees, records = va_history.load(blob)
assert (total, queued_frees) == (6, 1)
assert [r["serial"] for r in records] == [3, 4, 5, 6]
as_text = "-".join(f"{byte:02X}" for byte in blob).encode() + b"\r\n"
assert va_history.load(as_text) == (total, queued_frees, records)
as_utf16 = as_text.decode().encode("utf-16")  # with its byte-order mark
assert va_history.load(as_utf16) == (total, queued_frees, records)
for bad in (blob[:-1], struct.pack("<I", 2) + blob[4:], blob[:40]):
    try:
        va_history.load(bad)
    except ValueError:
        pass
    else:
        raise AssertionError("a malformed history was accepted")

with tempfile.TemporaryDirectory() as directory:
    path = Path(directory) / "history.bin"
    path.write_bytes(blob)
    output = io.StringIO()
    with contextlib.redirect_stdout(output):
        va_history.main([str(path), "--address", "0x1_03f14000"])
lines = output.getvalue().splitlines()
assert len(lines) == 4, lines  # the summary, then serials 3, 5 and 6
assert [line.split("serial ")[1].split()[0] for line in lines[1:]] == ["3", "5", "6"]
assert lines[2].endswith("queued 3 (fences 7799..7801)")
# The end of a range is outside it.
for address, count in ((0x103f17fff, 4), (0x103f18000, 1), (0x103f0ffff, 1)):
    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory) / "history.bin"
        path.write_bytes(blob)
        output = io.StringIO()
        with contextlib.redirect_stdout(output):
            va_history.main([str(path), "--address", hex(address)])
    assert len(output.getvalue().splitlines()) == count, hex(address)
print("GPU address history decoder: PASS")
