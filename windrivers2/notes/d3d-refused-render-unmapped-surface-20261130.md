# Draws the miniport refused with E_INVALIDARG (goal 5, card #69), 2026-11-30

## Cause

The render target was a **shared (section-backed) surface that VidMm had taken out of the aperture**. Such a surface
has pages, and a GPU address, only while it is mapped. The miniport resolves addresses while it builds the command in
`DxgkDdiRender`, so an allocation without backing makes it return `STATUS_INVALID_PARAMETER` (the check
`!allocation->backing_mdl`), before any draw validation. The user-mode driver then removed the device.

Measured with scratch code in the miniport (not in the tree) on `947b6a92`, which showed the failure for card #6,
with the vGPU and the emulated VGA enabled and card #6's scripted desktop use. Five refused commands, from five
processes: in each, allocation 0, the render target, was section-backed `B8G8R8A8`, had been mapped once and unmapped
once, and had no GPU address. That build had a 64 MiB aperture. Why VidMm unmaps a surface whose device holds a
residency reference was not traced.

On `e3217d2d` (256 MiB aperture since card #58) the same desktop use, once with both displays and once with the vGPU
only, had no refusal at all. That removes the trigger seen here, not the code path.

## Change

When `RenderCb` returns `E_INVALIDARG`, the user-mode driver calls `MakeResidentCb` for every allocation of the
command, waits for the paging fence if one is returned, and submits the command **once** more. Other statuses, a
failed residency request and a second refusal behave as before. Each retry adds a residency reference, which ends when
the allocation is destroyed.

## Evidence

| trial | source | retry | aperture | refused | recovered on the next submission | refused again |
| --- | --- | --- | --- | --- | --- | --- |
| 5322 | `947b6a92` + scratch | no | 64 MiB | 5 | not counted | not counted |
| 5323 | `947b6a92` + scratch | yes | 64 MiB | 4 | 3 | 0 |
| 5324 | `230b1454` + this change + scratch | yes | forced to 64 MiB | 3 | 3 | 0 |

Each row is one run on c03. In 5323 the fourth refusal (`Taskmgr`) was neither recovered nor refused again; a failed
residency request, after which the driver does not retry, would look like that, but this was not recorded. On 5324
the health check after the run showed no `dwm` fault and no bugcheck. The handed-in tree has the 256 MiB aperture;
the retry was exercised only with the aperture forced back.

Offline, `test_umd_draw` checks one retry after residency (with and without a paging fence), no third attempt, and no
retry for another status, a failed residency request or a device without a paging queue.

## Not fixed

The miniport still needs a mapped surface while it builds a command. An aperture that is over-committed (card #81)
can still make a residency request fail, and then the device is removed as before. The lasting fix is to stop
resolving a shared surface's address in `DxgkDdiRender`, or to give it an address that outlives its mapping.

None of card #69's three draw shapes was matched to a captured refusal: the capture records allocations, not the
draw's vertex state. The processes identified on 5323 were Paint, Notepad, Explorer and Task Manager; no captured
refusal was shown to come from `dwm.exe`, whose indexed draw may have another cause.
