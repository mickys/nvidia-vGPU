# Pre-launch browser process and image trace

This capture is independent of the Firefox visible-canvas runner. Build the
loss/count reader with the Windows SDK (link Advapi32.lib) or MinGW:

```bash
x86_64-w64-mingw32-gcc -std=c11 -Wall -Wextra -Werror -municode \
  tools/browser-etl-loss.c -ladvapi32 -ltdh -o /path/to/browser-etl-loss.exe
```

The optional `--records trace.etl` mode emits one JSON line per Kernel-Process
process or image event (IDs 1, 2, 5, 6), followed by a typed loss summary.
The tool exits nonzero on write failure or when the trace contains more than
100,000 selected records. Discard partial output from a failed invocation.
For TDH evidence, pass `-NativePayload` to `capture-browser-etw.ps1`. It retains
`native-payload.jsonl` from the same finalized ETL and records its SHA-256 in
`capture.json`. Pass that file to ingestion with `--native-records`,
`--native-sha256` (the manifest digest), and `--native-payload`. A missing or
failed replay leaves the optional evidence inconclusive.
Each line reports the provider GUID, descriptor ID/version/opcode, converted
FILETIME event timestamp, event-header PID/TID, raw payload length, and an
FNV-1a 64-bit digest of the exact user payload bytes. The header PID may differ
from the process PID in the payload. This is independent of the retained XML,
but it does not decode the payload, verify TDH layouts, establish process
lifetimes, or prove CI continuity. Default invocation preserves the original
summary JSON shape.

In an authorized interactive Windows run, start the collector from a separate
elevated PowerShell terminal. It uses the existing logman private-session
pattern with the Kernel-Process process and image keywords (0x10 and 0x40).

```powershell
.\tools\capture-browser-etw.ps1 -OutputDirectory $newOutput -LossReader $lossReader
```

After the start prompt, launch stock Brave or Firefox from the ordinary
user session with its sandbox and application-control policy enabled.
Use a fresh browser instance, record its root PID and console session,
run the workload and close the browser before ending capture. The elevated
collector never starts the browser. Keep the exact NT device path to its
executable, or resolve a DOS path using the same-boot drive mapping.
A launcher PID that does not parent the observed browser children is
insufficient as the root. No second browser should reuse that instance.

The output includes the original ETL, logman status, unmodified per-event
Windows XML, and CI Operational XML bounded by the recorded UTC interval.
The capture metadata records the query, boot time, header loss and buffer
counts, record totals and whether the file approached its size cap. A CI
query returning no matches is an empty observation. Channel failure aborts
capture. Keep the entire directory when the collector reports an error.

Create an expected-module JSON object as described in
[module identity](module-identity.md). Then run from windrivers2:

```bash
python3 tools/ingest-browser-etw.py "$capture" "$expected" \
  --root-pid "$root" --session "$session" --image "$nt_browser_path" > "$bundle"
python3 tools/check_browser_module_identity.py "$bundle" --ci "$capture/ci.xml.txt"
```

The importer uses EventData ProcessID on process and image events. It pairs
start/stop with the provider's CreateTime field before applying the precise
event timestamps to ImageLoad and ImageUnload. It requires a unique root start and joins same-image, same-session direct
children to that root. A missing root stop is reported as unknown. Only
processes with paired start/stop records are eligible for a module lifetime
join. Messages lacking a unique process window remain incomplete. Load/unload paths and original line references are
retained. A nonzero loss count, export count mismatch or possible cap
truncation prevents an ingest result.

A child is marked GPU only if the provider's ProcessStart includes the browser
GPU command line. Older provider templates omit CommandLine. They still
identify the root and each candidate child by lifetime, but need independently
timed role evidence before calling a particular child the GPU process.
The importer does not infer GPU role from a DLL name, CI rejection or browser
basename. Collect per-file hashes/signatures separately as described in
[module identity](module-identity.md). Image mapping alone describes runtime
path attribution, and a CI query with no records does not establish acceptance.

The checker carries a separate `process_exits` list for the selected root
and confirmed GPU children. A stop is paired by payload PID and
`CreateTime`. Its original `ExitCode`, `ExitTime`, event version, UTC stamp
and source line are preserved where supplied. The numeric code is unsigned
32-bit. A missing stop or missing/invalid code yields `status: unknown` and
`code: null`. An observed value of zero is explicit, and a nonzero exit is
separate from capture success. Unmatched and partial records appear in
`unattributed_kernel_records`. Closing the browser remains the operator's
choice. A still-open browser can have an unknown exit.

The normalized bundle carries the original kernel loss/export metadata and
a digest-bound CI export envelope. Pass that same CI XML to the checker.
Kernel image observations include their paired process key and CreateTime.
Known export loss and mixed boot evidence cannot promote a traced lifetime.
Disk inventory, mapped-file identity, CI and exit status remain separate.
