import json
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from verify_wow64_run import verify


class VerifyWow64Run(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.hashes = ["a" * 64, "b" * 64]
        self.logs = {
            "d3d9-hal": (
                "Pinned=C:\\media\\osvgpu-wddm-umd32.dll Machine=I386 SHA256=" + self.hashes[0] + "\n"
                "DXGICandidate LUID=00000001:00000002\n"
                "LoadedIdentity=osvgpu-wddm-umd32.dll Result=PASS\n"
                r"D3D9SelectedOrdinal=0 Output=\\.\DISPLAY1 GetDeviceCaps(HAL)=0x00000000 DevCaps=0x00010000" "\n"
                "API=d3d9-hal Result=PASS CreateDevice(HAL, hardware VP)=0x00000000\n"),
            "d3d10-draw": (
                "Pinned=C:\\media\\osvgpu-wddm-umd32.dll Machine=I386 SHA256=" + self.hashes[0] + "\n"
                "Pinned=C:\\media\\osvgpu-shader-compil32.dll Machine=I386 SHA256=" + self.hashes[1] + "\n"
                "DXGICandidate LUID=00000001:00000002\n"
                "D3D10CreateDevice=0x00000000\n"
                "ShaderReadback Pixels=2048 Pitch=256 Bad=0 ValidPitch=1\n"
                "DrawReceipt=PASS BoundShaderCompiler=PASS\n"
                "API=d3d10-draw Result=PASS native shader draw and readback\n"),
        }
        self.manifest = self.root / "manifest.json"

    def run_case(self, changed=None):
        logs = dict(self.logs)
        if changed:
            api, old, new = changed
            logs[api] = logs[api].replace(old, new)
        for api, log in logs.items():
            (self.root / (api + ".log")).write_text(log)
        self.manifest.write_text(json.dumps({
            "luid": "00000001:00000002", "umd_sha256": self.hashes[0],
            "compiler_sha256": self.hashes[1],
            "runs": [{"api": api, "log": api + ".log", "exit_code": 0} for api in logs],
        }))
        return verify(self.manifest)

    def test_complete_receipts(self):
        self.assertIn("verified", self.run_case())

    def test_wrong_luid_rejected(self):
        with self.assertRaisesRegex(ValueError, "LUID absent"):
            self.run_case(("d3d9-hal", "00000001:00000002", "00000001:00000003"))

    def test_fallback_rejected_despite_pass(self):
        with self.assertRaisesRegex(ValueError, "fallback"):
            self.run_case(("d3d10-draw", "DrawReceipt=PASS", "Fallback=d3d10warp.dll\nDrawReceipt=PASS"))

    def test_missing_native_draw_rejected(self):
        with self.assertRaisesRegex(ValueError, "native draw"):
            self.run_case(("d3d10-draw", "DrawReceipt=PASS", "DrawReceipt=FAIL"))

    def test_wrong_pixels_rejected(self):
        with self.assertRaisesRegex(ValueError, "pixel readback"):
            self.run_case(("d3d10-draw", "Bad=0", "Bad=1"))

    def test_contradictory_receipts(self):
        for api, failure in (
            ("d3d9-hal", "LoadedIdentity=osvgpu-wddm-umd32.dll Result=FAIL"),
            ("d3d10-draw", "LoadedIdentity=osvgpu-wddm-umd32.dll Result=FAIL"),
            ("d3d10-draw", "DrawReceipt=FAIL BoundShaderCompiler=FAIL"),
            ("d3d10-draw", "ShaderReadback Pixels=2048 Pitch=256 Bad=2048 ValidPitch=1"),
            ("d3d10-draw", "D3D10CreateDevice=0x887a0004"),
        ):
            with self.subTest(api=api, failure=failure), self.assertRaises(ValueError):
                self.run_case((api, "API=", failure + "\nAPI="))

    def test_d3d9_caps_must_be_unique_and_complete(self):
        good = next(line for line in self.logs["d3d9-hal"].splitlines()
                    if line.startswith("D3D9SelectedOrdinal="))
        failed = good.replace("GetDeviceCaps(HAL)=0x00000000", "GetDeviceCaps(HAL)=0x8876086c")
        for replacement in (failed, good + "\n" + failed, failed + "\n" + good,
                            good + "\n" + good, "GetDeviceCaps(HAL)=0x00000000"):
            with self.subTest(replacement=replacement), self.assertRaisesRegex(ValueError, "HAL caps"):
                self.run_case(("d3d9-hal", good, replacement))

    def test_conflicting_d3d9_device_creation(self):
        with self.assertRaisesRegex(ValueError, "HAL creation"):
            self.run_case(("d3d9-hal", "API=", "CreateDevice(HAL, hardware VP)=0x8876086c\nAPI="))


if __name__ == "__main__":
    unittest.main()
