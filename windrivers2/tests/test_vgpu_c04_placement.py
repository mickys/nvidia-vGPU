"""Offline placement transaction with a fake libvirt and systemd backend."""

import json
from pathlib import Path
import subprocess
import sys
import tempfile
import time
from types import SimpleNamespace
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import vgpu_c04_placement as placement
from vgpu_admission_lock import common_lock, manager_mutation


class FakeBackend(placement.PlacementBackend):
    def __init__(self, root):
        super().__init__(root, time.monotonic() + 60)
        slot = root / "slots" / "c04"
        slot.mkdir(parents=True)
        paths = [slot / name for name in ("disk.qcow2", "nvram.fd", "tpm-state", "work.qcow2")]
        for path in paths:
            if path.name == "tpm-state":
                path.mkdir()
            else:
                path.write_text(path.name)
        disk, nvram, _, work = paths
        self.rounds._child = lambda slot: (
            dict(id=placement.ROUND, base=placement.BASE),
            dict(id=placement.CHILD, base=placement.BASE, seq=4386, paths=list(map(str, paths))),
        )
        self.xml = f"""<domain xmlns:qemu='http://libvirt.org/schemas/domain/qemu/1.0'>
  <name>{placement.DOMAIN}</name><uuid>{placement.UUID}</uuid>
  <os><nvram>{nvram}</nvram></os>
  <devices>
    <disk type='file' device='disk'><source file='{disk}'/><target dev='sda'/></disk>
    <disk type='file' device='disk'><source file='{work}'/><target dev='sdc'/></disk>
    <disk type='file' device='cdrom'><source file='/media/retained.iso'/></disk>
    <hostdev type='mdev' ramfb='on'><source><address uuid='{placement.MDEV}'/></source></hostdev>
  </devices>
  <qemu:commandline>
    <qemu:arg value='-chardev'/>
    <qemu:arg value='socket,id=chrtpm,path=/run/{placement.DOMAIN}-tpm/swtpm.sock'/>
    <qemu:arg value='-tpmdev'/><qemu:arg value='emulator,id=tpm0,chardev=chrtpm'/>
    <qemu:arg value='-device'/><qemu:arg value='tpm-crb,tpmdev=tpm0'/>
  </qemu:commandline>
</domain>"""
        self.calls = []
        self.state = "shut off"
        self.tpm = "inactive"
        self.autostart = "disable"
        self.failure = None
        self.slice = root / "fake-cgroup"
        self.slice.mkdir()
        for name, value in placement.CAPS.items():
            (self.slice / name).write_text(value)
        (self.slice / "cgroup.events").write_text("populated 0\nfrozen 0\n")

    def verify_slice(self):
        # The worker has different resources from Edi. Exercise the other
        # production checks with an injected Edi resource observation.
        from unittest.mock import patch
        with patch.object(placement.os, "sysconf", side_effect={
            "SC_NPROCESSORS_ONLN": 32, "SC_PHYS_PAGES": 131815768 // 4,
            "SC_PAGE_SIZE": 4096,
        }.__getitem__):
            super().verify_slice()

    def run(self, argv, **kwargs):
        self.calls.append(argv)
        if argv == ["virsh", "domstate", placement.UUID]:
            out = self.state
        elif argv == ["virsh", "dominfo", placement.UUID]:
            out = f"Persistent: yes\nAutostart: {self.autostart}\n"
        elif argv == ["virsh", "dumpxml", placement.UUID, "--inactive", "--security-info"]:
            out = self.xml
            if self.failure == "readback" and self.definitions:
                out = out.replace("retained.iso", "unexpected.iso")
        elif argv == ["systemctl", "show", "-p", "LoadState,ActiveState,SubState",
                      "vgpu-round-c04-tpm.service"]:
            out = f"LoadState=loaded\nActiveState={self.tpm}\nSubState=dead\n"
        elif argv == ["systemctl", "show", "-p", "ActiveState,ControlGroup", placement.EDI_SLICE]:
            out = f"ActiveState=active\nControlGroup={placement.EDI_CGROUP}\n"
        elif argv[:3] == ["virsh", "define", "--validate"]:
            if not (self.root / ".admission" / placement.PENDING).is_file():
                raise AssertionError("define without durable fence")
            self.xml = Path(argv[3]).read_text()
            if self.failure == "dispatch":
                raise subprocess.TimeoutExpired(argv, 1)
            out = ""
        else:
            raise AssertionError(argv)
        return SimpleNamespace(stdout=out)

    @property
    def definitions(self):
        return [argv for argv in self.calls if argv[:2] == ["virsh", "define"]]


class PlacementTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.directory = self.root / ".admission"
        self.directory.mkdir()
        for path in (self.directory / "project-admission.lock", self.root / "ledger.lock",
                     self.root / "ledger.jsonl"):
            path.touch()
        self.attempt = "a" * 32
        self.backend = FakeBackend(self.root)
        self.before, self.identity = self.backend.snapshot()

    def path(self, action):
        return self.directory / f"c04-placement-{self.attempt}-{action}.json"

    def authorize(self, action, **changes):
        approval = dict(action=action, attempt=self.attempt, uuid=placement.UUID,
                        child=placement.CHILD, expires_unix_ns=time.time_ns() + 10**10,
                        before_sha256=placement.digest(self.backend.xml), identity=self.identity,
                        executables={name: "b" * 64 for name in ("/usr/bin/virsh", "/usr/bin/systemctl")})
        if action == "rollback":
            approval["apply_receipt_sha256"] = placement.digest(self.path("apply").read_text())
        approval.update(changes)
        data = json.dumps(approval)
        self.path(action + "-approval").write_text(data)
        return placement.digest(data)

    def invoke(self, action="apply", **changes):
        pin = self.authorize(action, **changes)
        return placement.transaction(self.root, self.backend, action, self.attempt, pin)

    def test_apply_and_rollback_preserve_child_and_unrelated_services(self):
        retained = {path: path.read_bytes() for path in (self.root / "slots").rglob("*") if path.is_file()}
        self.invoke()
        self.assertEqual(placement.parse(self.backend.xml).findtext("resource/partition"),
                         placement.LIBVIRT_PARTITION)
        self.assertIn("retained.iso", self.backend.xml)
        self.invoke("rollback")
        self.assertEqual(self.backend.xml, self.before)
        self.assertEqual(len(self.backend.definitions), 2)
        self.assertEqual({path: path.read_bytes() for path in retained}, retained)
        for argv in self.backend.calls:
            self.assertNotIn("windrivers-tpm-04.service", argv)
            self.assertNotIn("vgpu-round-c03", argv)
        self.assertFalse((self.directory / placement.PENDING).exists())

    def test_define_timeout_and_readback_mismatch_keep_fence(self):
        for failure in ("dispatch", "readback"):
            with self.subTest(failure=failure):
                self.backend.failure = failure
                with self.assertRaises((placement.AdmissionRefused, subprocess.TimeoutExpired)):
                    self.invoke()
                self.assertTrue((self.directory / placement.PENDING).exists())
                self.assertFalse(self.path("apply").exists())
                with self.assertRaisesRegex(placement.AdmissionRefused, "unresolved"):
                    self.invoke()
                with self.assertRaisesRegex(placement.AdmissionRefused, "blocks manager CLI"):
                    with manager_mutation(self.root, "child/start"):
                        self.fail("manager bypassed the placement fence")
                (self.directory / placement.PENDING).unlink()  # Reset only the synthetic fixture.
                self.backend.xml = self.before
                self.backend.calls.clear()

    def test_rollback_timeout_keeps_forward_receipt_and_fence(self):
        self.invoke()
        receipt = self.path("apply").read_bytes()
        self.backend.failure = "dispatch"
        with self.assertRaises(subprocess.TimeoutExpired):
            self.invoke("rollback")
        self.assertEqual(self.backend.xml, self.before)
        self.assertEqual(self.path("apply").read_bytes(), receipt)
        self.assertFalse(self.path("rollback").exists())
        self.assertTrue((self.directory / placement.PENDING).exists())

    def test_refuses_stale_or_busy_before_define(self):
        with common_lock(self.root), self.assertRaisesRegex(placement.AdmissionRefused, "busy"):
            self.invoke()
        for fields, reason in (({"before_sha256": "c" * 64}, "differs from approval"),
                               ({"expires_unix_ns": 0}, "expired"),
                               ({"identity": {}}, "differs from approval")):
            with self.subTest(fields=fields), self.assertRaisesRegex(placement.AdmissionRefused, reason):
                self.invoke(**fields)
        self.assertFalse(self.backend.definitions)

    def test_refuses_running_domain_round_tpm_and_autostart(self):
        for attr, bad, reason in (("state", "running", "not shut off"),
                                  ("tpm", "active", "inactivity"),
                                  ("autostart", "enable", "autostart")):
            with self.subTest(attr=attr):
                old = getattr(self.backend, attr)
                setattr(self.backend, attr, bad)
                with self.assertRaisesRegex(placement.AdmissionRefused, reason):
                    self.invoke()
                setattr(self.backend, attr, old)
        self.assertFalse(self.backend.definitions)

    def test_refuses_conflicting_partition_or_retained_source(self):
        self.backend.xml = placement.candidate(self.before)
        with self.assertRaisesRegex(placement.AdmissionRefused, "already present"):
            self.invoke()
        self.backend.xml = self.before.replace("work.qcow2", "foreign.qcow2")
        with self.assertRaisesRegex(placement.AdmissionRefused, "disk sources"):
            self.invoke()
        self.assertFalse(self.backend.definitions)

    def test_rollback_refuses_drift_and_populated_slice(self):
        self.invoke()
        placed = self.backend.xml
        self.backend.xml = placed.replace("retained.iso", "foreign.iso")
        with self.assertRaisesRegex(placement.AdmissionRefused, "verified apply receipt"):
            self.invoke("rollback")
        self.backend.xml = placed
        (self.backend.slice / "cgroup.events").write_text("populated 1\n")
        with self.assertRaisesRegex(placement.AdmissionRefused, "not empty"):
            self.invoke("rollback")
        self.assertEqual(len(self.backend.definitions), 1)


if __name__ == "__main__":
    unittest.main()
