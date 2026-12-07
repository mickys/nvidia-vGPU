# Does a flip `Present` have to wait for the copy into its buffer? (cards #72, #77, 2026-11-30)

**Update (card #72, later the same day).** The premise below was observed with
DxgKrnl captures, and a flip of a primary no longer waits; every other `Present`
still does. See `dwm-flip-copy-20261130.md`. What follows is the state before
that change.

**Answer.** The wait (`osvgpu_wait_present_copy`) stays; this change does not
alter it. By path, for a flip (a `Present` with no destination):

| What last wrote the buffer | Is a CPU wait needed to order it before the flip? |
|---|---|
| CPU copy (two runtime locks) | **No.** The copy is complete when the DDI returns, and `Present` takes no lock for it. |
| 2D-engine copy, or a batched-backing draw | **Not by this driver's design, but not proven.** It is not needed if Windows holds a flip until the earlier packets of its context have completed. That premise has not been observed here. |
| 3D draw without depth, or a clear, straight into the buffer | No wait is taken today. It already depends on the same premise. |

## What the wait does

Only two places set `gpu_copy_written`: a 2D-engine copy packet
(`osvgpu_umd_copy.inc`) and a draw with a batched backing copy
(`osvgpu_umd_draw.inc`). `Present` then takes a read-only runtime lock on the
presented allocation. The lock returns when the GPU work that writes it has
completed. No pixel is read. A failed lock stops the Present. It adds an
ordering point on the CPU: the flip is not even requested until the write has
finished.

The only other reader of the flag decides whether a buffer may be renamed
(`osvgpu_umd_rename.inc`). Neither of the two writers targets a buffer, so a
change to the wait does not reach it as the code stands.

## Why order should hold without it

- The copy or draw goes to `pfnRenderCb` before the DDI returns, and `Present`
  submits anything still pending before it calls `pfnPresentCb`. The device has
  one context, and `PresentCb` names it. Writer and flip are therefore queued on
  the same context, writer first.
- The miniport runs one packet at a time, and its fence
  (`osvgpu_encode_graphics_fence`) waits for the engines to be idle before it
  releases the semaphore. It reports a packet complete only after that.
- The miniport advertises `FlipOnVSyncMmIo`. The flip itself is
  `DxgkDdiSetVidPnSourceAddress` (through MPO3), called by DxgKrnl; the miniport
  does not look at rendering state there. **So the order between the packet's
  completion and the flip is DxgKrnl's to keep.**
- The runtime lock waits on the same fences that DxgKrnl gets. If a fence were
  reported too early, the lock would return too early as well. The wait is no
  protection against that.
- 3D draws without depth go straight into a flip primary and reach `Present`
  with no lock. With flipping on, the driver already needs the premise for them.

## What Microsoft's pages say

Read on 2026-11-30: the reference pages for `PFND3DDDI_PRESENTCB`,
`D3DDDICB_PRESENT` and `DXGK_FLIPCAPS`, and "Windows Display Driver Model
operation flow", "Hardware flip queue" and "Context monitoring". They say that
the present goes to the context the driver names. **None of them
states in words that a flip waits for the earlier DMA buffers of that context.**
None asks the user-mode driver to wait on the CPU either. The premise is how the
WDDM context queue is generally understood. Treat it as an inference.

## The test, and its limits

`tests/test_umd_present_order.inc`, in the UMD sweep (`test_umd_draw.exe`,
default mode). The mock keeps a context queue: `RenderCb` appends a packet, a
lock completes every queued packet up to the last one that writes the locked
allocation, and nothing else completes. A 2D-engine copy into a flip primary is
followed at once by a flip Present. At `PresentCb` it checks two things
separately:

- **order:** every write to the presented buffer was handed to `RenderCb` first,
  on the Present's context;
- **wait:** no such write is still pending.

It also covers the CPU copy, a failed lock, the `present-wait` record, and two
built-in controls (no wait: still ordered, but pending; writer on another
context: not ordered). Mutations run in the sweep: taking the wait only for
Blt presents fails the **wait** assertion; leaving the copy unsubmitted at
`PresentCb` fails the test too (in the sweep as it stands, an older assertion in
`test_umd_mip.inc` stops first).

**It can show** that the driver changed what it submits before a Present, or
stopped waiting. **It cannot show** that DxgKrnl delays the flip, that the
miniport's fence covers the 2D engine's writes, or what is on screen. It does
not run a batched-backing draw; `test_umd_draw.c` checks only that such a draw
sets the flag. No native run was made for this note.

## For the next owner of #72

1. Check the premise natively first. This needs no change to the wait. With
   `OSVGPU_FLIP_PRIMARIES=1`, take a DxgKrnl ETW capture of DWM flipping under
   load. For each flip, find the last render packet queued on DWM's context
   before the Present, and compare its completion with the time the flip is
   programmed (the MMIO flip event). Count the flips where that packet was
   still outstanding when `PresentCb` was called: only those test anything. The
   flips of 3D-drawn frames, which take no lock, count. A flip programmed before
   that completion disproves the premise. No such capture or parser exists yet.
2. If it holds, a change that drops the wait **for flips only** (no
   destination) changes `order_waited()` for the flip case of the test on
   purpose. `order_holds()` must stay. Blt presents are a separate question:
   their reader is the miniport's Present DMA buffer, and this note does not
   settle it. Neither does it cover a Present whose reader is another process.
3. A writer on any other queue (another context, a paging or copy channel
   outside this context) is not covered by the premise and needs its own fence.
4. Removing this lock may only move the wait again, to the next lock on that
   frame's work. Compare DWM's total wait per boot, with the `present-wait`
   record, as in #72.

## The record

Port of the `present-wait` record from card #72's unmerged patch. With a
session listening on keyword `0x2`, the lock is recorded as
`op=present-wait`, and all upload records now carry `dst_flags`, `src_flags`,
`dst_primary` and `src_primary` (a miniport-described flip primary).
The Rust `trace_reports::upload_csv` collector reports waits by process and groups surface layouts.
With no session, nothing is formatted or written. It has not run natively. It
does not tell a 2D-engine copy from a CPU copy (#72's `copy-gpu` name belongs to
its copy change and was not ported).
