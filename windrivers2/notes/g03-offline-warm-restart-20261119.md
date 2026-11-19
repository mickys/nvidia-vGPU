# G03 offline warm restart ownership audit

The WDDM stop and remove callbacks cancel and join the vblank and
graphics completion timers, flush queued DPCs, wait for the diagnostic
snapshot worker, then unmap BAR0 and clear the DXGK interface.
Those operations quiesce the miniport's software callbacks. An executing
packet can still own its push buffer after those callbacks stop. Previously,
stop cleared the active flag and discarded the software queue, allowing a
subsequent start on the same adapter context to reuse that DMA backing.
Stop now latches a restart block when a packet is still active at timer
detach. This can also block a restart when completion is racing with stop.
Stop clears pending software preemption alongside the discarded queue.

A failed ring allocation or an early first-RPC failure can be unwound
locally while the pages are still unpublished. The latter path previously
unmapped BAR0 while preserving prepared pages, so retry could bypass the
incoming descriptor check. The cleanup now frees unpublished send, receive
and message pages, clears their pointers and PFNs, and also runs on stop
and remove. Once publication begins, even a failed initial exchange may
leave the host with guest addresses. The miniport preserves that backing,
as it does for other pages potentially referenced by the host. The
fresh-context valid-descriptor guard still runs before ring allocation.

The existing G01 host trace shows QEMU's VFIO reset and a worker
notification followed by inherited descriptors and a guarded failure on
the next Windows boot. The syscall returns do not expose the worker's
status payload or demonstrate DMA retirement. The host must acknowledge
a reset for the relevant mdev instance, quiesce worker and GPU accesses,
retire ring, RPC and DMA mappings and objects, and clear the exposed
descriptors before the next guest boot can reuse memory. The VFIO reset
result must propagate worker failure. See [G01 warm restart and RPC ring
ownership](g01-warm-restart-20261119.md) for the trace and offline prototype.
Windows timeout recovery remains unqualified.

G03 was scoped to source and offline build/test work. The archived G03
pre/post snapshots at `/tmp/vgpu-f296-batch/G03-evidence` record the .330
Code 0 rollback and matching live XML, disk identity, policy and driver
state from the preceding task. This audit made no deployment or guest
changes and required no guest rollback. No host prototype was deployed.
