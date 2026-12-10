"""Lint the installed INF and the media it describes across profile changes."""
import configparser
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SCRIPT = ROOT / "tools/stage_nvumd.py"
BASE = ROOT / "src/kmd/osvgpu-wddm.inf"
FIXTURE = """
nvcubins.bin nvcuda64.dll nvcuda_loader64.dll nvcuvid64.dll nvEncodeAPI64.dll
nvopencl64.dll nvopencl32.dll nvvm64.dll nvvm32.dll nvptxjitcompiler64.dll
nvptxjitcompiler32.dll nvcuda32.dll nvml.dll nvidia-smi.exe nvapi64.dll
nvoglv64.dll nv-vk64.json vulkan-1-x64.dll nvldumdx.dll nvd3dumx.dll
nvwgf2umx.dll nvdlistx.dll nvdxdlkernels.dll nvrtum64.dll
""".split()


class Payload(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        root = Path(scratch.name)
        self.inputs = root / "vendor kit"
        self.inputs.mkdir()
        for name in FIXTURE:
            (self.inputs / name).write_bytes(name.encode())
        self.pkg = root / "package"
        self.catalog = root / "members"

    def stage(self, profile, variant="full", inputs=None, check=True):
        return subprocess.run(["python3", "-I", str(SCRIPT), profile, str(inputs or self.inputs),
                               variant, str(BASE), str(self.pkg), str(self.catalog)],
                              text=True, capture_output=True, check=check)

    def test_destinations_and_catalog(self):
        for profile, variant, cuda in (("nvumd-discover", "loader", "nvcuda_loader64.dll"),
                                       ("nvumd-probe", "full", "nvcuda64.dll")):
            with self.subTest(profile=profile):
                self.stage(profile, variant)
                inf = configparser.ConfigParser(interpolation=None, allow_no_value=True, delimiters=("=",))
                inf.optionxform = str
                inf.read(self.pkg / "osvgpu-wddm.inf")
                installed = {}
                members = set()
                for section in inf["OsVgpu_Install"]["CopyFiles"].split(","):
                    if not section.startswith("NvUmd."):
                        continue
                    dest = inf["DestinationDirs"][section]
                    for row in inf[section]:
                        names = row.split(",")
                        key = (dest, names[0])
                        self.assertNotIn(key, installed)
                        installed[key] = names[-1]
                        members.add(names[-1])
                        self.assertEqual(inf["SourceDisksFiles"][names[-1]], "1")
                        self.assertEqual((self.pkg / names[-1]).read_bytes(), names[-1].encode())
                self.assertEqual(members, set(self.catalog.read_text().split()))
                expected = set(FIXTURE)
                if variant == "full":
                    expected.remove("nvcuda_loader64.dll")
                self.assertEqual(members, expected)
                self.assertEqual({p.name for p in self.pkg.iterdir()}, expected | {"osvgpu-wddm.inf"})
                for dest, name, src in (("13", "nvcubins.bin", "nvcubins.bin"),
                                        ("13", "nvcuda64.dll", "nvcuda64.dll"),
                                        ("11", "nvcuda.dll", cuda), ("11", "nvcuvid.dll", "nvcuvid64.dll"),
                                        ("24,spike", "vulkan-1.dll", "vulkan-1-x64.dll"),
                                        ("24,spike", "nvEncodeAPI64.dll", "nvEncodeAPI64.dll"),
                                        ("11", "nvopencl64.dll", "nvopencl64.dll"),
                                        ("16425", "nvopencl32.dll", "nvopencl32.dll")):
                    self.assertEqual(installed[dest, name], src)
                self.assertIn("NvUmd.OpenCL", inf["OsVgpu_Install"]["AddReg"].split(","))
                self.assertEqual(set(inf["NvUmd.OpenCL"]), {
                    r'HKLM,"SOFTWARE\Khronos\OpenCL\Vendors","%11%\nvopencl64.dll",0x00011001,0',
                    r'HKLM,"SOFTWARE\Khronos\OpenCL\Vendors","%10%\SysWOW64\nvopencl32.dll",0x00014001,0'})

    def test_reuse_skip_and_partial_input(self):
        self.stage("nvumd-probe", "loader")
        for profile, directory in (("default", self.inputs), ("nvumd-discover", self.inputs / "absent")):
            result = self.stage(profile, inputs=directory)
            if profile == "nvumd-discover":
                self.assertIn("Skipping NVIDIA payload", result.stdout)
            self.assertEqual(self.catalog.read_text().split(), [])
            self.assertEqual(list(self.pkg.iterdir()), [self.pkg / "osvgpu-wddm.inf"])
            self.assertEqual((self.pkg / "osvgpu-wddm.inf").read_bytes(), BASE.read_bytes())
        (self.inputs / "nvopencl32.dll").unlink()
        result = self.stage("nvumd-discover", check=False)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("missing nvopencl32.dll", result.stderr)


if __name__ == "__main__":
    unittest.main()
