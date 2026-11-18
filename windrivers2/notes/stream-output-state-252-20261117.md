# Stream-output reset contract .252

.251 natural DWM dump1148 records FAST_FAIL_GUARD_ICALL_CHECK_FAILURE during
D3D11 SOSetTargets and pipeline state restoration. The UMD device callback
table left pfnSoSetTargets NULL. This follows the prior compiler cleanup fix.

.252 registers the typed callback and retains four resource/offset pairs.
Updates validate bounds, resource ownership, buffer type and SO bind flags
before changing state; trailing slots are cleared. Resource destruction clears
retained references. Active SO makes Draw unsupported until native capture
exists; empty/reset state supports the current graphics path.

The runtime contract defines ClearTargets as an optimization aid and requires
trailing slots unbound:
https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3d10umddi/nc-d3d10umddi-pfnd3d10ddi_so_settargets

Windows/Wine tests pass for four slots, null slot, append offset UINT_MAX,
invalid offset preserving prior state, shrink to one, empty reset, destruction
and active-SO draw rejection. The signed .252 package built and passed catalog
and signature verification. Staging is in progress; GPU/compositor validation
has not yet occurred. Ordinary resource creation still rejects SO bind flags,
so the nonnull-binding CPU test uses a constructed resource. This is state
contract support, not a claim of working stream-output capture.

## Completed G04 validation

The installed .252 package reaches Code0 after the target-only fresh-worker
sequence. Clear regression passed 32 frames/64 clears; separately staged
reset-enabled probes passed all 16 raster cases and six constant-buffer cases
with exact readback. Health shows queue0, validation0/reason0, RPCpoison0 and
preemptpending0. These establish offscreen rendering, not visible presentation.

Natural DWM dump1156 (1824587 bytes, local g04-252 evidence directory) advances
past SO restoration and fails an indirect call to SetPredication during
RestorePipelineStateImpl+697. This motivates the .253 null-predicate callback.
