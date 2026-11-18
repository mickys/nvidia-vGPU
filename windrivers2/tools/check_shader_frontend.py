#!/usr/bin/env python3
"""Check real SM4 frontend fixtures; this does not exercise a GPU draw."""
import argparse
import ctypes
import hashlib
import json
from pathlib import Path
import struct
import subprocess


def run(args):
    subprocess.run([str(x) for x in args], check=True)


def shader_tokens(blob):
    if len(blob) < 32 or blob[:4] != b'DXBC':
        raise ValueError('Missing DXBC header')
    total, sections = struct.unpack_from('<II', blob, 24)
    if total != len(blob) or sections > (len(blob) - 32) // 4:
        raise ValueError('Invalid DXBC size/table')
    for i in range(sections):
        offset, = struct.unpack_from('<I', blob, 32 + 4 * i)
        if offset > len(blob) - 8:
            raise ValueError('Invalid section offset')
        tag, size = struct.unpack_from('<4sI', blob, offset)
        if size > len(blob) - offset - 8:
            raise ValueError('Invalid section size')
        if tag in (b'SHDR', b'SHEX'):
            if size % 4:
                raise ValueError('Unaligned shader tokens')
            return blob[offset + 8:offset + 8 + size]
    raise ValueError('Missing shader program')


def main():
    root = Path(__file__).resolve().parents[1]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--compiler', type=Path,
                        default=root / 'build/vkd3d-host/vkd3d-compiler')
    parser.add_argument('--spirv-val', default='spirv-val')
    parser.add_argument('--cc', default='cc')
    parser.add_argument('--nak-probe', type=Path, help='Optional offline SM89 compiler probe')
    args = parser.parse_args()
    output = root / 'build/shader-fixtures'
    output.mkdir(parents=True, exist_ok=True)
    library = output / 'libshader-validation.so'
    run([args.cc, '-std=c11', '-Wall', '-Wextra', '-Werror', '-shared', '-fPIC',
         '-I' + str(root / 'include'), root / 'src/shader.c', '-o', library])
    validate = ctypes.CDLL(str(library)).osvgpu_shader_validate
    word = ctypes.c_uint32
    validate.argtypes = [ctypes.POINTER(word), ctypes.c_size_t,
                         ctypes.POINTER(word), ctypes.POINTER(word)]
    validate.restype = ctypes.c_int
    manifest = {'scope': 'SM4 frontend only; no native shader or GPU execution', 'shaders': []}
    source = root / 'tests/shaders/colour.hlsl'
    for name, expected_stage in [('vs', 1), ('ps', 0)]:
        dxbc = output / ('colour.' + name + '.dxbc')
        spirv = output / ('colour.' + name + '.spv')
        run([args.compiler, '-x', 'hlsl', '-b', 'dxbc-tpf', '-p', name + '_4_0',
             '-e', name + '_main', source, '-o', dxbc])
        code = shader_tokens(dxbc.read_bytes())
        words = (word * (len(code) // 4)).from_buffer_copy(code)
        stage, count = word(), word()
        if validate(words, len(words), ctypes.byref(stage), ctypes.byref(count)) != 0:
            raise RuntimeError('UMD parser rejected compiled ' + name)
        if stage.value != expected_stage or count.value != len(words):
            raise RuntimeError('Unexpected stage/length: ' + name)
        run([args.compiler, '-x', 'dxbc-tpf', '-b', 'spirv-binary', dxbc, '-o', spirv])
        run([args.spirv_val, '--target-env', 'vulkan1.0', spirv])
        record = {'stage': name, 'dwords': count.value,
            'dxbc_sha256': hashlib.sha256(dxbc.read_bytes()).hexdigest(),
            'spirv_sha256': hashlib.sha256(spirv.read_bytes()).hexdigest()}
        if args.nak_probe:
            native = output / ('colour.' + name + '.code')
            header = output / ('colour.' + name + '.sph')
            result = subprocess.run([str(args.nak_probe), name, str(spirv),
                str(native), str(header)], check=True, text=True, capture_output=True)
            (output / ('colour.' + name + '.asm.txt')).write_text(result.stderr)
            info = json.loads(result.stdout)
            if info['sm'] != 89 or info['stage'] != name or not info['code_bytes']:
                raise RuntimeError('Unexpected native target/stage')
            if native.stat().st_size != info['code_bytes'] or native.stat().st_size % 16:
                raise RuntimeError('Invalid native code size')
            if header.stat().st_size != 128 or info['sph_bytes'] != 128:
                raise RuntimeError('Invalid native shader header size')
            record['native'] = info
            record['code_sha256'] = hashlib.sha256(native.read_bytes()).hexdigest()
            record['sph_sha256'] = hashlib.sha256(header.read_bytes()).hexdigest()
            manifest['scope'] = 'Frontend and offline native compilation; no GPU execution'
        manifest['shaders'].append(record)
    (output / 'frontend-check.json').write_text(json.dumps(manifest, indent=2) + '\n')
    print(json.dumps(manifest, indent=2))


if __name__ == '__main__':
    main()
