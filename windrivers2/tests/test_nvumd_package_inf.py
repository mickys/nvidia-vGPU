"""Host test of the actual Make-selected INF before DriverVer stamping."""
from pathlib import Path
import subprocess
import tempfile
import tomllib
import unittest


ROOT = Path(__file__).resolve().parents[1]
FILES = set("nvopencl64.dll nvcuda64.dll nvcuvid64.dll "
            "nvencodeapi64.dll nvml.dll nvcubins.bin nvptxjitcompiler64.dll nvvm64.dll".split())


class PackageInf(unittest.TestCase):
    def test_profiles(self):
        profiles = tomllib.loads((ROOT / "profiles.toml").read_text())["profile"]
        stock = (ROOT / "src/kmd/osvgpu-wddm.inf").read_bytes()
        with tempfile.TemporaryDirectory() as work:
            folder = Path(work)
            fixture = folder / "fixture"
            fixture.mkdir()
            for name in FILES:
                (fixture / name).write_text(name)
            for profile in ("default", "nvumd-probe", "nvumd-discover", "nvumd-all", "d3d12-probe"):
                with self.subTest(profile=profile):
                    output = folder / profile
                    output.mkdir()
                    nvumd = profile in ("nvumd-probe", "nvumd-discover", "nvumd-all")
                    rule = output / "test.mk"
                    rule.write_text("read-inf: $(WDDM_INF_SOURCE)\n\t@cp $< $(BUILD)/checked.inf\n")
                    command = ["make", "--no-print-directory", "-f", "Makefile", "-f", str(rule),
                               f"BUILD={output}", f"OSVGPU_PACKAGE_PROFILE={profile}",
                               f"CUDA_FIXTURE_DIR={fixture}", f"OSVGPU_PACKAGE_DIR={output}/stage",
                               *(f"{k}={v}" for k, v in profiles[profile]["switches"].items()),
                               "read-inf"]
                    if nvumd:
                        command.append("stage-nvumd-files")
                    subprocess.run(command, cwd=ROOT, check=True)
                    data = (output / "checked.inf").read_bytes()
                    if not nvumd:
                        self.assertEqual(data, stock)
                        continue
                    sections = {}
                    for line in data.decode().splitlines():
                        if line.startswith("["):
                            current = sections.setdefault(line.strip("[]"), [])
                        elif line and not line.startswith(";"):
                            current.append(line)
                    for name in FILES:
                        self.assertEqual(sections["SourceDisksFiles"].count(name + "=1"), 1)
                        self.assertEqual(sections["OsVgpuUmd.Files"].count(name), 1)
                        self.assertEqual((output / "stage" / name).read_text(), name)
                    self.assertIn("OsVgpuUmd.Files=13", sections["DestinationDirs"])
                    self.assertIn("CopyFiles=OsVgpu.Files,OsVgpuUmd.Files", sections["OsVgpu_Install"])
                    self.assertIn("AddReg=OsVgpu.Software", sections["OsVgpu_Install"])
                    regs = sections["OsVgpu.Software"]
                    self.assertIn(r'HKR,,OpenCLDriverName,0x00000000,"%13%\nvopencl64.dll"', regs)
                    self.assertEqual([line for line in regs if "vulkan" in line.lower()],
                                     [r'HKR,,VulkanDriverName,%REG_MULTI_SZ%,"%13%\osvgpu-vulkan-x64.json"'])
                    self.assertNotIn("nv-vk64.json", data.decode())
                    self.assertNotIn("nvoglv64.dll", data.decode())


if __name__ == "__main__":
    unittest.main()
