# Linear BGRA8 presentation blit

The DXGI base function table already exposes `pfnBlt`. When the runtime
requests a presentation blit through this DDI, it supplies the destination
rectangle and both resource handles. The supported CPU path is an unscaled,
unrotated copy between linear, single-subresource 32-bit color allocations.
It uses each allocation's actual byte pitch, so 1264-byte and 1280-byte rows
can be used in either operand. The driver checks both layout extents and
rejects identical allocation handles before submitting work or locking.

The UMD submits any pending RenderCb before it locks either allocation.
Blocking LockCb calls let the runtime order the source read and destination
write against GPU use of those allocations. The copy uses only the mappings
returned by those locks and releases every successful lock, including a
successful lock with a null mapping. A destination lock failure releases the
source lock and returns the original error. The path never uses the creator's
CPU address, a GPU address, or a guessed CPU mapping.

DXGI `pfnPresent` carries the runtime's opaque presentation context and lacks
the copy rectangle. Its PresentCb delegation remains necessary for runtime
presentation and composition. A DXGI presentation Blt is a distinct runtime
request and does not establish that the runtime will select it for an
otherwise incompatible KMD Present. The KMD 64-byte presentation declaration
and packet checks still apply. Independently tracked 925d94b makes rejection
of a KMD operand with pitch 1264 deterministic before 2D initialization.

The offline UMD fixture opens independent resources through OpenResource,
calls the actual DXGI Blt body with `Flags.Present`, and tests all four pitch
pairs. It checks distinct per-row pixels, destination rectangle bounds, row
padding and tail storage, render submission before blocking locks, lock
cleanup and undersized layout rejection. Windows callback selection, real
VidMm lock behavior and visible presentation require native qualification.
No driver or host reset prototype was staged or deployed for this experiment.
