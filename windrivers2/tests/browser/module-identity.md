# Browser GPU-process module evidence

Run `python3 tools/check_browser_module_identity.py capture.json --ci ci.xml.txt`
from windrivers2. This offline companion to the browser qualification runner
correlates evidence for the UMD, shader compiler, vkd3d-shader, libgcc and
libwinpthread. It does not run or configure a browser. Exit 0 means the report
was produced, including rejections and incomplete observations. Exit 2 means
the input could not be read or interpreted.

Use a single machine and boot per bundle. Collect process start and stop and
positive image-load events with kernel process/image ETW, before launching the
stock browser. Preserve provider/event identifiers, trace bounds and loss
counts. Record the browser executable and role, parent/profile and session so
a renderer, unrelated browser instance or reused PID cannot be substituted.
Brave uses the GPU-process argument or CDP GPU role. Firefox's runner records
the GPU child command line with the expected parent, executable and session.
A surviving process can also yield a timestamped module snapshot. Snapshots
cannot cover exited or inaccessible GPU processes. A trace without usable
start/stop or image events cannot prove that a missing module failed to load.

Use Code Integrity Operational events in the same bounded window, one raw
Event XML per line. On Windows, the source for this format is
`Get-WinEvent` records rendered with `ToXml()`. Keep the original channel
query bounds, outcome and diagnostics. 3033 records an observed rejection.
3089 records join to a unique 3033 owner within the same ActivityID,
computer, proven boot and capture window. Known CI loss blocks this join.
An activity reused by two denials stays ambiguous. Raw CI records and
unjoined signature IDs remain visible. A 3033 for an alternate path stays
in separate evidence even when its basename matches an expected DLL.
An empty export, missing event or valid Authenticode status supplies no
positive runtime observation. Per-process observations and expected file
inventory are separate.

## Normalized JSON fields

- computer, start and end identify the event host and bounded capture.
  boot is the boot time. Optional boot_id is an opaque same-source
  identifier. All times use ISO 8601 with an explicit offset. Explicitly
  inconsistent boot records invalidate the bundle. Historical observations
  with unknown boot remain reviewable at observation strength.
- expected maps each of osvgpu-wddm-umd.dll, osvgpu-shader-compiler.dll,
  libvkd3d-shader-1.dll, libgcc_s_seh-1.dll and libwinpthread-1.dll to its
  full path and independently verified media sha256.
- processes holds key, numeric pid, full executable image, first, last,
  role (gpu or candidate) and basis. A traced lifetime requires a boot, one
  nonempty provider create_time token per PID/birth, and paired start_line
  and stop_line references. Known kernel loss or overlapping traced
  lifetimes invalidate that claim. observations describes polling or log
  spans of weaker strength. Overlapping owners of a PID keep a join
  ambiguous even if their executable paths differ.
- Optional loads holds pid, utc, executable image, module path, source and
  kind (image-load or live-module). If supplied, process_key and create_time
  must match the process. An optional identity object with kind mapped-file,
  sha256 and source describes a hash obtained via a mapping-linked file
  identity. mapped-bytes describes memory bytes and is preserved without
  comparing it to the on-disk image. An unqualified hash remains raw
  evidence.
- Optional disk holds file path, utc, sha256 and signature. The
  expected_disk_inventory reports expected paths independently of process
  evidence. Observed loads have separate per-path disk inventory including
  alternate paths. The legacy module disk view is populated only when the
  process observed the expected path. A disk hash describes file inventory.
- The ETW importer preserves original capture metadata and adds ci_export
  with host, boot, UTC bounds, record count, source and query, known CI loss
  counters (null if unavailable), and a SHA-256 of the decoded XML lines
  joined with LF and no terminal LF. The checker verifies this envelope
  against the supplied CI XML. This binds the file to the recorder's scope
  without proving channel completeness. Untagged standalone CI records
  in a traced lifetime window carry boot-unverified strength. Exit-status
  observations and kernel gaps remain separate outputs.

Use full NT device paths throughout. If a source reports DOS paths, retain
the same-boot drive-to-device mapping from `QueryDosDevice` and normalize
before correlation. Do not match by basename or strip NT volume identity.
Preserve source trace/export files alongside the JSON. This tool rejects
ambiguous PID window joins and reports multiple module paths independently.
