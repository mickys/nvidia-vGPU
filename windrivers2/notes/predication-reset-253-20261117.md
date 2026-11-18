# Predication reset .253

The .252 DWM dump1156 identifies a missing SetPredication callback during
pipeline restoration. .253 registers a typed callback accepting a null query
with either predicate value. Nonnull queries report unsupported operation;
query execution and GPU predication remain unimplemented.

Windows/Wine callback tests passed for both null predicate values and rejection
of an active query. The draw, raster and constant-buffer probes now call
SetPredication(NULL,FALSE) and SOSetTargets(0,NULL,NULL) before rendering and
check device removal. Their .253 builds succeeded. The signed driver package
and catalog verification succeeded; core wire/access/shader/draw tests passed.

G04 staging is in progress with an initial .252/Code0 guard and exact preserved
overlay inode9831773. No .253 installation or GPU result is claimed yet.

## G04 validation completed

Signed package hash verification passed; original installerPID7424 exited0,
253/oem251.inf/Code22. Target-only graceful shutdown/mdev recreation/start and
guarded enablePID4196 completed withCode0. No shared services changed.

Clean-directory probes passed: clearPID5636 32frames/64clears, rasterPID7140
16cases, CBPID5172 sixcases; all exit0 and exact expected readback. Health
PID880 reports Code0, DMA2560, validation0/reason0, queue0, RPCpoison0 and
preemptpending0. These results do not establish visible presentation. Natural
DWM capturePID5556 is in progress.

## DWM next failure

Natural capturePID5556 exited0 and restored absent per-DWM WER configuration.
Dump2860 is1758627bytes, SHA256 cfd6cca7181aeaf4edbace63ac24ddc9265d1a02482ab1dd62ce07551fc05655.
Dump-only CDBPID2032 exited0. Stack records FAST_FAIL_GUARD_ICALL_CHECK_FAILURE
in d3d11 SetShaderResources during d2d1 ResetState, SignalFence and DWM
AdvanceFrame/PostRender. Predication restoration is no longer the failing
frame. UMD shader-resource binding callbacks remain absent; implement SRV
state/lifetime and actual texture sampling next. Do not treat null-reset
support as working texture rendering.
