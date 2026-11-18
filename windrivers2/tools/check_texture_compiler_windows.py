#!/usr/bin/env python3
"""Compare Windows/Wine texture compiler output with the host bridge fixture."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
# Isolated local dependencies; never mutate a signed package or guest.
work = Path(tempfile.mkdtemp(prefix='texture-abi2-', dir=root/'tmp'))
base = root/'build/mesa-nak-windows/src/nouveau/compiler'
for name in ['osvgpu-shader-compiler.dll', 'libgcc_s_seh-1.dll', 'libwinpthread-1.dll']:
    shutil.copy2(base/name, work/name)
shutil.copy2(root/'build/vkd3d-windows/.libs/libvkd3d-shader-1.dll', work/'libvkd3d-shader-1.dll')
def win(path):
    return 'Z:' + str(path).replace('/', '\\')
env = dict(os.environ, WINEDEBUG='-all', WINEPREFIX=str(root/'build/wine-compiler'))
fixture = root/'build/shader-fixtures'
for stage, option in [('ps', '--texture-t3-s5'), ('vs', '--cb-mask=0')]:
    result = subprocess.run([
        'wine', str(root/'build/compiler-abi-probe.exe'),
        win(work/'osvgpu-shader-compiler.dll'), win(fixture/('textured-draw.'+stage+'.dxbc')),
        win(work/(stage+'.code')), win(work/(stage+'.sph')), option,
    ], env=env, capture_output=True, text=True)
    (work/(stage+'-probe.txt')).write_text(result.stdout + result.stderr)
    print(result.stdout, end='')
    result.check_returncode()
    for suffix in ['code', 'sph']:
        if (work/(stage+'.'+suffix)).read_bytes() != (fixture/('textured-draw.'+stage+'.'+suffix)).read_bytes():
            raise RuntimeError('Host/Windows mismatch: '+stage+'.'+suffix)
result = subprocess.run([
    'wine', str(root/'build/compiler-abi-probe.exe'),
    win(work/'osvgpu-shader-compiler.dll'), win(fixture/'vertex-id.vs.dxbc'),
    win(work/'unsupported.code'), win(work/'unsupported.sph'), '--expect-unsupported',
], env=env, capture_output=True, text=True)
(work/'vertex-id-rejection.txt').write_text(result.stdout + result.stderr)
print(result.stdout, end='')
result.check_returncode()
print('PASS: both probe stages byte-identical; unsupported vertex ID rejects; evidence', work)
