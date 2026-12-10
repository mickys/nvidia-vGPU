The D3D12 profile stages `d3d12-x64.pe` as `osvgpu-shader-compiler.dll`.
It was linked from this checkout's compiler and shader sources against the
release-357 Mesa NAK Windows cross-build, then stripped. The package recipe
records the unsigned hash and signs the DLL along with the other compiler DLLs.

To rebuild from a matching Mesa cross-build, use an existing private output directory.

```sh
python3 windrivers2/tools/replay_compiler_build.py windrivers2 "$output" "$mesa_build"
x86_64-w64-mingw32-strip --strip-all "$output/osvgpu-shader-compiler.dll" -o "$output/d3d12-x64.pe"
```
