import base64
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
                       "late_identity"):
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
            phases = []
            pulls = []
            offsets = {}
            interrupted = True
            resuming = False
            registered_arguments = None
            cleaned = False

            def execute(domain, executable, argv):
                nonlocal registered_arguments, cleaned
                self.assertEqual(domain, "mock-domain")
                self.assertEqual(executable, guest.POWERSHELL)
                script = base64.b64decode(argv[-1]).decode("utf-16-le")
                self.assertIn(remote, script)
                self.assertIn(task, script)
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
                        if phase == "start":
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
                            if "Inventory no longer matches" in script and change == "late_inventory":
                                files["result.frames"] = b"late replacement"
                                return 1, "", "Inventory no longer matches"
                            self.assertIn("$info.LastRunTime.ToString('o') -ne 'new'", script)
                            self.assertIn("$info.LastTaskResult -ne 0", script)
                            cleaned = True
                        if phase == "resume-verify":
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
                with self.assertRaises(SystemExit) as stopped:
                    guest.main()
                self.assertEqual(stopped.exception.code, 1)
                run, = evidence.iterdir()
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
                    status_path.write_text(saved)

                    prior = {path.name: path.read_bytes() for path in run.iterdir()}
                    if change not in ("unchanged", "local"):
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
                        return

                    self.assertEqual(guest.main(), 0)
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
