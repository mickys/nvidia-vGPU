# Host RPC wait pacing (2026-11-29)

`osvgpu_wddm_rpc_exchange` waited for the host in two loops that each slept
10 ms **before** their first check. With the default 15.6 ms timer every RPC
cost about two ticks. Creating an allocation sends three RPCs and destroying it
two, all under `escape_mutex`.

## Change

`include/osvgpu/rpc_poll.h` holds the wait: check first; stall in 2 us steps for
the first 1 ms; then sleep 1 ms at a time until 50 ms, 10 ms after that. A sleep
still rounds up to the timer tick. The deadline is 3.125 s, the longest the old
200-iteration loops waited, and the state is checked once more after it. A
timeout or a malformed reply still poisons the channel.

**The reply condition changed as well.** The old loop took a changed primary
result word as the reply; the 10 ms sleep before each check also gave the host
time to finish writing. Polling at once removes that margin, so the wait now
also requires that the host consumed the request and posted the receive-ring
entry, which `osvgpu_wddm_ack_rpc_reply` already required of every reply. This
rests on the usual queue order (message written before the ring entry); the
host's own write order was not inspected.

## Callers

- IRQL: the exchange holds `rpc_mutex` (a fast mutex, APC_LEVEL) and already
  called `KeDelayExecutionThread`, which is not allowed above APC_LEVEL, so no
  caller can be above it. `KeStallExecutionProcessor` is allowed there, and the
  thread stays preemptible while it spins.
- Pacing: RPCs now run back to back during adapter start and stop. Five cold
  boots with four clean shutdowns between them showed no problem (below).
- Other loops in the miniport that sleep before checking (copy-engine,
  graphics and NVENC bring-up waits) are reached from adapter start and test
  escapes. They are unchanged.

## Diagnostics

`DxgkDdiDestroyDevice` writes two values under
`Services\osvgpu-wddm\Parameters`: `RpcReplyLatencyBucketsTrace` (nine ULONG
counts, upper bounds 10, 50, 100, 250, 500, 1000, 5000, 20000 us and open) and
`RpcReplyLatencyMaxUsTrace`. They count since adapter start. The older `Rpc*`
trace writes inside the exchange are skipped, because it runs above
PASSIVE_LEVEL; this change does not alter them.

## Measurements

`test_vulkan_allocation_churn` (card #10's test: create a 4 KiB buffer,
allocate, bind, destroy), guest `c01`, run as SYSTEM, other round slots busy.
"Before" is the released 2026.11.27.357. "After" is signed trial
2026.11.29.5100 (main `11fcb845` plus this change).

| Cycles | Before | After |
|---:|---|---|
| 100 | 17.7 s (177 ms per cycle) | - |
| 300 | 51.8 s (172.7 ms) | 1.3 s (4.3 ms) |
| 2000 | 343.8 s (172 ms, on `c04`, card #10) | 8.2 s (4.1 ms) |
| 20000 | - | 78.8 s (3.9 ms) |

Host reply latency over that session's 114,250 RPCs:

| under us | 10 | 50 | 100 | 250 | 500 | 1000 | 5000 | 20000 | longer |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| replies | 3950 | 55203 | 47199 | 7590 | 201 | 62 | 18 | 23 | 4 |

99.7 % arrived within 250 us and 99.96 % inside the 1 ms spin; the longest took
57 ms. Five RPCs at these latencies are well under 1 ms of the remaining 4 ms
per cycle; where the rest goes was not measured.

The two driver versions differ by more than this change (main also has the
#11 and #3 user-mode changes). The per-cycle drop is far outside anything those
touch, but no build of unchanged main was timed.

## Rebased trial

The change was then rebased onto `8f71bb55`, which adds card #10 (allocation ID
reuse) and card #5 (section-backed shared textures), and built as signed trial
2026.11.29.5101. 300 cycles took 1.3 s, 2000 took 8.7 s, and **70000 took
296.9 s (4.2 ms per cycle)**, past the former ID limit. Of its 364,309 replies,
99.5 % arrived within 250 us and 99.97 % within the 1 ms spin; the longest took
65 ms. No bugcheck, no host Xid. Four cold boots (the last three after a clean
shutdown of the running trial) gave Code 0; boots 2-4 repeated the user-session
checks below with the same results.

## Regression on the first trial (5100)

- Five cold boots (the install boot and four more, each after a clean shutdown):
  Code 0 every time; no bugcheck; no unexpected-shutdown event.
- Boots 2-5, as the logged-on user: D3D10 and D3D11 clear and readback pass,
  300 churn cycles pass, no `Dwminit` exit.
- No host Xid from install to the end of boot 5.

Not tested natively: a host that stops answering (timeout and poisoning). The
host test `rpc-poll-test` covers the timeout, the final check after the
deadline and the reply condition against a simulated 15.6 ms timer.
