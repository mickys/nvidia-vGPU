# D3D12 adapter and device creation (goal 5, card #27), 2026-11-30

Since this note, card #28's first piece added command queues, pools and lists
([queues and submission](d3d12-queues-submission-20261130.md), offline only). What
is below describes the tree and the trials of this card.

## What works, and only with `OSVGPU_INTERNAL_D3D12=1` (default 0)

`D3D12CreateDevice` at feature level 11_0 succeeds on the vGPU and releasing the device works. **D3D12 is not
implemented**: no command queue, command list, heap, resource or descriptor heap can be made, so no GPU work can be
recorded or submitted. With the switch off the adapter offers no DDI version, as before.

The user-mode driver offers `D3D12DDI_SUPPORTED_0062`, answers the capability queries, creates the device and fills the
device, command list, command queue and extended features tables (`src/um/osvgpu_umd_d3d12_device.inc`).

- While it creates a device the runtime makes a root signature, shaders, fixed state, pipeline states and a command pool
  of its own and makes them resident. Those calls **succeed and make nothing**. The driver cannot tell the runtime's
  calls from an application's, so an application's root signature, pipeline state or command allocator also appears to
  succeed. Nothing can use them.
- A fence is a monitored fence the runtime gets from the kernel. The driver is told of it and must not refuse.
- Other creation of objects returns `E_OUTOFMEMORY`: a DDI create call may fail only with that (or device removed).
  Returning `E_NOTIMPL` removed the device.
- Every other slot returns `E_NOTIMPL`, or does nothing if it has no result.
- Format support is 0 for every format and the only sample count is 1.

## What the runtime requires

From `D3D12Core.dll` 10.0.26100.9818, found by tracing the driver calls, then with `cdb` breakpoints at the sites that
load `DXGI_ERROR_DRIVER_INTERNAL_ERROR` (public symbols from Microsoft's symbol server). The DLL carries a message for
each rule.

- `D3D12DDI_SHADER_CAPS`: wave lane counts and total lane count, even without wave operations.
- Shader models: 5.1 must be in the list.
- Memory architecture: `IOCoherent` TRUE on amd64; `CacheCoherent` only with `UMA`.
- Row-major layout caps: a non-zero element size; base offset, pitch and depth pitch alignments that are powers of two,
  at most 512, 256 and 256.
- Claiming 4x multisampling while the format table claims nothing failed device creation. With 1x only, all-zero format
  support was accepted.

Without the driver's `GetCaps` and device tables the runtime failed with `0x887a0004` (card #12).

## Native evidence (c03, one reset child per build)

`tests/test_d3d12_device.cpp` (`make d3d12-device-test`) and `osvgpu-api-probe d3d12`, run in the desktop user's
session:

| trial | `OSVGPU_INTERNAL_D3D12` | `OSVGPU_INTERNAL_GPUMMU` | result |
|---|---|---|---|
| 2026.11.29.5341 | 1 | 1 | all checks pass; D3D10 and D3D11 clear/readback probes pass |
| 2026.11.29.5342 | 1 | 0 | the same |

In both: the device is created at 11_0 (the highest level reported), a command queue and a committed buffer fail with
`E_OUTOFMEMORY`, a fence takes a signal from the CPU, the device is not removed, release leaves no reference, and a
second creation and release work. **So device creation does not need the GPU-MMU switch of card #26.** With `--warp` the
creation and release checks pass.

After 5341: adapter code 0, no `dwm` fault, no bugcheck (not rechecked after 5342). No switched-off package was run
natively on the handed-in tree.

Not run: fence waits or GPU signals, `ID3D12Device` calls other than those named, feature checks other than the
feature level, WoW64.

Offline, `test_umd_d3d12_adapter` still checks the switched-off DLL, and `test_umd_d3d12_device` compiles the
switched-on code into the test and checks the versions, capability rules, device creation and tables.
