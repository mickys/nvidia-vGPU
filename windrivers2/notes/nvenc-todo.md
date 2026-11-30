# NVENC to-do

State on 2026-11-23: H.264 encodes on the vGPU's NVENC engine through the miniport (`3dbd183`, `f7b50ac`) and decodes correctly at 256x128, 1280x720 and 1920x1080 (`34f0acf`). Build inputs: `OSVGPU_NVENC_REFERENCE` (mickys/nvenc at `90d1d6a`) and `OSVGPU_NVENC_VENDOR`.

## Speed

- [ ] Stop re-reading every buffer on each poll: read the semaphore and status while waiting, the bitstream once on completion.
- [ ] Replace the copy-based WRITE/READ escapes with buffers mapped into the calling process, with unmap on process exit.
- [ ] Take encoder input from a D3D surface instead of a CPU copy; the engine needs its own 64x16 tiled layout, so this needs a shader or compute pass.
- [ ] Encode the live primary without a raw-frame copy: design in `screen-stream-capture-20261130.md` (card #123); the pass, the capture channel and the native proof are still to do.
- [ ] Use the encoder's non-stall interrupt instead of polling.
- [ ] Measure against the reference's 1-2 ms per 1080p frame; we are at 19 ms.

## Coverage

- [ ] Rate control modes (CBR, VBR) and multiple slices.
- [ ] HEVC and AV1 through the same backend (the sources are already compiled in).
- [ ] B frames, 10-bit, 4:4:4 and lossless.
- [ ] More than one frame in flight (`depth` > 1); the backend's shadow sync assumes one.
- [ ] Sessions from more than one process; the miniport has a single buffer table and no per-process ownership.

## Robustness

- [ ] Report channel errors: read the error notifier and the MMU fault information instead of returning "not supported".
- [ ] Free encoder buffers when the owning process exits without calling reset.
- [ ] Device stop and restart: the encoder stage survives in the adapter and the channel is not rebuilt.
- [ ] Bound and validate submitted method segments in the miniport (any process can submit today).

## Applications

- [ ] Decide the application interface: a Media Foundation encoder transform, an `nvEncodeAPI64.dll`-compatible library, or both.
- [ ] Sunshine's GPU path also needs D3D11 feature level 11_0 (Shader Model 5 shaders, shared NT handles, NV12 render targets).
- [ ] NVDEC (class 0xc9b0, engine 0x13) with the reference's decoders, as the matching decode path and a second verifier.

## Housekeeping

- [ ] Move the encoder sources from a build-time reference checkout to a pinned, reproducible input (submodule or vendored copy with the owner's agreement).
- [ ] Add a host-side test of the backend's shadow synchronisation.
