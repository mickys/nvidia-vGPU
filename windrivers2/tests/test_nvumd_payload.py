"""Lint the installed INF and the media it describes across profile changes."""
import configparser
import json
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
nvoglv32.dll nvoglv64.dll nv-vk64.json vulkan-1-x64.dll nvldumdx.dll nvd3dumx.dll
nvwgf2umx.dll nvdlistx.dll nvdxdlkernels.dll nvrtum64.dll
""".split()


D3D_WOW = "nvldumd.dll nvd3dum.dll nvwgf2um.dll nvdlist.dll nvapi.dll".split()


class Payload(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        root = Path(scratch.name)
        self.inputs = root / "vendor kit"
        self.inputs.mkdir()
        for name in FIXTURE + D3D_WOW:
            (self.inputs / name).write_bytes(name.encode())
        self.pkg = root / "package"
        self.catalog = root / "members"

    def stage(self, profile, variant="full", inputs=None, check=True):
        return subprocess.run(["python3", "-I", str(SCRIPT), profile, str(inputs or self.inputs),
                               variant, str(BASE), str(self.pkg), str(self.catalog)],
                              text=True, capture_output=True, check=check)

    def test_destinations_and_catalog(self):
        for profile, variant, cuda in (("nvumd-discover", "loader", "nvcuda_loader64.dll"),
                                       ("nvumd-probe", "full", "nvcuda64.dll"),
                                       ("nvumd-all", "full", "nvcuda64.dll")):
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
                        source = (ROOT / "src/um" if section == "NvUmd.Vulkan.Store" else self.inputs)
                        self.assertEqual((self.pkg / names[-1]).read_bytes(),
                                         (source / names[-1]).read_bytes())
                self.assertEqual(members, set(self.catalog.read_text().split()))
                expected = set(FIXTURE)
                d3d = profile == "nvumd-discover"
                regs = (self.pkg / "osvgpu-wddm.inf").read_text().splitlines()
                if d3d:
                    expected.update(D3D_WOW)
                    for name in D3D_WOW + ["nvldumdx.dll", "nvd3dumx.dll", "nvwgf2umx.dll"]:
                        self.assertEqual(installed["13", name], name)
                    for key, name in (("UserModeDriverName", "nvldumdx.dll"),
                                      ("UserModeDriverNameWow", "nvldumd.dll")):
                        self.assertIn(f"HKR,,{key},%REG_MULTI_SZ%," +
                                      ",".join([rf'"%13%\{name}"'] * 4), regs)
                    self.assertIn("HKR,,InstalledDisplayDrivers,%REG_MULTI_SZ%,"
                                  "nvldumdx,nvd3dumx,nvwgf2umx,nvldumd,nvd3dum,nvwgf2um", regs)
                    self.assertNotIn("DelReg=OsVgpu.ObsoleteSoftware", regs)
                else:
                    self.assertIn("DelReg=OsVgpu.ObsoleteSoftware", regs)
                    self.assertFalse(any(l.startswith("HKR,,UserModeDriverNameWow,") for l in regs))
                if variant == "full":
                    expected.remove("nvcuda_loader64.dll")
                discover = profile == "nvumd-discover"
                if not discover:
                    expected.remove("nvoglv32.dll")
                if discover:
                    for suffix, arch, directory, dll in (
                            ("", "x64", "11", "nvoglv64.dll"),
                            ("Wow", "x86", "16425", "nvoglv32.dll")):
                        name = f"nvumd-vulkan-{arch}.json"
                        expected.add(name)
                        self.assertEqual(installed["13", name], name)
                        self.assertEqual(installed[directory, dll], dll)
                        self.assertEqual(json.loads((self.pkg / name).read_text())["ICD"]["library_path"], dll)
                        self.assertIn(rf'HKR,,VulkanDriverName{suffix},%REG_MULTI_SZ%,"%13%\{name}"',
                                      inf["OsVgpu.Software"])
                    self.assertFalse(any("osvgpu-vulkan-x64.json" in line for line in inf["OsVgpu.Software"]))
                else:
                    self.assertIn(r'HKR,,VulkanDriverName,%REG_MULTI_SZ%,"%13%\osvgpu-vulkan-x64.json"',
                                  inf["OsVgpu.Software"])
                    self.assertFalse(any(line.startswith("HKR,,VulkanDriverNameWow,") for line in regs))
                self.assertEqual(members, expected)
                self.assertEqual("NvUmd.OpenGL" in inf["OsVgpu_Install"]["AddReg"].split(","), discover)
                if discover:
                    self.assertEqual(installed["13", "nvoglv64.dll"], "nvoglv64.dll")
                    self.assertEqual(installed["13", "nvoglv32.dll"], "nvoglv32.dll")
                    self.assertEqual(set(inf["NvUmd.OpenGL"]), {
                        r'HKR,,OpenGLDriverName,0x00000000,"%13%\nvoglv64.dll"',
                        r'HKR,,OpenGLDriverNameWow,0x00000000,"%13%\nvoglv32.dll"',
                        "HKR,,OpenGLVersion,0x00010001,1", "HKR,,OpenGLVersionWow,0x00010001,1",
                        "HKR,,OpenGLFlags,0x00010001,1", "HKR,,OpenGLFlagsWow,0x00010001,1"})
                else:
                    self.assertNotIn("NvUmd.OpenGL", inf)
                    self.assertNotIn(("13", "nvoglv64.dll"), installed)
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
        self.stage("nvumd-discover", "loader")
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
