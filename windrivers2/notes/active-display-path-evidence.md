# Active display path evidence

Build the standalone Windows collector with `make active-display-paths`
from `windrivers2`. The executable is
`build/osvgpu-active-display-paths.exe`. It uses only CCD read APIs.
The existing display-modes probe remains available for GDI enumeration.

Each `path[n]` starts with the source and target IDs, adapter LUIDs (high:low),
and flags from one successful `QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS)`
call. The collector uses each endpoint's own LUID and ID for the source GDI
name and target monitor path lookups. Adapter interface paths and source mode
and desktop coordinates support a same-boot comparison with GDI and PnP
inventory. Each lookup prints its Windows return status. A failed lookup
prints empty name fields, and a successful lookup with an empty required
name or path yields incomplete evidence.

A query that returns `ERROR_INSUFFICIENT_BUFFER` triggers fresh sizing, for
up to five attempts per phase. After the lookups, the collector queries again
and checks path count and order, endpoint identity and status, path flags,
target availability and output technology, and source mode geometry and
pixel format. Differing captures yield `evidence=topology_changed`. The
first capture and its lookup results remain in the log for diagnosis.
The recheck can only detect differences visible at the two capture points.
CCD name lookups are separate calls with no atomic snapshot guarantee.

Exit 0 and `evidence=complete` require a confirmed, nonempty capture with
usable source modes, both endpoint names or paths, and both adapter paths
for every row. An empty or partial capture, a detected change, or a failed
capture or confirmation exits 1. A forced target on which Windows returns
an empty monitor path is reported as incomplete.

Run `make test-active-display-paths WINDOWS_TEST_RUNNER=/path/to/wine64` for
offline API fixtures. The fixture compiles the collector against the Windows
headers and replaces its three CCD API calls with scripted responses.

## Remaining native validation

1. On the authorized Windows interactive console, from the boot being
   qualified, run `osvgpu-active-display-paths.exe > active-paths.log 2>&1`
   and retain the exit code and full output. Record the boot identity and
   capture time alongside the raw log. A capture from a different boot
   cannot supply the LUID join.
2. Verify the expected active VGA and OSVGPU path rows using both endpoint
   tuples, path flags, target availability and monitor device paths. Resolve
   the adapter interface paths to the same-boot PnP adapter instances
   (expected VGA `1234:1111` and OSVGPU `10DE:26B1`). Verify the source GDI
   name, desktop mode and position against same-session GDI enumeration,
   including its primary flag. Preserve any failed or unstable capture and
   repeat after the topology settles.
3. For target-visible output, observe a known changing frame specifically on
   the identified OSVGPU target and retain target-specific pixel or sink
   evidence. A successful CCD capture establishes active routing and
   identity. Frame delivery still needs its own observation.

Native Windows CCD behavior and frame delivery remain unverified by the
offline fixtures.

## Desktop primary and DXGI identity

Build the joined collector with `make desktop-adapter-identity`. From the
interactive Windows session being qualified, run:

```powershell
.\osvgpu-desktop-adapter-identity.exe > desktop-identity.log 2>&1
$LASTEXITCODE
```

The collector brackets the GDI, DXGI and interface lookups with active CCD
snapshots and repeats the identity observations. It records the session,
UTC capture boundaries and the Windows WMI `Win32_OperatingSystem` machine
name and `LastBootUpTime`. A missing boot marker makes the result incomplete.
It uses SetupAPI to open each exact CCD source adapter interface and obtain
the instance ID of its associated devnode.

Exit 0 and the final `evidence=complete` require stable observations, one
attached GDI primary, one attached DXGI output with that name, and one active
CCD path with that source name and the same adapter LUID as the DXGI output.
The `primary_path` index identifies the source LUID/ID, exact PnP instance
and target tuple in the first capture. The output retains every active path
and unfiltered DXGI ordinal. A repeated target tuple, contradictory source
identity, distinct sources claiming one GDI name, or multiple sinks on the
primary source prevents a complete source-and-sink join. A nonprimary clone
can retain multiple distinct target tuples for one source.

The CCD comparisons include endpoint identity, status, path flags, source
geometry and target timing where available. The brackets detect differences
visible at the sample points. Changes that revert between samples can escape
detection because CCD, GDI, DXGI, SetupAPI and WMI have separate APIs.

Run the joined collector before and after the stock browser run. Retain both
logs, exit codes and browser evidence. Compare the source PnP instance's PCI
vendor, device and subsystem with DXGI and Firefox's sole active GPU row.
Duplicate PCI descriptors require more browser identity evidence. If a
BasicDisplay or software adapter exposes a different LUID, the collector
reports a mismatch and preserves both rows. Use GPU-process PID and engine
LUID evidence for adapter activity during the WebGL interval.

Run `make test-desktop-adapter-identity WINDOWS_TEST_RUNNER=/path/to/wine64`
for the offline join fixture. The fixture exercises the identity decisions
with synthetic rows. Windows WMI availability, active CCD interface
resolution, and the DXGI match still need native console validation.

For a future authorized G01 qualification, Windows Display Settings
should show an extended desktop with the OSVGPU-connected display as
the main display and VGA remaining attached as secondary. Verify that
the OSVGPU source owns the GDI primary and the attached DXGI primary
output on the genuine `10de:26b1` adapter, at ordinal 0 in ordinary DXGI
enumeration. Verify stock Firefox independently marks that same PCI
identity active at launch. Preserve sandbox, application control and
hardware IDs. Follow the stock browser hardware ANGLE and WebGL 2
decisions, then retain OSVGPU GPU-process attribution, exact readbacks
and visible canvas for both WebGL versions.

## Firefox GPU Engine activity

The retained G01 .336 default and software-control WebGL 1 contexts both
reported Microsoft Basic Render Driver and returned 12 of 12 exact RGBA8
values. The archived GPU Engine CSVs show positive 3D utilization for the
Firefox GPU children (default PID 2536, 22 rows, and software-control PID
8372, 21 rows), all on LUID `00000000:000070e6`. The same-boot DXGI inventory
identifies OSVGPU as `00000000:000071d9` and identifies another Microsoft
Basic Render Driver row at `00000000:0000702d`, so PCI IDs and descriptions
alone cannot join these rows. Other PIDs have OSVGPU samples. Firefox's
default support report marks VGA active, and both WebGL 2 runs stop at
`AllowWebgl2:false` before adapter selection or pixel readback.

The legacy sampler discarded zero and invalid samples, recorded local time,
and captured one process inventory without creation times. The retained
page result also lacks UTC bounds for the draw/readback interval. These
records support the software conclusion alongside the public renderer and
pixel results. A strict process-lifetime and interval join requires a new
capture. The steps below are for a future authorized run.

Use the existing browser runner and workload, the joined desktop collector,
and Windows PowerShell's supported [Get-Counter][counter] and
[Win32_Process][process] interfaces. Use the same interactive session and
boot for both desktop captures, and save the exact Firefox executable and
disposable profile paths. Record which PID belongs to the workload tab
using Firefox's about:processes and record the GPU child PID separately.
When the tab moves to a different process or a relevant process restarts,
treat it as a new run. The Windows data identifies an engine owner.
Firefox supplies the tab association, and the page supplies the renderer
and pixels.

1. Run the desktop collector before the run and retain its exit code and
   log. After Firefox starts, identify the participating processes and
   take the first process snapshot before sampling. Repeat the snapshot
   immediately after sampling, while the workload tab is still open.
   Run the desktop collector again after the second process snapshot.
   Both desktop captures must exit 0.
2. Replace the existing engine job's filter and export with the export
   below. Keep all statuses and values. Start sampling before the measured
   frames and retain the first sample as a baseline. Capture explicit ISO
   UTC bounds in the page just before measured WebGL work and just after
   the last measured readback (for example, using
   `new Date().toISOString()`). Include them in the page result and
   retain the renderer and exact readback output. Browser launch and
   screenshot times do not establish the frame interval.

```powershell
function Save-FirefoxProcesses($Path, [switch]$After) {
    $queryStart = [DateTime]::UtcNow
    $processes = @(Get-CimInstance Win32_Process -Filter "Name='firefox.exe'" -ErrorAction Stop)
    $observed = [DateTime]::UtcNow
    if ($After) { $observed = $queryStart }
    $processes | Select-Object ProcessId,ParentProcessId,SessionId,CommandLine,ExecutablePath,
        @{Name='CreationUtc'; Expression={$_.CreationDate.ToUniversalTime().ToString('o')}},
        @{Name='ObservedUtc'; Expression={$observed.ToString('o')}} |
        Export-Csv $Path -NoTypeInformation -Encoding UTF8
}
# Before the engine job, with the test Firefox processes present
Save-FirefoxProcesses process-before.csv

# In the existing engine job (English Windows counter names)
Get-Counter '\GPU Engine(*)\Utilization Percentage' -SampleInterval 1 -MaxSamples 34 -ErrorAction Stop |
    ForEach-Object { $_.CounterSamples } |
    Select-Object InstanceName,Status,
        @{Name='TimestampUtc'; Expression={$_.Timestamp.ToUniversalTime().ToString('o')}},
        @{Name='CookedValue'; Expression={$_.CookedValue.ToString('R', [cultureinfo]::InvariantCulture)}} |
    Export-Csv engines.csv -NoTypeInformation -Encoding UTF8

# After the job completes and before Firefox closes
Save-FirefoxProcesses process-after.csv -After
```

Run the offline join once per identified process using the saved UTC
workload bounds, exact paths and PIDs:

```text
python3 tools/check_firefox_gpu_activity.py --desktop-before before.log --desktop-after after.log --process-before process-before.csv --process-after process-after.csv --engines engines.csv --start START_UTC --end END_UTC --root ROOT_PID --worker WORKER_PID --role gpu --executable FIREFOX_EXE --profile PROFILE_PATH
```

Use `--role tab` for the verified content PID. The parser requires stable
boot, session, active paths, DXGI inventory and process creation identity.
It reports every adapter with valid positive samples whose two sample
endpoints fall within the measured interval, with at most two seconds
between endpoints for the one-second cadence. Missing or ambiguous
evidence yields an incomplete result or no positive observation. Snapshot
comparisons can miss changes that reverse between captures. Counter
intervals can contain unrelated work from the same process, such as
compositing. A positive row establishes process activity on an adapter.
Read the page renderer for WebGL selection, compare the public pixel
readback for rendering correctness, and check the target-specific capture
for visible delivery. Absent utilization can also reflect sampling limits
or a software path with no reported engine activity.

[counter]: https://learn.microsoft.com/powershell/module/microsoft.powershell.diagnostics/get-counter
[process]: https://learn.microsoft.com/windows/win32/cimwin32prov/win32-process
