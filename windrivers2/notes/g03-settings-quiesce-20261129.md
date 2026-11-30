# SystemSettings Quiesce hang on the hardware path (goal 5, card #39), 2026-11-29

## Result

**Not seen on current `main`.** Two release trials, each built from the `main`
of the time it ran, did 30 Settings open and close cycles over five cold boots
with both adapters. They logged no `Application Hang`, no `Application Error`
and no other application fault.

| Trial (driver) | Source commit | Desktop flip default | Cold boots | Settings cycles (ok) | Application faults in the boot records |
| --- | --- | --- | --- | --- | --- |
| 2026.11.29.5132 | `ba00176d` | on | 3 | 18 (18) | 0 |
| 2026.11.29.5133 | `abaf03bd` (with #45 and #48) | off | 2 | 12 (12) | 0 |

Slot c01, `tools/dwm_soak.py` as merged by card #2 (`388dc8c5`, file SHA-256
`78644396518afc9b7b65229a8484a517dc2302424134ffca656bbd2977a19843`), 180 s of
shell use per boot. The runs did not set `OSVGPU_FLIP_PRIMARIES`. All five boots
passed the soak, each with 32 of 32 shell steps. In the last boot of each trial
the Application log was read again after the soak (about 2 min after the last
cycle of 5132, and about 2 min after that of 5133): no `Application Hang` or
`Application Error` event since boot and no Windows Error Reporting entry naming
`SystemSettings`. Opened once more in that boot, `SystemSettings.exe` had
`osvgpu-wddm-umd.dll` and `osvgpu-shader-compiler.dll` loaded, so Settings is
on the hardware path.

Each Settings cycle opens `ms-settings:display`, waits until
`SystemSettings.exe` or `ApplicationFrameHost.exe` is in front (in these 30
cycles it was `ApplicationFrameHost`, with `SystemSettings.exe` running), waits
4 s and sends Alt+F4. The tool reads the Application log since boot after the
shell use.

## Earlier records

From card #2's runs (lane-2, slot c02) and card #45's (c03). Those before the
merge of card #2 used its patch as it then stood in the queue; the first
attached version is `card2-dwm-soak.patch`, SHA-256
`67e7d687880aea7147e4b75c29ca20157ab9fc8d87583590d14584409bb86885`, and its
drag step changed in between.

| Trial (driver) | Boot records | Settings cycles | `SystemSettings.exe` Quiesce events |
| --- | --- | --- | --- |
| 5200 (card #2, base `e00f7ef2` + fix) | 1 | 6 | 1 |
| 5201 (card #2, base `6495ebcd`), two records | 2 | 5 and 6 | 2 and 2 |
| 5202 (card #2, base `4170d3fc`) | 7 | 6 each, 42 | 0 |
| 5206 (card #2) | 5 | 6 each, 30 | 0 |
| 5311 (card #45, `d2d684be`, desktop flip on) | 5 | 4 each, 20 | 0 |

lane-2 also reports no `Application Hang` event in five-boot runs of 5207, 5208
and 5209 (card #39 comment; those records were not re-read here). The collector
does record hangs: in card #45's single-display boots it reported
`ApplicationFrameHost.exe` hangs (card #56).

**The adapter-disabled A/B is one boot** (card #2, on 5202), with no
application fault. It was not tested further and decides nothing, since the
boots with the adapter enabled show no hang either. This result rests on the
open and close cycles above.

## What changed

Between the bases of 5201 and 5202, `main` gained three driver changes: section-backed shared surfaces (#5), faster
host RPC completion (#13) and renamed dynamic buffers (#7). The hang stopped appearing in that interval. **Which of
them matters was not tested**, and card #2's own patch was in both trials. Faster allocation and teardown (#13) is a
plausible reason for a process meeting its suspend deadline; it is not shown.

## What this does not show

- No thread of a hung process was examined: there was no hang left to examine.
- The check sends Alt+F4 and waits for the foreground to change. It does not time how long the process takes to
  suspend.
- Neither of the new trials used the vGPU as the only display.
