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

This investigation used the existing restart records and read-only live
checks. No new restart, driver installation, BAR write, overlay change,
mdev operation, or shared-service change was performed.
