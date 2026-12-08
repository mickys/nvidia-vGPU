# A driver restart in the same boot ends in Code 43 (card #152)

Disabling and enabling the vGPU in Device Manager (or with `pnputil`) leaves
the device at Code 43. For now this is recorded as a limitation: the driver
does not support a restart in the same Windows boot. For the warm-reboot form
of this failure, `g01-warm-restart-20261119.md` records that a full guest
shutdown and start, which gives a new vGPU worker, brought back zero
descriptors and Code 0. That recovery was not run again here.

## Why the second start fails

Stop keeps the two RPC ring pages, because the host was given their addresses.
The next start reads the ring descriptors from BAR0, finds them marked valid
and returns `STATUS_DEVICE_CONFIGURATION_ERROR` before it allocates rings or
sends anything (`osvgpu_wddm_prepare_rings`). The failing check is the
driver's own: it will not replace rings the host may still be using.

## The unload RPC was tried

RM's function 47, `UNLOADING_GUEST_DRIVER`, tells the host that the guest
driver is going away. A diagnostic build sent it from StopDevice, just before
BAR0 is unmapped, with an all-zero 8-byte payload (`bInPMTransition` = 0,
`bGc6Entering` = 0, `newLevel` = 0 in the public 535.309.01
`g_rpc-structures.h`). It read the descriptors before and after.

One run on `vgpu-round-c04` (round r0009, base b0004, trial 2026.11.30.6404,
source `37366461` plus the diagnostic, `OSVGPU_INTERNAL_UNLOAD_RPC=1`),
2026-11-30:

| Step | Result |
| --- | --- |
| Install, cold boot | Code 0; both descriptors zero before ring setup. |
| `pnputil /disable-device` | StopDevice 0. `UnloadRpcStatusTrace` 0. |
| Descriptors before and after the RPC | Send `0x27fc4c80b`, receive `0x27fc4b80b`, unchanged. They name the first start's pages. |
| `pnputil /enable-device` | Code 43. `RingInheritedDescriptorTrace` 1, prepare path 0, `StartTrace` `0xac0000182` (stage 10, `0xc0000182`). The second start read the same two descriptors. |

The host's plugin process for c04 logged `Guest driver unloaded!` at 17:57:19,
the same second the session logged the disable. In the 535.309.01 plugin, that
string is referenced from the function both function 47 handlers jump to, so the
plugin did run its unload handling. The guest saw no bugcheck, minidump or display 4101 event, and
the host kernel journal for the run had no NVRM Xid.

So the unload RPC alone does not fix the restart: the host accepts it and the
descriptor words the driver checks stay as they were.

## What is not known

- Whether the plugin retires its ring mappings in that handler. The words in
  BAR0 do not show it. The handler was only partly traced in the binary.
- Whether the host would accept new rings after an accepted function 47. The
  run did not try: the driver's check refused before any write.
- What NVIDIA's own guest driver does on a disable and enable with this host.

## What a guest-only fix would have to do

An older driver did publish new rings over valid descriptors once, after a warm
reboot and without function 47: its first RPC timed out (the "baseline warm
restart" row in `g01-warm-restart-20261119.md`).

Two routes are left. Both need a change to the ownership check, and neither was
tried here:

1. After an accepted function 47, publish new rings over the stale
   descriptors. The old pages are never freed, so a late host access to them
   would land in memory the driver still holds, as long as Windows has not
   rebooted. The new start would need proof that this is the same boot and
   that the unload was accepted (for example a volatile registry key with the
   two old PFNs), because after a warm reboot the same descriptors name pages
   Windows has reused.
2. Adopt the old rings: map the kept pages again and continue at the host's
   ring positions. It needs the same proof, and the ring state would have to
   survive the driver being unloaded.

## Route 1 was tried: the host refuses new rings (card #197, 2026-12-03)

The owner authorized the BAR0 writes for one run. Trial 2026.12.3.6197, built
from the #197 patch with `OSVGPU_INTERNAL_SAME_BOOT_UNLOAD=1`, ran on c01 in
one Windows boot:

- Cold start: Code 0, and the control draw and readback passed.
- Disable: function 47 returned status 0 and the plugin logged `Guest driver
  unloaded!`. Both descriptors were unchanged across the RPC. The proof (one
  24-byte volatile value with the two old PFNs) was written.
- Enable: the proof was read and deleted, new rings were allocated and their
  descriptors written to BAR0, and BAR0 read back the new values.
- The plugin logged `Ring (0x2) is already valid: new PA=0x27ffae000, current
  PA:0x27ffce000` and the same for ring `0x3`, and kept the old pages.
- The first RPC of the new start timed out. The device showed Code 0 for about
  2 seconds, then Code 43. The draw failed with "adapter not found".
- No bugcheck in the guest and no Xid on the host.

So after an accepted unload the host still treats the old rings as current and
ignores new descriptors. Route 1 is closed on this host (vGPU manager
535.309.01). Route 2 is untested. Limits: one disable and enable on one slot;
the proof's guard cases were checked offline only (review on #197).

The patch is not merged. It, the review and the run's evidence are on card
#197; the run directory was
`tmp/runs/G01/takeover-197-20261203T032144Z/`.

## Route 2: adopt the old rings (card #393, offline)

What the host leaves and what only the driver knew, from #197's evidence and
the source:

- BAR0 keeps both descriptors after an accepted unload (send `0x27ffce80b`,
  receive `0x27ffcd80b` in #197). They carry IN_PAGE (`0x800`), so the live
  ring positions are in the ring pages, not in BAR0: put at +8, get at +12 of
  each page. The guest writes send put and receive get; the host writes send
  get and receive put. The message descriptor of the last RPC sits at
  send-page offset 0 (`osvgpu_build_retained_next`).
- BAR0 `SEND_PUT` is only the guest's doorbell copy of send put. The one BAR0
  index read in #197 (`RpcBarIndexTrace` 0x8 at the failed start) showed the
  guest's own put and a `SEND_GET` of 0, so BAR0 does not mirror the host's
  get.
- The page contents after the unload were not captured. The last positions
  seen were 0x298/0x298 (`CreateAllocationRpcIndicesTrace` at disable); the
  unload RPC moves both rings one entry further.
- Kept only in the driver's memory: the kernel mappings of the send, receive
  and message pages, the message page's PFN (the host sees it only in ring
  entries), and the RPC sequence counter. Startup RPCs use fixed sequences
  1 to 5 and fixed RM handles, so a fresh start repeats them as after a cold
  boot. The host-visible pages of the old session's channels and memory are
  never freed either.
- Windows will not map these PFNs again: a November build that tried
  `MmMapIoSpace` on inherited ring PFNs in guest RAM got `0xc000009a`
  (`RingMapSendStatusTrace`). The contiguous allocations, and their kernel
  mappings, outlive the driver image (DriverEntry ran again between disable
  and enable in #197).

The switch `OSVGPU_INTERNAL_SAME_BOOT_ADOPT=1` (on by default since #547) replaces
#197's publish step. StopDevice leaves a 72-byte volatile record (#197's key,
value named by the instance ID): the three PFNs and kernel addresses, the
positions and the sequence counter. The next start reads and deletes it. It
adopts only if BAR0 names the record's ring pages, each kept address is still
a valid kernel mapping of its PFN, and both rings are at rest in range. It then
writes no descriptor and sends guest info at the host's position with the
descriptor at offset 0. `RingAdoptTrace` says why a start did or did not adopt
(0 cold, 1 adopted, 2 no record, 3 bad record, 4 descriptors, 5 mapping,
6 positions, 7 context).

### Native result of arms A and B (G03, c03, 2026-12-03)

Both arms adopted the rings on the guest side (`RingAdoptTrace=1`, positions
in the pages equal to the record and to BAR0) and both ended at Code 43.

- Arm A sent function 47 on disable. After `Guest driver unloaded!` the
  plugin logged `RPC RINGs are not valid` and ignored the kick on the adopted
  rings: guest info timed out (stage 11). No guest-only route exists after an
  accepted unload; the host would have to re-arm its ring mapping.
- Arm B sent no function 47. The host processed RPCs on the adopted rings
  (replies, positions advanced). Message 1 was answered `guest VGX version is
  already initialized`, result 0x40, which the driver already accepts, and
  ALLOC_ROOT of 0xc1d00001 failed with `Trying to add a duplicate resource
  entry`, result 0xff100004 (stage 12). The transport works; the old RM
  session is still alive.

### Arm C: free the old session, then start as usual
On 2026-12-08, the arm C restart on c03 returned problem 0 with a new
LUID, a healthy ringlog, StartTrace stage 12, RingAdoptTrace 1 and session
resume status 0 (run-20261208T002424Z-faf54c66). The previous default
returned Code 43 at stage 10 on c01, c02 and c04 because BAR0 retained valid
descriptors. The `restart-adopt-off` profile preserves that control.

Arms A and B are retired (records of version 2 are refused). With the switch
on, StopDevice sends no function 47. It frees the root client 0xc1d00001
(function 10, hRoot = hObjectOld = the client), first with hObjectParent 0
(NV01_NULL_OBJECT, the form the 535 guest RM uses for a client) and, if RM
refuses that, with hObjectParent = the client (the NvRmFree form). RM frees
every object below a client with it: the device 0xc1d10001, the subdevice,
the TSGs and channels, system and video memory, context DMAs, VA spaces and
the GPU-MMU builds' per-process spaces, all of which this driver allocates
under the one client. The record carries the result (0 freed, else RM's
refusal) and is written whenever the free got a valid reply.

On the next start over adopted rings, guest info's 0x40 is accepted as before.
Then, before ALLOC_ROOT: if StopDevice did not free the client, the start frees
it the same way. If StopDevice reported the free but ALLOC_ROOT is still
refused, the start frees once more and retries ALLOC_ROOT once. A refused free
still sends ALLOC_ROOT, so the trace shows what the host kept. Everything
after ALLOC_ROOT is the cold-start sequence with new pages and the same fixed
handles.

Why free rather than reuse the old handles: a restarted driver knows nothing
of the old channels' GPFIFO and semaphore state, its system pages, its video
memory heap or its GPU VA layout, all of which it would have to reconstruct
exactly; and a session that is never freed leaks the vGPU's framebuffer with
every restart. A client free is the path every guest process exit takes on
the host, it touches no ring or guest-info state (those belong to the VM's
plugin instance, not to an RM client), and after it the startup is the
tested cold-start path.

Why free at StopDevice and again at start: freeing at stop returns the
framebuffer and channels to the host as soon as the driver goes, leaves no
stale session while the device is disabled, and matches what a Linux guest
driver does before it unloads. The start-side free covers a stop whose free RM
refused, and a host that acknowledged a free but still holds the client.

Traces: `SessionFreeStopTrace` and `SessionFreeStartTrace` (RM result per
parent form, low dword parent 0, high dword parent = client, 0xffffffff not
sent or no reply), `UnloadRpcStatusTrace` (NTSTATUS of the stop-side free),
`RingAdoptSessionTrace` (the record's result), `RingAdoptGuestInfoTrace`
(message 1's result on adopted rings), `SessionResumeTrace` (bits 32..39:
1 ALLOC_ROOT direct, 2 freed at start first, 3 freed and retried after a
refused ALLOC_ROOT; low dword: ALLOC_ROOT's RM result) and
`SessionResumeStatusTrace`.

Uncertain until a native run: which parent form the plugin accepts for a
client free; whether its resource table drops the child entries of a freed
client (if not, ALLOC_SHARE_DEVICE of 0xc1d10001 is the next duplicate); and
whether freeing the client while the console still shows this driver's
primary has side effects. Function 47 is no longer sent by any build; real
unloads (shutdown, removal) send none, as before #197.
