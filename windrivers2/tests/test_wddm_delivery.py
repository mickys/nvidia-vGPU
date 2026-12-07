#!/usr/bin/env python3
"""Verify matched WDDM trial packaging without a guest."""
import hashlib
from pathlib import Path
import subprocess
import tempfile
import unittest


class DeliveryTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.manifest = self.root / "SHA256SUMS"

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
