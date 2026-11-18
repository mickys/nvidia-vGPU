#!/usr/bin/env python3
"""Configure the dedicated Mesa shader-compiler cross build; deploys nothing."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess

root = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--rustc', type=Path, default=Path.home() /
                    '.rustup/toolchains/stable-x86_64-unknown-linux-gnu/bin/rustc')
args = parser.parse_args()
rustc = args.rustc.resolve()
if not rustc.is_file():
    raise SystemExit('Provide a Rust compiler with x86_64-pc-windows-gnu installed')
for tool in ['x86_64-w64-mingw32-gcc-posix', 'x86_64-w64-mingw32-g++-posix']:
    if not shutil.which(tool):
        raise SystemExit('Missing cross compiler: ' + tool)
config = root / 'build/compiler-config'
config.mkdir(parents=True, exist_ok=True)
pkg = root / 'build/windows-pkgconfig'
pkg.mkdir(parents=True, exist_ok=True)

def quote(value):
    value = str(value)
    if "'" in value or '\n' in value:
        raise SystemExit('Unsupported quote/newline in machine-file path')
    return "'" + value.replace('\\', '\\\\') + "'"

cross = config / 'windows.ini'
cross.write_text("""[binaries]
c = 'x86_64-w64-mingw32-gcc-posix'
cpp = 'x86_64-w64-mingw32-g++-posix'
ar = 'x86_64-w64-mingw32-ar'
strip = 'x86_64-w64-mingw32-strip'
windres = 'x86_64-w64-mingw32-windres'
pkg-config = 'pkg-config'
""" + 'rust = [' + quote(rustc) + ", '--target=x86_64-pc-windows-gnu']\n" + """
[host_machine]
system = 'windows'
cpu_family = 'x86_64'
cpu = 'x86_64'
endian = 'little'

[properties]
needs_exe_wrapper = true
""" + 'pkg_config_libdir = ' + quote(pkg) + "\n" + """
[built-in options]
c_args = ['-D_WIN32_WINNT=0x0A00', '-mno-ms-bitfields']
cpp_args = ['-D_WIN32_WINNT=0x0A00', '-mno-ms-bitfields']
""")
native = config / 'native.ini'
native.write_text('[binaries]\nrust = ' + quote(rustc) + '\n')
source = root.parent / 'vendor/windrivers2-mesa'
build = root / 'build/mesa-nak-windows'
meson = root / 'build/compiler-venv/bin/meson'
env = os.environ.copy()
env['PATH'] = os.pathsep.join(str(p) for p in [
    meson.parent, root / 'build/rust-tools/bin',
    root / 'build/mesa-nak-host/src/compiler/clc',
    root / 'build/mesa-nak-host/src/compiler/spirv']) + os.pathsep + env['PATH']
command = [str(meson), 'setup', str(build), str(source), '--cross-file', str(cross),
    '--native-file', str(native), '-Dgallium-drivers=[]', '-Dvulkan-drivers=nouveau',
    '-Dplatforms=[]', '-Dglx=disabled', '-Degl=disabled', '-Dgbm=disabled',
    '-Dopengl=false', '-Dgles1=disabled', '-Dgles2=disabled', '-Dllvm=disabled',
    '-Dmesa-clc=system', '-Dbuild-tests=false', '-Dvideo-codecs=[]',
    '-Dzlib=disabled', '-Dzstd=disabled',
    "-Dc_args=['-D_WIN32_WINNT=0x0A00','-mno-ms-bitfields']",
    "-Dcpp_args=['-D_WIN32_WINNT=0x0A00','-mno-ms-bitfields']"]
if (build / 'meson-private/coredata.dat').exists():
    command.insert(2, '--reconfigure')
subprocess.run(command, env=env, check=True)
