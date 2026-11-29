# Native D3D12 device creation dependencies

The G03 API matrix selected the OSVGPU DXGI adapter and called
`D3D12CreateDevice` with minimum feature level 11_0. It returned
`DXGI_ERROR_UNSUPPORTED` (0x887a0004). See
`tmp/runs/G03/v3-api-matrix-10/native/candidate-workload.stdout`.
That result does not identify which runtime check rejected the adapter.

At 563bf42bae90753d43a851b9c6e8053f36951b39 the package export check
expects only `OpenAdapter`, `OpenAdapter10` and `OpenAdapter10_2`
from the WDDM UMD. The WDK 10.0.26100.0 `d3d12umddi.h` contract
has a distinct `D3D12DDIARG_OPENADAPTER` and adapter function table,
with supported-version and capability queries, device creation and
destruction, and DDI table discovery and population. The existing D3D10/11
tables supply none of that ABI. Advertising a D3D12 interface version
requires a device and the requisite tables for that version.

The earlier G04 .75 capture gives a concrete first WDDM GPUVA dependency.
With GPU-MMU and virtual addressing claims enabled, DxgKrnl requested
`DXGKQAITYPE_GPUMMUCAPS` (13, input 4 bytes, output 24 bytes).
The miniport returned `STATUS_NOT_SUPPORTED` and adapter startup failed
with event 549 / `STATUS_DEVICE_CONFIGURATION_ERROR`. See PLAN.md,
candidate .75, ETL SHA-256
`71db1b04766221d15ef919381b0d1d00aaa7b930af63d860121e90ab361f5dfa`.

The current miniport leaves GPUVA and GPU-MMU disabled. WDK
`d3dkmddi.h` defines page-table level queries, root binding,
`DXGK_OPERATION_UPDATE_PAGE_TABLE`, and `DXGK_OPERATION_FLUSH_TLB`.
The current paging callback handles aperture map and unmap only.
The registered virtual submit callback returns `STATUS_NOT_SUPPORTED`.
The existing allocation path reserves private address space with
`OSVGPU_FN_ALLOC_VIRTMEM` and maps backing through
`OSVGPU_FN_MAP_MEMORY_DMA`. The fixed offset in that RPC is inside
the private reservation and does not establish VidMm ownership.

The first concrete KMD prerequisite is a verified host interface that can
bind a VidMm-owned address space to the execution context and install,
invalidate, and synchronize its mappings. This investigation found no
such contract in the current allocation and submission path. With that
contract, implement the matching MMU query and paging behavior and
exercise it through the registered callbacks with a fixture that checks
mapping lifetime and invalidation. A caps-only answer would describe
operations the miniport cannot perform.

**Update 2026-11-29 (#25):** the host does offer that interface: reserve, map,
unmap and remap at a chosen address work on a live channel. The model and its
limits are in `d3d12-gpuva-host-interface-20261129.md`.

## DX12 UMD discovery and runtime entry

The AMD64 API probe opens the selected OSVGPU DXGI adapter LUID with
`D3DKMTOpenAdapterFromLuid` and records the NTSTATUS from
`D3DKMTQueryAdapterInfo(KMTQAITYPE_UMDRIVERNAME, KMTUMDVERSION_DX12)`.
It prints the returned path as UTF-8. For a fully qualified fixed-drive
path it reads the AMD64 PE export table for `OpenAdapter12` without
loading or executing the file. A query failure, empty path, uninspectable
path or file, absent export, and forwarded export are distinct outcomes.

These are package discovery results. `D3D12CreateDevice(11_0)` still runs
independently and reports its HRESULT. Neither an export lookup nor the
process module list establishes an `OpenAdapter12` call. The probe reports
`OpenAdapter12Entry=unobserved` because it has no entry trace. Observing an
actual call would require a debugger breakpoint or equivalent entry
instrumentation scoped to the create call, with the module and LUID verified.
An absent export in the inspected binary establishes that this binary has
no named `OpenAdapter12` entry to invoke.

The earlier private G03 run verified rollback to the trusted
`2026.11.18.330` package (`oem7.inf`, device problem code 0). A standalone
probe on the unchanged guest can collect native query, export and HRESULT
evidence without rebuilding, signing, installing or changing any package
bytes. This is conditional on confirming the same package and guest
execution policy and obtaining guest-operation review. Existing evidence
is in `tmp/runs/G03/v3-api-matrix-10/native/result.json` and
`restored-loaded.stdout`.
