#!/usr/bin/env python3
"""Find OSVGPU submission snapshots in a Windows diagnostic dump or buffer."""

import argparse
import mmap
import struct
from pathlib import Path


SIGNATURE = b"OSVGPUDB"
HEADER = struct.Struct("<8s2I")
LAYOUTS = {1: struct.Struct("<8s6I3Q4I"), 2: struct.Struct("<8s6I3Q8I"),
           3: struct.Struct("<8s6I3Q8I3Q")}
FIELDS = (
    "reason", "submit_status", "submit_dwords", "submit_active",
    "pending_fence", "completed_fence", "reported_fence",
    "expected_gpget", "last_gpget", "last_semaphore", "completion_timeouts",
    "queue_depth", "preempt_pending", "preempt_fence", "preempt_inflight",
    "accepted_packet", "published_packet", "completed_packet",
)
PACKETS = FIELDS[-3:]


def describe_packet(value):
    if not value:
        return "unobserved"
    kind = {1: "render", 2: "present"}.get(value >> 48, "unknown")
    return f"{kind} fence={value & 0xffffffff:#x} dma_bytes={(value >> 32) & 0xffff}"



def snapshots(data):
    offset = data.find(SIGNATURE)
    while offset >= 0:
        if offset + HEADER.size <= len(data):
            _, version, size = HEADER.unpack_from(data, offset)
            layout = LAYOUTS.get(version)
            if layout and size == layout.size and offset + size <= len(data):
                _, _, _, *values = layout.unpack_from(data, offset)
                yield offset, version, dict(zip(FIELDS, values))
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
                    for offset, version, fields in snapshots(data):
                        found = True
                        print(f"Snapshot at file offset {offset:#x}, version {version}")
                        for name, value in fields.items():
                            suffix = f" ({describe_packet(value)})" if name in PACKETS else ""
                            print(f"{name}={value:#x}{suffix}")
    except OSError as error:
        parser.exit(2, f"{error}\n")
    if not found:
        parser.exit(1, "No recognized OSVGPU debug snapshot found.\n")


if __name__ == "__main__":
    main()
