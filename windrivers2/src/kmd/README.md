# Windows driver, not loaded

`osvgpu.sys` is not built here. The WDK package is a later phase.

The first kernel code will be a KMDF function driver that calls the portable
library in `src/wire.c`:

1. Match PCI `10de:26b1` and refuse any other device.
2. Require a 16 MiB BAR0. Map it. Do not write it during `AddDevice`.
3. Leave `nvlddmkm` stopped. Two owners of this function are a bug.
4. Apply `osvgpu_build_ring_setup` only after the phase-3 gate in `PLAN.md`.
5. Send function 1 with `osvgpu_encode_guest_info`, then read the result dword.
6. On remove, retire the rings before freeing the guest pages the host mapped.

Build products stay in `build/` and are gitignored.
