# The 2D engine and linear surfaces with a 64-byte pitch (card #95, 2026-11-30)

## Fault

With the D3D9 switch on, `Reset` of a 320x240 window to 400x300 followed by
`Present` made the host log `NVRM: Xid 69`, class `902d`, offset `0x8dc` (the
write that launches a blit), error `0xa5`. The next `Present` returned
`D3DERR_DEVICELOST`. It happened in all three runs of that step.

## What was launched

A throwaway miniport recorded every 2D launch of one of those boots (309, none
missing). Around the host's timestamp the only launches were three `Present`
copies into DWM's new 400x300 surface, **pitch 1600**: a multiple of 64, not of
128. They were the only launches of the 309 with such a linear pitch.
`DxgkDdiGetStandardAllocationDriverData` rounded the pitch to 64.

`wire.h` already said, for the byte-copy encoder, that a 64-byte pitch raises
this class error on Ada. The rectangle encoder, the standard-surface pitch,
`Present`'s pitch check and the caps' `AlignmentShift` still used 64.

## Change

`OSVGPU_TWOD_PITCH_ALIGNMENT` is 128 and applies to pitch-linear surfaces:

- standard surfaces that report their pitch get a multiple of 128;
- the rectangle encoder refuses any other linear pitch, so a bad copy fails in
  the guest and never reaches the host;
- `Present` refuses it with its pitch reason;
- the D3D10/11 driver copies by CPU instead of asking for such a GPU copy.

Tiled surfaces keep their own rule (row bytes rounded to 64).

The shared primary's standard description still has `width * 4`. Where that is
not a multiple of 128, a 2D copy to or from it is now refused. Before, a width
that gave a multiple of 64 only would have reached the engine.

## Not established

That every launch with such a pitch faults. The record shows one such surface,
and the byte-copy encoder's comment an earlier case.
