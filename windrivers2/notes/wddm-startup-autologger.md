# Capture Windows display adapter startup with ETW

Use an elevated Windows PowerShell session on an authorized disposable guest.
The [registry recipe](../tools/wddm-startup-autologger.reg) enables the
DxgKrnl and Kernel-PnP manifest providers at level 5 with keyword masks
`0xc41` (Base, Resource, DriverEvents, LongHaul) and `0x1b020` (Performance,
BootInit, DriverLoad, DeviceStart, DeviceEnum), respectively. The session
uses the default sequential file and performance-counter clock, with a
128 MB cap.

1. Check that the session name, GUID, and output path are unused. Import
   the recipe with `reg.exe import .\wddm-startup-autologger.reg`, then
   boot the disposable guest once. For offline hive provisioning, resolve
   the intended control set from the hive's `Select` key and substitute that
   numbered control set for `CurrentControlSet`.
2. After startup, read `Status` under the session key and query the running
   session with `logman query G04Round20Boot -ets`. Expect `Status=0`,
   both provider GUIDs and masks, and zero buffers lost. Set `Start` to
   zero before stopping. Stopping flushes the final buffers.
3. Read the ETL with `Get-WinEvent -Path $path -Oldest`. Keep the original
   ETL with the provider, event ID, version, timestamp and XML payload for
   any reported milestone. Remove the session key after saving the trace.

```powershell
$key = 'HKLM:\SYSTEM\CurrentControlSet\Control\WMI\Autologger\G04Round20Boot'
Get-ItemProperty -LiteralPath $key -Name Status
logman query G04Round20Boot -ets
Set-ItemProperty -LiteralPath $key -Name Start -Value 0
logman stop G04Round20Boot -ets
$path = Join-Path $env:SystemRoot 'System32\LogFiles\WMI\G04Round20Boot.etl'
Get-WinEvent -Path $path -Oldest |
    Group-Object ProviderName, Id, Version | Sort-Object Name |
    Format-Table Count, Name
```

The archived G04 configuration used `REG_EXPAND_SZ` for `FileName`.
On the same healthy .334/.354 boot, the archive reproduced startup
status 87 (0x57), while a control with an explicit `REG_SZ` path in the
same directory started and wrote an ETL. Both explicit-path variants
retained the archived `MaximumFileSize` value. The successful control
reported the default 100 MB limit. The AutoLogger registry value is
`MaxFileSize`, which differs from the live API's
`EVENT_TRACE_PROPERTIES.MaximumFileSize` member. The minimal configuration
started successfully with the default file path and the requested 128 MB
limit. [Microsoft AutoLogger settings](https://learn.microsoft.com/en-us/windows/win32/etw/configuring-and-starting-an-autologger-session)
[Microsoft EVENT_TRACE_PROPERTIES](https://learn.microsoft.com/en-us/windows/win32/api/evntrace/ns-evntrace-event_trace_properties)

Verify provider delivery first with a normal bounded session. Put these
lines in a temporary ASCII provider file and run
`logman start G04Round20Live -ets -o <unused-etl-path> -f bin -max 32 -pf <provider-file>`.
Query the session with `logman query G04Round20Live -ets`, stop it with
`logman stop G04Round20Live -ets`, then decode the ETL. The healthy G04
control collected 2,194 DxgKrnl events with an eight-second wait. Both
providers were enabled. A read-only PnP enumeration produced no Kernel-PnP
records under this mask. Adapter startup delivery required the boot
trace. [Microsoft StartTraceW](https://learn.microsoft.com/en-us/windows/win32/api/evntrace/nf-evntrace-starttracew)
[Microsoft EnableTraceEx2](https://learn.microsoft.com/en-us/windows/win32/api/evntrace/nf-evntrace-enabletraceex2)

```text
{802ec45a-1e99-4b83-9920-87c98277ba9d} 0xc41 5
{9c205a39-1250-487d-abd7-e831c6290539} 0x1b020 5
```

The healthy boot delivered these manifest events.

| Provider and IDs | Payload available |
| --- | --- |
| DxgKrnl 138/139 | Miniport context, VidPN source count, child count and status for the StartDevice DDI |
| DxgKrnl 24 | Adapter pointer, miniport context and selected caps including `MaxSlotId`, `FlipCaps` and `AlignmentShift` |
| DxgKrnl 110 v1 | PCI identifiers and adapter LUID, with the adapter pointer for correlation within the trace |
| DxgKrnl 126/127 | PnP dispatch start/stop with the device object and return status |
| Kernel-PnP 216/217/218 | Device-start timing with a `DriverName` field and status on completion |

Treat event 26 as adapter rundown when emitted. Event 549 v1 has a
vendor ID, status and failure reason. Kernel-PnP 410/411 can identify a
specific instance and 1011 carries the instance and device count.
These events have distinct triggers. None of 26, 549, 410, 411 or 1011
appeared in this healthy boot ETL. The retained failed boot records
549 and 1011. The inspected manifest and payloads do not expose a
complete `DxgkDdiQueryAdapterInfo` request or return buffer, the exact
rejected internal argument, standard-allocation pitch alignment, or
an explicit Windows registration-commit status. Adapter-report and
caps events are observable milestones for correlation.

On G04, event 218 reported status zero with the exact PCI instance in
`DriverName`, about 17.8 seconds before that adapter's DxgKrnl 139.
Correlating the miniport context linked 139 to event 24, 4.2333 ms
later. The adapter pointer joined event 24 to the NVIDIA PCI identity
and LUID in event 110. Keep the ordering and join keys when reporting
startup. An early PnP completion cannot establish the later graphics
registration.

## Focused adapter identity and lifecycle capture

Use the [focused registry recipe](../tools/wddm-startup-autologger-focused.reg)
when the investigation needs the adapter's PCI identity and LUID, adapter
start/stop, device start, and exact-instance PnP timing. Follow the same
procedure with session `G04FocusedIdentity` and the default
`System32\LogFiles\WMI\G04FocusedIdentity.etl` path. Use one boot of a
disposable child with private EFI and TPM state. Stop the session promptly
after the target starts.

The focused AutoLogger matches DxgKrnl `0x08000840` and Kernel-PnP
`0x8020` at level 5. Both enable `EVENT_ENABLE_PROPERTY_IGNORE_KEYWORD_0`
(`0x10`). It uses 64 KiB buffers, 32–128 buffers, and a 128 MB file cap.
For the bounded live probe, use the same masks in the provider file and add
`-bs 64 -nb 32 128` to the 32 MB `logman start` command. The live probe
checks provider delivery. Use a boot trace for startup milestones.

Record `EVENT_TRACE_PROPERTIES.EventsLost` and both buffer-loss counters
from the successful `ControlTraceW` stop, or read the stopped ETL header
for events lost and buffers lost. `logman query` reports buffer loss.
Join event 110 to 24/25 and 27 by adapter pointer within the trace, and
match PnP 216/218 by the full PCI instance. Use the broad recipe when
you need StartDevice 138/139. For failures, preserve same-boot DxgKrnl
Admin 549 and Kernel-PnP Device Management 1011 from their durable channels.
