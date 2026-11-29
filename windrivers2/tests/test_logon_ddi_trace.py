#!/usr/bin/env python3
"""Offline checks of tools/logon_ddi_trace.py's log parsing."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import logon_ddi_trace as tool  # noqa: E402

PID = " PID=0x000004a8"
LOG = "\r\n".join([
    "CreateDevice entered",
    "Rejected SRV dimension 0x00000001" + PID,
    "Rejected SRV format 0x00000022" + PID,
    "Refused size osvgpu_umd_pipeline.inc line 0x0000016b" + PID,
    "Refused size osvgpu_umd_pipeline.inc line 0x0000016b" + PID,
    "ResourceCalc rejected format",
    "SetErrorCb status 0x887b0001" + PID,
    "SetErrorCb status 0x8876086c" + PID,
    "RenderCb 0x00000000" + PID,
    "DrawIndexed submit 0x88760870" + PID,
    "ResourceCalc bind 0x80000000" + PID,
    "MakeResidentCb 0x8000000a" + PID,
    "ResourceMap LockCb 0x8876021c" + PID,
])


class Summary(unittest.TestCase):
    def test_summarise(self):
        result = tool.summarise(LOG)
        self.assertEqual(result["refused"], {
            "Refused size osvgpu_umd_pipeline.inc line 363": 2, "ResourceCalc rejected format": 1})
        self.assertEqual(result["rejected_srv_formats"], {34: 1})
        self.assertEqual(result["failures"], {
            "SetErrorCb status 0x8876086c": 1, "DrawIndexed submit 0x88760870": 1})

    def test_process_and_events(self):
        self.assertEqual(tool.process_of("LogonUI.exe-1184.log"), ("LogonUI.exe", 1184))
        found = tool.parse_collect("fault LogonUI.exe Windows.UI.Xaml.dll c000027b 000000000090e1a3 0x4a0 12\n"
                                   "adapter_code 0\ndriver 2026.11.29.5950\nlog a-b.exe-1.log\n")
        self.assertEqual(found["faults"][0]["pid"], 0x4a0)
        self.assertEqual(found["logs"], ["a-b.exe-1.log"])
        self.assertEqual(found["adapter_code"], "0")


if __name__ == "__main__":
    unittest.main()
