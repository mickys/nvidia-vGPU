#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Focused replay of the raw allocation v2 descriptor and open/close pairing."""
import importlib.util
from pathlib import Path
import struct
import unittest


tool = Path(__file__).resolve().parents[1] / "tools/check_present_operands.py"
spec = importlib.util.spec_from_file_location("present_operands", tool)
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)


def record(call, operation, allocation=0, device=0, adapter=7, index=0, count=1):
    values = (call, device, allocation, 2, operation, 101, 202, 0, count, index,
              0, 0, 1 if allocation else 0, 0, adapter)
    return "ALLOCATION-V2 100 " + struct.pack("<3Q12I", *values).hex()


class AllocationReplay(unittest.TestCase):
    def test_open_close_and_adapter_scope(self):
        lines = [record(1, 2, 31, 41), record(1, 3, device=41),
                 record(2, 2, 31, 41, adapter=8), record(2, 3, device=41, adapter=8),
                 record(3, 4, 31, 41), record(3, 5, device=41)]
        result = module.allocation_lifetimes(module.read_events(lines))
        self.assertEqual([call["accepted"] for call in result["calls"]], [True] * 3)
        self.assertEqual([(row["adapter_id"], row["allocation_id"])
                          for row in result["live_open_identities"]], [(8, 31)])
        self.assertIn("inconclusive", result["present_join"])

    def test_repeated_and_missing_ids_fail_closed(self):
        lines = [record(1, 2, 31, 41), record(1, 3, device=41),
                 record(2, 2, 31, 41), record(2, 3, device=41),
                 record(3, 2, 0, 41), record(3, 3, device=41)]
        result = module.allocation_lifetimes(module.read_events(lines))
        self.assertEqual([call["accepted"] for call in result["calls"]],
                         [True, False, False])
        self.assertEqual(len(result["live_open_identities"]), 1)

    def test_malformed_close_preserves_live_identity(self):
        for second_op in (2, 4):
            with self.subTest(second_op=second_op):
                lines = [record(1, 2, 31, 41), record(1, 3, device=41),
                         record(2, 4, 31, 41, count=2),
                         record(2, second_op, 31, 41, index=1, count=2),
                         record(2, 5, device=41, count=2),
                         record(3, 4, 31, 41), record(3, 5, device=41)]
                result = module.allocation_lifetimes(module.read_events(lines))
                self.assertEqual([call["accepted"] for call in result["calls"]],
                                 [True, False, True])
                self.assertEqual(result["live_open_identities"], [])


if __name__ == "__main__":
    unittest.main()
