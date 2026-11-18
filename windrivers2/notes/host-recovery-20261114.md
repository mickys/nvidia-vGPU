# Host recovery 2026-11-14 07:20–09:40 UTC (performed by coordinator)

Timeline and actions taken on `edi` after the w11-04 vfio oops cascade
(follows `notes/w11-04-vfio-reset-oops-20261114.md`).

1. `libvirtd` was crash-looping. Cause: two libvirtd processes from the
   09:19 restart were stuck in D state in `vfio_group_fops_open` on the
   poisoned mdev `c8db2323`; they survived SIGKILL and held
   `/run/libvirt/*.sock` and TCP 16514, so every new start failed with
   `Unable to bind to port: Address already in use`.
2. Fix attempt: unlinked the stale UNIX socket paths and added a systemd
   drop-in `/etc/systemd/system/libvirtd.service.d/recovery-no-listen.conf`
   (drops the hard-coded `-l` so no TCP/TLS listen). The daemon then came up
   on the UNIX sockets. The drop-in is still in place; remove it at the next
   planned maintenance window if remote TCP libvirt is wanted again.
3. The new daemon reaped the paused mid-start QEMUs: all `windrivers-w11-*`,
   `FGP-DSS-*` and `pde-boundary-fresh-20261114` domains became shut off;
   their mdevs auto-removed. The two running Debian domains were untouched.
4. At **09:23:21 the host rebooted itself** (kernel panic after the repeated
   `nv_vgpu_vfio_open` oopses). This cleared the D-state tasks, the zombie
   QEMU (3213679) and the poisoned worker state.
5. After reboot the NVIDIA stack was down (no modules). Ran
   `/opt/vgpu/scripts/vgpu-up.sh` (log `/opt/vgpu/logs/vgpu-up-20261114-093050.log`):
   FLR + nvidia.ko + nvidia-vgpud (spoof) + nvidia_vgpu_vfio.ko + zfmulti +
   mdguest + nvidia-vgpu-mgr. 22 mdev types registered.
6. Recreated mdevs on `0000:0e:00.0`, type `nvidia-945`:
   - `8de4b9d9-50d8-413d-82e6-1562d3f03743` (windrivers-w11-01)
   - `d09191a1-9f2a-4b1e-aa85-1eb870637d73` (windrivers-w11-02)
   - `6f73ca47-45cd-4d06-ba4c-318e9c42bacc` (windrivers-w11-03)
   - `7feddecf-cf1a-41f3-8d47-6f87194ca48c` (Linux lane service guest)
   `c8db2323-…` was intentionally **not** recreated (w11-04 stays shut off;
   its stale worker caused both oopses).
7. `windrivers-w11-01` started cleanly on the fresh mdev; QGA answers
   (`WD-W11-01`), ping OK. Its vGPU worker is fresh — no rings registered —
   so the w11-04 stale-ring failure mode does not apply; first install of
   package 0.1.0.15/0.1.0.16+ will exercise the allocate-and-publish path.

Delegated next: GPT-6-Luna (medium) agents — (A) install/trace/fix loop on
w11-01 toward function 1 + COPY0, (B) read-only protocol audit of
`src/kmd/wddm.c` + `wire.c` against the captured 535 evidence.
