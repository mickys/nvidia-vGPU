"""Offline evidence controls. No Windows observations are synthesized by the tool."""

import copy
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from check_browser_module_identity import MODULES, correlate, export_digest, parse_ci


class BrowserIdentity(unittest.TestCase):
    def setUp(self):
        self.boot = "2026-11-19T17:40:00Z"
        self.activity = "{12345678-1234-1234-1234-123456789abc}"
        self.when = "2026-11-19T17:41:12Z"
        self.exe = r"\Device\HarddiskVolume3\Browser\firefox.exe"
        self.name = MODULES[0]
        self.module = "\\Device\\HarddiskVolume3\\Store\\" + self.name
        self.capture = {
            "computer": "test-host", "boot": self.boot, "start": "2026-11-19T17:41:00Z",
            "end": "2026-11-19T17:42:00Z", "ci_file": True,
            "expected": {name: {"path": "\\Device\\HarddiskVolume3\\Store\\" + name,
                                "sha256": "a" * 64} for name in MODULES},
            "processes": [{"key": "p1", "pid": 1234, "image": self.exe,
                           "first": "2026-11-19T17:41:02Z", "last": "2026-11-19T17:41:22Z",
                           "role": "gpu", "basis": "lifetime", "create_time": "birth-a",
                           "start_line": 1, "stop_line": 4}],
            "loads": [{"pid": 1234, "utc": self.when, "image": self.exe,
                       "path": self.module, "source": "test:1", "kind": "image-load"}],
            "disk": [{"path": self.module, "utc": self.when, "sha256": "a" * 64,
                      "signature": {"status": "Valid", "signer": "fixture"}}],
        }

    def test_load_and_disk_remain_distinct(self):
        observation = correlate(self.capture, [])["processes"][0]
        self.assertEqual(observation["modules"][self.name]["load"], "expected-path")
        self.assertEqual(observation["modules"][self.name]["disk"], "matches")
        self.assertEqual(observation["modules"][MODULES[1]]["load"], "unobserved")
        self.assertEqual(observation["ci_assessment"], "no-correlated-expected-file-rejection-observed")

    def test_distinct_directory_with_ligature(self):
        for module in self.capture["expected"].values():
            module["path"] = module["path"].replace("Store", "FileRepository")
        self.capture["loads"][0]["path"] = self.module.replace("Store", "\ufb01leRepository")
        result = correlate(self.capture, [])["processes"][0]["modules"][self.name]
        self.assertNotEqual(result["load"], "expected-path")

    def test_wrong_volume_and_disk_hash(self):
        self.capture["loads"][0]["path"] = self.module.replace("Volume3", "Volume4")
        self.capture["disk"][0]["sha256"] = "b" * 64
        module = correlate(self.capture, [])["processes"][0]["modules"][self.name]
        self.assertEqual((module["load"], module["disk"]), ("different-path", "unobserved"))
        result = correlate(self.capture, [])
        self.assertEqual(result["expected_disk_inventory"][self.name]["status"], "mismatch")
        self.assertEqual(module["observed_path_inventory"][0]["status"], "unobserved")

    def test_wrong_image_and_outside_process_window(self):
        self.capture["loads"][0]["image"] = self.exe.replace("firefox", "brave")
        self.capture["loads"].append(dict(self.capture["loads"][0], image=self.exe,
                                          utc="2026-11-19T17:41:40Z"))
        result = correlate(self.capture, [])
        self.assertEqual([item["matches"] for item in result["unattributed"]], [["p1"], []])

    def test_ambiguous_pid_and_multiple_module_paths(self):
        duplicate = copy.copy(self.capture["processes"][0])
        self.capture["processes"].append(dict(duplicate, key="p2", basis="observations",
                                               image=self.exe.replace("firefox", "brave")))
        result = correlate(self.capture, [])
        self.assertEqual(result["unattributed"][0]["matches"], ["p1", "p2"])
        self.capture["processes"].pop()
        self.capture["loads"].append(dict(self.capture["loads"][0],
                                          path=self.module.replace("Store", "Other")))
        module = correlate(self.capture, [])["processes"][0]["modules"][self.name]
        self.assertEqual(module["load"], "ambiguous-paths")

    def xml(self, event, record, *, activity=None, host="test-host", file=None, boot=None):
        fields = {}
        if event == 3033:
            fields = {"FileNameBuffer": file or self.module, "ProcessNameBuffer": self.exe,
                      "RequestedPolicy": "8", "ValidatedPolicy": "1", "Status": "3221226536"}
        if boot:
            fields["Boot"] = boot
        data = "".join(f'<Data Name="{key}">{value}</Data>' for key, value in fields.items())
        return f"""<Event xmlns="http://schemas.microsoft.com/win/2004/08/events/event">
<System><Provider Name="Microsoft-Windows-CodeIntegrity"/><EventID>{event}</EventID>
<TimeCreated SystemTime="{self.when}"/><EventRecordID>{record}</EventRecordID>
<Execution ProcessID="1234"/><Correlation ActivityID="{activity or self.activity}"/>
<Channel>Microsoft-Windows-CodeIntegrity/Operational</Channel><Computer>{host}</Computer>
</System><EventData>{data}</EventData></Event>""".replace("\n", "")

    def envelope(self, lines, **extra):
        self.capture["ci_export"] = {
            **{key: self.capture[key] for key in ("boot", "computer", "start", "end")},
            "records": len(lines), "query_complete": True, "sha256": export_digest(lines),
            "xpath": "fixture bounds", "events_lost": None, **extra,
        }

    def test_ci_deny_and_signature_activity(self):
        lines = [self.xml(3033, 1, boot=self.boot), self.xml(3089, 2, boot=self.boot),
                 self.xml(3089, 3, host="other-host", boot=self.boot)]
        process = correlate(self.capture, parse_ci(lines))["processes"][0]
        self.assertEqual(process["ci_assessment"], "expected-file-rejection-in-traced-lifetime")
        self.assertEqual(process["ci_denials"][0]["signature_record_ids"], [2])

    def test_explicit_mixed_boot_rejected(self):
        for collection in ("processes", "loads", "disk"):
            with self.subTest(collection=collection):
                capture = copy.deepcopy(self.capture)
                capture[collection][0]["boot"] = "2026-11-19T17:39:00Z"
                with self.assertRaisesRegex(ValueError, "mixed boot"):
                    correlate(capture, [])
        with self.assertRaisesRegex(ValueError, "mixed boot"):
            correlate(self.capture, parse_ci([self.xml(3033, 1, boot="2026-11-19T17:39:00Z")]))

    def test_missing_birth_stop_and_overlapping_lifetimes(self):
        for field in ("create_time", "start_line", "stop_line"):
            capture = copy.deepcopy(self.capture)
            del capture["processes"][0][field]
            with self.assertRaisesRegex(ValueError, "birth/stop"):
                correlate(capture, [])
        old = self.capture["processes"][0]
        self.capture["processes"].append(dict(old, key="other", start_line=5, stop_line=8,
                                              create_time="birth-b", image=old["image"]+".other"))
        with self.assertRaisesRegex(ValueError, "overlapping traced lifetimes"):
            correlate(self.capture, [])

    def test_live_snapshot_requires_birth_for_lifetime(self):
        load = self.capture["loads"][0]
        load["kind"] = "live-module"
        result = correlate(self.capture, [])
        self.assertEqual(result["unattributed"][0]["reason"], "snapshot-process-birth-unverified")
        self.assertEqual(result["processes"][0]["modules"][self.name]["load"], "unobserved")
        load["create_time"] = "birth-a"
        module = correlate(self.capture, [])["processes"][0]["modules"][self.name]
        self.assertEqual(module["association"], "lifetime")

    def test_birth_mismatch_is_unattributed(self):
        self.capture["loads"][0]["create_time"] = "different-birth"
        report = correlate(self.capture, [])
        self.assertEqual(report["processes"][0]["modules"][self.name]["load"], "unobserved")
        self.assertEqual(report["unattributed"][0]["load"]["create_time"], "different-birth")

    def test_observation_span_keeps_weaker_label(self):
        self.capture["processes"][0]["basis"] = "observations"
        report = correlate(self.capture, parse_ci([self.xml(3033, 1)]))
        process = report["processes"][0]
        self.assertEqual(process["ci_assessment"], "expected-file-rejection-in-observation-span")
        self.assertEqual(process["modules"][self.name]["association"], "observations")

    def test_alternate_path_and_hash_scope(self):
        other = self.module.replace("Store", "Alternate")
        load = self.capture["loads"][0]
        load.update(path=other, sha256="b" * 64)
        self.capture["disk"].append(dict(self.capture["disk"][0], path=other, sha256="c" * 64))
        report = correlate(self.capture, [])
        module = report["processes"][0]["modules"][self.name]
        self.assertEqual(module["load"], "different-path")
        self.assertEqual(module["events"][0]["sha256"], "b" * 64)
        self.assertEqual(module["mapped_identity"], ["unverified"])
        self.assertEqual(module["observed_path_inventory"][0]["observations"][0]["sha256"], "c" * 64)
        self.assertEqual(report["expected_disk_inventory"][self.name]["status"], "matches")
        load["identity"] = {"kind": "mapped-file", "source": "linked-file:test", "sha256": "d"*64}
        result = correlate(self.capture, [])["processes"][0]["modules"][self.name]
        self.assertEqual(result["mapped_identity"], ["alternate-mapped-file-hash-observed"])
        self.assertEqual(result["events"][0]["identity"]["sha256"], "d"*64)
        self.assertEqual(report["expected_disk_inventory"][self.name]["expected_media_sha256"], "a"*64)
        load["path"] = self.module
        result = correlate(self.capture, [])["processes"][0]["modules"][self.name]
        self.assertEqual(result["mapped_identity"], ["mapped-file-hash-mismatch"])
        load["identity"]["kind"] = "mapped-bytes"
        result = correlate(self.capture, [])["processes"][0]["modules"][self.name]
        self.assertEqual(result["mapped_identity"], ["mapped-bytes-measured"])

    def test_wrong_path_same_basename_never_expected_file_denial(self):
        process = correlate(self.capture, parse_ci([
            self.xml(3033, 1, file=self.module.replace("Store", "Alternate"))
        ]))["processes"][0]
        self.assertFalse(process["ci_denials"])
        self.assertEqual(process["ci_other_path_denials"][0]["record"], 1)
        self.assertEqual(process["ci_assessment"], "no-correlated-expected-file-rejection-observed")

    def test_ci_bound_export_preserved_and_mismatch_rejected(self):
        lines = [self.xml(3033, 1), self.xml(3089, 2)]
        self.capture["capture"] = {"events_lost": 0, "buffers_lost": 0}
        report = correlate(self.capture, parse_ci(lines))
        self.assertEqual(report["processes"][0]["ci_denials"][0]["signature_join"], "boot-unverified")
        self.assertEqual(report["processes"][0]["ci_assessment"],
                         "expected-file-rejection-in-lifetime-window-boot-unverified")
        self.envelope(lines)
        report = correlate(self.capture, parse_ci(lines), lines)
        self.assertTrue(report["ci_export_same_boot"])
        self.assertEqual(report["capture"], self.capture["capture"])
        self.assertEqual(report["ci_export"], self.capture["ci_export"])
        self.assertEqual(report["processes"][0]["ci_denials"][0]["signature_record_ids"], [2])
        self.assertEqual(len(report["ci_records"]), 2)
        with self.assertRaisesRegex(ValueError, "export envelope"):
            correlate(self.capture, parse_ci(lines), list(reversed(lines)))

    def test_known_incomplete_trace_cannot_supply_lifetime(self):
        self.capture["capture"] = {"events_lost": 1, "buffers_lost": 0}
        with self.assertRaisesRegex(ValueError, "incomplete kernel capture"):
            correlate(self.capture, [])

    def test_traced_boundary_tick_and_birth_key(self):
        p = self.capture["processes"][0]
        p["last"] = "2026-11-19T17:41:12.0000001Z"
        self.capture["loads"][0].update(utc="2026-11-19T17:41:12.0000002Z", process_key="p1")
        self.assertEqual(correlate(self.capture, [])["unattributed"][0]["matches"], [])
        self.capture["loads"][0].update(utc=self.when, process_key="another")
        self.assertEqual(correlate(self.capture, [])["unattributed"][0]["matches"], ["p1"])

    def test_ci_activity_collision_and_known_loss(self):
        lines = [self.xml(3033, 1), self.xml(3089, 2),
                 self.xml(3033, 3, file=self.module.replace("Store", "Other"))]
        self.envelope(lines)
        process = correlate(self.capture, parse_ci(lines), lines)["processes"][0]
        self.assertEqual(process["ci_denials"][0]["signature_join"], "ambiguous-activity")
        self.assertFalse(process["ci_denials"][0]["signature_record_ids"])
        lines.pop()
        self.envelope(lines)
        self.capture["ci_export"]["events_lost"] = 1
        process = correlate(self.capture, parse_ci(lines), lines)["processes"][0]
        self.assertEqual(process["ci_denials"][0]["signature_join"], "capture-loss")


if __name__ == "__main__":
    unittest.main()
