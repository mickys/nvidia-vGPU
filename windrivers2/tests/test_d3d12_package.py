"""Check the unsigned D3D12 compiler payload against the guest install list."""
import configparser
import hashlib
import json
from pathlib import Path
import sys


def check_package(stage: Path) -> None:
    project = Path(__file__).resolve().parents[1]
    inf = configparser.ConfigParser(allow_no_value=True, interpolation=None)
    inf.read(project / "src/kmd/osvgpu-wddm.inf")
    manifest = json.loads((stage / "compiler-source-manifest.json").read_text())
    libraries = {"osvgpu-shader-compiler.dll", "libgcc_s_seh-1.dll",
                 "libvkd3d-shader-1.dll", "libwinpthread-1.dll"}
    for name in libraries | {"osvgpu-compiler-notices.txt"}:
        if name not in inf["SourceDisksFiles"] or name not in inf["OsVgpuUmd.Files"]:
            sys.exit(f"{name} missing from INF")
        if not (stage / name).stat().st_size:
            sys.exit(f"empty package file {name}")
    for name in libraries:
        expected = manifest["files"][name]["sha256"]
        if hashlib.sha256((stage / name).read_bytes()).hexdigest() != expected:
            sys.exit(f"compiler package hash mismatch for {name}")
    if (stage / "osvgpu-shader-compiler.dll").read_bytes() != (project / "src/compiler/package/d3d12-x64.pe").read_bytes():
        sys.exit("staged D3D12 compiler differs from the profile payload")
    print("RESULT d3d12 compiler package PASS")


if __name__ == "__main__":
    check_package(Path(sys.argv[1]))
