#!/usr/bin/env python3
"""Decode the sealed C2 x64 PreemptTelemetryV1 REG_BINARY value."""
import argparse
import json
import struct
from pathlib import Path

COUNT = 256
HEADER = struct.Struct('<IIQiiiiiiq')
RECORD = struct.Struct('<iIQQQQQIIII')
SIZE = HEADER.size + COUNT * RECORD.size
EVENTS = ('ACCEPT', 'SELECT', 'SYNC_RETURN', 'DMA_SAMPLE',
          'DMA_NOTIFY_BEFORE', 'DMA_NOTIFY_AFTER', 'DMA_QUEUE_DPC',
          'NOTIFY_BEFORE', 'NOTIFY_AFTER', 'QUEUE_DPC', 'DPC_ENTRY',
          'DPC_MISSING', 'NOTIFY_DPC_BEFORE', 'NOTIFY_DPC_AFTER')
REQUEST = {1, 2, 3, 8, 9, 10}
CALL = {5, 6, 7, 8, 9, 10}


def decode(data):
    if len(data) != SIZE:
        raise ValueError(f'length {len(data)}; expected {SIZE} bytes')
    fields = HEADER.unpack_from(data)
    version, count, instance, next_index, enabled, stopped, lost, overflow, inflight, reserved_call = fields
    if version != 1 or count != COUNT:
        raise ValueError(f'unsupported version/count {version}/{count}')
    if not 0 <= next_index <= COUNT:
        raise ValueError(f'invalid next_index {next_index}')
    if any(x not in (0, 1) for x in (enabled, stopped, lost, overflow, inflight)):
        raise ValueError('invalid capture flag')
    if reserved_call:
        raise ValueError('nonzero reserved call counter')
    events = []
    unavailable = []
    issues = []
    for i in range(COUNT):
        state, event, seq, ticks, call, generation, completed, fence, status, irql, reserved = RECORD.unpack_from(data, HEADER.size + i * RECORD.size)
        if state not in (0, 2):
            issues.append(f'slot {i}: exported state {state}; expected empty or published')
        if state != 2:
            if i < next_index:
                unavailable.append(i)
            continue
        if i >= next_index or seq != i + 1:
            issues.append(f'slot {i}: published sequence {seq} outside reservation order')
        if not 1 <= event <= len(EVENTS):
            issues.append(f'slot {i}: unknown event {event}')
        scope = 'request' if event in REQUEST else 'adapter'
        if event in CALL:
            scope = 'notification_call'
        if event == 3 and call != 0:
            issues.append(f'slot {i}: SYNC_RETURN has call_id {call}')
        if event in (11, 12, 13, 14) and (call or generation):
            issues.append(f'slot {i}: DPC event has request/call attribution')
        if event in (1, 2, 3) and generation == 0:
            issues.append(f'slot {i}: request event has zero generation')
        if event in CALL and call == 0:
            issues.append(f'slot {i}: notification event has zero call_id')
        events.append(dict(slot=i, state=state, event=EVENTS[event-1] if 1 <= event <= len(EVENTS) else event,
                           sequence=seq, time_ticks=ticks, call_id=call, request_generation=generation,
                           completed_fence=completed, request_fence=fence, status=status, irql=irql,
                           scope=scope))
    if bool(unavailable) != bool(inflight):
        issues.append('inflight flag disagrees with unavailable reserved slots')
    if issues:
        raise ValueError('; '.join(issues))
    incomplete = bool(lost or overflow or inflight)
    return dict(complete=not incomplete, completeness=('incomplete' if incomplete else 'complete'),
                incomplete_reasons=[name for name, flag in (('lost', lost), ('overflow', overflow), ('inflight', inflight)) if flag],
                version=version, record_count=count, instance_id=instance,
                next_index=next_index, enabled=enabled, stopped=stopped,
                lost=lost, overflow=overflow, inflight=inflight,
                events=events, unavailable_reserved_slots=unavailable,
                interpretation='Driver observations only; no scheduler settlement inferred.')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('snapshot', type=Path, help='raw REG_BINARY bytes')
    args = parser.parse_args()
    try:
        result = decode(args.snapshot.read_bytes())
    except ValueError as exc:
        parser.error(str(exc))
    print(json.dumps(result, indent=2))
    if not result['complete']:
        raise SystemExit(2)


if __name__ == '__main__':
    main()
