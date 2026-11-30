#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Read the miniport's GPU address history (card #158).

The input is the registry value VaHistoryTrace, as raw bytes or as hex text
(any mix of spaces, dashes, commas and line breaks). On the guest:

  $p = 'HKLM:\\SYSTEM\\CurrentControlSet\\Services\\osvgpu-wddm\\Parameters'
  [BitConverter]::ToString((Get-ItemProperty $p).VaHistoryTrace)

With --address, only the records whose range holds that address are printed,
oldest first. An empty result means no record still in the ring covered it:
the ring is short, and only allocation backings are recorded (not channel
pages, compute aliases or GPU-MMU mappings).
"""
import argparse
import re
import struct
import sys

HEADER = struct.Struct("<4I2Q")
RECORD = struct.Struct("<4Q6I")
OPERATIONS = {1: "mapped", 2: "free"}


def load(data):
    # Windows PowerShell 5.1 writes UTF-16 when its output is redirected.
    if data[:2] in (b"\xff\xfe", b"\xfe\xff"):
        data = data.decode("utf-16").encode("utf-8")
    if re.fullmatch(rb"[0-9A-Fa-f\s,-]+", data):
        data = bytes.fromhex(re.sub(rb"[\s,-]", b"", data).decode())
    if len(data) < HEADER.size + RECORD.size:
        raise ValueError("too short for a history")
    version, capacity, record_bytes, _, total, queued_frees = HEADER.unpack_from(data)
    if version != 1 or record_bytes != RECORD.size or not capacity:
        raise ValueError(f"unknown layout: version {version}, record {record_bytes} bytes")
    first = HEADER.size + RECORD.size  # after last_free_while_queued
    if len(data) != first + capacity * RECORD.size:
        raise ValueError(f"{len(data)} bytes do not hold {capacity} records")
    names = ("va", "bytes", "time_100ns", "serial", "operation", "queued",
             "oldest_fence", "newest_fence", "flags", "reserved")
    records = [dict(zip(names, RECORD.unpack_from(
        data, first + (index % capacity) * RECORD.size)))
        for index in range(max(0, total - capacity), total)]
    return total, queued_frees, records


def line(record):
    text = (f"{record['time_100ns'] / 1e7:14.7f}s {OPERATIONS.get(record['operation'], '?'):6} "
            f"va 0x{record['va']:x}..0x{record['va'] + record['bytes']:x} "
            f"serial {record['serial']} flags {record['flags']} queued {record['queued']}")
    if record["queued"]:
        text += f" (fences {record['oldest_fence']}..{record['newest_fence']})"
    return text


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("history", help="file with the value, or - for standard input")
    parser.add_argument("--address", type=lambda v: int(v.replace("_", ""), 16),
                        help="hex GPU address, for example 0x1_03f14000")
    args = parser.parse_args(argv)
    stream = sys.stdin.buffer if args.history == "-" else open(args.history, "rb")
    with stream:
        total, queued_frees, records = load(stream.read())
    print(f"{total} records written, {len(records)} kept, "
          f"{queued_frees} free requests made with packets queued")
    for record in records:
        if args.address is None or 0 <= args.address - record["va"] < record["bytes"]:
            print(line(record))


if __name__ == "__main__":
    main()
