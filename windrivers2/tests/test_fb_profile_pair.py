#!/usr/bin/env python3
"""Focused synthetic receipt controls for the Fn51/Fn80 pair validator."""
import hashlib
import importlib.util
import struct
import unittest
from pathlib import Path

module_path = Path(__file__).resolve().parents[1] / 'tools/validate_fb_profile_pair.py'
spec = importlib.util.spec_from_file_location('pair', module_path)
pair = importlib.util.module_from_spec(spec)
spec.loader.exec_module(pair)


def receipt():
    fn51 = bytearray(840)
    fn80 = bytearray(80)
    struct.pack_into('<IIQ', fn51, 0, 2, 7, 100)
    struct.pack_into('<8I', fn51, 16, 0x03000000, 0x43505256,
                     0xf80, 51, 0, 0xffffffff, 5, 0)
    struct.pack_into('<QQ', fn51, 48, 0x100000000, 0x1b0000000)
    struct.pack_into('<IIQII', fn80, 0, 1, 7, 101, 0, 0)
    struct.pack_into('<8I', fn80, 24, 0x03000000, 0x43505256,
                     0x38, 80, 0, 0xffffffff, 0x80000005, 0)
    struct.pack_into('<IIQQ', fn80, 56, 0x1458, 0x10,
                     4480 << 20, (4480 + 2816) << 20)
    return fn51, fn80


class PairTest(unittest.TestCase):
    def test_matched_and_mismatched_span(self):
        a, b = receipt()
        self.assertTrue(pair.validate(a, b)['spans_equal'])
        struct.pack_into('<Q', b, 72, (4480 + 2817) << 20)
        self.assertFalse(pair.validate(a, b)['spans_equal'])

    def test_attempt_sequence_and_underflow(self):
        a, b = receipt()
        struct.pack_into('<I', b, 4, 8)
        with self.assertRaises(ValueError): pair.validate(a, b)
        a, b = receipt()
        struct.pack_into('<I', b, 48, 6)
        with self.assertRaises(ValueError): pair.validate(a, b)
        a, b = receipt()
        struct.pack_into('<Q', b, 64, 9000 << 20)
        with self.assertRaises(ValueError): pair.validate(a, b)

    def test_boot_scope_rejects_stale_fn51_even_with_matching_attempt(self):
        a, b = receipt()
        scope = dict(boot_id_before='boot-b', boot_id_after='boot-b',
                     boot_time_100ns=90, start_floor_100ns=95, capture_end_100ns=110,
                     expected_sys_sha256='b' * 64, loaded_sys_sha256='b' * 64,
                     loaded_sys_path=r'C:\Windows\driver.sys', selected_oem_inf='oem42.inf',
                     device_problem_code=0, fn51_sha256=hashlib.sha256(a).hexdigest(),
                     fn80_sha256=hashlib.sha256(b).hexdigest())
        self.assertTrue(pair.validate_capture(a, b, scope)['paired'])
        struct.pack_into('<Q', a, 8, 89)
        scope['fn51_sha256'] = hashlib.sha256(a).hexdigest()
        self.assertTrue(pair.validate(a, b)['paired'])
        with self.assertRaisesRegex(ValueError, 'outside the observed boot'):
            pair.validate_capture(a, b, scope)

    def test_failure_and_poison_are_unpaired(self):
        a, b = receipt()
        struct.pack_into('<I', b, 16, 0xc0000001)
        self.assertFalse(pair.validate(a, b)['paired'])
        a, b = receipt()
        struct.pack_into('<I', b, 20, 1)
        self.assertTrue(pair.validate(a, b)['fn80_transport_poisoned'])
        self.assertFalse(pair.validate(a, b)['paired'])


if __name__ == '__main__':
    unittest.main()
