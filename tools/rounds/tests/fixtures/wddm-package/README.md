The fixtures were recorded at base `5b83cdb6cb6ae7f6409a1780af8fab88ab5cc0e1`.

- `osvgpu-wddm.inf` and `SHA256SUMS` are inputs to the legacy media checker.
  The CAT, SYS and WoW64 DLL contain `catalog\n`, `miniport\n` and `umd32\n`.
  The checker accepted the four-file tree and rejected a changed WoW64 DLL.
- `compiler.objdump` contains the PE format, imports and export rows from
  `x86_64-w64-mingw32-objdump -p` on the shared toolchain's NAK DLL.
  The legacy compiler stager accepted the original input. The first line's
  path was reduced to the basename.
- `wow64.inf` is the output of the legacy draft INF generator against the
  authored stock INF at the same commit.
