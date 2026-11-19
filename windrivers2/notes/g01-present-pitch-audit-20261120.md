# G01 Present pitch audit

At 316×339 BGRA8, a 1264-byte pitch is a valid tight CPU layout. The
KMD 2D encoder requires a 64-byte pitch multiple on each operand. With equal
300×300 source and destination rectangles, aligned 1280-byte storage emits a
49-dword stream and two distinct allocation patch records. The driver continues
to advertise `PresentationCaps.AlignmentShift = 6`.

| Allocation path | Pitch authority and propagation |
| --- | --- |
| Standard shadow, staging and supported GDI types | WDK 26100 defines `Pitch` as output. The size query leaves it intact. The data query returns 1280 for width 316 and records that same stride in private data. The four supported GDI types are texture, CPU-visible texture, staging and CPU-visible staging. Existing-system-memory, lookup-table and cross-adapter GDI types return `STATUS_NOT_SUPPORTED`. |
| Standard shared primary | The WDK request contains width, height, format, refresh rate and source ID. The driver derives width × 4 in private data, so width 316 produces 1264. The callback accepts source ID zero. The backing starts as driver-owned pages. |
| UMD-created linear color | `CreateResource` rounds its own backing pitch to 256, which is 1280 at width 316. Mandatory primary uses a primary private descriptor and KMD-owned initial pages. Ordinary and optional-primary allocations supply UMD-owned pages. A runtime `SysMemPitch` of 1264 steps the upload input row by row, yielding an independent 1280-byte destination stride. |
| Existing private linear color backing | The accepted UMD private descriptor carries the actual stride and user VA. `CreateAllocation` locks those pages and adopts the stride. A direct private-protocol fixture can supply 1264 or 1280 with valid extent and backing. The regular UMD allocator produces aligned linear color backing. |

`CreateAllocation` normalizes each standard descriptor into the allocation's
resource descriptor and sizes its initial backing from the recorded pitch.
The private descriptor receives the assigned GPU VA. `OpenAllocation` hands
Dxgkrnl the same allocation object and republishes the VA on create opens.
Standard allocations can subsequently bind VidMm aperture section pages.
`osvgpu_wddm_bind_primary_pages` checks the mapped page extent against the
recorded allocation size and updates the backing and GPU VA. That paging
interface supplies MDL and page offsets, with no row pitch. A shared
primary's tight stride therefore cannot be replaced with a padded stride
solely on the basis of who allocated its placeholder pages.

The UMD's `OpenResource` imports the private descriptor and keeps its
stride. The DXGI `Blt` callback locks both allocations and copies rows using
their recorded strides. It handles 1264 and 1280 with the same supported
unscaled, linear 32-bpp copy. DXGI `Present` hands allocation handles to
the runtime and returns the callback's HRESULT directly. In KMD
`DxgkDdiPresent`, the allocation handles resolve to the stored descriptor
and both pitches are checked before DMA capacity checks and 2D setup. An
unaligned source or destination now returns `STATUS_INVALID_PARAMETER`
without consuming DMA or patch space, even when setup would fail or DMA
space is exhausted. The encoder retains its own pitch validation.

The WDK fixture executes the actual standard-data, allocation creation,
allocation open, Present and Patch callback bodies. It simulates kernel
memory, handle lookup and GPU publication. The UMD fixture executes resource
creation/open, DXGI Blt and Present with mock runtime callbacks, checking
individual rows, padding and the exact returned HRESULT. The HRESULT test
injects the runtime result. Windows' NTSTATUS-to-HRESULT mapping, native
routing of a 316×339 shared primary, VidMm rebinding and hardware execution
remain unverified in this offline round. The historical 1264-byte layout
cannot be attributed to a specific current allocation route from these
results. No deployment or startup conclusion follows from the callback
fixtures.
