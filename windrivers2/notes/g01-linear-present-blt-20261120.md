# Linear BGRA8 presentation blit

The DXGI base function table already exposes `pfnBlt`. When the runtime
requests a presentation blit through this DDI, it supplies the destination
rectangle and both resource handles. The supported CPU path is an unscaled,
unrotated copy between linear, single-subresource 32-bit color allocations.
It uses each allocation's actual byte pitch, so 1264-byte and 1280-byte rows
can be used in either operand. The driver checks both layout extents and
rejects identical allocation handles before submitting work or locking.

The UMD submits pending RenderCb work before locking. It copies packed
source rows under a blocking, read-only LockCb and unlocks before
requesting a blocking, write-only destination lock. Distinct handles can
resolve to the same KMD allocation through OpenAllocation. Holding both
locks can contend with the Blt's own source lock, and pointer equality
cannot identify shared pages mapped at different virtual addresses.
Taking a full snapshot also preserves unread pixels when destination
writes overlap later source rows. The temporary allocation is bounded
by the validated source extent and is freed on every exit.

The WDK lock structure returns a mapping valid for the lock lifetime.
Whole-allocation locks use an empty page list, leave IgnoreSync and
DonotWait clear, and use the returned allocation handle for UnlockCb.
Every successful lock gets one unlock attempt, including successful
locks with a null mapping. A source unlock failure stops Blt before the
destination lock. A destination unlock failure can occur after the
write, and its HRESULT is returned. The driver propagates runtime
denials and never substitutes the creator's CPU address or a GPU VA.
Microsoft documents CPU visibility and a shared-lock restriction to
the creator, with a GDI non-managed primary exception. OpenResource
success alone supplies no lock entitlement. The whole-allocation path
retains its existing coarse dirty tracking for lockable backing.
[LockCb](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dumddi/nc-d3dumddi-pfnd3dddi_lockcb)
[Lock flags](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dukmdt/ns-d3dukmdt-_d3dddicb_lockflags)
[UnlockCb](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dumddi/nc-d3dumddi-pfnd3dddi_unlockcb)

DXGI `pfnPresent` carries the runtime's opaque presentation context and lacks
the copy rectangle. Its PresentCb delegation remains necessary for runtime
presentation and composition. A DXGI presentation Blt is a distinct runtime
request and does not establish that the runtime will select it for an
otherwise incompatible KMD Present. The KMD 64-byte presentation declaration
and packet checks still apply. Independently tracked 925d94b makes rejection
of a KMD operand with pitch 1264 deterministic before 2D initialization.

The offline UMD suite calls the actual OpenResource and DXGI Blt bodies
with `Flags.Present`. It checks the four independent pitch pairs, then
opens two distinct handles from identical primary metadata. The lock
fixture maps one section through two CPU addresses and models exclusive
ownership by backing. Its bounded contention error exposes the nested
lock in integrated baseline e5a21e3. Synthetic overlapping layouts
with different pitches and an RGBA/BGRA conversion stress snapshot
semantics independently of native descriptor routing. The suite checks
complete backing bytes, render-before-lock ordering, invalid extents,
lock denials, null mappings and unlock error propagation.

Wine executes the UMD code with mock runtime callbacks. The experiment
leaves native DXGI routing, VidMm alias-lock behavior, shared-lock
eligibility for these surfaces and visible Windows output unverified.
No guest, security setting or host reset prototype was changed.
