#!/bin/sh
# Use the ordinary package validator for the selected DLL and its dependencies.
set -eu
dest=$(realpath "$1")
overlay=$(realpath -m "$2/payload")
payload=$(realpath "$3")
tool=$4
case "$tool" in /*) ;; */*) tool="$PWD/$tool" ;; esac
shift 4
if [ "$#" -eq 0 ]; then
    mesa=$(realpath ../vendor/windrivers2-mesa)
    set -- --standalone build ../vendor/windrivers2-vkd3d \
        build/vkd3d-windows/.libs/libvkd3d-shader-1.dll build/vkd3d-windows/.libs/libgcc_s_seh-1.dll
fi
[ "$#" -eq 5 ] && [ "$1" = --standalone ] || exit 2
mesa=${mesa:-$(realpath "$2/mesa-source")}
vkd3d=$(realpath "$3")
frontend=$(realpath "$4")
gcc=$(realpath "$5")
compiler="$overlay/mesa-nak-windows/src/nouveau/compiler"
mkdir -p "$compiler"
mkdir -p "$overlay/mesa-source/docs"
cp --no-preserve=mode "$mesa/docs/license.rst" "$overlay/mesa-source/docs/"
cp -R --no-preserve=mode "$mesa/licenses" "$overlay/mesa-source/"
cp "$payload" "$compiler/osvgpu-shader-compiler.dll"
cd "$overlay"
"$tool" stage-shader-compiler "$dest" --standalone . "$vkd3d" "$frontend" "$gcc"
cmp "$compiler/osvgpu-shader-compiler.dll" "$dest/osvgpu-shader-compiler.dll"
