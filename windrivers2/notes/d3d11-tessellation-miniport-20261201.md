# A miniport command for one tessellation draw (card #301, 2026-12-01)

From #280: nothing could send a tessellation draw to the GPU, as the miniport had no command for one. This adds the
command, behind `OSVGPU_INTERNAL_TESSELLATION_DRAW` (default **0**). **Nothing sends it** (no user-mode driver builds
the command), **and nothing here ran on a GPU.**

## The command

`OSVGPU_WDDM_COMMAND_TESSELLATION_DRAW` (52), `struct osvgpu_wddm_tessellation_draw` in `include/osvgpu/draw.h`: the
ordinary draw with topology `OSVGPU_TESS_PATCH_LIST_3`, the allocation list indices of the hull and domain images, for
each of the two its code size, register count and first four shader header words, and the nine values of the
compiler's hull and domain pair. The allocation list holds exactly six entries. The miniport builds the
`osvgpu_tessellation_pair` from these values (every other field is zero or a constant of the profile) and encodes with
the existing `osvgpu_encode_c997_tessellation_draw`, which is unchanged. The profile is the encoder's: one patch of
three control points, one RGBA8 target, one vertex buffer and attribute, no depth, no constant buffers or other
resources.

## What the encoder leaves to its caller, with values from user mode

The encoder's declaration says its caller is a trusted offline one.

- **The packet's own shape** (length, `size`, six list entries, no batched backing) is checked by the miniport, as for
  the geometry command.
- **The write-access check indexes the allocation list with the target before the encoder runs.** The miniport first
  runs the ordinary draw validation on a triangle-list copy of the command (as the encoder does inside), which bounds
  the target, shader and vertex buffer indices. With that validation skipped for this command, the replay stops on a
  page fault.
- **The hull and domain indices** are bounded by the encoder's first check. With that bound removed, the replay stops
  on a page fault.
- **The pair holds a code pointer**, which the encoder only tests for null. The miniport passes a pointer that is not
  read.
- **Not checked, and not checkable from the command:** that the images in the allocations are what the command
  describes. The shader header words and register counts in the command are the caller's claims; the GPU reads the
  header and code from the allocation. The encoder's other stated assumptions are also unchecked: the vertex shader
  writes `POSITION0` to generic vector 0, and the pixel shader has no resources and no inputs from the domain stage.
  By reading the code, the ordinary draw commands do not read their shader images either. **What the GPU does with a
  hull or domain image that does not match is unknown.** Before this command is used on a guest, which shares the host
  GPU, that has to be settled (card #301's follow-up, #318).

## Offline

`test-wddm-c6-callbacks` runs the miniport's whole `Render` on the command.

- Default build: the command is refused with `STATUS_INVALID_PARAMETER` and nothing is written.
- With `OSVGPU_INTERNAL_TESSELLATION_DRAW=1`: a valid command gives 2640 DMA bytes equal to the encoder's own output
  for the same values; 84 malformed ones are refused, each with the expected status and with the DMA buffer, private
  data, patch list and cursors untouched. They include 6, 63, 500, `0x40000000` and `0xffffffff` in each of the six
  allocation indices the command carries for the target, two shaders, vertex buffer, hull and domain.
- Control reverts, each in a copy of the tree, each makes the replay fail: the ordinary validation skipped for this
  command (page fault); no triangle-list copy; written allocations not collected for the encoder; `size` not checked;
  the encoder's hull and domain bound removed (page fault).
- Not shown by a control: the list-length and batched-flag check and the early DMA size check. By reading, later code
  refuses those cases too, only after more work.

The replay uses program header words written to satisfy the encoder's checks, not compiled shaders: it shows
validation and encoding, not that any shader would run.

**Default builds:** the miniport built with and without this change has the same size; its disassembly differs only in
`osvgpu_wddm_render_draw`, where a flag that is always false is stored and tested, which moves stack slots and
addresses there.

**Not done:** no user-mode driver sends the command; no guest run; resources, constant buffers, other patch sizes and
topologies, indexed and instanced draws and depth are outside the encoder.
