"""Generate the optional nvumd install sections, staged media and catalog member list."""
from pathlib import Path
import configparser
import shutil
import sys

# These names and aliases match the lane's support-files manifest. Probes that
# load an absolute path still need the copies in the system drive's spike folder.
PROBE_FILES = """
nvcuda64.dll nvcubins.bin nvptxjitcompiler64.dll nvvm64.dll nvopencl64.dll
nvEncodeAPI64.dll nvml.dll nvidia-smi.exe nvapi64.dll nvoglv64.dll nv-vk64.json
nvldumdx.dll nvd3dumx.dll nvwgf2umx.dll nvdlistx.dll nvdxdlkernels.dll nvrtum64.dll
vulkan-1.dll,vulkan-1-x64.dll
""".split()
STORE_FILES = "nvcuda64.dll nvcubins.bin nvopencl64.dll nvvm64.dll nvptxjitcompiler64.dll".split()
SYSTEM_FILES = "nvcuvid.dll,nvcuvid64.dll nvEncodeAPI64.dll nvopencl64.dll nvptxjitcompiler64.dll nvvm64.dll".split()
WOW_FILES = "nvopencl32.dll nvvm32.dll nvptxjitcompiler32.dll nvcuda.dll,nvcuda32.dll".split()


# WDDM loads the registered architecture-specific entry DLL for each DDI.
# Keep the D3D payload together in the package's Driver Store directory.
D3D_NATIVE = "nvldumdx.dll nvd3dumx.dll nvwgf2umx.dll nvdlistx.dll nvdxdlkernels.dll nvrtum64.dll nvapi64.dll".split()
D3D_WOW = "nvldumd.dll nvd3dum.dll nvwgf2um.dll nvdlist.dll nvapi.dll".split()


VULKAN_MANIFESTS = ("nvumd-vulkan-x64.json", "nvumd-vulkan-x86.json")


def copy_sections(cuda, discover=False):
    sections = {
        "NvUmd.Store": ("13", [*STORE_FILES, *(D3D_NATIVE + D3D_WOW if discover else [])]),
        "NvUmd.Probes": ("24,spike", PROBE_FILES),
        "NvUmd.System": ("11", [*SYSTEM_FILES, "nvcuda.dll," + cuda]),
        "NvUmd.Wow": ("16425", WOW_FILES),
    }
    if discover:
        sections["NvUmd.OpenGL.Store"] = ("13", ["nvoglv64.dll", "nvoglv32.dll"])
        sections["NvUmd.Vulkan.Store"] = ("13", VULKAN_MANIFESTS)
        # Bare library names in the manifests use the Windows DLL search path.
        sections["NvUmd.Vulkan.System"] = ("11", ["nvoglv64.dll"])
        sections["NvUmd.Vulkan.Wow"] = ("16425", ["nvoglv32.dll"])
    return sections


def sources(sections):
    return sorted({row.split(",")[-1] for _, rows in sections.values() for row in rows})


def register_d3d(base):
    def names(loader):
        return ",".join([rf'"%13%\{loader}"'] * 4)

    entries = {
        "InstalledDisplayDrivers": ",".join(Path(f).stem for f in (*D3D_NATIVE[:3], *D3D_WOW[:3])),
        "UserModeDriverName": names(D3D_NATIVE[0]),
    }
    for key, value in entries.items():
        anchor = f"HKR,,{key},%REG_MULTI_SZ%,"
        lines = [line for line in base.splitlines() if line.startswith(anchor)]
        if len(lines) != 1:
            raise ValueError(f"expected exactly one INF entry: {key}")
        replacement = anchor + value
        if key == "UserModeDriverName":
            replacement += "\nHKR,,UserModeDriverNameWow,%REG_MULTI_SZ%," + names(D3D_WOW[0])
        base = base.replace(lines[0], replacement, 1)
    # This profile supplies WOW64 UMDs. Remove the stock cleanup section and
    # its only reference so SetupAPI keeps the architecture-specific value.
    obsolete = (
        "DelReg=OsVgpu.ObsoleteSoftware\n",
        "; This package provides an amd64 UMD only. Do not retain the previous\n"
        "; NVIDIA package's incompatible 32-bit registrations on the same device.\n"
        "[OsVgpu.ObsoleteSoftware]\nHKR,,UserModeDriverNameWoW\nHKR,,VulkanDriverNameWow\n\n",
    )
    for block in obsolete:
        if base.count(block) != 1:
            raise ValueError("expected exactly one obsolete software block")
        base = base.replace(block, "", 1)
    return base


def render(base, sections, files):
    additions = {
        "[DestinationDirs]": "\n".join(f"{key}={dest}" for key, (dest, _) in sections.items()),
        "[SourceDisksFiles]": "\n".join(f"{name}=1" for name in files),
    }
    replacements = {
        "CopyFiles=OsVgpu.Files,OsVgpuUmd.Files": "," + ",".join(sections),
        "AddReg=OsVgpu.Software": ",NvUmd.OpenCL",
    }
    for line, addition in {**additions, **replacements}.items():
        anchor = line + "\n"
        if base.count(anchor) != 1:
            raise ValueError(f"expected exactly one INF anchor: {line}")
        separator = "\n" if line in additions else ""
        base = base.replace(anchor, line + separator + addition + "\n")
    for key, (_, rows) in sections.items():
        base += f"\n[{key}]\n" + "\n".join(rows) + "\n"
    # FLG_ADDREG_TYPE_DWORD combined with the explicit 64- or 32-bit view.
    return base + r'''
[NvUmd.OpenCL]
HKLM,"SOFTWARE\Khronos\OpenCL\Vendors","%11%\nvopencl64.dll",0x00011001,0
HKLM,"SOFTWARE\Khronos\OpenCL\Vendors","%10%\SysWOW64\nvopencl32.dll",0x00014001,0
'''


# Microsoft documents the names as adapter software-key values. Use the
# Driver Store paths so both runtimes can open the installed media.
# https://learn.microsoft.com/windows-hardware/drivers/display/loading-an-opengl-installable-client-driver
def register_opengl(inf):
    lines = inf.splitlines(keepends=True)
    matches = [index for index, line in enumerate(lines) if line.startswith("AddReg=OsVgpu.Software,")]
    if len(matches) != 1:
        raise ValueError("expected exactly one adapter software AddReg directive")
    index = matches[0]
    lines[index] = lines[index].rstrip("\n") + ",NvUmd.OpenGL\n"
    return "".join(lines) + r"""
[NvUmd.OpenGL]
HKR,,OpenGLDriverName,0x00000000,"%13%\nvoglv64.dll"
HKR,,OpenGLDriverNameWow,0x00000000,"%13%\nvoglv32.dll"
HKR,,OpenGLVersion,0x00010001,1
HKR,,OpenGLVersionWow,0x00010001,1
HKR,,OpenGLFlags,0x00010001,1
HKR,,OpenGLFlagsWow,0x00010001,1
"""


# https://github.com/KhronosGroup/Vulkan-Loader/blob/main/docs/LoaderDriverInterface.md#driver-discovery-on-windows
def register_vulkan(inf):
    anchor = r'HKR,,VulkanDriverName,%REG_MULTI_SZ%,"%13%\osvgpu-vulkan-x64.json"'
    if inf.splitlines().count(anchor) != 1:
        raise ValueError("expected exactly one stock Vulkan adapter registration")
    native, wow = VULKAN_MANIFESTS
    return inf.replace(anchor, "\n".join((
        rf'HKR,,VulkanDriverName,%REG_MULTI_SZ%,"%13%\{native}"',
        rf'HKR,,VulkanDriverNameWow,%REG_MULTI_SZ%,"%13%\{wow}"',
    )), 1)


def stage(profile, input_dir, variant, base, output, catalog_list):
    files = []
    manifests = Path(__file__).resolve().parents[1] / "src/um"
    data = base.read_bytes()
    existing = configparser.ConfigParser(interpolation=None, allow_no_value=True, strict=False)
    existing.read_string(data.decode())
    existing_sources = set(existing["SourceDisksFiles"])
    store = set(existing["OsVgpuUmd.Files"])
    if profile in ("nvumd-discover", "nvumd-probe", "nvumd-all"):
        if input_dir and Path(input_dir).is_dir():
            if variant not in ("full", "loader"):
                raise ValueError("OSVGPU_NVUMD_CUDA must be full or loader")
            cuda = "nvcuda64.dll" if variant == "full" else "nvcuda_loader64.dll"
            discover = profile == "nvumd-discover"
            sections = copy_sections(cuda, discover)
            # The core fixture already supplies some DIRID 13 entries and catalog members.
            store_dir, store_rows = sections["NvUmd.Store"]
            remaining = [row for row in store_rows if row.lower() not in store]
            if remaining:
                sections["NvUmd.Store"] = (store_dir, remaining)
            else:
                del sections["NvUmd.Store"]
            files = [name for name in sources(sections) if name.lower() not in existing_sources]
            missing = [n for n in files if n not in VULKAN_MANIFESTS and not (Path(input_dir) / n).is_file()]
            if missing:
                raise ValueError(f"incomplete OSVGPU_NVUMD_DIR {input_dir}: missing {', '.join(missing)}")
            text = data.decode().replace("\r\n", "\n")
            inf = render(register_d3d(text) if discover else text, sections, files)
            data = (register_vulkan(register_opengl(inf)) if discover else inf).encode()
        else:
            print(f"Skipping NVIDIA payload and OpenCL registration: OSVGPU_NVUMD_DIR absent ({input_dir or 'unset'})")
    output.mkdir(parents=True, exist_ok=True)
    for name in files:
        source = manifests if name in VULKAN_MANIFESTS else Path(input_dir)
        shutil.copyfile(source / name, output / name)
    # A caller may reuse a destination across profiles or CUDA variants.
    known = set(sources(copy_sections("nvcuda_loader64.dll", discover=True)))
    for name in known.difference(files):
        if name.lower() in existing_sources:
            continue
        (output / name).unlink(missing_ok=True)
    (output / "osvgpu-wddm.inf").write_bytes(data)
    catalog_list.write_text("\n".join(files) + "\n")


if __name__ == "__main__":
    profile, inputs, variant, base, output, catalog_list = sys.argv[1:]
    try:
        stage(profile, inputs, variant, Path(base), Path(output), Path(catalog_list))
    except (OSError, ValueError) as error:
        sys.exit(str(error))
