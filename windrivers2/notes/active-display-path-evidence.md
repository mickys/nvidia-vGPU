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

Build the companion with `make desktop-adapter-identity`. Run
`osvgpu-desktop-adapter-identity.exe` in the same interactive Windows
session and boot as the CCD collector and the stock browser. Keep the
UTC boot time, capture timestamps, raw logs and exit codes. Capture both
collectors before and after the browser run. The companion reads GDI
display-device names, state flags and IDs, then records the unfiltered
`IDXGIFactory1::EnumAdapters1` ordinals, PCI fields, LUIDs, adapter flags
and each output's GDI name and desktop attachment. Exit 0 requires a
current factory and exactly one attached GDI primary with one matching
attached DXGI output. The companion's completion status covers only
this observation. GDI, CCD, DXGI and Firefox sample separately.

Join the GDI primary row to the active CCD source by GDI name. Use the
CCD source adapter LUID and the same GDI name to match the attached DXGI
output and its parent ordinal. Retain the CCD target tuple and monitor
path to identify the physical or virtual sink. Resolve the CCD source
adapter interface path to its PnP instance and compare the PCI vendor,
device and subsystem with DXGI and Firefox's sole active GPU row. These
PCI fields are a browser join for the two distinct G01 devices. Ambiguous
duplicates require more browser identity evidence. A DXGI software
adapter or BasicDisplay alias can expose a different identity from the
PnP adapter. Report that discrepancy explicitly and keep the raw rows.
Use GPU-process PID and engine LUID evidence for WebGL execution.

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
