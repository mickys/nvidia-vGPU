#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Does Windows hold a flip until the earlier packets of its context have completed?

Usage: check_flip_order.py <tracerpt -of CSV of a DxgKrnl capture> [...]

Capture (on the guest, flipping on, under desktop use), then convert:
  logman start dxg -ets -o flip.etl -bs 1024 -nb 128 512
      -p Microsoft-Windows-DxgKrnl 0x8000001 0x5
  logman stop dxg -ets
  tracerpt flip.etl -of CSV -o flip.csv -summary summary.txt -y
Check that summary.txt reports no lost events. One display is assumed.

Events used (Microsoft-Windows-DxgKrnl): 178 QueuePacket start (a packet is
queued on a context: context, type, submit sequence), 177 DmaPacket info with
DXGK_INTERRUPT_DMA_COMPLETED (the miniport reported the DMA buffer of a queue
packet complete), 180 QueuePacket stop, 184 Present, 259
MMIOFlipMultiPlaneOverlay (the miniport is told to program the flip). A render
packet is complete at its 177 event; its 180 event is logged later.

The flip is on screen only through event 259. The scheduler may take and retire a
flip's own queue packet while an earlier render still runs (counted and reported,
not a failure: nothing is programmed then). The i-th flip packet is paired with
the i-th 259 event after it was queued (one display, flips in order). A flip that
is never programmed would shift the pairs towards later events and could hide a
failure, so the counts of flip packets and 259 events must agree, apart from
flips still unprogrammed when the capture ended.

For every MMIO flip packet: the earlier render packets of the same context that
were still incomplete when the flip was queued (during the Present call). A flip
with at least one such packet tests the premise. The premise fails for a flip
programmed before the last of them completed. Exit 1 if any flip fails or the
pairing is unsound, 2 if no flip tested anything.
"""
import collections
import csv
import sys

FLIP = "DXGKETW_MMIOFLIP_COMMAND_BUFFER"


def events(path):
    with open(path, encoding="utf-8-sig", errors="replace") as source:
        reader = csv.reader(source, skipinitialspace=True)
        next(reader)
        for row in reader:
            if len(row) < 20 or row[0].strip() != "Microsoft-Windows-DxgKrnl":
                continue
            number = row[2].strip()
            if number in ("177", "178", "179", "180", "184", "259"):
                yield (int(row[16]), int(number), int(row[9], 16), [x.strip() for x in row[19:]])


def analyse(path):
    rows = sorted(events(path), key=lambda r: r[0])
    queued, taken, stopped, done, order = {}, {}, {}, {}, collections.defaultdict(list)
    programmed = [t for t, n, _, _ in rows if n == 259]
    presents = sum(1 for _, n, _, d in rows if n == 184 and "Flip" in d[:6])
    for time, number, pid, data in rows:
        if number == 178:
            key = (data[0], int(data[2]))
            queued[key] = (time, data[1], pid)
            order[data[0]].append(key)
        elif number == 179:
            taken.setdefault((data[0], int(data[2])), time)
        elif number == 180:
            stopped[(data[0], int(data[2]))] = time
        elif number == 177 and "DXGK_INTERRUPT_DMA_COMPLETED" in data:
            done.setdefault((data[0], int(data[3])), time)
    result = collections.Counter(flip_presents=presents, programmed_events=len(programmed))
    margins, retired_early, failures, outstanding_counts = [], [], [], []
    flips = sorted((v[0], k) for k, v in queued.items() if v[1] == FLIP)
    cursor = 0
    unpaired = []
    for queued_at, key in flips:
        context, sequence = key
        result["flip_packets"] += 1
        while cursor < len(programmed) and programmed[cursor] <= queued_at:
            cursor += 1
            result["programming_events_before_their_flip_was_captured"] += 1
        if cursor >= len(programmed):
            unpaired.append(sequence)
            continue
        own = programmed[cursor]
        cursor += 1
        result["flip_paired"] += 1
        earlier = [k for k in order[context] if k[1] < sequence and "RENDER" in queued[k][1] and queued[k][0] <= queued_at]
        # Still incomplete when the flip was queued. A packet whose completion the
        # capture does not hold makes the flip unusable; it is counted apart.
        waiting = [k for k in earlier if k not in done or done[k] > queued_at]
        if any(k not in done for k in waiting):
            result["earlier_packet_never_completed"] += 1
            continue
        if not waiting:
            result["flip_tests_nothing"] += 1
            continue
        result["flip_tests_premise"] += 1
        outstanding_counts.append(len(waiting))
        last = max(done[k] for k in waiting)
        margins.append((own - last) / 10.0)
        if key in stopped and stopped[key] < last:
            retired_early.append(sequence)
        if own < last:
            failures.append((sequence, "programmed before completion", (last - own) / 10.0))
    result["flips_unprogrammed_at_capture_end"] = len(unpaired)
    result["programming_events_left_over"] = len(programmed) - cursor
    result["flip_packet_retired_before_completion"] = len(retired_early)
    # Sound pairing: nothing left over, and only the last flips may lack an event.
    if result["programming_events_left_over"] or len(unpaired) > 2:
        result["pairing_unsound"] = 1
    print(f"== {path}")
    for name in sorted(result):
        print(f"  {name}: {result[name]}")
    if margins:
        values = sorted(margins)
        print(f"  flip programmed after the last earlier render completed, us: n={len(values)} min={values[0]:.0f} "
              f"p10={values[len(values) // 10]:.0f} median={values[len(values) // 2]:.0f} max={values[-1]:.0f}")
    if outstanding_counts:
        print(f"  earlier packets outstanding at the Present, per testing flip: max {max(outstanding_counts)}")
    print(f"  FAILURES: {len(failures)}")
    for failure in failures[:10]:
        print("   ", failure)
    return result, failures


def main():
    total, bad = collections.Counter(), 0
    for path in sys.argv[1:]:
        result, failures = analyse(path)
        total.update(result)
        bad += len(failures)
    print(f"TOTAL: flip packets {total['flip_packets']}, testing the premise {total['flip_tests_premise']}, "
          f"failures {bad}, captures with unsound pairing {total['pairing_unsound']}")
    return 1 if bad or total["pairing_unsound"] else (0 if total["flip_tests_premise"] else 2)


if __name__ == "__main__":
    sys.exit(main())
