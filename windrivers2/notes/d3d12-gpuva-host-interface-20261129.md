# Host interface for VidMm-owned GPU virtual addressing (2026-11-29, card #25)

## Answer

**The host gives a usable interface.** On a live channel a guest can reserve GPU
address space at an address it chooses, map its own pages there, unmap them, and
map different pages at the same address. A GPU copy then reads the new pages.

**Model chosen: a miniport-managed mapping layer** over the host's reserve, map
and unmap calls. VidMm keeps its page tables, and no hardware reads them. The
miniport turns each leaf `UPDATE_PAGE_TABLE` into host map and unmap calls in a
host VA space that belongs to that process.

This answers the prerequisite in `d3d12-device-dependencies.md`. It does not show
that VidMm's contract can be met in full: see *Open for card #26*.

## Native evidence

Test-only escape, miniport switch `OSVGPU_INTERNAL_VA_REMAP_PROBE` (off by
default), run with `osvgpu-copy-escape.exe --va-remap <address>`. Signed trial
2026.11.29.5110, child `c01` on base `b0003`, host plugin 535.309.01, after a
cold boot. It uses the miniport's copy-engine channel and VA space, outside
Windows' GPUVA path.

Steps: register two guest pages (function 4); reserve 64 KiB at the chosen
address (52 with `FIXED_ADDRESS_ALLOCATE`); map page A at address + 0x3000 (14);
copy a page from there with the GPU and compare all 4096 bytes; unmap (15); map
page B at the **same** address; copy and compare; unmap; map A there again; copy
and compare; unmap and free everything. The usual copy source page is filled
with other bytes first, so a copy passes only if the GPU read the chosen address.

| Run | Address | Result | Second dword read: A, B, A |
|---|---|---|---|
| 1 | `0x700000000` | all steps (`stages=0x3ff`) | `a11a0001`, `b22b0001`, `a11a0001` |
| 2 | `0x2000000000` | all steps | same |
| 3 | `0x700000000` again, after release | all steps | same |

The host reported the requested address for every reservation and map. The
ordinary copy test passed before and after (once, then 4 times). No bugcheck, no
NVRM Xid.

A first run (trial 5109) was refused at page registration with `0x19`
(`NV_ERR_INSERT_DUPLICATE_NAME`): the test had picked `0xc1df0001`, which is the
miniport's NVENC object. The test now takes handles from the driver's resource
handle allocator.

## What the host lets a guest do

From static analysis of the deployed `libnvidia-vgpu.so.535.309.01` (SHA-256
`e5e09b3c…764a`; 14 bytes differ from NVIDIA's, none in this code), NVIDIA's open
535.309.01 sources (`9756a4df`), and the earlier live records in
`w11-04-inventory-20261112.md`. `tools/decode_vgpu_plugin_dispatch.py` prints
the dispatcher's table; it agrees with the six handler addresses seen earlier on
the running plugin (functions 4, 5, 14, 51, 52, 54).

| Function | Handler | What it does with the request | Native |
|---|---|---|---|
| 9, class `FERMI_VASPACE_A` | | one VA space per object; the compute isolation path already creates one per process | in use by the driver |
| 52 `ALLOC_VIRTMEM` | `0xe6f90` | copies flags, size, alignment, range and **offset** into the host allocation. It adds flag `0x4000`, and rewrites other flag and range bits only for some VA-space or plugin settings that were not met here | fixed address: shown above |
| 14 `MAP_MEMORY_DMA` | `0xe8140` | passes offset, length, flags and `dmaOffset` to the host ioctl `0x57`; clears `KERNEL_MAPPING`, may add `CACHE_SNOOP` | fixed 4 KiB map: above. Multi-page range maps: driver .267 |
| 15 `UNMAP_MEMORY_DMA` | `0xe8c80` | payload `0x28` (`NVOS47`), host ioctl `0x58`. **No length**: removes the whole mapping that starts at `dmaOffset` | shown above (first use by this driver) |
| 10 `FREE` | `0xa2f60` | frees the reservation or the memory object | in use |
| 200 `INVALIDATE_TLB` | `0xc0df0` | returns an error unless plugin dword `+0x1474` is non-zero. It read 0 on the running plugin on 2026-11-12; not read again | not tried |
| 54 `SET_PAGE_DIRECTORY` | `0xbdd80` | translates only the root address, through a 2 MiB table; the all-channels path requires video memory (2026-11-12 analysis) | not tried |
| 53, 56, 61, 79 (`UPDATE_PDE_2`, `TRANSLATE_GUEST_GPU_PTES`, `UPDATE_GPU_PDES`, `UNSET_PAGE_DIRECTORY`) | have handlers | **not analysed** | not tried |

### Page sizes

Only **4 KiB** pages were mapped. The map flags' page-size field (bits 11:8:
4 KiB, big, huge) and the reservation's attribute reach the host RM unchanged, so
64 KiB or 2 MiB may be possible with physically contiguous, aligned backing. That
is not tested.

### Synchronisation with running work

- Each call is synchronous: the reply comes after the host ioctl returns.
- In NVIDIA's open sources, unmap invalidates the TLB unless the caller asks to
  defer it (`dmaFreeMapping_GM107`, `gvaspaceInvalidateTlb`), and does **not**
  wait for engines to go idle. The host runs NVIDIA's proprietary build of this
  release, so this is a reference, not proof.
- The runs above show no stale translation after unmap and remap **with the
  channel idle**. Unmapping under running work was not tested.
- So ordering is the guest's job: change a mapping only after the work that uses
  it has retired. VidMm's paging fences give that order for evictions; the
  miniport must apply its host calls in that order. `DXGK_GPUMMUCAPS` also has
  `PageTableUpdateRequireAddressSpaceIdle`. Do not rely on `INVALIDATE_TLB`, and
  do not set the defer-invalidation flag.

## Why this model

**Real page tables** would need the channel to walk the tables VidMm builds. The
only call examined for that, 54, translates the root address and nothing in the
tables below it; entries would need host addresses that the guest does not have.
Functions 56 and 61 may exist for exactly that translation; they were not
analysed, so this note does not show that real page tables are impossible. It
shows that the mapping layer rests on calls that work today.

**The mapping layer** fits the WDK interface (10.0.26100.0 `d3dkmddi.h`):

- `DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE` carries `hProcess`,
  `PageTableLevel`, `FirstPteVirtualAddress`, the entries and `UpdateMode`, so
  the miniport knows which addresses a leaf update changes without walking
  VidMm's tree.
- `DxgkDdiSetRootPageTable` gives a context's root table; the miniport only has
  to pick the host VA space and channel that belong to that process. A channel's
  VA space is fixed when its channel group is created, so that is one channel
  group per process, as `OSVGPU_INTERNAL_PROCESS_COMPUTE` already does.
- The miniport already sends host calls from `DxgkDdiBuildPagingBuffer` (the
  aperture unmap of section-backed and standard surfaces).

Constraints it brings:

- **Bookkeeping.** With no length on unmap, the miniport must record every
  mapping. Changing part of one means unmapping all of it and mapping the rest
  again, so the rest is briefly unmapped and its users must be idle. Mapping in
  64 KiB units bounds this.
- **Physical addresses.** A `DXGK_PTE` (`d3dukmdt.h`) gives a valid bit, a
  segment number, a 4 KiB or 64 KiB page-table page size and a page address. A
  host map names a registered memory object and an offset, not a physical
  address, so entries must be resolved to objects: aperture entries through the
  miniport's aperture page table, other system pages by registering them
  (function 4).
- **Cost.** One host call per mapped or unmapped run. In #13's session 99.7 % of
  replies arrived within 250 µs. By arithmetic, not measurement, 4 KiB maps would
  be 256 calls (about 64 ms at 250 µs) per MiB, and 64 KiB runs 16 calls (4 ms).
- **Address range.** Reservations were tried at 28 GiB and 128 GiB, 64 KiB each.
  The upper limit, the largest reservation, and ranges the host keeps for itself
  are unknown. VidMm's range must also avoid the compute memory windows and the
  driver's own host-placed allocations, which start at `0x100000000`.

## WDDM 2.9 without GPU virtual addressing

**Not established.** The Microsoft pages read for this note
([GPU virtual memory in WDDM 2.0](https://learn.microsoft.com/en-us/windows-hardware/drivers/display/gpu-virtual-memory-in-wddm-2-0),
[GpuMmu model](https://learn.microsoft.com/en-us/windows-hardware/drivers/display/gpummu-model))
say GPU virtual addressing starts with WDDM 2.0 and do not mention Direct3D 12.
It cannot be observed with today's driver: its `OpenAdapter12` reports no
supported version on purpose (`d3d9-d3d12-device-creation-20261129.md`), so the
runtime has nothing to get further with. The expectation that it cannot host a
device stays an expectation until there is a D3D12 device DDI to try.

## Open for card #26

1. When the host calls must run for each `UpdateMode`. The
   [UPDATEPAGETABLE page](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dkmddi/ns-d3dkmddi-_dxgk_buildpagingbuffer_updatepagetable)
   requires immediate update only for the paging process's initial tables; the
   pages read give no timing or TLB ordering rule otherwise.
2. The address range and reservation sizes VidMm asks for, against the host's
   limits. Test the largest reservation first.
3. Unmap and remap while other work runs on the same VA space.
4. 64 KiB pages: whether VidMm can be kept to them, and whether the host maps
   them.

## The mapping layer (card #99, 2026-11-30)

Built behind `OSVGPU_INTERNAL_GPUMMU` (default 0). **Tested offline only; no
VidMm update has reached the host through it yet.**

`src/kmd/osvgpu_wddm_gpuva.inc` is the bookkeeping, on its own: leaf entries to
host calls through a table of operations.

- A mapping is a run of valid pages inside one 64 KiB unit, with a host memory
  object of its own over those pages (function 4). So a run's pages need not be
  contiguous in memory, and no allocation's host object is borrowed or kept
  alive by a mapping.
- An update unmaps only the runs whose pages it changes. A changed run's
  surviving pages are unmapped for a moment.
- Reservations (function 52, fixed address) cover 2 MiB and live while the span
  has a run. Nothing is mapped below 64 KiB.
- The first host refusal marks the space failed: the host no longer matches
  VidMm's tables, so later updates make no host call.
- 4 KiB entries only. Read-only is not enforced; a zero-page entry is left
  unmapped.

The miniport (`wddm.c`) calls it from `DXGK_OPERATION_UPDATE_PAGE_TABLE` for
**one process**: the first, apart from the paging process, whose leaf update maps
something. That process gets a host address space of its own
(`FERMI_VASPACE_A`), which the new
`osvgpu_encode_alloc_virtmem_fixed_isolated` reserves in. Its record is torn
down in `DestroyProcess` and forgotten at device stop. A host refusal does not
fail `BuildPagingBuffer`, because nothing executes at these addresses until card
#100.

For the native check (switch on), the registry values say what happened:
`GpuVaSpaceStatusTrace`, `GpuVaMapCountTrace`, `GpuVaUnmapCountTrace`,
`GpuVaStatusTrace` (first failure), and for the first mapping or a failing
update `GpuVaAddressTrace`, `GpuVaStartIndexTrace`, `GpuVaEntriesTrace`,
`GpuVaFirstPteFlagsTrace` and `GpuVaFirstPtePageTrace`. The miniport takes these
values under `escape_mutex` and writes them after it: the mutex raises the IRQL
to APC_LEVEL, where `osvgpu_wddm_record_value` writes nothing.

The host calls and these paths are in `src/kmd/osvgpu_wddm_gpuva_host.inc`.
`make test-wddm-gpuva-host` runs them with the real wire encoders against a
stand-in adapter and host.

A system-memory entry's `PageAddress` goes to the host unchanged, as a frame
number. VidMm is its source, as it is for the pages of any allocation.

### Native check (card #148, 2026-11-30): the host refuses the first reservation

Slot c02, base b0004, vGPU only, signed trials built with
`OSVGPU_INTERNAL_GPUMMU=1` from `ef932e1c` (2026.11.30.6202, and 6203 with the
two traces below) and from `df47321f` plus this change (6206, see below). The
adapter starts with Code 0; on 6203 `osvgpu-d3d10-clear-test` and
`osvgpu-graphics-clear-test` pass. No new host Xid, no bugcheck. **No address
was mapped.**

- The second address space is accepted (`GpuVaSpaceStatusTrace` 0).
- The first update maps 2 entries at VA `0x10000`. The first entry is `Valid`
  with segment 0 (system memory); its page differed per boot (`0x2771cd`,
  `0x2697e0`, `0x26349f`, `0x103e00`).
- `GpuVaStatusTrace` `0xc0000001`: the host refused function 52, the
  reservation, with `0x1a` (`NV_ERR_INSUFFICIENT_RESOURCES`). For this first
  2 MiB region the layer asks for **`0x1F0000` bytes at `0x10000`**, because it
  maps nothing below 64 KiB.
- Two new traces say which call and answer: `GpuVaRefusedFunctionTrace` and
  `GpuVaHostResultTrace` record the first host call of a space that failed,
  frees included. A new space writes zeros, so an earlier boot's values do not
  pass as current.

**Which fixed reservations the host takes in that space** (6206, with a
throwaway probe that is not in the tree; each accepted one was then freed and
the free succeeded):

| bytes | address | address aligned to | answer |
| --- | --- | --- | --- |
| `0x1F0000` (the layer's) | `0x10000` | 64 KiB | refused `0x1a` |
| `0x1F0000` | `0x700010000` | 64 KiB | refused `0x1a` |
| 64 KiB | `0x10000` | 64 KiB | refused `0x1a` |
| 64 KiB | `0x700010000` | 64 KiB | refused `0x1a` |
| 2 MiB | `0x700010000` | 64 KiB | refused `0x1a` |
| 64 KiB | `0x100000` | 1 MiB | accepted |
| 64 KiB | `0x200000` | 2 MiB | accepted |
| 64 KiB | `0x700000000` | 4 GiB | accepted |
| 2 MiB | `0x200000` | 2 MiB | accepted |

So in these runs **every refused reservation started at an address aligned to
64 KiB only, and every accepted one at an address aligned to 1 MiB or more**.
It is not a floor on low addresses (`0x700010000` is refused, `0x100000` taken)
and not the size (64 KiB is taken at an aligned address, 2 MiB refused at an
unaligned one). The smallest accepted alignment (between 128 KiB and 1 MiB) was
not measured, nor why the host wants it; the 128 KiB big page of the
`FERMI_VASPACE_A` class is a guess, not tested. (An earlier build, 6204, took
2 MiB reservations at `0x200000`, `0x4000000`, `0x100000000` and
`0x700000000` and refused 64 KiB at `0x10000`; its probe changed address and
size together and did not settle this.)

Not reached: memory registration and mapping in that space, so assumption 1
(what `PageAddress` counts from) and the range map of assumption 3 are still
open. No aperture entry was seen in the first update.
`GpuVaDestroyStatusTrace` stayed absent, also after `dwm.exe` was restarted on
6203. From that I infer the followed process is not `dwm.exe`; the destroy
path's process match has not been seen to work natively.

### Assumptions the native check has to settle

1. An aperture entry's `PageAddress` is the page's number counted from the start
   of the segment, and a system-memory entry's is the frame number. The WDK
   header calls it the high 52 bits of a physical address. A page outside the
   aperture is refused, so a wrong guess shows as a failure, not as a wrong
   mapping, unless the value happens to fall inside the aperture.
2. `FirstPteVirtualAddress` is the address of the first entry in
   `pPageTableEntries`.
3. The host takes a fixed 2 MiB reservation, and a function 14 range map, in a
   second address space. The #25 probe showed 64 KiB in the shared one.
4. The host takes a second memory object over pages that an allocation has
   already registered.

### Limits

- Each run uses one resource handle suffix, and each reservation one, out of the
  65,503 the allocations also draw from. At 64 KiB a run that is under 4 GiB
  mapped.
- One host call per register, map, unmap and free: a fully mapped, new 64 KiB
  unit is two calls (and one reservation per 2 MiB).
