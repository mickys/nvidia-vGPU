#!/usr/bin/env python3
"""Verify Windows graphics driver entry points before packaging."""
import argparse
import re
import shutil
import subprocess
from pathlib import Path

EXPORTS = {
    "WoW64 UMD": {"OpenAdapter", "OpenAdapter10", "OpenAdapter10_2", "OsvgpuWow64DrawReceipt"},
    "UMD": {"OpenAdapter", "OpenAdapter10", "OpenAdapter10_2", "OpenAdapter12"},
    "ICD": {
        "DrvCopyContext", "DrvCreateContext", "DrvCreateLayerContext",
        "DrvDeleteContext", "DrvDescribeLayerPlane", "DrvDescribePixelFormat",
        "DrvGetLayerPaletteEntries", "DrvGetProcAddress", "DrvRealizeLayerPalette",
        "DrvReleaseContext", "DrvSetCallbackProcs", "DrvSetContext",
        "DrvSetLayerPaletteEntries", "DrvSetPixelFormat", "DrvShareLists",
        "DrvSwapBuffers", "DrvSwapLayerBuffers", "DrvValidateVersion",
    },
}


def check(path, kind="UMD"):
    candidates = ("llvm-readobj", "llvm-readobj-22", "llvm-readobj-21",
                  "llvm-readobj-20", "llvm-readobj-19")
    tool = next((resolved for name in candidates if (resolved := shutil.which(name))), None)
    if not tool:
        raise SystemExit("llvm-readobj is required to verify driver exports")
    command = [tool, "--coff-exports"]
    if kind == "WoW64 UMD":
        command.append("--file-headers")
    result = subprocess.run([*command, str(path)], check=True, capture_output=True, text=True)
    if kind == "ICD" and not re.search(r"^Arch: x86_64$", result.stdout, re.M):
        raise SystemExit(f"Expected an amd64 ICD: {path}")
    if kind == "WoW64 UMD" and (
        not re.search(r"^\s*Machine: IMAGE_FILE_MACHINE_I386 ", result.stdout, re.M)
        or not re.search(r"^\s*Magic: 0x10B$", result.stdout, re.M)
        or "IMAGE_FILE_DLL" not in result.stdout
    ):
        raise SystemExit(f"Expected an x86 PE32 DLL: {path}")
    names = set(re.findall(r"^\s*Name: (\S+)\s*$", result.stdout, re.M))
    missing = EXPORTS[kind] - names
    if missing:
        raise SystemExit(f"Missing {kind} exports: " + ", ".join(sorted(missing)))
    if kind == "WoW64 UMD":
        unexpected = {name for name in names if "@" in name or name == "OpenAdapter12"}
        if unexpected:
            raise SystemExit("Unexpected WoW64 UMD exports: " + ", ".join(sorted(unexpected)))
    print(f"{kind} exports verified: {path}")

if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    kind = parser.add_mutually_exclusive_group()
    kind.add_argument("--wow64", dest="kind", action="store_const", const="WoW64 UMD",
                      help="check the x86 D3D9/10 UMD")
    kind.add_argument("--icd", dest="kind", action="store_const", const="ICD",
                      help="check the amd64 WGL ICD")
    parser.set_defaults(kind="UMD")
    parser.add_argument("dll", type=Path)
    args = parser.parse_args()
    check(args.dll, args.kind)
