# Re-arming the 1 ms completion timer on every publication: measured, not changed (card #79, 2026-11-30)

Child `c03`, base `b0004`, 4 virtual processors, release driver 2026.11.30.6000
on the base. Workload as in card #74:
`tests/test_d3d11_dynamic_buffers.exe --frames 2 --draws 4096 --latency-rounds 15`
(tiny draws, one packet each). Signed release builds, one install and one run
per arm.

#74's instrumented build saw `ExSetTimer` re-arming the 1 ms high-resolution
completion timer take about 25 us of every publication, under
`graphics_submit_lock`. The candidate change: record the pending arm
(`graphics_timer_armed`, `graphics_timer_due_100ns` under the same lock) and
skip the re-arm when the pending expiry is already no later than a fresh 1 ms
arm would give. The record is consumed when the timer's due time has passed,
is kept when the kick DPC runs the callback early with the arm still pending,
is re-established by every arm (1 ms publication, 1 ms retry, 100 ms
escalation, 10 ms preempt), and is cleared when the timer is detached. The
`test-wddm-c6-callbacks` replay gained a case that checks the skip, the
replacement of a later pending arm, and the re-arm after the timer fires.

## Result: no measurable gain

us per draw until the GPU is idle, three bursts per run, one run per install:

| arm | build | burst 1 | burst 2 | burst 3 |
|---|---|---|---|---|
| main | 2026.11.30.6300 (`80f2e2d4`) | 189.1 | 193.0 | 190.5 |
| change | 2026.11.30.6301 (same + skip) | 327.9 | 202.7 | 193.5 |

The changed build is slower in all three bursts, and its first burst is one of
the slow episodes #74 documented in both builds. #74's repeated installs of
the *same* build differed by more (300 against 463 us per draw) than the arms
here, so this A/B cannot show a gain of the size the instrumented build
suggested, and it shows none. Both runs passed with every frame correct; at no
check was there a minidump, `MEMORY.DMP`, BugCheck event, display event 4101
or application fault, and the host's Xid count did not change.

**Decision: keep the re-arm.** Since #74 the completion DPC retires most
packets long before the timer fires, and on this release pair the skipped
`ExSetTimer` is not visible at the 190 us-per-draw scale. A timer-arm record
in the miniport would add bookkeeping to the submit, timer, DPC, preempt and
teardown paths for no measured benefit, so it is not merged. The measured
implementation and its replay coverage are kept in the card's queue folder
(`tmp/qualification-queue/goal6/card79/evidence/implementation.patch`, tree
`f5ff7ae56bb80db2a7e0184019abdfeb6c0c5613`) in case a later instrumented run
shows the re-arm costing more again.

Offline on the changed tree before the decision: `make test` both ways,
`test_wire`, the miniport build, the three Wine replays
(`test-wddm-c6-callbacks` with the new `TIMER_REARM_SKIP=PASS` case,
`test-wddm-stop`, `test_wddm_present_pitch`), the 198-case scheduler stall
matrix, and the UMD sweep with `OSVGPU_INTERNAL_D3D9_HAL` 0 and 1 (34 of 34
each) all passed.
