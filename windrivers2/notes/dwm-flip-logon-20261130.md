# Flips on, vGPU the only display: the boot that never logged on did not recur (card #76, 2026-11-30)

## Result

**Not reproduced; the cause of card #45's one failed boot is still unknown.**
Every scored boot logged on: **23 of 23 with desktop flipping on, 20 of 20 with
it off.** The card asked for 50 of each. The run was stopped there by the user's
ruling of 2026-11-30 against soaks and boot loops, so **the card's "done when"
was not met.** 23 clean boots cannot exclude a failure as rare as the one in 25
seen before. Flipping stays off by default.

## Run

Signed trial 2026.11.29.5214 (main `02872226`), slot c02, base b0003, one child.
The emulated VGA was disabled, so the vGPU was the only display, followed by one
unscored warm-up boot. `tools/flip_logon_loop.py` then cold booted the child
(`child stop --require-clean`, `child start`; fast startup off) in blocks of 10
that alternated `OSVGPU_FLIP_PRIMARIES=1` and unset, starting with 1. A boot
counted as logged on when `explorer.exe` ran under a user within 600 s. About
20 s later the script recorded the guest's state. The boot in progress when the
run was stopped is not counted.

| | Flips on (23 boots) | Flips off (20 boots) |
|---|---|---|
| Logged on | 23 | 20 |
| Seconds from `child start` to logon | 20 to 32 | 20 to 65 |
| MPO3 calls per boot (refused / plane disables) | 347 to 451 (0 / 0) | 0 (0 / 0) |
| `dwm.exe` with our user-mode driver loaded | 23 | 20 |
| Bugcheck events, minidumps, `MEMORY.DMP`, live kernel reports | none | none |
| `Dwminit` exits, display timeouts, application crash or hang events | none | none |
| Stop before the boot confirmed clean | 23 | 20 |

In every record, our adapter was `OK`, the Basic Display Adapter was disabled,
and the host had no NVRM `Xid` line.

## Limits

- Logon only. There was no shell use, and card #45's failure came in a boot that
  followed boots with two minutes of shell use.
- Faults and events were read about 20 s after logon, so later ones are not seen.
- The MPO3 counts show that flips reached the miniport in the flips-on boots.
  They do not count presents or compare frame rates.
- Since card #45's trial, main has gained many driver changes, among them the
  fixes for LogonUI's refused views (card #2) and the TLS slot leak (card #67).
  Whether either explains the old failure is not known.

## The loop

On a boot with no logon the script saves sessions, processes, the logon
processes' thread states, logons and event logs, then exits with the guest left
running. That path never ran.
