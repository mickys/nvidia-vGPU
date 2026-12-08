# Plan V3 — boot the Windows vGPU driver on G03

Historical record. For current work, follow [the rounds process](../AGENTS.md).

Finish when G03 cold-boots the intended integrated driver, reaches the Windows desktop, and reports the NVIDIA vGPU started with Device Manager Code 0. Record the selected OEM INF, loaded SYS path and SHA-256, boot identity, and a successful desktop observation from that boot. Use the ordinary driver configuration. A diagnostic override that forces MMIO flip advertisement cannot qualify the candidate.

## One lane, two agent roles

| Order | Agent | Responsibility |
|---|---|---|
| 1 | GPT-6.2-Sol, low reasoning | Sole implementer in the reusable G03 lane. Identify the first startup failure, make the smallest supported change, build the affected target, and hand off one verified patch. |
| 2 | GPT-6.2-Astra, low reasoning | Sole reviewer and merger. Check the startup reasoning, reconstruct the staged tree from the patch, apply to current src HEAD, and run the affected check on the merged candidate. Own the final boot verdict. |

Execute serially. The agents hand work directly to each other. Astra resolves review and merge within the lane workflow without an owner approval round. Return a patch to Sol only for a concrete defect or changed integration result.

## Shortest path to a boot receipt

1. **Compare before building.** Record current src HEAD and check existing G03 receipts against its ordinary startup configuration and binary identity. If an existing receipt meets the finish condition for that candidate, cite it and finish immediately. The historical .356 FALSE/TRUE pair already isolated MMIO flip advertisement as an admission discriminator. Reuse that result. Distinguish baseline, candidate and rollback records within each native log. [Existing startup evidence](PLAN_v2.md)
2. **Start from the working path.** Compare the last known Code 0 configuration with the intended driver’s StartDevice initialization and capability report. Preserve working initialization and the existing blit desktop path. If Windows accepts the current candidate, proceed straight to the boot receipt. If Code 43 recurs, localize the first failing startup transition before editing. Advertise only capabilities the initialized backend implements. If admission requires a missing flip operation, implement the minimum honest path and test that operation directly. G01 already observed exact desktop pixels for blit and zero matches for flip despite successful Present calls.
3. **Keep edits local until the result can change.** Sol builds the affected WDK target incrementally and runs the smallest existing callback or startup fixture that exercises the change. Use Tahoe’s paired Fn51/Fn80 diagnostic only if backing extent is the outstanding startup question. Its Q8 measurements guide the G03 Q6 comparison. They do not establish Windows display ownership. Use the two-buffer latch/release experiment if enabling flip depends on that contract. Skip repeat A/B runs, broad regression suites, Firefox, WGL, sustained rendering, restart matrices and release qualification.
4. **Review once and boot the integrated candidate.** Hand Astra the base, staged tree, full-index binary patch, SHA-256 and focused test result under the existing qualification queue. Reuse verified artifacts when their source and binary identities match. Use the established G03 lab packaging path and existing trust configuration. Make no signing requests or guest policy changes. If Windows cannot load the changed bytes through the available path, record that exact deployment blocker and the last verified result.
5. **Read the result once.** Verify G03’s domain, mdev, active backing chain and recovery point before installation. Cold-boot the candidate once and collect the finish-condition evidence before rollback. If desktop ownership is ambiguous, use the existing short blit-discard pixel check. If startup fails, retain the first failing status and loaded identity, restore the known-good state, and return that single finding to Sol. Repeat only after a change that addresses it. After a pass, publish the receipt and stop.

## Run boundaries

Use ~/.t3/worktrees/vgpu-drivers/src for landed source, tmp/lanes/G03 for the reusable checkout, and tmp/runs/G03/<run-id>/ for all build, cache, temp, log, capture and private Wine paths. Resolve output paths and record free space and tmp size before each run. Keep the shared 50% CPU and memory limits, 10 GiB run ceiling and 100 GiB free-space floor. Preserve the existing patch handoff and exact-target cleanup rules. Keep other guests and shared host services untouched.

## Retained evidence

Paths below are relative to ~/.t3/worktrees/vgpu-drivers/. Start with these receipts when deciding whether another experiment will change the boot decision.

- G03 native diagnostic arms — tmp/runs/G03/native-integrated-mmio-ab-6aca4cb/{FALSE,TRUE}/native/result.json
- Working blit and failing flip desktop comparison — tmp/runs/G01/plan-v2-7c32457-host-copy-fd-paired/evidence/RESULT.md
- Tahoe transport findings and the Q6 comparison — tmp/qualification-artifacts/plan-v2-87eaf2d-next/tahoe-display-next.txt

## Next goal: API coverage and streaming

Set by the owner on 2026-11-23, after the Code 0 and desktop finish condition above was met at `7c6434f` (receipt: tmp/runs/G03/v3-mmio-flip-boot-01/native/result.json).

Goal: the driver works for real applications. Side investigations that do not move an API or the streaming path forward wait (the 4K render-target failure is parked).

1. **OpenGL.** Bind the WGL extension on the integrated base and get the hardware ICD selected.
2. **Direct3D 9, 10, 11, 12.** D3D10 and D3D11 at feature level 10_1 pass. D3D9 needs a D3D9 user-mode entry point. D3D12 needs a D3D12 user-mode driver and GPU virtual addressing in the miniport.
3. **Sunshine + Moonlight.** Install the Sunshine host in the guest, find what it needs from the adapter for hardware encoding (NVENC through the vGPU), and add that support to the driver. Verify with a Moonlight client session.
4. **Vulkan on Windows.** Track the Vulkan installable client driver (ICD), loader registration, SPIR-V compilation, memory allocation, queue submission and synchronization. The first hardware test selects the OSVGPU physical device by adapter LUID, renders an offscreen image and checks its pixels. Then exercise a Win32 surface and swapchain on the OSVGPU output.

For application coverage, include 32-bit D3D9 clients and D3D9Ex, modern OpenGL contexts through WGL, and hardware video decode through DXVA/D3D11 Video alongside the encoder work. WebGL and WebGPU are downstream browser checks once a suitable graphics backend passes. Track OpenCL or CUDA separately if compute applications become a target.

Working rules: take forward-moving steps without an approval round, report progress about once a minute, and keep every guest change inside a private G03 child clone with rollback to `.330`.

Status, 2026-11-23 (probe `osvgpu-api-probe.exe`, clear and full readback on the OSVGPU adapter):

| API | Result | Evidence |
|---|---|---|
| Direct3D 10 | pass | tmp/runs/G03/v3-api-matrix-10/native/candidate-workload.stdout |
| Direct3D 11 | pass at feature level 10_1 | same |
| Direct3D 9 | fail, `CreateDevice` 0x8876086a | same |
| Direct3D 12 | fail, `D3D12CreateDevice` 0x887a0004 | same |
| OpenGL | pass for fixed-function 1.1 once the WGL extension is bound (needs a cold boot after binding) and the OSVGPU display is primary; GDI Generic otherwise | tmp/runs/G03/v3-api-matrix-13/native/candidate-workload.stdout |
| Sunshine software-encoded stream | works: Sunshine captured the OSVGPU display by Desktop Duplication and libx264 encoded it; app-level testing stopped by the owner on 2026-11-23 | tmp/runs/G03/v3-sunshine-15/native/candidate-workload.stdout |
| NVENC hardware encode | in progress, direct engine access without NVIDIA's closed library | see below |

NVENC approach (owner direction, 2026-11-23): drive the encoder engine directly, as `mickys/nvenc` does on macOS (reference clone: tmp/reference/nvenc). No nvEncodeAPI64.dll.

- Host plugin 535.309.01 accepts the Ada encoder class 0xc9b7 from a guest: classifier at file 0x90a28 returns engine 0x1b + instance; the parameter copier at file 0x77828 takes 12 bytes (size, prohibitMultipleInstances, engineInstance).
- Step 1, done (`3dbd183`): channel group, GPFIFO channel and class 0xc9b7 on engine NVENC0 (0x1b), with a semaphore probe. Native G03: setup stage 10, both probe markers written (tmp/runs/G03/v3-nvenc-bringup-23/native/candidate-failure.stdout). The work-submit token on this engine is 0x40021.
- Step 2, done (`f7b50ac`): NVENC escapes in the miniport (buffer alloc, write, read, submit, reset) and the reference encoder sources on a Windows backend (`src/um/nvenc/`, `osvgpu-nvenc-test.exe`; build inputs `OSVGPU_NVENC_REFERENCE=tmp/reference/nvenc` at 90d1d6a and `OSVGPU_NVENC_VENDOR=tmp/reference/nvenc-vendor`). Native G03: 256x128 IDR + 4 P frames, no microcode error, 2-4 ms per frame; 1280x720 IDR + 2 P frames, then a backend completion-order race (fixed in the same commit, not yet re-run). Streams: tmp/runs/G03/v3-nvenc-encode-24/native/out-256.h264 and out-720.h264; structure checked (SPS/PPS/IDR/P), decode check still owed.
- Decode check, done (`HEAD` after `f7b50ac`): the test decodes its own stream with the Windows H.264 decoder. Native G03, constant QP 28: 256x128 (5 frames), 1280x720 (10) and 1920x1080 (10) all encode with no microcode error and decode at 46-49 dB luma PSNR; 2.3 / 8.7 / 18.9 ms per frame, dominated by the copy-based buffer exchange (tmp/runs/G03/v3-nvenc-verify-25/native/candidate-workload.stdout).
- Step 3, open: replace the copy-based buffer exchange with shared mappings or direct surface input, add rate control and HEVC/AV1 runs, then expose the encoder to applications.

Known defects found on the way, parked: binding the WGL extension restarts the adapter in place and leaves it at Code 43 until a cold boot; a 3840x2160 render target fails at staging `Map` with 0x887a0005; the OpenGL ICD is selected only when the OSVGPU display is primary.
