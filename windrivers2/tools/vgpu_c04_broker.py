#!/usr/bin/env python3
"""Constrained c04 transaction broker for the separately reviewed G04 principal."""
import base64
import fcntl
import hashlib
import json
import os
from pathlib import Path
import re
import resource
import select
import signal
import stat
import subprocess
import sys
import tempfile
import time
import uuid
import xml.etree.ElementTree as ET

from vgpu_admission_lock import (AdmissionRefused, C04_ADMISSION, C04_ADMISSION_PREPARED, C04_CUSTODY_FENCES,
                                 C04_TRANSFER, C04_TRANSFER_PREPARED, EDI_CGROUP,
                                 EDI_SLICE, LIBVIRT_PARTITION, common_lock, private)
from vgpu_rounds import Rounds

ROOT = Path("/mnt/vgpu")
DOMAIN = "vgpu-round-c04"
UUID = "e404aad2-0efe-42e8-ad0b-60e78f5ed3b8"
MDEV = "6f73ca47-45cd-4d06-ba4c-318e9c42bacc"
ROUND = "round/r0009"
CHILD = "child/r0009/c04"
BASE = "base/b0004"
ISO_SHA = "1c54393184de6a0a3b70340187993faca878f590074101e033a9c4141f419806"
ISO_NAME = "card379-default-20261202.iso"
SLOT_LOCK = "slot-c04.lock"
FENCE = "project-start-uncertain.json"
PENDING = "mutation-uncertain.json"
IN_FLIGHT = "transport-uncertain.json"
LEASE = "c04-custody.json"
CAP = 131072
GIB = 1 << 30
NONCE = re.compile(r"[0-9a-f]{32}")
DIGEST = re.compile(r"[0-9a-f]{64}")
CURSOR = re.compile(r"[a-z]=[0-9a-f]+(?:;[a-z]=[0-9a-f]+)+")


def refuse(reason):
    raise AdmissionRefused(reason)


def read_protected(path, expected_digest=None):
    fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK)
    with os.fdopen(fd, "rb") as stream:
        info = os.fstat(stream.fileno())
        if not stat.S_ISREG(info.st_mode) or info.st_uid != 0 or info.st_mode & 0o022:
            refuse(f"untrusted admission record: {path.name}")
        data = stream.read(CAP + 1)
    if len(data) > CAP:
        refuse("oversize admission record")
    if expected_digest is not None and hashlib.sha256(data).hexdigest() != expected_digest:
        refuse(f"approval or evidence digest mismatch: {path.name}")
    return data


def read(path, expected_digest=None):
    return json.loads(read_protected(path, expected_digest))


def sync(path):
    fd = os.open(path, os.O_DIRECTORY)
    try:
        os.fsync(fd)
    finally:
        os.close(fd)


def record(path, value, replace=False):
    target = path.with_suffix(".next") if replace else path
    with target.open("x") as stream:
        json.dump(value, stream, sort_keys=True)
        stream.flush()
        os.fsync(stream.fileno())
    if replace:
        os.replace(target, path)
    sync(path.parent)


def retire(path):
    path.unlink()
    sync(path.parent)


def digest_file(path, deadline, cap):
    hasher = hashlib.sha256()
    size = 0
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            size += len(chunk)
            if size > cap or time.monotonic() >= deadline:
                refuse("file size or deadline crossed")
            hasher.update(chunk)
    return hasher.hexdigest()


def validate_replay(data, boot, begin, end, require_xid=False):
    rows = []
    for line in data.splitlines():
        row = json.loads(line)
        if row.get("_BOOT_ID") != boot or not CURSOR.fullmatch(row.get("__CURSOR", "")):
            refuse("journal boot or cursor changed")
        text = row.get("MESSAGE", "")
        if isinstance(text, list):
            text = bytes(text).decode("utf-8", "replace")
        rows.append((row["__CURSOR"], text))
    if not rows or rows[0][0] != begin or rows[-1][0] != end or sum(cursor == end for cursor, _ in rows) != 1:
        refuse("journal replay endpoints missing or ambiguous")
    fault = any(re.search(r"NVRM:\s*Xid\b", message) for _, message in rows)
    if fault != require_xid:
        refuse("independent broker journal Xid condition failed")
    return hashlib.sha256(data).hexdigest()


def approved_qga(plan, args, lease):
    payload = decode_qga(args).encode()
    if isinstance(plan, str):
        return hashlib.sha256(payload).hexdigest() == plan
    if type(plan) is not dict or set(plan) != {"execute", "arguments"}:
        return False
    verb = plan["execute"]
    arguments = plan["arguments"]
    if verb == "guest-exec-status" and arguments == {"pid": "$guest_pid"}:
        return lease.get("guest_pid") is not None and args == {
            "execute": verb, "arguments": {"pid": lease["guest_pid"]}}
    if verb in {"guest-file-write", "guest-file-close"} and type(arguments) is dict:
        if arguments.get("handle") != "$guest_handle" or lease.get("guest_handle") is None:
            return False
        return args == {"execute": verb, "arguments": dict(arguments, handle=lease["guest_handle"])}
    return False


class Broker:
    def __init__(self, root, backend):
        self.root = root
        self.backend = backend

    def execute(self, request, principal, *, session="fixture", receipt=None):
        expected = {"attempt", "epoch", "sequence", "operation", "args"}
        if (type(request) is not dict or set(request) != expected
                or type(request["attempt"]) is not str or not NONCE.fullmatch(request["attempt"])
                or type(request["epoch"]) is not int or request["epoch"] not in (1, 2)
                or type(request["sequence"]) is not int or not 1 <= request["sequence"] <= 1000
                or type(request["operation"]) is not str or type(request["args"]) is not dict):
            refuse("invalid broker request")
        operation, args = request["operation"], request["args"]
        if operation not in {"claim", "stage", "start", "commit", "attach", "eject", "qga", "clean",
                             "destroy", "tpm-stop", "inspect", "drain", "close"}:
            refuse("operation outside broker contract")
        with common_lock(self.root) as directory:
            if any(os.path.lexists(directory / name) for name in C04_CUSTODY_FENCES):
                refuse("#369 custody fence blocks the #379 broker")
            release = read(directory / "goal7-c04-release.json")
            binding = dict(attempt=request["attempt"], principal=principal, released_card=366,
                           card=379, owner="G04", uuid=UUID, child=CHILD, base=BASE, mdev=MDEV)
            manifest = release.get("manager_sha256", "")
            if (any(release.get(k) != v for k, v in binding.items())
                    or not DIGEST.fullmatch(manifest)
                    or release.get("policy") != "approved-post-dispatch-hold"
                    or type(release.get("qga_digest_plan")) is not dict
                    or type(release.get("operation_plan")) is not dict
                    or type(release.get("emergency_abandon_acknowledged_qga", False)) is not bool):
                refuse("no approved release for this exact keeper")
            if os.path.lexists(directory / IN_FLIGHT):
                refuse("unacknowledged transport outcome blocks further dispatch")
            binding["session"] = session
            binding["emergency_abandon_acknowledged_qga"] = release.get(
                "emergency_abandon_acknowledged_qga", False)
            if operation != "claim":
                current_lease = read(directory / LEASE)
                if current_lease.get("session") != session:
                    refuse("canonical custody belongs to a different keeper connection")
            self.backend.bind(manifest, release.get("deployment"))
            if receipt is not None and operation != "inspect":
                record(directory / IN_FLIGHT, dict(attempt=request["attempt"], session=session,
                                                   sequence=request["sequence"], receipt=receipt))
            return self.execute_locked(directory, request, binding, release)

    def execute_locked(self, directory, request, binding, release):
        op, args = request["operation"], request["args"]
        epoch, seq = request["epoch"], request["sequence"]
        lease_path = directory / LEASE
        fence = directory / FENCE
        pending = directory / PENDING
        if op == "claim":
            if args or epoch != 1 or seq != 1 or os.path.lexists(fence) or os.path.lexists(pending):
                refuse("claim requires a fresh epoch and clear custody")
            if release["operation_plan"].get("1") != ["claim"]:
                refuse("claim is not authorized by the immutable operation plan")
            identity = self.backend.identity("shut off")
            self.backend.verify_off()
            record(directory / f"c04-{request['attempt']}-claimed.json", binding)
            record(lease_path, dict(binding, sequence=seq, epoch=1, phase="claimed",
                                    child_sequence=identity["child_sequence"]))
            return identity

        lease = read(lease_path)
        if any(lease.get(k) != v for k, v in binding.items()):
            refuse("keeper does not own canonical c04 custody")
        if op == "inspect":
            if args:
                refuse("inspect takes no arguments")
            return dict(identity=self.backend.identity(), phase=lease["phase"],
                        pending=os.path.lexists(pending), transport_uncertain=os.path.lexists(directory / IN_FLIGHT), start_uncertain=os.path.lexists(fence))
        if os.path.lexists(pending) or (op != "commit" and os.path.lexists(fence)):
            refuse("uncertain mutation blocks all further actions")
        if seq != lease["sequence"] + 1:
            refuse("stale or reordered keeper request")
        emergency_abandon = op == "destroy" and release.get("emergency_abandon_acknowledged_qga") is True
        if not emergency_abandon and lease.get("guest_pid") is not None and (op != "qga"
                or args.get("execute") != "guest-exec-status"
                or args.get("arguments") != {"pid": lease["guest_pid"]}):
            refuse("guest task unresolved; only exact PID status is eligible")
        if not emergency_abandon and lease.get("guest_handle") is not None and (op != "qga"
                or args.get("execute") not in {"guest-file-write", "guest-file-close"}
                or args.get("arguments", {}).get("handle") != lease["guest_handle"]):
            refuse("guest file unresolved; only exact handle write/close is eligible")
        phase = lease["phase"]
        next_epoch = phase == "drained" and lease["epoch"] == 1 and op == "start" and epoch == 2
        if not next_epoch and epoch != lease["epoch"]:
            refuse("wrong boot epoch")
        if op != "qga" and args:
            refuse("unexpected operation arguments")
        allowed = {"claimed": {"stage"}, "staged": {"start"}, "starting": {"commit"},
                   "running": {"attach", "eject", "qga", "clean", "destroy"},
                   "destroyed": {"tpm-stop"}, "emergency-off": set(),
                   "off": {"drain"},
                   "drained": {"start"} if next_epoch else {"close"} if epoch == 2 else set()}
        permitted = release["operation_plan"].get(str(seq), [])
        if (type(permitted) is not list or op not in permitted or op not in allowed[phase]):
            refuse("invalid operation for custody phase")
        identity = self.backend.identity(
            "running" if phase in {"running", "starting"} else "shut off")
        if identity["child_sequence"] != lease["child_sequence"]:
            refuse("ledger child changed within custody")
        if phase in {"starting", "running"} and identity.get("processes") != lease.get("processes"):
            refuse("boot process identity changed")
        update = dict(lease, sequence=seq, epoch=epoch)
        bindings = dict(attempt=lease["attempt"], epoch=epoch, sequence=seq, operation=op, identity=identity)
        prelaunch_path = directory / f"c04-{lease['attempt']}-{epoch}-prelaunch-tpm.json"

        if op == "start":
            bindings["capacity"] = self.backend.capacity()
            new_fence = self.backend.fence()
            # Capture the fence first and validate through that exact cursor,
            # including both endpoints. Never sample a replacement boundary.
            self.backend.replay(lease.get("attempt_journal", new_fence), end=new_fence)
            bindings["journal"] = new_fence
            record(fence, bindings)
        elif op == "commit":
            start = read(fence)
            if (start["attempt"] != lease["attempt"] or start["epoch"] != epoch
                    or start["sequence"] != lease["sequence"]
                    or start["identity"]["child_sequence"] != identity["child_sequence"]):
                refuse("start replay is not bound to keeper/boot/child")
            prelaunch = read(prelaunch_path)
            if prelaunch != dict(attempt=lease["attempt"], epoch=epoch, sequence=start["sequence"],
                                 tpm=identity["processes"]["tpm"]):
                refuse("pre-launch TPM evidence does not match replay commit")
            evidence = self.backend.replay(start["journal"])
            if self.backend.identity("running") != identity:
                refuse("process identity changed during replay commit")
            record(directory / f"c04-{lease['attempt']}-{epoch}-replay.json", dict(bindings, replay=evidence))
            record(lease_path, dict(update, phase="running"), replace=True)
            retire(fence)
            return dict(replay=evidence, placement=lease["placement"], identity=identity)
        elif op in {"drain", "close"}:
            self.backend.verify_off()
            evidence = self.backend.replay(lease["attempt_journal"])
            if op == "drain":
                record(lease_path, dict(update, phase="drained"), replace=True)
                return evidence
            record(directory / f"c04-{lease['attempt']}-closeout.json", dict(bindings, replay=evidence))
            retire(lease_path)
            return evidence
        elif op == "destroy":
            self.backend.require_xid(lease["start_journal"])
            abandoned = {key: lease[key] for key in ("guest_pid", "guest_handle") if key in lease}
            if abandoned:
                bindings["abandoned_qga"] = abandoned
        elif op == "qga":
            verb = args.get("execute")
            if (verb in {"guest-file-write", "guest-file-close"} and lease.get("guest_handle") is None
                    or verb == "guest-exec-status" and lease.get("guest_pid") is None):
                refuse("no correlated QGA work to observe")
            # Root approves immutable payloads, with only the broker-observed
            # guest-exec PID or guest file handle substituted when applicable.
            if not approved_qga(release["qga_digest_plan"].get(str(seq)), args, lease):
                refuse("QGA request absent from root-approved sequence")
        if phase == "running" and op != "destroy":
            self.backend.replay(lease["start_journal"])
        epoch_tpm = None
        if op in {"clean", "tpm-stop"}:
            epoch_tpm = lease["processes"]["tpm"]
            bindings["epoch_tpm"] = epoch_tpm
        record(pending, bindings)
        if op == "start":
            prelaunch = None

            def checkpoint_tpm(identity):
                nonlocal prelaunch
                fields = {"pid", "start", "cgroup", "unit", "invocation"}
                if prelaunch is not None or type(identity) is not dict or set(identity) != fields:
                    refuse("missing or duplicate verified pre-launch TPM identity")
                prelaunch = dict(identity)
                record(prelaunch_path, dict(attempt=lease["attempt"], epoch=epoch, sequence=seq,
                                            tpm=prelaunch))

            result = self.backend.mutate(op, {"checkpoint_tpm": checkpoint_tpm})
            running = self.backend.identity("running")
            if prelaunch is None or running["processes"]["tpm"] != prelaunch:
                refuse("TPM changed across QEMU start")
            bindings["post_capacity"] = self.backend.capacity(running=True)
            observed = bindings["post_capacity"]["active"][DOMAIN]["processes"]
            if observed != running["processes"] or self.backend.identity("running") != running:
                refuse("process identity changed during post-start admission")
            if running["child_sequence"] != lease["child_sequence"]:
                refuse("child changed during start")
            update.update(phase="starting", processes=running["processes"], placement=bindings["post_capacity"],
                          start_journal=bindings["journal"],
                          attempt_journal=lease.get("attempt_journal", bindings["journal"]))
        elif op == "tpm-stop" and self.backend.epoch_tpm(epoch_tpm) is None:
            result = {"operation": op, "tpm": "already-inactive"}
        else:
            result = self.backend.mutate(op, {"epoch_tpm": epoch_tpm} if epoch_tpm is not None else args)
        if op in {"clean", "destroy", "tpm-stop"}:
            self.backend.identity("shut off")
            if op != "destroy":
                self.backend.verify_off()
                if self.backend.epoch_tpm(epoch_tpm) is not None:
                    refuse("epoch TPM remains active")
                update["tpm_stop"] = {"identity": epoch_tpm, "disposition": result.get("tpm", "inactive")}
            update["phase"] = {"clean": "off", "destroy": "destroyed", "tpm-stop": "emergency-off"}[op]
            if op == "destroy" and abandoned:
                record(directory / f"c04-{lease['attempt']}-{epoch}-abandoned-qga.json", bindings)
                update["abandoned_qga"] = abandoned
                for key in abandoned:
                    del update[key]
        elif op == "stage":
            if result != {"sha256": ISO_SHA}:
                refuse("staged ISO digest changed")
            update["phase"] = "staged"
        elif op == "qga":
            # Keep durable custody for asynchronous guest-exec. Only status
            # for the returned PID may advance while a guest task is pending.
            return self.finish_qga(directory, lease_path, pending, update, args, result)
        record(lease_path, update, replace=True)
        retire(pending)
        return result

    @staticmethod
    def finish_qga(directory, lease_path, pending, update, args, result):
        verb = args.get("execute")
        if (type(result) is not dict or set(result) != {"return"}):
            refuse("QGA command outcome unknown")
        value = result["return"]
        guest_pid = update.get("guest_pid")
        if verb == "guest-file-open":
            if type(value) is not int or value < 0:
                refuse("invalid QGA file handle")
            update["guest_handle"] = value
        elif verb == "guest-file-write":
            data = args["arguments"].get("buf-b64")
            if (type(data) is not str or type(value) is not dict or set(value) != {"count", "eof"}
                    or type(value["count"]) is not int or type(value["eof"]) is not bool
                    or value["count"] != len(base64.b64decode(data, validate=True)) or value["eof"]):
                refuse("QGA write incomplete or invalid count/eof schema")
        elif verb == "guest-file-close":
            if value != {}:
                refuse("QGA file close unconfirmed")
            update.pop("guest_handle")
        if verb == "guest-exec":
            if type(value) is not dict or type(value.get("pid")) is not int or value["pid"] <= 0:
                refuse("QGA execution receipt is invalid")
            update["guest_pid"] = value["pid"]
        if verb == "guest-exec-status":
            if (guest_pid != args.get("arguments", {}).get("pid") or type(value) is not dict
                    or type(value.get("exited")) is not bool or value.get("out-truncated")
                    or value.get("err-truncated")):
                refuse("QGA execution state is not correlated")
            if value["exited"]:
                if type(value.get("exitcode")) is not int:
                    refuse("missing guest execution exit")
                update.pop("guest_pid")
            else:
                # A nonterminal read can be polled again at the same planned
                # position. Only terminal evidence consumes the position.
                update["sequence"] -= 1
        record(lease_path, update, replace=True)
        retire(pending)
        return result


def decode_qga(args):
    verbs = {"guest-ping", "guest-exec", "guest-exec-status",
             "guest-file-open", "guest-file-write", "guest-file-close"}
    if (set(args) not in ({"execute"}, {"execute", "arguments"})
            or type(args.get("execute")) is not str or args["execute"] not in verbs
            or type(args.get("arguments", {})) is not dict):
        refuse("QGA command outside approved surface")
    return json.dumps(args, sort_keys=True, separators=(",", ":"))


class LinuxBackend:
    """Observe and mutate the exact slot while the broker holds common custody."""

    def __init__(self, root, deadline):
        self.root = root
        self.deadline = deadline
        self.manager = Path(__file__).with_name("vgpu_rounds.py")
        self.rounds = Rounds(str(root), out=sys.stderr)
        self.rounds.host.run = self.run
        self.slice = Path("/sys/fs/cgroup") / EDI_CGROUP.lstrip("/")
        self.deployment = None

    def executable(self, path, expected):
        path = Path(path)
        private(path)
        if digest_file(path, self.deadline, GIB) != expected:
            refuse(f"unapproved executable digest: {path}")

    def command_path(self, name):
        path = "/usr/bin/" + name
        manifest = self.deployment["executables"]
        if path not in manifest:
            refuse(f"host executable absent from approved deployment: {name}")
        # Distribution executable aliases must resolve to the pinned file.
        real = Path(path).resolve(strict=True)
        self.executable(real, manifest[path])
        return path

    def unit(self, name, properties):
        result = self.run(["systemctl", "show", "-p", ",".join(properties), name]).stdout
        entries = [line.split("=", 1) for line in result.splitlines()]
        fields = dict(entries)
        if len(entries) != len(properties) or set(fields) != set(properties):
            refuse("systemd unit properties missing or ambiguous")
        return fields

    def limit(self, seconds):
        remaining = self.deadline - time.monotonic()
        if remaining <= 0:
            refuse("broker phase deadline crossed")
        return min(seconds, remaining)

    @staticmethod
    def output_limit():
        resource.setrlimit(resource.RLIMIT_FSIZE, (CAP, CAP))

    def run(self, argv, check=True, timeout=8):
        if "/" in argv[0]:
            refuse("unexpected host executable")
        argv = [self.command_path(argv[0]), *argv[1:]]
        with tempfile.TemporaryFile() as output, tempfile.TemporaryFile() as errors:
            result = subprocess.run(argv, stdin=subprocess.DEVNULL, stdout=output, stderr=errors,
                                    timeout=self.limit(timeout), preexec_fn=self.output_limit)
            output.seek(0)
            errors.seek(0)
            stdout, stderr = output.read(CAP + 1), errors.read(CAP + 1)
        if max(len(stdout), len(stderr)) >= CAP or (check and result.returncode):
            refuse(f"bounded host command failed: {argv[0]} ({result.returncode})")
        return subprocess.CompletedProcess(argv, result.returncode, stdout.decode(), stderr.decode())

    def bind(self, expected, deployment):
        if (type(deployment) is not dict or set(deployment) != {
            "executables", "tpm_path", "qemu_path", "cpu_quota", "cpu_period", "memory_high", "memory_max",
            "min_disk_gib", "min_gpu_mib", "helper_prefix", "qemu_uid", "tpm_uid", "access_policy_sha256"
        }):
            refuse("missing exact approved deployment and capacity manifest")
        if (type(deployment["executables"]) is not dict
                or not all(isinstance(k, str) and k.startswith("/") and isinstance(v, str)
                           and DIGEST.fullmatch(v) for k, v in deployment["executables"].items())
                or not all(type(deployment[k]) is int and deployment[k] > 0 for k in (
                    "cpu_quota", "cpu_period", "memory_high", "memory_max", "min_disk_gib", "min_gpu_mib", "qemu_uid", "tpm_uid"))
                or deployment["min_disk_gib"] < 100
                or deployment["helper_prefix"] != "vgpu-c04-broker-"
                or not isinstance(deployment["access_policy_sha256"], str)
                or not DIGEST.fullmatch(deployment["access_policy_sha256"])):
            refuse("invalid approved deployment/capacity manifest")
        if not hasattr(os, "pidfd_open") or not hasattr(signal, "pidfd_send_signal"):
            refuse("broker interpreter lacks exact-process TPM stop support")
        os.close(os.pidfd_open(os.getpid()))
        self.deployment = deployment
        policy = self.root / ".admission" / "access-policy.attestation"
        private(policy)
        if digest_file(policy, self.deadline, CAP) != deployment["access_policy_sha256"]:
            refuse("deployed access-policy attestation differs from approval")
        private(self.manager)
        if digest_file(self.manager, self.deadline, GIB) != expected:
            refuse("deployed manager digest changed")
        self.effective_limits()

    def process(self, pid, path, uid):
        if pid < 2:
            refuse("unknown placement PID")
        directory = Path("/proc") / str(pid)
        before = (directory / "stat").read_text().rsplit(")", 1)[1].split()
        group = [line[3:] for line in (directory / "cgroup").read_text().splitlines() if line.startswith("0::")]
        actual_exe = os.readlink(directory / "exe")
        status = (directory / "status").read_text().splitlines()
        uids = [line.split()[1:] for line in status if line.startswith("Uid:")]
        if (actual_exe != path or uids != [[str(uid)] * 4]
                or path not in self.deployment["executables"]):
            refuse("process executable or credential provenance changed")
        self.executable(path, self.deployment["executables"][path])
        after = (directory / "stat").read_text().rsplit(")", 1)[1].split()
        if (before[19] != after[19] or after[0] in {"X", "Z"}
                or len(group) != 1 or not group[0].startswith(EDI_CGROUP + "/")):
            refuse("process identity or aggregate cgroup placement changed")
        return dict(pid=pid, start=after[19], cgroup=group[0])

    def domain(self, name, *, inactive=False):
        args = ["virsh", "dumpxml", name]
        if inactive:
            args.append("--inactive")
        return ET.fromstring(self.run(args).stdout)

    def tpm(self, name):
        unit = name + "-tpm.service"
        fields = self.tpm_unit(unit)
        return self.active_tpm(unit, fields)

    def tpm_unit(self, unit):
        return self.unit(unit, ("LoadState", "ActiveState", "SubState", "Slice", "ControlGroup",
                                "MainPID", "Transient", "ExecStart", "InvocationID", "Restart"))

    def active_tpm(self, unit, fields):
        tpm = self.process(int(fields["MainPID"]), self.deployment["tpm_path"], self.deployment["tpm_uid"])
        if (fields["LoadState"] != "loaded" or fields["ActiveState"] != "active"
                or fields["SubState"] != "running" or fields["Restart"] != "no"
                or not NONCE.fullmatch(fields["InvocationID"]) or not int(fields["InvocationID"], 16)
                or fields["Slice"] != EDI_SLICE
                or fields["ControlGroup"] != tpm["cgroup"] or fields["Transient"] != "yes"
                or not fields["ExecStart"].startswith("{ path=" + self.deployment["tpm_path"] + " ;")):
            refuse("TPM systemd unit provenance changed")
        return dict(tpm, unit=unit, invocation=fields["InvocationID"])

    def epoch_tpm(self, expected):
        unit = DOMAIN + "-tpm.service"
        if not isinstance(expected, dict) or expected.get("unit") != unit:
            refuse("missing exact epoch TPM identity")
        fields = self.tpm_unit(unit)
        invocation = fields["InvocationID"]
        # An absent/garbage-collected unit may have no invocation ID. That
        # can prove current inactivity, but never authorizes a signal.
        if invocation not in {expected["invocation"], "", "0" * 32}:
            refuse("TPM systemd invocation replaced")
        if (fields["LoadState"] in {"loaded", "not-found"} and fields["ActiveState"] == "inactive"
                and fields["SubState"] == "dead" and fields["MainPID"] == "0"):
            return None
        actual = self.active_tpm(unit, fields)
        if actual != expected:
            refuse("TPM process replaced")
        return actual

    def stop_epoch_tpm(self, expected):
        self.identity("shut off")
        if self.epoch_tpm(expected) is None:
            return "already-inactive"
        # Pin the kernel process object. A unit-name stop could hit a new
        # process after validation; a pidfd signal cannot follow PID reuse.
        fd = os.pidfd_open(expected["pid"])
        try:
            if self.epoch_tpm(expected) is None:
                return "already-inactive"
            self.identity("shut off")
            signal.pidfd_send_signal(fd, signal.SIGTERM)
            if not select.select([fd], [], [], self.limit(15))[0]:
                refuse("epoch TPM did not exit after bounded signal")
            while self.epoch_tpm(expected) is not None:
                time.sleep(self.limit(0.1))
        finally:
            os.close(fd)
        self.identity("shut off")
        return "epoch-signaled-inactive"


    def scoped_process(self, process, suffix):
        relative = process["cgroup"].removeprefix(EDI_CGROUP + "/")
        if relative == process["cgroup"]:
            refuse("process outside project cgroup")
        name, _, _ = relative.partition("/")
        if not name.endswith(suffix):
            refuse("unexpected process unit type")
        fields = self.unit(name, ("ActiveState", "Slice", "ControlGroup"))
        expected = EDI_CGROUP + "/" + name
        if fields != {"ActiveState": "active", "Slice": EDI_SLICE, "ControlGroup": expected}:
            refuse("systemd process scope provenance changed")
        return dict(process, unit=name)

    def processes(self, name):
        pid = int(Path(f"/run/libvirt/qemu/{name}.pid").read_text())
        qemu = self.scoped_process(self.process(pid, self.deployment["qemu_path"],
                                              self.deployment["qemu_uid"]), ".scope")
        argv = (Path("/proc") / str(pid) / "cmdline").read_bytes().split(b"\0")
        if not any(item.startswith(b"guest=" + name.encode() + b",") for item in argv):
            refuse("libvirt PID does not identify the expected guest")
        return dict(qemu=qemu, tpm=self.tpm(name))

    def identity(self, required=None, *, retained=False):
        private(self.root / "ledger.lock")
        private(self.root / "ledger.jsonl")
        with (self.root / "ledger.lock").open("rb") as ledger_lock:
            fcntl.flock(ledger_lock, fcntl.LOCK_SH | fcntl.LOCK_NB)
            current_round, child = self.rounds._child("c04")
            cfg = self.rounds.cfg
        xml = self.domain(UUID, inactive=True) if retained else self.domain(UUID)
        devices = xml.findall("devices/hostdev[@type='mdev']/source/address")
        if (current_round["id"] != ROUND or child["id"] != CHILD or child["base"] != BASE
                or current_round["base"] != BASE or xml.findtext("uuid") != UUID
                or xml.findtext("name") != DOMAIN or cfg["slots"]["c04"]["mdev"] != MDEV
                or [item.get("uuid") for item in devices] != [MDEV]
                or xml.findtext("resource/partition") != LIBVIRT_PARTITION):
            refuse("c04 ledger, libvirt, partition or mdev identity changed")
        state = self.run(["virsh", "domstate", UUID]).stdout.strip()
        if state not in {"running", "shut off"} or (required is not None and required != state):
            refuse("exact c04 state not established")
        info = dict(uuid=UUID, child=CHILD, base=BASE, mdev=MDEV, state=state,
                    child_sequence=child["seq"])
        if retained:
            info["retained_paths"] = self.retained_sources(child, xml)
        if state == "running":
            info["processes"] = self.processes(DOMAIN)
        return info

    def retained_sources(self, child, xml):
        slot = self.rounds.slot_dir("c04")
        names = ("disk.qcow2", "nvram.fd", "tpm-state", "work.qcow2")
        paths = {name: slot / name for name in names}
        if child.get("paths") != [str(path) for path in paths.values()]:
            refuse("ledger-recorded c04 child paths differ from the managed slot")
        observed = {}
        for name, path in paths.items():
            try:
                metadata = path.lstat()
                canonical = path.resolve(strict=True)
            except OSError:
                refuse(f"retained child path missing or inaccessible: {name}")
            is_kind = stat.S_ISDIR if name == "tpm-state" else stat.S_ISREG
            if (canonical != path or not is_kind(metadata.st_mode) or
                    (name != "tpm-state" and metadata.st_nlink != 1)):
                refuse(f"retained child path is aliased or has wrong type: {name}")
            observed[name] = [metadata.st_dev, metadata.st_ino]
        if len({tuple(value) for value in observed.values()}) != len(observed):
            refuse("retained child paths share an inode")

        expected_disks = {"sda": str(paths["disk.qcow2"]), "sdc": str(paths["work.qcow2"])}
        disks = {}
        for disk in xml.findall("devices/disk"):
            if disk.get("device") == "cdrom":
                continue
            targets = disk.findall("target")
            sources = disk.findall("source")
            if (disk.get("type") != "file" or disk.get("device") != "disk"
                    or len(targets) != 1 or len(sources) != 1
                    or targets[0].get("dev") in disks):
                refuse("ambiguous persistent c04 disk sources")
            disks[targets[0].get("dev")] = sources[0].get("file")
        if disks != expected_disks:
            refuse("persistent c04 disk sources differ from retained child")
        nvram = xml.findall("os/nvram")
        if len(nvram) != 1 or len(nvram[0]) or nvram[0].text != str(paths["nvram.fd"]):
            refuse("persistent c04 NVRAM source differs from retained child")
        args = [node.get("value", "") for node in xml.findall(
            "{http://libvirt.org/schemas/domain/qemu/1.0}commandline/"
            "{http://libvirt.org/schemas/domain/qemu/1.0}arg")]
        tpm_args = ["-chardev", f"socket,id=chrtpm,path=/run/{DOMAIN}-tpm/swtpm.sock",
                    "-tpmdev", "emulator,id=tpm0,chardev=chrtpm",
                    "-device", "tpm-crb,tpmdev=tpm0"]
        index = args.index("-tpmdev") - 2 if "-tpmdev" in args else -1
        if (index < 0 or args[index:index + len(tpm_args)] != tpm_args
                or args.count("-tpmdev") != 1 or xml.findall("devices/tpm")
                or any("chrtpm" in arg or "tpmdev" in arg or "swtpm.sock" in arg
                       for arg in args[:index] + args[index + len(tpm_args):])):
            refuse("persistent c04 TPM source differs from the managed socket")
        return observed

    def verify_off(self):
        self.identity("shut off")
        fields = self.run(["systemctl", "show", "-p", "LoadState,ActiveState,SubState",
                           DOMAIN + "-tpm.service"]).stdout.splitlines()
        if (len(fields) != 3 or set(fields) not in (
                {"LoadState=loaded", "ActiveState=inactive", "SubState=dead"},
                {"LoadState=not-found", "ActiveState=inactive", "SubState=dead"})):
            refuse("exact TPM inactivity unconfirmed")

    def effective_limits(self):
        helper = self.scoped_process(self.process(os.getpid(), os.readlink("/proc/self/exe"), 0), ".scope")
        if not helper["unit"].startswith(self.deployment["helper_prefix"]):
            refuse("broker is outside its approved keeper scope")
        if self.unit(EDI_SLICE, ("ActiveState", "ControlGroup")) != {
            "ActiveState": "active", "ControlGroup": EDI_CGROUP
        }:
            refuse("systemd aggregate slice inactive or mismatched")
        cpus = os.cpu_count()
        mem = {p[0].rstrip(":"): int(p[1]) for line in Path("/proc/meminfo").read_text().splitlines()
               if len(p := line.split()) >= 2}
        quota, period = map(int, (self.slice / "cpu.max").read_text().split())
        memory_high = int((self.slice / "memory.high").read_text())
        memory = int((self.slice / "memory.max").read_text())
        if (quota, period, memory_high, memory) != tuple(self.deployment[k] for k in
                ("cpu_quota", "cpu_period", "memory_high", "memory_max")):
            refuse("effective kernel caps differ from approval")
        if not (0 < 2 * quota <= cpus * period and 0 < 2 * memory <= mem["MemTotal"] * 1024
                and 0 < memory_high <= memory and 100 * memory_high <= 45 * mem["MemTotal"] * 1024):
            refuse("effective Edi limits exceed half of the machine")
        return helper, quota, period, memory, mem

    def capacity(self, running=False):
        helper, quota, period, memory, mem = self.effective_limits()
        names = self.run(["virsh", "list", "--name"]).stdout.splitlines()
        if (DOMAIN in names) != running:
            refuse("c04 activity does not match admission phase")
        targets = {name for name in names if name.startswith("vgpu-round-")}
        if not running:
            targets.add(DOMAIN)
        totals = [0, 0]
        inventory = {}
        for name in sorted(targets):
            xml = self.domain(name)
            ram, current = xml.find("memory"), xml.find("currentMemory")
            vcpus = int(xml.findtext("vcpu"))
            if (not re.fullmatch(r"vgpu-round-c0[1-4]", name)
                    or xml.findtext("resource/partition") != LIBVIRT_PARTITION
                    or ram.get("unit") != "KiB" or current.get("unit") != "KiB"
                    or int(ram.text) != int(current.text)):
                refuse("unverified domain allocation or partition")
            if name == DOMAIN and (vcpus, int(ram.text)) != (4, 8 * 1024**2):
                refuse("wrong pinned c04 allocation")
            totals[0] += vcpus + 1
            totals[1] += int(ram.text)
            inventory[name] = dict(vcpus=vcpus, kib=int(ram.text),
                                   processes=self.processes(name) if name in names else None)
        disk = os.statvfs(self.root / "slots" / "c04")
        gpu = self.run(["nvidia-smi", "--query-gpu=memory.free", "--format=csv,noheader,nounits"]).stdout.split()
        if (totals[0] * period > quota or totals[1] * 1024 > memory
                or (not running and mem["MemAvailable"] < 8 * 1024**2)
                or disk.f_bavail * disk.f_frsize < self.deployment["min_disk_gib"] * GIB
                or len(gpu) != 1 or int(gpu[0]) < (1 if running else self.deployment["min_gpu_mib"])):
            refuse("insufficient Edi CPU, memory, disk or GPU capacity")
        return dict(quota=quota, period=period, memory_max=memory,
                    memory_high=self.deployment["memory_high"], helper=helper,
                    active=inventory, disk_free=disk.f_bavail * disk.f_frsize, gpu_free_mib=int(gpu[0]))

    def fence(self):
        row = json.loads(self.run(["journalctl", "-k", "-b", "-n", "1", "-o", "json", "--no-pager"]).stdout)
        cursor, boot = row["__CURSOR"], row["_BOOT_ID"]
        if not CURSOR.fullmatch(cursor) or not NONCE.fullmatch(boot):
            refuse("invalid independent journal fence")
        return {"cursor": cursor, "boot": boot}

    def journal(self, begin, end=None):
        end = self.fence() if end is None else end
        if end["boot"] != begin["boot"]:
            refuse("kernel boot changed since admission")
        report = self.run(["journalctl", "-k", "-b", "--cursor", begin["cursor"],
                           "-o", "json", "--no-pager"]).stdout.encode()
        # A concurrent row after the fence cannot make it disappear. Include
        # only through that fence and let later rows be checked at closeout.
        interval = []
        for line in report.splitlines():
            interval.append(line)
            if json.loads(line).get("__CURSOR") == end["cursor"]:
                break
        return end, b"\n".join(interval) + b"\n"

    def replay(self, begin, end=None):
        end, data = self.journal(begin, end)
        return dict(begin=begin, end=end,
                    sha256=validate_replay(data, begin["boot"], begin["cursor"], end["cursor"]))

    def require_xid(self, begin):
        end, data = self.journal(begin)
        validate_replay(data, begin["boot"], begin["cursor"], end["cursor"], require_xid=True)

    def mutate(self, op, args):
        slot = self.root / "slots" / "c04"
        iso = slot / ISO_NAME
        if op == "stage":
            source = self.root / ".admission" / ISO_NAME
            private(source)
            if digest_file(source, self.deadline, 64 * 1024**2) != ISO_SHA:
                refuse("source ISO digest mismatch")
            self.rounds.check_budget(source.stat().st_size)
            with source.open("rb") as src, iso.open("xb") as dst:
                for chunk in iter(lambda: src.read(1048576), b""):
                    self.limit(20)
                    dst.write(chunk)
                dst.flush()
                os.fsync(dst.fileno())
            sync(slot)
            observed = digest_file(iso, self.deadline, 64 * 1024**2)
            if observed != ISO_SHA:
                refuse("staged ISO digest changed")
            with self.rounds.ledger.lock():
                entry = self.rounds.ledger.live("slot")["slot/c04"]
                paths = list(entry.get("paths", [])) + [str(iso)]
                self.rounds.ledger.append("created", "slot", "slot/c04", paths=paths)
            return {"sha256": observed}
        if op in {"start", "attach"} and digest_file(iso, self.deadline, 64 * 1024**2) != ISO_SHA:
            refuse("staged ISO digest mismatch")
        if op == "start":
            cfg_path = Path(self.rounds.cfg["swtpm_root"]) / "usr/bin/swtpm"
            if str(cfg_path) != self.deployment["tpm_path"]:
                refuse("manager TPM executable differs from approval")
            self.executable(cfg_path, self.deployment["executables"][str(cfg_path)])
            qemu = self.domain(UUID).findtext("devices/emulator")
            if qemu != self.deployment["qemu_path"]:
                refuse("libvirt QEMU emulator differs from approval")
            self.executable(qemu, self.deployment["executables"][qemu])
            self.verify_off()
            def check_tpm():
                identity = self.tpm(DOMAIN)
                args["checkpoint_tpm"](identity)
                return identity

            self.rounds.child_start("c04", check_tpm=check_tpm)
        elif op == "attach":
            self.run(["virsh", "change-media", UUID, "sdb", str(iso), "--live"])
        elif op == "eject":
            self.run(["virsh", "change-media", UUID, "sdb", "--eject", "--live"])
        elif op == "qga":
            return json.loads(self.run(["virsh", "qemu-agent-command", UUID, "--timeout", "8",
                                        decode_qga(args)], timeout=12).stdout)
        elif op == "clean":
            # Use explicit accepted/unknown semantics. Never fall through to destroy.
            self.run(["virsh", "shutdown", UUID], timeout=10)
            while self.run(["virsh", "domstate", UUID]).stdout.strip() != "shut off":
                time.sleep(self.limit(1))
            return {"operation": op, "tpm": self.stop_epoch_tpm(args["epoch_tpm"])}
        elif op == "destroy":
            self.run(["virsh", "destroy", UUID], timeout=15)
        elif op == "tpm-stop":
            return {"operation": op, "tpm": self.stop_epoch_tpm(args["epoch_tpm"])}
        return {"operation": op}


def confirm_transport(root, request, session, receipt):
    with common_lock(root) as directory:
        path = directory / IN_FLIGHT
        if read(path) != dict(attempt=request["attempt"], session=session,
                              sequence=request["sequence"], receipt=receipt):
            refuse("transport acknowledgment does not bind to dispatch")
        retire(path)


def serve_connection(root, receive, send, backend_factory, session):
    while True:
        request = receive()
        if request is None:
            return
        receipt = uuid.uuid4().hex
        result = Broker(root, backend_factory()).execute(request, "G04",
                                                          session=session, receipt=receipt)
        send({"result": result, "receipt": receipt})
        if receive() != {"received": receipt}:
            refuse("keeper lost before acknowledging exact broker result")
        if request["operation"] != "inspect":
            confirm_transport(root, request, session, receipt)
        send({"confirmed": receipt})
        if request["operation"] == "close":
            return


def transfer_intent(directory, nonce, approval_pins):
    if (not isinstance(nonce, str) or not NONCE.fullmatch(nonce)
            or not isinstance(approval_pins, (tuple, list)) or len(approval_pins) != 2 or not all(
                isinstance(pin, str) and DIGEST.fullmatch(pin) for pin in approval_pins)):
        refuse("invalid transfer nonce or approval pins")
    target = dict(slot="c04", uuid=UUID, round=ROUND, child=CHILD, base=BASE, mdev=MDEV)
    approvals = []
    for role, pin in zip(("custodian", "host-owner"), approval_pins):
        path = directory / f"c04-transfer-{nonce}-{role}.json"
        approval = read(path, pin)
        if (type(approval) is not dict or set(approval) != {"role", "intent"}
                or approval["role"] != role):
            refuse("transfer approval digest or role mismatch")
        approvals.append(approval["intent"])
    intent = approvals[0]
    evidence_name = f"c04-transfer-{nonce}-evidence.manifest"
    if (intent != approvals[1] or type(intent) is not dict or set(intent) != {
            "released_card", "card", "owner", "nonce", "target", "child_sequence",
            "retained_paths", "evidence_ref", "evidence_sha256", "proof_sha256"
            } or type(intent["released_card"]) is not int or intent["released_card"] != 366
            or type(intent["card"]) is not int or intent["card"] != 369 or intent["owner"] != "G04"
            or intent["nonce"] != nonce or intent["target"] != target
            or type(intent["child_sequence"]) is not int or intent["child_sequence"] < 1
            or intent["evidence_ref"] != evidence_name
            or any(not isinstance(intent[key], str) or not DIGEST.fullmatch(intent[key])
                   for key in ("evidence_sha256", "proof_sha256"))):
        refuse("approvals do not concur on exact transfer, target and evidence")
    evidence = read_protected(directory / evidence_name, intent["evidence_sha256"])
    if not evidence:
        refuse("retained evidence manifest is empty")
    return intent


def transfer_identity(directory, backend, intent):
    proof_path = directory / "proof-deployment.json"
    deployment = read(proof_path, intent["proof_sha256"])
    backend.bind(deployment["manager_sha256"], deployment["deployment"])
    backend.verify_off()
    identity = backend.identity("shut off", retained=True)
    if identity["child_sequence"] != intent["child_sequence"]:
        refuse("c04 child ledger sequence changed")
    if identity["retained_paths"] != intent["retained_paths"]:
        refuse("retained child inode identity changed")
    return identity


def transfer_c04(root, backend, nonce, approval_pins):
    """Record custody only, using the common lock and immutable approvals."""
    with common_lock(root) as directory:
        if any(os.path.lexists(directory / name) for name in (
                *C04_CUSTODY_FENCES, LEASE, FENCE, PENDING, IN_FLIGHT
        )):
            refuse("existing custody, transfer or unresolved operation")
        intent = transfer_intent(directory, nonce, approval_pins)
        identity = transfer_identity(directory, backend, intent)
        receipt = dict(intent=intent, verified_evidence_sha256=intent["evidence_sha256"], approval_sha256=list(approval_pins), identity=identity,
                       disposition="custody-only", recorded_unix_ns=time.time_ns())
        # Publish complete bytes under an exclusive name. The receipt is also
        # the persistent fence. No retry may replace it or use the staging file.
        staged = directory / C04_TRANSFER_PREPARED
        record(staged, receipt)
        os.link(staged, directory / C04_TRANSFER, follow_symlinks=False)
        sync(directory)
        return receipt


def consume_c04_admission(root, backend, nonce, attempt, approval_pin):
    """Consume the exact transfer once and record an admission reservation."""
    if not NONCE.fullmatch(nonce) or not NONCE.fullmatch(attempt) or not DIGEST.fullmatch(approval_pin):
        refuse("invalid admission nonce, attempt or approval pin")
    with common_lock(root) as directory:
        if any(os.path.lexists(directory / name) for name in (
                C04_ADMISSION, C04_ADMISSION_PREPARED, LEASE, FENCE, PENDING, IN_FLIGHT
        )):
            refuse("admission already consumed, prepared or blocked by unresolved operation")
        approval = read(directory / f"c04-369-{attempt}-admission.json", approval_pin)
        binding = dict(card=369, owner="G04", transfer_nonce=nonce, attempt=attempt, epoch=1)
        if (type(approval) is not dict or set(approval) != (
                set(binding) | {"receipt_sha256", "profile_sha256", "expires_unix_ns"})
                or any(type(approval[key]) is not type(value) or approval[key] != value
                       for key, value in binding.items())
                or type(approval["expires_unix_ns"]) is not int
                or any(not isinstance(approval[key], str) or not DIGEST.fullmatch(approval[key])
                       for key in ("receipt_sha256", "profile_sha256"))):
            refuse("admission approval does not bind this exact attempt")
        if time.time_ns() >= approval["expires_unix_ns"]:
            refuse("admission approval expired")
        receipt_path = directory / C04_TRANSFER
        prepared_path = directory / C04_TRANSFER_PREPARED
        receipt = read(receipt_path, approval["receipt_sha256"])
        read_protected(prepared_path, approval["receipt_sha256"])
        if not receipt_path.samefile(prepared_path):
            refuse("transfer prepared and committed receipts are not the same inode")
        if (type(receipt) is not dict or receipt.get("disposition") != "custody-only"
                or set(receipt) != {"intent", "verified_evidence_sha256", "approval_sha256", "identity",
                                    "disposition", "recorded_unix_ns"}):
            refuse("invalid custody-only receipt")
        intent = transfer_intent(directory, nonce, receipt["approval_sha256"])
        if receipt["intent"] != intent or receipt["verified_evidence_sha256"] != intent["evidence_sha256"]:
            refuse("custody receipt differs from verified transfer intent")
        profile = read_protected(directory / f"c04-369-{attempt}-profile.json", approval["profile_sha256"])
        if not profile:
            refuse("admission profile is empty")
        identity = transfer_identity(directory, backend, intent)
        if identity != receipt["identity"]:
            refuse("current retained identity differs from committed custody receipt")
        capacity = backend.capacity(running=False)
        fence = backend.fence()
        backend.verify_off()
        # Persist only within the approval and backend deadlines after fresh reads.
        backend.limit(1)
        recorded = time.time_ns()
        if recorded >= approval["expires_unix_ns"]:
            refuse("admission approval expired during verification")
        admission = dict(binding, disposition="reserved-no-dispatch", approval_sha256=approval_pin,
                         receipt_sha256=approval["receipt_sha256"], profile_sha256=approval["profile_sha256"],
                         proof_sha256=intent["proof_sha256"], evidence_sha256=intent["evidence_sha256"],
                         identity=identity, capacity=capacity, fence=fence, recorded_unix_ns=recorded)
        prepared = directory / C04_ADMISSION_PREPARED
        record(prepared, admission)
        os.link(prepared, directory / C04_ADMISSION, follow_symlinks=False)
        sync(directory)
        return admission


def main():
    # SSH supplies only its fixed role. The host operator uses a separate
    # entry through the same verified launcher; neither supplies a root path.
    operator_transfer = len(sys.argv) == 5 and sys.argv[1] == "custody-transfer"
    operator_admission = len(sys.argv) == 5 and sys.argv[1] == "consume-369-admission"
    if (os.geteuid() != 0 or
            (sys.argv[1:] not in (["G04"], ["G04-proof"]) and not (operator_transfer or operator_admission))):
        refuse("broker is reserved for the installed G04 forced command")
    os.umask(0o077)
    os.environ.clear()
    os.environ.update(PATH="/usr/bin:/bin", LC_ALL="C", TMPDIR=str(ROOT / ".admission"))
    if operator_admission:
        backend = LinuxBackend(ROOT, time.monotonic() + 40)
        admission = consume_c04_admission(ROOT, backend, *sys.argv[2:])
        print(json.dumps(admission, sort_keys=True), flush=True)
        return
    if operator_transfer:
        backend = LinuxBackend(ROOT, time.monotonic() + 40)
        receipt = transfer_c04(ROOT, backend, sys.argv[2], sys.argv[3:])
        print(json.dumps(receipt, sort_keys=True), flush=True)
        return
    if sys.argv[1:] == ["G04-proof"]:
        backend = LinuxBackend(ROOT, time.monotonic() + 40)
        with common_lock(ROOT):
            deployment = read(ROOT / ".admission" / "proof-deployment.json")
            backend.bind(deployment["manager_sha256"], deployment["deployment"])
            identity = backend.identity()
            running = identity["state"] == "running"
            evidence = dict(identity=identity, capacity=backend.capacity(running=running),
                            boot=backend.fence(), observed_unix_ns=time.time_ns())
            if not running:
                backend.verify_off()
        print(json.dumps(evidence, sort_keys=True), flush=True)
        return

    def read_expired(_signal, _frame):
        refuse("broker request read deadline")

    signal.signal(signal.SIGALRM, read_expired)

    def receive():
        signal.alarm(120)
        try:
            data = sys.stdin.buffer.readline(CAP + 1)
        finally:
            signal.alarm(0)
        if not data:
            return None
        if len(data) > CAP or not data.endswith(b"\n"):
            refuse("incomplete or oversize broker request")
        result = json.loads(data)
        if type(result) is not dict:
            refuse("invalid broker request")
        return result

    def send(result):
        data = (json.dumps(result, sort_keys=True) + "\n").encode()
        if len(data) > CAP:
            refuse("oversize broker result")
        signal.alarm(15)
        try:
            sys.stdout.buffer.write(data)
            sys.stdout.buffer.flush()
        finally:
            signal.alarm(0)

    serve_connection(ROOT, receive, send, lambda: LinuxBackend(ROOT, time.monotonic() + 100),
                     uuid.uuid4().hex)


if __name__ == "__main__":
    try:
        main()
    except (AdmissionRefused, KeyError, ValueError, OSError, RuntimeError, subprocess.SubprocessError) as err:
        print(f"broker: {err}", file=sys.stderr)
        sys.exit(2)
