import csv
import json
import hashlib
from pathlib import Path
import subprocess
import sys
import tempfile
import importlib.util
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
            module_bundle=None, module_receipt=None, expected_luid=None,
            trace_capture=None, package_pin=None,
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
        if self.args.module_bundle:
            command += ["--module-bundle", str(self.args.module_bundle),
                        "--module-receipt", str(self.args.module_receipt),
                        "--expected-luid", self.args.expected_luid,
                        "--trace-capture", str(self.args.trace_capture),
                        "--package-pin", str(self.args.package_pin)]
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

    def modules(self, pid=2536, module_pid=None, module_key=None):
        self.args.module_bundle = self.args.capture_run.parent / "modules.json"
        self.args.expected_luid = "00000000:000071d9"
        names = ("osvgpu-wddm-umd.dll", "osvgpu-shader-compiler.dll")
        expected = {name: {"path": rf"\Device\HarddiskVolume3\Driver\{name}",
                           "sha256": "a" * 64} for name in names}
        key = f"{pid}:birth-1"
        bundle = {"computer": "host", "boot": stamp(0), "start": stamp(0),
                  "end": stamp(25), "capture": {"computer": "host", "boot": stamp(0),
                  "events_lost": 0, "buffers_lost": 0, "size_limited": False},
                  "expected": expected,
                  "processes": [{"key": key, "pid": pid, "basis": "lifetime", "role": "gpu",
                                 "session": 1, "parent_pid": 4824, "first": stamp(2),
                                 "last": stamp(24), "create_time": stamp(1),
                                 "image": r"\Device\HarddiskVolume3\Browser\firefox.exe"}],
                  "loads": [{"path": expected[name]["path"], "kind": "image-load",
                             "pid": module_pid or pid, "base": "0x100000",
                             "process_key": module_key or key,
                             "create_time": stamp(1), "utc": stamp(2),
                             "image": r"\Device\HarddiskVolume3\Browser\firefox.exe",
                             } for name in names]}
        self.args.module_bundle.write_text(json.dumps(bundle))
        self.args.module_receipt = self.args.capture_run.parent / "module-receipt.json"
        receipt = {"source": "GetProcessTimes/QueryFullProcessImageName/EnumProcessModulesEx/GetModuleInformation/GetModuleFileNameEx",
                   "pid": pid, "create_time": stamp(1), "observed_utc": stamp(9),
                   "image": r"\Device\HarddiskVolume3\Browser\firefox.exe",
                   "modules": [{"name": name, "path": expected[name]["path"],
                                "base": "0x100000", "size": 4096,
                                "installed_sha256": "a" * 64,
                                "signature_status": "Valid"} for name in names]}
        self.args.module_receipt.write_text(json.dumps(receipt))
        capture = json.loads(self.args.capture_run.read_text())
        capture["moduleReceiptStatus"] = "captured"
        capture["moduleReceiptSha256"] = hashlib.sha256(self.args.module_receipt.read_bytes()).hexdigest()
        self.args.capture_run.write_text(json.dumps(capture))
        bundle = self.trace_fixture(expected, pid, module_pid)
        if module_key:
            bundle["loads"][0]["process_key"] = module_key
            self.args.module_bundle.write_text(json.dumps(bundle))
        return bundle

    def trace_fixture(self, expected, pid, module_pid):
        from check_firefox_launch_boundary import birth_filetime
        trace = self.args.capture_run.parent / "trace"
        trace.mkdir(exist_ok=True)
        self.args.trace_capture = trace
        self.args.package_pin = self.args.capture_run.parent / "package-pin.json"
        self.args.package_pin.write_text(json.dumps({"source": "trusted-package-pin-v1",
                                                "modules": expected}))
        ns = "http://schemas.microsoft.com/win/2004/08/events/event"
        provider = "22fb2cd6-0e7b-422b-a0c7-2fad1fd0e716"
        image = r"\Device\HarddiskVolume3\Browser\firefox.exe"
        def event(event_id, second, fields):
            data = "".join(f'<Data Name="{key}">{value}</Data>' for key, value in fields.items())
            return (f'<Event xmlns="{ns}"><System><Provider Guid="{{{provider}}}"/>'
                    f'<EventID>{event_id}</EventID><Version>0</Version>'
                    f'<TimeCreated SystemTime="{stamp(second)}"/><Computer>host</Computer>'
                    f'</System><EventData>{data}</EventData></Event>')
        root = {"ProcessID": "4824", "CreateTime": str(birth_filetime(stamp(0))),
                "ParentProcessID": "42", "SessionID": "1", "ImageName": image}
        worker = {"ProcessID": str(pid), "CreateTime": str(birth_filetime(stamp(1))),
                  "ParentProcessID": "4824", "SessionID": "1", "ImageName": image,
                  "CommandLine": "firefox.exe -contentproc - 1 gpu"}
        kernel = [event(1, 0, root), event(1, 1, worker)]
        for name in expected:
            kernel.append(event(5, 2, {"ProcessID": str(module_pid or pid),
                                       "ImageName": expected[name]["path"],
                                       "ImageBase": "0x100000"}))
        kernel += [event(2, 24, {"ProcessID": str(pid), "CreateTime": worker["CreateTime"],
                                 "ExitCode": "0"}),
                   event(2, 25, {"ProcessID": "4824", "CreateTime": root["CreateTime"],
                                 "ExitCode": "0"})]
        def ci(record, second):
            return (f'<Event xmlns="{ns}"><System><Provider Name="Microsoft-Windows-CodeIntegrity"/>'
                    f'<EventID>3089</EventID><Channel>Microsoft-Windows-CodeIntegrity/Operational</Channel>'
                    f'<EventRecordID>{record}</EventRecordID><TimeCreated SystemTime="{stamp(second)}"/>'
                    f'<Computer>host</Computer></System></Event>')
        ci_rows = [ci(100, 0), ci(101, 25)]
        metadata = {"computer": "host", "boot": stamp(0), "start": stamp(0),
                    "end": stamp(25), "logger": "OSVGPU-browser-test",
                    "events_lost": 0, "buffers_lost": 0, "buffers_written": 1,
                    "size_limited": False, "provider_records": len(kernel),
                    "kernel_records": len(kernel), "ci_records": len(ci_rows)}
        for name, rows in (("kernel", kernel), ("ci", ci_rows)):
            path = trace / f"{name}.xml.txt"
            path.write_text("\n".join(rows) + "\n")
            metadata[name + "_sha256"] = hashlib.sha256(path.read_bytes()).hexdigest()
        for filename, field in (("kernel.etl", "etl_sha256"), ("ci.evtx", "ci_evtx_sha256")):
            path = trace / filename
            path.write_bytes(filename.encode())
            metadata[field] = hashlib.sha256(path.read_bytes()).hexdigest()
        (trace / "capture.json").write_text(json.dumps(metadata))
        launch_receipt = {"source": "Win32_Process snapshot before workload",
                          "root": {"pid": 4824, "create_time": root["CreateTime"],
                                   "image": image, "session": 1},
                          "worker": {"pid": pid, "create_time": worker["CreateTime"],
                                     "image": image, "session": 1, "parent": 4824}}
        receipt_path = trace / "launch-receipt.json"
        receipt_path.write_text(json.dumps(launch_receipt))
        journal = {"computer": "host", "boot": stamp(0), "start": stamp(0),
                   "end": stamp(25), "logger": "OSVGPU-browser-test", "session": 1,
                   "root": {key: launch_receipt["root"][key] for key in ("pid", "create_time", "image")},
                   "worker": {key: launch_receipt["worker"][key] for key in ("pid", "create_time", "image")},
                   "ci_before": {"record": 100, "utc": stamp(0)},
                   "ci_after": {"record": 101, "utc": stamp(25)},
                   "receipt_sha256": hashlib.sha256(receipt_path.read_bytes()).hexdigest()}
        (trace / "launch.json").write_text(json.dumps(journal))
        spec = importlib.util.spec_from_file_location("ingest", Path(__file__).resolve().parents[1] /
                                                      "tools/ingest-browser-etw.py")
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        generated = module.ingest(metadata, kernel, ci_rows, expected, 4824, image, 1)
        self.args.module_bundle.write_text(json.dumps(generated))
        return generated

    def test_cli_rejects_incomplete_collection_with_retained_receipt(self):
        self.engines(((10, "71d9", 0, 0), (11, "71d9", 0, 3)))
        self.modules()
        capture = json.loads(self.args.capture_run.read_text())
        capture["moduleReceiptStatus"] = "collection-failed"
        self.args.capture_run.write_text(json.dumps(capture))
        result = self.validator()
        self.assertEqual(result.returncode, 1)
        self.assertIn("module collection incomplete", result.stderr)

    def test_cli_joins_hardware_worker_and_mapped_modules(self):
        self.engines(((10, "71d9", 0, 0), (11, "71d9", 0, 3)))
        self.modules()
        result = self.validator()
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_cli_rejects_wrong_create_time_even_with_matching_event_timestamp(self):
        self.engines(((10, "71d9", 0, 0), (11, "71d9", 0, 3)))
        bundle = self.modules()
        bundle["processes"][0].update(first=stamp(1), create_time=stamp(2))
        self.args.module_bundle.write_text(json.dumps(bundle))
        result = self.validator()
        self.assertEqual(result.returncode, 1)
        self.assertIn("normalized module processes disagrees", result.stderr)

    def test_cli_rejects_fallback_and_wrong_adapter(self):
        self.modules()
        for samples in (((10, "70e6", 0, 0), (11, "70e6", 0, 3)),
                        ((10, "71d9", 0, 0), (11, "71d9", 0, 3),
                         (12, "70e6", 0, 0), (13, "70e6", 0, 3))):
            with self.subTest(samples=samples):
                self.engines(samples)
                result = self.validator()
                self.assertEqual(result.returncode, 1)
                self.assertIn("wrong adapter or fallback", result.stderr)

    def test_cli_rejects_cross_pid_and_module_attachment(self):
        self.engines(((10, "71d9", 0, 0), (11, "71d9", 0, 3)))
        for mutation in ({"module_pid": 9999}, {"module_key": "other-birth"}):
            with self.subTest(mutation=mutation):
                self.modules(**mutation)
                result = self.validator()
                self.assertEqual(result.returncode, 1)
                self.assertTrue("mapped" in result.stderr or "normalized module" in result.stderr)

    def test_cli_rejects_swapped_independent_process_base_path_and_tamper(self):
        self.engines(((10, "71d9", 0, 0), (11, "71d9", 0, 3)))
        for field, value in (("pid", 9999), ("create_time", stamp(2))):
            with self.subTest(field=field):
                self.modules()
                receipt = json.loads(self.args.module_receipt.read_text())
                receipt[field] = value
                self.resign_receipt(receipt)
                self.assertEqual(self.validator().returncode, 1)
        for field, value in (("base", "0x200000"),
                             ("path", r"\Device\HarddiskVolume3\Other\osvgpu-wddm-umd.dll")):
            with self.subTest(field=field):
                self.modules()
                receipt = json.loads(self.args.module_receipt.read_text())
                receipt["modules"][0][field] = value
                self.resign_receipt(receipt)
                self.assertEqual(self.validator().returncode, 1)
        self.modules()
        receipt = json.loads(self.args.module_receipt.read_text())
        receipt["modules"][0]["installed_sha256"] = "b" * 64
        self.args.module_receipt.write_text(json.dumps(receipt))
        result = self.validator()
        self.assertEqual(result.returncode, 1)
        self.assertIn("receipt digest mismatch", result.stderr)

    def resign_receipt(self, receipt):
        self.args.module_receipt.write_text(json.dumps(receipt))
        capture = json.loads(self.args.capture_run.read_text())
        capture["moduleReceiptSha256"] = hashlib.sha256(self.args.module_receipt.read_bytes()).hexdigest()
        self.args.capture_run.write_text(json.dumps(capture))

    def test_cli_rejects_alternate_module_and_hash(self):
        self.engines(((10, "71d9", 0, 0), (11, "71d9", 0, 3)))
        bundle = self.modules()
        bundle["loads"][0]["path"] = bundle["loads"][0]["path"].replace("\\Driver\\", "\\Other\\")
        self.args.module_bundle.write_text(json.dumps(bundle))
        result = self.validator()
        self.assertEqual(result.returncode, 1)
        self.assertIn("normalized module loads disagrees", result.stderr)
        self.modules()
        receipt = json.loads(self.args.module_receipt.read_text())
        receipt["modules"][0]["installed_sha256"] = "b" * 64
        self.resign_receipt(receipt)
        result = self.validator()
        self.assertEqual(result.returncode, 1)
        self.assertIn("independent installed-file identity mismatch", result.stderr)

    def test_cli_rejects_foreign_trace_and_replaced_package_pin(self):
        self.engines(((10, "71d9", 0, 0), (11, "71d9", 0, 3)))
        self.modules()
        journal_path = self.args.trace_capture / "launch.json"
        journal = json.loads(journal_path.read_text())
        journal["logger"] = "OSVGPU-browser-foreign"
        journal_path.write_text(json.dumps(journal))
        result = self.validator()
        self.assertEqual(result.returncode, 1)
        self.assertIn("logger mismatch", result.stderr)
        self.modules()
        pin = json.loads(self.args.package_pin.read_text())
        pin["modules"]["osvgpu-wddm-umd.dll"]["sha256"] = "b" * 64
        self.args.package_pin.write_text(json.dumps(pin))
        result = self.validator()
        self.assertEqual(result.returncode, 1)
        self.assertIn("pins disagree", result.stderr)


if __name__ == "__main__":
    unittest.main()
