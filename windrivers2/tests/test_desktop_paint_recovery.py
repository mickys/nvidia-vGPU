import base64
from concurrent.futures import ThreadPoolExecutor
from threading import Event
import hashlib
import io
import json
from pathlib import Path, PureWindowsPath
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

READER = Path(__file__).resolve().parents[1] / "tools" / "recover_desktop_paint.py"
sys.path.insert(0, str(READER.parent))
import run_desktop_paint_guest as guest
from recover_desktop_paint import MAX_PAIR_BYTES, recover_frames


def records(frame):
    client = f"frame={frame} client_colorref=004329CB client_guard=00532F1D\n"
    desktop = (
        f"frame={frame} client_xy=100,70 screen_xy=140,110 guard_xy=70,65 "
        "hwnd=0000000000040068 hit=0000000000040068 pid=312 observer_pid=312 "
        "owned=1 expected_argb=FFCB2943 desktop_colorref=004329CB "
        "desktop_argb=FFCB2943 desktop_guard=00532F1D expected_guard=00532F1D match=1\n"
    )
    return client.encode(), desktop.encode()


class RecoveryTest(unittest.TestCase):
    def check_recovery(self, payload, expected_ids, expected_tail):
        frames, tail = recover_frames(io.BytesIO(payload))
        self.assertEqual([frame["frame"] for frame in frames], expected_ids)
        self.assertEqual(tail, expected_tail)

    def test_complete_and_empty(self):
        self.check_recovery(b"", [], "clean")
        payload = b"".join(record for frame in range(1, 5) for record in records(frame))
        self.check_recovery(payload, [1, 2, 3, 4], "clean")
        self.check_recovery(payload.replace(b"\n", b"\r\n"), [1, 2, 3, 4], "clean")
        self.check_recovery(payload + b"f", [1, 2, 3, 4], "malformed")

    def test_every_torn_second_frame(self):
        first = b"".join(records(1))
        second = b"".join(records(2))
        for end in range(1, len(second)):
            with self.subTest(end=end):
                self.check_recovery(first + second[:end], [1], "incomplete")

    def test_malformed_order_stops_at_first_error(self):
        first = b"".join(records(1))
        client, desktop = records(2)
        for bad_pair in (desktop + client, client + records(3)[1], first,
                         b"".join(records(3)), client + b"frame=2 client_xy=0,0\n"):
            with self.subTest(bad_pair=bad_pair):
                self.check_recovery(first + bad_pair + client + desktop, [1], "malformed")

    def test_oversized_line_read_is_bounded(self):
        source = io.BytesIO(b"x" * (MAX_PAIR_BYTES * 3))
        self.assertEqual(recover_frames(source), ([], "malformed"))
        self.assertEqual(source.tell(), MAX_PAIR_BYTES + 1)

    def test_exit_status_is_independent_of_recovered_pairs(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "probe.frames"
            path.write_bytes(b"".join(records(1) + records(2)))
            run = subprocess.run([sys.executable, str(READER), str(path), "1"],
                                 capture_output=True, text=True, check=True)
        result = json.loads(run.stdout)
        self.assertEqual(result["process_status"], 1)
        self.assertEqual([frame["frame"] for frame in result["frames"]], [1, 2])
        self.assertEqual(result["tail"], "clean")


class GuestRetrievalTest(unittest.TestCase):
    def test_resume_after_partial_transfer_timeout(self):
        for change in ("unchanged", "identity", "state", "last_run", "result",
                       "replaced", "removed", "local", "retry_timeout", "late_inventory",
                       "late_identity", "overlap", "failed_inventory", "malformed_inventory",
                       "original_overlap", "malformed_status", "invalid_status", "prelaunch",
                       "missing_file", "wrong_probe"):
            with self.subTest(change=change):
                self.check_interrupted_resume(change)

    def test_cleanup_requires_passing_launched_diagnostic(self):
        for change in ("one_pair", "dirty_tail", "task_failure", "child_failure",
                       "watchdog", "worker_error"):
            with self.subTest(change=change):
                self.check_interrupted_resume(change)

    def test_resume_after_report_before_cleanup_dispatch(self):
        for change in ("before_dispatch", "before_dispatch_absent", "before_dispatch_torn_write"):
            with self.subTest(change=change):
                self.check_interrupted_resume(change)

    def test_resume_after_marker_publication_or_legacy_damage(self):
        for change in ("dispatch_directory_sync", "dispatch_legacy_present",
                       "dispatch_legacy_absent"):
            with self.subTest(change=change):
                self.check_interrupted_resume(change)

    def test_contradictory_prelaunch_evidence_retains_staging(self):
        for change in ("prelaunch_frames", "prelaunch_resume", "prelaunch_redirect"):
            with self.subTest(change=change):
                self.check_interrupted_resume(change)

    def test_failed_live_inventory_responses_are_preserved(self):
        self.check_interrupted_resume("failed_live_inventory")

    def test_resume_after_lost_cleanup_acknowledgement(self):
        for change in ("lost_ack", "lost_ack_prelaunch", "lost_ack_partial",
                       "lost_ack_corrupt_local", "lost_ack_never_executed",
                       "lost_ack_verify_timeout", "lost_ack_failed_receipt"):
            with self.subTest(change=change):
                self.check_interrupted_resume(change)

    def check_interrupted_resume(self, change):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            probe = root / guest.PROBE
            probe.write_bytes(b"mock executable")
            expected = guest.digest(probe)
            evidence = root / "evidence"
            remote = guest.w11_guest.REMOTE_DIR + "-paint-" + "0" * 32
            task = "OSVGPU-DesktopPaint-" + "0" * 32
            terminal = {"state": "Ready", "last_run": "new", "result": 0}
            files = {
                "result.frames": b"".join(b"".join(records(i)) for i in range(1, 5)),
                "stdout.log": b"sample output",
                "stderr.log": b"",
                "probe-status.json": json.dumps({
                    "probe_pid": 312, "process_status": 0, "watchdog_expired": False,
                    "error": None, "sha256": expected,
                    "executable": str(PureWindowsPath(remote) / guest.PROBE),
                }).encode(),
            }
            if change == "one_pair":
                files["result.frames"] = b"".join(records(1))
            if change.startswith("prelaunch") or change == "lost_ack_prelaunch":
                status = json.loads(files["probe-status.json"])
                status.update(probe_pid=None, process_status=None, error="prelaunch hash refusal")
                files = {"probe-status.json": json.dumps(status).encode()}
                terminal["result"] = 1
                if change in ("prelaunch_frames", "prelaunch_resume"):
                    files["result.frames"] = b"".join(records(1))
                if change == "prelaunch_redirect":
                    files["stdout.log"] = b""
            if change == "dirty_tail":
                files["result.frames"] += b"f"
            if change == "task_failure":
                terminal["result"] = 1
            status_changes = {
                "child_failure": {"process_status": 7},
                "watchdog": {"watchdog_expired": True},
                "worker_error": {"error": "worker error"},
            }
            if change in status_changes:
                status = json.loads(files["probe-status.json"])
                status.update(status_changes[change])
                files["probe-status.json"] = json.dumps(status).encode()
            if change == "missing_file":
                del files["stderr.log"]
            if change == "wrong_probe":
                status = json.loads(files["probe-status.json"])
                status["sha256"] = "0" * 64
                files["probe-status.json"] = json.dumps(status).encode()
            if change == "malformed_status":
                files["probe-status.json"] = b'{"probe_pid":'
            if change == "invalid_status":
                status = json.loads(files["probe-status.json"])
                status.update(probe_pid=None)
                files["probe-status.json"] = json.dumps(status).encode()
            malformed_inventory = iter((
                "{", "null", "[]", '{"unknown":"' + "0" * 64 + '"}',
                '{"stdout.log":null}', '{"stdout.log":"invalid"}',
                '{"stdout.log":"' + "0" * 64 + '","stdout.log":"' + "1" * 64 + '"}',
            ))
            failed_live_responses = (
                (1, "partial verification stdout", "verification failed"),
                (0, "{", "malformed verification warning"),
                (0, json.dumps({"result.frames": "0" * 64}), "different inventory warning"),
            )
            live_responses = iter(failed_live_responses)
            phases = []
            pulls = []
            offsets = {}
            interrupted = True
            resuming = False
            registered_arguments = None
            cleaned = False
            task_present = staging_present = False
            transfer_entered = Event()
            release_transfer = Event()
            outcome_at_cleanup = []

            def execute(domain, executable, argv):
                nonlocal registered_arguments, cleaned, task_present, staging_present
                self.assertEqual(domain, "mock-domain")
                self.assertEqual(executable, guest.POWERSHELL)
                script = base64.b64decode(argv[-1]).decode("utf-16-le")
                self.assertIn(remote, script)
                self.assertIn(task, script)
                if ("Get-ScheduledTask |" in script and
                        "Test-Path -LiteralPath $d" in script):
                    phases.append("cleanup-verify")
                    self.assertIn(r"$_.TaskPath -eq '\' -and $_.TaskName -eq $t", script)
                    self.assertNotIn("Unregister-ScheduledTask", script)
                    self.assertNotIn("Remove-Item", script)
                    self.assertNotIn("Start-ScheduledTask", script)
                    if change == "lost_ack_verify_timeout":
                        raise subprocess.TimeoutExpired("mock presence check", 1)
                    return 0, json.dumps({"task_present": task_present,
                                          "staging_present": staging_present}), ""
                for marker, phase, output in (
                    ("Unregister-ScheduledTask", "cleanup", ""),
                    ("Task action no longer matches", "resume-verify", ""),
                    ("New-Item", "stage", ""),
                    ("Start-ScheduledTask", "start", "old"),
                    ("Get-ScheduledTaskInfo", "task", json.dumps(terminal)),
                    ("Get-FileHash", "inventory", json.dumps({
                        name: hashlib.sha256(data).hexdigest() for name, data in files.items()
                    })),
                ):
                    if marker in script:
                        phases.append(phase)
                        if phase == "inventory" and change == "failed_inventory" and not resuming:
                            return 1, "", "transient inventory failure"
                        if phase in ("inventory", "resume-verify") and change == "malformed_inventory":
                            invalid = next(malformed_inventory, None)
                            if invalid is not None:
                                return 0, invalid, ""
                        if phase == "stage":
                            staging_present = True
                        if phase == "start":
                            task_present = True
                            registered_arguments = script.split("-Argument ", 1)[1].splitlines()[0]
                        if "Task action no longer matches" in script:
                            self.assertIn(f"$actions[0].Arguments -cne {registered_arguments}", script)
                        if "Inventory no longer matches" in script:
                            for name, data in files.items():
                                digest = hashlib.sha256(data).hexdigest()
                                self.assertIn(f"$files['{name}'] -ne '{digest}'", script)
                            self.assertIn(f"$files.Count -ne {len(files)}", script)
                            self.assertLess(script.index("Inventory no longer matches"),
                                            script.index("Unregister-ScheduledTask"))
                        if phase in ("resume-verify", "cleanup"):
                            if "Task action no longer matches" in script and (
                                change == "identity" or
                                (phase == "cleanup" and change == "late_identity")
                            ):
                                return 1, "", "Task action no longer matches"
                            if "Task no longer matches" in script and change in (
                                "state", "last_run", "result"
                            ):
                                return 1, "", "Task no longer matches"
                        if phase == "cleanup":
                            report = json.loads((next(evidence.iterdir()) / "report.json").read_text())
                            outcome_at_cleanup.append(report.get("qualification_exit_code"))
                            if "Inventory no longer matches" in script and change == "late_inventory":
                                files["result.frames"] = b"late replacement"
                                return 1, "", "Inventory no longer matches"
                            self.assertIn("$info.LastRunTime.ToString('o') -ne 'new'", script)
                            self.assertIn(f"$info.LastTaskResult -ne {terminal['result']}", script)
                            marker = next(evidence.iterdir()) / guest.DISPATCH_MARKER
                            self.assertEqual(json.loads(marker.read_bytes()),
                                             {"task": task, "remote": remote})
                            if change == "lost_ack_never_executed":
                                raise subprocess.TimeoutExpired("mock QGA before execution", 1)
                            task_present = False
                            staging_present = change in ("lost_ack_partial", "lost_ack_failed_receipt")
                            cleaned = not staging_present
                            if change == "lost_ack_failed_receipt":
                                return 1, "", "mock removal failure"
                            if change == "lost_ack_verify_timeout":
                                raise KeyboardInterrupt
                            if change.startswith("lost_ack"):
                                self.assertIn("Remove-Item -LiteralPath $d", script)
                                raise subprocess.TimeoutExpired("mock cleanup acknowledgement", 1)
                        if phase == "resume-verify":
                            if change == "failed_live_inventory":
                                failed = next(live_responses, None)
                                if failed is not None:
                                    return failed
                            if not task_present:
                                return 1, "", "Task absent after cleanup"
                            output = json.dumps({name: hashlib.sha256(data).hexdigest()
                                                 for name, data in files.items()})
                        return 0, output, ""
                self.fail(script)

            def qga(domain, command, args):
                self.assertEqual(domain, "mock-domain")
                if command == "guest-file-open":
                    path = PureWindowsPath(args["path"])
                    name = path.name
                    self.assertEqual(str(path.parent), remote)
                    self.assertEqual(args["mode"], "rb")
                    if ((change == "overlap" and resuming or change == "original_overlap")
                            and name == "stdout.log"):
                        if not transfer_entered.is_set():
                            transfer_entered.set()
                            self.assertTrue(release_transfer.wait(5))
                    pulls.append(name)
                    offsets[name] = 0
                    return {"handle": name}
                name = args["handle"]
                if command == "guest-file-close":
                    del offsets[name]
                    return {}
                self.assertEqual(command, "guest-file-read")
                offset = offsets[name]
                data = files[name]
                if (interrupted or (resuming and change == "retry_timeout")) and name == "stdout.log":
                    if offset:
                        raise subprocess.TimeoutExpired("mock QGA read", 1)
                    data = data[:4]
                offsets[name] = len(data)
                return {"buf-b64": base64.b64encode(data[offset:]).decode(),
                        "eof": len(data) == len(files[name])}

            argv = ["wrapper", "mock-domain", "mock-user", str(probe), expected,
                    str(evidence), "--display", r"\\.\DISPLAY2"]
            with (patch.object(guest.w11_guest, "virsh",
                               side_effect=AssertionError("Unexpected live transport")),
                  patch.object(guest.w11_guest, "guest_exec", side_effect=execute),
                  patch.object(guest.w11_guest, "push_file") as push,
                  patch.object(guest.w11_guest, "qga", side_effect=qga),
                  patch.object(guest.uuid, "uuid4") as identity,
                  patch.object(sys, "argv", argv), patch("sys.stderr", new_callable=io.StringIO) as err,
                  patch("sys.stdout", new_callable=io.StringIO)):
                identity.return_value.hex = "0" * 32
                if change.startswith("lost_ack"):
                    interrupted = False
                    with self.assertRaises((SystemExit, KeyboardInterrupt)) as stopped:
                        guest.main()
                    self.assertIsInstance(stopped.exception, SystemExit)
                    self.assertEqual(stopped.exception.code, 1)
                    self.assertIn("Cleanup remains unconfirmed", err.getvalue())
                    if change != "lost_ack_failed_receipt":
                        self.assertIn("transport acknowledgement unavailable", err.getvalue())
                    self.assertEqual(task_present, change == "lost_ack_never_executed")
                    self.assertEqual(staging_present, change in ("lost_ack_partial",
                                            "lost_ack_never_executed", "lost_ack_failed_receipt"))
                    run, = evidence.iterdir()
                    outcome = int(change == "lost_ack_prelaunch")
                    report = (run / "report.json").read_bytes()
                    self.assertEqual(json.loads(report)["qualification_exit_code"], outcome)
                    receipt = run / "cleanup.qga.json"
                    self.assertEqual(receipt.exists(), change == "lost_ack_failed_receipt")
                    retained = {path.name: path.read_bytes() for path in run.iterdir()}
                    for name, data in files.items():
                        self.assertEqual((run / name).read_bytes(), data)
                    if change == "lost_ack_corrupt_local":
                        (run / "stdout.log").write_bytes(b"modified")
                    err.seek(0)
                    err.truncate(0)
                    with patch.object(sys, "argv", ["wrapper", "--resume", str(run)]):
                        if change in ("lost_ack_partial", "lost_ack_corrupt_local",
                                      "lost_ack_never_executed", "lost_ack_verify_timeout",
                                      "lost_ack_failed_receipt"):
                            with self.assertRaises(SystemExit) as refused:
                                guest.main()
                            self.assertEqual(refused.exception.code, 1)
                            self.assertIn("Cleanup remains unconfirmed", err.getvalue())
                            if change in ("lost_ack_partial", "lost_ack_failed_receipt",
                                          "lost_ack_never_executed"):
                                task_state = "present" if task_present else "absent"
                                self.assertIn(f"task {task} is {task_state}", err.getvalue())
                                self.assertIn(f"staging {remote} is present", err.getvalue())
                                self.assertIn("Inspect the remaining resources manually", err.getvalue())
                            if change == "lost_ack_verify_timeout":
                                self.assertIn("task and staging presence are unknown", err.getvalue())
                                self.assertIn(f"--resume {run}", err.getvalue())
                        else:
                            self.assertEqual(guest.main(), outcome)
                            self.assertIn("Cleanup verified", err.getvalue())
                            self.assertIn("task and staging are absent", err.getvalue())
                            self.assertIn(f"qualification exit code {outcome}", err.getvalue())
                            self.assertEqual(guest.main(), outcome)
                    expected_phases = ["stage", "start", "task", "inventory", "cleanup"]
                    if change != "lost_ack_corrupt_local":
                        expected_phases.append("cleanup-verify")
                    self.assertEqual(phases, expected_phases)
                    self.assertEqual(outcome_at_cleanup, [outcome])
                    self.assertEqual(pulls, list(files))
                    self.assertEqual(push.call_count, 2)
                    identity.assert_called_once()
                    self.assertEqual((run / "report.json").read_bytes(), report)
                    for name, data in retained.items():
                        if change != "lost_ack_corrupt_local" or name != "stdout.log":
                            self.assertEqual((run / name).read_bytes(), data, name)
                    return
                if change.startswith(("before_dispatch", "dispatch_")):
                    interrupted = False
                    fsync = guest.os.fsync

                    def interrupt_marker_write(data, stream, **kwargs):
                        stream.write('{"task":')
                        stream.flush()
                        self.assertEqual(Path(stream.name).read_bytes(), b'{"task":')
                        self.assertFalse((Path(stream.name).parent / guest.DISPATCH_MARKER).exists())
                        raise KeyboardInterrupt

                    def interrupt_directory_sync(fd):
                        marker = next(evidence.iterdir()) / guest.DISPATCH_MARKER
                        if marker.exists():
                            self.assertEqual(json.loads(marker.read_bytes()),
                                             {"task": task, "remote": remote})
                            raise KeyboardInterrupt
                        fsync(fd)

                    if change == "dispatch_directory_sync":
                        interruption = patch.object(guest.os, "fsync", side_effect=interrupt_directory_sync)
                    elif change == "before_dispatch_torn_write":
                        interruption = patch.object(guest.json, "dump", side_effect=interrupt_marker_write)
                    else:
                        interruption = patch.object(guest, "publish_dispatch_marker",
                                                    side_effect=KeyboardInterrupt)
                    with interruption:
                        with self.assertRaises(SystemExit) as stopped:
                            guest.main()
                        self.assertEqual(stopped.exception.code, 1)
                    run, = evidence.iterdir()
                    marker = run / guest.DISPATCH_MARKER
                    self.assertEqual(phases, ["stage", "start", "task", "inventory"])
                    self.assertEqual(outcome_at_cleanup, [])
                    self.assertEqual(list(run.glob(f".{guest.DISPATCH_MARKER}.*")), [])
                    if change.startswith("dispatch_"):
                        if change == "dispatch_directory_sync":
                            self.assertIn("Resume only checks presence with", err.getvalue())
                        else:
                            self.assertFalse(marker.exists())
                            marker.write_bytes(b'{"task":')
                        snapshot = marker.read_bytes()
                        if change == "dispatch_legacy_absent":
                            task_present = staging_present = False
                            self.assertEqual(guest.resume_probe(run), 0)
                        else:
                            with self.assertRaisesRegex(RuntimeError, "Resume only checks presence"):
                                guest.resume_probe(run)
                        if change.startswith("dispatch_legacy"):
                            self.assertIn("Cleanup dispatch is ambiguous", err.getvalue())
                        self.assertEqual(marker.read_bytes(), snapshot)
                        self.assertEqual(phases, ["stage", "start", "task", "inventory", "cleanup-verify"])
                        self.assertEqual(outcome_at_cleanup, [])
                        self.assertEqual(pulls, list(files))
                        return
                    self.assertIn("Cleanup dispatch was not sent", err.getvalue())
                    self.assertIn(f"--resume {run}", err.getvalue())
                    report = (run / "report.json").read_bytes()
                    if change == "before_dispatch_torn_write":
                        # A hard stop can leave the unpublished temporary file behind.
                        (run / f".{guest.DISPATCH_MARKER}.orphan").write_bytes(b'{"task":')
                    retained = {path.name: path.read_bytes() for path in run.iterdir()}
                    self.assertFalse((run / "cleanup-dispatched.json").exists())
                    if change == "before_dispatch_absent":
                        task_present = staging_present = False
                        with self.assertRaisesRegex(RuntimeError, "Evidence retrieval failed"):
                            guest.resume_probe(run)
                        self.assertFalse((run / "cleanup-dispatched.json").exists())
                    else:
                        self.assertEqual(guest.resume_probe(run), 0)
                        self.assertEqual(outcome_at_cleanup, [0])
                        self.assertTrue(cleaned)
                    expected_phases = ["stage", "start", "task", "inventory", "resume-verify"]
                    if change != "before_dispatch_absent":
                        expected_phases.append("cleanup")
                    self.assertEqual(phases, expected_phases)
                    self.assertEqual(pulls, list(files))
                    self.assertEqual((run / "report.json").read_bytes(), report)
                    for name, data in retained.items():
                        self.assertEqual((run / name).read_bytes(), data, name)
                    return
                failed_diagnostics = {"one_pair": 1, "dirty_tail": 1, "task_failure": 1,
                                      "child_failure": 7, "watchdog": 124, "worker_error": 1}
                if change in failed_diagnostics:
                    interrupted = False
                    outcome = failed_diagnostics[change]
                    self.assertEqual(guest.main(), outcome)
                    run, = evidence.iterdir()
                    report = json.loads((run / "report.json").read_text())
                    self.assertEqual(report["qualification_exit_code"], outcome)
                    self.assertEqual(guest.resume_probe(run), outcome)
                    self.assertIn("Guest evidence retained", err.getvalue())
                    self.assertFalse((run / "cleanup-dispatched.json").exists())
                    self.assertTrue(task_present and staging_present)
                    self.assertEqual(phases, ["stage", "start", "task", "inventory"])
                    self.assertEqual(pulls, list(files))
                    for name, data in files.items():
                        self.assertEqual((run / name).read_bytes(), data)
                    return
                if change == "original_overlap":
                    interrupted = False
                    with ThreadPoolExecutor(max_workers=1) as pool:
                        original = pool.submit(guest.main)
                        try:
                            self.assertTrue(transfer_entered.wait(5))
                            run, = evidence.iterdir()
                            self.assertEqual(json.loads(guest.saved_stdout(run, "task")), terminal)
                            prior = {path.name: path.read_bytes() for path in run.iterdir()}
                            with self.assertRaisesRegex(RuntimeError, "already in progress"):
                                guest.resume_probe(run)
                            self.assertEqual({path.name: path.read_bytes() for path in run.iterdir()},
                                             prior)
                            self.assertEqual(phases, ["stage", "start", "task", "inventory"])
                        finally:
                            release_transfer.set()
                        self.assertEqual(original.result(timeout=5), 0)
                    self.assertEqual(pulls, list(files))
                    self.assertEqual(outcome_at_cleanup, [0])
                    self.assertTrue(cleaned)
                    return
                if change == "malformed_inventory":
                    interrupted = False
                    with self.assertRaises(SystemExit) as stopped:
                        guest.main()
                    self.assertEqual(stopped.exception.code, 1)
                    run, = evidence.iterdir()
                    for retry in range(7):
                        with self.subTest(retry=retry):
                            failed_snapshot = (run / "inventory.qga.json").read_bytes()
                            self.assertEqual(json.loads(failed_snapshot)["exitcode"], 0)
                            self.assertFalse((run / "report.json").exists())
                            self.assertEqual(pulls, [])
                            self.assertTrue(task_present and staging_present)
                            if retry < 6:
                                with self.assertRaisesRegex(RuntimeError, "Resume with"):
                                    guest.resume_probe(run)
                            else:
                                self.assertEqual(guest.resume_probe(run), 0)
                            self.assertEqual((run / f"inventory-failed-{retry + 1}.qga.json")
                                             .read_bytes(), failed_snapshot)
                    self.assertEqual(phases, ["stage", "start", "task", "inventory"] +
                                     ["resume-verify"] * 7 + ["cleanup"])
                    self.assertEqual(pulls, list(files))
                    self.assertEqual(outcome_at_cleanup, [0])
                    self.assertTrue(cleaned)
                    return
                if change in ("prelaunch_frames", "prelaunch_resume", "prelaunch_redirect"):
                    interrupted = False
                    message = "prelaunch status conflicts with probe output"
                    if change == "prelaunch_resume":
                        with patch.object(guest, "collect", side_effect=subprocess.TimeoutExpired(
                                "mock evidence collection", 1)):
                            with self.assertRaises(SystemExit) as stopped:
                                guest.main()
                        self.assertEqual(stopped.exception.code, 1)
                        run, = evidence.iterdir()
                        self.assertFalse((run / "report.json").exists())
                        with self.assertRaisesRegex(RuntimeError, message):
                            guest.resume_probe(run)
                    else:
                        with self.assertRaises(SystemExit) as stopped:
                            guest.main()
                        self.assertEqual(stopped.exception.code, 1)
                        self.assertIn(message, err.getvalue())
                        run, = evidence.iterdir()
                    report = json.loads((run / "report.json").read_text())
                    self.assertEqual(report["qualification_exit_code"], 1)
                    self.assertEqual(len(report["frames"]), int("result.frames" in files))
                    self.assertFalse((run / "cleanup-dispatched.json").exists())
                    with self.assertRaisesRegex(RuntimeError, message):
                        guest.resume_probe(run)
                    guest.save_json(run / "cleanup-dispatched.json", {"task": task, "remote": remote})
                    with self.assertRaisesRegex(RuntimeError, "Cleanup remains unconfirmed.*" + message):
                        guest.resume_probe(run)
                    expected_phases = ["stage", "start", "task", "inventory"]
                    if change == "prelaunch_resume":
                        expected_phases.append("resume-verify")
                    self.assertEqual(phases, expected_phases)
                    self.assertTrue(task_present and staging_present)
                    for name, data in files.items():
                        self.assertEqual((run / name).read_bytes(), data)
                    return
                if change in ("prelaunch", "missing_file", "wrong_probe",
                              "malformed_status", "invalid_status"):
                    interrupted = False
                    if change == "prelaunch":
                        self.assertEqual(guest.main(), 1)
                        self.assertEqual(outcome_at_cleanup, [1])
                        self.assertTrue(cleaned)
                    else:
                        with self.assertRaises(SystemExit) as refused:
                            guest.main()
                        self.assertEqual(refused.exception.code, 1)
                        self.assertIn("Guest evidence retained", err.getvalue())
                        self.assertEqual(outcome_at_cleanup, [])
                        self.assertFalse(cleaned)
                    run, = evidence.iterdir()
                    report = json.loads((run / "report.json").read_text())
                    self.assertEqual(report["qualification_exit_code"], 1)
                    if change in ("malformed_status", "invalid_status"):
                        self.assertIn("probe_status_error", report)
                        self.assertEqual(len(report["frames"]), 4)
                        self.assertTrue(task_present and staging_present)
                        with self.assertRaisesRegex(RuntimeError, "Malformed probe status"):
                            guest.resume_probe(run)
                        self.assertEqual(phases, ["stage", "start", "task", "inventory"])
                    for name, data in files.items():
                        self.assertEqual((run / name).read_bytes(), data)
                    return
                with self.assertRaises(SystemExit) as stopped:
                    guest.main()
                self.assertEqual(stopped.exception.code, 1)
                run, = evidence.iterdir()
                if change == "failed_inventory":
                    inventory_path = run / "inventory.qga.json"
                    failed_snapshot = inventory_path.read_bytes()
                    self.assertEqual(json.loads(failed_snapshot)["exitcode"], 1)
                    self.assertFalse((run / "report.json").exists())
                    self.assertEqual(pulls, [])
                    self.assertEqual(phases, ["stage", "start", "task", "inventory"])
                    self.assertIn("--resume", err.getvalue())
                    interrupted = False
                    resuming = True
                    with patch.object(sys, "argv", ["wrapper", "--resume", str(run)]):
                        self.assertEqual(guest.main(), 0)
                    inventory = json.loads(inventory_path.read_text())
                    self.assertEqual((run / "inventory-failed-1.qga.json").read_bytes(),
                                     failed_snapshot)
                    self.assertEqual(inventory["exitcode"], 0)
                    self.assertEqual(json.loads(inventory["stdout"]), {
                        name: hashlib.sha256(data).hexdigest() for name, data in files.items()
                    })
                    self.assertEqual(phases, ["stage", "start", "task", "inventory",
                                              "resume-verify", "cleanup"])
                    self.assertEqual(pulls, list(files))
                    self.assertEqual(push.call_count, 2)
                    self.assertEqual(outcome_at_cleanup, [0])
                    self.assertTrue(cleaned)
                    return
                self.assertEqual((run / "result.frames").read_bytes(), files["result.frames"])
                self.assertEqual((run / "stdout.log.part").read_bytes(), b"samp")
                self.assertFalse((run / "stdout.log").exists())
                self.assertFalse((run / "report.json").exists())
                self.assertEqual(offsets, {})
                self.assertEqual(phases, ["stage", "start", "task", "inventory"])
                self.assertIn("--resume", err.getvalue())
                self.assertIn(str(run), err.getvalue())

                if change == "replaced":
                    files["result.frames"] = b"remote replacement"
                if change == "removed":
                    del files["result.frames"]
                if change == "local":
                    (run / "result.frames").write_bytes(b"changed complete file")
                    (run / "stdout.log.part").write_bytes(files["stdout.log"])
                if change == "retry_timeout":
                    (run / "stdout.log.part").write_bytes(b"longer preserved partial")

                interrupted = False
                resuming = True
                if change == "failed_live_inventory":
                    pinned = (run / "inventory.qga.json").read_bytes()
                    latest = run / "resume-verify.qga.json"
                    snapshots = []
                    for exitcode, stdout, stderr in failed_live_responses:
                        with self.assertRaisesRegex(RuntimeError, "Evidence retrieval failed"):
                            guest.resume_probe(run)
                        snapshots.append(latest.read_bytes())
                        self.assertEqual(json.loads(snapshots[-1]), {
                            "exitcode": exitcode, "stdout": stdout, "stderr": stderr,
                        })
                        self.assertEqual((run / "inventory.qga.json").read_bytes(), pinned)
                        self.assertEqual(pulls, ["result.frames", "stdout.log"])
                        self.assertFalse((run / "report.json").exists())
                        self.assertTrue(task_present and staging_present)
                    self.assertEqual(guest.resume_probe(run), 0)
                    for attempt, snapshot in enumerate(snapshots, 1):
                        archived = run / f"resume-verify-failed-{attempt}.qga.json"
                        self.assertEqual(archived.read_bytes(), snapshot)
                    self.assertEqual((run / "inventory.qga.json").read_bytes(), pinned)
                    self.assertEqual(phases, ["stage", "start", "task", "inventory"] +
                                     ["resume-verify"] * 4 + ["cleanup"])
                    self.assertTrue(cleaned)
                    return
                with patch.object(sys, "argv", ["wrapper", "--resume", str(run)]):
                    status_path = run / "task.qga.json"
                    saved = status_path.read_text()
                    guest.save_json(status_path, {
                        "exitcode": 0, "stdout": json.dumps({**terminal, "last_run": "old"}),
                    })
                    with self.assertRaises(SystemExit) as refused:
                        guest.main()
                    self.assertEqual(refused.exception.code, 1)
                    self.assertIn("does not confirm termination", err.getvalue())
                    self.assertEqual(pulls, ["result.frames", "stdout.log"])
                    for invalid in ("{", "[]", json.dumps({**terminal, "result": False})):
                        guest.save_json(status_path, {"exitcode": 0, "stdout": invalid})
                        with self.assertRaisesRegex(ValueError, "Malformed scheduler status"):
                            guest.resume_probe(run)
                        self.assertEqual(phases, ["stage", "start", "task", "inventory"])
                    status_path.write_text(saved)

                    prior = {path.name: path.read_bytes() for path in run.iterdir()}
                    if change == "overlap":
                        def resume():
                            try:
                                return guest.main()
                            except SystemExit as error:
                                return error.code

                        with ThreadPoolExecutor(max_workers=2) as pool:
                            first = pool.submit(resume)
                            try:
                                self.assertTrue(transfer_entered.wait(5))
                                second_result = pool.submit(resume).result(timeout=5)
                                self.assertEqual(second_result, 1)
                                self.assertIn("already in progress", err.getvalue())
                                self.assertEqual(phases, ["stage", "start", "task", "inventory",
                                                          "resume-verify"])
                                self.assertEqual({path.name: path.read_bytes() for path in run.iterdir()
                                                  if path.is_file() and path.name in prior}, prior)
                                self.assertFalse((run / "report.json").exists())
                            finally:
                                release_transfer.set()
                            self.assertEqual(first.result(timeout=5), 0)
                    elif change not in ("unchanged", "local"):
                        with self.assertRaises(SystemExit) as refused:
                            guest.main()
                        self.assertEqual(refused.exception.code, 1)
                        for name, data in prior.items():
                            if not change.startswith("late_"):
                                self.assertEqual((run / name).read_bytes(), data, name)
                            elif not name.endswith(".part"):
                                self.assertEqual((run / name).read_bytes(), data, name)
                        if not change.startswith("late_"):
                            self.assertNotIn("cleanup", phases)
                            self.assertFalse((run / "report.json").exists())
                        if change not in ("retry_timeout", "late_inventory", "late_identity"):
                            self.assertEqual(pulls, ["result.frames", "stdout.log"])
                        self.assertEqual(offsets, {})
                        self.assertFalse(cleaned)
                        if change.startswith("late_"):
                            prior_phases = phases.copy()
                            with self.assertRaisesRegex(RuntimeError, "Cleanup remains unconfirmed"):
                                guest.resume_probe(run)
                            self.assertEqual(phases, prior_phases + ["cleanup-verify"])
                        return

                    else:
                        self.assertEqual(guest.main(), 0)
                    self.assertEqual((run / "inventory.qga.json").read_bytes(),
                                     prior["inventory.qga.json"])
                    with self.assertRaises(SystemExit) as finished:
                        guest.main()
                    self.assertEqual(finished.exception.code, 1)
                    self.assertIn("Cleanup was already attempted", err.getvalue())
                self.assertEqual(push.call_count, 2)
                identity.assert_called_once()

            self.assertEqual(phases, ["stage", "start", "task", "inventory",
                                      "resume-verify", "cleanup"])
            retry_pulls = ["result.frames"] if change == "local" else ["stdout.log"]
            self.assertEqual(pulls, ["result.frames", "stdout.log"] + retry_pulls +
                             ["stderr.log", "probe-status.json"])
            self.assertEqual(offsets, {})
            self.assertTrue(cleaned)
            self.assertEqual(outcome_at_cleanup, [0])
            self.assertEqual(list(evidence.iterdir()), [run])
            for name, data in files.items():
                self.assertEqual((run / name).read_bytes(), data)
                self.assertFalse((run / (name + ".part")).exists())
            report = json.loads((run / "report.json").read_text())
            self.assertEqual(report["task"], terminal)
            self.assertEqual(report["probe"]["probe_pid"], 312)
            self.assertEqual([frame["frame"] for frame in report["frames"]], [1, 2, 3, 4])
            self.assertEqual(report["tail"], "clean")


if __name__ == "__main__":
    unittest.main()
