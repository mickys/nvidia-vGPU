#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Focused replay of the raw allocation v2 descriptor and open/close pairing."""
import importlib.util
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest


tool = Path(__file__).resolve().parents[1] / "tools/check_present_operands.py"
spec = importlib.util.spec_from_file_location("present_operands", tool)
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)


def record(call, operation, allocation=0, device=0, adapter=7, index=0, count=1):
    values = (call, device, allocation, 2, operation, 101, 202, 0, count, index,
              0, 0, 1 if allocation else 0, 0, adapter)
    return "ALLOCATION-V2 100 " + struct.pack("<3Q12I", *values).hex()


def legacy_record(call=1, reserved=0):
    # pre-716b66e KMD: same GUID and 72-byte layout; final word was reserved.
    values = (call, 41, 31, 1, 2, 101, 202, 0, 1, 0, 0, 0, 1, 0, reserved)
    return "ALLOCATION-V1 100 " + struct.pack("<3Q12I", *values).hex()


class AllocationReplay(unittest.TestCase):
    def test_cli_decodes_bom_inputs_and_rejects_bad_or_incomplete_exports(self):
        marker = "Tutorial07 Present phase=1 pid=101 tid=202 qpc=1,200 valid=1\n"
        complete = record(1, 2, 31, 41) + "\nETL complete=1 qpc_hz=100 events_lost=0 buffers_lost=0\n"
        with tempfile.TemporaryDirectory() as directory:
            markers, records = (Path(directory) / name for name in ("markers", "records"))
            for encoding in ("utf-16", "utf-8-sig"):
                markers.write_bytes(marker.encode(encoding))
                records.write_bytes(complete.encode(encoding))
                result = subprocess.run([sys.executable, str(tool), str(markers), str(records)],
                                        capture_output=True, text=True, check=False)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(json.loads(result.stdout)["allocation_lifetimes"]["calls"][0]
                                 ["accepted"], False)
            for content in (complete.replace("complete=1", "complete=0").encode("utf-16"),
                            complete.encode("utf-16")[:-1], b"\xef\xbb\xbf\xff"):
                records.write_bytes(content)
                result = subprocess.run([sys.executable, str(tool), str(markers), str(records)],
                                        capture_output=True, text=True, check=False)
                self.assertEqual(result.returncode, 2)

    def test_historical_v1_is_unscoped_and_excluded_from_ledger(self):
        events = module.read_events([legacy_record(), record(2, 2, 31, 41),
                                     record(2, 3, device=41)])
        self.assertEqual(events[0]["scope"], "unscoped")
        self.assertIn("inconclusive", events[0]["outcome"])
        ledger = module.allocation_lifetimes(events)
        self.assertEqual([row["call_id"] for row in ledger["calls"]], [2])
        self.assertEqual(ledger["live_open_identities"][0]["adapter_id"], 7)

    def test_version_discrimination_fails_closed(self):
        for line in (legacy_record(reserved=7),
                     legacy_record().replace("ALLOCATION-V1", "ALLOCATION-V2"),
                     record(1, 2).replace("ALLOCATION-V2", "ALLOCATION-V1"),
                     legacy_record().replace("ALLOCATION-V1", "ALLOCATION-V3")):
            with self.subTest(line=line):
                with self.assertRaises(ValueError):
                    module.read_events([line])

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
