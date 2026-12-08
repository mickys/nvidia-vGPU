# D3D9 HAL and D3D12 device creation (2026-11-29)

Neither is a regression. **Neither device type is implemented**, and no native
pass for either is on record.

## History

- `planV3.md`, 2026-11-23, when D3D10 and D3D11 passed natively: Direct3D 9
  failed in `CreateDevice` (0x8876086a) and `D3D12CreateDevice` failed
  (0x887a0004). It lists what each needs.
- Release 357 and card #11's signed trial 5900: D3D9 HAL 0x8876086c, D3D12
  0x887a0004. The 4x D24S8 fix that restored D3D10/11 changes neither.
- On 11-23, when `planV3.md` said D3D9 still needed a user-mode entry point,
  `CreateDevice` returned 0x8876086a. The UMD exports one since `582bd7aa` and
  the call now returns 0x8876086c. Both are failures; why the code differs was
  not traced.
- A search of the `.log`, `.stdout`, `.txt` and `.json` files under `tmp/`
  found no recorded pass for either.

## Native check

Round child `c01`, base b0003, released driver 2026.11.27.357, Code 0, probe run
as the logged-on user with a kernel-process image trace. The probe was the release's own
`osvgpu-api-probe.exe` (SHA-256 `b074cbf0...3188`). Against the release source
snapshot (`tmp/runs/G03/release-357/snap`), main at `d1f55d1c` has the same
`osvgpu_umd_d3d12.inc`, `osvgpu_umd_d3d9_context.c` and probe source,
`osvgpu_umd_d3d9.c` differs only in its adapter-record size check, and the
miniport lines that set the WDDM version and virtual-addressing capabilities
are identical.

| Path | Result | osvgpu UMD |
|---|---|---|
| D3D11 (control, #11 not in 357) | `D3D11CreateDevice` 0x887a0020 | loaded |
| D3D9 | `GetDeviceCaps(HAL)` 0x8876086a, `CreateDevice(HAL)` 0x8876086c | loaded |
| D3D12 | `D3D12CreateDevice(11_0)` 0x887a0004 | loaded and unloaded |

D3D12 image order in the probe process:

```
+D3D12.dll +D3D12Core.dll +osvgpu-wddm-umd.dll -osvgpu-wddm-umd.dll -D3D12Core.dll -D3D12.dll
```

The probe loads `d3d12.dll` immediately before `D3D12CreateDevice`, and its
earlier export-table check maps the driver file as data, which raises no image
event. So the D3D12 runtime itself loads our UMD and then gives it up. This
replaces the "`OpenAdapter12` unobserved" state in
`d3d12-device-dependencies.md` as far as module loading goes. Which function the
runtime called, and what it rejected first, were not traced.

Miniport records: `DriverCapsWddmVersionTrace=10496` (WDDM 2.9),
`DriverCapsVirtualAddressingTrace=0`, `DriverCapsGpuMmuTrace=0`,
`NodeMetadataGpuMmuSupportedTrace=0`.

## Why each cannot succeed today

**D3D12**

- `osvgpu_d3d12_get_supported_versions` returns zero versions by design: there
  is no D3D12 device DDI, no device or DDI tables behind the adapter.
  `tests/test_umd_d3d12_adapter.c` asserts this.
- The miniport has no GPU virtual addressing. `d3d12-device-dependencies.md`
  records the missing prerequisite: a host interface that lets VidMm own the
  execution context's address space. Advertising the capability without it would
  describe operations the miniport cannot perform.

**D3D9**

- `osvgpu_umd_d3d9.c` returns a `D3DCAPS9` that is zero except for
  `DeviceType`, and two formats with only `FORMATOP_OFFSCREEN_RENDERTARGET`
  (no display-mode or 3D-acceleration operation).
  `tests/test_umd_d3d9_caps.c` asserts both.
- The device function table covers resources, lock, blit, clear, colour fill
  and flush. It has no draw, shader or pipeline-state functions, so raising the
  caps alone would advertise a device that cannot render.
- Which of these the runtime rejects first was not traced.

Both offline tests passed in card #11's sweep on `e00f7ef2` and with its fix.

## Scope

Implementing either is new driver work: a D3D9 rendering DDI, or a D3D12 UMD
plus GPU virtual addressing. Neither is needed for DWM, which uses D3D11.
32-bit D3D9 was not tested: the package registers no WoW64 UMD.

## Checklist

No row claimed that either works. Two rows are brought up to date:
`Direct3D 9 / Native HAL creation` (stays Blocked; its old result and "awaits
native deployment" were stale) and `Direct3D 12 / Device creation` (stays
Missing; native result added). The catalogue generator held the new descriptions at the recorded commit;
`nvos/catalog.json` takes the same two at publication.

## Repeat

Run the managed `d3d9-api-trace`, `d3d11-api-trace`, and `d3d12-api-trace`
manifests for the corresponding profiles. Each runs the staged probe in the
interactive session and saves its output, PID, ordered image events, miniport
capability values, and raw ETL. The D3D9 and D3D12 manifests select the enabled
probe profiles. To repeat a historical release observation, use the same
driver profile and staged probe as that observation.
