#!/usr/bin/env python3
"""Create an unsigned dual-bitness WDDM draft from prepared package inputs."""
import argparse
from pathlib import Path
import shutil
import subprocess
from tempfile import TemporaryDirectory

from check_umd_exports import check
from check_wddm_media import required_files
from check_wddm_version import check_version
from package_wddm_release import publish
from stage_shader_compiler import REQUIRED_EXPORTS, SYSTEM, inspect_dll


INF = Path(__file__).resolve().parents[1] / 'src/kmd/osvgpu-wddm.inf'
UMD = 'osvgpu-wddm-umd.dll'
COMPILER = 'osvgpu-shader-compiler.dll'
NAMES = {
    UMD: 'osvgpu-wddm-umd32.dll',
    COMPILER: 'osvgpu-shader-compil32.dll',
    'libvkd3d-shader-1.dll': 'libvkd3d-x86-1.dll',
    'libgcc_s_dw2-1.dll': 'libgcc_s_dw2-1.dll',
    'libwinpthread-1.dll': 'libwinpthread32.dll',
    'osvgpu-compiler-notices.txt': 'osvgpu-compiler-notices-x86.txt',
}
HELPERS = ('osvgpu-graphics-clear-test.exe', 'osvgpu-d3d10-clear-test.exe',
           'osvgpu-d3d10-present-test.exe')
CAT = 'osvgpu-wddm.cat'


def wow64_inf():
    files = '\n'.join(NAMES.values())
    sources = '\n'.join(f'{name}=1,wow64' for name in NAMES.values())
    registration = ','.join([f'"%13%\\wow64\\{NAMES[UMD]}"'] * 4)
    source = INF.read_text(encoding='ascii')
    def replace_once(old, new):
        nonlocal source
        if source.count(old) != 1:
            raise ValueError(f'unsupported stock INF layout: {old!r}')
        source = source.replace(old, new)

    replace_once('OsVgpuUmd.Files=13\n',
                            'OsVgpuUmd.Files=13\nOsVgpuWow.Files=13,wow64\n')
    replace_once('[Manufacturer]', f'{sources}\n\n[Manufacturer]')
    replace_once('CopyFiles=OsVgpu.Files,OsVgpuUmd.Files',
                            'CopyFiles=OsVgpu.Files,OsVgpuUmd.Files,OsVgpuWow.Files')
    replace_once('\nDelReg=OsVgpu.ObsoleteSoftware\n', '\n')
    before, _, tail = source.partition('; This package provides an amd64 UMD only.')
    _, separator, strings = tail.partition('[Strings]')
    if not separator:
        raise ValueError('unsupported stock INF registry sections')
    return (before.rstrip() + f'\nHKR,,UserModeDriverNameWoW,%REG_MULTI_SZ%,{registration}\n\n'
            f'[OsVgpuWow.Files]\n{files}\n\n[Strings]{strings}')


def replace_name(data, old, new, encoding, path):
    old_bytes = (old + '\0').encode(encoding)
    new_bytes = (new + '\0').encode(encoding)
    if len(new_bytes) > len(old_bytes) or old_bytes not in data:
        raise ValueError(f'{path}: cannot bind {old} to {new}')
    # Keep RVAs and section sizes unchanged. The source DLLs are unsigned
    # and the changed imports and UMD exports are verified before publication.
    return data.replace(old_bytes, new_bytes.ljust(len(old_bytes), b'\0'))


def check_closure(path, objdump, arch, name, allowed):
    imports, exports = inspect_dll(path, objdump, arch, name)
    missing = set(map(str.lower, imports)) - allowed - SYSTEM - {'advapi32.dll'}
    missing = {dll for dll in missing if not dll.startswith('api-ms-win-')}
    if missing or REQUIRED_EXPORTS.get(name, set()) - exports:
        raise ValueError(f'{path}: invalid {arch} import closure or exports: {sorted(missing)}')
    return set(map(str.lower, imports))


def prepare(native, x86, output, objdump, catgen, mingw_notice, windres="x86_64-w64-mingw32-windres"):
    if output.exists():
        raise ValueError(f'destination already exists: {output}')
    if (native / INF.name).read_bytes() != INF.read_bytes():
        raise ValueError('expected the stock amd64 INF')
    notice = mingw_notice.read_bytes()
    if not notice.strip():
        raise ValueError('expected the matching x86 MinGW-w64 copyright notice')
    native_files = required_files(INF) - {INF.name, CAT}
    native_dlls = {name for name in native_files if name.endswith('.dll')}
    for name in sorted(native_dlls):
        check_closure(native / name, objdump, 'amd64', name, native_dlls)
    check(native / UMD)
    check(x86 / UMD, 'WoW64 UMD')
    x86_dlls = {name for name in NAMES if name.endswith('.dll')}
    payload = {}
    expected_imports = {}
    for name, target in NAMES.items():
        path = x86 / name
        data = path.read_bytes()
        if name in x86_dlls:
            imports = check_closure(path, objdump, 'x86', name, x86_dlls)
            headers = subprocess.check_output([objdump, '-p', str(path)], text=True)
            if 'Entry 4 00000000 00000000 Security Directory' not in headers:
                raise ValueError(f'{path}: expected unsigned x86 input')
            expected_imports[target] = {NAMES.get(dll, dll) for dll in imports}
            for dll in sorted(imports & NAMES.keys()):
                if dll != NAMES[dll]:
                    data = replace_name(data, dll, NAMES[dll], 'ascii', path)
        if name == UMD:
            data = replace_name(data, COMPILER, NAMES[COMPILER], 'utf-16le', path)
        if name.endswith('.txt'):
            data += b'\n--- x86 MinGW-w64 copyright ---\n' + notice
        payload[target] = data

    destination = output.absolute()
    with TemporaryDirectory(prefix='.wddm-wow64-', dir=destination.parent) as scratch:
        output = Path(scratch) / 'draft'
        output.mkdir()
        wow = output / 'wow64'
        wow.mkdir()
        for name in sorted(native_files | set(HELPERS)):
            shutil.copyfile(native / name, output / name)
        original_names = {target: name for name, target in NAMES.items()}
        for name, data in payload.items():
            path = wow / name
            path.write_bytes(data)
            if name in expected_imports:
                original = original_names[name]
                imports = check_closure(path, objdump, 'x86', original,
                                        {NAMES[dll] for dll in x86_dlls})
                if imports != expected_imports[name]:
                    raise ValueError(f'{path}: rebinding changed unexpected imports')
        check(wow / NAMES[UMD], 'WoW64 UMD')
        (output / INF.name).write_text(wow64_inf(), encoding='ascii')
        check_version(output / INF.name, output / "osvgpu-wddm.sys", windres)
        members = sorted((required_files(output / INF.name) - {CAT}) | set(HELPERS))
        subprocess.run([str(catgen.resolve()), '-o', CAT + '.unsigned',
                        '-h', r'PCI\VEN_10DE&DEV_26B1&SUBSYS_170E10DE',
                        '-O', '_v100_X64_24H2', '-A', '2:10.0', *members],
                       cwd=output, check=True)

        publish(output, destination)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('native', 'x86', 'output', 'catgen'):
        parser.add_argument('--' + name, type=Path, required=True)
    parser.add_argument('--mingw-notice', type=Path, required=True)
    parser.add_argument('--objdump', default='objdump')
    parser.add_argument('--windres', default='x86_64-w64-mingw32-windres')
    args = parser.parse_args()
    try:
        prepare(**vars(args))
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        parser.exit(1, f'{parser.prog}: {error}\n')


if __name__ == '__main__':
    main()
