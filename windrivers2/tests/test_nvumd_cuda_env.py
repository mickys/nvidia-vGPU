"""Check the profile-specific installation recipe and its two SetupAPI registry operations."""
from pathlib import Path
import configparser
import subprocess
import unittest

ROOT = Path(__file__).resolve().parents[1]
INF = ROOT / "src/um/nvumd-cuda-env.inf"

class CudaEnvironment(unittest.TestCase):
    def test_setup_sections(self):
        sections = configparser.ConfigParser(delimiters=("=",), allow_no_value=True, interpolation=None)
        sections.optionxform = str
        sections.read(INF)
        key = r'HKLM,"SYSTEM\CurrentControlSet\Control\Session Manager\Environment",CUDA_DEVICE_MAX_CONNECTIONS'
        self.assertEqual(list(sections[sections["SetConnections"]["AddReg"]]), [key + ',0x00000000,"1"'])
        self.assertEqual(list(sections[sections["RemoveConnections"]["DelReg"]]), [key])
        self.assertNotIn("CUDA_DEVICE_MAX_CONNECTIONS", (ROOT/"src/kmd/osvgpu-wddm.inf").read_text())

    def test_package_selection(self):
        for profile in ("default", "nvumd-probe", "nvumd-discover", "nvumd-all", "d3d12-probe"):
            with self.subTest(profile=profile):
                plan = subprocess.check_output(["make", "--no-print-directory", "-n", "BUILD=build", "stage-wddm-installer",
                    f"OSVGPU_PACKAGE_PROFILE={profile}"], cwd=ROOT, text=True)
                enabled = profile in ("nvumd-probe", "nvumd-discover", "nvumd-all")
                self.assertEqual("cp src/um/nvumd-cuda-env.inf " in plan, enabled)
                self.assertEqual("cp build/nvumd-install-wddm.exe " in plan, enabled)
                self.assertEqual("cp build/osvgpu-install-wddm.exe " in plan, not enabled)

if __name__ == "__main__":
    unittest.main()
