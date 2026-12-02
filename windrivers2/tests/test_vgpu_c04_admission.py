"""One-use custody receipt replay with protected files and simulated observations."""
import hashlib
import json
import os
import time
import unittest
from unittest.mock import patch

import test_vgpu_c04_transfer as transfer
from vgpu_admission_lock import AdmissionRefused, common_lock, manager_mutation

broker = transfer.broker


class AdmissionTest(unittest.TestCase):
    def setUp(self):
        custody = transfer.TransferTest()
        self.addCleanup(custody.doCleanups)
        custody.setUp()
        self.custody = custody
        self.backend = custody.backend
        self.backend.capacity.return_value = {"quota": 1600000}
        self.backend.fence.return_value = {"boot": "c" * 32, "cursor": "s=a"}
        self.receipt = custody.transfer()
        self.attempt = "d" * 32
        self.prepared = custody.directory / broker.C04_ADMISSION_PREPARED
        self.committed = custody.directory / broker.C04_ADMISSION
        self.profile = custody.directory / f"c04-369-{self.attempt}-profile.json"
        self.approve()

    def approve(self, **changes):
        custody = self.custody
        self.approval = dict(
            card=369, owner="G04", transfer_nonce=custody.nonce, attempt=self.attempt, epoch=1,
            receipt_sha256=hashlib.sha256(custody.fence.read_bytes()).hexdigest(),
            profile_sha256=custody.put(self.profile, {"fixture": "approved profile"}),
            expires_unix_ns=time.time_ns() + 60_000_000_000,
        )
        self.approval.update(changes)
        self.pin = custody.put(custody.directory / f"c04-369-{self.attempt}-admission.json", self.approval)

    def consume(self, *, attempt=None, nonce=None):
        return broker.consume_c04_admission(
            self.custody.root, self.backend, nonce or self.custody.nonce, attempt or self.attempt, self.pin)

    def assert_unconsumed(self):
        self.assertFalse(self.prepared.exists())
        self.assertFalse(self.committed.exists())

    def test_consumes_once_preserving_evidence_and_refuses_new_attempt(self):
        protected = {path: path.read_bytes() for path in (
            self.custody.fence, self.custody.evidence, *self.custody.retained)}
        result = self.consume()
        self.assertEqual(result["disposition"], "reserved-no-dispatch")
        self.assertEqual(result["identity"], self.receipt["identity"])
        self.assertEqual(result["receipt_sha256"], self.approval["receipt_sha256"])
        self.assertEqual(result, json.loads(self.committed.read_text()))
        self.assertTrue(os.path.samefile(self.prepared, self.committed))
        self.backend.capacity.assert_called_once_with(running=False)
        self.backend.fence.assert_called_once_with()
        self.assertTrue(all(path.read_bytes() == data for path, data in protected.items()))
        with self.assertRaisesRegex(AdmissionRefused, "already consumed"):
            self.consume()
        self.attempt = "e" * 32
        self.profile = self.custody.directory / f"c04-369-{self.attempt}-profile.json"
        self.approve()
        with self.assertRaisesRegex(AdmissionRefused, "already consumed"):
            self.consume()

    def test_prepared_only_and_copied_receipt_refused(self):
        committed = self.custody.fence
        original = committed.read_bytes()
        committed.unlink()
        with self.assertRaises(FileNotFoundError):
            self.consume()
        committed.write_bytes(original)
        with self.assertRaisesRegex(AdmissionRefused, "not the same inode"):
            self.consume()
        self.assert_unconsumed()

    def test_receipt_profile_evidence_and_deployment_changes_refused(self):
        for path in (self.custody.fence, self.profile, self.custody.evidence, self.custody.proof):
            with self.subTest(path=path):
                data = path.read_bytes()
                path.write_bytes(data + b"\n")
                with self.assertRaisesRegex(AdmissionRefused, "digest mismatch"):
                    self.consume()
                path.write_bytes(data)
        self.assert_unconsumed()

    def test_wrong_nonce_epoch_operator_and_approval_pin_refused(self):
        with self.assertRaisesRegex(AdmissionRefused, "exact attempt"):
            self.consume(nonce="0" * 32)
        for changes in ({"epoch": 2}, {"owner": "G02"}, {"attempt": "0" * 32}, {"card": 379}):
            self.approve(**changes)
            with self.assertRaisesRegex(AdmissionRefused, "exact attempt"):
                self.consume()
        self.approve()
        self.pin = "0" * 64
        with self.assertRaisesRegex(AdmissionRefused, "digest mismatch"):
            self.consume()
        self.assert_unconsumed()

    def test_expired_before_or_during_checks_refused(self):
        self.approve(expires_unix_ns=time.time_ns() - 1)
        with self.assertRaisesRegex(AdmissionRefused, "expired"):
            self.consume()
        self.approve()
        with patch.object(broker.time, "time_ns", side_effect=[0, self.approval["expires_unix_ns"]]):
            with self.assertRaisesRegex(AdmissionRefused, "expired during"):
                self.consume()
        self.assert_unconsumed()

    def test_contended_lock_and_uncertain_writer_refused(self):
        with common_lock(self.custody.root), self.assertRaisesRegex(AdmissionRefused, "busy"):
            self.consume()
        for name in (broker.LEASE, broker.FENCE, broker.PENDING, broker.IN_FLIGHT):
            with self.subTest(name=name):
                marker = self.custody.directory / name
                marker.touch()
                with self.assertRaisesRegex(AdmissionRefused, "unresolved"):
                    self.consume()
                marker.unlink()
        self.assert_unconsumed()

    def test_retained_identity_and_capacity_failure_refused(self):
        self.backend.identity.return_value = dict(self.receipt["identity"], child_sequence=999)
        with self.assertRaisesRegex(AdmissionRefused, "ledger sequence"):
            self.consume()
        self.backend.identity.return_value = self.receipt["identity"]
        self.backend.capacity.side_effect = AdmissionRefused("insufficient capacity")
        with self.assertRaisesRegex(AdmissionRefused, "insufficient capacity"):
            self.consume()
        self.assert_unconsumed()

    def test_link_failure_blocks_retry_and_competing_writers(self):
        with patch.object(broker.os, "link", side_effect=OSError("injected link failure")):
            with self.assertRaisesRegex(OSError, "injected link"):
                self.consume()
        self.assertTrue(self.prepared.exists())
        self.assertFalse(self.committed.exists())
        with self.assertRaisesRegex(AdmissionRefused, "already consumed"):
            self.consume()
        # The consumer fence independently blocks other paths.
        self.custody.fence.unlink()
        (self.custody.directory / broker.C04_TRANSFER_PREPARED).unlink()
        with self.assertRaisesRegex(AdmissionRefused, "blocks manager CLI"):
            with manager_mutation(self.custody.root, "child/start"):
                self.fail("manager admitted")
        with self.assertRaisesRegex(AdmissionRefused, "blocks the #379 broker"):
            broker.Broker(self.custody.root, self.backend).execute(
                dict(attempt=self.attempt, epoch=1, sequence=1, operation="claim", args={}), "G04")

    def test_commit_fsync_failure_blocks_retry(self):
        sync = broker.sync

        def fail_commit(path):
            if self.committed.exists():
                raise OSError("injected commit fsync failure")
            sync(path)

        with patch.object(broker, "sync", side_effect=fail_commit):
            with self.assertRaisesRegex(OSError, "commit fsync"):
                self.consume()
        self.assertTrue(os.path.samefile(self.prepared, self.committed))
        with self.assertRaisesRegex(AdmissionRefused, "already consumed"):
            self.consume()


if __name__ == "__main__":
    unittest.main()
