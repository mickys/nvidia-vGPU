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

## The D3D9 test before the task bar first shows (card #344, 2026-12-01)

**Still no black strip.** c03 (r0009 on `b0004`), signed trial 2026.11.30.6335 from a clean `148c5a3a` with
`OSVGPU_INTERNAL_D3D9_HAL=1 OSVGPU_DDI_TRACE=1`, installed in a base-driver boot (the run script made the trace folder), then
**one cold boot**. `test_d3d9_window_ops ex` was started 7 s after the run script saw the desktop's processes and had
ended by 26 s; it passed (the program's hash in the guest equals the built one's).

| picture, after the desktop's processes were seen | what it shows |
| --- | --- |
| 6 s, before the test | the sign-in screen's "Welcome", not yet a desktop |
| 26, 47 and 89 s | the desktop, wallpaper to the bottom edge, **no task bar and no black strip** |
| 149 and 209 s | the task bar drawn, no black strip |

The 26, 47 and 89 s pictures are pixel for pixel identical to one another, to #322's 16 s picture and to #269's 20 s
picture. They cannot show that the console kept updating in that time, and no window probe was taken then.

So the test had ended before any picture showed the bar, and no picture up to 209 s has the strip.

**This is still not shown to be #269's timing.** #269 started its test after a picture at 20 s that already showed the
desktop (without the bar). Here the "Welcome" screen was up 1 s before the test started, and no picture was taken
while it ran: **it may have run partly or wholly behind that screen.**

**The build without the trace was not booted.** A trial with the HAL alone (2026.11.30.6336), built before the run, was
selected for the next boot at the end of the trace boot; the lane had decided to boot it only if the strip showed. It
did not show, and 6336 never ran. A boot of it could still have shown the strip, so **whether the strip needs the
trace is still not known, and that part of card #344 is not met.**

**My judgement, for whoever decides:** two trace-build runs showed no strip, from `fbcfa67d` with the test at 97 s
(#322) and from `148c5a3a` at 7 s (this one). The D3D9 user-mode driver changed between those sources, neither run
matched #269's timing, and neither booted a build without the trace. #269 saw the strip on c01 with older source. I
would close this unless the strip shows up again; whether
some later change removed it was not examined.

Health: at the end of the trial boot, no driver problem, minidump, bugcheck event, application error or display or TDR
event (the install boot was not read). A live `journalctl -k -f` guard ran in each boot; the host window 18:11:51 to
18:19:30 has 49 kernel lines and no `NVRM: Xid` (the same search over 2026-11-30 16:25 to 16:26 finds that day's one).
Three starts (host time): 18:11:53 release driver, the domain shut itself off (seen 18:11:58); 18:11:58 release
driver, 6335 installed, clean stop, off by 18:13:17; 18:13:27 trial 6335, the one test boot, clean stop, off by
18:18:37. Child reset 63 at 18:11:53, 64 at 18:19:01. No memory pressure. c03 was left shut off and reset
to `b0004`.

## Final two c02 trials (card #359, 2026-12-01)

**No black strip was detected in the retained images.** Trials 2026.11.30.6245 (HAL only) and 6246 (HAL + DDI trace) were built from the same source, `5fdb003a378401bcd92939184c46f668af21311b`, with the same `test_d3d9_window_ops.exe` (SHA-256 `2ae7476d310c19eaedf9dd84f0a803a5ef6007c7218b8cac4cb3a3e36383ef05`). Both runs passed `ex`; retained guest health checks report zero bugchecks, dumps, application errors and display/TDR events.

| trial | start condition | test result and retained images |
| --- | --- | --- |
| 6245, HAL only | **Missed #269 timing.** Taskbar visible in first 10.3 s image and at 35.5 s test start. | `PASS ex failures=0`; no strip in images, with taskbar already drawn. Timing criterion not satisfied. |
| 6246, HAL + DDI trace | **Met start timing.** Taskbar-less desktop at 16.5 s; test start logged at 42.0 s, before the 43 s limit. | `PASS ex failures=0`; no strip detected in retained images. The 42.0 s pre-start, 46.3 s during and 56.8 s after captures are byte-identical, so they do not establish that console pixels were updating during the test. Taskbar absent at 102.8 s and drawn by 118.9 s. |

This one-run-per-configuration pair does not establish that DDI trace caused the difference in taskbar timing. The trace directory and per-process Explorer/DWM logs were present in 6246. No release-driver or no-HAL D3D9 test control was run. The card's done criterion requires both builds to run at the specified timing and remains unmet because 6245 missed timing. #359's explicit last-attempt constraint still applies; no further boot is authorized by this result. See the card's attached evidence note for artifact links and hash/timestamp detail.

