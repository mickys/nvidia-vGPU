# Blend follow-up after mip hardware validation

Current DWM traces contain indexed draws rejected with887a0004. The UMD draw
profile rejects enabled blending and non-full write masks; this is a known
capability gap, but the specific rejected DWM state still needs attribution.

Local C997 source facts: global blend enable is1360, per-target mode12e4,
constants131c..1328, separate-alpha133c. Per-target target0 uses1e00 for
separate-alpha then1e04..1e18 for color op/src/dst and alpha op/src/dst.
NVIDIA clc997.h lists factor/operation encodings. Mesa nvk_cmd_draw.c uses
per-target mode and a contiguous seven-word target record. Existing driver
emits blend enable0 in every draw. Do not forward unvalidated DDI enum values
as raw methods; map supported factors/ops and validate constants/write masks.

The worst-case indexed textured draw with28 constant-buffer bindings is
exactly768 dwords, as test_draw.c asserts. Adding blend commands without
reducing emission would overwrite the semaphore area. Preserve768. Possible
space reductions need their own encoder/decoder tests: combine adjacent
methods, or use documented immediate method packets for one-word values that
fit their immediate field. Do not increase the cap or remove state resets
without proving their lifetime/inheritance contract.

## Local implementation checkpoint

The768-dword measurement above describes the pre-blend encoder. All28 CB
bind/unbind writes now use documented NVA06F DMA_IMMD packets, saving28dwords
without omitting resets. An independent test decoder checks opcode, method,
subchannel, data range, reserved bits, and binding order. Enabled blend adds15
dwords, so the maximal indexed textured stream measures755; sentinel tests
confirm the768 boundary is untouched.

Draw packets now carry48 bytes of canonical single-target blend state;
opcodes8/9/10 distinguish base1816, textured7104, and indexed7120-byte ABIs.
Supported operations include add/subtract/reverse/min/max, separate alpha,
normalized blend constants and channel masks. Dual-source and alpha-to-coverage
remain rejected. Alpha constant factors20/21 map to C997 c003/c004.
Malformed blend state fails validation before output emission. UMD callback
coverage checks conversion/clamping, NaN rejection, and disabled-state reset.
Portable tests and Wine callback suite pass; WDK check has28 existing warnings.

The new --blend and --blend-warp texture modes exercise12 cases with1024
pixels each and independent UNORM arithmetic (one-LSB tolerance). Build passes
-Wall -Wextra -Werror. Hardware validation is pending; .275 remains installed.

WARP reference completed on G04:12cases/12288pixels,zero errors within1LSB.
Recorded output:tmp/g04-blend-warp-reference-output.txt; process exited0.
Signed .276 package built and all signatures verified
(tmp/package-276-build.txt). Stage upload started, original recorded stage
process must be observed rather than replayed; installed baseline remains
.275/Code0. Next:finish staged hashes,install KeepDisabled/fresh worker per PLAN,
then CPU and hardware blend/regressions.

## .276 hardware results

Signed .276/oem274.inf enabled Code0 after target-only fresh-worker sequence.
Overlay path/inode9831773/size49314398208 remained unchanged. Hardware blend
probe8984 passed12cases/12288pixels within1LSB, exit0; mip8,texture9,indexed6
regressions also passed. Health queue/RPCpoison/preempt0.

Visible presentation still fails: interactive probe4420 returned PresentS_OK
but frame0 screenGetPixel was black instead ofred at1456,136 on DISPLAY2.
DWMtrace restoredACL;12 indexed draws succeeded but3 nonindexed RenderCb/Draw
calls failed80004005. Subsequent KMD validation status-2/reason6 identifies
vertex attribute format or fetch range as a concrete remaining gap.
DWM PIDchanged across observations; compositor stability is not established.
Natural dump1864(1826175bytes), preserved in tmp/g04-276-dwm-1864.dmp, shows
8898008d/MILERR_NO_HARDWARE_DEVICE through EnsureShaderResourceView,
CBrushRenderingEffect::SetStateOnDevice and deferred D2D composition. Temporary
WER config andACL restored; CDB exited0. No live GPU probe/debugger remains.

.277 adds failure-only UMD draw/attribute/buffer scalar diagnostics, retaining
all validation. Signed package build passed, signatures verified, and stage
upload started. Observe original stage session/process; never replay it on
an observation timeout. Installed driver remains .276. Next:finish staged
hashes,record .277 install sequence,validate and capture rejected draw details.
