# D3D9: video-memory offscreen surfaces without draws (card #21, first slice, 2026-11-30)

All of this is behind `OSVGPU_INTERNAL_D3D9_HAL=1`. With the switch off (the
default) the driver behaves as before.

## What works now

For `A8R8G8B8` and `X8R8G8B8`:

- `CreateOffscreenPlainSurface` in `D3DPOOL_DEFAULT`: a linear video allocation,
  the same as a render target's, and lockable.
- `LockRect` on it, for reading and writing, through the runtime lock.
- `UpdateSurface` from system memory into it, whole or part.
- `StretchRect` of equal sizes between such surfaces, and from one into a render
  target.
- `ColorFill` on it.

`A8R8G8B8` also gained `FORMATOP_OFFSCREENPLAIN` in the format list.

The copies run on the CPU through `LockCb`, which waits for submitted GPU work.
So the card's "no GPU wait on write-only locks" is **not** met.

## Check

`tests/test_d3d9_surface_ops.cpp` (`make d3d9-surface-ops-test`) uploads a
pattern, copies it twice, fills part, writes part through a lock and updates part
again. After each step it compares all 4096 pixels, read back through a render
target and `GetRenderTargetData`, or through a read lock.

Run once natively as the signed-in user: signed trial 2026.11.29.5215 (main
`d183a494` and this change, built with the switch on), slot c02. On our adapter,
with `osvgpu-wddm-umd.dll` loaded, every call succeeded, no pixel differed in
either format, and the device released with no reference left. The same program
passed on adapter 0 of the same guest (`--warp-reference`; the Microsoft Basic
Display adapter), which checks the test's own expectations. It does not run under
Wine on the headless build machine, where no Direct3D 9 object is created.

Offline, `test_umd_d3d9_context` covers the new paths with the switch on (lock
flags, one lock for a copy within one surface, refusals), and keeps the old
refusals with it off.

## One-level textures (card #84, first part)

`CreateTexture` in `D3DPOOL_DEFAULT` with one level, A8R8G8B8 and X8R8G8B8, and
`UpdateTexture` from a system-memory texture. `d3d9.dll` sends the video texture
to the driver in the video-memory pool with the flags `Texture` and
`NotLockable` (read from a trace build), so the surface refuses `Lock`. What the
caps needed: `MaxTextureWidth`, `MaxTextureHeight`, `MaxTextureAspectRatio`,
`FORMATOP_TEXTURE` on both formats and
`D3DDEVCAPS2_CAN_STRETCHRECT_FROM_TEXTURES`, so that the test can read a texture
level back with `StretchRect`. They were added together; none was removed one at
a time. **Nothing samples a texture yet.**

The test's two texture cases compare all 4096 pixels after `UpdateTexture`.

## Mip chains (card #89, first piece)

2D textures with a mip chain, in system memory and in the default pool, behind
the same switch. The runtime creates one resource with a surface per level
(`SurfCount == MipLevels`), and the sub-resource index of `Lock`, `Unlock` and
`Blt` names the level. The caps add `D3DPTEXTURECAPS_MIPMAP`.

In video memory the chain is **one linear allocation**: each level follows the
one above, with its own row pitch. The miniport takes one allocation per call
and only sees level 0's size and the total byte count. This layout serves CPU
copies. It is not a layout the GPU samples; sampling has to bring that.

`TexBlt1` copies every level of the destination. For a partial rectangle, each
lower level copies the same area at half the size, rounded outwards. Not
handled (`NOTAVAILABLE`): chains that start at different sizes, except the one
case that `OSVGPU_INTERNAL_D3D9_HAL` builds take (the larger-chain section
below), and a destination with more levels than the source.

Run once natively: signed trial 2026.11.29.5218 (main `7f26aa7e` with #84 and
this change, switch on), slot c02. `test_d3d9_surface_ops` creates full
seven-level 64x64 chains in both formats and compares every pixel of: each level
after `UpdateTexture`; levels 0 to 3 after a second `UpdateTexture` with one
dirty rectangle; level 2 after `UpdateSurface`, and level 1 beside it. All
passed on our adapter, and the same program passed on adapter 0. The dirty
rectangle's edges are whole numbers at all four levels, so the native run does
not test the rounding; the offline test does, against the rule above only.

## Point stretches (card #92, one piece)

`StretchRect` between video surfaces of different sizes: from a render target,
an offscreen plain surface or a texture level into part of a render target, with
`D3DTEXF_POINT`. The caps add `StretchRectFilterCaps` for point minification and
magnification only; there is no linear filter. It runs on the CPU through
`LockCb`, one texel at a time, so it waits for submitted work and is slow for
large surfaces. Each destination pixel takes the texel under its centre. A
stretch between two system-memory surfaces keeps its older rule (the texel under
the pixel's top-left corner); this change does not touch it.

Run once natively: signed trial 2026.11.29.5507 (main `5d55e03d` and this change,
switch on), slot c04. `test_d3d9_surface_ops` stretches 16x16 to 48x48 from an
offscreen plain surface, 48x48 to 16x16 from a render target and 40x40 to 64x64
from a texture level, in both formats, and compares all 4096 pixels each time,
the untouched border included. All passed on our adapter, and the same program
passed on adapter 0 of the same guest. None of the three ratios puts a pixel
centre on a texel edge, so how a tie rounds (2:1 reduction, for one) is not
checked. Stretches into offscreen plain surfaces were not tried.

## Dynamic textures (card #94, one piece)

2D textures in the default pool with `D3DUSAGE_DYNAMIC`, A8R8G8B8 and X8R8G8B8,
with or without mips. Before, the driver refused the `Dynamic` creation flag and
did not report `D3DCAPS2_DYNAMICTEXTURES`; it now does both the other way. (A
run with the flag accepted but the bit left out was not made.) Every level can be
locked, and
`D3DLOCK_DISCARD` is accepted. The driver does not rename the allocation: it
keeps the contents and the lock waits for submitted work, which a discard
permits. So a game that discards each frame gets correct pixels, with a wait the
hint is meant to avoid. Speed was not measured.

Run once natively: signed trial 2026.11.29.5509 (main `230b1454` and this change,
switch on), slot c04. `test_d3d9_surface_ops` locks a 64x64 dynamic texture with
discard three times, the last two after a copy had used it, and after each
compares all 4096 pixels through `StretchRect` to a render target and again
through a read lock. It also writes the seven levels of a dynamic chain through
locks and reads each back through a render target. Both formats passed on our
adapter, and the same program passed on adapter 0 of the same guest. That check
does not sample the textures. `test_d3d9_textured_draw` does (card #20's draw):
two more cases write a 64x64 dynamic texture through a discard lock, draw with
it, and do both again; they ran once natively with this change on top of #20.

## StretchRect between A8R8G8B8 and X8R8G8B8 (card #119, first piece)

Behind the same switch. `Blt` accepts the two formats as source and destination
of each other, at any size, with the point or linear filter or none. RGB is
treated as between like formats. An X8R8G8B8 source has no alpha, so an
A8R8G8B8 destination gets 0xFF; an X8R8G8B8 destination keeps the source's
fourth byte. At equal sizes the pair goes through the stretch loop, which maps
each pixel to its own texel, because the copy path moves texels as they are and
still refuses two formats (so `TexBlt` and the volume copies are unchanged).

Offline (`test_umd_d3d9_context`): both directions, every pixel, at equal sizes
with each flag and stretched with both filters.

Card #319 (one piece, tests only) closed the gap #119's review named. At equal
sizes from X8R8G8B8 into a video A8R8G8B8 surface, the test had checked only the
rectangle and one distant pixel, and did not refill the surface between the three
flag settings; it now refills it for each and compares all 585 pixels of the 65x9
surface. It also copies X8R8G8B8 to A8R8G8B8 between two system surfaces at equal
sizes with each setting, all 585 pixels (before, only A8 to X8 ran there). A
driver that returns success without writing for an equal-size X8 to A8 copy with
a filter flag, and one that leaves out the alpha between system surfaces, both
pass the old test and fail the new one.

### Native run (card #151)

**`d3d9.dll` sends these calls to the driver**, although the format table in
`osvgpu_umd_d3d9.c` lists no format-conversion operation:
`CheckDeviceFormatConversion` and `StretchRect` returned `S_OK` for both
directions, and a trace build logged a `Blt` of the case's size for each of the
24 calls, with flags 0, 1 (point) or 2 (linear) following the filter.

`test_d3d9_surface_ops --convert` writes into a 64x64 render target: two
equal sizes (40x24 from an offscreen plain surface, 37x29 from a render target)
with no filter, point and linear, and 16 to 48, 48 to 16 and 40 to 64 with point
and linear. Each case compares all 4096 pixels of the target, so the pixels
around the rectangle must keep their fill (40 to 64 covers the whole target and
has none). 48 to 16 linear samples only texel centres, so it gives the same
pixels as point and does not test blending; 16 to 48 and 40 to 64 do. Signed trial 2026.11.30.6303 (`main`
at `e308e0ba`, `OSVGPU_INTERNAL_D3D9_HAL=1` and `OSVGPU_DDI_TRACE=1`), slot
c03: no wrong pixel in either direction, and alpha 0xFF in every pixel of an
X8R8G8B8 source's rectangle. Equal sizes and point stretches were exact; linear
stretches had a tolerance of 2 per channel, and the largest difference was 1.

The reference, adapter 0 of the same guest with our device disabled (Microsoft
Basic Render Driver, `d3d10warp.dll`), passed all A8R8G8B8 to X8R8G8B8 cases.
**From X8R8G8B8 it differs in alpha:** it carries the source's fourth byte into
the destination, where this driver writes 0xFF as card #119 decided. Its colour
matched in every pixel. What a hardware vendor's driver writes there was not
checked.

Not run: other sources (a texture level), a whole-surface equal-size rectangle, a source
rectangle at the surface's edge, and a build without the trace.

## Dynamic textures of the narrow formats (card #138, one piece)

`D3DUSAGE_DYNAMIC` textures in L8, A8, R5G6B5, A1R5G5B5, X1R5G5B5, A4R4G4B4 and
A8L8, with or without mips, behind the same switch. Creation used to be refused.
Video memory still holds B8G8R8A8, so a lock cannot hand it out. The driver keeps
a shadow of each lockable level in the application's own format:

- `Lock` returns a pointer into the shadow, with the shadow's row pitch (rows
  padded to 4 bytes), and takes no runtime lock, so it does not wait.
- `Unlock` of a writing lock widens the locked rectangle, or the whole level,
  into video memory under the runtime's lock. That lock waits for submitted
  work, so **the wait moves from `Lock` to `Unlock`**; a `D3DLOCK_DISCARD` does
  not avoid it. A read-only lock writes nothing.
- `UpdateTexture` and `UpdateSurface` into such a texture write the shadow too,
  so a later lock reads what was copied.

The shadow costs process memory: the texture's size in its own format. DXT
textures stay as they were (not lockable in video memory). A narrow video texture
that is lockable without being dynamic gets a shadow too (before, its lock would
have handed out the widened texels), and a DXT texture now has to be
`NotLockable`. Neither combination is one `d3d9.dll` was seen to send. (Card
#164 has since made DXT lockable; see below.)

Offline only (`test_umd_d3d9_context`, each of the seven formats): whole and
partial writes with every texel of the 65x9 video surface compared, the pointer
and pitch of a rectangle, no video lock for a read-only lock, the shadow after
`UpdateTexture` and a part `UpdateSurface`, the second level of a two-level
chain, and destruction while locked. The test fails when copies leave the shadow
alone, when an unlock widens the whole level, and when a read-only unlock writes.
The native run is below.

### Native run of the narrow formats (card #166)

`test_d3d9_textured_draw --dynamic-narrow`: for each of the seven formats a
64x64 `D3DUSAGE_DYNAMIC` default-pool texture, drawn one texel to a pixel after
each step, with all 4096 pixels compared (tolerance 1 for the three formats with
5-bit channels, 0 otherwise). The steps are a whole discard lock; a rectangle
(8,4)-(40,28) written after a draw and before that draw's result is read, which
must still show the old texels; the same rectangle in the next draw; a read-only
lock, which must return the application's texels; a rectangle with an odd start
and width, (1,33)-(4,64); and a second whole discard lock. Signed trial
2026.11.30.6401 (`main` at `88a56830`, `OSVGPU_INTERNAL_D3D9_HAL=1`,
`OSVGPU_DDI_TRACE=1`, and two trace lines in `lock_resource` and
`unlock_resource` that are not in the repository), slot c04, one cold boot after
the install, the vGPU as only display.

- All 49 checks passed, 0 wrong pixels, largest channel difference 0 in every
  one. The whole `test_d3d9_textured_draw` passed on the same boot.
- `d3d9.dll` creates each texture in video memory with the flags `Dynamic` and
  `Texture` (`0x00010004`). Every `LockRect` reached the driver's `Lock` on the
  shadow: `Discard` for the whole locks, `AreaValid` with the application's
  rectangle for the partial ones, `ReadOnly` for the read lock. The unlock after
  the read-only lock wrote nothing; the four others wrote.
- No bugcheck, display reset or application error in the guest, and no host Xid.

Not run: the levels of a mip chain, a lockable texture without
`D3DUSAGE_DYNAMIC`, `UpdateSurface` into a part of a shadow before a lock, a
failing `LockCb`, and `Dynamic` with `NotLockable`. The expected pixels were not
checked against another implementation in this run; they use the conversions of
the test's older narrow-format cases.

## Dynamic and lockable DXT textures (card #164, one piece)

`D3DUSAGE_DYNAMIC` DXT1, DXT3 and DXT5 textures, with or without mips, behind
the same switch; a lockable one without the usage is taken the same way.
Creation used to be refused. A DXT texture that is both `Dynamic` and
`NotLockable` is still refused. Video memory still holds the unpacked B8G8R8A8,
and each lockable level has a shadow of the application's own blocks:

- `Lock` returns a pointer into the shadow, with the pitch of one row of blocks,
  and takes no runtime lock. A rectangle must start on a block and end on one or
  at the surface's edge; any other is refused with `E_INVALIDARG`.
- `Unlock` of a writing lock unpacks the locked rectangle into video memory
  under the runtime's lock, so, as for the narrow formats, the wait for queued
  work is in `Unlock`.
- `UpdateTexture` and `UpdateSurface` into such a texture move **whole blocks**,
  into the shadow and, unpacked, into video memory. A rectangle that cuts blocks
  is widened to their edges, which `UpdateTexture`'s lower levels need. A copy
  whose source and destination lie differently within their blocks, or that
  would leave part of a block inside the destination, is refused. Copies into a
  `NotLockable` DXT texture (without `Dynamic`) are as before (they may start
  inside a block).

The shadow costs the texture's compressed size in process memory, on top of the
unpacked video copy.

Offline only (`test_umd_d3d9_context`, each of the three formats, single-colour
blocks whose texels the test works out itself): a whole write with every texel
of the 65x9 video surface compared, a rectangle ending at the lower edge, four
rectangles that cut a block, a read-only lock, the shadow after `UpdateTexture`,
after `UpdateSurface` of two blocks and after a rectangle that cuts blocks, a
refused copy out of phase, refused copies that would end partway through a block
inside the destination (from a 6x6 source, across and down), the refused
`Dynamic` with `NotLockable` creation, a lock of the third level of a 65x9
chain, an `UpdateTexture` rectangle across the three levels, and destruction
while locked.
The test fails when an unlock does not unpack, when a copy leaves the shadow
alone, when copies are not widened to whole blocks, and when a cutting lock is
accepted. The native run is below.

Limits found by reading the code, neither run:

- If the runtime's lock fails inside `Unlock`, the error is returned and the
  shadow keeps the new blocks while video memory keeps the old texels, as for the
  narrow formats. A later read-only lock then returns blocks a draw does not
  sample, and a later partial write repairs only its own rectangle.
- If `UpdateTexture`'s destination point on a mip chain differs from the source
  origin by 4 texels, level 0 is copied and level 1 is then refused as out of
  phase, which leaves a partial update. In the native run below, `d3d9.dll`
  never sent such a point.

### Native run of the DXT textures (card #213)

`test_d3d9_textured_draw --dynamic-dxt`, for DXT1, DXT3 and DXT5, 64x64 with the
whole chain of seven levels and single-colour blocks. Signed trial
2026.11.30.6221 (`main` at `d1bb7331` with the new test mode,
`OSVGPU_INTERNAL_D3D9_HAL=1`, `OSVGPU_DDI_TRACE=1`, and trace lines in `Lock`,
`Unlock`, the copies, `Blt` and `TexBlt1` that are not in the repository), slot
c02, round r0009, one cold boot after the install. The program ended with
`failures=0`. It judges the level 0 draws (43, no wrong pixel, largest channel
difference 0), the blocks that read-only locks of all seven levels return (30
checks, no wrong block) and which blocks the two allowed partial copies change
(6 checks). The calls reported below as refused are only recorded by it.

**What `d3d9.dll` asks the driver for** (resource flags in the trace):

| The application's texture | The driver's create calls |
| --- | --- |
| default pool, `D3DUSAGE_DYNAMIC` | video memory, `Texture`, `Dynamic` |
| default pool, no usage | video memory, `Texture`, `NotLockable`; the application's `LockRect` fails (`D3DERR_INVALIDCALL`) |
| managed | a system memory `Texture`, and at the first draw a video one with `Texture`, `NotLockable` |

- No call asked for a video DXT texture that is lockable without being dynamic,
  so the "lockable without the usage" path above was not reached. A managed
  texture's video copy takes the `NotLockable` path, without a shadow.
- No call combined `Dynamic` with `NotLockable`. `CreateTexture` offers no such
  request: managed with `D3DUSAGE_DYNAMIC` and dynamic with
  `D3DUSAGE_WRITEONLY` are refused by `d3d9.dll`, and system memory with
  `D3DUSAGE_DYNAMIC` reaches the driver as a system memory texture flagged
  `Dynamic`, which it refuses (`D3DERR_NOTAVAILABLE`, as its list of
  system memory flags has no `Dynamic`). The refusal of a `Dynamic`,
  `NotLockable` video DXT texture stays tested offline only.

**Locks.** On a dynamic texture every level locked, whole, and every level with
a side of 8 or more by a rectangle, which reached the driver with `AreaValid`
and that rectangle; the discard lock after a draw reached it too. A rectangle
that cuts blocks failed with `D3DERR_INVALIDCALL` and never reached the driver.
Locks of a managed texture are the runtime's own (the driver saw `NotifyOnly`
lock calls for system memory); its changes arrived as `TexBlt1`.

**Lower levels cannot be drawn.** (Card #217 has since made the HAL refuse a chain with `D3DSAMP_MAXMIPLEVEL` above
0; that change is offline only.) The HAL binds level 0 only. With
`D3DSAMP_MAXMIPLEVEL` 1 to 6 (mip filter none) all 36 draws succeeded and showed
level 0, no pixel off by more than 1 (card #217), and `d3d9.dll` refused a `StretchRect` from level 1
(`D3DERR_INVALIDCALL`). So no application call showed the video texels of a lower
level. The one view of them is the trial's own trace, which read the first and
last texel of each unpacked rectangle back through the CPU lock. All 224 texels,
on levels 0 to 6, from unlocks and from copies, fit: each equals the test's value
for its block with one of the salts the test writes (the trace carries no salt;
for the offset copy, the source block's with the salt used), and six are the
black or zero texels of a lock that wrote nothing. That is no GPU read, and not
every texel.

**Copies that end partway through a block** (`UpdateSurface` of a 6x6 surface,
level 1 of a 12x12 chain, to (0,0) and (8,8); of the rectangle (0,0,6,6); and of
(0,0,8,8) to (2,2)): `d3d9.dll` failed each with `D3DERR_INVALIDCALL` without
calling the driver. The shadows of all levels and level 0's video texels stayed
as they were. **The driver's own refusal was not exercised.**

**`DstPoint`.** `UpdateTexture` takes no destination point, and each call came to
the driver as one `TexBlt1` with level 0's rectangle and a `DstPoint` equal to
its origin, so the offset case above did not arise. After
`AddDirtyRect(4,4,20,20)` the call returned `S_OK` and changed, by blocks,
[1,5) on level 0, [0,3) on level 1, [0,2) on level 2 and the single first block
on levels 3 to 6, on both axes, as predicted from the offline rule.
`UpdateSurface` of (4,4,20,20) to (8,8) reached `Blt`, returned `S_OK` and
changed the 16 blocks of level 0 only.

**Chains that start at different sizes** (128x128 into 64x64, DXT1): one
`TexBlt1` with the source's level 0 rectangle (0,0,128,128) and `DstPoint`
(0,0). The driver returns `D3DERR_NOTAVAILABLE`, the application got `E_FAIL`,
no block changed, and the device stayed usable. Card #204 handles this case
since (below, with its native run).

No bugcheck, minidump, display event, application error or hang in the guest, and
no host Xid (`journalctl -k` over the run window, watched during the test).

Not run: the failing `LockCb` in `Unlock` (offline only, by design), a cube or a
non-square or non-power-of-two chain, linear filtering, and any comparison with
another Direct3D 9 implementation.

## UpdateTexture from a chain that starts larger (card #204, one piece)

Behind `OSVGPU_INTERNAL_D3D9_HAL`. When the source of a `TexBlt1` is a chain
whose level 0 is larger than the destination's, and one of its lower levels has
exactly the destination's size, the destination takes that level and the ones
below it (`copy_larger_chain`). The source must have at least as many levels
from there as the destination has.

**Only a whole update is taken**, as `d3d9.dll` was seen to pass it in card #213's
run (a 128x128 DXT1 system chain into a 64x64 dynamic one): the source's whole
level 0 rectangle, with a destination point of (0,0). How it passes a partial
dirty rectangle across such chains has not been seen, so a part, or any other
destination point, is still refused with `D3DERR_NOTAVAILABLE`, as are sizes no
source level has.

Offline only (`test_umd_d3d9_context`): the 65x9 A8R8G8B8 chain into a 32x4
video chain, every texel of all six levels; a 32x4, 16x2 dynamic DXT chain from
the 65x9 three-level one, video texels and the blocks a later lock reads, for
DXT1, DXT3 and DXT5; and the refusals of a part, of another rectangle origin, of
a destination point and of a size no level has. The cases fail if the copy is
left out, takes the level above, accepts a destination point or any rectangle,
or skips block formats. The native run is below.

**Each condition alone (card #231, first piece, offline, 2026-12-01).** The
cases above did not separate the conditions of `copy_larger_chain`. Added: a
destination that asks for one level more than the source has from the matching
one (refused with nothing written, where the exact number is copied); separate
cases for the destination point's vertical value and the rectangle's top, right
and bottom (its horizontal value and left edge already had their own); and a
destination with a source level's width but another height (the 30x4 case has the
height and not the width). Ten changes to the function each fail the test: the
level count left out or one too large (the test then dies of a null pointer
read), each of the six point and rectangle values unchecked, and a size matched
by width or by height only. Three of the ten, the point's horizontal value, the
rectangle's left edge and a size matched by height only, already failed the tests
from before this card; the other seven passed them (run for card #266 on the
tree before #231, `27906a58`).

**Two changes that survived the review of #231 (card #266, first piece, offline,
2026-12-01).** Both passed the whole test and now fail it. *The level count's
fallback:* `copy_larger_chain` takes a destination without a level count as one
level. By the code, among the resources an application's handle can name, only an
opened shared surface has none (`open_resource`; system-memory and video
resources, render targets among them, set it from the surface count). An
`UpdateTexture` into an opened 32x4 surface from the larger chain now has a case:
it gets `D3DERR_NOTAVAILABLE`, from `copy_box`, which takes no opened
destination; without the fallback it returns success having copied nothing.
Whether `d3d9.dll` ever sends such a call was not looked at. *A rectangle past the
source:* cases with a right edge of 66 and a bottom of 10 on the 65x9 source;
refusing only a rectangle that is too small, on either edge, now fails.

Two things the driver does there, now run by the test and not requirements: a
source and destination of different formats get `E_INVALIDARG` (`copy_box`'s
answer, as in the same-size copy), not `NOTAVAILABLE`; and the levels are copied
one by one, so when a smaller level fails (tried: a locked destination level) the
levels above it have already been written and the call returns the error.

The same review's three untested cases now run too (card #289, first piece,
offline, HAL build), again as current behaviour and not requirements. In the
larger-chain copy, a `LockCb` failure when level 1 is mapped returns the lock's
status, and a locked source level 2 returns `E_INVALIDARG` when destination level
1 is reached; both times destination level 0 has been written, and level 1 and
those below have not. A same-size copy goes level by level as well. With level 0
locked, in the destination or in the source, it returns `E_INVALIDARG` with
nothing written. With level 2 locked, on either side, it returns `E_INVALIDARG`
after levels 0 and 1 have been written, and level 2 and those below are
untouched. These cases ran on the mock callbacks only; whether `d3d9.dll` sends a
copy while a level is locked was not looked at.

### Native run of the larger chain (card #232, first piece, 2026-11-30)

`test_d3d9_textured_draw --dynamic-dxt` now judges the 128x128 into 64x64 case, and runs it for DXT1, DXT3 and DXT5:
the `UpdateTexture` result, the 7 and 8 levels of the two chains, the blocks of all seven destination levels against
the source's levels 1 to 7, a level 0 draw before and after the lower-level draws, and `TestCooperativeLevel`. Signed
trial 2026.11.30.6123 (`main` at `4e0a9033` with this test, `OSVGPU_INTERNAL_D3D9_HAL=1`, no driver change), slot
c01, round r0009, one cold boot after the install. The program ended `PASS failures=0` (90 `check` lines).

For each of the three formats:

- `UpdateTexture` returned `S_OK`;
- read-only locks of the seven levels: 0 of 343 blocks differ from the source's matching level;
- the level 0 draw: 0 of 4096 pixels wrong (largest channel difference 0), also after the lower-level draws;
- `TestCooperativeLevel`: `S_OK`.

**What this does not show: the video texels of levels 1 to 6.** A lock of this texture returns the driver's
system-memory copy of the blocks, not the decoded texels the GPU samples, so the block check says nothing about video
memory below level 0, and `d3d9.dll` refused a `StretchRect` from level 1 (card #213). A draw cannot show them
either (card #217). With a point mip filter, each of the 18 minified draws of levels 1 to 6 failed with `E_FAIL`:
by the code the HAL refuses a chain with a mip filter. With no mip filter and `D3DSAMP_MAXMIPLEVEL` 1 to 6, the 36
probes on the mode's other 64x64 textures drew successfully and showed level 0.

**Check of the expected pixels.** The same program with `--warp-reference` ran off the guest on Wine 10.0's own
`d3d9` (wined3d) over Mesa llvmpipe, which judges the lower-level draws: every 128 into 64 check passed in the three
formats, and each of the 18 minified draws matched its level with every pixel unlike level 0. That is neither WARP
nor Microsoft's runtime. The whole mode ends `FAIL failures=3` there, in an earlier check outside this case: the
blocks predicted for `UpdateTexture` of a dirty 4,4,20,20 rectangle (one failure per format).

No bugcheck, minidump, application error or display or TDR event in the guest. `journalctl -k` on the host (37 kernel
lines, watched during the run) had no `NVRM: Xid`. No memory pressure.

## Not done

Cube and volume textures, other formats (R5G6B5, A8, L8, DXT, float, depth),
render targets with other formats or with mips, format-converting
`StretchRect` between other formats, renaming on a discard lock, no-wait locks,
automatic mips and resolve. A draw samples level 0 only
(`d3d9-textured-draw-20261130.md`).
\n
## L8, A8 and R5G6B5 textures (card #104, first piece)

Textures only, behind the same switch. System memory holds the application's
own texels. A video texture in one of these formats stores each texel widened to
B8G8R8A8, which the miniport already samples, so the miniport is unchanged. The
copy from system to video memory (`UpdateTexture`, `UpdateSurface`, a managed
texture's upload) widens the texels:

- L8 reads as (L, L, L, 1);
- A8 reads as (0, 0, 0, A);
- R5G6B5 reads with alpha one, each channel rounded to the nearest 1/255.

Refused for these formats (dynamic textures of the narrow ones were added by
card #138, below): a render target, a video offscreen plain surface, a copy from video
back to system memory, and a stretch between the two texel sizes. A copy between
two video textures of one of these formats is refused too.

Run once natively: signed trial 2026.11.29.5224 (main `1e4cbcbc` with this
change, switch on), slot c02. `test_d3d9_textured_draw` draws a 64x64 texture of
each format one texel to a pixel, and a managed L8 texture: L8 and A8 matched
every pixel exactly, R5G6B5 within a tolerance of 1 (largest difference seen:
0). The test's earlier cases and `test_d3d9_surface_ops` passed in the same
boot. Both programs passed on adapter 0. Only `SELECTARG1` of the texture was
drawn with the new formats, with point filtering, at that one size, with no mip
chain.

## DXT1, DXT3 and DXT5 textures (card #110, first piece)

Handled like the formats above. System memory holds the application's 4x4
blocks, with the pitch counting one row of blocks. A video texture stores the
decoded texels as B8G8R8A8, and the copy from system to video memory decodes
them on the CPU, so the miniport is unchanged. The cost is video memory: eight
times the compressed size for DXT1, four times for DXT3 and DXT5. The miniport's
block-compressed sampling, which D3D11 uses, was not tried here.

DXT1 whose first colour is not above the second has three colours and a
transparent fourth entry. DXT3 and DXT5 always take four. Interpolated entries
are rounded to the nearest value of the two widened end colours; three-colour
DXT1's middle entry is their mean, rounded down.

Refused, besides what the formats above refuse: a rectangle lock of a
compressed system surface, and every copy that would keep the blocks.

Run once natively: signed trial 2026.11.29.5225 (main `874a7f3f` with #104 and
this change, switch on), slot c02. `test_d3d9_textured_draw` draws 64x64
textures one texel to a pixel: DXT1 in both modes, DXT3, DXT5, a DXT1 mip chain
and a managed DXT5 chain (level 0 only). With a tolerance of 3, every pixel
matched: our adapter's largest difference was 0, adapter 0's was 1. The test's
earlier cases passed. The offline test covers a copy rectangle that starts
inside a block, and DXT5's second alpha ramp, which the native cases do not
draw.

## A1R5G5B5, X1R5G5B5, A4R4G4B4 and A8L8 textures (card #112, first piece)

The same handling as L8, A8 and R5G6B5 above. The one-bit alpha of A1R5G5B5
reads as 0 or 1, X1R5G5B5 reads with alpha one, and A8L8 reads as (L, L, L, A).
Since every converted texture stores the alpha its format reads as, only
X8R8G8B8 is now drawn with the texture's alpha replaced by one.

Run once natively: signed trial 2026.11.29.5226 (main `1caac368` with #110 and
this change, switch on), slot c02. `test_d3d9_textured_draw` draws a 64x64
texture of each, one texel to a pixel, with all sixteen bits varying. All four
matched on our adapter with no difference (tolerance 1 for the five-bit
formats, 0 for the others), as did the test's earlier cases. The same program
passed on adapter 0. The limits are those of the earlier formats: one stage
operation, point filtering, one size, no mip chain.

## Render-target textures (card #116, one piece)

`CreateTexture` with `D3DUSAGE_RENDERTARGET`, one level, A8R8G8B8 and X8R8G8B8,
in the default pool, behind the same switch. Before, creation returned
`D3DERR_NOTAVAILABLE`: the driver accepted a render target only without the
`Texture` flag. It now gets a render target's linear allocation, which the draw
of cards #20 and #102 samples as any other video texture. No other code changed.
The surface cannot be locked.

Run natively on slot c04, on the kernel of signed trial 2026.11.29.5516 (switch
on). With that trial's own driver (`main` at `22436f39`), both formats failed at
creation. With the fixed user-mode driver swapped into its driver store,
`test_d3d9_textured_draw` passed. Its new cases draw into the texture and sample
it, twice in a row with different contents; draw another texture into it behind a
depth test and sample that; and, for A8R8G8B8, fill it by `StretchRect` from a
render target and sample it. Every pixel matched, and adapter 0 passed the same
cases. `test_d3d9_surface_ops` passed too.

Not covered: sizes other than 64x64, mip chains, other formats, multisampling,
`D3DUSAGE_AUTOGENMIPMAP`, presenting after drawing into a texture, and speed.

## Linear StretchRect (card #113, first piece)

`StretchRect` between video surfaces with `D3DTEXF_LINEAR`, A8R8G8B8 and
X8R8G8B8, behind the same switch; the caps add the linear bits of
`StretchRectFilterCaps`. It runs on the CPU like the point stretch, with weights
in 256ths, and is as slow.

**The edge rule is not a clamp to the source rectangle.** Each destination pixel
centre is mapped into the rectangle and blends the four texels around it,
including texels just outside the rectangle. Only beyond the surface's outermost
texel centres is the edge texel taken. The first trial (5227) clamped to the
rectangle; on adapter 0 of the same guest, 136 of 4096 pixels of the 3x
magnification then differed by up to 15, and 52 of the 40-to-64 one by up to 4,
the first of each at a corner of the stretched area. With the rule above
(trial 5228) both adapters agree with the test within 2.

A linear stretch between two system-memory surfaces, or of another texel format,
is still refused.

Run natively: signed trial 2026.11.29.5228 (main `3e9af7bf` and this change,
switch on), slot c02. `test_d3d9_surface_ops` stretches 16x16 to 48x48 from an
offscreen plain surface, 48x48 to 16x16 from a render target and 40x40 to 64x64
from a texture level, in both formats, with a tolerance of 2 per channel. All
passed on our adapter (largest difference 1) and on adapter 0 (largest 1), along
with the test's other cases. Not tried: a stretch into an offscreen plain
surface, and a source rectangle at the surface's own edge (offline only).

## A `DoNotWait` lock of a video surface no longer waits (card #332, one piece, 2026-12-01)

Behind `OSVGPU_INTERNAL_D3D9_HAL=1`, offline only: **not run on a guest.**

**Before.** `lock_resource` accepted `DoNotWait` and did not pass it on, so such a lock of a video surface waited for the
GPU like any other.

**Change** (user-mode driver only). The lock asks the runtime with `DonotWait`. Microsoft's `pfnLockCb` page: with that
flag the call fails with `D3DERR_WASSTILLDRAWING` "if the graphics hardware is still using the allocation"; the
`pfnLock` page gives `D3DDDIERR_WASSTILLDRAWING` for a driver's `Lock`. **The two names are one number**
(`0x8876021c`), so the runtime's result is returned as it is, and the surface stays unlocked. The same `pfnLockCb` page
says `DonotWait` has no effect beside the runtime call's `Discard`. This driver does not pass `Discard` to the runtime
(it keeps the contents), and it also leaves `DonotWait` clear when the application's lock says `Discard`, so such a
lock waits. That is the driver's choice, not something the page's rule requires. The driver's own locks (copies,
widening a shadow, the flip wait) never ask not to wait.

**Not reached by this change:** a lock of a converted-format texture is answered from its shadow without a runtime
lock, as before (the unlock of a write lock then waits). Default builds cannot lock a video surface (by the code,
only the HAL build creates one that can be), so their behaviour is unchanged.

**Offline** (`tests/test_umd_d3d9_context.c`, HAL build, on a level of a dynamic texture chain): a `DoNotWait` lock
reaches the runtime's mock with `DonotWait` and succeeds when idle; with the mock busy the caller gets the busy result,
another failure passes through, and the level is not locked after either; without the flag, or with `Discard` too, the
runtime is not asked not to wait; a texture-chain copy asks no lock not to wait. **The runtime and its busy answer are
the mock's**: what `d3d9.dll` passes down for `D3DLOCK_DONOTWAIT`, and what a real busy allocation returns, were not
seen.

## The rest of the `DoNotWait` lock rule, tested (card #348, one piece, 2026-12-01)

Test and note only: the driver is unchanged. Offline, HAL build, the mock runtime of the section above.

#332's review found four parts of the lock rule that no test would catch a break in. `tests/test_umd_d3d9_context.c`
now covers them:

- **A copy's source lock waits.** With the mock busy, a copy between two levels of one video chain (one lock, of the
  source) and a copy from a video level to system memory succeed without asking the runtime not to wait.
- **A converted-format texture's write back waits.** With the mock busy, a `DoNotWait` lock of each dynamic texture of a
  narrow format that the replay's widened-format test makes is answered from the shadow with no runtime lock. Its
  unlock takes one runtime lock without `DonotWait`, and video memory then holds the widened texels. So such an unlock
  can still wait for the GPU, as the section above says. DXT textures go through the same write back; this case was not
  added for them here (card #361 added it: next section).
- **A read-only `DoNotWait` lock asks not to wait**, idle and busy (a level of a dynamic chain).
- **So does a `DoNotWait` lock of a plain offscreen video surface** (no texture, not dynamic), idle and busy.

Each part was broken once in the driver: the earlier test passed with every one of the four breaks, and the new test
fails with each. For the source lock it fails at the one-allocation copy, the first of its two copy cases, so the break
never reached the second.

**Not shown:** anything of a real runtime or GPU, as above.

## The write back of a DXT texture waits too, tested (card #361, one piece, 2026-12-01)

Test and note only: the driver is unchanged. Offline, HAL build, the mock runtime of the sections above. #348's review
found that a change which skipped the waiting write back only for `DXT1`, `DXT3` and `DXT5` still passed the test.
For the dynamic one-level texture of each of the three, `tests/test_umd_d3d9_context.c` now does what the narrow-format
case does: with the mock busy, a `DoNotWait` lock is answered from the shadow with no runtime lock, all the blocks are
rewritten, and the unlock takes one runtime lock without `DonotWait`; video memory then holds the new blocks, unpacked.
It adds no draw, so #346's packet-count pin is unchanged.

**Control** (the test loads the user-mode DLL, so the change is made there): a DLL whose write back asks the runtime not
to wait for block-compressed formats only passes the earlier test, and the new one fails at that unlock. The unchanged
DLL passes both.

**Not shown:** anything of a real runtime or GPU, as above.
