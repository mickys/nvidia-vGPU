# D3D9 trial desktops without a task bar: late with the DDI file trace (one boot) (card #298)

Cards #210 and #269 saw no task bar on boots of `OSVGPU_INTERNAL_D3D9_HAL=1 OSVGPU_DDI_TRACE=1` trials. Both had
also created the folder `C:\ProgramData\osvgpu\trace`, in which a trace build writes one log per process
(`logon-ddi-trace.md`).

**Result: it came on with `OSVGPU_DDI_TRACE=1` and that folder present, with the D3D9 HAL switch off. The task bar was
late, not missing.** It was not drawn 16 s and 68 s after the desktop came up, and was drawn at 149 s. One boot of each
kind; the cause of the delay was not measured.

## What ran

2026-12-01, c03, round r0009, base `b0004`. Trials built from a clean `d2b130e9`, default switches except those named,
installed one over the other on one child. Console pictures (`virsh screenshot`); times are from the moment the run
script saw Explorer, DWM and the signed-in user.

| boot, in order | driver | trace folder | task bar in the pictures |
| --- | --- | --- | --- |
| base driver | release 6000 | absent (see below) | drawn at 65 s and 138 s |
| default switches | 2026.11.30.6328 | absent (see below) | drawn at 67 s and 141 s |
| D3D9 HAL only | 2026.11.30.6329 | absent (see below) | drawn at 67 s and 142 s |
| trace only, first | 2026.11.30.6330 | absent (see below) | drawn at 65 s and 139 s |
| trace only, second | 2026.11.30.6330 | absent (made at the end of this boot) | drawn at 17 s, 68 s and 141 s |
| trace only, third | 2026.11.30.6330 | **present** | **not drawn at 16 s and 68 s**; drawn at 149 s |

At the end of the second trace boot, before the folder was made, neither it nor the single-file log
`C:\ProgramData\osvgpu\umd-ddi-trace.txt` existed, so neither trace boot up to then had left a file at either place.
The child was reset only before the first boot, and none of the run's scripts deletes either one; that is why the
earlier rows say "absent". The guest was not asked during those boots.

## The third trace boot

- A window probe run as the signed-in user, 79 s after the desktop came up: `Shell_TrayWnd` existed and was visible at
  0,752 to 1280,800, the work area was already 1280x752, and its `TrayNotifyWnd` and `Start` children had **zero
  width**. In the later probe (153 s), and in both probes of the five other boots, they were 207 and 45 pixels wide.
- Explorer reported that it was responding. The application log had no event 1000, 1001 or 1002 since boot.
- Per-process logs existed for Explorer and DWM among others. Read at the end of the boot: Explorer's, 1,006,966 bytes,
  last written at 16:53:19 (128 s after the desktop came up); DWM's, 1,505,839 bytes, last written at 16:53:37. The
  logs' contents were not saved.
- `osvgpu_trace_ddi` (`src/um/osvgpu_umd_stub.c`) tries ETW first and uses the file only when no session takes the
  line (these boots' per-process logs show the file path ran); it then asks for the folder's attributes, and opens,
  appends to and closes the file **for every line**. Without the folder it still tries the single-file log for each
  line; that log did not exist at the end of boot 5.

**My reading, not shown:** those per-line file operations slow the start of Explorer (and DWM) enough to delay the
task bar. Nothing was timed, and no boot changed only how the lines are written.

For other runs: do not take an early picture of a boot with the file trace as evidence about the desktop.

## Not explained

- **#269's black strip.** After `test_d3d9_window_ops ex` its pictures show a black strip where the task bar belongs,
  still there 75 s after the desktop came up. #269's boot picture was taken at 20 s, within the delay seen here. No
  D3D9 test ran here, and none of these pictures has a black strip.
- **Both switches together on today's source.** A trial with both (2026.11.30.6331) was built and installed but **never
  booted**. So it is not known whether the strip needs the HAL, needs the D3D9 test, or goes away with time.
- The HAL-only, default and release boots have no picture earlier than 65 s.

## Host and guest health

Each boot had its own live `journalctl -k -f` guard, with no `NVRM: Xid`. The host window 16:31:18 to 16:55:00 has 86
kernel lines and no `NVRM: Xid` (the control window, 2026-11-30 16:25 to 16:26, has one). At the end of each boot the
guest showed no driver problem, minidump, bugcheck event, application error or display event. Seven starts: the first
after the reset shut itself off after 6 s. No memory pressure. c03 was left shut off and reset to `b0004`.

## Both switches, and a D3D9 test (card #322, 2026-12-01)

**#269's black strip was not seen.** One run on c03 (r0009 on `b0004`): signed trial 2026.11.30.6332 from a clean
`fbcfa67d` with `OSVGPU_INTERNAL_D3D9_HAL=1 OSVGPU_DDI_TRACE=1`, installed by the base driver, which also made the
trace folder, then **one cold boot** of the trial. In it `test_d3d9_window_ops ex` ran once and passed (the program's
hash in the guest equals the built one's). Times are from the moment the run script saw the desktop.

| picture | task bar | black strip |
| --- | --- | --- |
| 16 s and 62 s, before the test | **not drawn**; the wallpaper reaches the bottom edge | none |
| *the test was started at 97 s and had ended before the next picture* | | |
| 118, 174, 229 and 285 s | drawn | none |

- With both switches the bar was late, as with the trace alone in the boots above (one boot of each kind).
- A window probe at 86 s, before the test, found `Shell_TrayWnd` visible with `TrayNotifyWnd` and `Start` of zero
  width; the one at 290 s found them 207 and 45 pixels wide.
- In a listing, Explorer's log (1,033,238 bytes) and DWM's (1,868,876 bytes) were both last written at 17:36:00, 234 s
  after the desktop came up, so Explorer was still writing lines well after the bar was in the pictures. This time the
  logs were saved with the card's evidence; the saved copies are 1,035,144 and 1,872,214 bytes, so both were written
  again after that listing. Their lines carry no time, and they were not analysed.
- **This was not #269's timing.** #269 started its test less than 43 s after the desktop came up (its boot picture, at
  20 s, has no bar and no strip; the first picture after the test, at 43 s, already has the black strip).
  Here the test started at 97 s. No picture or probe was taken at that moment, so it is not known whether the bar was drawn by then. **So the run does not say
  whether the strip appears, or how long it lasts, when a D3D9 test runs before the bar is first drawn.**
- Not done: any change to how lines are written, so **the cause of the delay is still not measured**
  (`osvgpu_trace_ddi` tries an ETW session first and writes files only when none takes the line; no session was used).

**My judgement, for whoever decides:** the strip has been seen only in #269's two sessions, both trace builds with the
HAL. Neither #298 nor this run ran a D3D9 test on a build without the trace, so **whether the strip needs the trace is
not known**. Here the bar is first seen in the picture after the test, so this boot does not show whether it came by
itself; in #298's boot, which ran no D3D9 test, it did (149 s). I would treat the **delay** as a limit of the trace
build. The strip question stays open (card #344).

Health: at the end of the trial boot, no driver problem, minidump, bugcheck event, application error or display event
(read once; the install boot was not read). A live `journalctl -k -f` guard ran in each boot; the host window 17:29:48
to 17:37:40 has 28 kernel lines and no `NVRM: Xid` (the control window above has one). Three starts (host time):
17:29:51 release driver, the domain shut itself off (seen 17:29:56); 17:29:56 release driver, trial installed, clean
stop, off by 17:31:30; 17:31:40 trial 6332, the one test boot, clean stop, off by 17:37:21. Child reset 57 at 17:29:51,
58 at 17:37:33. No memory pressure. c03 was left shut off and reset to `b0004`.
