# Texture descriptor rebuild correction (.256)

The .255 driver enabled as `oem253.inf` with PnP Code 0. All regression checks
passed: 32 clear frames, 16 raster cases, and six constant-buffer cases. The
texture probe submitted 2,584 bytes of DMA, then faulted at `0x100dc2000`.
The source mapping began at `0x100dc0000`, covered 8,192 bytes, and had a
256-byte pitch. The descriptor pool began at `0x101340000` and covered 12,288
bytes. The fault address is exactly the first byte beyond the source mapping.

A missing Makefile dependency invalidated the intended border-fix experiment.
`draw-wddm.obj` did not depend on `include/osvgpu/texture.h`. The object retained
its 05:49 timestamp while the header changed at 06:17. The .255 build log shows
no draw-object compilation. Its disassembly sets texture word 4 with
`0x03800000` and has no `0xe0000000` border bits.

The Makefile now lists the texture header as a dependency of the kernel
objects, UMD DLL, and UMD test. The .256 build recompiled the draw object. Its
disassembly adds `or eax, 0xe0000000` after the texture-type bits, selecting
sampler border color instead of a stored one-texel border. Signature and
catalog checks pass. The border correction still needs GPU validation; the
.255 repeat fault does not disprove it.

The .255 probe's persistent output confirms successful resource creation and
shader compilation, but no completed staging readback. CDB found it waiting
in `D3DKMTLock` and detached. The guest subsequently reported `0x116` with
`STATUS_NOT_SUPPORTED` during timeout recovery. Its new 230,400-byte minidump
is preserved locally. The queue snapshot showed one pending submission and
preemption pending, with no RPC poison or packet-validation error.

Only G04 was stopped after dump collection reached 100%. Its preserved disk
path and inode 9831773 were verified before recovery. G04 booted temporarily
without its mdev to collect evidence and set only its driver service to
Start=4. The original VM configuration will be restored before .256 validation.
No shared manager or other guest was changed.

Evidence (all raw artifacts are ignored and local):

- `tmp/draw-wddm-pre-256.obj` and its disassembly retain the old encoder.
- `tmp/draw-wddm-256-disasm.txt` and `tmp/package-256-build.txt` verify the rebuild.
- `tmp/texture-header-dependency-check.txt` verifies header edits trigger rebuild.
- `tmp/g04-255-texture-health2-run.txt` records GPU addresses and queue state.
- `tmp/g04-255-texture-stack-run.txt` records the probe's wait stack.
- `tmp/g04-255-final-texture-stdout.txt` retains output through submission.
- `tmp/g04-255-host-faults.txt` records the host MMU fault.
- `tmp/g04-255-111726-14750-01.dmp` and `tmp/g04-255.png` preserve crash evidence.


The .256 driver enabled as oem254.inf/Code0, but its first clear regression
failed in D3D10CreateDevice with DXGI_ERROR_UNSUPPORTED. The batch stopped
before raster, constant-buffer, or texture tests. My dependency edit had placed
the texture header first in the UMD recipe, which uses `$<`; it compiled the
header instead of the C source. The .257 rule restores the C source first.
Actual UMD packet/lifetime tests pass. A new export guard accepts .257 and
rejects .256's missing OpenAdapter10/OpenAdapter10_2; packaging and staging
now run this guard. The .257 package is uploading with full hash verification.

The .257 upload and corrected staged manifest verified every file. Pre-install
inspection found another numeric substitution error in the installer (SHA257);
this was corrected to SHA256 before any install launch. Original installer
PID4600 completed exit0: .257/oem255.inf/Code22 and service Start3. G04 shut
down gracefully, only its exact mdev was stopped/started, and the original
domain started after disk path/inode9831773/size45499613184 verification.

The .257 hardware validation passed: clear32frames, raster16cases, CB6cases.
Persistent texture wrapper PID6048/child6432 exited0 with all1024 point-clamp
t3/s5 pixels exact. No new host kernel fault was recorded during the probe.
This is the first successful GPU sampled-texture readback and validates the
compiled border7 correction. It does not establish full D3D/DWM support.
