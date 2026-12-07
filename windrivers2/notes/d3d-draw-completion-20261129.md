# One D3D draw every 2.3 ms: completion waited for a timer tick (2026-11-29)

Slot c04, base b0003, `edi`. Workload: `tests/test_d3d11_dynamic_buffers.cpp`.
Signed trials: **2026.11.29.5430** is `main` at `2fc16f75`; **2026.11.29.5431** is
the same plus this change. A scratch trial, 5421 (`main` at `4170d3fc` plus timing
counters that are not in the tree), measured the split.

## Where the time went

Each D3D draw is its own packet and the miniport runs one at a time. Mean
microseconds per packet over about 16000 tiny draws:

| Step | Time |
|---|---|
| doorbell until the semaphore and GPGET are visible (bounded spin probe) | 21 |
| doorbell until the poll timer looks (always complete on its first look) | 2135 |
| Render callback | 281 |
| Patch callback | 136 |
| SubmitCommand callback | 55 |
| publish, then retire after the match | 29 + 36 |

99.4 % of probed packets completed within 40 us. The one-shot timer is requested
for 1 ms and fires about 2.1 ms later in this guest, so about 90 % of a draw's
2.3 ms was waiting for it. Turning off the per-packet registry traces took Patch
from 136 to 12 us and did not change the rate.

Retiring more packets inside one timer callback would not have been enough:
Windows keeps only a couple of packets in flight (the queue's high-water mark was
2 to 3), so the next ones arrive only after its own DPC has seen a completion.

## Change

- After each publication the miniport queues its own DPC. The DPC waits at most
  60 us for the head's semaphore and GPGET and, if they appear, calls the timer
  callback's retirement path at once. The 1 ms timer is armed as before and
  handles everything the DPC does not finish.
- The DPC acts only on an ordinary active head. In every preemption, reset,
  fault and terminal state, while the timer callback or a fence query is running,
  and after Stop, it does nothing. Stop and Remove already flush queued DPCs.
- After 4 ms of publications less than 0.5 ms apart, no further DPC is queued
  until there has been a pause. The next packet then waits for the timer, so a
  processor does not stay at `DISPATCH_LEVEL` for as long as work keeps coming.
- Registry values written for every successful packet are gone (Render, Patch,
  SubmitCommand and publication). Rejections are still recorded.
  `WddmBatchedBackingDmaBytesTrace`, which
  `g03-present-copy-path-20261129.md` mentions, is one of those removed.

## Results

Time to a complete frame of 4096 draws, per phase (2 frames after warm-up):

| Phase | 5430 | 5431 | 5431, soak (24 frames) |
|---|---|---|---|
| append, no-overwrite | 9396 ms | 1848 ms | 1473 ms |
| vertex buffer discard | 9320 ms | 1369 ms | 1522 ms |
| constant buffer discard | 9414 ms | 1987 ms | 1340 ms |
| constant buffer update | 9446 ms | 1995 ms | 1987 ms |
| partial vertex update | 9465 ms | 1607 ms | 1326 ms |

That is about 435 draws/s before and 2050 to 3090 after. At 256 draws a frame
went from 577-585 ms to 86-151 ms.

One draw followed by a wait for it, 200 samples:

| | p50 | p90 | max |
|---|---|---|---|
| 5430, two runs | 2.21 / 2.31 ms | 2.28 / 2.73 ms | 4.5 / 5.0 ms |
| 5431, three runs | 0.67 / 0.30 / 0.29 ms | 2.53 / 0.63 / 0.44 ms | 5.1 / 4.0 / 2.6 ms |

The tail can still reach the old figure: in one of these three runs, and again in
one run of 5432 below, more than one in ten samples took about as long as before.
Why has not been measured.

Every pixel of every frame was correct in both, with the same hashes for the same
arguments. No dynamic-buffer probe waited. In the soak, about 512000 packets
completed in 199 s with no completion timeout, bugcheck, display-driver event or
DWM fault, DWM kept one process, and the host logged no Xid.

## Again on later `main`

`main` moved while this was tested (cards #15, #16 and #41; #41 changes the
miniport's flip path). **2026.11.29.5432** is this change on `d2d684be`. Its
4096-draw frames took 1275-1327 ms (2 frames) and 1298-1838 ms (8 frames), and a
256-draw frame 79-85 ms. One draw and wait: p50 0.33, 0.31 and 0.48 ms, p90 0.50,
0.50 and 2.33 ms. Pixels and hashes matched 5430 and 5431 for the same arguments,
no probe waited, and there was no timeout, bugcheck, display-driver event, DWM
fault or host Xid. No separate `d2d684be` build without the change was measured.

## Other checks

Native, same results on 5430 and 5431 (not repeated on 5432): shared D3D11 textures between processes
(legacy, keyed mutex, NT handle) pass; 1500 steps of
`test_vulkan_allocation_churn` pass. `test_vulkan_msaa_resolve_native` stops on
both at its queue-family setup check, so **the resolve packet's retirement has no
native run here**. Disabling the adapter works on both; **re-enabling it fails on
both** in StartDevice phase 5 with `0xC0000182`.

Offline: `make test`, `test_wddm_stop` and `test_wddm_c6_callbacks` (under Wine)
pass, including the 198-case scheduler stall matrix. New replay cases cover
retirement by the DPC without a timer tick, the bounded wait and timer fallback,
chaining to the next packet, each state the DPC must leave alone, and the burst
limit. Removing the publication hook, the state check, the burst limit or the
wait bound each makes them fail.
The legacy fence-notification harness and `test_wddm_debug_snapshot.py` do not
compile on unmodified `main` and were not used.

## Costs and what is left

- While packets complete quickly, the DPC keeps one guest processor busy at
  `DISPATCH_LEVEL` for up to 4 ms at a time. A packet that takes longer than
  60 us costs that much wasted waiting. Guest processor use was not measured.
- The limit is probably now the CPU work per draw (each is still its own Render,
  Patch and Submit). The split was not measured again after the change. Batching
  draws into one DMA buffer is not done.
- No application, game or desktop-frame timing was measured.
