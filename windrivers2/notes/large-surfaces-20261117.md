# DWM surface allocation limit

Fresh264 trace contains accepted CalcPrivateResourceSize requests for960x640
BGRA8,bind0xa8,misc2. Pitch3840,height640 ->2457600bytes (600pages).
Current inlinePFN allocation transport limit=(4096-88)/8=501pages=2052096bytes.
CreateResource checks this limit and returns beforeVirtualAlloc/AllocateCb;
CalcPrivateResourceSize does not enforce the same byte limit. This is a concrete
unsupported requested surface; do not claim it is the only DWM blocker.

Open535 reference (vendor/NVIDIA-kernel-module-source-535.309.01/src/nvidia/
kernel/vgpu/nv/rpc.c) _issuePteDescRpc around475 computes recordSize=88+8*pages,
uses idr0, allocates a temporary record for larger lists, and calls
_issueRpcAndWaitLarge. _issueRpcLarge around270 sends firstmaxRpcSize bytes,
then function71 CONTINUATION_RECORD chunks of maxRpcSize-headerbytes, then
waits for originalfunction reply. For nonbidirectionaltransfer it does not wait
for additional continuation replies. Function71 enum in rpc_global_enums.h.
Our live plugin previously accepted function4 headerlength88 (not fullinline
record length), so verify livehost handling before assuming modernfragmentation
works. Do not merely raiseMAX_RESOURCE_BYTES.

Authored allocation-only surface-size probe32x32,800x600,960x640, explicitNVIDIA
identity. Build/upload succeeded. Recordedlaunch g04-264-surface-size failed
Guest agent notavailable before PID response. No automaticreplay. Hoststate
running and subsequentguest-ping success; processinspection4368 pending/result
in corresponding recordedfiles. No GPUdraws or newpackagechanges thisturn.
Next recover probe execution with durableoutput/PID, confirmlimit through D3D,
and inspect host continuation/indirectPTE support, then implement largeallocs.
Live264 unchanged; presentation remainsunfinished.

Recovery: inspection4368 found originalprocess2416. QGA guest-exec-status2416
recognized it and returned completedexit0 with output; no replay. API creates
32x32,800x600,960x640 allS_OK/nonnull and DeviceRemovedReason0. This does NOT
prove backingallocation: UMD voidCreateResource silentlyreturns when too large,
withoutSetErrorCb. Next probe mustClear/readback and inspect backing metadata;
do not cite APIobject creation as successful largeallocation. Recoveredstatus
and stdout saved tmp/g04-264-surface-size-recovered-status.json / out-data.txt.


Clear/readback validation (recorded g04-264-surface-readback, PID4128):
explicit NVIDIA adapter and installed DriverStore UMD verified. 32x32 clears
and reads all1024 pixels exactly;800x600 reads all480000 pixels exactly.
960x640 CreateTexture2D returns S_OK but CreateRenderTargetView returns
0x8007000e/null; probe stops there with exit3. Thus large-surface backing is
not usable on264. Postprobe health Code0, queue0, validation0, poison0,
preempt0. Preserved disk inode9831773,size46894612480 verified before clear.

Local source now reports E_OUTOFMEMORY through SetErrorCb for size-limit or
VirtualAlloc failure, and propagates AllocateCb failure after freeing unpublished
backing. Not installed; this corrects error reporting, not large-surface support.
A CPU regression exercises the960x640 rejection. Initial regression failed
because an edit matched forward declarations rather than the implementation;
corrected implementation and rebuilt. No guest package was changed.

Corrected CPU regression and complete UMD CPU suite passed under Wine, exit0
(tmp/large-surface-cpu-test-fixed.txt). Live264 remains unchanged.
