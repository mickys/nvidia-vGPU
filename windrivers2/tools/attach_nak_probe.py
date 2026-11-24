#!/usr/bin/env python3
"""Attach the authored offline probe to an ignored Mesa scratch source tree."""
import argparse
from pathlib import Path

root = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('mesa_source', type=Path)
args = parser.parse_args()
source = args.mesa_source.resolve()
# This helper only modifies the designated vendor copy, never another lane.
expected = root.parent / 'vendor/windrivers2-mesa'
if source != expected.resolve():
    raise SystemExit('Use the dedicated vendor/windrivers2-mesa scratch copy')
path = source / 'src/nouveau/compiler/meson.build'
marker = '# OSVGPU offline compiler probe'
text = path.read_text()
if marker not in text:
    probe = str(root / 'tools/nak_shader_probe.c')
    if "'" in probe:
        raise SystemExit('Unsupported quote in workspace path')
    text += "\n" + marker + "\nexecutable('osvgpu-nak-probe',\n"
    text += "  files('" + probe + "'),\n"
    text += "  include_directories : [inc_include, inc_src],\n"
    text += "  dependencies : [idep_nak, idep_vtn, idep_nir, idep_compiler, idep_mesautil, idep_nvidia_headers],\n"
    text += "  link_language : 'cpp', install : false)\n"
    path.write_text(text)
print(path)
bridge_marker = '# OSVGPU in-process compiler bridge'
text = path.read_text()
if bridge_marker in text:
    text = text.split(bridge_marker, 1)[0].rstrip() + '\n'
if True:
    own_include = str(root / 'include')
    bridge_source = str(root / 'src/compiler/compiler.c')
    bridge_exports = str(root / 'src/compiler/compiler.def')
    framing_source = str(root / 'src/shader.c')
    frontend = str(root.parent / 'vendor/windrivers2-vkd3d/include')
    host_lib = str(root / 'build/vkd3d-host/.libs')
    windows_lib = str(root / 'build/vkd3d-windows/.libs')
    text += '\n' + bridge_marker + '\n'
    text += "osvgpu_frontend_dir = host_machine.system() == 'windows' ? '" + windows_lib + "' : '" + host_lib + "'\n"
    text += "osvgpu_frontend_dep = cc.find_library('vkd3d-shader', dirs : [osvgpu_frontend_dir])\n"
    text += "shared_library('osvgpu-shader-compiler', files('" + bridge_source + "', '" + framing_source + "'),\n"
    text += "  include_directories : [inc_include, inc_src, include_directories('" + own_include + "', '" + frontend + "')],\n"
    text += "  dependencies : [idep_nak, idep_vtn, idep_nir, idep_compiler, idep_mesautil, idep_nvidia_headers, osvgpu_frontend_dep],\n"
    text += "  kwargs : host_machine.system() == 'windows' ? {'vs_module_defs' : '" + bridge_exports + "'} : {},\n"
    text += "  c_args : ['-DOSVGPU_COMPILER_BUILD=1'], name_prefix : host_machine.system() == 'windows' ? '' : 'lib', link_language : 'cpp', install : false)\n"
    path.write_text(text)
