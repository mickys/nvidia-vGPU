#!/usr/bin/env python3
"""Validate raw Fn51/Fn80 REG_BINARY values from one StartDevice attempt."""
import argparse
import hashlib
import json
import struct
from pathlib import Path

HEADER = struct.Struct('<8I')
FN51_SIZE = 840
FN80_SIZE = 80
U64_MAX = (1 << 64) - 1


def header(data, function, length, sequence):
    words = HEADER.unpack(data)
    if words[0:4] != (0x03000000, 0x43505256, length, function):
        raise ValueError('RPC version, signature, length, or function mismatch')
    if words[4] != 0 or words[5] not in (0, 0xffffffff) or words[6] != sequence:
        raise ValueError('RPC result, private result, or sequence mismatch')
    return words


def validate(fn51, fn80):
    if len(fn51) != FN51_SIZE or len(fn80) != FN80_SIZE:
        raise ValueError('capture size mismatch')
    version51, attempt51, time51 = struct.unpack_from('<IIQ', fn51)
    version80, attempt80, time80, status, poisoned = struct.unpack_from('<IIQII', fn80)
    if version51 != 2 or version80 != 1 or not attempt51 or attempt51 != attempt80:
        raise ValueError('capture version or Start attempt mismatch')
    header(fn51[16:48], 51, 0xf80, 5)
    outcome = {'start_attempt': attempt51, 'fn51_time_100ns': time51,
               'fn80_time_100ns': time80, 'fn80_status': status,
               'fn80_transport_poisoned': bool(poisoned)}
    if time80 < time51:
        raise ValueError('Fn80 predates Fn51 in the same attempt')
    if poisoned or status & 0x80000000:
        outcome['paired'] = False
        return outcome
    if status != 0:
        raise ValueError('unexpected nonzero success status')
    header(fn80[24:56], 80, 0x38, 0x80000005)
    offset, count, tax, length = struct.unpack_from('<IIQQ', fn80, 56)
    if (offset, count) != (0x1458, 0x10):
        raise ValueError('Fn80 payload window mismatch')
    lower, upper = struct.unpack_from('<QQ', fn51, 48)
    if upper < lower or length < tax:
        raise ValueError('unsigned coordinate subtraction underflow')
    outcome.update(paired=True, fn51_lower=lower, fn51_upper=upper,
                   fn51_span=upper-lower, fn80_tax=tax,
                   fn80_length=length, fn80_usable=length-tax,
                   spans_equal=(upper-lower == length-tax))
    return outcome


def validate_capture(fn51, fn80, scope):
    """Check supplied scope values for inconsistency without authenticating receipts."""
    for name, data in (('fn51', fn51), ('fn80', fn80)):
        if scope[name + '_sha256'].lower() != hashlib.sha256(data).hexdigest():
            raise ValueError(f'{name} capture digest mismatch')
    if not scope['boot_id_before'] or scope['boot_id_before'] != scope['boot_id_after']:
        raise ValueError('boot changed during the trial')
    if not (scope['expected_sys_sha256'].lower() == scope['loaded_sys_sha256'].lower() and
            len(scope['expected_sys_sha256']) == 64 and
            all(c in '0123456789abcdef' for c in scope['expected_sys_sha256'].lower())):
        raise ValueError('loaded SYS digest mismatch')
    if (not scope['loaded_sys_path'] or not scope['selected_oem_inf'] or
            type(scope['device_problem_code']) is not int):
        raise ValueError('missing device or driver identity')
    outcome = validate(fn51, fn80)
    boot_time, start_floor, capture_end = (
        scope[name] for name in ('boot_time_100ns', 'start_floor_100ns', 'capture_end_100ns'))
    if any(type(value) is not int or not 0 < value <= U64_MAX
           for value in (boot_time, start_floor, capture_end)):
        raise ValueError('invalid capture window')
    if not (max(boot_time, start_floor) <=
            outcome['fn51_time_100ns'] <= outcome['fn80_time_100ns'] <=
            capture_end):
        raise ValueError('reply outside the observed boot and Start window')
    return outcome


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('fn51', type=Path, help='raw Fn51FramebufferReplyTrace REG_BINARY')
    parser.add_argument('fn80', type=Path, help='raw Fn80FramebufferProfileReplyTrace REG_BINARY')
    parser.add_argument('--scope', type=Path, help='capture scope from independent boot and driver receipts')
    args = parser.parse_args()
    try:
        fn51, fn80 = args.fn51.read_bytes(), args.fn80.read_bytes()
        if args.scope:
            scope = json.loads(args.scope.read_text(encoding='utf-8-sig'))
            outcome = validate_capture(fn51, fn80, scope)
        else:
            outcome = validate(fn51, fn80)
        outcome['evidence'] = 'offline_receipt_consistency' if args.scope else 'offline_wire_check'
    except (ValueError, KeyError, OSError, TypeError, AttributeError) as error:
        parser.exit(1, f'inconclusive capture: {error}\n')
    print(json.dumps(outcome, indent=2))


if __name__ == '__main__':
    main()
