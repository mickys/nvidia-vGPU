# Display modes on the vGPU output (goal 5, card #58), 2026-11-30

## Result

The vGPU output offers **800x600, 1024x768, 1280x800 and 1920x1080** at 60 Hz (before: 800x600 only). On trial 5316
(`72cab185` plus this change), `ChangeDisplaySettingsExW` to each new mode returned 0, `check_desktop_updates.ps1`
matched 85 of 85 captures at the new size, and switching back returned 0. 640x480, which is not offered, is still
refused (-2). Results were the same with desktop flipping off (the default) and on. With it on, DWM flipped three
buffers in every mode with no blit (130, 143, 130 and 128 flip events; each flip rectangle is the mode's size).
`tools/check_display_changes.ps1` still ends FAIL there because its clone topology step returns 31, as before this
change (card #45).

**With the vGPU as the only active display, Windows now picks 1024x768**, not 800x600.

## What changed

- `src/kmd/osvgpu_wddm_modes.inc` holds the mode table. The totals are the VESA DMT ones (reduced blanking for
  1280x800) and each pixel rate is total width x total height x 60. 800x600 stays the preferred mode.
- Cofunctional enumeration offers all modes, or only the size pinned on the other side (scaling is identity only).
  `IsSupportedVidPn` refuses a pinned size that is not offered and unequal source and target sizes. The monitor mode
  list gets all four. `CommitVidPn` accepts each with its own timing; the EDID's 40 MHz timing stays 800x600's alone.
- The software vblank and `GetScanLine` use the committed mode's line counts, and the timer is re-armed when only
  those change (every mode has the same frame period).
- **The aperture segment grows from 64 MiB to 256 MiB.** Allocations are committed to the aperture only, so this
  bounds what all processes together keep resident.

## Why the aperture changed

On trial 5314 (the modes, still 64 MiB; base `abaf03bd`), with the vGPU as the only display at 1024x768, shell use
showed application starts (Settings, charmap) that took 40 to 60 s, in 5 of 9 cold boots; three boots at 800x600 on
the same child had none. A guest sampler (GPU Adapter Memory counters, about every 3 s) showed shared usage capped at
about 60 MB with up to 96 MB committed, and during one stall flat at 53.9 MB with the CPU nearly idle.

Trial 5315 differed only in the aperture size. Shared usage reached 77 to 82 MB at 1024x768 and 121 to 128 MB at
1920x1080, and none of 6 boots at 1024x768 and 3 at 1920x1080 had a stall.

Why a full aperture makes an application wait that long, instead of making room, is **not known**; 256 MiB moves the
limit. Card #81 holds it. These runs were made before the 2026-11-30 ruling against soaks.

## Offline

`tests/test_wddm_stop.c` now runs the real enumeration, `IsSupportedVidPn`, monitor mode and commit callbacks:
what is offered with nothing or one side pinned, what is refused, and per mode the vblank deadline and scan line. It
failed when the re-arm on a changed line count was removed.

## Not covered

Other refresh rates, rotation, scaling, clone (fails as before), and loads that need more than 256 MiB. A shell soak
on trial 5316 was stopped after two passing boots at 1024x768 by that ruling.
