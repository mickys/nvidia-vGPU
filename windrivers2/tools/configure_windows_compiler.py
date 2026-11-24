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
parser.add_argument('--arch', choices=('amd64', 'x86'), default='amd64',
                    help='target architecture for the standalone compiler')
args = parser.parse_args()
if args.arch == 'x86' and not args.standalone:
    parser.error('--arch x86 requires --standalone')
mingw, rust_target, cpu, pe_format = (
    ('i686-w64-mingw32', 'i686-pc-windows-gnu', 'x86', 'pei-i386')
    if args.arch == 'x86' else
    ('x86_64-w64-mingw32', 'x86_64-pc-windows-gnu', 'x86_64', 'pei-x86-64')
)
rustc = args.rustc.resolve()
if not rustc.is_file():
    raise SystemExit(f'Provide a Rust compiler with {rust_target} installed')
for tool in (f'{mingw}-gcc-posix', f'{mingw}-g++-posix'):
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
    exports = subprocess.check_output([f'{mingw}-objdump', '-p', dll],
                                      text=True)
    names = sorted(set(re.findall(r'^[ \t]*\[[^\n]*[ \t](vkd3d_shader_\w+)[ \t]*$',
                                  exports, re.MULTILINE)))
    required = {'vkd3d_shader_compile', 'vkd3d_shader_serialize_dxbc',
                'vkd3d_shader_free_messages', 'vkd3d_shader_free_shader_code'}
    if f'file format {pe_format}' not in exports or not required.issubset(names):
        raise SystemExit(f'The vkd3d frontend lacks the required {args.arch} exports')
    definition = frontend / 'vkd3d-shader.def'
    definition.write_text('LIBRARY libvkd3d-shader-1.dll\nEXPORTS\n' +
                          '\n'.join(names) + '\n')
    # dlltool derives archive member and internal symbol names from -l.
    subprocess.run([f'{mingw}-dlltool', '--deterministic-libraries',
                    '-t', 'vkd3d', '-d', definition.name, '-l', 'libvkd3d-shader.dll.a'],
                   cwd=frontend, check=True)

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
  c_args : ['-DOSVGPU_COMPILER_BUILD=1'],
  vs_module_defs : {quote(root / 'src/compiler/compiler.def')},
  link_args : ['-Wl,--no-insert-timestamp,--disable-auto-image-base'],
  name_prefix : '', link_language : 'cpp')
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

# Keep debug and macro source names stable under relocation. Leave the
# full Mesa driver configuration unchanged.
c_args = ['-D_WIN32_WINNT=0x0A00', '-mno-ms-bitfields']
rust_args = []
if args.standalone:
    maps = [(build_root, '/osvgpu-build'), (root, '/osvgpu-source'),
            (args.standalone[2].resolve(), '/vkd3d-source')]
    # Both compilers prefer the last matching prefix. Match directory
    # boundaries so an output named 'out' cannot also rewrite 'outside'.
    maps.sort(key=lambda pair: len(pair[0].parts))
    c_args.extend(f'-ffile-prefix-map={actual}/={logical}/' for actual, logical in maps)
    rust_args.extend(f'--remap-path-prefix={actual}={logical}' for actual, logical in maps)


def machine_list(values):
    return '[' + ', '.join(quote(value) for value in values) + ']'


cross = config / 'windows.ini'
cross.write_text(f"""[binaries]
c = '{mingw}-gcc-posix'
cpp = '{mingw}-g++-posix'
ar = '{mingw}-ar'
strip = '{mingw}-strip'
windres = '{mingw}-windres'
pkg-config = 'pkg-config'
""" + 'rust = [' + quote(rustc) + f", '--target={rust_target}']\n" + f"""
[host_machine]
system = 'windows'
cpu_family = '{cpu}'
cpu = '{cpu}'
endian = 'little'

[properties]
needs_exe_wrapper = true
""" + 'pkg_config_libdir = ' + quote(pkg) + "\n" + """
[built-in options]
""" + 'c_args = ' + machine_list(c_args) + '\ncpp_args = ' + machine_list(c_args) +
    '\nrust_args = ' + machine_list(rust_args) + '\n')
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
    '-Dzlib=disabled', '-Dzstd=disabled']
if (build / 'meson-private/coredata.dat').exists():
    command.insert(2, '--reconfigure')
print(shlex.join(command), flush=True)
subprocess.run(command, env=env, check=True)
