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
