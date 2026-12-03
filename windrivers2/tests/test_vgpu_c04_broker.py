"""Offline mutation protocol tests; Linux operations are replaced by observations."""
import contextlib
import hashlib
import io
import json
import os
import socket
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from types import SimpleNamespace
import xml.etree.ElementTree as ET
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import vgpu_c04_broker as c04
import vgpu_c04_client as client
from vgpu_admission_lock import AdmissionRefused, common_lock, manager_mutation
import vgpu_rounds

ATTEMPT = "a" * 32
BOOT = "b" * 32


class Backend:
    def __init__(self):
        self.state = "shut off"
        self.tpm_running = False
        self.child_sequence = 50
        self.pid = 60
        self.calls = []
        self.failure = None
        self.xid = False

    def bind(self, manifest, deployment=None):
        if manifest != "c" * 64:
            c04.refuse("manager changed")

    def identity(self, required=None):
        if required is not None and required != self.state:
            c04.refuse("wrong state")
        record = {"child_sequence": self.child_sequence, "state": self.state}
        if self.state == "running":
            record["processes"] = {"qemu": self.pid, "tpm": self.tpm(c04.DOMAIN)}
        return record

    def tpm(self, name):
        return {"pid": 61, "unit": name + "-tpm.service", "invocation": "b" * 32,
                "start": "100", "cgroup": "/fixture/epoch-a"}

    def epoch_tpm(self, expected):
        if not self.tpm_active():
            return None
        current = self.tpm(c04.DOMAIN)
        if current != expected:
            c04.refuse("TPM process replaced")
        return current

    def tpm_active(self):
        # The existing fixture uses a boolean attribute for active state.
        return self.tpm_running

    def verify_off(self):
        if self.state != "shut off" or self.tpm_running:
            c04.refuse("TPM still active")

    def capacity(self, running=False):
        if self.failure == "placement" and running:
            c04.refuse("bad placement")
        active = {c04.DOMAIN: {"processes": self.identity("running")["processes"]}} if running else {}
        return {"helper": 62, "running": running, "active": active}

    def fence(self):
        return {"boot": BOOT, "cursor": "s=abc;i=1"}

    def replay(self, begin, end=None):
        assert begin["boot"] == BOOT
        if self.xid:
            c04.refuse("Xid in independent replay")
        return {"sha256": "d" * 64}

    def require_xid(self, begin):
        if not self.xid or begin != self.fence():
            c04.refuse("independent journal has no Xid")

    def mutate(self, op, args):
        self.calls.append(op)
        if op == "stage":
            return {"sha256": c04.ISO_SHA}
        if op == "start":
            args["checkpoint_tpm"](self.tpm(c04.DOMAIN))
            self.state, self.tpm_running = "running", True
        if op in {"clean", "destroy"}:
            if self.failure == "accepted-shutdown":
                raise subprocess.TimeoutExpired("simulated manager", 0)
            self.state = "shut off"
        if op in {"clean", "tpm-stop"}:
            self.tpm_running = False
        if op == "qga":
            return {"return": {"pid": 42} if args["execute"] == "guest-exec"
                    else {"exited": False} if self.failure == "guest-still-running"
                    else {"exited": True, "exitcode": 0}}
        return {"operation": op}


class BrokerTest(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        self.admission = self.root / ".admission"
        self.admission.mkdir()
        (self.admission / "project-admission.lock").touch()
        self.backend = Backend()
        self.broker = c04.Broker(self.root, self.backend)
        self.release = dict(attempt=ATTEMPT, principal="G04", released_card=366, card=379,
                            owner="G04", uuid=c04.UUID, child=c04.CHILD, base=c04.BASE,
                            mdev=c04.MDEV, manager_sha256="c" * 64,
                            policy="approved-post-dispatch-hold", qga_digest_plan={},
                            operation_plan={"1": ["claim"], "2": ["stage"], "3": ["start"],
                                            "4": ["commit"], "5": ["clean", "destroy", "qga"],
                                            "6": ["drain", "tpm-stop", "qga"],
                                            "7": ["start", "clean"], "8": ["commit"],
                                            "9": ["clean"], "10": ["drain"], "11": ["close"]})
        self.provision()

    def provision(self):
        (self.admission / "goal7-c04-release.json").write_text(json.dumps(self.release))

    def call(self, operation, sequence, epoch=1, principal="G04", args=None):
        return self.broker.execute(dict(attempt=ATTEMPT, epoch=epoch, sequence=sequence,
                                        operation=operation, args=args or {}), principal)

    def start(self):
        self.call("claim", 1)
        self.call("stage", 2)
        self.call("start", 3)

    def running(self):
        self.start()
        self.call("commit", 4)

    def test_exact_two_epoch_closeout_cannot_reclaim(self):
        self.running()
        self.call("clean", 5)
        self.call("drain", 6)
        self.call("start", 7, 2)
        self.call("commit", 8, 2)
        self.call("clean", 9, 2)
        self.call("drain", 10, 2)
        self.call("close", 11, 2)
        self.assertFalse((self.admission / c04.LEASE).exists())
        self.assertEqual(self.backend.calls, ["stage", "start", "clean", "start", "clean"])
        with self.assertRaises(FileExistsError):
            self.call("claim", 1)

    def test_canonical_manager_cross_lane_block(self):
        with common_lock(self.root):
            with self.assertRaises(AdmissionRefused):
                self.call("claim", 1)
            with self.assertRaises(AdmissionRefused):
                with manager_mutation(self.root):
                    self.fail("manager bypassed common flock")
        self.start()
        with patch.object(vgpu_rounds.Rounds, "child_start") as start:
            with contextlib.redirect_stderr(io.StringIO()):
                self.assertEqual(vgpu_rounds.main(["--root", str(self.root), "child", "start", "c01"]), 2)
            start.assert_not_called()
        self.assertTrue((self.admission / c04.FENCE).exists())

    def test_unauthorized_principal_and_plan(self):
        with self.assertRaises(AdmissionRefused):
            self.call("claim", 1, principal="G03")
        self.release["operation_plan"]["1"] = ["start"]
        self.provision()
        with self.assertRaises(AdmissionRefused):
            self.call("claim", 1)
        self.assertEqual(self.backend.calls, [])

    def test_failed_placement_locks_across_broker_restart(self):
        self.call("claim", 1)
        self.call("stage", 2)
        self.backend.failure = "placement"
        with self.assertRaises(AdmissionRefused):
            self.call("start", 3)
        self.broker = c04.Broker(self.root, self.backend)
        self.assertTrue(self.call("inspect", 3)["pending"])
        with self.assertRaises(AdmissionRefused):
            self.call("commit", 4)
        self.assertEqual(self.backend.calls, ["stage", "start"])

    def test_xid_before_replay_commit_leaves_bridge(self):
        self.start()
        self.backend.xid = True
        with self.assertRaises(AdmissionRefused):
            self.call("commit", 4)
        self.assertTrue((self.admission / c04.FENCE).exists())

    def test_child_replacement_rejected_at_mutation(self):
        self.running()
        self.backend.child_sequence += 1
        with self.assertRaises(AdmissionRefused):
            self.call("clean", 5)
        self.assertEqual(self.backend.calls, ["stage", "start"])

    def test_boot_process_replacement_rejected(self):
        self.start()
        self.backend.pid += 1
        with self.assertRaises(AdmissionRefused):
            self.call("commit", 4)
        self.assertTrue((self.admission / c04.FENCE).exists())

    def test_timeout_keeps_uncertainty_even_after_late_off(self):
        self.running()
        self.backend.failure = "accepted-shutdown"
        with self.assertRaises(subprocess.TimeoutExpired):
            self.call("clean", 5)
        self.backend.state = "shut off"
        self.assertTrue(self.call("inspect", 5)["pending"])
        for operation in ("clean", "destroy", "tpm-stop", "start"):
            with self.assertRaises(AdmissionRefused):
                self.call(operation, 6)
        self.assertEqual(self.backend.calls, ["stage", "start", "clean"])

    def test_qga_pending_uses_only_exact_pid(self):
        request = {"execute": "guest-exec", "arguments": {"fixture": True}}
        status = {"execute": "guest-exec-status", "arguments": {"pid": 42}}
        for seq, args in ((5, request), (6, status)):
            payload = json.dumps(args, sort_keys=True, separators=(",", ":")).encode()
            self.release["qga_digest_plan"][str(seq)] = hashlib.sha256(payload).hexdigest()
        self.release["qga_digest_plan"]["6"] = {
            "execute": "guest-exec-status", "arguments": {"pid": "$guest_pid"}}
        self.provision()
        self.running()
        self.call("qga", 5, args=request)
        with self.assertRaises(AdmissionRefused):
            self.call("destroy", 6)
        with self.assertRaises(AdmissionRefused):
            self.call("qga", 6, args={"execute": "guest-exec-status", "arguments": {"pid": 41}})
        self.backend.failure = "guest-still-running"
        self.assertEqual(self.call("qga", 6, args=status), {"return": {"exited": False}})
        self.backend.failure = None
        self.call("qga", 6, args=status)
        self.call("clean", 7)
        self.assertEqual(self.backend.calls, ["stage", "start", "qga", "qga", "qga", "clean"])

    def test_qga_handle_substitution_never_grants_new_payload(self):
        plan = {"execute": "guest-file-write",
                "arguments": {"handle": "$guest_handle", "buf-b64": "QQ=="}}
        valid = {"execute": "guest-file-write", "arguments": {"handle": 123, "buf-b64": "QQ=="}}
        self.assertTrue(c04.approved_qga(plan, valid, {"guest_handle": 123}))
        self.assertFalse(c04.approved_qga(plan, valid, {"guest_handle": 124}))
        wrong = dict(valid, arguments=dict(valid["arguments"], **{"buf-b64": "Qg=="}))
        self.assertFalse(c04.approved_qga(plan, wrong, {"guest_handle": 123}))

    def test_emergency_requires_local_broker_journal(self):
        self.running()
        with self.assertRaises(AdmissionRefused):
            self.call("destroy", 5)
        self.backend.xid = True
        self.call("destroy", 5)
        self.call("tpm-stop", 6)
        self.assertEqual(self.backend.calls, ["stage", "start", "destroy", "tpm-stop"])
        self.assertTrue((self.admission / c04.LEASE).exists())

    def test_keeper_loss_retains_slot_pending(self):
        lock = self.root / "slot.lock"
        pending = self.root / "slot.pending"
        lock.touch()
        worker = ("from pathlib import Path; import os, sys; "
                  "from vgpu_c04_client import custody; "
                  "c=custody(Path(sys.argv[1]), Path(sys.argv[2]), sys.argv[3]); "
                  "c.__enter__(); os._exit(0)")
        tools = str(Path(client.__file__).parent)
        subprocess.run([sys.executable, "-B", "-c", f"import sys; sys.path.insert(0,{tools!r}); {worker}",
                        str(lock), str(pending), ATTEMPT], check=True, timeout=5)
        with self.assertRaises(FileExistsError):
            with client.custody(lock, pending, "f" * 32):
                self.fail("new owner bypassed pending record")
        self.assertEqual(json.loads(pending.read_text())["attempt"], ATTEMPT)

    def test_bounded_client_to_broker_full_lease(self):
        lock = self.root / "slot.lock"
        pending = self.root / "slot.pending"
        lock.touch()
        actions = ["claim", "stage", "start", "commit", "clean", "drain",
                   "start", "commit", "clean", "drain", "close"]
        stream = io.BytesIO(b"".join(
            (json.dumps(dict(operation=op, epoch=1 if i < 6 else 2, args={})) + "\n").encode()
            for i, op in enumerate(actions)))
        with client.custody(lock, pending, ATTEMPT):
            with contextlib.redirect_stdout(io.StringIO()):
                result = client.serve(ATTEMPT, stream, lambda req: self.broker.execute(req, "G04"))
        self.assertIn("sha256", result)
        self.assertTrue(pending.exists())
        self.assertFalse((self.admission / c04.LEASE).exists())

    def test_actual_identity_reads_canonical_ledger_and_exact_mdev(self):
        backend = c04.LinuxBackend(self.root, 10**20)
        (self.root / "ledger.lock").touch()
        backend.rounds.ledger.append("created", "round", c04.ROUND, base=c04.BASE)
        child = backend.rounds.ledger.append("created", "child", c04.CHILD, base=c04.BASE)
        data = (f"<domain><name>{c04.DOMAIN}</name><uuid>{c04.UUID}</uuid>"
                f"<resource><partition>/machine/vgpuwork</partition></resource>"
                f"<devices><hostdev type='mdev'><source><address uuid='{c04.MDEV}'/>"
                "</source></hostdev></devices></domain>")
        def command(argv):
            output = data if argv == ["virsh", "dumpxml", c04.UUID] else "shut off"
            return subprocess.CompletedProcess(argv, 0, output, "")

        backend.run = command
        self.assertEqual(backend.identity("shut off")["child_sequence"], child["seq"])
        aligned = data
        data = data.replace(c04.LIBVIRT_PARTITION, "/vgpuwork")
        with self.assertRaises(AdmissionRefused):
            backend.identity("shut off")
        data = aligned.replace(c04.MDEV, c04.UUID)
        with self.assertRaises(AdmissionRefused):
            backend.identity("shut off")

    def test_documented_qga_open_write_close_and_partial_results(self):
        requests = [
            {"execute": "guest-file-open", "arguments": {"path": "fixture", "mode": "wb"}},
            {"execute": "guest-file-write", "arguments": {"handle": 42, "buf-b64": "QQ=="}},
            {"execute": "guest-file-close", "arguments": {"handle": 42}},
        ]
        for sequence, request in enumerate(requests, 5):
            self.release["operation_plan"][str(sequence)] = ["qga"]
            self.release["qga_digest_plan"][str(sequence)] = hashlib.sha256(
                c04.decode_qga(request).encode()).hexdigest()
        self.provision()
        self.running()
        mutate = self.backend.mutate
        returns = iter((42, {"count": 1, "eof": False}, {}))
        self.backend.mutate = lambda op, args: {"return": next(returns)} if op == "qga" else mutate(op, args)
        for sequence, request in enumerate(requests, 5):
            self.call("qga", sequence, args=request)
        self.assertNotIn("guest_handle", c04.read(self.admission / c04.LEASE))
        self.assertFalse((self.admission / c04.PENDING).exists())
        for malformed in ({"count": 0, "eof": False}, {"count": True, "eof": False},
                          {"count": 1}, {"count": 1, "eof": True}, {"count": 1, "eof": 0}):
            pending = self.admission / c04.PENDING
            pending.touch(exist_ok=True)
            with self.assertRaises(AdmissionRefused):
                c04.Broker.finish_qga(self.admission, self.admission / c04.LEASE, pending,
                                      {"guest_handle": 42}, requests[1], {"return": malformed})
            self.assertTrue(pending.exists())

    def test_r21_xid_at_exact_second_start_boundary(self):
        self.running()
        self.call("clean", 5)
        self.call("drain", 6)
        start = self.backend.fence()
        xid = {"cursor": "s=abc;i=2", "boot": BOOT}
        self.backend.fence = lambda: xid
        rows = [dict(_BOOT_ID=BOOT, __CURSOR=start["cursor"], MESSAGE="sample"),
                dict(_BOOT_ID=BOOT, __CURSOR=xid["cursor"], MESSAGE="NVRM: Xid (simulated)")]
        data = b"\n".join(json.dumps(row).encode() for row in rows)
        def replay(begin, end=None):
            self.assertEqual(begin, start)
            self.assertEqual(end, xid)
            return c04.validate_replay(data, BOOT, begin["cursor"], end["cursor"])

        self.backend.replay = replay
        with self.assertRaises(AdmissionRefused):
            self.call("start", 7, 2)
        self.assertEqual(self.backend.calls, ["stage", "start", "clean"])
        with self.assertRaises(AdmissionRefused):
            c04.validate_replay(data.splitlines()[-1], BOOT, xid["cursor"], xid["cursor"])

    def test_direct_manager_timeout_leaves_global_uncertainty(self):
        with patch.object(vgpu_rounds.Rounds, "child_stop",
                          side_effect=subprocess.TimeoutExpired("simulated accepted shutdown", 1)):
            with self.assertRaises(subprocess.TimeoutExpired):
                vgpu_rounds.main(["--root", str(self.root), "child", "stop", "c04", "--require-clean"])
        self.assertTrue((self.admission / c04.PENDING).exists())
        with patch.object(vgpu_rounds.Rounds, "child_start") as alternate:
            with contextlib.redirect_stderr(io.StringIO()):
                self.assertEqual(vgpu_rounds.main(["--root", str(self.root), "child", "start", "c01"]), 2)
            alternate.assert_not_called()
        with self.assertRaises(AdmissionRefused):
            self.call("claim", 1)

    def test_keeper_connection_cannot_be_replaced(self):
        self.call("claim", 1)
        request = dict(attempt=ATTEMPT, epoch=1, sequence=2, operation="stage", args={})
        with self.assertRaises(AdmissionRefused):
            self.broker.execute(request, "G04", session="other")
        self.assertEqual(self.backend.calls, [])

    def test_disconnect_before_result_ack_fences_completed_dispatch(self):
        request = dict(attempt=ATTEMPT, epoch=1, sequence=1, operation="claim", args={})
        receive = iter((request, None))
        results = []
        with self.assertRaises(AdmissionRefused):
            c04.serve_connection(self.root, lambda: next(receive), results.append,
                                 lambda: self.backend, "private-connection")
        self.assertIn("receipt", results[0])
        self.assertTrue((self.admission / c04.IN_FLIGHT).exists())
        with self.assertRaises(AdmissionRefused):
            self.call("claim", 1)
        with self.assertRaises(AdmissionRefused):
            c04.confirm_transport(self.root, request, "replacement", results[0]["receipt"])

    def test_ack_and_drain_order(self):
        reply = []
        claim = dict(attempt=ATTEMPT, epoch=1, sequence=1, operation="claim", args={})
        inputs = iter((claim, {"ack": "dynamic"}, None))
        def receive():
            value = next(inputs)
            return {"received": reply[-1]["receipt"]} if value == {"ack": "dynamic"} else value
        c04.serve_connection(self.root, receive, reply.append, lambda: self.backend, "fixture")
        self.assertFalse((self.admission / c04.IN_FLIGHT).exists())
        self.call("stage", 2)
        self.call("start", 3)
        self.call("commit", 4)
        self.call("clean", 5)
        with self.assertRaises(AdmissionRefused):
            self.call("start", 6, 2)
        self.backend.xid = True
        with self.assertRaises(AdmissionRefused):
            self.call("drain", 6)
        self.assertEqual(self.backend.calls, ["stage", "start", "clean"])

    def test_canonical_direct_entry_denied_even_without_lease(self):
        with patch.object(vgpu_rounds.Rounds, "child_stop") as stop:
            with contextlib.redirect_stderr(io.StringIO()):
                self.assertEqual(vgpu_rounds.main(
                    ["--root", "/mnt/vgpu", "child", "stop", "c04", "--require-clean"]), 2)
            stop.assert_not_called()

    def test_tpm_callback_precedes_virsh_start_and_can_refuse_it(self):
        manager = vgpu_rounds.Rounds(self.root)
        ops = []
        manager.host.domstate = lambda _, timeout=600: "shut off"
        manager.host.domstate_reason = lambda _: "shut off (unknown)"
        manager.host.run = lambda argv, **_: ops.append(argv)
        manager._start_tpm = lambda dom, _: ops.append(["TPM", dom])
        def rejected_tpm():
            ops.append(["check-tpm"])
            raise AdmissionRefused("wrong slice")
        with self.assertRaises(AdmissionRefused):
            manager._cold_start(c04.DOMAIN, self.root, rejected_tpm)
        # No `virsh start`. The refused TPM serves no domain (shut off) and is
        # stopped (card #394); the broker's tpm-stop reads it as already inactive.
        self.assertEqual(ops, [["TPM", c04.DOMAIN], ["check-tpm"],
                               ["systemctl", "stop", c04.DOMAIN + "-tpm"],
                               ["systemctl", "reset-failed", c04.DOMAIN + "-tpm"]])

    def test_tpm_unit_runs_in_project_slice_on_provisioned_root(self):
        manager = vgpu_rounds.Rounds(self.root)
        operations = []
        manager.host.run = lambda argv, **kwargs: operations.append(argv)
        manager.host.unit_active = lambda _: False
        manager.host.exists = lambda _: True
        manager._start_tpm(c04.DOMAIN, self.root)
        self.assertIn("Slice=machine-vgpuwork.slice", operations[1])

    def test_tpm_requires_exact_unit_and_executable_provenance(self):
        backend = c04.LinuxBackend(self.root, 10**20)
        backend.deployment = {"tpm_path": "/approved/swtpm", "tpm_uid": 123}
        cgroup = c04.EDI_CGROUP + "/" + c04.DOMAIN + "-tpm.service"
        fields = {"LoadState": "loaded", "ActiveState": "active", "SubState": "running",
                  "Slice": c04.EDI_SLICE, "ControlGroup": cgroup,
                  "MainPID": "42", "Transient": "yes", "ExecStart": "{ path=/approved/swtpm ; fixture }",
                  "InvocationID": "b" * 32, "Restart": "no"}
        backend.unit = lambda name, properties: fields
        with patch.object(backend, "process", return_value={"cgroup": cgroup}) as process:
            self.assertEqual(backend.tpm(c04.DOMAIN)["unit"], c04.DOMAIN + "-tpm.service")
            process.assert_called_once_with(42, "/approved/swtpm", 123)
            fields["Slice"] = "machine.slice"
            with self.assertRaises(AdmissionRefused):
                backend.tpm(c04.DOMAIN)

    def test_effective_caps_must_match_approved_live_limits(self):
        backend = c04.LinuxBackend(self.root, 10**20)
        backend.slice = self.root
        backend.deployment = {"helper_prefix": "vgpu-c04-broker-", "cpu_quota": 100000,
                              "cpu_period": 100000, "memory_high": 512 * 1024**2, "memory_max": 1024**3}
        backend.scoped_process = lambda process, suffix: {"unit": "vgpu-c04-broker-test.scope"}
        backend.process = lambda *args: {}
        backend.unit = lambda *args: {"ActiveState": "active", "ControlGroup": c04.EDI_CGROUP}
        (self.root / "cpu.max").write_text("100000 100000")
        (self.root / "memory.max").write_text(str(1024**3))
        (self.root / "memory.high").write_text(str(512 * 1024**2))
        self.assertEqual(backend.effective_limits()[1:4], (100000, 100000, 1024**3))
        (self.root / "memory.high").write_text("max")
        with self.assertRaises(ValueError):
            backend.effective_limits()
        (self.root / "memory.high").write_text(str(512 * 1024**2))
        for value in ("max 100000", "200000 100000"):
            (self.root / "cpu.max").write_text(value)
            with self.assertRaises((AdmissionRefused, ValueError)):
                backend.effective_limits()

    def test_keeper_channel_checks_kernel_credentials_and_eof(self):
        left, right = socket.socketpair(type=socket.SOCK_SEQPACKET)
        with left, right:
            channel = client.KeeperChannel(left, os.getpid())
            right.send(b'{"operation":"claim"}\n')
            self.assertIn(b"claim", channel.readline(256))
            right.close()
            with self.assertRaises(AdmissionRefused):
                channel.idle()
        left, right = socket.socketpair(type=socket.SOCK_SEQPACKET)
        with left, right:
            channel = client.KeeperChannel(left, os.getpid())
            channel.keeper += 1
            right.send(b'{"operation":"claim"}\n')
            with self.assertRaises(AdmissionRefused):
                channel.readline(256)

    def test_same_authenticated_transport_two_boots_and_drain(self):
        names = ["claim", "stage", "start", "commit", "clean", "drain",
                 "start", "commit", "clean", "drain", "close"]
        requests = iter(dict(attempt=ATTEMPT, epoch=1 if i < 6 else 2, sequence=i+1,
                             operation=operation, args={}) for i, operation in enumerate(names))
        responses = []
        awaiting = False

        def receive():
            nonlocal awaiting
            awaiting = not awaiting
            if awaiting:
                return next(requests)
            self.assertTrue((self.admission / c04.IN_FLIGHT).exists())
            return {"received": responses[-1]["receipt"]}

        c04.serve_connection(self.root, receive, responses.append, lambda: self.backend, "same-connection")
        self.assertEqual(len(responses), 2 * len(names))
        self.assertFalse((self.admission / c04.LEASE).exists())
        self.assertFalse((self.admission / c04.IN_FLIGHT).exists())

    def test_capacity_checks_reviewed_gpu_and_disk_floors(self):
        backend = c04.LinuxBackend(self.root, 10**20)
        backend.deployment = {"min_disk_gib": 110, "min_gpu_mib": 4096, "memory_high": 16 * c04.GIB}
        backend.effective_limits = lambda: ({}, 1000000, 100000, 32 * c04.GIB,
                                            {"MemAvailable": 32 * 1024**2})
        backend.domain = lambda _: ET.fromstring(
            '<domain><resource><partition>/machine/vgpuwork</partition></resource>'
            '<vcpu>4</vcpu><memory unit="KiB">8388608</memory>'
            '<currentMemory unit="KiB">8388608</currentMemory></domain>')
        gpu = 4096
        backend.run = lambda argv: subprocess.CompletedProcess(
            argv, 0, "" if argv[0] == "virsh" else str(gpu), "")
        with patch("vgpu_c04_broker.os.statvfs", return_value=SimpleNamespace(
                f_bavail=110, f_frsize=c04.GIB)) as stat:
            self.assertEqual(backend.capacity()["gpu_free_mib"], 4096)
            gpu = 4095
            with self.assertRaises(AdmissionRefused):
                backend.capacity()
            gpu = 4096
            stat.return_value.f_bavail = 109
            with self.assertRaises(AdmissionRefused):
                backend.capacity()

    def test_generator_uses_approved_top_level_partition(self):
        manager = vgpu_rounds.Rounds(self.root)
        def xml(provisioned):
            slot = manager.cfg["slots"]["c04"]
            return ET.fromstring(vgpu_rounds.domain_xml(
                manager.cfg, c04.DOMAIN, self.root, c04.MDEV, slot["mac"], slot["vnc"],
                uuid=c04.UUID, managed_partition=provisioned))
        self.assertIsNone(xml(False).find("resource"))
        configured = xml(True)
        self.assertEqual(configured.findtext("resource/partition"), "/machine/vgpuwork")
        self.assertIsNone(ET.fromstring(vgpu_rounds.domain_xml(
            manager.cfg, "unrelated-domain", self.root, c04.MDEV, "52:54:00:88:d4:04", 5964,
            managed_partition=True)).find("resource"))
        self.assertEqual(configured.findtext("uuid"), c04.UUID)
        self.assertEqual(configured.find("devices/hostdev/source/address").get("uuid"), c04.MDEV)

    def test_qemu_emulator_subgroup_is_bound_to_exact_project_scope(self):
        backend = c04.LinuxBackend(self.root, 10**20)
        scope = c04.EDI_CGROUP + "/machine-qemu-test.scope"
        backend.unit = lambda name, fields: {
            "ActiveState": "active", "Slice": c04.EDI_SLICE, "ControlGroup": scope}
        self.assertEqual(backend.scoped_process({"cgroup": scope + "/emulator"}, ".scope")["unit"],
                         "machine-qemu-test.scope")
        with self.assertRaises(AdmissionRefused):
            backend.scoped_process({"cgroup": "/machine.slice/machine-qemu-test.scope/emulator"}, ".scope")

    def test_replacement_tpm_fences_after_off_before_mutation(self):
        self.running()
        self.backend.xid = True
        self.call("destroy", 5)
        epoch_tpm = c04.read(self.admission / c04.LEASE)["processes"]["tpm"]
        self.backend.tpm = lambda _: dict(epoch_tpm, invocation="c" * 32)
        with self.assertRaises(AdmissionRefused):
            self.call("tpm-stop", 6)
        self.assertNotIn("tpm-stop", self.backend.calls)
        self.assertEqual(c04.read(self.admission / c04.PENDING)["epoch_tpm"], epoch_tpm)
        self.assertEqual(c04.read(self.admission / c04.LEASE)["phase"], "destroyed")

    def test_already_inactive_tpm_records_no_signal_disposition(self):
        self.running()
        self.backend.xid = True
        self.call("destroy", 5)
        self.backend.tpm_running = False
        self.assertEqual(self.call("tpm-stop", 6)["tpm"], "already-inactive")
        self.assertNotIn("tpm-stop", self.backend.calls)
        self.assertEqual(c04.read(self.admission / c04.LEASE)["tpm_stop"]["disposition"],
                         "already-inactive")

    def test_pidfd_stop_binds_exact_epoch_and_refuses_replacement(self):
        backend = c04.LinuxBackend(self.root, 10**20)
        backend.identity = lambda state: self.assertEqual(state, "shut off")
        expected = {"pid": 61, "invocation": "b" * 32}
        with (patch.object(backend, "epoch_tpm", side_effect=[expected, expected, None]),
              patch.object(c04.os, "pidfd_open", return_value=99) as opened,
              patch.object(c04.signal, "pidfd_send_signal") as signaled,
              patch.object(c04.select, "select", return_value=([99], [], [])),
              patch.object(c04.os, "close") as closed):
            self.assertEqual(backend.stop_epoch_tpm(expected), "epoch-signaled-inactive")
            opened.assert_called_once_with(61)
            signaled.assert_called_once_with(99, c04.signal.SIGTERM)
            closed.assert_called_once_with(99)
        with (patch.object(backend, "epoch_tpm", side_effect=[
                expected, AdmissionRefused("replacement after pidfd_open")]),
              patch.object(c04.os, "pidfd_open", return_value=99),
              patch.object(c04.signal, "pidfd_send_signal") as signaled,
              patch.object(c04.os, "close") as closed):
            with self.assertRaises(AdmissionRefused):
                backend.stop_epoch_tpm(expected)
            signaled.assert_not_called()
            closed.assert_called_once_with(99)

    def test_epoch_tpm_unit_rejects_replaced_invocation_even_when_inactive(self):
        backend = c04.LinuxBackend(self.root, 10**20)
        expected = self.backend.tpm(c04.DOMAIN)
        fields = {"InvocationID": expected["invocation"], "LoadState": "loaded",
                  "ActiveState": "inactive", "SubState": "dead", "MainPID": "0"}
        backend.tpm_unit = lambda _: fields
        self.assertIsNone(backend.epoch_tpm(expected))
        fields["InvocationID"] = "c" * 32
        with self.assertRaises(AdmissionRefused):
            backend.epoch_tpm(expected)

    def test_prelaunch_tpm_checkpoint_survives_start_failure(self):
        self.call("claim", 1)
        self.call("stage", 2)
        original = self.backend.mutate

        def timeout(op, args):
            original(op, args)
            raise subprocess.TimeoutExpired("simulated start", 1)

        self.backend.mutate = timeout
        with self.assertRaises(subprocess.TimeoutExpired):
            self.call("start", 3)
        proof = c04.read(self.admission / f"c04-{ATTEMPT}-1-prelaunch-tpm.json")
        self.assertEqual(proof["tpm"], self.backend.tpm(c04.DOMAIN))
        self.assertTrue((self.admission / c04.PENDING).exists())
        self.assertTrue((self.admission / c04.FENCE).exists())
        self.assertEqual(c04.read(self.admission / c04.LEASE)["phase"], "staged")

    def test_tpm_replacement_in_post_start_capacity_blocks_lease(self):
        self.call("claim", 1)
        self.call("stage", 2)
        capacity = self.backend.capacity

        def replaced(running=False):
            snapshot = capacity(running)
            if running:
                observed = snapshot["active"][c04.DOMAIN]["processes"]["tpm"]
                observed["invocation"] = "c" * 32
            return snapshot

        self.backend.capacity = replaced
        with self.assertRaisesRegex(AdmissionRefused, "post-start admission"):
            self.call("start", 3)
        self.assertTrue((self.admission / c04.PENDING).exists())
        self.assertEqual(c04.read(self.admission / c04.LEASE)["phase"], "staged")

    def test_replay_commit_refuses_process_replacement_during_replay(self):
        self.start()
        replay = self.backend.replay

        def replace(begin):
            result = replay(begin)
            self.backend.pid += 1
            return result

        self.backend.replay = replace
        with self.assertRaisesRegex(AdmissionRefused, "during replay commit"):
            self.call("commit", 4)
        self.assertEqual(c04.read(self.admission / c04.LEASE)["phase"], "starting")
        self.assertTrue((self.admission / c04.FENCE).exists())

    def test_journal_requires_exact_boot_endpoints(self):
        a, b = "s=abc;i=1", "s=abc;i=2"
        rows = [dict(_BOOT_ID=BOOT, __CURSOR=a, MESSAGE="baseline"),
                dict(_BOOT_ID=BOOT, __CURSOR=b, MESSAGE="sample")]
        encoded = lambda: "\n".join(map(json.dumps, rows)).encode()
        self.assertEqual(len(c04.validate_replay(encoded(), BOOT, a, b)), 64)
        rows[1]["MESSAGE"] = "NVRM: Xid 31"
        with self.assertRaises(AdmissionRefused):
            c04.validate_replay(encoded(), BOOT, a, b)
        self.assertEqual(len(c04.validate_replay(encoded(), BOOT, a, b, require_xid=True)), 64)
        rows[1]["_BOOT_ID"] = "d" * 32
        with self.assertRaises(AdmissionRefused):
            c04.validate_replay(encoded(), BOOT, a, b)


if __name__ == "__main__":
    unittest.main()
