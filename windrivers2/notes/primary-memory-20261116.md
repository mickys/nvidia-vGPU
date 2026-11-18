# WDDM backing and primary-memory audit

`.225` runs 64 scheduled clears and verifies the client backing pixels, but
its UMD trace exposes a backing integration failure. For the last red and
green frames, `MapSourceFirstPixel` (LockCb pData) is zero while
`MapClientSourceFirstPixel` (the driver-owned client pointer) has the expected
GPU-written color. The UMD copies/maps the client pointer rather than the
runtime's locked mapping. The GPU work and fences are real; this does not
prove correct VidMm backing integration. Evidence is local in
`notes/evidence/wddm-20261116/g04-225/g04-225-memory-audit.txt`.

CreateResource supplies pSystemMem, but CreateAllocation does not set
ExistingSysMem. Microsoft documents that this output flag tells VidMm to use
that existing user range as backing. It also prohibits Cached and
ExistingSysMem on a primary surface:
https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dkmddi/ns-d3dkmddi-_dxgk_allocationinfoflags_wddm2_0

Candidate `.226` sets ExistingSysMem/Cached for the UMD-owned client pages,
omits those flags for standard primary allocations, and changes staging
copies and Map to use the actual pointers returned by LockCb. This makes the
real pixel test cover the runtime mapping. `.226` validation passes all 32 frames / 64 clears through the runtime
mapping. Source-lock and client pixels now agree for red and green, the
staging lock updates correctly, and flags are 21 (CpuVisible|Cached|
ExistingSysMem). Completed fence 64, queue high-water 2, drained depth 0,
64 completions, no timeouts. Both display devices remain healthy.

The display-memory model also needs repair. QUERYSEGMENT4 advertises:

- A CPU-visible aperture translated at 0xFFFFFFFE00000000, a synthetic value
  with no CPU resource mapping implementation.
- CPU-visible local memory translated at physical zero.
- Shared primary allocations placed in the aperture, without
  MemoryManagementCaps.SectionBackedPrimary.

The MapAperture paging operation records VidMm PFNs in aperture_pfns, but
nothing reads that table to bind primary host/GPU backing. Standard primaries
currently get separate KMD-owned pages. A section-backed implementation must
bind the actual VidMm pages and manage their lifetime before claiming support;
just setting the capability would leave backing inconsistent.

Microsoft specifically recommends section-backed primaries for shared
primaries in aperture segments without alternate VA:
https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dkmddi/ns-d3dkmddi-_dxgk_segmentflags

These are demonstrated source/model gaps, not a proven unique explanation
for the current activation failure. GDI enumerates 800x600x32@60 for DISPLAY2
but CDS_TEST returns DISP_CHANGE_FAILED. Win32k ChangeDisplayMode events span
about 1 ms and provide no result payload. Both decoded mode traces have
schema warnings and cannot rule out an unparsed error. The VBlank wait
returns STATUS_GRAPHICS_PRESENT_OCCLUDED before clock delivery is established.

Candidate `.227` implements full-allocation primary binding at aperture map.
It retains VidMm pages with its own kernel MDL locks before replacing GPU
backing; old placeholder pages are released only after backend free succeeds.
Unchanged PFNs reuse the binding, and primary unmap frees backend objects
before dropping retained locks. SectionBackedPrimary is advertised with that
path, CPU-visible segment claims are removed, and the aperture grows to
64 MiB. Map/unmap currently requires the full allocation; partial paging and
GPU dummy-page remapping are not implemented. Validation is pending.

`.227` installs and passes the 64-clear runtime-mapping regression. Its
activation remains inactive, with no primary bind call. The snapshot exposes
a concrete earlier failure: OpenAllocation gets the standard primary's
40-byte private metadata with Create TRUE and a successful handle lookup,
then returns STATUS_INVALID_PARAMETER because the code requires the UMD
resource descriptor's 56 bytes. Eight primary allocations are created/opened/
destroyed in the observed attempt. Candidate `.228` checks the appropriate
metadata size and updates the appropriate GPUVA field for each allocation
kind. Runtime validation is pending. `.227` also establishes VSync callback
delivery: 3809 reports, status 0, callback-ran 1.

`.228` validates the full primary paging path: OpenAllocation status 0,
PrimaryBind 469 pages / MDL 1921024 bytes / offset 0 / status 0, and unbind
status 0. Its activation observer timed out at 120 seconds; the same child
later completed with OSVGPU still inactive. Late trace coverage is incomplete.
The post-binding 64-clear runtime-mapping regression passes. Candidate `.229`
corrects DescribeAllocation's single-sample quality index to zero (the sample
DDI maps NumQualityLevels to the actual DXGI sample Quality, not a count) and
records format/sample data. Validation is pending.
https://raw.githubusercontent.com/microsoft/graphics-driver-samples/master/render-only-sample/roskmd/RosKmdAdapter.cpp

`.229` validates single-sample query count 1 / unsupported 2x count 0 and all
64 GPU clears through runtime mappings. DescribeAllocation records primary
format 21, dimensions 800x600, sample count 1 / quality 0. Requested primary
format is also 21. Primary bind/unbind continue to succeed, but activation
apply now reports Win32 error 31 and remains inactive. The original child
completed after the observer deadline; the retained task was deleted after
terminal-state verification. Traces do not cover the entire late child.
The next investigation needs first-failure DDI evidence and functional VidPN
commit inspection. The current CommitVidPn rejects the documented ID_ALL
case; that is a contract gap, not yet identified as this observed failure.
https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dkmddi/ns-d3dkmddi-_dxgkarg_commitvidpn
