# G01 Windows warm restart and RPC ring ownership

Read-only preflight on edi matched QGA hostname `WD-W11-01`, libvirt
domain `windrivers-w11-01` UUID `0e6aa2c7-7e00-4c6b-ac83-a61f17fffff9`,
and its live mdev `8de4b9d9-50d8-413d-82e6-1562d3f03743` (nvidia-945,
parent `0000:0e:00.0`). The live sda is
`/mnt/ssd4tb1/machines/testing/windrivers/guests/G02/desktop-t3-effbd270/baseline-0f5aacf/phase2-desktop-t3-182ac8eb.qcow2`,
inode 9838990, matching the prior G01 recovery capture despite the G02
directory name. The running adapter reported Code 0.

## Hardware evidence

The November 18 phase-2 transcripts are in the controller's
`t3-182ac8eb/windrivers2/tmp/phase2-w11-01` worktree. Windows System event
1074 confirms both tests requested ordinary guest restarts. In the .326
candidate test, libvirt domain ID 272 and the mdev sysfs inode 102466
persisted across Windows boots.

| G01 attempt | Descriptors before ring setup (send / receive) | Result |
| --- | --- | --- |
| Baseline warm restart | `0x27ffb080b` / `0x27fe3f80b` | Took the fresh allocation path despite valid inherited descriptors. First RPC timed out at StartDevice stage 11, `0xc00000b5`. |
| .326 cold start | `0` / `0` | Fresh allocation path 3, StartDevice succeeded. |
| .326 warm restart | `0x27ffbe80b` / `0x27ffbd80b` | `RingInheritedDescriptorTrace=1`. Stage 10 failed at ring preparation with `0xc0000182`, before either allocation or the first RPC. PnP reported Code 43. |
| .326 fresh-worker recovery | `0` / `0` | Fresh allocation path 3 and Code 0 with the same signed SYS hash and overlay. |

See `baseline-warm-registry.txt`, `candidate-{cold,warm,recovery}-summary.txt`,
`candidate-before-warm-host.txt`, and `candidate-warm-host.txt`. The November
19 cold-boot logs in `/tmp/w11-01-coldboot` separately show a full QEMU
shutdown/start on the same overlay and mdev UUID, zero descriptors before
allocation, Code 0, and 120 successful frame observations matching the
expected pixels with zero late frames. See `rings.txt`, `qemu-events.txt`,
`final-health.txt`, and `combined.txt`.

## Missing host reset guarantee

A newly booted miniport has no ownership of the prior Windows session's
physical pages. The current prepare path rejects either valid inherited
descriptor. The documented BAR sequence publishes new rings and acknowledges
replies. It provides no acknowledged unregister or worker reset. Clearing
the BAR words alone cannot establish that the worker released the mappings
or stopped accessing old pages. The WDDM reset callback does not reset the
host worker.

The loaded VFIO module srcversion `D97120D30FE0A7EE71E96EC` matches the
local patched 535.309.01 build on edi. Its `nvidia-vgpu-vfio.c` advertises
`VFIO_DEVICE_FLAGS_RESET` and handles `VFIO_DEVICE_RESET` by posting
`NV_VFIO_VGPU_EVENT_VM_REBOOT`, waiting for plugin completion and cleaning
up guest resources. The reset exit path overwrites the event or wait result
with `do_vf_flr()`, which returns zero for a non-VF parent such as G01's.
Thus an ioctl success alone cannot establish that the plugin completed the
reset. The running domain uses QEMU 11.1.2 (local dirty build). The saved
logs do not show whether QEMU issued the ioctl at the warm restart or how
the worker handled the event.

Ordinary restart needs a per-mdev reset that quiesces worker and DMA
access to the old guest pages before they can be reused, retires the old
ring mappings and RPC state, clears the exposed descriptors, and reports
completion or failure before the next Windows boot can publish rings.
The warm evidence establishes that this guarantee is missing end to end.
The failing layer still needs host-side reset tracing on the target mdev.

The initial investigation used the existing restart records and
read-only live checks.

## G01 process capture on November 19

G01 was running the signed .326 miniport with Code 0. Before restarting,
the controller verified the live overlay and inode documented above, the
target mdev and its parent, and the inactive libvirt definition and TPM
socket needed for the established G01-only shutdown/start. Windows event
1074 recorded `shutdown.exe /r` at 13:42:10.763 UTC. Libvirt
`qemu-monitor-event` and timestamped `strace -f -ttt -T -y -e trace=ioctl`
were scoped to this domain, its QEMU process, and its vGPU worker.

| UTC on edi | Reset evidence |
| --- | --- |
| 13:44:25.860050 | QEMU PID 231597 issued `VFIO_DEVICE_RESET` on fd 39, its VFIO device fd for G01. The mdev's IOMMU group was 41, open on QEMU fd 36. |
| 13:44:25.909613 | Worker PID 231611 issued `NV_VFIO_VGPU_NOTIFY_POWER_OP` (`_IOWR('q', 0x0b, 16)`) on `/dev/nvidia-vgpu3`. The syscall returned 0 in 14 µs. The worker's startup journal identifies the G01 mdev UUID. |
| 13:44:25.914910 | The VFIO reset syscall returned 0 after 54.860 ms. |
| 13:44:25.938 | QMP reported `RESET` with `{"guest":true,"reason":"guest-reset"}`. |

QEMU PID 231597, domain ID 293, worker PID 231611, and mdev inode 102967
persisted through the warm reset. The worker notification inside the
reset window and the 55 ms reset duration show that this attempt reached
the VFIO reset path and received a prompt worker reply, well inside the
25 s kernel wait. The target worker and kernel journals contained no
matching reset error in that window.

The syscall trace shows the notification opcode and syscall return. The
worker's `NV_VFIO_VGPU_NOTIFY_POWER_OP_PARAMS.returnStatus` and the ioctl
envelope's output `status` were opaque to strace. The matching module's
`vgpu-devices.c` routes the notification to
`nv_vfio_vgpu_notify_power_op()`, which copies `returnStatus` into the
pending operation and wakes the waiter. Its transport return is separate
from the payload. The reset exit in `nvidia-vgpu-vfio.c` replaces the
reset result with the FLR result, so a worker-reported failure and a
worker-reported success with stale state remain distinguishable only
with explicit status evidence.

Windows boot event 12 was recorded at 13:44:46.794 UTC. The fresh ring
prepare at 13:45:14.202 UTC saw send and receive descriptors
`0x27ffce80b` and `0x27ffcd80b`. Their PFNs match the allocations
`0x27ffce` and `0x27ffcd` recorded before the restart.
`RingInheritedDescriptorTrace=1`, prepare path 0, and
`RingPrepareStatusTrace=0xc0000182` show that the page ownership guard
stopped the new miniport before ring allocation. `StartTrace=0xac0000182`
and PnP Code 43 confirm the failure. The exposed descriptors survived the
reset and reply. These observations cannot establish whether the worker
still held mappings or could still access the pages.

The next diagnostic is to capture the G01 worker's power-op
`returnStatus` and the notification envelope status at the ioctl boundary,
then correlate them with the inherited-descriptor check. A failure
status would locate the problem at the worker reset and its propagation
through the VFIO result. `NV_OK` with the same inherited descriptors
would show that reported success precedes complete retirement of the
guest-visible ring state. The kernel's existing cleanup removes guest
PFN bookkeeping, BAR1 mappings, and its mapping cache. The test still
needs separate evidence of worker mapping and DMA quiescence before the
guest ownership guard can be reconsidered.

G01 shut down cleanly at 13:48:42.597 UTC. Its dedicated TPM helper
exited with QEMU and was relaunched against the same TPM state directory
before the 13:49:22 UTC start. Domain ID 309, QEMU PID 1618716, and worker
PID 1618730 came up with the same overlay and mdev inode 102967. At
13:49:41.924 UTC the same signed SYS hash recorded zero incoming
descriptors, fresh allocation path 3, and prepare status 0. PnP
reported Started with problem code 0 and QGA responded.

Raw captures are under `/tmp/g01-reset.vhAeFG` on edi. The controller
directory of the same name contains the host extracts, Windows PnP and
ring telemetry, and the recovery record.

The packaged status tool now has a read-only `--ring-startup` mode. A live
read on the recovered G01 guest exited 0 and reported attempt time
`0x01DD782CD3DB5157`, path 3, both incoming descriptors zero, both allocation
statuses zero, and prepare status zero. The inherited-descriptor flag was
also zero. This checks the tool against the recorded cold start. It does
not exercise another restart or establish host-side mapping retirement.

## Isolated host prototype

The 535.309.01 VFIO reset prototype preserves failed worker results for
one opt-in mdev UUID. It leaves the mappings in place on failed
acknowledgement and rejects another reset on that mdev instance. The
worker's notification contains only a status, which cannot distinguish a
late reboot reply from a shutdown reply. The prototype therefore keeps
the existing shutdown behavior and requires evidence of worker retirement
before it can support safe page reuse.

The scratch build targeted edi's `6.1.0-0.deb11.52-amd64` kernel and
matched all 135 baseline import CRCs. Its only new import,
`param_ops_charp`, matched the kernel's Module.symvers. The prototype
module SHA-256 is
`44793275034de9187017a81b4d7f4607522d6f7664f81c7a9df9a784b2fcb4c4`.
The live module retained srcversion `D97120D30FE0A7EE71E96EC`.

Patch, mock tests, and logs are in
`windrivers2/out/host-reset-prototype.Dco6B5/`. The built module is
`edi:/var/tmp/osvgpu-reset-prototype.PW0n1M/kernel/nvidia-vgpu-vfio.ko`.
The prototype has only been built and tested offline. A hardware run
requires separate deployment authorization because the VFIO module is
shared across guests on edi.
