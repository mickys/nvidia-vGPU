# Cost of a D3D10/11 draw after #34, and its 2 ms tail (card #51, 2026-11-30)

Child `c04`, base `b0003`, desktop flip on (the default). Workload:
`tests/test_d3d11_dynamic_buffers.exe --frames 2 --draws 4096 --latency-rounds 15`
(tiny draws; each run does three bursts of 4096 draws and 15 rounds of 200 single
draws, each followed by a wait). Two builds, three runs of each (the counting
build had a fourth run that pauses 2 ms before every single draw):

- **5487:** `main` at `89a229ae`, unmodified. Rates and tail below.
- **5486:** `main` at `e4893a92` with temporary miniport counters (not in the
  tree; no driver commit lies between the two). It gives the split and the cause
  of the tail. The counters write the registry every 16th `Render`, which slows a
  draw by about 60 us, so use its figures for proportions, not for rates.

All frames were pixel-correct, with no completion timeout, bugcheck, display
event or host Xid.

## Rate on `main`

| 4096-draw burst, 9 bursts | median | range |
|---|---|---|
| time inside `Draw`, per draw | 237 us | 223-375 |
| until the GPU is idle, per draw | 344 us | 295-454 |

About 2900 draws/s.

## Split of one packet (5486, medians of 12 bursts)

Every draw is one packet, and the miniport runs one at a time.

| step | us |
|---|---|
| time inside `Draw` | 301 |
| of which the miniport's `Render` | 102 |
| `Patch` | 8 |
| `SubmitCommand` | 106 |
| of which writing the packet to the GPU and ringing the doorbell | 26 |
| doorbell until completion is seen (mean, timer waits included) | 182 |
| seen until retired | 26 |
| packet waiting in the miniport's queue before publication | 127 |

The rows overlap in time, so they do not add up to the time per draw. The user-mode
driver and Windows' part of `Draw` (the rest of 301 us) were not split further.
`SubmitCommand` spends about 80 us outside publication. The completion DPC holds
the same spin lock while it waits for up to 60 us, which could explain that;
**this was not measured.** `Render` also varied between runs (33 to 142 us).

### The burst limit costs about a third of a burst

In a burst of about 4140 packets, a median 274 (6.6 %) were retired by the timer
instead of the completion DPC. About 251 of those are the ones #34 deliberately
leaves to the timer: after 4 ms of back-to-back publications no DPC is queued.
Each then waits for the timer, which takes about 2.1 ms in this guest
(`d3d-draw-completion-20261129.md`). 274 x 2.1 ms is about 0.58 s of a burst that
takes about 1.65 s. **This is an estimate from the counts and that timer figure,
not a timed breakdown.**

## The 2 ms tail

**Cause: a packet whose completion the DPC does not see within its 60 us wait is
left to the timer, and so takes about 2 ms.** Per round of 200 single draws, the
number of samples over 1.5 ms follows the number of packets left to the timer:

| runs on 5486 | samples | over 1.5 ms | DPC wait ran out | burst limit | timer already running | correlation per round |
|---|---|---|---|---|---|---|
| three, no pause | 9000 | 694 | 535 | 87 | 3 | 0.996 |
| one, 2 ms pause before each draw | 3000 | 515 | 483 | 1 | 0 | 0.994 |

("correlation": slow samples against the sum of the last three columns.) With a
pause before every draw the burst limit cannot apply, and the tail stays. The DPC
never found the head in a state it must leave alone, apart from the three
timer-running cases.

The slow packets come in **episodes**: many consecutive rounds with at most a few
per 200, then rounds where up to half of the samples are slow. On `main` (5487),
866 of 9000 samples took over 1.5 ms; 1, 2 and 8 of the 15 rounds in the three
runs had more than 20 such samples.

**Not known:** why the GPU sometimes needs more than 60 us for a tiny packet, and
for how long (the counters do not time packets the DPC gave up on). Another guest
(`c01`) held its slot during these runs; sharing the GPU with it is a possible
reason that was **not** tested. A longer DPC wait would trade processor time at
`DISPATCH_LEVEL` for latency; neither side of that trade was measured.

## Batching: not done under this card

**What it would save.** Every draw now pays `Render`, `SubmitCommand`,
publication, completion detection and retirement, one packet at a time. Putting
many draws into one DMA buffer would divide those costs among them. By the table
above they are most of the time per draw, so the gain should be large. It was not
measured.

**Why not here.** It is not a local change. The miniport accepts one draw per DMA
buffer and uploads a texture pool for each packet. Batching changes the command
format between the user-mode driver and the miniport, the allocation list and
patch list limits, validation, and every rule that now assumes one draw per
submission: what must flush before a `Map`, a query, a present, a copy or a
resource destruction; hazards between draws in one buffer; and the accounting
that keeps allocations resident until their work retires (#54). It needs its own
design, offline tests for each flush rule and a native conformance run. It is a
follow-up card.

**Smaller candidates this measurement points to**, each to be measured before
changing anything: the burst limit's pauses, and the time `SubmitCommand` spends
outside publication.

Guest processor use of the DPC's bounded wait was not measured.
