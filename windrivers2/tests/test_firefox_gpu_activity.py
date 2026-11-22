import csv
import json
from pathlib import Path
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from check_firefox_gpu_activity import check


def stamp(second):
    return f"2026-11-19T19:44:{second:02d}Z"


class FirefoxActivityTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        directory = Path(temp.name)
        self.args = SimpleNamespace(
            **{name: directory / name for name in (
                "desktop_before", "desktop_after", "process_before", "process_after", "engines", "capture_run"
            )},
            root="4824", worker="2536", role="gpu", start=stamp(10), end=stamp(20),
            profile=r"C:\test\profile", executable=r"C:\test\firefox.exe",
        )
        self.desktop(self.args.desktop_before, 1, 2)
        self.desktop(self.args.desktop_after, 24, 25)
        self.processes(self.args.process_before, 3)
        self.processes(self.args.process_after, 23)
        self.engines(((9, "70e6", 0, 4), (10, "70e6", 0, 0), (11, "70e6", 0, 3),
                      (12, "71d9", 0, 0), (13, "71d9", 0, 2)))
        self.capture()

    def capture(self, owner="4824", created=None):
        self.args.capture_run.write_text(json.dumps({
            "ownerPid": int(owner), "ownerCreatedUtc": created or stamp(0),
        }))

    def validator(self):
        script = Path(__file__).resolve().parents[1] / "tools/check_firefox_gpu_activity.py"
        command = [sys.executable, str(script)]
        for name in ("desktop_before", "desktop_after", "process_before", "process_after",
                     "engines", "capture_run"):
            command += ["--" + name.replace("_", "-"), str(getattr(self.args, name))]
        for name in ("start", "end", "root", "worker", "role", "executable", "profile"):
            command += ["--" + name, getattr(self.args, name)]
        return subprocess.run(command, capture_output=True, text=True)

    def desktop(self, path, begin, end, source=0):
        inventory = (
            'adapter[0] luid=00000000:000071d9 pci=10de:26b1 subsys=00000000 rev=00 '
            'flags=0x00000000 description="OSVGPU"\n'
            'adapter[1] luid=00000000:000070e6 pci=1414:008c subsys=00000000 rev=00 '
            'flags=0x00000002 description="Microsoft Basic Render Driver"\n'
            'factory_current=1 attached_gdi_primaries=1 matching_dxgi_outputs=1 desktop_complete=1\n'
        )
        path.write_text(f'session=1\nbegin utc={stamp(begin)} boot_status=0x00000000 boot="boot-a"\n'
                        f'path[0] source_id={source}\n{inventory}{inventory}'
                        f'primary_path=0 dxgi_ordinal=0\nend utc={stamp(end)} '
                        'boot_status=0x00000000 boot="boot-a"\nevidence=complete\n')

    def processes(self, path, observed, creation=1, worker="2536"):
        executable = self.args.executable
        with path.open("w", newline="") as stream:
            writer = csv.writer(stream)
            writer.writerow(("ProcessId", "ParentProcessId", "SessionId", "CommandLine",
                             "ExecutablePath", "CreationUtc", "ObservedUtc"))
            writer.writerow(("4824", "42", "1", f'{executable} -profile "{self.args.profile}"',
                             executable, stamp(0), stamp(observed)))
            writer.writerow((worker, "4824", "1", f"{executable} -contentproc - 1 gpu",
                             executable, stamp(creation), stamp(observed)))

    def engines(self, samples):
        with self.args.engines.open("w", newline="") as stream:
            writer = csv.writer(stream)
            writer.writerow(("TimestampUtc", "InstanceName", "Status", "CookedValue"))
            for second, luid, status, value in samples:
                writer.writerow((stamp(second), f"pid_2536_luid_0x00000000_0x0000{luid}"
                                 "_phys_0_eng_1_engtype_3d", status, value))

    def test_reports_both_adapters_without_claiming_webgl_selection(self):
        self.assertEqual(check(self.args), [
            ("00000000:000070e6", ("1414:008c", True, "Microsoft Basic Render Driver"), 1),
            ("00000000:000071d9", ("10de:26b1", False, "OSVGPU"), 1),
        ])

    def test_rejects_reused_pid(self):
        self.processes(self.args.process_after, 23, creation=22)
        with self.assertRaisesRegex(ValueError, "PID reuse"):
            check(self.args)

    def test_rejects_restarted_worker(self):
        self.processes(self.args.process_after, 23, worker="999")
        with self.assertRaisesRegex(ValueError, "missing or restarted"):
            check(self.args)

    def test_rejects_changed_topology(self):
        self.desktop(self.args.desktop_after, 24, 25, source=1)
        with self.assertRaisesRegex(ValueError, "topology"):
            check(self.args)

    def test_ignores_invalid_outside_and_gapped_intervals(self):
        self.engines(((9, "70e6", 0, 0), (10, "70e6", 0, 5), (11, "70e6", 2, 5),
                      (12, "70e6", 0, 5), (17, "70e6", 0, 5), (18, "70e6", 0, 0),
                      (21, "70e6", 0, 5)))
        self.assertEqual(check(self.args), [])

    def test_rejects_unmapped_luid(self):
        self.engines(((10, "0001", 0, 0), (11, "0001", 0, 1)))
        with self.assertRaisesRegex(ValueError, "absent from DXGI inventory"):
            check(self.args)

    def test_cli_rejects_capture_owner_pid_reuse(self):
        self.capture(owner="9999")
        result = self.validator()
        self.assertEqual(result.returncode, 1)
        self.assertIn("capture owner PID mismatch", result.stderr)

    def test_cli_rejects_capture_owner_birth_mismatch(self):
        self.capture(created=stamp(1))
        result = self.validator()
        self.assertEqual(result.returncode, 1)
        self.assertIn("capture owner birth mismatch", result.stderr)

    def test_cli_accepts_matching_capture_birth(self):
        result = self.validator()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("evidence=process_engine_activity", result.stdout)


if __name__ == "__main__":
    unittest.main()
