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
PAYLOAD = {
    'osvgpu-shader-compiler.dll': ROOT / 'build/mesa-nak-windows/src/nouveau/compiler/osvgpu-shader-compiler.dll',
    'libvkd3d-shader-1.dll': ROOT / 'build/vkd3d-windows/.libs/libvkd3d-shader-1.dll',
    'libgcc_s_seh-1.dll': ROOT / 'build/vkd3d-windows/.libs/libgcc_s_seh-1.dll',
    'libwinpthread-1.dll': ROOT / 'build/mesa-nak-windows/src/nouveau/compiler/libwinpthread-1.dll',
}

def imports(path, objdump):
    output = subprocess.check_output([objdump, '-p', str(path)], text=True)
    if 'file format pei-x86-64' not in output:
        raise ValueError(f'not an amd64 PE payload: {path}')
    return sorted(set(re.findall(r'DLL Name:\s*(\S+)', output)))

def stage(destination, objdump):
    manifest = {'scope': 'Unsigned compiler source payload; signing changes package hashes', 'files': {}}
    # Validate every source before creating or mutating the destination.
    for name, source in PAYLOAD.items():
        deps = imports(source, objdump)
        missing = [dep for dep in deps if dep.lower() not in PAYLOAD
                   and dep.lower() not in SYSTEM and not dep.lower().startswith('api-ms-win-')]
        if missing:
            raise ValueError(f'{name}: unpackaged imports: {missing}')
        manifest['files'][name] = {'source': str(source.relative_to(ROOT)),
            'sha256': hashlib.sha256(source.read_bytes()).hexdigest(), 'imports': deps}
    vendor = ROOT.parent / 'vendor'
    notices = [vendor / 'windrivers2-vkd3d' / name for name in ('COPYING', 'LICENSE', 'AUTHORS')]
    notices += [vendor / 'windrivers2-mesa/docs/license.rst']
    notices += sorted((vendor / 'windrivers2-mesa/licenses').rglob('*'))
    notices += [Path('/usr/share/doc/gcc-mingw-w64-x86-64-win32-runtime/copyright'),
                Path('/usr/share/doc/mingw-w64-x86-64-dev/copyright')]
    sections = ['OSVGPU shader compiler dependency notices\n'
                'Mesa NAK/NIR and vkd3d are dynamically linked through the project bridge.\n'
                'Source/build instructions and local patches are in windrivers2/tools.\n']
    for path in notices:
        if path.is_file():
            sections.append(f'\n--- {path.name} ---\n' + path.read_text())
    destination.mkdir(parents=True, exist_ok=True)
    for name, source in PAYLOAD.items():
        shutil.copyfile(source, destination / name)
    (destination / 'osvgpu-compiler-notices.txt').write_text('\n'.join(sections))
    (destination / 'compiler-source-manifest.json').write_text(json.dumps(manifest, indent=2) + '\n')
    print(f'Staged {len(PAYLOAD)} amd64 compiler DLLs; import closure complete')

if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--destination', type=Path, required=True)
    parser.add_argument('--objdump', default='x86_64-w64-mingw32-objdump')
    args = parser.parse_args()
    stage(args.destination, args.objdump)
