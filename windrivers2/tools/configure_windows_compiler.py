#!/usr/bin/env python3
"""Configure the dedicated Mesa shader-compiler cross build; deploys nothing."""
import argparse
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
mesa_tag = '0a6fa60abb737d26ac8a316a4aad7c9ddf64f9e4'  # mesa-26.3.0
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--rustc', type=Path, default=Path.home() /
                    '.rustup/toolchains/stable-x86_64-unknown-linux-gnu/bin/rustc')
parser.add_argument('--standalone', type=Path, nargs=4,
                    metavar=('BUILD_ROOT', 'MESA_REPO', 'VKD3D_REPO', 'VKD3D_DLL'),
                    help='configure NAK and the project bridge without the Vulkan driver')
args = parser.parse_args()
rustc = args.rustc.resolve()
if not rustc.is_file():
    raise SystemExit('Provide a Rust compiler with x86_64-pc-windows-gnu installed')
for tool in ['x86_64-w64-mingw32-gcc-posix', 'x86_64-w64-mingw32-g++-posix']:
    if not shutil.which(tool):
        raise SystemExit('Missing cross compiler: ' + tool)
build_root = args.standalone[0].resolve() if args.standalone else root / 'build'
config = build_root / 'compiler-config'
config.mkdir(parents=True, exist_ok=True)
pkg = build_root / 'windows-pkgconfig'
pkg.mkdir(parents=True, exist_ok=True)

def quote(value):
    value = str(value)
    if "'" in value or '\n' in value:
        raise SystemExit('Unsupported quote/newline in machine-file path')
    return "'" + value.replace('\\', '\\\\') + "'"

def configure_standalone(mesa, vkd3d, dll):
    frontend = build_root / 'frontend'
    frontend.mkdir(exist_ok=True)
    exports = subprocess.check_output(['x86_64-w64-mingw32-objdump', '-p', dll],
                                      text=True)
    names = sorted(set(re.findall(r'^[ \t]*\[[^\n]*[ \t](vkd3d_shader_\w+)[ \t]*$',
                                  exports, re.MULTILINE)))
    required = {'vkd3d_shader_compile', 'vkd3d_shader_serialize_dxbc',
                'vkd3d_shader_free_messages', 'vkd3d_shader_free_shader_code'}
    if 'file format pei-x86-64' not in exports or not required.issubset(names):
        raise SystemExit('The vkd3d frontend lacks the required amd64 exports')
    definition = frontend / 'vkd3d-shader.def'
    definition.write_text('LIBRARY libvkd3d-shader-1.dll\nEXPORTS\n' +
                          '\n'.join(names) + '\n')
    subprocess.run(['x86_64-w64-mingw32-dlltool', '-d', definition, '-l',
                    frontend / 'libvkd3d-shader.dll.a'], check=True)

    revision = subprocess.check_output(['git', '-C', vkd3d, 'rev-parse', 'HEAD'],
                                       text=True).strip()
    source = build_root / 'mesa-source'
    bridge = f"""
osvgpu_vkd3d = cc.find_library('vkd3d-shader', dirs : [{quote(frontend)}])
shared_library('osvgpu-shader-compiler',
  files({quote(root / 'src/compiler/compiler.c')}, {quote(root / 'src/shader.c')}),
  include_directories : [inc_include, inc_src,
                         include_directories({quote(root / 'include')}, {quote(vkd3d / 'include')})],
  dependencies : [idep_nak, idep_vtn, idep_nir, idep_compiler, idep_mesautil,
                  idep_nvidia_headers, osvgpu_vkd3d],
  c_args : ['-DOSVGPU_COMPILER_BUILD=1'], name_prefix : '', link_language : 'cpp')
"""
    if not source.exists():
        with tempfile.TemporaryDirectory(dir=build_root) as temporary:
            staging = Path(temporary) / 'mesa-source'
            staging.mkdir()
            archive = Path(temporary) / 'mesa.tar'
            subprocess.run(['git', '-C', mesa, 'archive', '--output', archive, mesa_tag],
                           check=True)
            subprocess.run(['tar', '-xf', archive, '-C', staging], check=True)
            portability = root / 'tools/patches/mesa-26.3-nak-only.patch'
            subprocess.run(['patch', '--batch', '-p1', '-i', portability],
                           cwd=staging, check=True)
            path = staging / 'src/nouveau/compiler/meson.build'
            with path.open('a') as output:
                output.write(bridge)
            staging.rename(source)
    elif not (source / 'src/nouveau/compiler/meson.build').read_text().endswith(bridge):
        raise SystemExit('Use a fresh build root after changing standalone source paths')
    print(f'Mesa: {mesa_tag}\nvkd3d headers: {revision}', flush=True)
    return source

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
build = build_root / 'mesa-nak-windows'
env = os.environ.copy()
if args.standalone:
    source = configure_standalone(*(path.resolve() for path in args.standalone[1:]))
    meson = 'meson'
    backend_options = ['-Dvulkan-drivers=[]']
else:
    source = root.parent / 'vendor/windrivers2-mesa'
    meson = root / 'build/compiler-venv/bin/meson'
    env['PATH'] = os.pathsep.join(str(p) for p in [
        meson.parent, root / 'build/rust-tools/bin',
        root / 'build/mesa-nak-host/src/compiler/clc',
        root / 'build/mesa-nak-host/src/compiler/spirv']) + os.pathsep + env['PATH']
    backend_options = ['-Dvulkan-drivers=nouveau', '-Dmesa-clc=system']

command = [str(meson), 'setup', str(build), str(source), '--cross-file', str(cross),
    '--native-file', str(native), '-Dgallium-drivers=[]', *backend_options,
    '-Dplatforms=[]', '-Dglx=disabled', '-Degl=disabled', '-Dgbm=disabled',
    '-Dopengl=false', '-Dgles1=disabled', '-Dgles2=disabled', '-Dllvm=disabled',
    '-Dbuild-tests=false', '-Dvideo-codecs=[]',
    '-Dzlib=disabled', '-Dzstd=disabled',
    "-Dc_args=['-D_WIN32_WINNT=0x0A00','-mno-ms-bitfields']",
    "-Dcpp_args=['-D_WIN32_WINNT=0x0A00','-mno-ms-bitfields']"]
if (build / 'meson-private/coredata.dat').exists():
    command.insert(2, '--reconfigure')
print(shlex.join(command), flush=True)
subprocess.run(command, env=env, check=True)
