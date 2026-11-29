#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build osvgpu-shader-compiler.dll for a source tree without a Mesa rebuild.

  replay_compiler_build.py <windrivers2 dir> <output dir> <mesa build dir> [-D...]

The Mesa cross-build directory already holds a linked compiler. This compiles
the tree's compiler.c and shader.c with that build's recorded flags and repeats
its link line, so only the project's two sources are rebuilt. The output
directory must exist; nothing is written to the Mesa build directory."""
from pathlib import Path
import re
import shlex
import subprocess
import sys

if len(sys.argv) < 4:
    sys.exit(__doc__)
source, run, build = (Path(a).resolve() for a in sys.argv[1:4])
defines = sys.argv[4:]  # extra -D switches of the scoped build
ninja = (build / 'build.ninja').read_text()
target = 'src/nouveau/compiler/osvgpu-shader-compiler.dll'
old = re.search(r'^build (\S+_compiler.c.obj): c_COMPILER (\S+) ', ninja, re.M)
old_source = Path(old[2]).parents[2]
objects = {}
for name in ['compiler', 'shader']:
    rule = re.search(r'^build (\S+_' + name + r'\.c.obj): c_COMPILER (' + re.escape(str(old_source)) + r'/src/(?:compiler/)?' + name + r'\.c) .*\n(?: .*\n)*? ARGS = (.*)', ninja, re.M)
    assert rule
    obj = run / (name + '.o')
    flags = shlex.split(rule[3].replace(str(old_source), str(source)))
    command = ['x86_64-w64-mingw32-gcc-posix', *flags, *defines, '-Werror', '-o', str(obj),
               '-c', rule[2].replace(str(old_source), str(source))]
    print(shlex.join(command), flush=True)
    subprocess.run(command, cwd=build, check=True)
    objects[rule[1]] = str(obj)
link = re.search(r'^build ' + re.escape(target) + r': cpp_LINKER (.*?) \|.*\n LINK_ARGS = (.*)', ninja, re.M)
assert link
args = shlex.split(link[2].replace(str(old_source), str(source)))
args = [a for a in args if not a.startswith('-Wl,--out-implib=')]
command = ['x86_64-w64-mingw32-g++-posix', '-o', str(run / Path(target).name),
           *(objects.get(a, a) for a in link[1].split()), *args]
print(shlex.join(command), flush=True)
subprocess.run(command, cwd=build, check=True)
