# Wide compositor textures (.270)

The .269 natural DWM dump and matching UMD trace identify a 2080x800 BGRA
shader-resource bitmap rejected by the old 2048-pixel dimension limit.
The candidate accepts dimensions through D3D10's 8192-pixel limit while
retaining the existing 16 MiB backing allocation limit.

Local SDK d3d10.h defines D3D10_REQ_TEXTURE2D_U_OR_V_DIMENSION as 8192.
The local NVIDIA C997 pitch texture descriptor has 17-bit width and 16-bit
height fields. Portable descriptor tests cover 2080x800, 8192x1, 1x8192,
and rejection at 8193. UMD CPU tests create the compositor-sized resource
and check dimension boundaries. Portable tests and Wine CPU tests pass.

Signed package270 build and signature checks passed. G04 validation is
pending. Probes cover exact clear/readback at all three new sizes and
BGRA sampling from a 2080x800 source, including right/bottom edge texels.
A subsequent DWM trace and visible presentation check remain required;
these bounds alone do not establish a usable desktop.

## Hardware attempt and kernel cleanup failure

270 installed as oem268.inf. Fresh-worker enable5804 returned Code0, then
G04 bugchecked before standalone probes ran. Prepare8844 was interrupted;
its partial probe directory must not be treated as hash-verified.
The preserved kernel dump reports139/arg1=a, indirect-call guard failure in
DxgKrnl's MPO3 source-address callback during DWM allocation destruction.
The callback table slot at adapter+0x408 is NULL. Arguments are source0,
PlaneCount1, plane0 with all fields zero (disabled, no context data).

This is a missing cleanup callback, not evidence of a texture GPU fault.
Package271 registers a bounded disabled-plane handler; enabled overlays are
rejected. It clears the primary pointer/address without waits or RPC and
retains zero overlay capabilities. The actual callback CPU harness covers
invalid handles/source/count/pointers/layer, enabled-plane rejection with
state unchanged, empty-list no-op, disable with NULL context data, and
repeated disable. Official WDK ABI compile and Wine execution pass.
Kernel/UMD signed package271 builds successfully; hardware still pending.

The official callback contract allows elevated IRQL, so counters use
interlocked operations and are persisted later during allocation destruction:
https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dkmddi/nc-d3dkmddi-dxgkddi_setvidpnsourceaddresswithmultiplaneoverlay3

Evidence: tmp/g04-270-kernel-cdb-{output,call-output,args-output}.txt,
tmp/g04-270-kernel-mini.dmp, tmp/g04-270-post-crash-{kmd,umd}.txt.
Full kernel dump retained in guest C:\ProgramData\osvgpu\g04-270-kernel.dmp,
SHA256 562e84e689071626be167698785ce2d1e421b185e7f1efbc6716e262d71d52f8.

## .271 initial hardware results

Fresh-worker enable8004 returns271/oem269.inf/Code0. Prepare9208 verifies
probe hashes and no adjacent DLLs. UMD CPU6044 and MPO CPU8004 pass.
Initial health observes MPO3 calls1/disables1 with queue0, validation0,
poison0 and preempt0. DWM allocates its2080x800 BGRA bitmap successfully.
The bounded UMD trace restores its original ACL. DWM PID8268 persisted
across the subsequent health/progress observations; longer stability and
actual visible pixels remain to be checked.

Wide-surface wrapper1948/child7648 passes2080x800,8192x1,1x8192 on the
explicit NVIDIA adapter and installed DriverStore UMD. All1664000/8192/8192
pixels match, DeviceRemovedReason0, elapsed118564ms. Texture sampling and
indexed regression remain pending at this checkpoint.

The wide BGRA shader sampling probe8944 passes all1024pixels, including the
right/bottom edge. Indexed regression passes allsixcases. Later health shows
MPO3 calls26/disables26 (then38/38), with zero queue, validation, poison and
preemption errors. DWM PID8268 remains unchanged. The300second natural DWM
capture reports no dump and restores WER; its exit1 is the timeout/no-fault
condition, not a rendering failure.

Interactive presentation attempts271/271b end with task status0xc000013a
before frame tests. Both children and interactive wrappers are gone, and both
completed tasks were removed with not-running guards. No frame success is
claimed. Application events identify repeated Explorer/StartMenu0xc0000409
failures while DWM survives. Natural Explorer capture7756 preserves
explorer.exe.5208.dmp,9064127bytes, and restores WER/ACL. Local copy is
`tmp/g04-271-explorer-5208.dmp`; CDB diagnosis is pending.
