#!/usr/bin/env python3
"""Generate matching Windows driver VERSIONINFO from the authored INF.

Windows components use the INF's calendar release version. ProductVersion
keeps the experimental project's 0.1 ABI and the same build identifier.
"""
import argparse
from pathlib import Path
import re

parser = argparse.ArgumentParser()
parser.add_argument('--inf', required=True, type=Path)
parser.add_argument('--kind', required=True, choices=('kmd', 'umd', 'wgl'))
parser.add_argument('--output', required=True, type=Path)
args = parser.parse_args()
match = re.search(r'^DriverVer\s*=\s*[^,\r\n]+,\s*(\d+)\.(\d+)\.(\d+)\.(\d+)\s*$',
                  args.inf.read_text(), re.MULTILINE | re.IGNORECASE)
if not match:
    parser.error('INF must declare a four-component DriverVer')
version = tuple(map(int, match.groups()))
if any(value > 65535 for value in version):
    parser.error('Windows version components must fit unsigned 16-bit fields')
file_version = '.'.join(map(str, version))
product = (0, 1, 0, version[-1])
product_version = '.'.join(map(str, product))
filename, description = {
    'kmd': ('osvgpu-wddm.sys', 'OSVGPU experimental WDDM miniport'),
    'umd': ('osvgpu-wddm-umd.dll', 'OSVGPU experimental Direct3D UMD'),
    'wgl': ('osvgpu-gl-icd.dll', 'OSVGPU experimental OpenGL ICD'),
}[args.kind]
file_type = 'VFT_DRV' if args.kind == 'kmd' else 'VFT_DLL'
subtype = 'VFT2_DRV_DISPLAY' if args.kind == 'kmd' else 'VFT2_UNKNOWN'
text = f'''// Generated from the project's INF; do not edit build output.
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
args.output.parent.mkdir(parents=True, exist_ok=True)
args.output.write_text(text)
