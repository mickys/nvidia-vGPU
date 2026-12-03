# Native probe harness

Link `libnative-harness.a` through the test rules in
`windrivers2/mk/tests/native-harness.mk`. The library is test-only. Run its
portable suite with `make -C windrivers2 BUILD=<dir> test-native-harness`.
Build the demonstration port with
`make -C windrivers2 BUILD=<dir> <dir>/test_d3d12_device_harness.exe`.

- Parse the whole argument vector with `probe_parse`. A probe-specific parser
  can consume groups such as `--size 64` wherever they occur. The default
  adapter is the project vGPU. The two reference modes are `--reference warp`
  and `--reference basic-render`.
- Use the Direct3D creation helper for the API under test. WARP and enumerated
  Basic Render can report the same name and PCI IDs. The harness selects them
  through different paths and checks the reported device identity. D3D9 uses
  the enumerated Basic Render HAL and verifies the system WARP module. An
  unavailable or mismatched adapter fails setup.
- Use Microsoft documentation or captures from the verified Microsoft reference
  device for graphics expectations. The Windows reference helpers reject Wine.
  Write captures under `options.out_dir` and read reference files from
  `options.reference_dir` if the test uses them. Both are optional environment
  values supplied by the runner. Pixel comparisons support independently
  pitched RGBA8 surfaces, per-channel tolerance and an optional raster-edge mask.
- Drain each submitting context or queue with the matching API helper and a
  finite timeout before releasing work resources. End the probe on a failed
  drain without explicitly releasing resources that might still be in use.
- Emit comparable observations as `RESULT <label> PASS` or
  `RESULT <label> FAIL`. Use stable labels and direct diagnostics to stderr.
  Return through `probe_finish(stdout, code)` so the final stdout line and
  process exit status agree. The D3D12 proof emits additional trial-only checks.
  A manifest comparing its output should select only the shared lifetime checks.
