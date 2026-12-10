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


def copy_sections(cuda):
    return {
        "NvUmd.Store": ("13", STORE_FILES),
        "NvUmd.Probes": ("24,spike", PROBE_FILES),
        "NvUmd.System": ("11", [*SYSTEM_FILES, "nvcuda.dll," + cuda]),
        "NvUmd.Wow": ("16425", WOW_FILES),
    }


def sources(sections):
    return sorted({row.split(",")[-1] for _, rows in sections.values() for row in rows})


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


def stage(profile, input_dir, variant, base, output, catalog_list):
    files = []
    data = base.read_bytes()
    existing = configparser.ConfigParser(interpolation=None, allow_no_value=True, strict=False)
    existing.read_string(data.decode())
    existing_sources = set(existing["SourceDisksFiles"])
    store = set(existing["OsVgpuUmd.Files"])
    if profile in ("nvumd-discover", "nvumd-probe"):
        if input_dir and Path(input_dir).is_dir():
            if variant not in ("full", "loader"):
                raise ValueError("OSVGPU_NVUMD_CUDA must be full or loader")
            cuda = "nvcuda64.dll" if variant == "full" else "nvcuda_loader64.dll"
            sections = copy_sections(cuda)
            # The core fixture already supplies some DIRID 13 entries and catalog members.
            store_dir, store_rows = sections["NvUmd.Store"]
            remaining = [row for row in store_rows if row.lower() not in store]
            if remaining:
                sections["NvUmd.Store"] = (store_dir, remaining)
            else:
                del sections["NvUmd.Store"]
            files = [name for name in sources(sections) if name.lower() not in existing_sources]
            missing = [n for n in files if not (Path(input_dir) / n).is_file()]
            if missing:
                raise ValueError(f"incomplete OSVGPU_NVUMD_DIR {input_dir}: missing {', '.join(missing)}")
            data = render(data.decode().replace("\r\n", "\n"), sections, files).encode()
        else:
            print(f"Skipping NVIDIA payload and OpenCL registration: OSVGPU_NVUMD_DIR absent ({input_dir or 'unset'})")
    output.mkdir(parents=True, exist_ok=True)
    for name in files:
        shutil.copyfile(Path(input_dir) / name, output / name)
    # A caller may reuse a destination across profiles or CUDA variants.
    known = set(sources(copy_sections("nvcuda_loader64.dll")))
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
