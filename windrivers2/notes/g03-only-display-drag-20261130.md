# vGPU as the only display: drag failure and Explorer crash (card #56), 2026-11-30

## Result

**Neither fault was seen on the builds tested. The cause of both is unknown, and
nothing was fixed.**

Slot c01, signed release trials, emulated VGA disabled in the guest (the vGPU is
the only display), desktop flipping at its default (off).

| Run | Trial (source) | What ran | Result |
| --- | --- | --- | --- |
| Shell soak, 3 cold boots, about 3 min of shell use each | 2026.11.29.5137 (`1abf12b4`) | `tools/dwm_soak.py` | 3 of 3 passed; 24 of 24 drags, 24 of 24 Settings cycles |
| Drag repeats, once, 36 min, in the third boot above | 5137 | 240 attempts of `tools/check_window_drag.ps1` with a log of foreground, capture and move/size WinEvents | 240 of 240 moved the window |
| Shell soak, 1 cold boot | 2026.11.29.5138 (`72cab185`, with card #74's miniport change) | `tools/dwm_soak.py` | passed; 8 of 8 drags, 8 of 8 Settings cycles |

In the recorded Application log of each soak boot, and again after the drag
repeats, there was no `Application Error` or `Application Hang` event. So the
Explorer `ApplicationFrame.dll` access violation was not seen, and neither was a
`SystemSettings.exe` `Quiesce` hang (asked for after card #39). Full local dumps
were enabled for `explorer.exe`, `ApplicationFrameHost.exe`, `TextInputHost.exe`
and `SystemSettings.exe`; none was written. The guest recorded no bugcheck and the
host no GPU `Xid`.

Two more boots on 5138 were stopped when the 2026-11-30 ruling against soaks and
long repeat runs came in. No further runs were made.

## What this does not show

- Why the faults happened on trial 5311, or what changed. Card #45's trial 5313
  also passed all 50 of its drags with the vGPU as the only display.
- Lane-3's finding from card #45 still stands unexplained: in its one failed
  attempt of 160, the injected input arrived and the window's mouse capture was
  gone before the move loop started.
- Nothing with desktop flipping turned on, and no control with both screens.

For a new drag check, use `rounds run <tree> --tests window-drag` and retain the WinEvent observations
(`EVENT_SYSTEM_FOREGROUND` to `EVENT_SYSTEM_MOVESIZEEND`) to see which window
takes the capture. The runner used here is with the card's evidence.
