# Design: several D3D10/11 draws in one DMA buffer (card #74, 2026-11-30)

Status: **the command format and its validator exist (card #91, below);
nothing sends, accepts or encodes a batch.** It follows
`d3d-draw-split-20261130.md` (card #51) and the completion-path changes in
`d3d-draw-completion-cpu-20261130.md`. The first measurement (card #78,
`d3d-draw-batching-measurement-20261130.md`) did not meet the stop criterion
below, but found little to gain in shell use.

## What is paid once per draw today

The user-mode driver (UMD) submits every draw at once (`render_pending` followed
by `osvgpu_submit_pending_render` at the end of `osvgpu_prepare_draw`). Each
draw is therefore one `Render`, one `Patch`, one `SubmitCommand`, one
publication, one completion detection and one retirement, and the miniport runs
one packet at a time. Only `Render`'s validation and encoding and the UMD's own
work grow with the number of draws. The rest is the cost that batching divides.

## Limits that force the format to change

| Today | Value |
|---|---|
| Command and DMA buffer (`DmaBufferSize`) | 8 KiB |
| One draw packet | 7128 bytes (textured), 7144 (indexed), 7512 (textured MRT) |
| GPU push words of one packet | below `0xe40` (3648 bytes) in one push page that also holds the completion semaphore; one draw may use 3072 bytes |
| Copy of the push words kept per queued packet | `0xe40` bytes x 128 slots |
| Texture pools | 9216 bytes per packet in the DMA private data, copied into **one** pool buffer just before the packet starts |
| Allocation list, patch list | 64 and 128 entries; at most 63 allocations per draw |

None of these allows a second draw.

## Step 1: whole packets, no delta format

The smallest change that can show the gain. It keeps today's validator and
encoder for each draw.

**Command.** A new operation `DRAW_BATCH`: a header (magic, version, size,
operation, `count` from 1 to 8) followed by `count` records, each an unchanged
draw, indexed or textured-MRT packet with its size. All records share one
allocation list. A record's allocation indices point into that list. The UMD
closes a batch when the next draw would not fit: 8 records, 64 KiB of command,
or 63 distinct allocations.

**Limits.** `DmaBufferSize` becomes 64 KiB. The ABI version of the draw command
changes, so an old UMD and a new miniport (or the reverse) refuse each other.

**Built (card #91, first piece).** `include/osvgpu/draw_batch.h`: operation 49
`DRAW_BATCH`, a 32-byte header with its own batch version, then 1 to 8 packets
back to back (plain, MRT, indexed MRT, textured, indexed and textured MRT).
`osvgpu_draw_batch_validate` in `src/draw.c`, built only with
`OSVGPU_INTERNAL_DRAW_BATCH=1` (default 0; `tests/test_draw_batch.c` builds it
with 1), checks the container, runs each record's single-draw validator on the
shared allocation views and then the union of written allocations. It refuses
the batched-backing, render-layer and Vulkan-viewport flags in a record.
It does **not** apply the miniport's own per-allocation restrictions for
textured draws (tiled arrays, BC storage, scene profiles): Render has to apply
them to each record. It does not check the ordering rules below; breaking them
costs that process its pixels, nothing else. The 100 000-vertex rule is also the
user-mode driver's.

**Render.** Check the header and each record's bounds before reading it. For
each record, build its allocation views from the shared list and run the
existing validator and encoder. A refused record refuses the whole command,
with the record number in the trace value. `WriteOperation` is checked for the
union: an allocation written by any record must be marked written.

**Push words.** The semaphore moves to its own page. The push area becomes a
buffer of 8 x 4 KiB. Each queue slot keeps its words in a per-slot allocation
of that size (128 x 32 KiB = 4 MiB of nonpaged pool), made at adapter start so
that `SubmitCommand` never allocates.

**Texture pools.** A pool slot per distinct pool in the batch, at most 8. The
UMD already sends the whole binding table in each packet, so the miniport
compares the built pools and reuses a slot for a draw whose pool equals an
earlier one. Each draw's push words bind its slot's address. The private data
holds `distinct pools x 9216` bytes. It is declared at its maximum (8 pools,
about 74 KiB); if Windows rejects that size, the limit is 4 pools. The single
pool buffer becomes 8 slots. One packet runs at a time, so the slots are
rewritten only between packets, as today.

**Ordering inside a batch.** Today each packet ends with a host semaphore
release that waits for idle, so a later draw sees an earlier draw's writes.
Inside a batch that does not happen. The first version therefore does not
reorder or overlap: the UMD **closes the batch before a draw that**

- samples, reads as a constant, vertex or index buffer, or reads as a UAV any
  allocation that an earlier record writes;
- binds as a render target, depth buffer or UAV any allocation that an earlier
  record reads;
- changes the set of render targets or the depth buffer.

Overlap is compared by allocation, not by subresource. So a batch contains only
draws into the same targets whose inputs no draw of the batch writes. This needs
no barrier methods in the push stream. (Draws into the same target are ordered
by the 3D pipeline.) Draws with UAVs are not batched at all.

## Flush rules (UMD)

Many DDIs now rely on "the draw has already been submitted". Listing the places
that must flush is the unsafe direction: a forgotten one gives stale results with
no error. `Map` of a staging resource, for example, waits in `LockCb` only for
**submitted** work. The rule is therefore the opposite:

> Only draws and pure state setters (`*SetShader`, `*SetConstantBuffers`,
> `*SetShaderResources`, `*SetSamplers`, `IaSet*`, `RsSet*`, `OmSet*` apart from
> the target rule above, `SetViewports`, `SetScissorRects`) leave a batch open.
> **Every other DDI flushes the open batch first.**

This is enforced in one place: the device function table is filled through a
wrapper for every entry not on the list, and an offline test walks the table and
fails for an unwrapped entry that is not on it. It covers `Flush`, `Map` and
`Unmap` of every kind, `Present` and the other DXGI entries, queries
(`Begin`, `End`, `GetData`), clears, copies, resolves, `UpdateSubresource`, mip
generation, compute, resource and view creation and destruction (destruction
does **not** submit today, and must), and device destruction.

Two paths do not pass through the table and flush explicitly: the dynamic-buffer
rename when `Map(DISCARD)` replaces a backing (the open batch keeps naming the
old allocation, which is correct only while the record is already built), and
`SetPredication`.

A batch is also closed when it has been open for 2 ms of draw calls, so that an
application that draws a little and then does unrelated work for a long time
does not hold the GPU back.

## Retirement and residency (#54)

`submitted_serial` counts `RenderCb` calls, so a batch takes one serial.
Everything held "until the current serial retires" keeps working, provided a
resource referenced by an open batch is never retired against the **previous**
serial: holds taken while a batch is open use `submitted_serial + 1`. The
residency paging fence is waited for before the first record is added, as it is
today before a draw.

## Time limits

The miniport's head deadline (2 s) and Windows' timeout detection apply to the
whole packet. With 8 draws, one packet can take 8 times longer, and preemption
waits for the packet. 8 is chosen to keep that factor small. A draw with more
than 100 000 vertices times instances is submitted alone.

## Errors

A refused batch removes the device, as a refused draw does today. Per-record
drops that today only skip one draw (`osvgpu_report_dropped_draw`) happen in the
UMD before a record is added, so they still skip only that draw.

## Tests before it can be on by default

Offline, each failing if its rule is removed:

1. Batch header and record bounds: count 0 and 9, a record past the end, sizes
   that do not sum to the command, an unknown record operation, an allocation
   index outside the list, a written allocation not marked written.
2. Pool slots: equal pools share one, different pools get different addresses
   in the push words, the ninth distinct pool closes the batch.
3. One test per flush rule: the table walk, then a replay per hazard above
   (read after write, write after read, target change), staging `Map` after
   draws, resource destruction, `Present`, query `End`, and the 2 ms and size
   limits.
4. Serial accounting: a resource destroyed while a batch is open is released
   only after that batch's serial.

Native: the existing pixel-hash tests give the same hashes with batching on and
off; a new test interleaves render-to-texture and sampling so that every hazard
rule fires; 4096-draw bursts report draws per second; a soak of 500 000 draws
shows no timeout, bugcheck, display event or host Xid; shell use for three cold
boots with no new `SetErrorCb` status.

It goes in behind a build switch, off, until the native list passes.

## Expected gain and when to stop

This is an estimate, not a measurement. With the completion changes of this card
a tiny draw takes about 260 us in the instrumented build, of which `Render`
(validation and encoding) is about 40 us. If the remaining 220 us were all paid
per packet, 8 draws would cost 8 x 40 + 220 = 540 us, about 68 us a draw. The
UMD's own share was never measured and is part of the 220, so the real figure
will be higher.

**First measurement, before the full flush work:** in a scratch build, batch only
runs of identical-state draws from the test program and report draws per second
at 1, 2, 4 and 8 records. **Stop** if 8 records give less than twice the rate of
1: the cost is then per draw, not per packet, and a delta command format or the
UMD's per-draw work would have to come first.

Batching only helps applications whose consecutive draws pass the ordering rules
above. How often shell, browser or game frames do is not known. The scratch
build must also count, over a shell session, how long the runs are.

## Not in step 1

A delta format (shared state once, small per-draw records), barriers inside a
batch, batching across render-target changes, more than one packet on the GPU at
a time.
