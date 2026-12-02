"""Offline tests for the custody-only transaction. No host commands run."""
import hashlib
import subprocess
import xml.etree.ElementTree as ET
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import vgpu_c04_broker as broker
from vgpu_admission_lock import AdmissionRefused, C04_TRANSFER, common_lock, manager_mutation


class TransferTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.directory = self.root / ".admission"
        self.directory.mkdir()
        (self.directory / "project-admission.lock").touch()
        self.nonce = "a" * 32
        self.backend = Mock(spec=broker.LinuxBackend)
        self.backend.identity.return_value = {"state": "shut off", "child_sequence": 7}
        self.proof = self.directory / "proof-deployment.json"
        self.evidence = self.directory / f"c04-transfer-{self.nonce}-evidence.manifest"
        self.evidence.write_bytes(b"fixture retained worker manifest")
        self.paths = {"disk.qcow2": [1, 2], "nvram.fd": [1, 3], "tpm-state": [1, 4], "work.qcow2": [1, 5]}
        self.backend.identity.return_value["retained_paths"] = self.paths
        self.intent = dict(
            nonce=self.nonce, card=369, released_card=366, owner="G04", child_sequence=7,
            retained_paths=self.paths, evidence_ref=self.evidence.name,
            evidence_sha256=hashlib.sha256(self.evidence.read_bytes()).hexdigest(),
            proof_sha256=self.put(self.proof, dict(manager_sha256="c" * 64, deployment={})),
            target=dict(slot="c04", uuid=broker.UUID, round=broker.ROUND,
                        child=broker.CHILD, base=broker.BASE, mdev=broker.MDEV))
        self.pins = self.approve()
        self.fence = self.directory / C04_TRANSFER
        self.retained = {}
        for name in ("ledger.jsonl", "child.qcow2", "nvram.fd", "tpm-state", "work.qcow2"):
            path = self.root / name
            path.write_bytes(name.encode())
            self.retained[path] = path.read_bytes()

    @staticmethod
    def put(path, data):
        payload = json.dumps(data).encode()
        path.write_bytes(payload)
        return hashlib.sha256(payload).hexdigest()

    def approve(self, **host_changes):
        return [
            self.put(self.directory / f"c04-transfer-{self.nonce}-{role}.json",
                     dict(role=role, intent=intent))
            for role, intent in (("custodian", self.intent),
                                 ("host-owner", dict(self.intent, **host_changes)))
        ]

    def transfer(self):
        return broker.transfer_c04(self.root, self.backend, self.nonce, self.pins)

    def test_exact_transfer_preserves_evidence_and_blocks_writers(self):
        receipt = self.transfer()
        self.assertEqual(json.loads(self.fence.read_text()), receipt)
        self.assertEqual(receipt["intent"], self.intent)
        self.assertEqual(receipt["disposition"], "custody-only")
        self.assertTrue(all(path.read_bytes() == before for path, before in self.retained.items()))
        self.backend.verify_off.assert_called_once_with()
        self.backend.identity.assert_called_once_with("shut off", retained=True)
        with self.assertRaisesRegex(AdmissionRefused, "existing custody"):
            self.transfer()
        with self.assertRaisesRegex(AdmissionRefused, "blocks manager CLI"):
            with manager_mutation(self.root, "child/release"):
                self.fail("manager admitted")
        with self.assertRaisesRegex(AdmissionRefused, "#369 custody"):
            broker.Broker(self.root, self.backend).execute(
                dict(attempt=self.nonce, epoch=1, sequence=1, operation="claim", args={}), "G04")
        self.assertEqual(json.loads(self.fence.read_text()), receipt)

    def test_differing_approvals_refused(self):
        self.pins = self.approve(evidence_sha256="f" * 64)
        with self.assertRaisesRegex(AdmissionRefused, "do not concur"):
            self.transfer()
        self.backend.bind.assert_not_called()
        self.assertFalse(self.fence.exists())

    def test_tampered_approval_or_deployment_refused(self):
        for path in (self.proof, self.directory / f"c04-transfer-{self.nonce}-host-owner.json"):
            with self.subTest(path=path):
                before = path.read_bytes()
                path.write_bytes(before + b"\n")
                with self.assertRaisesRegex(AdmissionRefused, "digest mismatch"):
                    self.transfer()
                path.write_bytes(before)
        self.backend.bind.assert_not_called()

    def test_busy_or_unresolved_refused(self):
        with common_lock(self.root), self.assertRaisesRegex(AdmissionRefused, "busy"):
            self.transfer()
        for name in (broker.LEASE, broker.FENCE, broker.PENDING, broker.IN_FLIGHT):
            with self.subTest(name=name):
                path = self.directory / name
                path.touch()
                with self.assertRaisesRegex(AdmissionRefused, "unresolved"):
                    self.transfer()
                path.unlink()
        self.backend.bind.assert_not_called()

    def test_unconfirmed_off_or_stale_ledger_refused(self):
        self.backend.verify_off.side_effect = AdmissionRefused("TPM inactivity unconfirmed")
        with self.assertRaisesRegex(AdmissionRefused, "inactivity"):
            self.transfer()
        self.backend.verify_off.side_effect = None
        self.backend.identity.return_value["child_sequence"] += 1
        with self.assertRaisesRegex(AdmissionRefused, "ledger sequence"):
            self.transfer()
        self.assertFalse(self.fence.exists())

    def test_interrupted_publication_retains_prepared_evidence_and_refuses_retry(self):
        with patch.object(broker.os, "link", side_effect=OSError("interrupted")):
            with self.assertRaisesRegex(OSError, "interrupted"):
                self.transfer()
        self.assertFalse(self.fence.exists())
        self.assertTrue((self.directory / broker.C04_TRANSFER_PREPARED).is_file())
        with self.assertRaisesRegex(AdmissionRefused, "unresolved"):
            self.transfer()
        self.assertFalse(self.fence.exists())
        with self.assertRaisesRegex(AdmissionRefused, "#369 custody"):
            broker.Broker(self.root, self.backend).execute(
                dict(attempt=self.nonce, epoch=1, sequence=1, operation="claim", args={}), "G04")


    def test_substituted_worker_manifest_refused_before_any_host_observation(self):
        self.evidence.write_bytes(b"substituted")
        with self.assertRaisesRegex(AdmissionRefused, "evidence digest mismatch"):
            self.transfer()
        self.assert_no_receipt()
        self.backend.bind.assert_not_called()

    def test_unprotected_manifest_alias_refused(self):
        other = self.directory / "duplicate"
        self.evidence.rename(other)
        self.evidence.symlink_to(other)
        with self.assertRaises(OSError):
            self.transfer()
        self.assert_no_receipt()

    def assert_no_receipt(self):
        for name in (C04_TRANSFER, broker.C04_TRANSFER_PREPARED):
            self.assertFalse((self.directory / name).exists())

    def real_observations(self, state="shut off", tpm="inactive"):
        backend = broker.LinuxBackend(self.root, 10**20)
        (self.root / "ledger.lock").touch()
        (self.root / "ledger.jsonl").write_text("")
        backend.rounds.ledger.append("created", "round", broker.ROUND, base=broker.BASE)
        slot = backend.rounds.slot_dir("c04")
        slot.mkdir(parents=True)
        self.files = {name: slot / name for name in self.paths}
        for name, path in self.files.items():
            if name == "tpm-state":
                path.mkdir()
            else:
                path.write_bytes(name.encode())
        child = backend.rounds.ledger.append("created", "child", broker.CHILD, base=broker.BASE,
                                             paths=[str(path) for path in self.files.values()])
        self.backend = backend
        self.intent["child_sequence"] = child["seq"]
        self.intent["retained_paths"] = {name: [path.stat().st_dev, path.stat().st_ino]
                                         for name, path in self.files.items()}
        self.pins = self.approve()
        from vgpu_rounds import domain_xml
        self.xml = ET.fromstring(domain_xml(
            backend.rounds.cfg, broker.DOMAIN, slot, broker.MDEV, "52:54:00:00:00:04", 5904,
            uuid=broker.UUID, work=slot / "work.qcow2", managed_partition=True))
        self.argv = []

        def observe(argv):
            self.argv.append(argv)
            output = {("virsh", "dumpxml"): ET.tostring(self.xml, encoding="unicode"),
                      ("virsh", "domstate"): state,
                      ("systemctl", "show"): "LoadState=loaded\nActiveState=" + tpm
                      + ("\nSubState=dead" if tpm == "inactive" else "\nSubState=running")}[tuple(argv[:2])]
            return subprocess.CompletedProcess(argv, 0, output, "")

        backend.run = observe
        backend.bind = Mock()

    def test_real_retained_sources_verified_from_inactive_xml(self):
        self.real_observations()
        receipt = self.transfer()
        self.assertEqual(receipt["verified_evidence_sha256"], self.intent["evidence_sha256"])
        self.assertEqual(receipt["identity"]["retained_paths"], self.intent["retained_paths"])
        self.assertIn(["virsh", "dumpxml", broker.UUID, "--inactive"], self.argv)

    def test_missing_ledger_recorded_overlay_refused(self):
        self.real_observations()
        self.files["disk.qcow2"].unlink()
        with self.assertRaisesRegex(AdmissionRefused, "path missing"):
            self.transfer()
        self.assert_no_receipt()

    def test_changed_ledger_path_list_refused(self):
        self.real_observations()
        child = self.backend.rounds.ledger.append(
            "created", "child", broker.CHILD, paths=[str(self.root / "other.qcow2")])
        self.intent["child_sequence"] = child["seq"]
        self.pins = self.approve()
        with self.assertRaisesRegex(AdmissionRefused, "ledger-recorded"):
            self.transfer()
        self.assert_no_receipt()

    def test_running_remains_blocked(self):
        self.real_observations(state="running")
        with self.assertRaisesRegex(AdmissionRefused, "state"):
            self.transfer()
        self.assert_no_receipt()

    def test_unrelated_disk_xml_refused_with_all_files_present(self):
        self.real_observations()
        self.xml.find("devices/disk/source").set("file", "/unrelated.qcow2")
        with self.assertRaisesRegex(AdmissionRefused, "disk sources differ"):
            self.transfer()
        self.assert_no_receipt()

    def test_unrelated_nvram_and_tpm_xml_refused(self):
        self.real_observations()
        nvram = self.xml.find("os/nvram")
        original = nvram.text
        nvram.text = "/unrelated.fd"
        with self.assertRaisesRegex(AdmissionRefused, "NVRAM source"):
            self.transfer()
        nvram.text = original
        arg = next(arg for arg in self.xml.iter() if "swtpm.sock" in arg.get("value", ""))
        arg.set("value", "socket,id=chrtpm,path=/run/unrelated/swtpm.sock")
        with self.assertRaisesRegex(AdmissionRefused, "TPM source"):
            self.transfer()
        self.assert_no_receipt()

    def test_same_path_replacement_or_symlink_refused(self):
        self.real_observations()
        path = self.files["work.qcow2"]
        old = path.with_suffix(".original")
        path.rename(old)
        path.write_bytes(old.read_bytes())
        with self.assertRaisesRegex(AdmissionRefused, "inode identity"):
            self.transfer()
        path.unlink()
        path.symlink_to(old)
        with self.assertRaisesRegex(AdmissionRefused, "aliased"):
            self.transfer()
        self.assert_no_receipt()


if __name__ == "__main__":
    unittest.main()
