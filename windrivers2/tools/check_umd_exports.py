#!/usr/bin/env python3
"""Verify Windows graphics driver entry points before packaging."""
import argparse
import re
import shutil
import subprocess
from pathlib import Path

EXPORTS = {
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
    result = subprocess.run([tool, "--coff-exports", str(path)],
                            check=True, capture_output=True, text=True)
    if kind == "ICD" and not re.search(r"^Arch: x86_64$", result.stdout, re.M):
        raise SystemExit(f"Expected an amd64 ICD: {path}")
    names = set(re.findall(r"^\s*Name: (\S+)\s*$", result.stdout, re.M))
    missing = EXPORTS[kind] - names
    if missing:
        raise SystemExit(f"Missing {kind} exports: " + ", ".join(sorted(missing)))
    print(f"{kind} exports verified: {path}")

if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--icd", action="store_true", help="check the amd64 WGL ICD")
    parser.add_argument("dll", type=Path)
    args = parser.parse_args()
    check(args.dll, "ICD" if args.icd else "UMD")
