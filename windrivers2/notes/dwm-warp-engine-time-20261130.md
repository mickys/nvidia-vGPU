# DWM's engine time on WARP (goal 5, card #71), 2026-11-30

## Result

**DWM's WARP engine time goes with the guest's emulated VGA screen.** With that
screen enabled, a window animating on it adds engine time on the Microsoft Basic
Render Driver (WARP), and one on the vGPU screen adds it on the vGPU. With it
disabled, `dwm.exe` accumulated **no WARP engine time**: 0.0 s in all six phases
of three boots. The Microsoft Basic Display Adapter that drives the emulated
screen has no hardware Direct3D device. The disable A/B puts the cause there,
outside the driver; nothing in `src` changes it.

What is measured is **engine running time per adapter**. It is not an amount of
rendering (see the limits).

## Measurement

Slot c01, signed release trial 2026.11.29.5136 (`1abf12b4`), flipping at its
default (off). Per phase, the change in the `GPU Engine(*)\Running Time` counter
of `dwm.exe`, summed per adapter (only the `3d` engine had a counter). A phase
is a 20 s run measured over a 27 to 30 s window. "Window" is a 320x240 topmost
window that moves and changes colour about 61 times a second on one screen.
Each value is one cold boot; three boots per arm.

Arm A, both screens (emulated VGA 1280x800 primary, vGPU 800x600):

| Phase | WARP engine time, s | vGPU engine time, s | `dwm.exe` CPU time, s |
| --- | --- | --- | --- |
| idle | 1.6 / 1.3 / 1.6 | 0.5 / 1.5 / 0.5 | 0.8 / 0.8 / 0.8 |
| window on the emulated screen | 17.3 / 17.4 / 17.6 | 0.8 / 2.1 / 0.9 | 4.0 / 3.6 / 3.9 |
| window on the vGPU screen | 1.9 / 1.9 / 1.7 | 5.2 / 6.8 / 5.4 | 2.8 / 3.2 / 3.5 |

Arm B, emulated VGA disabled in the guest, vGPU 800x600 only:

| Phase | WARP engine time, s | vGPU engine time, s | `dwm.exe` CPU time, s |
| --- | --- | --- | --- |
| idle | 0.0 / 0.0 / 0.0 | 0.8 / 5.0 / 4.4 | 0.8 / 0.9 / 0.6 |
| window on the vGPU screen | 0.0 / 0.0 / 0.0 | 9.0 / 13.7 / 8.5 | 4.2 / 3.0 / 3.6 |

`dwm.exe` was one process through each boot's phases and had both
`d3d10warp.dll` and `osvgpu-wddm-umd.dll` loaded, in both arms. Why the idle
vGPU time of two arm B boots (5.0 and 4.4 s) is higher than the other idle
values was not examined.

**Not traced:** which swap chains and surfaces DWM creates on WARP. In arm A's
idle and vGPU-window phases nothing is animated on the emulated screen, yet WARP
has 1.3 to 1.9 s. That time is attributed to composing the emulated screen **by
the A/B alone**: with the screen disabled it is 0.0 s. The same A/B shows that a
capability answer or an error fallback of our driver is not what brings DWM to
WARP, since with only our adapter active it accumulates no WARP time.

## Bugcheck record

Recorded for each of the six measured boots, at its start and again after its
phases, and also for the boot that disabled the screen and for one record-only
boot after the last (14 records). In every record `C:\Windows\Minidump` did not
exist (0 files), `C:\Windows\MEMORY.DMP` was absent, and since that boot there
was no System-log BugCheck event 1001, no Kernel-Power event 41 and no live
kernel report. The host logged no GPU Xid.

## The 2 to 3 times seen in the soak

The reviewer of card #2 saw WARP at two to three times our engine time. **These
figures come from card #39's trials 5132 and 5133, not from this trial.** By the
end of each of those five boots (logon, then 180 s of shell use that includes
drags on both screens) DWM had 50 to 58 s of WARP engine time and 13 to 21 s on
the vGPU. The emulated screen is the primary there, with the taskbar, Start and
Search, and it has 2.1 times the pixels of the vGPU screen. By the A/B above,
the ratio depends on this guest's screen layout. It was not split by shell step.

## A guest without the emulated screen

In arm B only our adapter accumulates DWM engine time. That configuration is not
yet good enough to recommend: cards #56 (drags stop, Explorer faults) and #76
(one boot in 25 that never logged on, with flipping on) are open for it. This run
did not exercise the shell or injected input there.

## Limits

- **Running time against CPU time is unexplained.** With the window on the
  emulated screen, WARP's engine counter shows about 17 s while all of
  `dwm.exe` used about 4 s of CPU time in the same window, although WARP renders
  on the CPU. This run does not explain the gap. So the counter says on which
  adapter DWM's engine time accrues, not how much rendering each did, and the
  two adapters' seconds do not compare as amounts of work.
- No ETW trace named a device per swap chain.
- The animated window is plain GDI. Video, acrylic and other effects were not
  measured separately.
