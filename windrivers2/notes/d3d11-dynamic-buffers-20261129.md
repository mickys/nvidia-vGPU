# D3D11 dynamic buffers: Map, UpdateSubresource and renaming (2026-11-29)

Slot c04, base b0003. Test: `tests/test_d3d11_dynamic_buffers.cpp`
(`make d3d11-dynamic-buffers-test`). Signed trials: **2026.11.29.5407** is `main`
at `b70f0688`; **2026.11.29.5406** is the same driver code plus renaming.

## What waited, and why

Before the change, every `Map` (discard and no-overwrite) and `UpdateSubresource`
on a buffer in use took `LockCb` and waited for the GPU. A first version kept
`LockCb`, using `DonotWait` to find an idle backing and `IgnoreSync` for
no-overwrite. It passed the offline callback mock and changed nothing natively:
all five probes still waited for the whole 320 ms of queued work, and discard
maps still took about 2.1 ms. So on this adapter `LockCb` waits even with
`IgnoreSync`. That `DonotWait` fails for idle backings is inferred: the set grew
to its limit and the waits stayed.

The driver now writes through its own pointer to the pinned pages. It finds out
that a retired backing is idle from a CPU event queued on the context
(`pfnSignalSynchronizationObject2Cb`), as event queries do.

## Results

Probes: one call on a buffer that about 320 ms of queued work is reading.

| Probe | 5407 | 5406 |
|---|---|---|
| Map discard, vertex | 320.8 ms | 0.017 ms |
| Map no-overwrite, vertex | 320.4 ms | 0.009 ms |
| Map discard, constant | 320.5 ms | 0.015 ms |
| UpdateSubresource, constant | 319.9 ms | 0.017 ms |
| UpdateSubresource, part of a vertex buffer | 320.5 ms | 0.032 ms |

4096 pairs per frame, 4 measured frames. Median call time, then time to a
complete frame:

| Phase | 5407 call | 5406 call | 5407 frame | 5406 frame |
|---|---|---|---|---|
| Append, no-overwrite and discard on wrap | 578 us | 13 us | 10054 ms | 9434 ms |
| Vertex buffer discard every draw | 2075 us | 2066 us | 9837 ms | 9422 ms |
| Constant buffer discard every draw | 2085 us | 2064 us | 9961 ms | 9402 ms |
| Constant buffer UpdateSubresource | 2094 us | 2061 us | 10033 ms | 9492 ms |
| Partial vertex UpdateSubresource | 2099 us | 2055 us | 9855 ms | 9522 ms |

Every pixel of every frame was correct in both, with equal hashes. DWM kept one
process on `osvgpu-wddm-umd.dll` with no faults, and the host logged no Xid.

In the append phase 6 of 32768 calls took over 500 us (5407: 16385). **The four
phases that rename one buffer for every draw still wait in almost every call.**
The GPU retires one draw in about 2.3 ms, each draw is its own submission and the
miniport runs one at a time. With all eight backings in flight a call waits for
the oldest. More backings only move that point: a 32-backing trial (5405) gave
the same call and frame times.

At 256 pairs per frame (second run after boot, 6 frames) complete frame times
were 636 ms before and 624 ms after for append (CPU recording 633 to 159 ms), and
600-613 ms to 583-594 ms for the other phases. On both builds the first run
after boot was much slower in its first phase (append warm-up 13.5 s on 5407).

## Costs and limits

- A backing is a host allocation, about 0.1 s to create while each RPC sleeps
  two timer ticks. A buffer discarded every draw pays about 0.6 s once for its
  seven further backings. This is why the set is capped at eight, with a 4 MiB
  budget per buffer (at least two backings).
- Renaming covers buffers only the CPU writes (vertex, index, constant, shader
  resource; no misc flags). A partial update of a busy buffer over 64 KiB still
  waits.
- Staging maps still use `LockCb`; if `DonotWait` behaves as inferred above,
  `D3D11_MAP_FLAG_DO_NOT_WAIT` reports busy while any submitted work runs.
