# DWM gradient resource investigation

On .273, natural DWM dump5604 fails in CGradientSource::Generate via
TerminateProcessOnMemoryExhaustion. The same PID15e4 trace rejects a1024x1
BGRA shader resource at the combined mip/array/sample guard. This does not
identify which field differs; .274 adds those fields to existing telemetry.
No capability is relaxed merely to avoid the rejection.

If mipmapping is confirmed, local source evidence rules out extending the
current pitch-linear descriptor alone. Mesa NIL image.rs new_linear asserts
one level; new_tiled lays out consecutive tiled mip levels per array layer.
Each mip's dimensions align to its tile extent. For Ada uncompressed color,
NIL selects generic-memory PTE kind and TuringColor2D GOB layout.

Authoritative local references:
- vendor/mesa-nova/src/nouveau/nil/image.rs: new_linear, new_tiled,
  tu102_choose_pte_kind.
- vendor/mesa-nova/src/nouveau/nil/tiling.rs: TuringColor2D sector layout.
- vendor/mesa-nova/src/nouveau/nil/copy.rs: CopyGOBTuring2D.
- vendor/open-gpu-doc/classes/3d/clc997tex.h: BLOCKLINEAR header version,
  GOB block dimensions, maximum mip, and resource-view mip fields.

Current project limitations that require coordinated changes for mipmaps:
allocation metadata supports one pitch/height; UMD create uploads only first
initial subresource; map/copy/update reject nonzero subresources; SRV rejects
multiple mips; sampler forces zero LOD and single-mip filtering; kernel
texture validation/header generation assumes pitch-linear storage. Preserve
old packet ABIs or use an explicit new version/opcode, retain16MiB allocation
and768-dword submission caps, and validate every view/range against
kernel-owned metadata. Hardware tests must sample distinct mip colors at
multiple LODs and verify subresource updates, rather than only creating it.

## Confirmed runtime request and implementation start

Trace274b (ACL restored) records PID1974 and PID01fc requests with1024x1,
BGRA87, UsageDEFAULT, BindSHADER_RESOURCE8, MipLevels11, ArraySize1,
SampleCount1, SampleQuality0. These resolve the ambiguity in .273 evidence.
.274 enabledCode0/oem272.inf after the standard exact-target fresh-worker
sequence. No shared service or other guest was changed.

include/osvgpu/mip_layout.h now supplies a portable bounded one-GOB block
layout and texel address helper. tests/test_mip_layout.c verifies the exact
11-level dimensions and sizes, fixed NVIDIA/Turing sector positions,
uniqueness for every texel of varied mip chains, bounds and allocation caps.
All portable tests pass in tmp/mip-layout-cpu-tests.txt. Live allocation,
subresource operations, views, sampler and descriptor integration remain.

## Local integration after .274 (not installed)

Allocation flags2 with mip count in bits8..11 identify tiled resources while
keeping the56-byte allocation descriptor and existing draw packet sizes.
KMD recomputes layout and rejects unknown bits, invalid dimensions/count,
pitch mismatch, insufficient backing and oversized allocations. Linear and
buffer descriptors retain their existing meanings. Scanout-owned backing
cannot use the tiled path.

Texture headers now encode BLOCKLINEAR, full-chain maximum mip and bounded
resource-view mip limits. Portable tests cover addresses, format swizzles,
full/subrange views, truncation, forged flags/count, alignment and GPUVA limits.
UMD creation accepts default/immutable shader-only mip chains, validates every
level and initial row pitch, and tiles all initial data. SRVs retain and
transport mip ranges. Per-mip UpdateSubresource uses the current runtime lock,
preserves neighboring levels and unlocks successful NULL mappings.

Actual callback tests pass under Wine (tmp/mip-update-wine.txt); portable
suite passes (tmp/mip-descriptor-tests.txt). WDK syntax check passes with28
warnings (tmp/mip-kmd-check.txt). The complete feature is not ready to install:
subresource copy/readback and sampler mip filtering/LOD still need integration,
then distinct-color GPU mip tests and DWM/presentation validation.

## Copy/LOD completion before hardware validation

The local copy path now resolves each source/destination subresource into a
validated linear or tiled view, converts coordinates, and copies under real
runtime locks. Full resource copies traverse every mip. Tests verify all
levels of a non-power-of-two texture, padding preservation, staging roundtrip,
full-chain copies and error cleanup.

Sampler fields add point/linear mip filtering, unsigned12-bit LOD clamps and
signed13-bit bias with8 fractional bits, matching NVIDIA headers and Mesa
nvk_sampler.c. New opcodes6/7 carry7056/7072-byte packets; old4/5 are not
reinterpreted. GPU push cap remains768. Portable tests, Wine callback tests
and WDK compilation pass (mip-lod-portable2, mip-lod-wine2, mip-lod-build2).
The --mips hardware probe builds and checks distinct levels, fractional mip
blending, narrowed SRV, partial updates and subresource staging readback.
This code has not been installed or hardware-validated; G04 remains .274.

## .275 hardware proof

Signed .275 installed as oem273.inf and enabledCode0 after the verified
G04-only fresh-worker sequence. Preserved overlay inode9831773,
size49314398208. Package/CPU/probe hashes passed. Hardware probe4360 exited0:
all1024 output pixels match for each of seven draw cases (LOD0,1,5,10,
linear mip blend4.5, narrowed SRV, and partial mip5 update); the eighth case
reads mip5 directly into linear staging with zero errors. Full-chain copy
was performed before sampling. tmp/g04-mip-texture-275-output.txt records
all cases. Nine legacy texture/update cases also pass. Health counters for
queue, draw validation, RPC poison and pending preemption remain0.
DWM/presentation validation is still incomplete; indexed regression and
bounded DWM trace continue separately.

Indexed6cases also pass on .275. The bounded DWM trace restores ACL and has
an unsupported DrawIndexed result887a0004, while the natural fault now reports
MILERR_NO_HARDWARE_DEVICE8898008d. Dump5560 (1819543bytes) is preserved locally;
CDB stack reaches CD2DBitmap::EnsureShaderResourceView from deferred effect
state/drawing, via CD3DDevice::TranslateDXGIorD3DErrorInContext. This is no
longer the previous gradient allocation failure. WER settings restored and
CDB completed. Stable compositor/presentation remains unverified.
