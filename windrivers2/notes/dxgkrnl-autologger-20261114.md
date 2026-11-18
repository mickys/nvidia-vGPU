# G04 DxgKrnl startup trace — 2026-11-14

Scope: one temporary DxgKrnl AutoLogger session on `windrivers-w11-04` while
package `.29` was installed. The trace was stopped and the AutoLogger registry
configuration removed after conversion. No other guest, mdev, manager, or host
module was changed.

The `.29` boot trace covered 117 seconds and contained 122,824 events, of which
71,576 were lost under the all-keywords capture. The retained event 549
(`Microsoft-Windows-DxgKrnl`, task 348, keyword 1) reported
`StartAdapter_AddAdapterFailed` with `STATUS_REVISION_MISMATCH`.

Immediately before the failure DxgKrnl emitted event 494:

```
Driver returned an invalid NTSTATUS code: 0xC00000BB
```

The `QueryAdapterInfo` call ring identifies type 15
(`DXGKQAITYPE_PHYSICALADAPTERCAPS`) returning `STATUS_NOT_SUPPORTED` for input
size 4 and output size 24. The corresponding query callback occurred after the
successful `StartDevice`; the miniport's `DXGKRNL_INTERFACE.DeviceHandle` was
available. This is the concrete reason `.30` now fills the physical-adapter
caps response and returns success.

On `.30`, the type 15 QAI returned success, recorded physical adapter index 0,
and returned device handle `0xffff9a06d5b2f030`. COPY0 still completed with
exact readback and semaphore. Event 549 advanced to
`STATUS_INVALID_PARAMETER` (`0xC000000D`) while PnP remained Code 43. The next
trace should use only DxgKrnl keywords Base, Profiler, and AzureTriage to reduce
event loss and identify which subsequent operation returns the new status.

## `.30` event order and `.31` change

The retained `.30` CSV was inspected around event 549. The driver registry
trace reports successful StartDevice (stage 0), successful queries for types
29, 1, 15, and 47, and a complete COPY0 readback. The ETW sequence before
event 549 also contains DxgKrnl event 494:

```
Adapter 0x...: SchedulingCaps.MultiEngineAware is not set by WDDMv2 driver
Adapter StartDevice has completed with status 0xC000000D
StartAdapter_AddAdapterFailed: STATUS_INVALID_PARAMETER
```

The status does not match the miniport's current StartTrace registry value, so
the event stream and registry snapshot may represent separate start attempts;
the explicit scheduler-capability diagnostic is actionable. Package `.31`
sets `DXGK_DRIVERCAPS.SchedulingCaps.MultiEngineAware` and records the returned
bit. Validate that event 494 disappears on the next target-only attempt before
attributing the remaining Code 43 to another DDI.

## `.31` install and fresh-worker result

The `.31` SYS was built and copied to G04, but its INF still declared
`DriverVer=0.1.0.30`. `Win32_PnPSignedDriver` and `pnputil` confirmed the
installed package remained `oem34.inf`, version `.30`; the absent
`DriverCapsMultiEngineAwareTrace` therefore did not test the new binary. A
device-only restart hit StartDevice stage 11 `STATUS_IO_TIMEOUT` on the guest
system-info RPC. After the approved recreation of only the G04 mdev, a fresh
worker started and COPY0 again completed. The target is active and appears in
`nvidia-smi vgpu -q`; the manager process is running, although there is no
systemd unit named `nvidia-vgpu-mgr.service`. The INF now declares `.31` and
the package must be rebuilt and installed again before the capability change
is considered runtime tested.

## `.31` fresh-worker boot trace

After correcting `DriverVer` to `.31`, Windows selected `oem35.inf` version
`0.1.0.31`. A temporary AutoLogger captured one clean target-worker start;
the trace was stopped and its registry configuration removed. `tracerpt`
reported 178,605 events and zero lost events over 77 seconds. G04's current
StartDevice trace is success, COPY0 readback and semaphore match, and
`DriverCapsMultiEngineAwareTrace=1`. PnP still reports Code 43 and Admin event
549 remains `STATUS_REVISION_MISMATCH`.

The capture contains three DxgKrnl event 494 records stating the driver
returned `STATUS_NOT_SUPPORTED` (`0xC00000BB`) in the adapter initialization
window, including one nested in a `DdiQueryAdapterInfo` ETW interval. The
miniport's four recorded QAI calls (types 29, 1, 15, and 47) all report success;
the QAI trace ring contains no fifth query. DxgKrnl also queried
`GUID_WDDM_INTERFACE_FEATURE` and `GUID_DXGK_MIPI_DSI`; the current
`DxgkDdiQueryInterface` returns `STATUS_NOT_SUPPORTED`, the documented result
for an unsupported interface. The precise source of the `STATUS_NOT_SUPPORTED`
records and subsequent revision mismatch remains unresolved. ETL, CSV, and
summary were kept on the guest only and removed after recording this finding.

## `.32` QueryInterface discovery and `.33` response

Package `.32` was selected as `oem36.inf` version `0.1.0.32`. A clean target
worker again reached StartDevice success and completed COPY0. The timestamped
QAI ring contains the same successful query types 29, 1, 15, and 47. The new
QueryInterface ring exposed the OS requests: among other standard display
interfaces, DxgKrnl queried `GUID_WDDM_INTERFACE_FEATURE` at versions 2
(size `0x38`) and 1 (size `0x30`); the miniport returned
`STATUS_NOT_SUPPORTED` for both. The v1 size matches the WDK feature interface
layout. Package `.33` now returns v1 on either request (version 2 downgrades
to the closest supported v1) and implements its feature-support callback with
all optional features disabled. This follows the documented QueryInterface
version negotiation contract and feature-support handshake; runtime effect on
Code 43 remains to be measured.

On the first `.33` fresh-worker start, Dxgk queried the feature interface at
version 2; the miniport returned its supported v1 interface and recorded
`QI8_Status=STATUS_SUCCESS`. StartDevice and COPY0 succeeded, but PnP still
reported Code 43 and the newest DxgKrnl Admin event remained
`STATUS_REVISION_MISMATCH`. The feature-interface rejection was therefore not
the only remaining adapter-start failure. A second narrow boot trace on `.33`
is needed to map the remaining status events after this negotiation change.

## `.33` boot trace: live failure boundary

The corrected boot AutoLogger session captured 270,171 events with zero lost.
The G04 type-47 QAI timestamp was `134391269710896709`; DxgKrnl then logged
StartDevice completion at `134391269710900320` and
`AddAdapterFailed/STATUS_REVISION_MISMATCH` at `134391269710900903`. The
miniport's registry traces report StartDevice success and verified COPY0
readback/semaphore. The measured interval from type 47 to adapter failure is
about 0.42 ms. Type 47 currently returns a size-checked zero `ULONG`; Microsoft
publishes the enum but not its data layout, so this remains an unverified
hypothesis.

The capture also contains several `STATUS_NOT_SUPPORTED` event-494 messages at
`134391269702171616` through `134391269702207144`. Those records use the
`DCStart` opcode and are rundown entries, not events from the live AddAdapter
failure. They should not be treated as the current cause. The first seven
QueryInterface requests are optional I2C, DisplayMux, OPM, and MIPI interfaces;
the miniport returns `STATUS_NOT_SUPPORTED`. The later feature-interface
request succeeds by returning the supported v1 interface. The physical adapter
caps handler returns the WDK's 24-byte WDDM 2.6 layout, including the saved
`DXGKRNL_INTERFACE.DeviceHandle`.

After the findings were recorded, `logman stop` had already stopped the
session, its registry configuration was absent, and the guest-side ETL, CSV,
and summary were deleted. No host devices or other guests were changed.

## `.34` ComputeOnly result and `.35` MCDM transition

Package `.34` was selected by Windows as `oem38.inf`, version 0.1.0.34. Its
first in-place device restart reused stale NVIDIA worker state and timed out at
StartDevice stage 11 (`STATUS_IO_TIMEOUT`). After a graceful shutdown and
recreation of only the authorized target mdev, the fresh G04 worker completed
StartDevice and COPY0. The registry records `DriverCapsComputeOnlyTrace=1`,
`MiscCaps=8`, `StartTrace=0`, and `GpuCopyStatusTrace=0`; PnP still reports
`CM_PROB_FAILED_POST_START` (Code 43). The target disk remains the recorded
G05 overlay, and the manager and other mdevs were untouched.

Reviewing Microsoft's MCDM KMD guidelines exposed a larger ABI mismatch than
just the ComputeOnly bit. MCDM requires the `ComputeAccelerator` class,
QueryAdapterInfo support for types 1, 6, 10, and 11, rejection of type 5, a
larger required callback table, and additional `DXGK_DRIVERCAPS` values. The
same guidance requires render/compute resource management and scheduling; a
ComputeOnly bit alone cannot make this startup-only COPY0 miniport usable.
Package `.35` begins the INF/QAI/capability transition and builds/signs
successfully. It is not installed. The callback table and compute UMD are
still incomplete, and runtime Code 43 is unresolved.

## `.37` clean-worker capture: invalid adapter capability declaration

The `.37` package advertised one source, one always-connected HDMI child, and a
recommended 1080p60 monitor source mode. Its clean-worker start completed
StartDevice and COPY0 with matching readback, but DxgKrnl event 549 reported
`StartAdapter_AddAdapterFailed` / `STATUS_INVALID_PARAMETER`. A temporary
DxgKrnl AutoLogger captured 197,029 events with zero lost over 69 seconds. The
record immediately preceding the failure is event 494: "Driver reports
SupportPerEngineTDR cap but does not fill in all of the required DDIs." The
miniport had set `SupportPerEngineTDR=TRUE` without implementing the required
per-engine reset/query callbacks. DxgKrnl also recorded that it selected the
adapter as display-only because the rendering DDI set is absent. The capture
session was stopped and its AutoLogger registry subtree removed. ETL/CSV were
kept inside the guest at `C:\ProgramData\osvgpu`; no raw trace was copied into
the repository.

Package `.38` clears `SupportPerEngineTDR` pending implementation of that DDI
set. Its clean-worker result is not yet known.

## .38 clean-worker capture: incomplete display DDI table

With SupportPerEngineTDR cleared, .38 no longer hit the per-engine-TDR
capability rejection, but DxgKrnl event 549 still reported
STATUS_REVISION_MISMATCH. The event immediately before adapter-add failure
says "Not all the display relevant DDIs ... are NULL", followed by "Failed to
create ADAPTER_DISPLAY ... STATUS_REVISION_MISMATCH". This is the display-core
counterpart: the miniport registered some display DDIs but omitted other
required members, so DxgKrnl cannot instantiate ADAPTER_DISPLAY. The trace also
labels the adapter display-only because the rendering DDIs are absent.

Package .39 completes the apparent missing display DDI group by registering
palette, pointer, VidPN hardware-capability, and post-display-ownership
callbacks. Those callbacks are minimal and do not provide GPU scanout or
hardware cursor support; the next clean-worker ETW trace must confirm whether
the display-core DDI version check passes.

## `.39` clean-worker capture: explicit display-only DDI contract

The added palette, pointer, VidPN-capability, and post-display-ownership DDIs
changed the failure message but did not resolve adapter initialization. DxgKrnl
reported `Not all the display only relevant DDIs ... are implemented`, then
`Failed to create ADAPTER_DISPLAY ... STATUS_REVISION_MISMATCH`. The current
full-graphics initializer had no rendering DDI set, so DxgKrnl was taking the
display-only path while the miniport still supplied a mixed full-graphics
initialization structure. `.40` now uses `DxgkInitializeDisplayOnlyDriver` with
the matching KMDDOD callback table, including PresentDisplayOnly and system
display callbacks. Present reports failure until a host-visible scanout buffer
exists; this is not accelerated rendering.

## `.40` result: DOD reports the wrong WDDM level

The `.40` clean-worker trace contains 193,290 events and zero lost events. It
shows DxgKrnl selecting the adapter as display-only, then event 494 reports
`Failed to create ADAPTER_DISPLAY` with `STATUS_REVISION_MISMATCH`; event 549
reports `StartAdapter_AddAdapterFailed`. PnP still reports Code 43. The ETW
capture is retained in the guest under `C:\ProgramData\osvgpu`.

Microsoft documents KMDOD as a WDDM 1.2-only interface. `.40` compiled and
advertised the WDDM 2.6 initializer level, and QueryAdapterInfo also returned
WDDM 2.6 caps. `.41` declares `DXGKDDI_INTERFACE_VERSION_WIN8` (WDDM 1.2) and
returns `DXGKDDI_WDDMv1_2` from both capability queries. This is a bounded
compatibility experiment; even a successful DOD start does not implement GPU
rendering and cannot satisfy the final vGPU goal.

## `.41` in-place update result: guest-info RPC timed out

Package `.41` installed and Windows staged it as `oem44.inf` without requiring
a reboot. The PnP device continued to report Code 43. A live DxgKrnl trace
started before the package update recorded `Adapter StartDevice has completed
with status 0xC00000B5` (`STATUS_IO_TIMEOUT`). The KMD's StartDevice stage 11
is `osvgpu_wddm_rpc_guest_info`, so the guest-info RPC timed out before
ADAPTER_DISPLAY creation. The trace also selected the adapter as display-only.

The VM had booted with `.40` before `.41` was installed, and the current KMD
parameter key retained `.40` WDDM capability values. Thus this run does not
establish whether `.41`'s WDDM 1.2 interface fixes the revision mismatch. Next
follow-up: disable only the target PCI device, gracefully shut down on the
verified G05 overlay, stop/start only the approved target mdev, boot, start
DxgKrnl tracing, then re-enable the target device for the next package test.

The clean-worker `.41` trace clarifies the WDDM buffer contract. StartDevice
reached its success trace, then `DXGKQAITYPE_DRIVERCAPS` arrived with an output
size of `0x220` (544 bytes), the WDDM 1.2 layout. The WDDM 2.6-compiled
`sizeof(DXGK_DRIVERCAPS)` is `0x248` (584 bytes), so the callback returned
`STATUS_BUFFER_TOO_SMALL`; DxgKrnl then failed adapter addition and PnP stayed
at Code 43. A separate compile of the WDK header under the Win8 interface
version measured the structure as exactly `0x220`.

Package `.42` now accepts the 544-byte WDDM 1.2 layout, zeroes only the
caller's bounded output size, and only writes WDDM 2.x fields when the full
2.6-sized output is present. Compile-time checks confirm the 2.6 layout puts
the first WDDM 1.3 field at offset `0x21f` and the whole structure at `0x248`.
The first `.42` validation must again enable DxgKrnl tracing before enabling
the device.
## `.42` first start: WDDM 1.2 caps query now passes

`.42` built, signed, and installed as `oem45.inf`. The installer re-enabled
the target device even though it had been disabled through guest boot, so the
first `.42` start occurred before the temporary DxgKrnl session was started.
The registry captured `StartTrace=0`, `DriverCapsWddmVersionTrace=0x1200`, and
`QAI1_Status=0`; this shows StartDevice completed, the v1.2 WDDM version was
reported, and the 544-byte DRIVERCAPS request no longer failed. PnP still
reports Code 43, so adapter display creation remains incomplete.

Next, run a traced PnP restart on only the target PCI device to capture the
remaining DxgKrnl validation message. The guest-info RPC already succeeded on
this worker; if it times out on retry, use another target-only clean-worker
cycle before interpreting the adapter result.
