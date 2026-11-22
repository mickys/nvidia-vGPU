"""Controls for Kernel-Process XML ingestion; records here are synthetic."""

import hashlib
import importlib.util
import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))

spec = importlib.util.spec_from_file_location(
    "ingest_browser_etw", Path(__file__).resolve().parents[1] / "tools/ingest-browser-etw.py")
trace = importlib.util.module_from_spec(spec)
spec.loader.exec_module(trace)
IMAGE = r"\Device\HarddiskVolume3\Browser\brave.exe"
MODULE = r"\Device\HarddiskVolume3\Store\osvgpu-wddm-umd.dll"


def xml(event, seconds, **fields):
    stamp = f"2026-11-19T17:00:{seconds:02d}Z"
    data = "".join(f'<Data Name="{key}">{value}</Data>' for key, value in fields.items())
    return (
        '<Event xmlns="http://schemas.microsoft.com/win/2004/08/events/event"><System>'
        f'<Provider Guid="{trace.PROVIDER}"/><EventID>{event}</EventID><Version>2</Version>'
        f'<TimeCreated SystemTime="{stamp}"/><Execution ProcessID="999"/>'
        '<Computer>test-host</Computer></System>'
        f'<EventData>{data}</EventData></Event>'
    )


def start(pid, second, parent, creation, command=""):
    return xml(1, second, ProcessID=pid, ParentProcessID=parent, SessionID=1,
               CreateTime=creation, ImageName=IMAGE, CommandLine=command)


def stop(pid, second, creation, code="0"):
    fields = {"ExitCode": code} if code is not None else {}
    return xml(2, second, ProcessID=pid, CreateTime=creation, ImageName="brave.exe",
               ExitTime=f"2026-11-19T17:00:{second:02d}Z", **fields)


def image(pid, second, event=5):
    return xml(event, second, ProcessID=pid, ImageBase="0x10000", ImageName=MODULE)


class Ingest(unittest.TestCase):
    def setUp(self):
        self.root = [start(10, 1, 8, "root"), stop(10, 40, "root")]
        self.meta = {
            "computer": "test-host", "boot": "2026-11-19T16:59:00Z",
            "start": "2026-11-19T17:00:00Z", "end": "2026-11-19T17:00:45Z",
            "events_lost": 0, "buffers_lost": 0, "buffers_written": 3,
            "size_limited": False, "ci_records": 0,
        }

    def ingest(self, rows):
        self.meta["kernel_records"] = len(rows)
        self.meta["provider_records"] = len(rows)
        return trace.ingest(self.meta, rows, [], {"osvgpu-wddm-umd.dll": {}}, 10, IMAGE, 1)

    def test_short_lived_reused_pid_in_unordered_export(self):
        rows = self.root + [
            start(12, 3, 10, "a", "brave.exe --type=gpu-process"), image(12, 4),
            image(12, 5, 6), stop(12, 6, "a"),
            start(12, 8, 10, "b"), image(12, 9), stop(12, 10, "b"),
        ]
        report = self.ingest(rows[::-1])
        self.assertEqual([p["role"] for p in report["processes"]], ["candidate", "gpu", "candidate"])
        self.assertEqual(len({p["key"] for p in report["processes"]}), 3)
        self.assertEqual([e["pid"] for e in report["loads"]], [12, 12])
        self.assertEqual([e["process_key"] for e in report["loads"]], ["12:a", "12:b"])
        self.assertEqual([e["create_time"] for e in report["loads"]], ["a", "b"])
        self.assertEqual(len(report["unloads"]), 1)

    def test_image_birth_evidence(self):
        born = start(12, 3, 10, "old").replace("</EventData>", '<Data Name="ProcessSequenceNumber">17</Data></EventData>')
        rows = self.root + [born, stop(12, 11, "old")]
        for event in (5, 6):
            for stamp, creation, sequence in ((4, "old", "17"), (5, "new", "17"), (6, "old", "18")):
                rows.append(xml(event, stamp, ProcessID=12, ImageName=MODULE, ImageBase="0x10000",
                                CreateTime=creation, ProcessSequenceNumber=sequence))
        result = self.ingest(rows)
        for field in ("loads", "unloads"):
            self.assertEqual(len(result[field]), 1)
            self.assertEqual(result[field][0]["image_identity"], {"CreateTime": "old", "ProcessSequenceNumber": "17"})
        self.assertEqual(sum(e["kind"] == "conflicting-image-birth"
                             for e in result["unattributed_kernel_records"]), 4)

    def test_partial_boundary_blocks_pid_attribution(self):
        for boundary in (xml(1, 4, ProcessID=12, CreateTime="new"),
                         xml(2, 4, ProcessID=12), stop(12, 4, "other")):
            result = self.ingest(self.root + [start(12, 3, 10, "old"), boundary,
                                 image(12, 5), stop(12, 8, "old"), start(12, 10, 10, "later"),
                                 image(12, 11), stop(12, 12, "later")])
            self.assertEqual([e["create_time"] for e in result["loads"]], ["later"])
            self.assertIn("ambiguous-process-lifetime", [e["kind"] for e in result["unattributed_kernel_records"]])

    def test_partial_root_boundary_cuts_off_parent_attribution(self):
        result = self.ingest(self.root + [xml(1, 4, ProcessID=10, CreateTime="new"),
                             start(12, 5, 10, "child"), image(12, 6), stop(12, 8, "child")])
        self.assertEqual(result["processes"], [])
        self.assertEqual(result["loads"], [])

    def test_scope_metadata_and_mixed_boot(self):
        with_id = [line.replace("<Computer>", "<BootId>boot-1</BootId><Computer>")
                   for line in self.root]
        self.meta["ci_xpath"] = "fixture UTC query"
        report = self.ingest(with_id)
        self.assertEqual(report["boot_id"], "boot-1")
        self.assertEqual(report["capture"], self.meta)
        self.assertEqual(report["ci_export"]["xpath"], self.meta["ci_xpath"])
        self.assertEqual(report["ci_export"]["records"], 0)
        self.assertEqual(report["ci_export"]["sha256"],
                         "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855")
        self.assertIsNone(report["ci_export"]["events_lost"])
        with self.assertRaisesRegex(ValueError, "mixed boot"):
            self.ingest([with_id[0], with_id[1].replace("boot-1", "boot-2")])
        with self.assertRaisesRegex(ValueError, "mixed boot"):
            self.ingest([self.root[0], self.root[1].replace(
                "<Computer>", "<Boot>2026-11-19T16:58:00Z</Boot><Computer>")])

    def test_raw_unsigned_exit_and_reused_pid(self):
        report = self.ingest([
            start(10, 1, 8, "root"), stop(10, 40, "root", "0"),
            start(12, 3, 10, "a", "brave.exe --type=gpu-process"),
            stop(12, 6, "a", "3221225477"),
            start(12, 8, 10, "b", "brave.exe --type=gpu-process"),
            stop(12, 10, "b", "0xffffffff"),
            start(13, 12, 10, "candidate"), stop(13, 20, "candidate", "7"),
        ])
        root, first, second = report["process_exits"]
        self.assertEqual((root["role"], root["exit"]["code"]), ("root", 0))
        self.assertEqual((first["create_time"], first["exit"]["code"]), ("a", 0xc0000005))
        self.assertEqual(second["exit"]["raw_code"], "0xffffffff")
        self.assertEqual(second["exit"]["code"], 0xffffffff)
        self.assertEqual(second["exit"]["event_version"], "2")
        self.assertEqual(second["exit"]["exit_time"], "2026-11-19T17:00:10Z")
        self.assertEqual(report["processes"][-1]["exit"]["code"], 7)

    def test_missing_invalid_and_conflicting_creation_exits(self):
        report = self.ingest([
            start(10, 1, 8, "root"), stop(10, 39, "different", "0"),
            start(12, 3, 10, "a", "brave.exe --type=gpu-process"),
            stop(12, 6, "a", None),
            start(13, 8, 10, "b", "brave.exe --type=gpu-process"),
            stop(13, 10, "b", "4294967296"),
            xml(2, 11, ProcessID=13, ExitCode="0"),
        ])
        self.assertEqual([row["exit"]["reason"] for row in report["process_exits"]],
                         ["missing-stop", "missing-exit-code", "invalid-uint32"])
        self.assertTrue(all(row["exit"]["code"] is None for row in report["process_exits"]))
        self.assertIn("unmatched-stop", [gap["kind"] for gap in report["unattributed_kernel_records"]])
        self.assertIn("partial-process-boundary",
                      [gap["kind"] for gap in report["unattributed_kernel_records"]])

    def test_missing_start_and_stop_are_not_lifetimes(self):
        report = self.ingest(self.root + [
            image(12, 5), stop(12, 6, "missing"),
            start(13, 7, 10, "no-end"), image(13, 8),
        ])
        self.assertEqual(len(report["processes"]), 1)
        self.assertFalse(report["loads"])
        self.assertEqual([e["kind"] for e in report["unattributed_kernel_records"]],
                         ["missing-stop", "unattributed-image", "unattributed-image"])

    def test_raw_substitution_and_counter_mismatch_fail_closed(self):
        # Exercise the ordinary CLI with Windows PowerShell UTF-8 BOM and CRLF.
        with tempfile.TemporaryDirectory(dir=os.environ.get("TMPDIR")) as directory:
            capture = Path(directory)
            files = {"kernel.etl": b"etl fixture", "ci.evtx": b"evtx fixture",
                     "kernel.xml.txt": ("\ufeff" + "\r\n".join(self.root) + "\r\n").encode("utf-8"),
                     "ci.xml.txt": b"\xef\xbb\xbf"}
            for name, data in files.items():
                (capture / name).write_bytes(data)
            meta = dict(self.meta, kernel_records=2, provider_records=2,
                        etl_sha256=hashlib.sha256(files["kernel.etl"]).hexdigest(),
                        ci_evtx_sha256=hashlib.sha256(files["ci.evtx"]).hexdigest(),
                        kernel_sha256=hashlib.sha256(files["kernel.xml.txt"]).hexdigest(),
                        ci_sha256=hashlib.sha256(files["ci.xml.txt"]).hexdigest())
            (capture / "capture.json").write_text(json.dumps(meta))
            expected = capture / "expected.json"
            expected.write_text(json.dumps({"osvgpu-wddm-umd.dll": {}}))
            command = [sys.executable, str(Path(__file__).resolve().parents[1] / "tools/ingest-browser-etw.py"),
                       str(capture), str(expected), "--root-pid", "10", "--image", IMAGE,
                       "--session", "1"]
            def run():
                return subprocess.run(command, capture_output=True, text=True)
            self.assertEqual(run().returncode, 0)
            for name in files:
                original = (capture / name).read_bytes()
                (capture / name).write_bytes(original + b"x")
                result = run()
                self.assertEqual(result.returncode, 2, name)
                self.assertIn("hash mismatch", result.stderr)
                (capture / name).write_bytes(original)
            meta["provider_records"] = 3
            (capture / "capture.json").write_text(json.dumps(meta))
            result = run()
            self.assertEqual(result.returncode, 2)
            self.assertIn("counts disagree", result.stderr)

    def test_opt_in_tdh_payload_identity(self):
        with self.assertRaisesRegex(ValueError, "empty native payload replay"):
            trace.verify_payload_identity([], [])
        utc = "2026-11-19T17:00:01Z"
        line = start(10, 1, 8, utc).replace("<Version>2</Version>", "<Version>4</Version>").replace(
            '<Execution ProcessID="999"/>', '<Opcode>0</Opcode><Execution ProcessID="999" ThreadID="7"/>')
        fields = {"type": "kernel_process_record", "provider": trace.PROVIDER,
                  "event_id": 1, "version": 4, "opcode": 0,
                  "time_filetime": trace.utc_filetime(utc), "header_pid": 999,
                  "header_tid": 7, "payload_length": 42,
                  "payload_fnv1a64": "0123456789abcdef", "tdh_status": 0,
                  "schema_size": 1024, "schema_version": 4, "schema_status": "ok",
                  "pid_status": 0, "decoded_pid": 10, "birth_status": 0,
                  "decoded_birth": trace.utc_filetime(utc)}
        summary = {"type": "etl_summary", "events_lost": 0, "buffers_lost": 0,
                   "buffers_written": 1, "provider_records": 1}
        def check(row, xml_line=line):
            return trace.verify_payload_identity([xml_line], [json.dumps(row), json.dumps(summary)])
        self.assertEqual(check(fields), 1)
        for change in ({"decoded_pid": 11}, {"decoded_birth": 1},
                       {"schema_status": "unsupported_version"}, {"pid_status": 1},
                       {"schema_version": 2}):
            with self.subTest(change=change), self.assertRaises(ValueError):
                check(dict(fields, **change))
        with self.assertRaises(ValueError):
            check(fields, line.replace('Name="ProcessID">10<', 'Name="ProcessID">11<'))
        with self.assertRaises(ValueError):
            trace.verify_payload_identity([line, line], [json.dumps(fields), json.dumps(summary)])

    def test_lost_trace_fails_closed(self):
        self.meta["events_lost"] = 4
        with self.assertRaisesRegex(ValueError, "lost"):
            self.ingest(self.root)

    def test_overlapping_identity_fails_closed(self):
        with self.assertRaisesRegex(ValueError, "overlapping lifetime"):
            self.ingest(self.root + [start(12, 3, 10, "a"), start(12, 4, 10, "b"),
                                     stop(12, 6, "a"), stop(12, 7, "b")])


if __name__ == "__main__":
    unittest.main()
