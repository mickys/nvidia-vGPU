# G03 round 36 program storage contract

Base ce16571. Round 35 verified that the miniport rejects the qualification
VS, GS and PS blobs before acquiring backing. RESOURCE buffers pin writable
UMD pages. PRIMARY and STANDARD own their initial pages but can rebind to
VidMm pages. The backend's existing 0x8110 mapping grants GPU read/write
access. The qualification callback proves that a mock can copy bytes and
retire a handle. It supplies no production upload, protection or scheduler
lifetime. The round 35 evidence manifest was checked locally.

## Ownership and upload finalization

Use one device-private allocation per stage, scoped to the creating WDDM
device and its adapter. Keep linking in the UMD. Add a shared, versioned
PROGRAM private-data format with a unique tag, fixed-width fields for version,
header size, stage, GPR count and image length, then the packed SPH and
instructions. Start with the existing one-page image limit and the VS, GS and
PS stages. The round 35 blob uses the PRIMARY tag and is ineligible for this
ABI. Carry no pointer, physical page number, GPU address or caller-selected
segment. Take the WDK page alignment and size from the allocation policy.

The UMD passes the packet in the allocation's private data through
`pfnAllocateCb`, with null runtime resource, null system-memory pointer and
one allocation. `DxgkDdiCreateAllocation` validates envelope bounds and
exact length before any variable-size access, copies the image into
KMD-owned zero-padded storage, then validates the owned copy. Check stage,
GPR bounds, reserved fields and SPH/instruction framing with the existing
shader image rules. Publish the allocation handle only after the whole copy
and structural validation succeed. A successful callback with a usable handle
ends the upload and lets the UMD discard the packet. A shader replacement
creates a fresh allocation. Leave PROGRAM out of generic CPU lock, sharing,
resource copy, and escape write paths. Allocation failure before handle
publication unwinds locally. Any uncertain release after publication keeps
the allocation record reachable for cleanup.

Use distinct lifecycle facts:

| Fact | Required evidence |
| --- | --- |
| Image finalized | KMD owns the validated immutable copy and WDDM returned an allocation handle. |
| Executable backing ready | The current residency generation contains those bytes, initialization is complete and visible to instruction fetch, and the mapping has read-only access with no writable aliases. Future trusted native-program and cross-stage linkage validation must also pass before use. |
| Retiring | New references are barred. Existing queued work, paging and backend references drain before physical cleanup. |

The existing helper couples allocation to MakeResidentCb. Split these steps
for PROGRAM. Residency requests and allocation callback success cannot serve
as evidence of upload completion to the GPU. The executable placement, if
added later, must use the advertised segment and documented VidMm paging
contract. Keep the KMD image as the authoritative source across eviction and
reset. On mapping replacement, invalidate executable readiness and prove
initialization of the new backing before reuse. MAP_APERTURE_SEGMENT conveys
an MDL and offsets for mapping. Any initialization of the corresponding
pages must be justified separately by the selected WDDM backing and paging
contract. Ordinary primary rebinding and proprietary scratch copies supply
no such contract.

## Retirement

Destroying a UMD shader drops its logical reference. Use EvictCb for
residency cleanup if the allocation was made resident and DeallocateCb with a
handle list and null runtime resource for the allocation lifetime. Keep
failed deallocations on a device-owned cleanup list. Do not free objects that
still own backend registrations when an operation fails or its completion
is uncertain.

Use DxgkDdiDestroyAllocation as the WDDM release point. Before freeing any
executable pages, prove that the last referencing submission and paging work
completed or that reset quiesced them. Track references by allocation and
mapping generation. A future submission path needs documented scheduler
allocation references and completion covering the last use, including any
backend work outside VidMm visibility. Eviction can tear down a placement
while retaining the immutable image. On destruction after quiescence, unmap
the backend GPU VA, unregister memory, then release page references and
storage. Reuse the existing backend cleanup ordering and preserve incomplete
cleanup state on failure. With submission disabled and no backend mapping
in the first milestone, there are no GPU references to drain.

## First milestone and production dependencies

Implement an internal storage-only path across the real UMD/KMD allocation
marshalling and the KMD create and destroy logic, exercised offline with
callback stubs. Use driver-owned CPU backing and keep it out of GPU mapping,
residency and command construction. The milestone does not require exposing
an incomplete segment policy to Windows. Extend the round 35 format
fixture through the allocation and cleanup boundary and reuse the lifecycle
failure stubs. Use a WDK compile check for the DDI boundary when implementing
the milestone.

- Pack linked VS, GS and PS images. Capture and verify the AllocateCb
  arguments, copy bytes through the production parser, then overwrite the
  caller's packet and check that the KMD images and zero padding survive.
- Reject the old qualification packet, malformed headers, oversized or
  truncated payloads, bad stage and GPR metadata, invalid framing and
  cross-device handle use. Keep prior surface and buffer ownership tests.
- Inject allocation and validation failures before publication, a failed
  handle-list deallocation followed by retry, and partial creation of a
  three-stage set. Verify exactly-once release of each acquired object and
  eventual cleanup of already-created stages.
- Assert zero residency, backend map, RenderCb and submission calls for
  PROGRAM, including draws with a GS bound. Keep both the public geometry
  gate and the existing qualification draw path outside the new storage
  path.

Production still requires a WDK-backed proof of private-data marshalling
and compatible segment placement, an initialization and cache visibility
path for each VidMm residency generation, backend and wire support for
read-only instruction mappings without writable aliases, trusted native
instruction and linkage validation, and documented scheduling, paging and
reset retirement. Verify the backend reference lifetime before connecting
a linked-geometry Render path. This round delivers the design only.

WDDM interface references for implementation review

- Runtime allocation and handle-list release. [pfnAllocateCb](https://learn.microsoft.com/windows-hardware/drivers/ddi/d3dumddi/nc-d3dumddi-pfnd3dddi_allocatecb) and [pfnDeallocateCb](https://learn.microsoft.com/windows-hardware/drivers/ddi/d3dumddi/nc-d3dumddi-pfnd3dddi_deallocatecb)
- Miniport allocation creation and release. [DxgkDdiCreateAllocation](https://learn.microsoft.com/windows-hardware/drivers/ddi/dxgkddi/nc-dxgkddi-dxgkddi_createallocation) and [DxgkDdiDestroyAllocation](https://learn.microsoft.com/windows-hardware/drivers/ddi/dxgkddi/nc-dxgkddi-dxgkddi_destroyallocation)
- Placement operations and their arguments. [DxgkDdiBuildPagingBuffer](https://learn.microsoft.com/windows-hardware/drivers/ddi/dxgkddi/nc-dxgkddi-dxgkddi_buildpagingbuffer) and [DXGKARG_BUILDPAGINGBUFFER](https://learn.microsoft.com/windows-hardware/drivers/ddi/dxgkddi/ns-dxgkddi-_dxgkarg_buildpagingbuffer)
