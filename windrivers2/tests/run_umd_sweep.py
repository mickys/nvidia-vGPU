#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Run every UMD replay with the arguments and files it needs, and fail unless
each exits 0. `make umd-sweep` builds the binaries and calls this.

The shader fixtures are built during the run from tests/shaders/: DXBC with
Microsoft's HLSL compiler, then shader program headers and code with the
compiler under test. Three inputs are not in the repository:
  --d3dcompiler    d3dcompiler_47.dll, the SDK's redistributable (what fxc uses)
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
import traceback

ROOT = Path(__file__).resolve().parents[1]
# Exit statuses; 0 is a clean sweep.
FAILED, CANNOT_RUN = 1, 2
RUNTIME = ("libvkd3d-shader-1.dll", "libgcc_s_seh-1.dll", "libwinpthread-1.dll")
COMPILER = "osvgpu-shader-compiler.dll"
GEOMETRY = ("ps_main", "vs_main", "gs_4_0-plain")  # OSVGPU_SHADER_* order
TESSELLATION = tuple(f"{stage}.{kind}" for stage in ("hull", "domain")
                     for kind in ("dxbc", "sph", "code")) + ("vertex.dxbc", "pixel.dxbc")
# fixture name: (source in tests/shaders, entry point, profile)
GEOMETRY_HLSL = {"vs_main": ("geometry-passthrough.hlsl", "vs_main", "vs_4_0"),
                 "ps_main": ("geometry-passthrough.hlsl", "ps_main", "ps_4_0"),
                 "gs_4_0-plain": ("geometry-passthrough.hlsl", "main", "gs_4_0")}
TESSELLATION_HLSL = {name: ("tessellation-triangle.hlsl", name, f"{profile}_5_0")
                     for name, profile in (("vertex", "vs"), ("pixel", "ps"),
                                           ("hull", "hs"), ("domain", "ds"))}
# The array sample replay runs its draws only when the mock adapter offers both
# array feature bits; without them it passes after one refused view. So these
# modes get the two variables, and must say the draws ran.
ARRAY_MODES = ("--array-sample-10.0", "--array-sample-10.1")
ARRAY_FEATURES = {"OSVGPU_TEST_TILED_ARRAY": "1", "OSVGPU_TEST_ARRAY_SAMPLE": "1"}
ARRAY_RAN = b"array sample=1 "
# 2D array size queries (card #171) and level reads (card #194): fixture name to
# its source and the probe's mode, which also checks the array mask. A failure
# stops the sweep.
ARRAY_PROGRAMS = {"ps_array_size": ("array-query.hlsl", "--array-query"),
                  "ps_array_size_sample": ("array-query.hlsl", "--array-query-sample"),
                  "ps_level": ("array-sample.hlsl", "--array-level"),
                  "ps_load": ("array-sample.hlsl", "--array-load")}
FIXTURE_TOOLS = ("hlsl_to_dxbc.exe", "compiler-abi-probe.exe", "tessellation_fixtures.exe")
PLAIN = ("test_umd_draw", "test_umd_d3d12_adapter", "test_umd_d3d12_device",
         "test_umd_d3d9_caps", "test_umd_probe_record",
         "test_umd_adapter_record", "test_umd_d3d9_context", "test_umd_counters",
         "test_umd_format_query", "test_umd_multisample_query", "test_umd_compiler_reload",
         "test_umd_opened_trace", "test_umd_d3d11_table")
OWNERSHIP = ("test_umd_shader_ownership", "test_umd_shader_ownership_geometry")
CAPTURE_CHECK = "test_capture_program_compile"
# test_umd_draw modes that load the built DLL.
DLL_MODES = ("--dxgi-flip-table", "--rgba8-4x-off", "--rgba8-4x-off-10.1", "--rgba8-4x-release",
             "--rgba8-4x-release-10.1", "--rgba8-production", "--rgba8-production-10.0",
             "--staging-busy-10.1", "--staging-subresources-10.0", "--staging-subresources-10.1",
             "--array-sample-10.0", "--array-sample-10.1", "--d3d11-uav-clear", "--d3d11-uav-create")
# These ask for 4x MSAA, which only a DLL built with OSVGPU_INTERNAL_RGBA8_4X=1
# can admit. The compiled ones also load the shader compiler beside that DLL.
MSAA4X_MODES = ("--rgba8-4x-on", "--rgba8-4x-compiled", "--rgba8-4x-compiled-10.0",
                "--bgra8-4x-compiled", "--bgra8-4x-compiled-10.0")
OTHER_MODES = ("--shared-format-parity", "--geometry", "--texture1d")


def unlisted():
    """Test binaries and draw modes the sweep does not know about, so that a new
    one cannot go unrun unnoticed."""
    # Every directory of rules the Makefile includes.
    rules = [ROOT / "Makefile", *sorted((ROOT / "tests/gl_rules").glob("*.mk")),
             *sorted((ROOT / "mk/tests").glob("*.mk"))]
    built = {name for path in rules
             for name in re.findall(r"\$\(BUILD\)/(test_umd_[a-z0-9_]+)\.exe", path.read_text())}
    # A replay source counts even before any rule builds it.
    sources = {path.stem for path in (ROOT / "tests").glob("test_umd_*.c*")}
    listed = {*PLAIN, *OWNERSHIP, "test_umd_tessellation", "test_umd_spirv"}
    source = (ROOT / "tests/test_umd_draw.c").read_text()
    modes = set(re.findall(r'strcmp\(argv\[1\], "(--[a-z0-9.-]+)"\)', source))
    known = {*DLL_MODES, *MSAA4X_MODES, *OTHER_MODES}
    return ([f"test binary {name} is not in the sweep" for name in sorted(built - listed)] +
            [f"test source {name} is not in the sweep" for name in sorted(sources - listed - built)] +
            [f"sweep lists {name}, which no rule builds" for name in sorted(listed - built)] +
            [f"test_umd_draw mode {mode} is not in the sweep" for mode in sorted(modes - known)] +
            [f"sweep lists {mode}, which test_umd_draw does not take" for mode in sorted(known - modes)])


def windows_path(path: Path) -> str:
    """Wine maps Z: to the host root."""
    return str(path) if os.name == "nt" else "Z:" + str(path).replace("/", "\\")


def build_fixtures(build: Path, work: Path, compiler: Path, tess: Path, d3dcompiler: Path,
                   runner: list, logs: Path) -> Path:
    """Returns a directory with geometry/ and tessellation/, built from source."""
    scratch, fixtures = work / "generate", work / "fixtures"
    geometry, tessellation = fixtures / "geometry", fixtures / "tessellation"
    for directory in (scratch, geometry, tessellation):
        directory.mkdir(parents=True, exist_ok=True)
    for source in (*(build / tool for tool in FIXTURE_TOOLS), *(compiler / n for n in RUNTIME),
                   compiler / COMPILER):
        shutil.copyfile(source, scratch / source.name)
    shutil.copyfile(d3dcompiler, scratch / "d3dcompiler_47.dll")
    shutil.copyfile(tess, scratch / "tessellation-compiler.dll")
    for source in (*(s for s, _, _ in (*GEOMETRY_HLSL.values(), *TESSELLATION_HLSL.values())),
                   *(s for s, _ in ARRAY_PROGRAMS.values())):
        shutil.copyfile(ROOT / "tests/shaders" / source, scratch / source)
    # Wine would otherwise answer with its own HLSL compiler.
    environment = dict(os.environ)
    environment["WINEDLLOVERRIDES"] = ";".join(
        filter(None, (environment.get("WINEDLLOVERRIDES"), "d3dcompiler_47=n")))
    log = logs / "fixtures.log"

    def tool(*command):
        with log.open("ab") as output:
            output.write((" ".join(command) + "\n").encode())
            output.flush()
            done = subprocess.run([*runner, str(scratch / command[0]), *command[1:]], cwd=scratch,
                                  env=environment, stdin=subprocess.DEVNULL, stdout=output,
                                  stderr=subprocess.STDOUT, timeout=600)
        if done.returncode:
            raise RuntimeError(f"fixture build failed ({done.returncode}): {' '.join(command)}; see {log}")

    for table, directory in ((GEOMETRY_HLSL, geometry), (TESSELLATION_HLSL, tessellation)):
        for name, (source, entry, profile) in table.items():
            tool("hlsl_to_dxbc.exe", "d3dcompiler_47.dll", source, entry, profile, f"{name}.dxbc")
            shutil.copyfile(scratch / f"{name}.dxbc", directory / f"{name}.dxbc")
    for name in GEOMETRY:
        tool("compiler-abi-probe.exe", COMPILER, f"{name}.dxbc", f"{name}.code", f"{name}.sph")
        for kind in ("code", "sph"):
            shutil.copyfile(scratch / f"{name}.{kind}", geometry / f"{name}.{kind}")
    for name, (source, mode) in ARRAY_PROGRAMS.items():
        tool("hlsl_to_dxbc.exe", "d3dcompiler_47.dll", source, name, "ps_4_0",
             f"{name}.dxbc")
        tool("compiler-abi-probe.exe", COMPILER, f"{name}.dxbc", f"{name}.code", f"{name}.sph",
             mode)
    tool("tessellation_fixtures.exe", "tessellation-compiler.dll", "hull.dxbc", "domain.dxbc")
    for name in ("hull.sph", "hull.code", "domain.sph", "domain.code"):
        shutil.copyfile(scratch / name, tessellation / name)
    return fixtures


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--check-list", action="store_true", help="only check that nothing is unlisted")
    parser.add_argument("--build", type=Path)
    parser.add_argument("--msaa4x-umd", type=Path)
    parser.add_argument("--work", type=Path)
    parser.add_argument("--d3dcompiler", default="")
    parser.add_argument("--compiler", default="")
    parser.add_argument("--tess-compiler", default="")
    parser.add_argument("--runner", default="wine")
    args = parser.parse_args()
    # The verdict, for a caller that cannot see this exit status through make.
    verdict = None if args.work is None else args.work.resolve() / "result"
    if verdict:
        verdict.unlink(missing_ok=True)

    def record(word):
        if verdict:
            verdict.parent.mkdir(parents=True, exist_ok=True)
            verdict.write_text(word + "\n")

    problems = unlisted()
    if problems:
        print("\n".join(problems), file=sys.stderr)
        record("failed")
        return FAILED
    if args.check_list:
        print("UMD sweep list covers every test_umd source, binary and test_umd_draw mode")
        return 0

    build, work = args.build.resolve(), args.work.resolve()
    d3dcompiler = Path(args.d3dcompiler).resolve() if args.d3dcompiler else None
    compiler = Path(args.compiler).resolve() if args.compiler else None
    tess = Path(args.tess_compiler).resolve() if args.tess_compiler else None
    needed = {f"{name}.exe": build / f"{name}.exe"
              for name in (*PLAIN, *OWNERSHIP, "test_umd_tessellation", "test_umd_spirv")}
    needed.update({f"fixture tool {name}": build / name for name in FIXTURE_TOOLS})
    needed["the UMD DLL"] = build / "osvgpu-wddm-umd.dll"
    needed["the capture program check"] = build / f"{CAPTURE_CHECK}.exe"
    needed["the 4x UMD DLL"] = args.msaa4x_umd.resolve()
    missing = [f"{what}: {path}" for what, path in needed.items() if not path.is_file()]
    if compiler is None:
        missing.append("--compiler (UMD_SWEEP_COMPILER) is not set")
    else:
        missing += [f"compiler file: {compiler / name}" for name in (COMPILER, *RUNTIME)
                    if not (compiler / name).is_file()]
    if tess is None or not tess.is_file():
        missing.append("--tess-compiler (UMD_SWEEP_TESS_COMPILER) is not a file")
    if d3dcompiler is None or not d3dcompiler.is_file():
        missing.append("--d3dcompiler (UMD_SWEEP_D3DCOMPILER) is not a file")
    if missing:
        print("UMD sweep cannot run; nothing was skipped silently. Missing:", file=sys.stderr)
        print("\n".join("  " + line for line in missing), file=sys.stderr)
        return CANNOT_RUN

    stage, msaa, tessellation, logs = (work / name for name in ("stage", "msaa4x", "tessellation", "logs"))
    for directory in (stage, msaa, tessellation, logs):
        directory.mkdir(parents=True, exist_ok=True)

    def put(source: Path, directory: Path, name: str = ""):
        shutil.copyfile(source, directory / (name or source.name))

    fixtures = build_fixtures(build, work, compiler, tess, d3dcompiler,
                              shlex.split(args.runner), logs)
    for name, path in needed.items():
        if name.startswith("test_") and name.endswith(".exe"):
            put(path, stage)
    put(needed["the UMD DLL"], stage)
    put(needed["the capture program check"], stage)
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
    for path in (compiler / COMPILER, tess, d3dcompiler, *sorted(geometry.iterdir()),
                 *(fixtures / "tessellation" / name for name in TESSELLATION)):
        print(f"input {hashlib.sha256(path.read_bytes()).hexdigest()} {path}")

    umd = windows_path(stage / "osvgpu-wddm-umd.dll")
    archives = [windows_path(geometry / f"{name}.{kind}")
                for name in GEOMETRY for kind in ("dxbc", "sph", "code")]
    runs = [(name, stage, name, []) for name in PLAIN]
    runs += [(name, stage, name, archives) for name in OWNERSHIP]
    runs.append(("test_umd_tessellation", tessellation, "test_umd_tessellation", []))
    runs.append(("test_umd_spirv", stage, "test_umd_spirv", [umd]))
    # The shader code the miniport carries must be what this compiler makes (card #288).
    runs.append((CAPTURE_CHECK, stage, CAPTURE_CHECK, [windows_path(stage / COMPILER)]))
    for mode in ("--shared-format-parity", "--texture1d"):
        runs.append((f"test_umd_draw{mode}", stage, "test_umd_draw", [mode]))
    runs += [(f"test_umd_draw{mode}", stage, "test_umd_draw", [mode, umd]) for mode in DLL_MODES]
    runs += [(f"test_umd_draw{mode}", stage, "test_umd_draw",
              [mode, windows_path(msaa / "osvgpu-wddm-umd.dll")]) for mode in MSAA4X_MODES]
    runs.append(("test_umd_draw--geometry", stage, "test_umd_draw",
                 ["--geometry", *(windows_path(geometry / f"{name}.dxbc")
                                  for name in ("vs_main", "gs_4_0-plain", "ps_main"))]))

    failed = []
    for name, directory, binary, arguments in runs:
        command = [*shlex.split(args.runner), str(directory / f"{binary}.exe"), *arguments]
        log = logs / f"{name}.log"
        array = bool(arguments) and arguments[0] in ARRAY_MODES
        environment = {**os.environ, **ARRAY_FEATURES} if array else None
        with log.open("wb") as output:
            try:
                status = subprocess.run(command, cwd=directory, stdin=subprocess.DEVNULL,
                                        stdout=output, stderr=subprocess.STDOUT, timeout=600,
                                        env=environment).returncode
            except subprocess.TimeoutExpired:
                status = "timeout"
        if array and status == 0 and ARRAY_RAN not in log.read_bytes():
            status = "array draws not run"
        print(f"{name}={status}", flush=True)
        if status != 0:
            failed.append(name)
            for line in log.read_text(errors="replace").splitlines()[-4:]:
                print("    " + line[:300])
    print(f"UMD sweep: {len(runs) - len(failed)} of {len(runs)} runs passed; logs in {logs}")
    record("failed" if failed else "passed")
    return FAILED if failed else 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception:  # an unfinished sweep must not look like a failed run
        traceback.print_exc()
        sys.exit(CANNOT_RUN)
