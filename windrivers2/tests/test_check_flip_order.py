#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""tools/check_flip_order.py on made-up DxgKrnl events: it must pass an ordered
capture and fail an early flip, count a flip whose queue packet is retired early,
refuse pairs that cannot be trusted, and say when nothing was tested."""
import contextlib
import csv
import io
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
import check_flip_order  # noqa: E402

CONTEXT = "0xFFFF000000000001"
RENDER, FLIP = "DXGKETW_RENDER_COMMAND_BUFFER", "DXGKETW_MMIOFLIP_COMMAND_BUFFER"


def row(clock, number, *data):
    line = ["Microsoft-Windows-DxgKrnl", "Info", str(number)] + ["0"] * 16
    line[9], line[16] = "0x000004A0", str(clock)
    return line + [str(value) for value in data]


def queued(clock, kind, sequence):
    return row(clock, 178, CONTEXT, kind, sequence, 0)


def complete(clock, sequence):
    return row(clock, 177, CONTEXT, "DXGKETW_CLIENT_RENDER_BUFFER", 900 + sequence, sequence,
               "DXGK_INTERRUPT_DMA_COMPLETED")


def stopped(clock, kind, sequence):
    return row(clock, 180, CONTEXT, kind, sequence, "false")


def programmed(clock):
    return row(clock, 259, "0xADAPTER", 0, 0)


def run(rows):
    with tempfile.TemporaryDirectory() as folder:
        path = Path(folder) / "capture.csv"
        with open(path, "w", newline="") as out:
            writer = csv.writer(out)
            writer.writerow(["Event Name"])
            writer.writerows(rows)
        with contextlib.redirect_stdout(io.StringIO()):
            result, failures = check_flip_order.analyse(str(path))
        saved, sys.argv = sys.argv, ["check_flip_order.py", str(path)]
        try:
            with contextlib.redirect_stdout(io.StringIO()):
                status = check_flip_order.main()
        finally:
            sys.argv = saved
    return status, result, failures


def main():
    ordered = [queued(100, RENDER, 1), queued(200, FLIP, 2), complete(300, 1), programmed(400),
               stopped(410, FLIP, 2)]
    status, result, failures = run(ordered)
    assert status == 0 and result["flip_tests_premise"] == 1 and not failures

    early = [queued(100, RENDER, 1), queued(200, FLIP, 2), programmed(250), complete(300, 1),
             stopped(310, FLIP, 2)]
    status, result, failures = run(early)
    assert status == 1 and [f[0] for f in failures] == [2]

    retired = [queued(100, RENDER, 1), queued(200, FLIP, 2), stopped(250, FLIP, 2), complete(300, 1),
               programmed(400)]
    status, result, failures = run(retired)
    assert status == 0 and result["flip_packet_retired_before_completion"] == 1 and not failures

    # A programming event too many: the pairs cannot be trusted.
    status, result, _ = run(ordered + [programmed(900)])
    assert status == 1 and result["pairing_unsound"] == 1

    # Several flips never programmed: the same.
    lost = [queued(100, RENDER, 1), queued(200, FLIP, 2), queued(210, FLIP, 3), queued(220, FLIP, 4),
            complete(300, 1)]
    status, result, _ = run(lost)
    assert status == 1 and result["pairing_unsound"] == 1

    idle = [queued(100, RENDER, 1), complete(150, 1), queued(200, FLIP, 2), programmed(400),
            stopped(410, FLIP, 2)]
    status, result, failures = run(idle)
    assert status == 2 and result["flip_tests_nothing"] == 1 and not failures
    print("flip-order check: ordered, early, retired-early, untrusted pairs and untested captures passed")


if __name__ == "__main__":
    main()
