# Target mdev reset and host VFIO fault — 2026-11-14

## Scope

This incident concerns only `windrivers-w11-04` (domain UUID
`afccf089-a738-40e1-8f22-e7538e140be9`) and its `nvidia-945` mdev
`c8db2323-c8d4-41c7-9995-c81c73ac0b44`, IOMMU group 42. The Linux, Tahoe,
and `windrivers-w11-02`/`windrivers-w11-01` guests were not stopped. The shared
vGPU manager was not restarted and host NVIDIA modules were not reloaded.

## Sequence and evidence

- The Windows guest shut down gracefully at 06:39:35 UTC after package
  0.1.0.13 was staged with `pnputil /add-driver`.
- The old mdev worker (PID 423601) exited. Starting the VM at 06:40:09 and
  again at 06:41:40 failed with `Device or resource busy`. Kernel messages
  said the driver could not terminate the old vGPU process and aborted because
  it had not been cleaned up.
- With authorization limited to the target mdev, it was destroyed and
  recreated. `virsh nodedev-create` ignored the XML UUID and created a random
  UUID (`8278d033-265e-4d8f-be7f-1c8bb58722ae`); that device was immediately
  destroyed. The original UUID was then recreated through the NVIDIA
  `nvidia-945/create` sysfs endpoint and verified in libvirt and sysfs.
- The next QEMU start reached VFIO group 42, then at 06:46:48 UTC the host
  kernel hit a NULL dereference at `nv_vgpu_vfio_open+0xe8/0x4d0` in
  `nvidia_vgpu_vfio`. The call came from `vfio_group_fops_unl_ioctl`; the
  faulting address was `0x81c`. QEMU PID 3213679 exited and is defunct.
- `nvidia-smi vgpu -q` still reports the other three mdevs active. The target
  domain is stuck in libvirt state `paused (starting up)`. The libvirt start
  request remains stuck in `remoteDispatchDomainCreate`; no further QEMU or
  mdev start attempt has been made.

## Driver work staged

`src/kmd/wddm.c` now reads and validates existing BAR ring descriptors, maps
and reuses valid send/receive pages, preserves their indices, and only
allocates/registers new ring pages when the BAR has no valid descriptors.
Version 0.1.0.13 builds and was staged before shutdown, but it has not run on a
fresh worker. The first-RPC failure diagnosis and earlier QEMU trace are in
`PLAN.md`.

## Recovery boundary

Do not restart `nvidia-vgpu-mgr`, reload NVIDIA modules, reset the physical GPU,
or touch another mdev. Further validation requires recovery of the stuck
libvirt start job and target mdev's NVIDIA VFIO state without affecting the
three active guests. Until that recovery is authorized and completed, the
Windows driver cannot be runtime-validated.
