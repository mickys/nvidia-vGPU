# A private resource with the section-backed description is accepted (2026-11-29)

Card #36, follow-up to #32.

## It cannot be refused at creation

`DxgkDdiCreateAllocation` is not told whether a resource will be shared. In the
WDK 10.0.26100 `d3dkmddi.h`:

- `DXGK_CREATEALLOCATIONFLAGS` is `Resource` and 31 reserved bits;
- `DXGKARG_CREATEALLOCATION` has the private data, the allocation array,
  `hResource` and those flags;
- no input of `DXGK_ALLOCATIONINFO` says anything about sharing. Besides the
  private data it takes page sizes; its flag words are marked as outputs, and
  `CreateInVpr`, marked `In`, is about protected video memory;
- `DXGK_OPENALLOCATIONFLAGS` has `Create` and `ReadOnly`. It tells the creating
  open from a later one only after the backing has been chosen.

This is a statement about that header, not about every possible later interface.

## Why accepting it is safe

The miniport must not trust the user-mode driver here anyway: any process can
send any private data. And a process can obtain exactly this backing in a
legitimate way, by creating the same resource as shared. Refusing the private
case would take no capability away. The properties that matter hold for both:

- Creation reaches no memory of the caller. The pages are the driver's own, fresh
  and cleared (`check_backing`, from #32).
- When VidMm pages the allocation in, the miniport locks VidMm's pages itself
  before the host gets them, and releases the placeholder only after the host has
  freed it.
- On page-out it releases the pages only after the host has freed them. If the
  host refuses, or its answer to a registration is unknown, the pages stay
  locked. `check_paging` runs the real map, unmap, bind and release functions
  against a mock host and checks after every release that the GPU can reach no
  page the driver no longer holds. It replaces a check that only matched source
  text. Five mutations of that code each make it fail. It does not run
  `DestroyAllocation`.

## Native run

Slot c04, base b0003. Scratch trial **2026.11.29.5441**: `main` at `d253b02b` plus
two changes that are not in the tree. With an environment variable set, the
user-mode driver gave a process's private RGBA8 colour targets the linear layout
and the section-backed description; the miniport counted section-backed binds and
unbinds.

`test_d3d11_dynamic_buffers --frames 2 --draws 256`:

| | binds | pages bound | unbinds |
|---|---|---|---|
| one control run, variable not set | +0 | +0 | +0 |
| three runs, variable set | +6 | +12480 | +6 |

12480 pages is three times the test's two render targets, 256x256 (64 pages) and
2048x2048 (4096 pages). No bind or unbind failed. Every pixel was correct, with
the same frame hashes as the control. The shared-surface test (`legacy`) passed.
The adapter stayed at Code 0 with no display-driver event, bugcheck or DWM fault,
and the host logged no Xid.

The staging texture did not take this path. A first trial (5440), whose switch
left the colour targets tiled, bound nothing private and is not evidence. Eviction
under memory pressure was not forced.
