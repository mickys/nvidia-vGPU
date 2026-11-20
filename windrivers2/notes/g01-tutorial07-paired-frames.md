# Offline Tutorial07 paired-frame comparison

`tools/compare_tutorial07_paired_frames.py` verifies the G01 round47
paired-capture format using the comparison qualified in round48. It needs
Python 3 and local captures. Pass one or more capture directories.

```sh
python3 windrivers2/tools/compare_tutorial07_paired_frames.py "$archive/capture-a" "$archive/capture-b"
python3 -B windrivers2/tests/test_tutorial07_paired_frames.py "$archive"
```

Each directory contains `app.exit`, `app.stdout`, `runtime.log`, and the four
`{before,after}-{source,client}.bmp` files. The source buffer remains 734×501
while the HWND client shrinks from 734×501 to 634×451. The tool checks the
same HWND, monitor, client origin, and staging buffer identity across the
resize. Each phase requires a successful staging write before Present and
9/9 ownership checks on either side of the desktop capture marker.
Foreground is optional at those checkpoints.

The existing `verify_tutorial07_frames.py staging` command compares square
staging readbacks and background masks. Its `desktop` command classifies
eight-point observer bursts. The paired capture needs rectangular BMPs,
full client pixels, a resize prediction, and the paired producer's event
order. The tools share BMP format validation and retain independent CLI
and comparison rules.

The initial client must match its staged source within one 8-bit RGB code
per channel. The resized client must meet the same bound against a
pixel-centered bilinear stretch of the fresh source. The staged sources
must be nonuniform and differ beyond one code somewhere. The fresh crop,
stale stretch, and same-origin stale client crop each require mean absolute
channel error greater than one. Multiple directories require exact RGB
equality for each corresponding image. The fourth BMP byte is ignored.

These thresholds are calibrated for the archived WineD3D/llvmpipe software
capture. Wine's DwmFlush is a stub. The evidence establishes the recorded
phase association and nine sampled HWND ownership points before and after
BitBlt. Native Windows/NVIDIA behavior, compositor frame identity, scanout,
and live occlusion remain unverified. Verify archive hashes separately
when provenance matters. The comparator trusts the supplied files and logs.

The replay checks both intact round47 captures together and all 15 round48
negative controls on temporary copies of capture A. It also checks that a
one-code difference can pass per-capture validation and still fail exact
replicate comparison. A successful comparison exits 0, rejected capture
data exits 1, and invalid CLI usage exits 2.

## Round51 collector build

Build offline with the local DirectX SDK Samples and DirectXMath Git
repositories, the retained G02 evidence and the G01 qualification archives.
The script extracts the pinned revisions and regenerates the COFF resource.
It uses the historical .345 staging header and the round46 collector patch.
The repository's render-readback patch implements a later, different staging
diagnostic. The small round46 base patch restores the older source changes.

```sh
windrivers2/tools/build_tutorial07_paired_capture.sh \
  "$sdk_git" "$directxmath_git" "$legacy_evidence" "$qualification_artifacts" "$new_output"
```

The legacy evidence directory contains `g02-344` and `g02-345-output`.
The qualification root contains `G01-round46`, `G01-round47` and
`G01-round51`. The new output contains the round46 native control in
`base/`, the marked native collector in `native/`, and separate Wine
clean and interruption builds. Only the Wine sources receive the software
adapter and client-size overrides. Only the interruption builds respond to
`ROUND51_TEST_SITE`. The runtime shader and DDS are under `sample/`.

The output's parent directory must exist. The builder stages files in a
private sibling directory and publishes the whole tree with a no-replace
rename using GNU `mv`. A failed build or an interruption before publication
can be retried with the same output path. An uncatchable interruption can
leave a hidden `.tutorial07-build.*` directory in the parent. A destination
that already exists or appears during the build causes the build to fail.

Round51 used MinGW-w64 GCC 16-posix and GNU Binutils 2.47. The compiler
embeds the DirectXMath and DDS loader source paths in assertions. The build
maps those paths to their round51 spellings, including the different
DirectXMath path used by the round46 control. It prints each executable's
SHA-256 for comparison with `G01-round51/software/build.log`.

For the historical Wine run configuration and watchdog cases, see
`G01-round51/run.sh`. The existing verifier can replay its retained captures
without starting Wine.

```sh
python3 -B "$qualification_artifacts/G01-round51/verify.py" \
  "$qualification_artifacts/G01-round51/software"
```
