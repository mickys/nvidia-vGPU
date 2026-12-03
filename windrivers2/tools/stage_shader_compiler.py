#!/usr/bin/env python3
"""Stage the built Windows shader compiler; reject incomplete import closures."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil
import subprocess

ROOT = Path(__file__).resolve().parents[1]
SYSTEM = {'kernel32.dll', 'msvcrt.dll', 'ntdll.dll', 'userenv.dll',
          'ws2_32.dll', 'bcryptprimitives.dll'}
REQUIRED_EXPORTS = {
    'osvgpu-shader-compiler.dll': {
        'osvgpu_compiler_compile', 'osvgpu_compiler_free',
        'osvgpu_compile_tessellation_pair',
    },
    'libvkd3d-shader-1.dll': {
        'vkd3d_shader_compile', 'vkd3d_shader_serialize_dxbc',
        'vkd3d_shader_free_messages', 'vkd3d_shader_free_shader_code',
    },
}
PAYLOAD = {
    'osvgpu-shader-compiler.dll': ROOT / 'build/mesa-nak-windows/src/nouveau/compiler/osvgpu-shader-compiler.dll',
    'libvkd3d-shader-1.dll': ROOT / 'build/vkd3d-windows/.libs/libvkd3d-shader-1.dll',
    'libgcc_s_seh-1.dll': ROOT / 'build/vkd3d-windows/.libs/libgcc_s_seh-1.dll',
    'libwinpthread-1.dll': ROOT / 'build/mesa-nak-windows/src/nouveau/compiler/libwinpthread-1.dll',
}

def inspect_dll(path, objdump, arch, name):
    output = subprocess.check_output([objdump, '-p', str(path)], text=True)
    pe_format = 'pei-i386' if arch == 'x86' else 'pei-x86-64'
    if f'file format {pe_format}' not in output:
        raise ValueError(f'not an {arch} PE payload: {path}')
    imports = sorted(set(re.findall(r'DLL Name:\s*(\S+)', output)))
    _, _, export_table = output.partition('[Ordinal/Name Pointer] Table')
    exports = export_table.split('\n\n', 1)[0]
    names = set(re.findall(r'^[ \t]*\[\s*\d+\][^\n]*[ \t](\w+)[ \t]*$',
                           exports, re.MULTILINE))
    if arch == 'x86' and name == 'osvgpu-shader-compiler.dll':
        definition = (ROOT / 'src/compiler/compiler.def').read_text()
        expected = {(name, int(ordinal)) for name, ordinal in
                    re.findall(r'^\s*(osvgpu_\w+) +@(\d+)$', definition, re.MULTILINE)}
        actual = {(name, int(ordinal)) for ordinal, name in re.findall(
            r'^\s*\[\s*\d+\] \+base\[\s*(\d+)\] +[0-9a-fA-F]+ (\S+) *$',
            exports, re.MULTILINE)}
        _, _, address_table = output.partition('Export Address Table -- Ordinal Base')
        entries = re.findall(
            r'^[ \t]*\[\s*\d+\] \+base\[\s*(\d+)\] +([0-9a-fA-F]+) +([^\n]+)$',
            address_table.split('\n\n', 1)[0], re.MULTILINE)
        occupied = {int(ordinal) for ordinal, rva, _ in entries if int(rva, 16)}
        expected_ordinals = {ordinal for _, ordinal in expected}
        if (actual != expected or occupied != expected_ordinals
                or any(kind.strip() != 'Export RVA' for _, rva, kind in entries if int(rva, 16))):
            raise ValueError(f'{path}: unexpected x86 shader ABI export names or ordinals')
    return imports, names

def stage(destination, objdump, payload, mesa, vkd3d, arch='amd64', mingw_notice=None):
    manifest = {'scope': 'Unsigned compiler source payload; signing changes package hashes', 'files': {}}
    # Validate every source before creating or mutating the destination.
    for name, source in payload.items():
        deps, exports = inspect_dll(source, objdump, arch, name)
        missing = [dep for dep in deps if dep.lower() not in payload
                   and dep.lower() not in SYSTEM and not dep.lower().startswith('api-ms-win-')]
        if missing:
            raise ValueError(f'{name}: unpackaged imports: {missing}')
        required = REQUIRED_EXPORTS.get(name, set())
        missing_exports = required - exports
        if missing_exports:
            raise ValueError(f'{name}: missing shader ABI exports: {sorted(missing_exports)}')
        manifest['files'][name] = {'source': str(source.relative_to(ROOT) if source.is_relative_to(ROOT) else source),
            'sha256': hashlib.sha256(source.read_bytes()).hexdigest(), 'imports': deps,
            'required_exports': sorted(required)}
    notices = [vkd3d / name for name in ('COPYING', 'LICENSE', 'AUTHORS')]
    notices += [mesa / 'docs/license.rst']
    notices += sorted((mesa / 'licenses').rglob('*'))
    notices.append(Path('/usr/share/doc/gcc-mingw-w64-base/copyright'))
    if arch == 'x86':
        if mingw_notice is None or not mingw_notice.is_file():
            raise ValueError('x86 staging requires the matching MinGW-w64 copyright notice')
        notices.append(mingw_notice)
    else:
        notices.append(Path('/usr/share/doc/mingw-w64-x86-64-dev/copyright'))
    sections = ['OSVGPU shader compiler dependency notices\n'
                'Mesa NAK/NIR is built into osvgpu-shader-compiler.dll. '
                'The bridge dynamically links to libvkd3d-shader-1.dll.\n'
                'Source/build instructions and local patches are in windrivers2/tools.\n']
    for path in notices:
        if path.is_file():
            sections.append(f'\n--- {path.name} ---\n' + path.read_text())
    destination.mkdir(parents=True, exist_ok=True)
    for name, source in payload.items():
        shutil.copyfile(source, destination / name)
    (destination / 'osvgpu-compiler-notices.txt').write_text('\n'.join(sections))
    (destination / 'compiler-source-manifest.json').write_text(json.dumps(manifest, indent=2) + '\n')
    print(f'Staged {len(payload)} {arch} compiler DLLs; imports and shader ABI exports verified')

def add_input_arguments(parser):
    parser.add_argument('--objdump')
    parser.add_argument('--standalone', type=Path, nargs=4,
                        metavar=('BUILD_ROOT', 'VKD3D_REPO', 'VKD3D_DLL', 'GCC_RUNTIME_DLL'))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--destination', type=Path, required=True)
    add_input_arguments(parser)
    parser.add_argument('--arch', choices=('amd64', 'x86'), default='amd64')
    parser.add_argument('--mingw-notice', type=Path,
                        help='matching MinGW-w64 copyright file for the x86 runtime')
    args = parser.parse_args()
    if args.arch == 'x86' and not args.standalone:
        parser.error('--arch x86 requires --standalone')
    mingw = 'i686-w64-mingw32' if args.arch == 'x86' else 'x86_64-w64-mingw32'
    gcc_runtime_name = 'libgcc_s_dw2-1.dll' if args.arch == 'x86' else 'libgcc_s_seh-1.dll'
    if args.standalone:
        build, vkd3d, frontend, gcc_runtime = (path.resolve() for path in args.standalone)
        pthread = subprocess.check_output(
            [f'{mingw}-gcc-posix', '-print-file-name=libwinpthread-1.dll'],
            text=True).strip()
        payload = {
            'osvgpu-shader-compiler.dll': build / 'mesa-nak-windows/src/nouveau/compiler/osvgpu-shader-compiler.dll',
            'libvkd3d-shader-1.dll': frontend,
            gcc_runtime_name: gcc_runtime,
            'libwinpthread-1.dll': Path(pthread).resolve(),
        }
        mesa = build / 'mesa-source'
    else:
        payload = PAYLOAD
        mesa = ROOT.parent / 'vendor/windrivers2-mesa'
        vkd3d = ROOT.parent / 'vendor/windrivers2-vkd3d'
    stage(args.destination, args.objdump or f'{mingw}-objdump', payload, mesa, vkd3d,
          args.arch, args.mingw_notice)
