#!/usr/bin/env python3
"""Verify matched WDDM staging and transfer without a guest."""
import hashlib
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from check_wddm_media import check_media
import w11_guest


class DeliveryTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.inf = self.root / "osvgpu-wddm.inf"
        self.manifest = self.root / "SHA256SUMS"

    def media(self, nested=True, manifest=True):
        self.inf.write_text(
            "[Version]\nCatalogFile=osvgpu-wddm.cat\n[SourceDisksFiles]\n"
            "osvgpu-wddm.sys=1\n" + ("umd32.dll=1,wow64\n" if nested else ""),
            encoding="ascii",
        )
        for name in ("osvgpu-wddm.cat", "osvgpu-wddm.sys", "osvgpu-install-wddm.exe"):
            (self.root / name).write_bytes(name.encode())
        if nested:
            (self.root / "wow64").mkdir()
            (self.root / "wow64/umd32.dll").write_bytes(b"x86")
        if manifest:
            self.write_manifest()

    def write_manifest(self):
        self.manifest.write_text("".join(
            f"{hashlib.sha256(path.read_bytes()).hexdigest()}  "
            f"{path.relative_to(self.root).as_posix()}\n"
            for path in sorted(self.root.rglob("*")) if path.is_file() and path != self.manifest
        ), encoding="ascii")

    def test_trial_rejects_unsafe_paths_before_prerequisites(self):
        fixture = self.root / "prerequisite.mk"
        staging = self.root / "staging-started"
        fixture.write_text(f"wddm-trial-package: trial-preflight-probe\n"
                           f"trial-preflight-probe:\n\ttouch {staging}\n")
        for variable, path in (
            ("OSVGPU_PACKAGE_DIR", self.root / "trial media" / "osvgpu-wddm"),
            ("BUILD", self.root / "trial build"),
            ("OSVGPU_PACKAGE_DIR", self.root / 'trial"media' / "osvgpu-wddm"),
        ):
            with self.subTest(variable=variable, path=path):
                settings = {
                    "BUILD": self.root / "build",
                    "OSVGPU_PACKAGE_DIR": self.root / "media" / "osvgpu-wddm",
                }
                settings[variable] = path
                result = subprocess.run(
                    ["make", "-f", str(fixture), "-f", "Makefile",
                     "wddm-trial-package",
                     *(f"{key}={value}" for key, value in settings.items())],
                    cwd=Path(__file__).resolve().parents[1], text=True, capture_output=True,
                )
                self.assertNotEqual(result.returncode, 0)
                self.assertIn(f"{variable} must be a nonempty path", result.stderr)
                self.assertEqual(result.stdout, "")
                self.assertEqual(set(self.root.iterdir()), {fixture})

    def test_trial_receipt_uses_selected_package(self):
        package = self.root / "osvgpu-wddm"
        package.mkdir()
        stale = self.root / "wddm"
        stale.mkdir()
        (package / "osvgpu-wddm.inf").write_text("DriverVer=11/27/2026,2026.11.27.9032\n")
        (package / "osvgpu-wddm.sys").write_bytes(b"matched SYS")
        (package / "osvgpu-wddm.cat").write_bytes(b"catalog")
        (stale / "osvgpu-wddm.inf").write_text("DriverVer=11/27/2026,2026.11.27.9031\n")
        (stale / "osvgpu-wddm.sys").write_bytes(b"mismatched .357 SYS")

        selector = self.root / "build" / "select.exe"
        selector.parent.mkdir()
        selector.write_bytes(b"selector")
        # Replay the receipt recipe with a fixture for the signed package.
        subprocess.run(
            ["make", "-o", "wddm-package", "-o", str(selector),
             "wddm-trial-package", f"BUILD={selector.parent}",
             f"OSVGPU_PACKAGE_DIR={package}"],
            cwd=Path(__file__).resolve().parents[1], check=True, capture_output=True,
        )

        receipt = self.root / "DRIVER-VER"
        self.assertEqual(receipt.read_text(), "11/27/2026,2026.11.27.9032\n")
        expected_paths = [receipt, self.root / "select.exe", *sorted(package.iterdir())]
        self.assertEqual(self.manifest.read_text(), "".join(
            f"{hashlib.sha256(path.read_bytes()).hexdigest()}  {path.relative_to(self.root)}\n"
            for path in expected_paths
        ))

    @patch.object(w11_guest, "push_file", return_value=1)
    @patch.object(w11_guest, "guest_exec", return_value=(0, "", ""))
    def test_nested_paths_and_received_hashes(self, guest, push):
        self.media()
        self.assertEqual(check_media(self.inf), 4)
        w11_guest.cmd_push("test", self.root)
        remote = w11_guest.REMOTE_DIR + r"\wow64"
        push.assert_any_call("test", self.root / "wow64/umd32.dll", remote + r"\umd32.dll")
        self.assertIn(remote, guest.call_args_list[0].args[2][-1])
        script = guest.call_args_list[1].args[2][-1]
        self.assertIn("wow64/umd32.dll", script)
        self.assertIn(hashlib.sha256(b"x86").hexdigest(), script)
        self.assertIn("Get-FileHash", script)

    @patch.object(w11_guest, "push_file", return_value=1)
    @patch.object(w11_guest, "guest_exec", return_value=(0, "", ""))
    def test_flat_media_without_manifest(self, guest, push):
        self.media(nested=False, manifest=False)
        w11_guest.cmd_push("test", self.root)
        self.assertEqual(push.call_count, 4)
        self.assertEqual(guest.call_count, 1)

    @patch.object(w11_guest, "guest_exec", return_value=(1, "", "hash mismatch"))
    def test_received_hash_failure_prevents_install(self, guest):
        self.media()
        with self.assertRaisesRegex(RuntimeError, "staging verification failed"):
            w11_guest.cmd_install("test", self.root)
        self.assertEqual(guest.call_count, 1)

    def test_install_checks_hashes_first(self):
        self.media()
        with patch.object(w11_guest, "guest_exec", return_value=(0, "", "")) as guest:
            self.assertEqual(w11_guest.cmd_install("test", self.root), 0)
        self.assertIn("Get-FileHash", guest.call_args_list[0].args[2][-1])
        self.assertTrue(guest.call_args_list[1].args[1].endswith("osvgpu-install-wddm.exe"))

    def assert_rejected(self, message):
        with patch.object(w11_guest, "guest_exec") as guest:
            with self.assertRaisesRegex(RuntimeError, message):
                w11_guest.cmd_push("test", self.root)
            guest.assert_not_called()

    def test_matched_markers_require_inf_before_transfer(self):
        for nested, manifest in ((True, True), (True, False), (False, True)):
            with self.subTest(nested=nested, manifest=manifest), tempfile.TemporaryDirectory() as case:
                self.root = Path(case)
                self.inf = self.root / "osvgpu-wddm.inf"
                self.manifest = self.root / "SHA256SUMS"
                self.media(nested=nested, manifest=manifest)
                self.inf.unlink()
                self.assert_rejected("matched media requires a regular osvgpu-wddm.inf")

    def test_nested_requires_manifest(self):
        self.media(manifest=False)
        self.assert_rejected("expected a regular SHA256SUMS")

    def test_nested_hash_mismatch(self):
        self.media()
        (self.root / "wow64/umd32.dll").write_bytes(b"corrupt")
        self.assert_rejected("SHA-256 mismatch: wow64/umd32.dll")

    def test_flattened_nested_file(self):
        self.media()
        (self.root / "wow64/umd32.dll").rename(self.root / "umd32.dll")
        self.assert_rejected("media layout mismatch")

    def test_unexpected_nested_file_even_when_listed(self):
        self.media()
        (self.root / "wow64/extra.dll").touch()
        self.write_manifest()
        self.assert_rejected("unexpected=.*wow64/extra.dll")

    def test_unlisted_top_level_file(self):
        self.media()
        (self.root / "extra.dll").touch()
        self.assert_rejected("unexpected=.*extra.dll")

    def test_disk_case_collision(self):
        self.media()
        (self.root / "wow64/UMD32.DLL").touch()
        self.assert_rejected("case-insensitive media collision")

    def test_manifest_case_collision(self):
        self.media()
        with self.manifest.open("a") as stream:
            stream.write(f"{'0' * 64}  wow64/UMD32.DLL\n")
        self.assert_rejected("case-insensitive media collision")

    def test_path_aliases_and_traversal(self):
        self.media()
        valid = self.manifest.read_text()
        for name in ("../bad", "wow64/../bad", "/bad", r"wow64\bad", "bad:ads", "bad."):
            with self.subTest(name=name):
                self.manifest.write_text(valid + f"{'0' * 64}  {name}\n")
                self.assert_rejected("invalid media")

    def test_symlink_payload(self):
        self.media()
        path = self.root / "wow64/umd32.dll"
        path.unlink()
        path.symlink_to("../osvgpu-wddm.sys")
        self.assert_rejected("expected a regular media file")


class VulkanTrialRecord(unittest.TestCase):
    def test_trial_recipe_copies_and_checksums_record(self):
        makefile = (Path(__file__).resolve().parents[1] / 'Makefile').read_text()
        recipe = makefile.split('wddm-trial-package:', 1)[1].split('$(BUILD)/select.exe:', 1)[0]
        target = makefile.split('wddm-trial-package:', 1)[1].split('\n', 1)[0]
        self.assertIn('$(BUILD)/vulkan-icd-argv.record', target)
        self.assertIn('VULKAN-ICD-ARGV', recipe)
        self.assertIn('sha256sum DRIVER-VER select.exe "$$package"/*', recipe)


if __name__ == "__main__":
    unittest.main()
