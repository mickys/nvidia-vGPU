# Tutorial07 paired-frame input compatibility

G01 round50 audited the local native evidence at base `533a3a9` against
the round49 comparator at `4bed11e`. No retained native run supplies all
four images and the matching event sequence required by the comparator.

## Round49 software input contract

Run `python3 windrivers2/tools/compare_tutorial07_paired_frames.py CAPTURE_DIR [CAPTURE_DIR ...]`
from a tree containing round49. Each directory is one completed
WineD3D/llvmpipe run with these files.

| File | Required content |
| --- | --- |
| `before-source.bmp` | Pre-Present staging, 734×501 |
| `before-client.bmp` | Initial desktop client crop, 734×501 |
| `after-source.bmp` | Fresh pre-Present staging after resizing the HWND, 734×501 |
| `after-client.bmp` | Resized desktop client crop, 634×451 |
| `app.exit` | Text `0` after trimming whitespace |
| `runtime.log` | Contains the literal renderer prefix `GL_RENDERER: "llvmpipe` and no case-insensitive `resizebuffers` or `resize_buffers` substring |
| `app.stdout` | Round46/47 paired producer records in the order below |

Each BMP must start with `BM`, declare its actual total file size, and
have pixel offset 54, a 40-byte DIB header, positive width and negative
height as listed, one plane, 32 bits per pixel and compression field 0
(BI_RGB). The file length is exactly 54 plus four bytes per pixel.
Pixels are densely packed, top-down B, G, R, ignored fourth byte. The
comparator does no color conversion and checks neither alpha nor the
remaining BMP header fields.

The stdout parser requires exactly two ordered `Pair begin` and
`Pair complete` records for phases 0 and 1 with the same HWND. The
single successful `WindowResize=1 Client=634x451 Frame=…` record must
fall between them. The single final device removal reason must be
`0x00000000` after phase 1. Inside each phase, the parser requires, in
order, successful `Staging.GetBuffer`, a `Staging phase` descriptor with
buffer identity, size 734×501, DXGI format 28 (RGBA8 UNORM) and one
sample, successful `Staging.Write`, `Present=0x00000000`,
`Pair.DwmFlush=0x00000000`, one `Placement`,
`Enter Pair.DesktopCapture`, and a second `Placement`. Both placements
must use the phase HWND and expected client size and report
`pass=1`, `inside=1 visible=1 foreground=[01] owned=9/9`.
The client origin and HMONITOR must remain stable within and across
phases, and the logged staging buffer identity must remain stable
across phases. Foreground may change. The tool checks recorded markers
and trusts the supplied files and logs.

Both sources must be nonuniform and differ by more than one RGB code
in at least one channel. The initial client must match the initial
source within one code in every channel. The resized client must meet
the same bound against a clamped, pixel-centered bilinear stretch of
the fresh source rounded to the nearest code (ties round up). The
top-left fresh crop, stale-source stretch, and top-left initial-client
crop must each have mean absolute channel error greater than one.
Corresponding images from multiple directories must have identical RGB
bytes. Exit codes are 0 for acceptance, 1 for rejected data, and 2 for
invalid invocation. These thresholds describe the round47 software
fixture. Wine's DwmFlush is a stub.

## Retained native inputs

| Archive | Image and geometry compatibility | Ownership and sequence |
| --- | --- | --- |
| G01 round25, replayed in round36, diagnostic .336 | Both arms have valid top-down 32-bit source BMPs at 192×192 and 184×184. Both sizes differ from the paired source slots. Desktop data consists of samples, with no full client BMPs. | Successful real `ResizeBuffers` and an external observer. Both phases record 8/8 owned reads in each arm. The debugger arm reports initial foreground elsewhere. |
| G02 round14, .325 NVIDIA and native Windows WARP | Corrected arms have the same 192×192 and 184×184 staged BMP layout and sampled desktop observations. | Real `ResizeBuffers` and eight-point observer bursts. NVIDIA's resized samples are white with erase enabled and stale with erase suppressed. WARP samples cover its own resized reference. These results belong to the legacy workload. |
| G02 .345 NVIDIA app-owned capture | `capture-nvidia-before.bmp` fits the initial client slot byte-for-byte in layout and contains 367,734 white RGB pixels. There is no paired staged image or resized client BMP. The earlier VGA capture also has a white initial BMP. | HWND `00000000000602b0`, HMONITOR `0000000000020001`, client origin (1313,56). Placement logged 734×501 → 634×451 with 9/9 ownership. The pre-resize capture saved successfully. Resized placement was non-foreground and the wrapper timed out at 124 with no completed resized capture. The last records leave the blocking API unresolved. |
| G02 .345 matched NVIDIA run and follow-up | The matched run recorded the same HWND-only resize geometry with no image capture. The independent-capture follow-up produced binaries and no paired images. | The matched run logged successful Presents across the resize. The follow-up stopped during setup. An initialized buffer size or retained render target in these records does not supply the paired producer's live staging identity checkpoints. |

The round50 artifact inventory reads the retained BMP headers with the
shared reader and displays logged geometry, capture completion and
sampled ownership. It keeps the .345 capture arm separate from the
matched run and uses the legacy round36 replay for coordinate and
ownership verification of the square captures. It requires no
renderer marker, image resampling or RGB agreement threshold for the
inventory. The existing legacy verifier covers the sampled format.
A generic native comparison mode would have no complete retained
native input to validate, so the inventory is supplied as an archive
replay. Native stretch versus crop versus stale output at 634×451
remains unclassified. Sampled ownership and ordering also leave
compositor frame identity and scanout unverified.

Local evidence and reproduction commands are in
`/root/.t3/qualification-artifacts/G01-round50`.
