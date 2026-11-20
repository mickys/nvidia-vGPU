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

## Attributing a cold registration failure

Use the same [read-only PnP collector](../tools/capture-wddm-pnp.ps1)
with `-IncludeAdapterRegistration` and the full PCI instance. The extra
queries begin at the current Windows boot even when `-StartUtc` includes
pre-boot selection history. They preserve raw XML from
`Microsoft-Windows-DxgKrnl-Admin` (457/549, all candidates) and
`Microsoft-Windows-Kernel-PnP/Device Management` (1011, exact
`DeviceInstanceId`). A disabled or unreadable channel makes that evidence
incomplete. A zero count describes the returned records. Check channel
retention and the independent boot anchor, such as System Kernel-General
12 `StartTime`.

On the retained 10.0.26100.9974 provider:

| Event | What the payload can establish |
| --- | --- |
| DxgKrnl Admin 549 v1 | `GraphicsVendorId`, NTSTATUS and reason. Reason 3 is `StartAdapter_AddAdapterFailed`. Reasons 1 and 2 refer to the StartDevice DDI and InitAdapter stages. |
| DxgKrnl Admin 457 v0 | `pDeviceObject`, `Message`, `BucketingString`, `DescriptionString` and `Status` if the provider emits it. The object can be compared to the device-object chain in a matching boot trace. This event has its own trigger and status. |
| DxgKrnl 494 v0 | Generic diagnostic `EventDescription` and `EventData1`–`EventData5` with agent/type/partition fields. Older traces contain validation text here. The inspected descriptor has opcode 3 (DCStart). Require payload and same-attempt context that distinguish live validation from rundown. |
| DxgKrnl 110 v1 and 24/25 v0 | 110 gives hardware IDs and report-time LUID. Join 24/25 by the boot-local adapter pointer for selected capability fields and device object. 24 and 25 describe different phases. |
| Kernel-PnP 400/410/411 and 1011 | An exact instance can be tied to configuration, driver name/package and PnP status where the record supplies those fields. 1011 gives the instance and removed count. Its schema has no NTSTATUS. |

Keep the boot cutoff, complete device inventory, ordered selection/binding
history, exact instance, published INF and independently verified package
hashes. Use loaded-image backing path and hash where available. On teardown,
a selected SYS hash plus fresh miniport callbacks supports a weaker execution
association than a loaded-image sample. A current binding alone cannot
identify the package during an earlier attempt.

Check candidate records against the same boot and package interval. Require
an unambiguous device-object or adapter-pointer chain wherever the schema
supplies those keys. For 549, corroborate with unique inventoried hardware,
exact-instance PnP events and the same-attempt trace where available.
Report that association as inferred. Multiple eligible adapters, retries
or intervening binding changes without a distinguishing key leave the
status unassigned. Vendor or time proximity alone cannot resolve ties.
Treat NTSTATUS in 549, PnP problem status, and the StartDevice DDI status
as separate observations.

For a stopped ETL, retain its header plus the successful final
`ControlTraceW` stop output when available, provider masks and levels,
trace start/end, and the capture mode and limit. Require zero events lost,
zero log buffers lost and zero real-time buffers lost (where applicable),
successful decode, and coverage of the full attempt with eligible masks
before claiming a complete ETW sequence. Unknown or nonzero loss, wrap,
early stop, or excluded providers/events invalidate that claim. Positive
records can still be quoted as observations with their loss caveat.
Keep durable EVTX evidence independent of ETL coverage.

For validation text in an independently authorized future capture, verify
the installed build's descriptors using `Get-WinEvent -ListProvider`.
On the retained build, 494 uses provider keyword `0x40000000` and 549
uses Base `0x1` with Admin channel bit `0x0800000000000000`.
Both existing recipes omit the 494 keyword. If needed, extend the existing
focused session's DxgKrnl MatchAny mask to `0x0800000048000c41` at
level 5 to include these bits. This is mask eligibility on the inspected
build. Delivery of live validation text depends on the rejection path.
This also adds DriverEvents `0x400` for 457.
Keep the broad recipe for the StartDevice DDI and other broad milestones.
The retained failed G04 ETL lost 108,359 events. The healthy focused ETL
reported zero loss, but its mask did not cover 494 or 549. Neither trace
establishes that an invalid-operand diagnostic would have fired.

### When the event payload ends at status

Start with offline inspection of the matching DxgKrnl image and symbols.
A public symbol or disassembled reject branch can locate a prospective
observation point. The image alone cannot recover runtime input. A dump
or local kernel debug snapshot taken later can show surviving state.
Neither can generally recover transient arguments after adapter teardown.
Driver Verifier changes runtime behavior and has no documented guarantee
of reporting the internal DxgKrnl operand. An ETW stack, where supported
for the event and captured, may locate the reporting code. It does not
save the earlier validator's arguments.

The least invasive supported route identified for observing the transient
operand is a narrowly scoped **remote WinDbg/KD kernel-debug session** on
a separately authorized disposable replica, with a breakpoint before the
specific rejecting branch or call and a return observation. This requires:

1. A matched cold reproduction with the exact OS build, target instance,
   signed package and topology, private boot state and a rollback path.
   Pin the exact `dxgkrnl.sys`, kernel and miniport images and matching
   symbols by PDB GUID/age. Preserve a normal, debugger-free control.
2. A separate debugger host with Debugging Tools for Windows and symbols
   pre-cached for an offline network. For KDNET the target must support
   a debugger NIC and have an isolated host route, permitted UDP port
   (Microsoft recommends 50000–50039) and the generated KDNET key. Check
   target support using the matching `kdnet.exe` and `VerifiedNICList.xml`.
   If the NIC is unsupported, use a supported serial connection such as
   a VM COM endpoint and host named pipe, where available. The chosen
   Windows loader entry needs kernel debugging enabled (`bcdedit /debug
   {ID} on`) and matching transport settings. For KDNET the debugger connects with
   `windbg -k net:port=<port>,key=<key>`. Attach before normal driver startup. Boot-loader debugging is a separate setting.
   Administrative access and separate authorization for BCD and any
   Secure Boot/BitLocker prerequisites are required. Stop if the lane's
   policy forbids those prerequisites.
3. A verified symbol or build-specific instruction address for the rejecting
   branch, plus an unambiguous target device object/context within that
   boot. Use a target-scoped breakpoint, preferably hardware execute if
   available and suitable, and resume promptly. Record call stack, relevant
   registers and bounded memory before reuse, the branch taken and returned
   NTSTATUS. For capability validation capture the consumed buffer and
   length. For an identity check capture the tested value and assignment
   or publication state. An outer return breakpoint alone gives the
   aggregate error already available in 549.

Public symbols offer function names where published. They may omit private
types, locals or inlined validator names. If the matched image and public
symbols cannot resolve the check, request Microsoft diagnosis or matching
private symbols. Report only operands decoded from the actual instruction
and runtime state. Breakpoints can perturb boot timing, so compare the
stage and status with the normal reproduction. Restore the disposable
replica's debug configuration after any separately authorized work.

[Microsoft KDNET setup](https://learn.microsoft.com/en-us/windows-hardware/drivers/debugger/setting-up-a-network-debugging-connection-automatically)
· [Microsoft VM serial setup](https://learn.microsoft.com/en-us/windows-hardware/drivers/debugger/attaching-to-a-virtual-machine--kernel-mode-)
· [Microsoft breakpoints](https://learn.microsoft.com/en-us/windows-hardware/drivers/debuggercmds/ba--break-on-access-)
· [Microsoft public and private symbols](https://learn.microsoft.com/en-us/windows-hardware/drivers/debugger/public-and-private-symbols)
