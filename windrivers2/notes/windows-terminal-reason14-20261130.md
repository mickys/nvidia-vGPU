# Windows Terminal's reason-14 device errors also happen without our driver (card #61, 2026-11-30)

## Result

DxgKrnl's `VidSchMarkDeviceAsError Reason=14`, seen as Windows Terminal closes,
**happens just as often with our adapter disabled** (10 per five launches in each
of three runs with it enabled and three with it disabled). Our driver is not needed to
raise it. What the code means, and what condition raises it, are still not known.

## Runs

Signed trial 2026.11.29.5213 (main `6b725dda`; desktop flip off, its default),
slot c02, base b0003, one child reset once and then installed. **Three runs per
arm, each its own cold boot** with its own DxgKrnl trace (all keywords, level 4,
with process events) around five console windows opened one after another in the
signed-in session (`cmd /c ping -n 7`), each left to close. Windows Terminal
hosted every one and exited each time. For arm B the vGPU display device was
disabled once, in a boot of its own, before the three B boots.

| Run | Our adapter | Terminal processes | Devices they created | Reason 14 from Windows Terminal | Reason 14 from others |
|---|---|---|---|---|---|
| A1 | `OK` | 5 | 10 (2 each) | **10** | 1 (`msedgewebview2.exe`) |
| A2 | `OK` | 5 | 10 (2 each) | **10** | 1 (`msedgewebview2.exe`) |
| A3 | `OK` | 5 | 10 (2 each) | **10** | 1 (`msedgewebview2.exe`) |
| B1 | disabled (status `Error`) | 5 | 10 (2 each) | **10** | 1 (`msedgewebview2.exe`) |
| B2 | disabled (status `Error`) | 5 | 10 (2 each) | **10** | 1 (`msedgewebview2.exe`) |
| B3 | disabled (status `Error`) | 5 | 10 (2 each) | **10** | 1 (`msedgewebview2.exe`) |

Reason 14 was the only reason in every trace. The Microsoft Basic Display Adapter
was `OK` throughout. In the B runs only Microsoft's display drivers were enabled,
so those terminal devices were not on our driver. An earlier single pair on
trial 5212 (main `5f80cb0d`) gave the same terminal counts.

**Bugcheck record, every boot:** no minidump, no `MEMORY.DMP` and no BugCheck
event 1001 in any of them, including a last cold boot made to check the shutdown
after B3. Each stop after a run was confirmed clean. The first boot after the
child reset logged one Kernel-Power 41 with `BugcheckCode=0`, 2 s after booting
and before anything was installed; no later boot logged one. The host logged no
NVRM Xid.

## Limits

- **Which adapter each device was on is not recorded**, in either arm. DxgKrnl's
  `Device` events carry no adapter field on this build, so the report's adapter
  and device columns are empty. In A the terminal's devices may not have been on
  our adapter either: the emulated VGA is the primary display.
- Errors were counted by process name, not matched to individual devices. Ten
  devices and ten errors in each run is consistent with one each, not a proof.
- All A runs came before all B runs, on one child.
- This says nothing about other reason codes, or about the device errors of
  cards #54 and #69.

## Replay

The Rust `trace_reports::reason14_report` collector takes decoded DxgKrnl and
kernel process events plus the process names observed during capture. It
counts scheduler errors by reason and process and reports terminal devices.

The managed test named reason14-console brackets five interactive console
launches with a DxgKrnl and Kernel-Process trace. The test records the console
hosts and display device status in stdout and preserves reason14.etl as evidence.
