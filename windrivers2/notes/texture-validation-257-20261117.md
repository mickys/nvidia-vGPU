# Texture validation on G04, .257

The signed .257 driver (oem255.inf) enabled with Code 0 after a target-only
fresh-worker sequence. Original domain configuration and preserved disk remain
in use: inode 9831773, size 45499613184 at validation.

The baseline clear test passed 32 frames, raster passed 16 cases, and constant
buffers passed six cases. The first texture process (wrapper PID6048, child6432)
passed exact readback of all 1024 RGBA8 pixels using independent t3/s5 slots.

An additional hash-verified probe, without changing the installed driver,
passed seven cases (wrapper PID6408, child5556): point clamp, linear at texel
centers, wrap with UV shifted by one, mirror with UV shifted by one, clamp
outside the image, alternate source binding, and original source rebound.
Each case checked 1024 pixels exactly. Both processes exited zero. Host kernel
logs contained no new GPU fault over the observed test intervals.

Final health after the initial probe: Code0, validation0/reason0, queue0,
preempt0, RPCpoison0. Texture source VA4308598784, bytes8192, pitch256;
descriptor backing VA4314103808, bytes12288, allocation status0.

This validates the rebuilt border7 descriptor correction, sampler addressing,
linear sampling at texel centers, and binding changes. It does not establish
fractional bilinear filtering, mipmapping, arbitrary formats, DWM operation,
visible presentation, timeout recovery, or general resource-copy ordering.
The copy path still defers staging copies until Map; ordering around intervening
writes needs separate implementation and validation.

Local evidence:
- tmp/g04-257-texture-run.txt and tmp/g04-257-texture-final-health-run.txt
- tmp/g04-257b-texture-run.txt and tmp/g04-257b-host-faults.txt
- tmp/g04-texture-257b-stage/manifest.json

Next .258 adds bounded full/partial texture uploads through runtime LockCb and
UnlockCb. CPU tests verify row padding, interior regions, invalid-input rejection,
empty regions and buffer-update compatibility. Direct Windows PID544 exited0.
Wine reached the success assertion but emitted a shutdown pagefault, so the
clean Windows execution is the primary evidence. GPU upload tests remain pending.

Natural DWM fault capture on257 (PID2352) completed and restored WER settings.
Dump dwm.exe.6012.dmp (1774861bytes) copied locally. CDB shows failfast in
CD3DDevice::CreateLegacySwapChain with HRESULT8007000e, source line150.
DDI trace repeatedly rejects BGRA8 texture bind0xa8 (960x640 or32x32):
ResourceCalc rejected default bind flags. Presentation bit0x80 is absent from
the validator's accepted RT|SRV mask. Primary/flip metadata must be checked
before extending that mask. Shader lowering rejection also remains in DWM
trace, so removing this resource rejection alone cannot establish compatibility.
Evidence tmp/g04-257-dwm-cdb-detail-run.txt, -cdb-call-run.txt and
tmp/g04-257-ddi-rejections-run.txt. No DWM restart was performed.

The .258 GPU validation passed after fresh target-worker start: Code0/oem256,
clear32frames, raster16cases, CB6cases. Texture child6312 exited0 with9cases
and zero pixel errors, including full update and padded interior-region update.
Evidence tmp/g04-258-texture-run.txt. Latest disk size45570129920, sameinode.

The .259 presentation-bind change passed all existing GPU regressions and
nine texture cases. FinalhealthCode0/queue0/preempt0/RPCpoison0. DWM still
fails with8007000e during swapchain creation; its trace now accepts0xa8
resources and rejects immutable BGRA8 SRVs. New dump1128 SHA256
5f225d4a422de9e669f40a35195ba34c0e8ebd02d183087bf3b9b932c2f4bd71.
Source .260 adds initialized immutable texture support; CPU testPID4780
passes onWindows. Display259activation was prepared but notexecuted.

The .260 driver passed clear/raster/CB. Its first BGRA probe failed before
draw because it used the older public device creation API. A probe-only
correction to D3D10CreateDevice1 at feature10_0 with BGRA_SUPPORT passed all
nine BGRA cases, including an immutable alternate source and default-resource
full/partial updates (wrapper7384,child7056,exit0). No hostGPUfault observed.
DWM still fails swapchain creation; trace acceptsPRESENT andimmutable textures
but rejects512KiB bufferSRV and95dwordVS lowering. Next261addsdiagnosticcapture.
