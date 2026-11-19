# G01 application-owned flip statistics on .336

The .342 registry snapshots in the prior G01 run had no explicit
`DxgkDdiPresent` flip rejection for either HWND flip mode. The sequence
advanced and the latest flags were blit. These are global snapshots
without an application present ID. The miniport records the rejection
only after its initial argument checks. The snapshots leave the
app-to-display handoff unresolved. The .342 pixel and blit controls
remain in the earlier evidence bundle.

## DDI review

- Present submits pending render work, makes the allocations resident,
  orders a tracked copy write before the handoff, then calls the runtime
  with the allocation handles, context, and opaque DXGI context. DXGI
  permits a zero destination. The earlier source and callback results
  give no basis for changing the destination or synthesizing flip flags.
  [DXGIDDICB_PRESENT](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/dxgiddi/ns-dxgiddi-dxgiddicb_present)
- RotateResourceIdentities rotates the backing one slot left while
  preserving each runtime handle. That matches the documented direction
  and handle ownership. The traces do not attribute a bad rotation.
  [DXGI base functions](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/dxgiddi/ns-dxgiddi-dxgi_ddi_base_functions)
- ResolveSharedResource submits pending render commands. The documented
  triggers are keyed-mutex release and GDI GetDC, and the runtime requires
  pending writes to be flushed. A legacy unkeyed shared-handle open is
  insufficient evidence of a resolve call. Prior G01 blocking-map legacy
  sharing produced 2,048 exact consumer pixels on each backend. Earlier
  event/nonblocking variants did not establish a failing shared resolve.
  [DXGI 1.1 base functions](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/dxgiddi/ns-dxgiddi-dxgi1_1_ddi_base_functions)
- MakeResident waits for the paging fence when supplied before it marks
  the allocation resident. QueryResourceResidency asks the runtime for
  each allocation's state and prioritizes nonresident over shared
  memory, as documented. Residency is a snapshot, and shared-memory
  residency alone does not establish the cause of a failed present.
  [MakeResident](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dukmdt/ns-d3dukmdt-d3dddi_makeresident)
  · [DXGI base functions](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/dxgiddi/ns-dxgiddi-dxgi_ddi_base_functions)

## Interactive test

The test uses two BGRA8 UNORM HWND flip-sequential presents per process,
on NVIDIA-owned DISPLAY2 in console session 1, with a WARP reference
using the same window placement. It logs the chain's submitted present
ID and polls for a matching frame statistic for up to 2.5 seconds after
each present and DwmFlush. An optional query logs residency for the app's back buffer.
The optional readback control stages and maps that same buffer before
presenting. The launcher caps each process at 35 seconds. The test does
not sample the desktop. Microsoft documents unreliable frame statistics
in some multi-monitor setups. This desktop retained both displays.
[DXGI flip model](https://learn.microsoft.com/en-us/windows/win32/direct3ddxgi/dxgi-flip-model)
· [GetFrameStatistics](https://learn.microsoft.com/en-us/windows/win32/api/dxgi/nf-dxgi-idxgiswapchain-getframestatistics)

```console
osvgpu-d3d11-present-srgb-test.exe hardware bgra8-unorm hwnd unused \\.\DISPLAY2 statistics
osvgpu-d3d11-present-srgb-test.exe warp bgra8-unorm hwnd unused \\.\DISPLAY2 statistics
```

Use `statistics-readback` in place of `statistics` for the staging
control. Append `query-residency` to insert a back-buffer residency
query after each poll. The probe exits 1 if either submitted ID lacks a matching frame
statistic or an API call fails. Inspect the individual HRESULTs and
counts to tell these cases apart.

## Results

The same-binary A/B used staging readback in all four processes. The
only command-line difference inside each backend pair was the
`query-residency` option.

| Backend | Query after frame 1 | Frame 2 Map and Present | Submitted IDs | Frame-stat counts |
| --- | --- | --- | --- | --- |
| NVIDIA .336 | Omitted | Both S_OK | 1, 2 | 0, 0 |
| NVIDIA .336 | S_OK, shared memory | Both DEVICE_REMOVED | 1 | 0 |
| WARP | Omitted | Both S_OK | 1, 2 | 0, 0 |
| WARP | S_OK, shared memory | Both S_OK | 1, 2 | 1, 1 |

On NVIDIA, the reported reason was `DXGI_ERROR_DRIVER_INTERNAL_ERROR`
(`0x887a0020`). The earlier readback run with residency queried showed
the same second-frame failure. The earlier run without staging readback
also failed frame 2 when residency was queried. A scratch build with the query omitted submitted both frames
on each backend. All processes completed within their deadline.
WARP frame statistics varied across runs, so the useful discriminator
is the hardware device error after the residency query. The runs do
not establish why the query changes subsequent behavior or whether
this error shares a cause with the gray frames in prior probes.

No driver change resulted from the review. The next isolation is to
replace the back-buffer residency query with one against a separate,
app-owned default texture on the same device, keeping the polling
and readback fixed. That distinguishes a swap-chain backing issue
from a device-wide query side effect. A query on a fresh chain before
the first Present would also test whether the failure depends on
post-Present rotation or ownership.

Raw runs are in the ignored `build/g01-flip-statistics/` directory.
`run-ab.txt` holds the same-binary comparison, `run-readback.txt` the
earlier readback repeat, and `run-no-residency.txt` the scratch
control. The first attempted launch stopped at the upload hash guard
before running a probe. The upload was corrected and reverified.

G01 finished on the .336 parent with both display devices at Code 0.
The hardware probe loaded the UMD from the verified .336 Driver Store
directory. The loaded SYS hash, package UMD hash, live and inactive
XML, overlay inode, rollback XML hash, display layout, and boot time
matched the baseline. The launcher and staged probe were removed.
