# One cold boot in Code 43 at copy-engine setup: the failing step (card #159, 2026-11-30)

## What the capture of the failed boot already says

Card #151's run on c03 (trial 2026.11.30.6303, `e308e0ba`) had one cold boot end
in Code 43: `StartTrace` stage 14 (copy-engine setup), `0xc0000186`
(`STATUS_DEVICE_PROTOCOL_ERROR`). Its registry capture
(`tmp/qualification-queue/goal6/card151/evidence/native/traces-code43.txt`)
holds `CeWorkTokenTrace 0`.

`osvgpu_wddm_setup_ce_channel` is the only writer of that value. It writes it
only after the `GET_WORK_SUBMIT_TOKEN` control for the copy channel (stage 6)
has returned success, and then refuses a token of 0 or above 255 with
`0xc0000186`. A start that gets past that point leaves a non-zero value. Before
the failed boot, the same freshly reset guest had booted with the base image's
release driver and reached the desktop. So the 0 was written by the failed boot:
**the exchange succeeded and the reply's token was 0.**

This rests on the registry value and the code, not on a repeat of the failure.
At the time of this capture it had been seen once. **Why the reply held no token is not known.** The failed
start, at about 16:26:32, came a little over a minute after another guest's vGPU
on the same host raised Xid 31 (16:25:19), and just after that guest was powered
off (16:26:29). The host logged no error for this guest's own vGPU process.
Nothing shows that the two are connected. At the time, there was no evidence that
a second query would answer differently.

## Why the RPC traces were missing

`osvgpu_wddm_rpc_exchange` wrote its `RpcLast*` values while it held
`rpc_mutex`. That is a fast mutex, so the code ran at `APC_LEVEL`, and
`osvgpu_wddm_record_value` writes nothing above `PASSIVE_LEVEL`. **No
`RpcLast*` value could ever reach the registry.** Writing them after the release
for every exchange would add about ten registry writes to every allocation and
free, so these writes are removed instead.

## What is recorded now

- `RpcFailureTrace` (binary, 112 bytes since card #203, which appended the last
  fields), for the exchange that poisons the
  channel: version 2, the step (1 no ring descriptor, 2 previous request not
  consumed, 3 send ring not at rest, 4 doorbell stores, 5 no reply, 6 reply
  header mismatch, 7 acknowledge failed), function, sequence, length, send put
  and get, microseconds waited for the reply, the first 16 words of the
  message page, then (from byte 96) the start attempt, a zero word and the system
  time. It is filled while `rpc_mutex` is held and written at
  `PASSIVE_LEVEL`; see "A failure under `escape_mutex`" below.
- Since card #230, also what poisons the channel outside the exchange, in the same
  112-byte record with a step of its own: `0x101` to `0x104`, guest info after its
  message was published (the stores or the wait, no reply, a reply that is not its
  own, the acknowledgement; function, length and sequence are guest info's);
  `0x105` to `0x107`, the dynamic page map (the new virtual allocation's address is
  unusable, its map cannot be encoded, its map failed); `0x108`, a failed compute
  alias could not be freed (function 10, length and sequence 0); `0x109`, a
  copy-engine transfer did not complete (function, length and sequence 0). The
  microseconds waited are 0 in all of them, and the 16 words are the message page
  as it is then, which for `0x108` and `0x109` need not belong to the failure.
  Except for guest info, which keeps the channel poisoned while it runs, such a
  record is written only where nothing had poisoned the channel before, so an
  exchange that failed by itself keeps its own record. What is poisoned, and the
  statuses and retries, are as before.
- `CeTokenRefusalTrace` (binary, 80 bytes since card #203): the reply's header and
  first eight payload words, when the copy channel's token is refused, then (from
  byte 64) a version (2), the start attempt and the system time.

A reply that the host refuses (a non-zero result) does not poison the channel and
writes neither value. Both are only written on a failure and neither is cleared,
so that a later start does not erase them; a value in the key may be from an
earlier start or boot. **A record is this start's if its start attempt equals
`StartAttemptIdTrace` and its time is not before `StartAttemptTime100ns`** (both
are system time in 100 ns units). The attempt id counts starts since the driver
was loaded, so it repeats after a reboot, and the time tells those apart. A
`RpcFailureTrace` written after Start, by a later exchange, carries the last
start's attempt and a later time.

That match (attempt, then time) assumes the Windows system clock was not set
backwards. After a reboot, an old record with a reused attempt id could look
current if the clock moved back past its time, and a step backwards during a
start could make that start's own record look older than the start. This is read
from the code and untested (card #203's review).

`tests/host/test_wddm_rpc_failure.c` (in `make test`) runs the real exchange against
a mock host: success and a refused result write nothing, each of the seven steps
writes one record after the mutex is released, and a poisoned channel writes no
second one. Since card #203 it also runs StartDevice's token step on that
exchange: a token of 0 or above 255 writes `CeTokenRefusalTrace` without
poisoning the channel, a usable one writes none, and both records carry the
attempt and time they were written with. Since card #230 it runs guest info, the
dynamic page map, the compute alias and the copy transfer too, each of the nine new
steps, and the cases where an exchange's record has to stay.

## A failure under `escape_mutex` (card #251)

Until card #251 the record was written straight after `rpc_mutex` was released.
Most runtime callers of an RPC (Render, Escape, context creation, engine reset)
hold `escape_mutex`, also a fast mutex, so they were still at `APC_LEVEL` and the
registry writer wrote nothing. This held for the exchange's own record and for
card #230's; as the callers stood, `0x108` could only be reached that way.

Now the record is first put in the adapter, under `rpc_mutex`.
`osvgpu_wddm_write_rpc_failure` takes it from there and writes it if the caller
is at `PASSIVE_LEVEL`; otherwise it stays. It runs where a record is made, after
`rpc_mutex` is released, and after every release of `escape_mutex`, which all go
through `osvgpu_wddm_escape_unlock`. What is written is the channel as it was at
the failure: step, indices, message words, start attempt and time. Statuses,
poisoning and retries are unchanged.

Read from the code, not shown on a guest:

- The miniport has three fast mutexes: `rpc_mutex`, `escape_mutex` and the
  boot-framebuffer copy's `post.mutex`. No RPC is made under `post.mutex`, and
  where it is taken inside `escape_mutex` it is released first. So the thread
  that made a record under `escape_mutex` calls the writer right after its
  release. The writer takes whatever record is waiting, whoever made it: another
  thread that reaches it first at `PASSIVE_LEVEL` (any release, or `poison_rpc`)
  writes the record instead. Either way it is taken and written once.
- There is no step for it in StopDevice: for the callers above, a record waits
  only while its maker still holds `escape_mutex`. If some caller were at
  `APC_LEVEL` for another reason, its record would stay in the adapter until a
  later release of `escape_mutex` at `PASSIVE_LEVEL`, and with none it would not
  reach the registry.
- Until that release the record is only in memory: a bugcheck or a hang while
  the mutex is still held leaves no registry value.

`tests/host/test_wddm_rpc_failure.c` now models the IRQL: a held fast mutex gives
`APC_LEVEL`, the miniport's own registry writer runs, and the mock registry takes
a write only at `PASSIVE_LEVEL`. Under `escape_mutex` it runs each of the
exchange's seven steps, a dynamic page map with an unusable address, a compute
alias that cannot be freed, an exchange record followed by a second poisoning,
and a release while another fast mutex is held. It also reads `src/kmd` and fails
if `escape_mutex` is released anywhere but in the helper. The replays that include
or extract miniport code with such a release use a stand-in for the helper that
only releases. No record of this kind has been produced on a guest.

## Native check

c03, base b0004, signed trial 2026.11.30.6310 (`main` at `674ae5fb` plus this
change, default switches), one run. After the base release driver's boot (6000)
the key held `CeWorkTokenTrace 24` and no `RpcLast*` value. The trial installed
and cold booted to Code 0 with `StartTrace 0`, `CeWorkTokenTrace 24`, neither
new value and no `RpcLast*` value, and `test_d3d11_byte_textures` passed 43 of
43 checks as the signed-in user. No minidump, `MEMORY.DMP`, bugcheck 1001,
display 4101 or application fault. The host's kernel journal for the run
(17:59:30 to 18:02:38) had no `NVRM: Xid` line (32 kernel lines; the same search
over 16:25 to 16:26 finds that day's Xid 31). The failure itself did not recur,
so neither new record has been written on a guest.

**Second native check (card #229).** c01, r0009, base b0004, signed trial
2026.11.30.6122 (`main` at `c1702418`, default switches), one run: both values
were looked for and found absent after the trial was installed (and so not
deleted), then the trial cold booted. Both were looked for again on that boot,
with the adapter disabled, and after one enable in the same boot.

| Read | `StartAttemptIdTrace`, `StartTraceAttemptId` | `StartTrace` | Device | `RpcFailureTrace` | `CeTokenRefusalTrace` |
|---|---|---|---|---|---|
| cold boot | 1, 1 | 0 | Code 0 | absent | absent |
| adapter disabled | 1, 1 (the boot's) | 0 | disabled | absent | absent |
| after enable | 1, 1, with a later start time | stage 10, `0xc0000182` | Code 43 | absent | absent |

**Neither record was produced, so their size and stamp are still unproven on a
guest.** The failed second start stopped in ring preparation (phase 5,
`osvgpu_wddm_prepare_rings`), before the first RPC and the copy-channel token.
The only return of `0xc0000182` in that function refuses ring descriptors that
are still valid (`RingInheritedDescriptorTrace`, which this run did not read);
`driver-restart-same-boot-20261130.md` has the same `StartTrace` with that value
read as 1. So the same-boot enable, as it failed here and in that note, does not
reach the code that writes either record. Both starts of the boot had attempt id 1, as for a driver that
was unloaded and loaded again: the id alone did not tell them apart, their start
times did. The guest logged no clock change since boot (Kernel-General event 1:
none at any read). No memory pressure, no injected fault; no minidump, bugcheck
1001 or application fault, no display or TDR event; `journalctl -k` on the host
had 27 kernel lines in the run's window with no `NVRM: Xid` (a live watch ran
too; the 16:25 control finds that day's Xid 31).

## Second occurrence and bounded retry (card #581, 2026-12-08)

The #547 restart-adopt baseline on c04
(`tmp/evidence/547-baseline/G04-c04/run-20261208T005655Z-37d3afdd/`)
reached Code 43 with `StartTrace=0x0000000ec0000186` and a zero CE token
three seconds after the c03 QEMU process exited. Its adoption and session-resume
traces match the passing c03 run
(`tmp/evidence/547/G03-c03/run-20261208T002424Z-faf54c66/`). The timing
does not establish why RM returned zero.

The miniport now reissues the token query after a successful RPC with an
invalid token. At `PASSIVE_LEVEL` it makes up to ten queries, with 50 ms
between attempts and a fresh sequence for each retry. A failed RPC returns its
own status immediately. COPY0, graphics and compute still require tokens from
1 through 255. NVENC accepts any nonzero token because it packs the runlist
into the upper bits. Callers above `PASSIVE_LEVEL` query once.

`CeWorkTokenAttemptsTrace` counts RPC attempts. `CeWorkTokenFirstTrace` and
`CeWorkTokenLastTrace` hold the first and last raw tokens from successful replies,
or zero if there was no successful reply. `CeWorkTokenTrace` gives the last raw
token. Exhausting the invalid replies captures the final reply in
`CeTokenRefusalTrace` and returns `0xc0000186`. The same-boot restart test prints
the CE setup stage, token and retry values, and the raw `RpcFailureTrace` in hex.

The fake-WDK RPC test completes CE setup after three zero replies and verifies
that ten zero replies still fail at the token step. It also checks the attempt
count, token values, retry sleeps and changing request sequences.
