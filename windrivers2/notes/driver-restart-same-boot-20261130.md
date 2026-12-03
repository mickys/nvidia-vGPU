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
