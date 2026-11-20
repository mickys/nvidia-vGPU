#!/usr/bin/env python3
"""Recover completed desktop paint samples after the probe has been reaped."""

import argparse
import json
import re
from pathlib import Path

# The probe formats each pair in a 640-byte buffer including the NUL.
MAX_PAIR_BYTES = 639
MAX_FRAMES = 4
HEX = rb"[0-9A-F]{8}"
POINT = rb"-?[0-9]+,-?[0-9]+"
CLIENT = re.compile(
    rb"frame=([1-4]) client_colorref=" + HEX + rb" client_guard=" + HEX + rb"\r?\n"
)
DESKTOP = re.compile(
    rb"frame=([1-4]) client_xy=" + POINT + rb" screen_xy=" + POINT
    + rb" guard_xy=" + POINT
    + rb" hwnd=[0-9A-Fa-f]+ hit=[0-9A-Fa-f]+ pid=[0-9]+ observer_pid=[0-9]+"
    + rb" owned=[01] expected_argb=" + HEX + rb" desktop_colorref=" + HEX
    + rb" desktop_argb=" + HEX + rb" desktop_guard=" + HEX
    + rb" expected_guard=" + HEX + rb" match=[01]\r?\n"
)


def recover_frames(source):
    """Return the consecutive complete prefix and the disposition of the tail."""
    frames = []
    for frame_id in range(1, MAX_FRAMES + 1):
        expected_id = str(frame_id).encode("ascii")
        remaining = MAX_PAIR_BYTES
        records = []
        for pattern in (CLIENT, DESKTOP):
            record = source.readline(remaining + 1)
            if len(record) > remaining:
                return frames, "malformed"
            if not record and not records:
                return frames, "clean"
            if not record.endswith(b"\n"):
                return frames, "incomplete"
            match = pattern.fullmatch(record)
            if match is None or match[1] != expected_id:
                return frames, "malformed"
            remaining -= len(record)
            records.append(record.decode("ascii").rstrip("\r\n"))
        frames.append({"frame": frame_id, "client": records[0], "desktop": records[1]})
    return frames, "malformed" if source.read(1) else "clean"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("result_file", type=Path)
    parser.add_argument("process_status", type=int, help="independently captured exit status")
    args = parser.parse_args()
    try:
        with args.result_file.open("rb") as source:
            frames, tail = recover_frames(source)
    except OSError as exc:
        parser.exit(1, f"{exc}\n")
    print(json.dumps({"process_status": args.process_status, "frames": frames, "tail": tail}))
    return int(tail == "malformed")


if __name__ == "__main__":
    raise SystemExit(main())
