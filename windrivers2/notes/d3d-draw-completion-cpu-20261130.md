# The completion DPC on the next processor, and a longer burst limit (card #74, 2026-11-30)

Child `c04`, base `b0003`, 4 virtual processors, host driver 535.309.01,
desktop flip off. Workload: `tests/test_d3d11_dynamic_buffers.exe --frames 2
--draws 4096 --latency-rounds 15` (tiny draws, one packet each).

## Result

Two changes to the miniport:

1. The completion DPC is queued to the **next processor** instead of the one that
   published. There is one DPC object per processor (at most 64), each aimed once
   at start with `MediumHighImportance`.
2. The burst limit (how long back-to-back publications keep queueing the DPC) is
   **20 ms** instead of 4 ms.

Signed release builds, installed alternately (main, change, main, change), three
runs of each install, 18 bursts of 4096 draws per arm. **5500** is `main` at
`1abf12b4`, **5499** the same plus the change.

| | main | change |
|---|---|---|
| burst until the GPU is idle, us per draw, median | 322 | 173 |
| the same, fastest burst | 294 | 170 |
| draws per second at the median | 3100 | 5800 |
| time inside `Draw`, us per draw, median | 234 | 131 |
| bursts above 450 us per draw (of 18) | 8 | 0 |
| one draw and a wait: median p50 / p90, us | 313 / 612 | 273 / 410 |
| samples above 1.5 ms (of 18000) | 15.1 % | 1.2 % |

Medians per install: main 300 and 463, change 182 and 172.

**Read the main column with care.** Runs of both builds pass through slow
episodes (below), and main's second install fell into long ones. From its quiet
install alone the gain is 300 to about 175 us per draw, **about 1.7 times** the
draws per second. The lower rows (bursts above 450 us, and the latency tail) are
mostly episodes; this run does not show that the change affects them.

All frames of all runs had no wrong pixel and the same hashes in both builds. On
the changed build a 24-frame soak (about 490 000 draws) and the 34 cases of
`test_d3d11_vertex_formats` passed, three cold boots followed, and the adapter
was disabled (Code 22). At no check was there a minidump, `MEMORY.DMP`, BugCheck
event, display event 4101, application fault or completion-timeout record; the
host logged no Xid.

## The measurements that led there

A scratch build with counters (not in the tree) switched the candidates through
registry values within one boot, rotating their order. Its counters slow every
draw, so compare its arms with each other, not with the table above. "Clean"
bursts are those with fewer than 50 packets on which the DPC's 60 us wait ran
out.

### Burst limit

| us per draw | all bursts, median of 9 | clean bursts, median (count) | DPC time / wall time of one processor |
|---|---|---|---|
| 4 ms (main) | 527 | 412 (4) | 0.27 |
| 20 ms | 367 | 353 (5) | 0.33 |
| 100 ms | 347 | 342 (5) | 0.35 |

With 4 ms about 190 of 4100 packets per burst are left to the 2 ms timer. The DPC
time **per burst** hardly changes with the limit (about 460 to 500 ms); the burst
only gets shorter. So the limit was not saving processor time here, it was adding
idle time. 100 ms gains little over 20 ms. A processor is still released, for at
least one timer period, at least every 20 ms. **The 60 us wait** itself took
about 80 ms of a 1.7 s burst, about 5 % of one processor.

### `SubmitCommand`

It took about 115 us, about 27 of them from the start of publication to the
doorbell. Two explanations were tested and are **wrong**:

- *Waiting for the lock the DPC holds while it waits.* The wait for the lock was
  12 us on average. A DPC that waits without the lock changed neither
  `SubmitCommand` (116 us) nor the rate (clean bursts: 412 against 412).
- *The DPC running inside the call.* Every one of the calls entered at
  `DISPATCH_LEVEL`, and no DPC time accrued inside them.

A later instrumented run timed the parts (medians, main's behaviour, mean us per
call; its bursts were slower than the earlier runs'):

| Part | us |
|---|---|
| whole call | 152 |
| waiting for the lock | 13 |
| checks and the copy of the packet | 19 |
| publication inside the call (in 68 % of calls; the others queue the packet) | 113 per such call |
| of which up to the doorbell | 28 |
| of which after the doorbell | 74 |
| of which `ExSetTimer` (re-arming the 1 ms high-resolution timer) | 25 |
| of which queueing the DPC | 28 |
| of which the last step, normally one interlocked compare | 10 |

The last row suggests that a clock reading, which every timed part includes, is
itself expensive in this guest, so the small parts are probably overstated. The
round guests' domain definition has **no Hyper-V enlightenments** (no
`<hyperv>` element, no enlightened clock or timers). Whether that is why these
calls cost what they do was not measured. It is a host setting and needs the
owner. `ExSetTimer` on every publication is a candidate for a later change.

### The processor the DPC runs on

Queued without a target, the DPC runs on the publishing processor and takes it
until the packet completes or 60 us pass, before that processor does the rest of
its work.

| us per draw, clean bursts (count) | 4 ms limit | 20 ms limit |
|---|---|---|
| publishing processor | 412 (6) | 344 (8) |
| next processor | 331 (6) | 262 (9) |

**Cost.** The DPC runs beside the submitting thread instead of in front of it, so
more of a second processor is busy: DPC time over wall time rose from 0.27 to
0.51 of one processor during a burst (instrumented build, both changes). Per
packet the DPC time rose from about 115 to 134 us. Part of that rise is higher
throughput on the same waiting; the interrupt to the other processor was not
timed alone. Idle processor use was not measured.

### Slow episodes

In both builds some stretches have hundreds of packets whose completion takes
longer than the DPC waits; they then take about 2 ms each and a burst takes
twice as long. #51 saw the same. Neither the cause nor the effect of other
guests sharing the GPU was tested. Neither change addresses it.

## Offline

`test-wddm-c6-callbacks` (run under the Wine base) replays the DPC. It now also
checks the setup (one object per processor, aimed once at its own processor, cap
of 64, one untargeted object if aiming fails), the choice of the next processor
including wrap-around and a single processor, and the burst limit. Queueing
always the first object, dropping the importance, or never setting the target
each makes it fail. `make test` and the UMD sweep pass.

**Not run natively:** a guest with one processor, or with more than 64.

## Batching

Designed, not implemented: `d3d-draw-batching-design-20261130.md`.
