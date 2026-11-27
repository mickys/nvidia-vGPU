#!/usr/bin/env python3
"""Generate matching Windows driver VERSIONINFO from the authored INF.

Windows components use the INF's calendar release version. ProductVersion
keeps the experimental project's 0.1 ABI and the same build identifier.
"""
import argparse
from pathlib import Path
import re

DRIVER_VER = re.compile(
    r'^([ \t]*DriverVer[ \t]*=[ \t]*)([^,\r\n]+),[ \t]*(\d+)\.(\d+)\.(\d+)\.(\d+)[ \t]*(?=\r?$)',
    re.MULTILINE | re.IGNORECASE,
)


def inf_file_version(text):
    matches = list(DRIVER_VER.finditer(text))
    if len(matches) != 1:
        raise ValueError('INF must declare exactly one four-component DriverVer')
    version = tuple(map(int, matches[0].groups()[2:]))
    if any(value > 65535 for value in version):
        raise ValueError('Windows version components must fit unsigned 16-bit fields')
    return version


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--inf', required=True, type=Path)
    parser.add_argument('--kind', required=True, choices=('kmd', 'umd', 'wgl', 'inf'))
    parser.add_argument('--driver-ver', help='Override the INF DriverVer as date,a.b.c.d')
    parser.add_argument('--output', required=True, type=Path)
    args = parser.parse_args()
    # Decode without translating line endings so release packaging can check
    # the default staged INF byte-for-byte against the authored input.
    inf = args.inf.read_bytes().decode('utf-8')
    try:
        version = inf_file_version(inf)
        if args.driver_ver is not None:
            if args.kind != 'inf':
                raise ValueError('--driver-ver requires --kind inf')
            if not re.fullmatch(r'\d{1,2}/\d{1,2}/\d{4},\d+\.\d+\.\d+\.\d+', args.driver_ver):
                raise ValueError('expected DriverVer as date,a.b.c.d')
            inf = DRIVER_VER.sub(lambda match: match[1] + args.driver_ver, inf)
            version = inf_file_version(inf)
    except ValueError as error:
        parser.error(str(error))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    if args.kind == 'inf':
        args.output.write_bytes(inf.encode('utf-8'))
        return
    args.output.write_text(resource_script(args.kind, version))


def resource_script(kind, version):
    file_version = '.'.join(map(str, version))
    product = (0, 1, 0, version[-1])
    product_version = '.'.join(map(str, product))
    filename, description = {
        'kmd': ('osvgpu-wddm.sys', 'OSVGPU experimental WDDM miniport'),
        'umd': ('osvgpu-wddm-umd.dll', 'OSVGPU experimental Direct3D UMD'),
        'wgl': ('osvgpu-gl-icd.dll', 'OSVGPU experimental OpenGL ICD'),
    }[kind]
    file_type = 'VFT_DRV' if kind == 'kmd' else 'VFT_DLL'
    subtype = 'VFT2_DRV_DISPLAY' if kind == 'kmd' else 'VFT2_UNKNOWN'
    return f'''// Generated from the project's INF; do not edit build output.
#include <winres.h>
1 VERSIONINFO
 FILEVERSION {','.join(map(str, version))}
 PRODUCTVERSION {','.join(map(str, product))}
 FILEFLAGSMASK VS_FFI_FILEFLAGSMASK
 FILEFLAGS VS_FF_PRERELEASE
 FILEOS VOS_NT_WINDOWS32
 FILETYPE {file_type}
 FILESUBTYPE {subtype}
BEGIN
 BLOCK "StringFileInfo"
 BEGIN
  BLOCK "040904b0"
  BEGIN
   VALUE "CompanyName", "OSVGPU contributors\\0"
   VALUE "FileDescription", "{description}\\0"
   VALUE "FileVersion", "{file_version}\\0"
   VALUE "InternalName", "{filename}\\0"
   VALUE "OriginalFilename", "{filename}\\0"
   VALUE "ProductName", "Open-source vGPU (experimental)\\0"
   VALUE "ProductVersion", "{product_version}\\0"
  END
 END
 BLOCK "VarFileInfo"
 BEGIN
  VALUE "Translation", 0x0409, 1200
 END
END
'''


if __name__ == '__main__':
    main()
