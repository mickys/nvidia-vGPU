#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Offline checks of the DWM soak verdict (tools/dwm_soak.py): no guest."""

import copy
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
import dwm_soak  # noqa: E402

VGPU = "Open Source vGPU WDDM Miniport (experimental)"
WARP = "Microsoft Basic Render Driver"


def process(pid=1200, start="2026-11-29T15:07:37.6047370Z"):
    return {"pid": pid, "start": start, "session": 1,
            "modules": ["dwmcore.dll", "d3d11.dll", "osvgpu-wddm-umd.dll", "d3d10warp.dll"],
            "adapters": {VGPU: {"committed": 16646144, "engine_time": 2616802},
                         WARP: {"committed": 26804224, "engine_time": 13067757}}}


def sample():
    return {"driver": {"version": "2026.11.29.5200", "code": 0}, "dwm": [process()],
            "faults": [], "system": [], "live_kernel_reports": []}


def step(name, ok=True):
    return {"step": name, "ok": ok, "time": "t", "detail": "detail", "taskbar_ms": 3,
            "dwm": [{"pid": 1200, "start": "2026-11-29T15:07:37.6047370Z"}]}


def boot():
    return {"logon": sample(), "end": sample(),
            "steps": [step(n) for n in ("begin", "start", "search", "settings", "drag", "end")]}


class Judge(unittest.TestCase):
    def problems(self, record, version="2026.11.29.5200"):
        return dwm_soak.judge(record, version)[0]

    def assertProblem(self, record, text):
        found = self.problems(record)
        self.assertTrue(any(text in p for p in found), f"{text!r} not in {found}")

    def test_stable_hardware_dwm_passes(self):
        self.assertEqual(self.problems(boot()), [])

    def test_powershell_single_element_arrays(self):
        record = boot()
        record["end"]["dwm"] = record["end"]["dwm"][0]
        record["steps"][1]["dwm"] = record["steps"][1]["dwm"][0]
        self.assertEqual(self.problems(record), [])

    def test_restart_between_steps_fails(self):
        record = boot()
        record["steps"][2]["dwm"] = [{"pid": 4808, "start": "later"}]
        self.assertProblem(record, "did not stay one process")

    def test_reused_pid_with_new_start_time_fails(self):
        record = boot()
        record["end"]["dwm"] = [process(start="later")]
        self.assertProblem(record, "did not stay one process")

    def test_missing_dwm_fails(self):
        record = boot()
        record["steps"][3]["dwm"] = []
        self.assertProblem(record, "0 dwm processes")

    def test_warp_only_dwm_fails(self):
        record = boot()
        only = record["end"]["dwm"][0]
        only["modules"] = ["dwmcore.dll", "d3d11.dll", "d3d10warp.dll"]
        del only["adapters"][VGPU]
        self.assertProblem(record, "has not loaded")
        self.assertProblem(record, "no GPU memory and engine time")

    def test_loaded_but_idle_adapter_fails(self):
        record = boot()
        record["end"]["dwm"][0]["adapters"][VGPU]["engine_time"] = 0
        self.assertProblem(record, "no GPU memory and engine time")

    def test_dwm_fault_fails_even_with_one_process(self):
        record = boot()
        record["end"]["faults"] = [{"kind": "crash", "app": "dwm.exe", "code": "889800b3"}]
        self.assertProblem(record, "1 DWM fault events")

    def test_other_faults_are_reported_not_gated(self):
        record = boot()
        other = {"kind": "crash", "app": "LogonUI.exe", "code": "c000027b"}
        record["end"]["faults"] = other
        self.assertEqual(dwm_soak.judge(record), ([], [other]))

    def test_display_timeout_and_live_report_fail(self):
        record = boot()
        record["end"]["system"] = [{"source": "Display", "id": 4101, "time": "t"}]
        record["end"]["live_kernel_reports"] = ["C:\\Windows\\LiveKernelReports\\a.dmp"]
        self.assertProblem(record, "Display 4101")
        self.assertProblem(record, "live kernel report")

    def test_shell_use_must_run_and_succeed(self):
        record = boot()
        record["steps"] = [s for s in record["steps"] if s["step"] not in ("drag", "end")]
        record["steps"].append(step("settings", ok=False))
        self.assertProblem(record, "did not finish")
        self.assertProblem(record, "drag never ran")
        self.assertProblem(record, "settings failed 1/2")

    def test_hung_taskbar_fails_while_dwm_looks_healthy(self):
        record = boot()
        record["steps"][1]["taskbar_ms"] = -1
        del record["steps"][2]["taskbar_ms"]
        self.assertProblem(record, "taskbar did not answer after 2/6 steps")

    def test_driver_state_and_version(self):
        record = boot()
        record["end"]["driver"] = {"version": "2026.11.27.357", "code": 43}
        self.assertProblem(record, "problem code 43")
        self.assertProblem(record, "!= 2026.11.29.5200")

    def test_original_is_not_modified(self):
        record = boot()
        before = copy.deepcopy(record)
        dwm_soak.judge(record)
        self.assertEqual(record, before)

    def test_shell_log_lines_with_byte_order_mark(self):
        text = '\ufeff{"step": "begin"}\r\n{"step": "end"}\r\n\r\n'
        self.assertEqual([s["step"] for s in dwm_soak.parse_steps(text)], ["begin", "end"])


if __name__ == "__main__":
    unittest.main()
