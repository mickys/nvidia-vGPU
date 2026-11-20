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
    'osvgpu-shader-compiler.dll': {'osvgpu_compiler_compile', 'osvgpu_compiler_free'},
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

def inspect_dll(path, objdump):
    output = subprocess.check_output([objdump, '-p', str(path)], text=True)
    if 'file format pei-x86-64' not in output:
        raise ValueError(f'not an amd64 PE payload: {path}')
    imports = sorted(set(re.findall(r'DLL Name:\s*(\S+)', output)))
    _, _, export_table = output.partition('[Ordinal/Name Pointer] Table')
    exports = set(re.findall(r'^[ \t]*\[\s*\d+\][^\n]*[ \t](\w+)[ \t]*$',
                             export_table.split('\n\n', 1)[0], re.MULTILINE))
    return imports, exports

def stage(destination, objdump, payload, mesa, vkd3d):
    manifest = {'scope': 'Unsigned compiler source payload; signing changes package hashes', 'files': {}}
    # Validate every source before creating or mutating the destination.
    for name, source in payload.items():
        deps, exports = inspect_dll(source, objdump)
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
    notices += [Path('/usr/share/doc/gcc-mingw-w64-base/copyright'),
                Path('/usr/share/doc/mingw-w64-x86-64-dev/copyright')]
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
    print(f'Staged {len(payload)} amd64 compiler DLLs; imports and shader ABI exports verified')

def add_input_arguments(parser):
    parser.add_argument('--objdump', default='x86_64-w64-mingw32-objdump')
    parser.add_argument('--standalone', type=Path, nargs=4,
                        metavar=('BUILD_ROOT', 'VKD3D_REPO', 'VKD3D_DLL', 'GCC_RUNTIME_DLL'))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--destination', type=Path, required=True)
    add_input_arguments(parser)
    args = parser.parse_args()
    if args.standalone:
        build, vkd3d, frontend, gcc_runtime = (path.resolve() for path in args.standalone)
        pthread = subprocess.check_output(
            ['x86_64-w64-mingw32-gcc-posix', '-print-file-name=libwinpthread-1.dll'],
            text=True).strip()
        payload = {
            'osvgpu-shader-compiler.dll': build / 'mesa-nak-windows/src/nouveau/compiler/osvgpu-shader-compiler.dll',
            'libvkd3d-shader-1.dll': frontend,
            'libgcc_s_seh-1.dll': gcc_runtime,
            'libwinpthread-1.dll': Path(pthread).resolve(),
        }
        mesa = build / 'mesa-source'
    else:
        payload = PAYLOAD
        mesa = ROOT.parent / 'vendor/windrivers2-mesa'
        vkd3d = ROOT.parent / 'vendor/windrivers2-vkd3d'
    stage(args.destination, args.objdump, payload, mesa, vkd3d)
