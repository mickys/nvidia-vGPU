#!/usr/bin/env python3
"""Validate raw Fn51/Fn80 REG_BINARY values from one StartDevice attempt."""
import argparse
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


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('fn51', type=Path, help='raw Fn51FramebufferReplyTrace REG_BINARY')
    parser.add_argument('fn80', type=Path, help='raw Fn80FramebufferProfileReplyTrace REG_BINARY')
    args = parser.parse_args()
    print(json.dumps(validate(args.fn51.read_bytes(), args.fn80.read_bytes()), indent=2))


if __name__ == '__main__':
    main()
