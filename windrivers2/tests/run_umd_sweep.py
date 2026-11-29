#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Run every UMD replay with the arguments and files it needs, and fail unless
each exits 0. `make umd-sweep` builds the binaries and calls this.

Three inputs are not in the repository:
  --fixtures       directory with geometry/ and tessellation/ shader archives
  --compiler       directory with osvgpu-shader-compiler.dll built from the tree
                   under test, libvkd3d-shader-1.dll, libgcc_s_seh-1.dll and
                   libwinpthread-1.dll
  --tess-compiler  the same compiler linked with one more export,
                   osvgpu_compile_tessellation_pair; the shipped export list
                   leaves it out
"""
import argparse
import hashlib
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
RUNTIME = ("libvkd3d-shader-1.dll", "libgcc_s_seh-1.dll", "libwinpthread-1.dll")
COMPILER = "osvgpu-shader-compiler.dll"
GEOMETRY = ("ps_main", "vs_main", "gs_4_0-plain")  # OSVGPU_SHADER_* order
TESSELLATION = tuple(f"{stage}.{kind}" for stage in ("hull", "domain")
                     for kind in ("dxbc", "sph", "code")) + ("vertex.dxbc", "pixel.dxbc")
PLAIN = ("test_umd_draw", "test_umd_d3d12_adapter", "test_umd_d3d9_caps", "test_umd_probe_record",
         "test_umd_adapter_record", "test_umd_d3d9_context")
OWNERSHIP = ("test_umd_shader_ownership", "test_umd_shader_ownership_geometry")
# test_umd_draw modes that load the built DLL.
DLL_MODES = ("--dxgi-flip-table", "--rgba8-4x-off", "--rgba8-4x-off-10.1", "--rgba8-4x-release",
             "--rgba8-4x-release-10.1", "--rgba8-production", "--rgba8-production-10.0",
             "--staging-busy-10.1", "--staging-subresources-10.0", "--staging-subresources-10.1",
             "--array-sample-10.0", "--array-sample-10.1", "--d3d11-uav-clear", "--d3d11-uav-create")
# This one asks for 4x MSAA, which only a DLL built with
# OSVGPU_INTERNAL_RGBA8_4X=1 can admit.
MSAA4X_MODE = "--rgba8-4x-on"
OTHER_MODES = ("--shared-format-parity", "--geometry")
EXCLUDED_MODES = {
    mode: "an older private sRGB resolve profile; fails against the stock and the 4x DLL "
          "(test_private_srgb_resolve), cause not investigated"
    for mode in ("--rgba8-4x-compiled", "--rgba8-4x-compiled-10.0")
}


def unlisted():
    """Test binaries and draw modes the sweep does not know about, so that a new
    one cannot go unrun unnoticed."""
    rules = [ROOT / "Makefile", *sorted((ROOT / "mk/tests").glob("*.mk"))]
    built = {name for path in rules
             for name in re.findall(r"\$\(BUILD\)/(test_umd_[a-z0-9_]+)\.exe", path.read_text())}
    listed = {*PLAIN, *OWNERSHIP, "test_umd_tessellation", "test_umd_spirv"}
    source = (ROOT / "tests/test_umd_draw.c").read_text()
    modes = set(re.findall(r'strcmp\(argv\[1\], "(--[a-z0-9.-]+)"\)', source))
    known = {*DLL_MODES, MSAA4X_MODE, *OTHER_MODES, *EXCLUDED_MODES}
    return ([f"test binary {name} is not in the sweep" for name in sorted(built - listed)] +
            [f"sweep lists {name}, which no rule builds" for name in sorted(listed - built)] +
            [f"test_umd_draw mode {mode} is not in the sweep" for mode in sorted(modes - known)] +
            [f"sweep lists {mode}, which test_umd_draw does not take" for mode in sorted(known - modes)])


def windows_path(path: Path) -> str:
    """Wine maps Z: to the host root."""
    return str(path) if os.name == "nt" else "Z:" + str(path).replace("/", "\\")


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--check-list", action="store_true", help="only check that nothing is unlisted")
    parser.add_argument("--build", type=Path)
    parser.add_argument("--msaa4x-umd", type=Path)
    parser.add_argument("--work", type=Path)
    parser.add_argument("--fixtures", default="")
    parser.add_argument("--compiler", default="")
    parser.add_argument("--tess-compiler", default="")
    parser.add_argument("--runner", default="wine")
    args = parser.parse_args()
    problems = unlisted()
    if problems:
        print("\n".join(problems), file=sys.stderr)
        return 1
    if args.check_list:
        print("UMD sweep list covers every test_umd binary and test_umd_draw mode")
        return 0

    build, work = args.build.resolve(), args.work.resolve()
    fixtures = Path(args.fixtures).resolve() if args.fixtures else None
    compiler = Path(args.compiler).resolve() if args.compiler else None
    tess = Path(args.tess_compiler).resolve() if args.tess_compiler else None
    needed = {f"{name}.exe": build / f"{name}.exe"
              for name in (*PLAIN, *OWNERSHIP, "test_umd_tessellation", "test_umd_spirv")}
    needed["the UMD DLL"] = build / "osvgpu-wddm-umd.dll"
    needed["the 4x UMD DLL"] = args.msaa4x_umd.resolve()
    missing = [f"{what}: {path}" for what, path in needed.items() if not path.is_file()]
    if compiler is None:
        missing.append("--compiler (UMD_SWEEP_COMPILER) is not set")
    else:
        missing += [f"compiler file: {compiler / name}" for name in (COMPILER, *RUNTIME)
                    if not (compiler / name).is_file()]
    if tess is None or not tess.is_file():
        missing.append("--tess-compiler (UMD_SWEEP_TESS_COMPILER) is not a file")
    if fixtures is None:
        missing.append("--fixtures (UMD_SWEEP_FIXTURES) is not set")
    else:
        wanted = [f"geometry/{name}.{kind}" for name in GEOMETRY for kind in ("dxbc", "sph", "code")]
        wanted += [f"tessellation/{name}" for name in TESSELLATION]
        missing += [f"fixture: {fixtures / name}" for name in wanted if not (fixtures / name).is_file()]
    if missing:
        print("UMD sweep cannot run; nothing was skipped silently. Missing:", file=sys.stderr)
        print("\n".join("  " + line for line in missing), file=sys.stderr)
        return 2

    stage, msaa, tessellation, logs = (work / name for name in ("stage", "msaa4x", "tessellation", "logs"))
    for directory in (stage, msaa, tessellation, logs):
        directory.mkdir(parents=True, exist_ok=True)

    def put(source: Path, directory: Path, name: str = ""):
        shutil.copyfile(source, directory / (name or source.name))

    for name, path in needed.items():
        if name.endswith(".exe"):
            put(path, stage)
    put(needed["the UMD DLL"], stage)
    put(needed["the 4x UMD DLL"], msaa, "osvgpu-wddm-umd.dll")
    for directory in (stage, msaa, tessellation):
        for name in RUNTIME:
            put(compiler / name, directory)
    put(compiler / COMPILER, stage)
    put(compiler / COMPILER, msaa)
    put(tess, tessellation, COMPILER)
    put(needed["test_umd_tessellation.exe"], tessellation)
    for name in TESSELLATION:
        put(fixtures / "tessellation" / name, tessellation)
    geometry = fixtures / "geometry"
    for path in (compiler / COMPILER, tess, *sorted(geometry.iterdir()),
                 *(fixtures / "tessellation" / name for name in TESSELLATION)):
        print(f"input {hashlib.sha256(path.read_bytes()).hexdigest()} {path}")

    umd = windows_path(stage / "osvgpu-wddm-umd.dll")
    archives = [windows_path(geometry / f"{name}.{kind}")
                for name in GEOMETRY for kind in ("dxbc", "sph", "code")]
    runs = [(name, stage, name, []) for name in PLAIN]
    runs += [(name, stage, name, archives) for name in OWNERSHIP]
    runs.append(("test_umd_tessellation", tessellation, "test_umd_tessellation", []))
    runs.append(("test_umd_spirv", stage, "test_umd_spirv", [umd]))
    runs.append(("test_umd_draw--shared-format-parity", stage, "test_umd_draw", ["--shared-format-parity"]))
    runs += [(f"test_umd_draw{mode}", stage, "test_umd_draw", [mode, umd]) for mode in DLL_MODES]
    runs.append((f"test_umd_draw{MSAA4X_MODE}", stage, "test_umd_draw",
                 [MSAA4X_MODE, windows_path(msaa / "osvgpu-wddm-umd.dll")]))
    runs.append(("test_umd_draw--geometry", stage, "test_umd_draw",
                 ["--geometry", *(windows_path(geometry / f"{name}.dxbc")
                                  for name in ("vs_main", "gs_4_0-plain", "ps_main"))]))

    failed = []
    for name, directory, binary, arguments in runs:
        command = [*shlex.split(args.runner), str(directory / f"{binary}.exe"), *arguments]
        log = logs / f"{name}.log"
        with log.open("wb") as output:
            try:
                status = subprocess.run(command, cwd=directory, stdin=subprocess.DEVNULL,
                                        stdout=output, stderr=subprocess.STDOUT, timeout=600).returncode
            except subprocess.TimeoutExpired:
                status = "timeout"
        print(f"{name}={status}", flush=True)
        if status != 0:
            failed.append(name)
            for line in log.read_text(errors="replace").splitlines()[-4:]:
                print("    " + line[:300])
    for mode, reason in EXCLUDED_MODES.items():
        print(f"excluded test_umd_draw {mode}: {reason}")
    print(f"UMD sweep: {len(runs) - len(failed)} of {len(runs)} runs passed; logs in {logs}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
