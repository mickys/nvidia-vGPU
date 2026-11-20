#!/usr/bin/env bash
set -euo pipefail

if [[ $# != 5 ]]; then
    echo "Usage: $0 SDK_GIT DIRECTXMATH_GIT LEGACY_EVIDENCE QUALIFICATION_ARTIFACTS NEW_OUTPUT" >&2
    exit 2
fi

umask 077
unset CDPATH
tools=$(cd -- "$(dirname -- "$0")" && pwd)
sdk=$(realpath -e -- "$1")
math=$(realpath -e -- "$2")
legacy=$(realpath -e -- "$3")
rounds=$(realpath -e -- "$4")
destination_parent=$(realpath -e -- "$(dirname -- "$5")")
destination="$destination_parent/$(basename -- "$5")"
if [[ -e "$destination" || -L "$destination" ]]; then
    printf 'Output already exists: %s\n' "$destination" >&2
    exit 1
fi

# Keep incomplete builds out of the requested path, even after a hard kill.
output=$(mktemp -d -- "$destination_parent/.tutorial07-build.XXXXXXXXXX")
trap 'rm -rf -- "$output"' EXIT
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM
cd -- "$output"
export TMPDIR="$PWD" SOURCE_DATE_EPOCH=0 LC_ALL=C

sdk_pin=1ad8f0f6a3e4d9be7e54ca52640ac12b6565ab0c
math_pin=6ac6a3c51d4d99237656f22486ae5177c14c565d
sample=Direct3D11Tutorials/Tutorial07
# Disallow lazy fetching even if a supplied repository is a partial clone.
export GIT_NO_LAZY_FETCH=1 GIT_NO_REPLACE_OBJECTS=1
mkdir sample math retained base
for name in Tutorial07.cpp Tutorial07.rc Resource.h directx.ico DDSTextureLoader.cpp DDSTextureLoader.h Tutorial07.fxh seafloor.dds; do
    git -C "$sdk" show "$sdk_pin:$sample/$name" > "sample/$name"
done
git -C "$sdk" show "$sdk_pin:LICENSE" > sample/LICENSE
# Read pinned blobs directly so local export attributes cannot alter them.
git -C "$math" ls-tree -r --name-only -z "$math_pin" -- Inc LICENSE |
    while IFS= read -r -d '' name; do
        mkdir -p -- "math/$(dirname -- "$name")"
        git -C "$math" show "$math_pin:$name" > "math/$name"
    done

cp -- "$legacy/g02-344/Tutorial07-instrumentation.diff" \
    "$legacy/g02-345-output/Tutorial07-placement.diff" \
    "$legacy/g02-345-output/placement.h" "$legacy/g02-345-output/followup/staging.h" \
    "$rounds/G01-round46/paired-capture.patch" "$rounds/G01-round47/adapt.py" \
    "$rounds/G01-round51/phase-markers.patch" "$rounds/G01-round51/inject.py" retained/
sha256sum --check --strict "$tools/patches/tutorial07-paired-retained.sha256"

sed 's/\r$//' sample/Tutorial07.cpp > base/Tutorial07.cpp
sed -i 's/"resource\.h"/"Resource.h"/' sample/Tutorial07.rc
cp -- retained/{placement.h,staging.h} base/
(
    cd base
    patch --forward --batch --fuzz=0 Tutorial07.cpp < ../retained/Tutorial07-instrumentation.diff
    patch --forward --batch --fuzz=0 Tutorial07.cpp < ../retained/Tutorial07-placement.diff
    patch --forward --batch --fuzz=0 -p1 < "$tools/patches/tutorial07-round46-readback-base.patch"
    mv Tutorial07.cpp readback.cpp
    printf '%s  readback.cpp\n' 06304a392dd7a26c673e74b78381fd8f7088e42c437d8aad1eff57bf283af2ce | sha256sum --check
    patch --forward --batch --fuzz=0 -p1 < ../retained/paired-capture.patch
)
cp -r -- base native
patch -d native --forward --batch --fuzz=0 -p1 < retained/phase-markers.patch

x86_64-w64-mingw32-g++ --version
x86_64-w64-mingw32-ld --version
x86_64-w64-mingw32-windres --version
(cd sample && x86_64-w64-mingw32-windres -O coff Tutorial07.rc Tutorial07.res)
sha256sum sample/Tutorial07.res

build() (
    cd "$1"
    # DirectXMath and the DDS loader embed __FILE__ in their assertions.
    math_label=/root/.t3/qualification-artifacts/G01-round51/software/math-input
    if [[ "$1" == base ]]; then
        math_label=/tmp/g02-dxmath-344/Inc
    fi
    x86_64-w64-mingw32-g++ -O2 -std=c++17 -municode -DUNICODE -D_UNICODE \
        "-fmacro-prefix-map=$output/math/Inc=$math_label" \
        "-fmacro-prefix-map=$output/sample=/mnt/data/g02-344" \
        -I"$output/sample" -I"$output/math/Inc" -static -Wl,--no-insert-timestamp -o "$2" \
        readback.cpp "$output/sample/DDSTextureLoader.cpp" "$output/sample/Tutorial07.res" \
        -ld3d11 -ld3dcompiler -ldxgi -ldxguid -luuid -ldwmapi -lgdi32
)
build base paired-capture.exe
build native paired-capture.exe

mkdir wine-clean
cp -- native/{readback.cpp,placement.h,staging.h} wine-clean/
(cd wine-clean && python3 ../retained/adapt.py)
build wine-clean wine-clean.exe
mkdir wine-interrupt wine-base-interrupt
cp -- wine-clean/{readback.cpp,placement.h,staging.h} wine-interrupt/
cp -- base/{readback.cpp,placement.h,staging.h} wine-base-interrupt/
(cd wine-base-interrupt && python3 ../retained/adapt.py)
for directory in wine-base-interrupt wine-interrupt; do
    (cd "$directory" && python3 ../retained/inject.py)
    build "$directory" wine-interrupt.exe
done

sha256sum base/paired-capture.exe native/paired-capture.exe wine-clean/wine-clean.exe \
    wine-base-interrupt/wine-interrupt.exe wine-interrupt/wine-interrupt.exe

# Refuse a destination that appeared during the build, including an empty directory.
mv -T --no-copy --update=none-fail -- "$output" "$destination"
trap - EXIT
