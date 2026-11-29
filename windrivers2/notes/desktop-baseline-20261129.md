# Desktop performance baseline (2026-11-29)

One round child (`c01`, round r0006, base b0003, released driver 2026.11.27.357,
4 vCPU, 8 GB), measured with `tools/desktop_baseline/measure.py`. Every figure is
from a cold boot of a child that had been booted once and shut down cleanly.
The other three slots were running other tests (host load 8-13 on 32 CPUs).

## Answer

**Desktop load on the released driver is not GPU-bound.** The vGPU engine stayed
at 0-0.2 % mean during boot (highest single 1 s sample: 10 %). Guest disk busy
time averaged 11-31 % in the first 30 s of sampling and 1-11 % once settled. The
time and the CPU go to a driver defect and to Windows boot and logon work:

- DWM never gets a hardware device. It crash-loops (`dwmcore.dll`, `0x889800b3`)
  for as long as the desktop is up and composes on WARP in between. WerFault,
  wermgr and the restarting dwm are then the top CPU users.
- With our adapter disabled (Basic Display Adapter + WARP only) the same child
  has a usable desktop about 9-11 s sooner and does not crash at all.

The device-creation cause is the 4x D24S8 report fixed by card #11
(`8b3136fc`). With that fix DWM keeps one process, **but the shell hangs when our
adapter is the only display** (below). That, not throughput, is the next
desktop problem.

## Boot to desktop (seconds after `vgpu-rounds child start`)

| Run | Agent | Logon | Explorer | Usable | DWM exits in ~3.5 min | Windows MainPathBootTime | Settled guest CPU |
|---|---:|---:|---:|---:|---:|---:|---:|
| 357, as shipped (1) | 21.4 | 21.4 | 24.2 | 34.4 | 42 | 23.4 | about 30 % |
| 357, as shipped (2) | 18.6 | 18.5 | 21.0 | 31.7 | 93 | 19.1 | 65 % |
| 357, our adapter only | 19.2 | 19.5 | 23.2 | 34.0 | 66 | 20.0 | 56 % |
| control: our adapter disabled | 11.0 | 11.1 | 13.8 | 23.0 | 0 | 9.9 | 15 % |
| #11 fix, both adapters | 17.1 | 30.9 | 32.1 | 69.8 | 0 | 24.6 | 14 % |
| #11 fix, our adapter only (A) | 18.7 | 32.3 | 33.6 | never | 0 | 12.4 | 19 % |
| #11 fix, our adapter only (B) | 19.2 | 35.1 | 36.6 | never | 0 | 11.7 | 17 % |

- "Usable": `Shell_TrayWnd` and `Progman` answer `WM_NULL` within 250 ms and
  `StartMenuExperienceHost` runs, for 6 samples in a row. The probe is a logon
  task that Windows starts 6-9 s after Explorer, so the value is an upper bound
  (control: first sample 22.1 s, usable 23.0 s).
- "Settled" is the last 60 s of sampling, as a share of all 4 vCPUs.
- Run (1) used the first version of the tool: its settled CPU figure is from
  its idle/drag phases (32 %).
- The guest agent answers 6-10 s later whenever the vGPU adapter is enabled
  (17.1-21.4 s against 11.0 s). There is only one control boot, so treat the
  size as indicative; host vGPU start and our miniport start are not separated.
- On the two-adapter boot with the fix, the taskbar stopped answering from
  about 37 to 43 s and from 47 to 68 s, then recovered.

## Which adapter DWM renders on

| Run | Primary display | Modules in `dwm.exe` |
|---|---|---|
| 357 (all) | Basic Display Adapter, or ours when the VGA is disabled | `d3d10warp.dll`; no osvgpu UMD |
| control | Basic Display Adapter | `d3d10warp.dll` |
| #11, both adapters | Basic Display Adapter (VNC head); ours is second, 800x600 | osvgpu UMD and `d3d10warp.dll` |
| #11, our adapter only | ours | osvgpu UMD only |

The round slots have an emulated VGA for VNC and Windows makes it primary. A
figure taken there with the window on the primary display describes the VGA
path, even when DWM also drives our adapter. Use `--config no-vga` to measure
our output alone.

## CPU, window drag and Start

Phases run in the user's session: 30 s idle, 15 s of moving a 480x320 window,
8 Start open/close cycles. Presents are DxgKrnl `Present::Info` (event 184)
events; "frame" is the interval between presents of that process. CPU is percent
of one vCPU.

| Run | Idle: dwm / explorer | Drag: dwm / explorer | Drag: DWM presents/s | Drag frame p50 / p95 / max ms | Start: opened, p50 latency |
|---|---|---|---:|---|---|
| 357 as shipped (2) | 30 / 10 | 31 / 9 | 2.8 | 29 / 1963 / 2191 | 8 of 8, 20 ms |
| 357 our adapter only | 29 / 7 | 28 / 7 | 1.0 | 2 / 3150 / 3150 | 8 of 8, 35 ms |
| control (no vGPU) | 0 / 0.2 | 16 / 5 | 45.7 | 16.8 / 33.4 / 63 | 8 of 8, 33 ms |
| #11 both adapters | 0.8 / 0.3 | 9 / 3 | 36.9 | 30.8 / 33.0 / 61.5 | 8 of 8, 33 ms |
| #11 our adapter only (B) | 5 / 2 | 5 / 2 | none traced | - | 0 of 8 |

- On 357 the DWM present figures are spread over many short-lived processes;
  the gaps are the restarts. Run (1) shows the same: about 7 presents per
  instance during the drag.
- Start latency is the time from the Windows key until the foreground window
  belongs to SearchHost or StartMenuExperienceHost. It does not time the first
  drawn frame, and a cycle that begins with SearchHost already in front reads
  as about 1 ms.

## Shell hang with our adapter as the only display (#11 fix)

Reproduced on both boots, signed trial 2026.11.29.5900 (`e00f7ef2` plus the #11
patch):

- the taskbar answered 0 of 201 and 0 of 199 `WM_NULL` probes (1 s limit);
  `Progman` answered most of them;
- Start did not come to the front in any of 16 cycles;
- Windows' own boot record has `BootExplorerInitTime=0`;
- DWM kept one process, logged nothing, and used the osvgpu UMD; no bugcheck;
- no `Present::Info` event from any process was traced in boot B. The trace
  cannot tell "nothing was presented" from "presented by another path";
- `explorer`, `ShellHost`, `SystemSettings`, `LogonUI`, `CrossDeviceResume`
  and `dwm` had our UMD loaded;
- one `LogonUI.exe` `Windows.UI.Xaml.dll` `c000027b` fault per boot.

Where Explorer's taskbar thread blocks was not determined here.

## What this means for the other desktop cards

Order by what the measurements support:

1. #11, device creation (merged). It removes the crash loop, the largest
   measured cost on 357.
2. The shell hang above. Until it is fixed, nothing can be timed on our output.
3. #2, the soak check that DWM stays on our adapter. It should also assert that
   the taskbar answers: DWM alone looked healthy during the hang.
4. Present path (#3, #14, #4): the only later items with a frame-time symptom
   once the shell works.
5. Resource-churn costs (#7, #13, #9): plausible for a UI thread that creates
   many small surfaces, **not measured here**.
6. #8, #6, #5.

No card is closed. The GPU is not the cause of slow loading today, but only
because the hardware path does not get far enough to load it; these figures
cannot rule GPU throughput in or out once the shell runs on our adapter.

## Repeat

```sh
# hold tmp/runs/COORD/goal3/slot-cNN.lock; reset the child afterwards
python3 -I windrivers2/tools/desktop_baseline/measure.py c01 --out <run dir>/stock
python3 -I windrivers2/tools/desktop_baseline/measure.py c01 --out <run dir>/no-vgpu --config no-vgpu
python3 -I windrivers2/tools/desktop_baseline/measure.py c01 --out <run dir>/ours --config no-vga \
    --package <trial.iso> --stage <the directory the ISO was built from>
ssh edi vgpu-rounds child reset c01 --start
```
