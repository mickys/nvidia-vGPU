#!/usr/bin/env python3
"""Find OSVGPU submission snapshots in a Windows diagnostic dump or buffer."""

import argparse
import mmap
import struct
from pathlib import Path


SIGNATURE = b"OSVGPUDB"
VERSION = 1
LAYOUT = struct.Struct("<8s6I3Q4I")
FIELDS = (
    "reason", "submit_status", "submit_dwords", "submit_active",
    "pending_fence", "completed_fence", "reported_fence",
    "expected_gpget", "last_gpget", "last_semaphore", "completion_timeouts",
)


def snapshots(data):
    offset = data.find(SIGNATURE)
    while offset >= 0:
        if offset + LAYOUT.size <= len(data):
            _, version, size, *values = LAYOUT.unpack_from(data, offset)
            if version == VERSION and size == LAYOUT.size:
                yield offset, dict(zip(FIELDS, values))
        offset = data.find(SIGNATURE, offset + len(SIGNATURE))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("dump", type=Path)
    args = parser.parse_args()

    found = False
    try:
        with args.dump.open("rb") as stream:
            if args.dump.stat().st_size:
                with mmap.mmap(stream.fileno(), 0, access=mmap.ACCESS_READ) as data:
                    for offset, fields in snapshots(data):
                        found = True
                        print(f"Snapshot at file offset {offset:#x}, version {VERSION}")
                        for name, value in fields.items():
                            print(f"{name}={value:#x}")
    except OSError as error:
        parser.exit(2, f"{error}\n")
    if not found:
        parser.exit(1, "No recognized OSVGPU debug snapshot found.\n")


if __name__ == "__main__":
    main()
