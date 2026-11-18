# Unsigned buffer shader follow-up after .280

.280 enabled as oem278.inf, PnP Code0. Probe files matched the staged
manifest and no adjacent DLLs were present. Hardware R8 child7416 used the
OSVGPU adapter and installed UMD but returned DEVICE_REMOVED and exited1.
No R8 pixels were validated. The observer and probe both completed.

The bounded DWM trace completed and restored its temporary ACL. It records
an 89-dword pixel shader compilation failure. CPU replay with the actual
UMD flags (CBs, textures, normalized vertex ID, buffer loads) identifies the
float-only buffer destination restriction in osvgpu_tex.inc. Replaying
without buffer-load opt-in produces a misleading missing descriptor error;
the replay tool now has an explicit --buffer-loads option.

The .281 compiler change accepts nir_type_uint alongside nir_type_float
for opted-in buffer txf operations. Arrays, shadow sampling, other buffer
operations and signed buffer destinations remain rejected. Resource descriptor
and byte-range validation are unchanged. The hardware descriptor supplies
unsigned conversion and missing-component defaults; shader arithmetic then
converts uint values to float explicitly.

CPU compiler ABI regression covers unsigned Buffer<uint4> at t3, rejection
without opt-in, resource/buffer masks, no sampler, and owned native output.
Existing float-buffer and compiler tests pass. The captured DWM shader now
compiles successfully with actual UMD flags. Both host and Windows compiler
builds pass; Windows emits the existing ignored gcc_struct attribute warning.
Signed .281 package build and signature verification pass. Hardware validation
is still required, followed by DWM and visible presentation checks.

Evidence: tmp/g04-r8-probe-280-output.txt,
tmp/g04-dwm-trace-280b-output.txt, tmp/dwm-shader-replay-280-uint/,
tmp/r8-uint-compiler-tests.txt, tmp/package-281-build.txt.

.281 hardware follow-up: installed oem279.inf, target-only fresh-worker cycle
and enable Code0. R8 probe7528 passed all five cases (160 exact pixels).
Bounded DWM trace restored ACL with no shader rejection; DWM PID1160
remained stable during that observation. Hazard regression passed three cases
and 3072 exact pixels. Indexed regression and visible presentation remain.
