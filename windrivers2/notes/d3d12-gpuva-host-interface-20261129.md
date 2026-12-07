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
- Each 2 MiB span with a run has a "reservation" handle that its maps go
  through. As card #99 built it, that was a function 52 reservation at a fixed
  address; since card #182 it is the space's one virtual memory object (last
  section). Nothing is mapped below 64 KiB.
- The first host refusal marks the space failed: the host no longer matches
  VidMm's tables, so later updates make no host call.
- 4 KiB entries only. Read-only is not enforced; a zero-page entry is left
  unmapped.

The miniport (`wddm.c`) calls it from `DXGK_OPERATION_UPDATE_PAGE_TABLE`. As
card #99 built it, it followed one process, and #148 below ran that build; card
#100 gave every process a space of its own (last section). Each space is a
`FERMI_VASPACE_A`, with a base of 64 KiB since card #182. A host refusal does not fail `BuildPagingBuffer`: it fails that process's
space, and nothing is submitted on a failed space.

For a native check (switch on), the registry values say what happened:
`GpuVaSpaceStatusTrace` (the last space asked for) and `GpuVaSpaceCountTrace`;
over all spaces `GpuVaMapCountTrace`, `GpuVaUnmapCountTrace`,
`GpuVaStatusTrace` (the first failure of any space),
`GpuVaRefusedFunctionTrace` and `GpuVaHostResultTrace` (the first refused host
call); and for the first mapping or the first failing update `GpuVaAddressTrace`, `GpuVaStartIndexTrace`, `GpuVaEntriesTrace`,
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

### Where a fixed reservation can start (card #150, 2026-11-30)

Slot c01, base b0004, three signed trials with `OSVGPU_INTERNAL_GPUMMU=1`,
2026.11.30.6107 to 6109, each from `a3543d56` (which has card #100) plus
throwaway probe code that is not in the tree. One boot each. In each, the
session processes ran (`explorer`, `dwm`, a logged-on user) and the device
showed code 0, **but the console was black**: the `virsh screenshot` taken
shortly after that check is entirely zero in all three, where the same slot
without GPU-MMU shows the desktop. The cause was not determined, and it is not
shown that GPU-MMU causes it. No bugcheck and no host Xid. These are probe
runs: they are not the native pass of #99 or #100.

In all three the layer got no further than before: `GpuVaSpaceStatusTrace` 0,
`GpuVaMapCountTrace` 0, `GpuVaStatusTrace` `0xc0000001`, function `0x34`
refused with `0x1a`. **Nothing was mapped.** The probe's own map step did not
run either, as both reservations that led to it were refused.

**Reservations, function 52 with a fixed address** (trial 6107, made right after
the first per-process space; `0x1a` is the host's refusal; accepted ones came
back at the address asked for, and a free was sent for each, whose result was not
recorded). The table is 6107's; 6108 and 6109 ran the same probe and gave the
same 14 values.

| VA space | bytes | address | start aligned to | answer |
| --- | --- | --- | --- | --- |
| as the layer makes it | 64 KiB | `0x700010000` | 64 KiB | refused `0x1a` |
| | 64 KiB | `0x700020000` | 128 KiB | refused `0x1a` |
| | 64 KiB | `0x700040000` | **256 KiB** | **accepted** |
| | 64 KiB | `0x700080000` | 512 KiB | accepted |
| | 2 MiB | `0` | (zero) | refused `0x1a` |
| `big_page_size` 64 KiB (space accepted) | 64 KiB | `0x700010000` | 64 KiB | refused |
| | `0x1F0000` | `0x10000` | 64 KiB | refused |
| `big_page_size` 128 KiB (space accepted) | 64 KiB | `0x700010000` | 64 KiB | refused |
| | 64 KiB | `0x700020000` | 128 KiB | refused |

**In the space as the layer makes it,** a start aligned to 128 KiB or less was
refused and one aligned to 256 KiB or more accepted (the starts accepted above,
and #148's, all at `0x100000` or higher). Address 0 was refused; it was tried
with 2 MiB only. **The other two spaces do not show whether a big page size
moves the boundary:** the 64 KiB one was given only 64 KiB-aligned starts
(`0x700010000`, and `0x1F0000` bytes at `0x10000`), the 128 KiB one only 64 and
128 KiB-aligned starts, and neither a 256 KiB-aligned start or address 0. All
that is shown is that those starts are refused there too. NVIDIA's SDK header
says address 0 of a VA space is reserved for the null pointer (`nvos.h`,
`NV_VASPACE_ALLOCATION_PARAMETERS`, `vaBase`, in the open 610.57.04 tree). Why
the host wants the alignment was not found. The reservation attribute already
asks for 4 KiB pages. Nothing below `0x100000` has been accepted yet: `0x40000`
and `0x80000` were not tried.

**So in the layer's space no reservation tried can contain `0x10000`,** where
VidMm's first mapping was in every run: one starting there is refused (#148, and
the alignment above), and so was one of 2 MiB at 0. `OSVGPU_GPUVA_FLOOR`'s
comment that the host takes no reservation at 0 was seen for that size.
Starting the first region's reservation higher would leave VidMm's low pages
unmapped; that is not a fix.

**Keeping VidMm out of the low range:** `DxgkCbReserveGpuVirtualAddressRange`,
called in `DxgkDdiCreateProcess` (the only time it is allowed). With
`Alignment` 0 it returns `STATUS_INVALID_PARAMETER` (6108, whose probe source
was not kept). With a valid alignment all four forms tried succeed (6109), each
in its own process:

| `BaseAddress` | size and alignment | start returned |
| --- | --- | --- |
| 0 | 2 MiB | `0x200000` |
| 0 | 1 GiB | `0x40000000` |
| 1 GiB | 1 GiB | `0x40000000` |
| 2 MiB | 2 MiB | `0x200000` |

None starts below 2 MiB, also when `BaseAddress` is 0, so **in the forms tried
the callback does not take the range that holds `0x10000` away from VidMm.** (The documentation says
the first root entry is left invalid by VidMm and that reservations start after
it; the mappings seen here are below that.) The first-mapping trace is not per
process, so these runs do not show where VidMm maps inside a process that holds
such a reservation.

Nothing in the tree changes. What is left, none of it tried, is on card #182: a
mapping through an `NV01_MEMORY_VIRTUAL` object over the process's space, the
two low addresses, the other two spaces with aligned starts and address 0, a
smaller reservation at 0, other VA space parameters, and the black console.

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

- Each run uses one resource handle suffix, out of the 65,501 the allocations
  also draw from (before card #182 each reservation used one too). At 64 KiB a
  run that is under 4 GiB mapped.
- One host call per register, map, unmap and free: a fully mapped, new 64 KiB
  unit is two calls.

## Per-process spaces and virtual submission (card #100, 2026-11-30)

Built behind `OSVGPU_INTERNAL_GPUMMU` (default 0). **Tested offline only, on a
stand-in host and GPU. No channel of this kind has been made on the real host,
and Windows has not made a virtual context or called
`DxgkDdiSubmitCommandVirtual`.**

### Address spaces

- `CreateProcess` lists every process but the paging one
  (`Flags.SystemProcess`) until `DestroyProcess`. A leaf update finds its
  process in that list by `hProcess`, which Microsoft documents as the handle
  `CreateProcess` returned. The handle is compared, never followed.
- The host space is made for the first update that maps something, or the first
  virtual context. The host is asked once per process.
- The space is the first object of the process's virtual channel, so the channel
  group is bound to it when it is made.
- The last reference to the process frees the channel first, then what VidMm had
  mapped, then the channel's pages, share, group and space. A channel the host
  will not release keeps its process record, as process compute does.
- All spaces together hold at most 32,768 of the 65,501 resource handle
  suffixes, so that mirroring cannot use up what allocations need. A space that
  asks for more fails.
- `StopDevice` and `RemoveDevice` forget every record without a host call. Since
  card #174 that includes the record of a process that has had `DestroyProcess`
  and that a device still holds, which the list above no longer has: the adapter
  lists records separately, from the making of a space until the teardown has
  closed it.
- Also since card #174, in default builds too, the RPC exchange returns
  `STATUS_DEVICE_NOT_READY` once the BAR is unmapped, before it touches the send
  ring or a register, and records no RPC failure. A teardown after Stop, of a
  virtual channel or of process compute's, therefore fails and keeps its process
  record, as any failed teardown does. It has encoded its message into the
  message page by then. By the code, the exchange would otherwise have passed
  its bounds check (the BAR length is 0) and written a register through a null
  pointer. Whether Windows tears a process down after Stop has not been seen.

**The default build on a guest (card #222, 2026-11-30).** c01, base `b0004`, signed trial 2026.11.30.6120 from
`073f5eb4` (`main` as it was; it holds #174 and #201), default switches, one session under a live `journalctl -k -f`
watch on edi with a hard stop at the first Xid; no memory pressure and no provoked fault. The driver's trace values
(they persist across boots) were read 24 s into the trial's first boot and removed before the test, then read after
the test, with the adapter disabled and after it was enabled again.

- Boot: device code 0. `test_d3d11_array_sample`: 0 mismatches in 855 pixels; the desktop screenshot after it is
  normal.
- Disabling the adapter ran Stop: `StopDeviceStatusTrace` 0 with a new `StopDeviceTime100nsTrace`. The console capture
  then was black (800x600). Enabling it again gave problem `CM_PROB_FAILED_POST_START` (Code 43), and the console
  showed the desktop at 800x600. That is the same problem code as card #152's restart limit; this run did not read the
  start traces #152 records, so it does not show the same cause. A clean shutdown followed.
- No `RpcFailureTrace` at any read, no `WddmAsyncTerminalTimeoutTrace`, no `VaHistoryTrace`, and no minidump,
  bugcheck, application error or display/TDR event in what was read. **The last read in the guest was before the final
  shutdown;** nothing was read after it (the shutdown itself was confirmed clean). The watch captured 28 kernel lines
  with no `NVRM: Xid`, and `journalctl -k` over the run window (28 lines) has none; the 16:25 control shows that day's
  Xid 31.
- **This does not show that the new guard ever ran.** It returns an error and records nothing, so a missing
  `RpcFailureTrace` says only that no RPC failure was recorded. Whether anything asked for an RPC after the BAR was
  unmapped is not known.
- The first read, before anything was removed, had `VaFreeWhileQueuedCountTrace` 16 (card #209 saw 16 too).
  `VaDrainWaitCountTrace` and `VaDrainGaveUpCountTrace` were absent at all four reads, and after the removal the two
  `VaFree*` values did not come back. This is not card #219's run.
- **The `OSVGPU_INTERNAL_GPUMMU=1` half was not reachable and not run:** the only guest program that makes a virtual
  context failed at `D3DKMTCreateContextVirtual` in the one run of it that tried to make one, while card #182 was
  open (card #167, below; not retried here), so no packet could be queued to a healthy space. The start recheck and
  the record list have still only run offline.

### The gaps the #99 review named

| gap | now |
| --- | --- |
| a changed run's unchanged pages are unmapped for a moment | the caps set `PageTableUpdateRequireAddressSpaceIdle`: VidMm suspends the space's contexts while its entries change. The bookkeeping is unchanged |
| a failed space ignores later invalidations | at its first failure the space unmaps and frees all it holds. It stays failed: no submission and no new virtual context. After a lost reply no call can be made, and every virtual submission is refused |
| only leaf updates are followed | the caps set `ExplicitPageTableInvalidation`: VidMm makes every entry invalid through `UpdatePageTable` before it frees a table, which it otherwise may not. Directory updates are still not followed |
| a process exit after a lost reply writes an unmap into the message page | every call of the layer checks the channel before it writes |
| a refused address space is asked for again at every update | asked once per process |
| `Flags.Use64KBPages` was not checked | it fails the space |

Both caps are used as
[`DXGK_GPUMMUCAPS`](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dkmddi/ns-d3dkmddi-_dxgk_gpummucaps)
documents them. What they cost, and that the Direct3D 10 and 11 desktop still
runs with them, has not been seen.

### Contexts and submission

- `CreateContext` with `Flags.VirtualAddressing` (not a system or GDI context)
  makes the process's channel: its own channel group and context share, USERD,
  GPFIFO and push pages, a compute object and an `ADA_A` 3D object, on channel
  flags `0x40` (delayed scheduling; the privileged-channel bit is clear). A
  failure returns `STATUS_NO_MEMORY`. Other contexts are as before.
- The Direct3D 10 and 11 and OpenGL driver asks for contexts with
  `pfnCreateContextCb` and the Vulkan driver with `D3DKMTCreateContext`; neither
  asks for virtual addressing. Step 1 saw Direct3D 10 and 11 work with GPU-MMU
  claimed, so this card changes nothing in their submission.
- `DxgkDdiSetRootPageTable` takes no part in the binding. A context's space is
  its process's, and no hardware reads VidMm's root table.
- `DxgkDdiSubmitCommandVirtual` puts one GPFIFO entry for
  `DmaBufferVirtualAddress` and `DmaBufferSize` on the process's channel,
  followed by the driver's fence (a host semaphore release that waits for idle,
  into the channel's push page). A size of 0, or `NullRendering`, sends the fence
  alone. The commands are neither read nor copied.
- The packet takes the one graphics queue, so a virtual packet and any other
  run one at a time, and completion, preemption, timeout and reset are shared.
  An engine reset that takes a hung virtual packet frees that process's channel;
  its next virtual context makes it again.
- A packet that waited in the queue is checked again when its turn comes (card
  #174). If its space has failed or a reply has been lost, nothing is given to
  the channel. `SubmitCommandVirtual` has returned success by then, so this is
  no refusal: like any queued packet that cannot start, it is reported with
  `DXGK_INTERRUPT_DMA_FAULTED` when its time is up (5 s). The offline test
  checks the report; what Windows does next has not been seen. The check is
  made once, at the start: a space that fails while its packet is running does
  not stop it.

A process's commands run on a channel whose address space is that process's. The
channel's GPFIFO and push pages are mapped in the same space, so a process's own
commands can write its fence early. That this confines a process to its space
rests on the host treating the channel as unprivileged; it has not been tested.

### Refusals

The only error `DxgkDdiSubmitCommandVirtual` may return is
`STATUS_INVALID_PARAMETER`; any other is a bugcheck
([the callback's page](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dkmddi/nc-d3dkmddi-dxgkddi_submitcommandvirtual)).
Windows then puts the calling device in error and takes the fence as completed
once the earlier packets are, and the driver's last completed fence has to
follow. So the miniport completes a refused fence at once if its queue is empty,
or else when the last queued packet retires, without an interrupt of its own. No
refusal resets the adapter. `GpuVaVirtualRefusalTrace` holds the last reason:

| value | reason |
| --- | --- |
| 1 | not a context with a virtual channel, or a wrong node or engine |
| 2 | a paging, present or flip submission |
| 3 | the queue is closed: stopping, in reset or terminal |
| 4 | a reset took the channel |
| 5 | the space failed, or a reply was lost |
| 6 | a command range that is misaligned, too long or outside 40 bits |
| 7 | commands that are not all mapped on the host |
| 8 | the queue is full |
| 9 | the channel could not take the packet |

Reason 7 keeps a bad pointer from faulting the channel. It checks the command
buffer only: what the commands then touch is not checked, and a fault there ends
as a timeout and reset. `GpuVaVirtualSubmitTrace` and
`GpuVaVirtualRefusedTrace` count both outcomes; all three are written when a
virtual context is destroyed, since the submission can run above
`PASSIVE_LEVEL`. `GpuVaVirtualContextStatusTrace` and
`GpuVaVirtualChannelStageTrace` (10 is complete) are written at each virtual
`CreateContext`.

### Offline tests

- `make test-wddm-virtual` is the C6 replay built with the switch on, followed
  by `tests/test_wddm_virtual_cases.inc`. The driver's own process, context,
  channel, submission, queue, timer, reset and teardown code runs against
  `tests/c6_virtual_host.inc`, which builds address spaces from the real RPC
  messages. A stand-in GPU translates the ring, the command buffer and the fence
  through the channel's own space, so a command runs only if the address VidMm
  gave it reaches the mapping of the pages VidMm named. It also fails a queued
  packet's space, or loses a reply, before the packet's turn. The record that
  outlives `DestroyProcess` is a case of `make test-wddm-gpuva-host`, and the
  unmapped BAR one of `tests/host/test_wddm_rpc_failure.c`, which `make test` runs.
- `make test-wddm-gpuva-host`, `make test-wddm-gpuva` and `test_wddm_gpummu`
  cover the per-process paths, the mapped-range check and the two caps.

### For a native check

1. The host refused the layer's first reservation (cards #148 and #150, above).
   Card #182 maps without reservations (last section).
2. No user-mode driver here makes a virtual context yet (the D3D12 queues are
   card #28). A test needs `D3DKMTCreateContextVirtual`,
   `D3DKMTMapGpuVirtualAddress` and `D3DKMTSubmitCommand`, and commands whose
   effect it can read back.
3. Open, beside the assumptions above: whether the host takes a channel group, a
   channel and both objects in the layer's space (process compute used a space of
   its own with the compute object only); whether the addresses the host picks
   for the channel's two pages there stay clear of VidMm's, since a map over one
   would be refused and fail the space; whether the channel fetches
   commands from a range the layer mapped; and whether Windows accepts the
   context information unchanged for a virtual context.

### Limits

One engine and one queue for everything. No presentation from a virtual context
(such submissions are refused), no hardware queues, 4 KiB entries only,
read-only access not enforced. Each virtual process uses 12 of the 65,535
process handles, which are not reused before a restart, and each process that
only maps uses two (its space and the space's virtual memory object).

### The D3DKMT test and its first run (card #167, 2026-11-30)

`tests/test_wddm_virtual_native.cpp` (`make wddm-virtual-native-test`, not in
`make test`) is the test that item 2 under "For a native check" asks for. It maps two buffers with
`D3DKMTMapGpuVirtualAddress`, makes them resident, makes a context with
`D3DKMTCreateContextVirtual` and runs three cases: a host semaphore release
into the second buffer submitted with `D3DKMTSubmitCommand`, an empty
submission, and commands at a reserved address with nothing mapped (the device
must leave the active state). Exit 3 means Windows made no virtual context.

One run on c04 (round r0009, base b0004, trial 2026.11.30.6405: `main`
`53a2bf60` with `OSVGPU_INTERNAL_GPUMMU=1` and no probe code), as the signed-in
user:

- Every call up to the context succeeded. `MapGpuVirtualAddress` and
  `MakeResident` returned pending and their paging fences completed. VidMm put
  the two buffers at **`0x10000` and `0x11000`** of the test process.
- **`D3DKMTCreateContextVirtual` returned `0xc0000017` (`STATUS_NO_MEMORY`)**,
  the answer expected while card #182 is open. After it,
  `GpuVaVirtualContextStatusTrace` was `0xc0000001`,
  `GpuVaVirtualChannelStageTrace` 0, `GpuVaSpaceCountTrace` 2 (1 before the
  test), `GpuVaMapCountTrace` 0, and the last host refusal was still `0x1a` from
  function `0x34`.
- **So none of the three cases has run.** What they do on a guest, and whether
  they are right, is not known.
- `MapGpuVirtualAddress` succeeding says nothing about the host: nothing was
  mirrored there.
- After the test: device code 0, no minidump, no bugcheck, no display 4101, no
  application fault; the host's kernel journal for the run had no NVRM Xid.
- **The console was black** in the `virsh screenshot` taken before the test and
  in the one after it (every pixel zero), as in card #150's probe builds. This
  build had no probe code. No run without the switch was made on this slot to
  compare, and the cause was not looked into.

## Mapping VidMm's low pages (card #182, 2026-11-30)

**The layer's first mapping, at VidMm's address `0x10000`, now succeeds on the host.** Two things changed, both behind
`OSVGPU_INTERNAL_GPUMMU` (default 0):

- the layer's `FERMI_VASPACE_A` is made with **`vaBase` `0x10000`**;
- instead of a fixed reservation per 2 MiB, each space has **one `NV01_MEMORY_VIRTUAL` (class `0x70`) object** over it
  (`NV_MEMORY_VIRTUAL_ALLOCATION_PARAMS`, offset and limit 0), made at the first mapping, and every function 14 map
  and unmap goes through that object. The space's close frees it, after the maps and before the space.
  If `destroy` fails and leaves a run mapped (a refused unmap, or another refusal while runs are still recorded), the
  close keeps the object, and so does every later close (card #247): `destroy` drops its records, so it cannot unmap
  the run later, and it now returns that refusal on every later call. This includes the `destroy` that a failed update
  makes, whose status is not used there. By the code, the driver closes a space only in the process's teardown
  (`osvgpu_wddm_release_process`, at the last reference). Before this change, after a failed update whose `destroy` had
  left a run mapped, that close found an empty record and went on to free the object; now it fails, as a close whose own
  unmap is refused already did. In both, the mapping, the virtual memory object and the address space stay at the host.
  What else teardown keeps depends on the virtual channel:
  - **With one** (`virtual_channel.stage` not 0): a built channel is freed first; the channel group, the context share,
    the channel's pages (each as far as it had been made) and the process record are kept, and by the code the record's
    reference to the Windows process.
  - **Without one** (stage 0, such as a space a leaf update opened, with no virtual context): the process record is
    **freed**, and by the code that reference is dropped, although the close failed (unless the process's compute
    channel also failed to close). No process record then keeps the handles of what is left at the host. For the failed update this is new: by the code, the old close succeeded and
    teardown went on to free the virtual memory object and the address space.

  A refused free of a run's memory object after its unmap, with no other run left, does not set this. Since card
  #274, a map whose exchange comes back `STATUS_DEVICE_PROTOCOL_ERROR` — a changed address, a lost or unusable reply
  or a request the host never took; the layer cannot tell them apart — also sets it, with the offline case in
  `test-wddm-gpuva-host`. For a changed address, where the channel still works, the paragraph on what teardown keeps
  then covers this case as well (with and without a virtual channel, including the freed process record). Where the
  status came from the exchange's `fail:` path, the channel is poisoned and teardown sends nothing to the host. With a
  built virtual channel the channel's own free is refused first (`STATUS_DEVICE_NOT_READY`): the channel is not freed,
  the GPU VA close is not reached and the process record is kept. Without one, the close is reached and returns the
  stored refusal, and the record is treated as that paragraph says. No test in the tree runs teardown for either case.
  What the host does when a virtual memory object with a live mapping is freed is still not established. Offline only: `test-wddm-gpuva` checks the layer's second `destroy`, and `test-wddm-gpuva-host` the
  close's cases and the failed update; neither runs the teardown. `test-wddm-virtual` runs it against its stand-in host
  after a refused unmap, in the update and in the close, with a complete virtual channel (stage 10) and with none; it
  does not run a partly built channel, and its processes have no Windows process. Its stand-in also refuses a mapping
  below 1 MiB in a space made without a base.

Nothing now holds the unmapped rest of a 2 MiB span against a host-placed allocation in the same space.

### What the host answered (two probe boots)

Slot c02, base b0004, round r0009, trials 2026.11.30.6222 and 6223: `main` at `7f98272d` with
`OSVGPU_INTERNAL_GPUMMU=1` plus throwaway probe code that is not in the tree. The probes ran once, when the first space
was made, and mapped one registered system page. No work reached the GPU through any of these addresses.
`0x1a` is `NV_ERR_INSUFFICIENT_RESOURCES`, `0x1f` `NV_ERR_INVALID_ARGUMENT`.

| In a space with default parameters (the layer's before this card) | Answer |
| --- | --- |
| fixed reservation, 64 KiB at `0x700040000` (control), and a map in it | accepted |
| fixed reservations: 64 KiB and 256 KiB at 0, 64 KiB at `0x40000`, 64 KiB at `0x80000` | refused `0x1a` |
| `NV01_MEMORY_VIRTUAL` over the space | accepted |
| map through it at `0x700010000` (no 64 KiB-aligned reservation was taken there) | **accepted** |
| map through it at `0x100000` | accepted |
| maps through it at `0x10000`, `0x20000`, `0x40000`, `0x80000`, `0xc0000`, `0xf0000`, `0xff000` | refused `0x1f` |

So the alignment rule of card #150 is a rule of reservations, not of maps, and in the default space **nothing below
1 MiB** can be mapped. Spaces with `big_page_size` 64 KiB and 128 KiB took the control reservation and refused
128 KiB at `0x700020000`, 64 KiB and 256 KiB at 0 and 256 KiB at `0x40000`.

| New space | 64 KiB reservation at `0x10000` | `NV01_MEMORY_VIRTUAL` map at `0x10000` and at `0x700010000` |
| --- | --- | --- |
| flags `ALLOW_ZERO_ADDRESS` (bit 8) | refused `0x1a` | accepted, both unmapped |
| `vaBase` `0x10000`, 64 KiB big pages | refused `0x1a` | accepted, both unmapped |
| **`vaBase` `0x10000`, default pages, no flags** (taken) | refused `0x1a` | accepted, both unmapped |
| the flag, `vaBase` `0x10000` and 64 KiB big pages | refused `0x1a` | accepted, both unmapped |

The host's reply gave `0x10000` as the base wherever it was asked for. The parameter block the miniport sends is 32
bytes (`index`, `flags`, `vaSize`, `bigPageSize`, `vaBase`); the `NV_VASPACE_ALLOCATION_PARAMETERS` in the 610.57.04
header has two more fields, so that header is not this host's layout. The refused rows of cards #148 and #150 are
reservations: whether a smaller or differently placed reservation could hold `0x10000` in a space with this base is
settled only for 64 KiB at `0x10000` (refused).

### Native check of the change

Slot c02, trial 2026.11.30.6225: `main` at `b74e50a7` with this change, `OSVGPU_INTERNAL_GPUMMU=1`, no probe code. One
cold boot after the install. (Trial 6224, the same change on `7f98272d`, gave the same counts the same day.)

| After boot | Value |
| --- | --- |
| `GpuVaSpaceStatusTrace` / `GpuVaSpaceCountTrace` | 0 / 1 |
| `GpuVaStatusTrace` (first failure of any space) | 0 |
| `GpuVaMapCountTrace` / `GpuVaUnmapCountTrace` | 518 / 517 |
| first mapping: address, first entry's flags and page | `0x10000`, 1 (valid), `0x25fd3d` |
| `GpuVaRefusedFunctionTrace` / `GpuVaHostResultTrace` | 0 / 0 |

- A D3D10 clear and readback (`osvgpu-d3d10-clear-test.exe`) passed, and **changed none of these values**: that
  process was given no host space, so as far as the traces show VidMm mapped nothing for it.
- `test_wddm_virtual_native --map-only` then mapped its two buffers at `0x10000` and `0x11000`, made them resident,
  destroyed them and exited, with no context and no submission. After it: 2 spaces, 521 maps, 520 unmaps,
  `GpuVaStatusTrace` 0 and **`GpuVaDestroyStatusTrace` 0**, which had been deleted before the process ran.
- No bugcheck, minidump, display event, application error or hang, and no host Xid (`journalctl -k` over each run's
  window: checked after the boot, polled while the processes ran, and checked after the shutdown). Clean shutdown.
- **The console was still black** (the `virsh screenshot` is zero everywhere), as in cards #150 and #167 (card #208).

**Not shown.** The traces do not read host page tables or prove that a mapping holds the frames VidMm named: no GPU
work has read or written through any of them. No virtual context was made and nothing was submitted on one: the
program's three submission cases, the host-placed pages of a virtual channel in such a space (they could now land low,
where VidMm maps), and card #175's desktop check remain. Not measured: what the extra host calls cost, and how the
layer behaves near its handle budget.

### Offline

`make test-wddm-gpuva-host` (VidMm's first page, one object per space and its order of release, a refused object, a
refused free, a misplaced map, device stop), `make test-wddm-virtual` (its stand-in host refuses a map below a space's
base or over a reservation, and a free of the object while it has maps), and `test_wire` for the two encoders.

## Overlap probe with controls (card #175, 2026-12-03)

Test-only, behind `OSVGPU_INTERNAL_GPUVA_OVERLAP_PROBE` (needs `OSVGPU_INTERNAL_GPUMMU=1`, default 0; default builds are
unchanged): `src/kmd/osvgpu_wddm_gpuva_overlap.inc`. The first version (trials 1751 and 1754) reserved over VidMm's page
at `0x40000` and got `0x1a`, which is what #182 measured there with nothing mapped, and its fixed-map refusal (`0x51`)
had no control. This version asks only where a control in the same space and boot can tell an overlap refusal from a
refusal of the address. `test_wddm_virtual_native --context-only` maps VidMm pages at `0x700080000` and `0x100000000`
(the host's first placement in both trials); in a space without both pages the probe asks nothing. Then, before any
channel:

| Question | Request | Control |
| --- | --- | --- |
| Reservation over a VidMm page | 256 KiB fixed at `0x700080000` | 256 KiB fixed at `0x700040000`, nothing mapped |
| Host placement | a host-placed page | not in the same space (the bait holds the host's first choice); nearest: the first pages of the next space's channel in the same boot (`GpuVaOverlapLater*`, the `--no-unmapped` run) |
| Fixed map over a placed page | map through the space's `NV01_MEMORY_VIRTUAL` at the placed address | the same map at the placed address + 256 KiB |

The context gets a channel only if both controls are taken, both overlaps refused, the placed page lies off every page
VidMm maps, and every free is taken (verdict 1). An accepted overlap is verdict 2 and holds for the boot; the probe never
maps over VidMm's page, but it cannot check that VidMm's host mapping survived an accepted reservation or placement
(`GpuVaOverlapVidMmTrace` bit `0x100`). Anything else is verdict 3. `make test-wddm-virtual-probe` runs the probe on
the stand-in host set to refuse overlaps (1), to take each kind of overlap (2), and to refuse every fixed request in the
probe's range (3), plus refused frees. It does not show what the real host answers.
