#!/bin/bash
# SPDX-License-Identifier: MIT
# Runs `make umd-sweep` for a source tree: builds its shader compiler, and the
# copy with the private tessellation export, then runs the sweep inside a
# private mount namespace over a read-only Wine tree. Nothing is written outside
# the work directory. See mk/tests/README.md.
set -Eeuo pipefail

usage() {
    cat <<'EOF'
usage: umd_sweep.sh --work <new directory under a tmp/ directory>
                    --wine-base <tree holding usr/lib/wine and usr/share/wine>
                    --mesa-build <Mesa cross-build directory with a linked compiler>
                    --runtime-dlls <directory with libvkd3d-shader-1.dll,
                                    libgcc_s_seh-1.dll, libwinpthread-1.dll>
                    --d3dcompiler <Microsoft's d3dcompiler_47.dll>
                    [--source <windrivers2 directory>]   (default: this one)
                    [--slice <systemd slice>]
                    [-- MAKE_VARIABLE=value ...]         (SDK_UM=... and the like)
Exit status: 0 every run passed; 1 a run failed, or a replay is not in the
sweep; 2 the sweep could not run (usage, a missing input, a build that failed).
Needs root, for the mount namespace.
EOF
}

# Inside the namespace: provide Wine, then run the command.
if [ "${1:-}" = --inside ]; then
    work=$2 base=$3
    shift 3
    [ "$(readlink /proc/self/ns/mnt)" != "$(readlink /proc/1/ns/mnt)" ] ||
        { echo "not in a private mount namespace" >&2; exit 90; }
    mount --make-rprivate /
    mem=$work/mem
    mount -t tmpfs -o size=2G,mode=700 tmpfs "$mem"
    mkdir -p "$mem"/{tmp,prefix,cache,config,data,runuser}
    # A host without Wine has no mount points: add them in an overlay that only
    # this namespace sees, with its writes going to the tmpfs.
    for tree in share lib; do
        mkdir -p "$mem/overlay-$tree"/{up,work}
        mount -t overlay overlay \
            -o "lowerdir=/usr/$tree,upperdir=$mem/overlay-$tree/up,workdir=$mem/overlay-$tree/work" "/usr/$tree"
    done
    for directory in share/wine/nls lib/wine lib/x86_64-linux-gnu/wine; do
        mkdir -p "/usr/$directory"
        mount --bind "$base/usr/$directory" "/usr/$directory"
        mount -o remount,bind,ro "/usr/$directory"
    done
    export TMPDIR=$mem/tmp TMP=$mem/tmp TEMP=$mem/tmp XDG_CACHE_HOME=$mem/cache
    export XDG_CONFIG_HOME=$mem/config XDG_DATA_HOME=$mem/data
    export WINEPREFIX=$mem/prefix WINEARCH=win64 WINEDATADIR=$base/usr/share/wine
    export WINELOADER=$base/usr/lib/wine/wine64 WINESERVER=$base/usr/lib/wine/wineserver64
    export WINEDEBUG=-all WINEDLLOVERRIDES='winemenubuilder.exe=d;mscoree=d;mshtml=d'
    mount --bind "$mem/tmp" /tmp
    mount --bind "$mem/runuser" /run/user
    mkdir -p -m 700 "/run/user/$(id -u)"
    export XDG_RUNTIME_DIR=/run/user/$(id -u)
    mkdir -p "$WINEPREFIX/drive_c/windows/system32"
    cp "$base/usr/lib/x86_64-linux-gnu/wine/x86_64-windows/zlib1.dll" \
        "$WINEPREFIX/drive_c/windows/system32/" 2>/dev/null || true
    trap 'timeout 5s "$WINESERVER" -k || true' EXIT
    "$WINESERVER" -p0
    "$@" WINDOWS_TEST_RUNNER="$WINELOADER"
    exit
fi

# From here on, anything that fails unexpectedly means the sweep could not run.
trap 'exit 2' ERR

source_dir=$(dirname "$(dirname "$(realpath "$0")")")
work="" base="" mesa="" runtime="" d3dcompiler="" slice=""
while [ $# -gt 0 ]; do
    case $1 in
        --work|--wine-base|--mesa-build|--runtime-dlls|--d3dcompiler|--source|--slice)
            [ $# -ge 2 ] || { usage >&2; exit 2; }
            case $1 in
                --work) work=$2 ;; --wine-base) base=$2 ;; --mesa-build) mesa=$2 ;;
                --runtime-dlls) runtime=$2 ;; --d3dcompiler) d3dcompiler=$2 ;;
                --source) source_dir=$2 ;; --slice) slice=$2 ;;
            esac
            shift 2 ;;
        --) shift; break ;;
        -h|--help) usage; exit 0 ;;
        *) usage >&2; exit 2 ;;
    esac
done
for value in "$work" "$base" "$mesa" "$runtime" "$d3dcompiler"; do
    [ -n "$value" ] || { usage >&2; exit 2; }
done
runtime_dlls=(libvkd3d-shader-1.dll libgcc_s_seh-1.dll libwinpthread-1.dll)
missing=()
for path in "$base/usr/lib/wine/wine64" "$base/usr/share/wine/nls" "$mesa/build.ninja" "$d3dcompiler" \
        "$source_dir/mk/tests/umd-sweep.mk" "${runtime_dlls[@]/#/$runtime/}"; do
    [ -e "$path" ] || missing+=("$path")
done
if [ ${#missing[@]} -gt 0 ]; then
    printf 'missing: %s\n' "${missing[@]}" >&2
    exit 2
fi
source_dir=$(realpath "$source_dir")
work=$(realpath -m "$work")
base=$(realpath "$base")
case $work/ in
    "$source_dir"/*) echo "work directory must be outside the source tree: $work" >&2; exit 2 ;;
    */tmp/?*/) ;;
    *) echo "work directory must be below a tmp/ directory: $work" >&2; exit 2 ;;
esac
[ ! -e "$work" ] || [ -z "$(ls -A "$work")" ] || { echo "work directory is not empty: $work" >&2; exit 2; }
echo "outputs only under: $work"
mkdir -p "$work"/{temp,home,cache,compiler,tess-compiler,tess-source,compiler-input,mem,logs}
export TMPDIR=$work/temp TMP=$work/temp TEMP=$work/temp HOME=$work/home XDG_CACHE_HOME=$work/cache
export CCACHE_DISABLE=1 PYTHONDONTWRITEBYTECODE=1

limit=(nice)
[ -z "$slice" ] || limit=(systemd-run --scope --quiet "--slice=$slice" nice)

compile() { # source tree, output directory, log
    "${limit[@]}" python3 -B "$source_dir/tools/replay_compiler_build.py" "$1" "$2" "$mesa" > "$3" 2>&1 ||
        { tail -20 "$3" >&2; echo "shader compiler build failed; see $3" >&2; exit 2; }
}
compile "$source_dir" "$work/compiler" "$work/logs/compiler.log"
cp -a "$source_dir/." "$work/tess-source/"
printf '    osvgpu_compile_tessellation_pair\n' >> "$work/tess-source/src/compiler/compiler.def"
compile "$work/tess-source" "$work/tess-compiler" "$work/logs/tess-compiler.log"
x86_64-w64-mingw32-strip --strip-debug -o "$work/compiler-input/osvgpu-shader-compiler.dll" \
    "$work/compiler/osvgpu-shader-compiler.dll"
x86_64-w64-mingw32-strip --strip-debug -o "$work/tess-compiler.dll" \
    "$work/tess-compiler/osvgpu-shader-compiler.dll"
cp "${runtime_dlls[@]/#/$runtime/}" "$work/compiler-input/"

# The posix-threads MinGW compilers, and a windres that preprocesses with them.
# Variables given after -- replace these.
printf '%s\n' '#!/bin/sh' 'exec x86_64-w64-mingw32-windres --preprocessor=x86_64-w64-mingw32-gcc-posix --preprocessor-arg=-E --preprocessor-arg=-xc-header --preprocessor-arg=-DRC_INVOKED "$@"' > "$work/windres"
chmod +x "$work/windres"

status=0
"${limit[@]}" unshare -m bash "$(realpath "$0")" --inside "$work" "$base" \
    make -j2 -C "$source_dir" umd-sweep BUILD="$work/build" \
    WINCC=x86_64-w64-mingw32-gcc-posix WINCXX=x86_64-w64-mingw32-g++-posix WINRC="$work/windres" \
    "$@" UMD_SWEEP_DIR="$work/build/umd-sweep" \
    UMD_SWEEP_COMPILER="$work/compiler-input" UMD_SWEEP_TESS_COMPILER="$work/tess-compiler.dll" \
    UMD_SWEEP_D3DCOMPILER="$(realpath "$d3dcompiler")" || status=$?
# make reports every failure as 2, so take the verdict the runner recorded.
verdict=""
[ ! -f "$work/build/umd-sweep/run/result" ] || verdict=$(<"$work/build/umd-sweep/run/result")
case $verdict:$status in
    passed:0) exit 0 ;;
    failed:*) exit 1 ;;
    *) echo "the UMD sweep could not run to a result (make exit status $status)" >&2; exit 2 ;;
esac
