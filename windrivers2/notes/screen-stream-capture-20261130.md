# Screen stream: encoding the live primary (card #123, 2026-11-30)

The goal is an H.264 stream of the guest's screen in which the CPU copies out
only the bitstream. This note settles the first two questions from the code at
`80f2e2d4`. Of what follows, only the colour pass's program exists, checked
offline ("The colour pass program" below, card #133). **Nothing has run on a
GPU**, and no capture channel, escape or switch exists yet.

## Can the encoder address the primary where it is?

**Yes, as the code stands; not shown natively.** No new mapping and no copy is
needed.

- The NVENC0 channel group is allocated in `OSVGPU_VAS_H_OBJECT`
  (`osvgpu_wddm_setup_nvenc_channel`; `osvgpu_encode_alloc_nvenc_tsg` accepts no
  other address space).
- `osvgpu_wddm_allocate_gpu_backing` maps an allocation into that same address
  space and sets `gpu_virtual_address`.
- A standard shared primary gets its backing there when VidMm maps it into the
  aperture (`DxgkDdiBuildPagingBuffer`, `osvgpu_wddm_bind_primary_pages`). It
  pins those pages; nothing is duplicated.
- The surface on screen is whatever `primary_binding` names. It need not be the
  standard primary, so a capture has to check what it finds, as the ramfb copy
  does (`osvgpu_wddm_post_readable`: backing present, 4 bytes a pixel, pitch and
  size in bounds), and also that it is linear (`desc.flags == 0`) and BGRA or
  BGRX.

**Lifetime.** The address is withdrawn in two places, `DestroyAllocation` (which
also retires `primary_binding`) and the paging path (unmap, or a rebind to other
pages). Both free the GPU mapping while holding `adapter->escape_mutex`, and the
encoder escape runs under the same mutex. So a capture that holds it from reading
`primary_binding` until the GPU has finished cannot lose the surface. The cost is
that destroy and paging wait that long. A capture that releases the mutex earlier
needs a pin, like `resolve_pins`.

The GPU may still be drawing into the surface while it is read. Nothing here
orders the capture after the frame's Present packet; the ramfb copy's retired
Present record (`osvgpu_wddm_post_frame`, card #120) is the place to take that
order from.

## The encoder cannot read it directly

The H.264 input surface configuration in NVIDIA's public `nvenc_drv.h`
(`nvenc_h264_surface_cfg_s`) has semi-planar or planar YUV, a U/V order bit and
tiling fields. It has no RGB format. The reference encoder takes BGRA only by
converting it on the processor: `enc_load_bgra` calls `nvenc_in_tile_bgra`
(`src/um/nvenc/osvgpu_nvenc_blocklinear.c`). So one GPU pass is needed, and that
function is its specification: BT.709 video range, chroma from the 2x2 average,
both planes in NVENC's input layout (64x16 tiles of 1 KiB, `nvenc_in_offset`),
chroma after luma. Four luma bytes starting at a multiple of four are
consecutive in that layout, so one invocation can write them as one 32-bit word
and the pass needs no 8-bit storage.

## How the miniport runs the pass

**Decision: a compute program on a channel of its own, in
`OSVGPU_VAS_H_OBJECT`, which the miniport submits to itself from the capture
escape** and waits for on the launch's completion semaphore, as
`osvgpu_wddm_nvenc_submit` drives the encoder channel.

| Way | Why not |
| --- | --- |
| A DMA packet through the Windows scheduler | `DxgkDdiRender` takes addresses from the caller's allocation list. The capture process does not hold the primary, and no way for it to open that surface is known here |
| The graphics channel, or the shared compute channel | The scheduler queue owns them: `osvgpu_wddm_sample_graphics_completion` retires the head packet by its semaphore and by `GPGET` reaching an expected value. An entry of our own would move both under it |
| A process's isolated compute channel | It has its own address space, so the primary and the encoder buffer would each need an alias there and a second lifetime |
| The copy engine | Its remap reorders components and inserts constants; it does not apply a colour matrix |
| A draw on the 3D class | It needs render state as well as a program, for the same output |

The new channel needs its own object handles and a change in `src/wire.c`:
`encode_alloc_compute_channel` accepts either the shared channel's fixed handles
or per-process handles that belong to an isolated address space. A wire change
means the miniport build and the three replays.

**The program.** The in-tree compiler builds compute programs only from SPIR-V
(`osvgpu_compiler_compile_spirv_compute` and the profile entry). Its DXBC entry
passes `compile_native` no compute descriptor, so HLSL compiled to DXBC cannot be
used. No GLSL or HLSL to SPIR-V compiler was found on this machine (an old run
directory under `tmp/runs/G04` holds a `spirv-as`, which is not part of the
shared toolchain). Nothing offline executes the compiled program either, so its
output has to be compared with `nvenc_in_tile_bgra` on a guest: write the same
BGRA input both ways and compare the two NV12 buffers.

## The colour pass program (card #133, first piece)

`src/capture_program.c` assembles two SPIR-V modules
(`include/osvgpu/capture_program.h`): one writes the luma plane and one the
chroma plane. An invocation writes one 32-bit word (four luma bytes, or two U,V
pairs); a workgroup is 4x1x1 invocations. The interface of both is three storage
buffers: binding 0 the source pixels, binding 1 the picture, binding 2 three
words of parameters (source pitch in words, NVENC pitch in bytes, the chroma
plane's first word).

- **Parameters are a storage buffer.** Push constants compile into constant
  buffer 1, and the general profile admits constant buffer 0 alone (it holds the
  buffers' addresses). The first build with push constants was refused for that.
- **The compiler's slot order is the order of first use**, not the binding
  number: slot 0 is binding 2, slot 1 binding 0, slot 2 binding 1. A launch has
  to fill constant buffer 0 from `storage[]` of the compile result.
- **The general profile now also takes `OpShiftRightLogical` by a constant and
  `OpBitwiseAnd`** (they were admitted only for sampling and subgroup shaders).
  Without them no byte can be taken out of a pixel.
- **Sizes:** the width must be a multiple of 16 and the row count even, and the
  luma dispatch must fit 262144 workgroups. 1280x800 and 1920x1080 fit;
  1366x768 and 3840x2160 are refused. 4K needs a larger workgroup. With four
  invocations to a workgroup most of each warp is idle; speed is not measured.
- **Compiled** by the tree's compiler for SM89: luma 1520 bytes of code, chroma
  1952, 24 registers each, within the general launch's 2048 bytes. Chroma has 96
  bytes to spare.

Checks: `test_capture_program` (in `make test`) runs the exact modules in a small
interpreter, every invocation of the dispatch, and compares the whole picture
buffer with `nvenc_in_tile_bgra` for eight sizes from 16x2 to 1920x1080 with an
odd source pitch; it also refuses out-of-bounds accesses and two writes to one
word. `test_capture_program_compile` (`make capture-program-compile-test`, under
Wine with the compiler DLL) compiles both through the general profile and checks
code size and bindings. The interpreter runs the SPIR-V, not the SM89 code the
compiler makes from it: **the native comparison of the GPU's output with
`nvenc_in_tile_bgra` is still the first step on a guest.**

### The pass on the GPU (card #186, 2026-11-30)

**The GPU's NV12 equals `nvenc_in_tile_bgra` byte for byte at both sizes.** Slot
c01, base b0004, signed trial 2026.11.30.6111 from `2d1abfd7` plus the runner
below, built with `OSVGPU_INTERNAL_SPIRV_COMPUTE=1` and
`OSVGPU_INTERNAL_PROCESS_COMPUTE=1` (both default 0), cold boot, one run.

`tests/test_wddm_capture_native.cpp` (`make capture-native-test`) compiles both
modules with the installed trial's compiler and launches them through the general
compute command (47) on a private physical-mode context bound to a process
compute space: code, parameters, source and picture are four allocations, in the
compiler's slot order. The source is the offline test's pattern with a pitch of
width + 5 pixels; the picture and the reference both start filled with `0xa5`.

| Size | Picture bytes | Bytes no longer `0xa5` | Differing from the reference |
| --- | --- | --- | --- |
| 1280x800 | 1536000 | 1530190 | **0** |
| 1920x1080 | 3133440 | 3098665 | **0** |

No device refusal, bugcheck, display event or host Xid; the desktop looked normal
afterwards. Both programs were 1520 and 1952 code bytes with 24 registers.

Not measured: speed. Not shown: a tiled or live desktop surface as the source (the
input is a linear buffer the test filled), the miniport's own capture channel and
escape, which do not exist yet (card #181), or the encoder reading this picture.

### The compiled programs in the miniport sources (card #288, first piece, 2026-12-01, offline only)

The miniport has no shader compiler, so it has to carry the two programs. `src/kmd/osvgpu_wddm_capture_native.inc` holds
their SM89 code (1520 and 1952 bytes), register count (24 each), workgroup size (4x1x1) and constant buffer 0's slot
order (bindings 2, 0, 1 for both). It is generated, not written: `test_capture_program_compile <compiler.dll> --write
<file>`. **No miniport code includes it yet**, so no miniport build changes. The launch itself (the channel, constant
buffer 0, the descriptor for it) is not written.

Without `--write` the same program compares the file with what the compiler makes of the SPIR-V modules: code byte for
byte, size, registers, workgroup size and slot order. **The UMD sweep now runs it** with the compiler it builds from
the tree, so a compiler or `capture_program.c` change that moves the code fails the sweep until the file is made again.
A file with one code bit changed, with the slot order changed and with a register count changed each fail it. What it
cannot show is that this code does the right thing: card #186's guest comparison with `nvenc_in_tile_bgra` was of what
the compiler made then, through the user-mode compile path, on its own build; **the bytes in this file have not run on
a GPU.** The rest of #288 is card #305.

### The capture check and the two launches (card #305, first piece, 2026-12-01, offline only)

`src/kmd/osvgpu_wddm_capture_launch.inc` is what the capture escape will have to do before it touches the hardware.
**No miniport code includes it yet** (the channel and the escape do not exist), no miniport build changes, and nothing
ran on a GPU.

- `osvgpu_capture_check` takes the surface as the miniport records it and the caller's picture: where it starts, how
  large it is, and the **pitch and chroma offset of the encoder's input layout, which it does not assume**. It takes a
  linear BGRA or BGRX surface whose size the programs take (width a multiple of 16, even rows, neither side over
  16384, at most 262144 luma workgroups), whose pitch is a multiple of 4 that holds a row, and whose rows fit its bytes; a picture pitch that is a
  multiple of 64, at least the width and at most 65536; a chroma offset on a 1 KiB tile at or after the end of the
  luma plane; and both planes inside the picture's bytes. It bounds the bytes read and the bytes written by 1 GiB, wants the
  surface address 4-byte and the picture address 256-byte aligned, and refuses a picture that overlaps the surface. It
  returns the three parameter words and the two ranges.
- `osvgpu_capture_build_launch` builds one plane's launch from the carried program through the general compute
  builder (`osvgpu_build_wddm_compute_general`, the builder of command 47). It puts the three buffers in the carried
  slot order, and refuses a parameter buffer that overlaps the picture. The general builder keeps every buffer clear of
  the program and the launch's control page.

**Offline** (`test_capture_program`, in `make test`): the interpreter now runs the SPIR-V with the parameter words
the check returns, and the picture equals `nvenc_in_tile_bgra`'s at the eight sizes of before and in two layouts of the
caller's own (80x34 with pitch 256 and 4096 bytes between the planes; 1280x800 with pitch 1536 and 1024 bytes
between). The check refuses 35 bad surfaces and pictures and writes nothing; for both planes, constant buffer 0 holds
each buffer's address in the slot the carried program names, with the plane's grid, and the whole launch equals the
general builder's for a packet written out by hand; 14 bad launches write nothing. Twelve control reverts (a check
removed, the chroma word taken from the plane size, two bindings swapped) each make the test fail.

**Not shown:** the carried code still has not run on a GPU, and nothing here shows that the launch the builder makes
would run on a channel the miniport owns: command 47 runs it on a process compute context. That the surface stays
mapped during the pass, the order after Present and the caller check are the escape's, which is not written. The
encoder's real pitch and chroma offset were not read here. The rest of #305 is card #324.

### The capture channel's setup (card #324, first piece, 2026-12-01, offline only)

Behind `OSVGPU_INTERNAL_SCREEN_CAPTURE`, default 0. **Nothing calls the setup, and it has not run on a GPU.**

- **The channel.** `osvgpu_wddm_setup_capture_channel` runs the shared compute channel's setup sequence with a state of
  its own (`capture_compute`): a second compute channel in the graphics TSG, its context share and
  `OSVGPU_VAS_H_OBJECT`, with its own channel and compute class objects, USERD, GPFIFO and push pages and virtual
  reservations. **Whether the host accepts a second compute channel in that TSG is not shown.**
- **Handles** (`OSVGPU_CAPTURE_*`, `include/osvgpu/wire.h`): a family of their own, `0xc1de0001` to `0xc1de0007`.
  The compute channel's values below the runtime resources in `0xc1d30000` are all taken, and from `0x21` up that
  family is the resources' (a collision of the legacy shared channel's two page handles with it is card #339);
  assertions keep the capture channel's memory and reservations out of both resource families.
- **`wire.c`.** The four compute encoders for the shared address space (channel, schedule, work token, compute class)
  take the capture channel's handles **only in a build with the switch**, and never mixed with the shared channel's: the
  capture channel takes its own USERD and class object alone. The per-process isolated forms are unchanged. In a default
  build they take exactly the handles they took before; their code differs (two small helpers).
- The setup's `ComputeChannel*Trace` registry values stay the shared channel's: the capture setup does not write them.

**Offline.** `test_wire` is built both ways by `make test`: each of the three fixed handle sets (the shared channel with
either USERD, and the capture's) with each other set's USERD and class, five neighbouring handles, and the isolated
forms. Without the switch the four compute encoders refuse the capture channel, class and USERD handles. `test_wire`
passes the GPFIFO, push and reservation handles (`0xc1de0004` to `07`) to no encoder: the four compute encoders have no
field for them, and the memory, reservation and mapping encoders the setup uses accept them in every build, as before.
`test-wddm-c6-callbacks` with the switch runs the miniport's setup against the replay's host: the eleven calls carry
the capture handles (written out as numbers there), the second call sends nothing, and the shared channel's setup on
the same adapter then leaves the capture state unchanged and uses other pages. In one more case the replay's host fails
the last call the way a broken transport does: **the replay's host itself marks the transport poisoned** there, as the
real exchange does after no reply or a bad one, and the setup then sends nothing more. The case shows no poisoning by
the setup's own code.

**Not done, and needed before anything calls it:** the engine reset and restart paths free and restore the shared
compute channel only; what they, and stop, must do with this channel was not examined. The rest of #324 is card #342.

## The client side

The reference encoder already accepts an input it did not load: `Enc.extInput`,
a GPU address of a picture in NVENC's layout, chroma at `+lumaSz`. The client
allocates one encoder buffer of that size plus the slack its own input gets, asks
the miniport to convert into it, and sets `extInput`.

"Only the bitstream is copied out" also needs a change in
`osvgpu_nvenc_backend.c`. Its `shadows_download` read back every buffer that has
a CPU copy, on each look while it waited, including the encoder's own unused input
buffers. Since card #181's first piece it reads only the semaphore while waiting
(below), and since card #220's first piece the test client has it read only the
status and the bitstream once the semaphore changes (further below). Without that
list it still reads every other buffer with a CPU copy.

### The wait reads the semaphore alone (card #181, first piece, 2026-11-30)

The backend now has `osvgpu_nvenc_wait_on`, and `osvgpu-nvenc-test` names the encoder's semaphore after `enc_open`.
While `enc_wait` polls, only that buffer is read. When it changes, every other buffer with a CPU copy is read and only
then is the caller shown the value seen first, so whatever it reads after the semaphore was read after it; a release
that lands during those reads is found by the next poll. Without a named semaphore (or with one over 64 KiB) every
poll reads everything, as before.

Reading newest first does not read the semaphore first in every configuration: in the reference's `enc.c`, the
two-pass and AV1 buffers are allocated after it. With a named semaphore this does not matter. The comment in
`shadows_download` that said the semaphore is allocated last is corrected (card #220).

**Offline:** `make nvenc-backend-wait-test` (not in `make test`: it needs the reference encoder's headers; run under
Wine) runs the real backend against a fake miniport and engine. It fails when the backend reads everything on every
poll, reads the semaphore again during the full read-back, or shows the new value before the other reads.

**Native, one run that counts:** c04, base b0004 with its release driver 2026.11.30.6000 (no trial: only the client
changed), 60 frames at 1280x800 and at 1920x1080 with `-v`, H.264, QP 28, as the signed-in user. Both:
`NVENC=PASS`, `DECODE=PASS` for 60 of 60 frames, worst luma PSNR 46.33 and 46.32 dB, mean wait per frame 5.98 and
14.42 ms. The backend read 277,405,696 and 475,111,424 bytes, which is 4.62 and 7.92 MB a frame; one read of every
buffer with a CPU copy is 4.45 and 7.64 MB. So the run read little more than one full read-back a frame, where the
old backend did one at every poll (by its code; it was not run for comparison, and no speed claim is made). No
minidump, bugcheck, display 4101 or application fault, and no host Xid. An earlier session failed before reaching
the encoder: on its one boot the device was at Code 43 with the release driver ("adapter not found"). Its start
traces were not read, and the cause is unknown; the same kind of boot, after a different reset, gave Code 0 in the run
above (#221).

Not covered: AV1, HEVC, two-pass and more than one frame in flight natively; `Enc.extInput` and everything of the
miniport's capture channel and escape, which still do not exist.

### Only the status and the bitstream are read back (card #220, first piece, 2026-11-30)

`osvgpu_nvenc_read_results` names the buffers that are read once the named semaphore changes, in order, each either
whole or from its start to a length that is asked for after the entries before it have been read. `osvgpu-nvenc-test`
names each frame slot's status buffer and then its bitstream buffer, up to `bitstream_start_pos +
total_bit_count / 8` from that status. With the list in place the caller must read nothing else the engine writes, and
nothing past the length asked for: those CPU copies are stale. It must also not write a buffer the engine writes unless
that buffer is named whole, because writes go up in 64 KiB pieces of the CPU copy. The list is empty after `rm_open`.
Everything is read, as before, when the list is empty, has more than 16 entries or names a buffer without a CPU copy.
`-a` makes the test client name no list.

The list is right for the H.264 path of this test client only. By the reference's `enc.c`, the CPU there reads the
status and that many bitstream bytes after `enc_wait`; it writes the input and the picture setup, which the engine does
not write, and clears the status before each frame, which is named whole. HEVC with AQ also writes `rcdata`, and AV1
reads tile statistics from the status and tiles from the bitstream, so neither is covered by this list.

**Offline:** `make nvenc-backend-wait-test` now also checks which buffers are read, in what order and how far; a length
past the end of the buffer and a length of zero; that the list is copied; and the fallbacks. Seven changes to the
backend each make it fail: ignoring the list, not limiting the length to the buffer, skipping an unknown entry instead
of reading everything, asking every length before the first read, accepting 17 entries, reading the semaphore again
when it is listed, and keeping the caller's pointer instead of a copy.

**Native, one session:** c02, base b0004 with its release driver 2026.11.30.6000 (no trial: only the client changed),
reset and then started; the first start's domain went off during boot and the second start reached Code 0. As the
signed-in user, at each size in this order: the old client (a clean copy of `65c89e37`), the new client, and the new
client with `-a`; 60 frames each, `-v`, H.264, QP 28, one run each. All six exited 0 with `NVENC=PASS` and
`DECODE=PASS` for 60 of 60 frames, worst luma PSNR 46.33 dB at 1280x800 and 46.32 dB at 1920x1080. At each size the
three streams are the same file by SHA-256 (1,228,930 bytes at 1280x800, 2,454,450 at 1920x1080). The client's frames
are a generated pattern, not the desktop.

| | bytes read, 60 frames, 1280x800 | 1920x1080 | mean ms a frame, 1280x800 | 1920x1080 |
|---|---|---|---|---|
| old client | 276,664,320 | 476,434,432 | 6.79 | 15.21 |
| new client | 15,200,356 | 22,934,419 | 4.22 | 6.46 |
| new client, `-a` | 278,564,864 | 476,725,248 | 7.11 | 13.02 |

Bytes written did not change (67,551,232 and 130,990,080). The times are the reference's own `fr.ms`, from just before
its submit to the end of its wait, so they include the backend's upload and read-back. They are single runs in one
fixed order: `-a` and the old client read about the same amount and differed by up to 2.2 ms, and no speed figure
should be taken from them. A 64 KiB status a frame and the stream make up about 5.2 MB and 6.4 MB of the new client's
reads. Reads were not counted by buffer; by the code, the rest is the 4 KiB semaphore, read on each poll. Afterwards: Code 0, no minidump, `MEMORY.DMP`, bugcheck, display 4101 or application fault, a clean shutdown, and
no `NVRM: Xid` in the host journal for the window.

Not covered: AV1, HEVC, two-pass and more than one frame in flight natively; desktop pictures; `Enc.extInput` and the
miniport's capture channel and escape, which still do not exist. The raw input still goes from the CPU to the engine.

### The encoder reads a picture from a buffer of the client's own (card #261, first piece, 2026-12-01)

**Change** (the test client only; no driver or backend change). `osvgpu-nvenc-test -x` allocates one buffer through the
backend's `rm_mem_alloc`, as large as one of the encoder's input buffers with the same 64 KiB of slack, tiles each
picture into it as `enc_load_nv12` does, and sets `Enc.extInput` to its GPU address. By the reference's `enc.c`, the
H.264 submit then takes the current picture's address, and the chroma's at `+lumaSz`, from `extInput`. `enc_load_nv12`
is not called, so no picture goes into the encoder's own input buffer. This is the client half of the plan above. **The
CPU still writes every picture**, into this buffer.

**Native, one session:** slot c04, round r0009, base b0004 with its release driver 2026.11.30.6000 (no trial: only the
client changed). The child was reset and started; the first start ended by itself after about three seconds and the
second reached the desktop with Code 0. As the signed-in user, at each size the normal path and then `-x`, 60 frames
each, `-v`, H.264, QP 28, one run each. All four exited 0 with `NVENC=PASS` and `DECODE=PASS` for 60 of 60 frames,
worst luma PSNR 46.33 dB at 1280x800 and 46.32 dB at 1920x1080. **At each size the two streams are the same file** by
SHA-256, hashed in the guest and again on a copy on the host: `04069e14…` (1,228,930 bytes) and `4fcfc22b…`
(2,454,450 bytes), the two values #220's run gave. In the `-x` run the only buffer the client put pictures into is its
own, and the decoded frames are compared with those pictures, so the encoder read them from there. Bytes written to
the miniport were the same in both modes (67,551,232 and 130,990,080). One run each says nothing about speed.

Health: Code 0 at every check, 0 minidumps, no memory dump, no bugcheck, display 4101 or application error, and no
display or TDR event listed. Each check, the first one before any client ran, counted 2 unexpected-shutdown events (41
or 6008) since boot; their text was not read before the child was reset. In #96's saved events from an earlier b0004
child (c02), after the same kind of early stop, the restarted boot logged a 41 and a 6008, and the 6008 names the
shutdown at 2:07:02 PM on 11/30, during the b0004 base build; these two are most likely that pair, inherited from the
base, but this run does not show it. Host `journalctl -k` over the session (15:02:40 to 15:06:11): 18 kernel lines, no
`NVRM: Xid` (the 16:25 control search finds that day's Xid 31). Afterwards the child was reset to b0004 and c04 was
shut off.

**Not shown:** a picture written by the GPU (the colour pass) into such a buffer; the miniport's capture channel and
escape, which still do not exist; desktop pictures; HEVC, AV1, two-pass or more than one frame in flight (`-x` takes
one frame in flight and 8-bit input only). So the card's goal, live desktop frames with no raw-frame CPU copy, is not
met.

## Access

A capture escape hands the desktop to whoever may call it. It stays behind a
default-off build switch. Note that the existing encoder escapes already accept
any method stream from any process (`nvenc-todo.md`, "Bound and validate
submitted method segments"), so a process that learned the primary's GPU address
could already point the engine at it. Both need a caller check before any of this
is on by default (card #127).

## Reset, restart, stop and power transitions (card #342, first piece, 2026-12-01)

What these paths do with the capture channel, which #324's first piece left unexamined. Read at `a5e82699`. Nothing
calls the channel's setup yet. **Test and note only; no driver change, and nothing ran on a GPU or guest.**

**What the code does, with `OSVGPU_INTERNAL_SCREEN_CAPTURE=1`:**

- `ResetEngine` and `ResetFromTimeout` (`osvgpu_wddm_reset_scheduled_queue`, under `escape_mutex`) free at most one
  channel: that of the packet at the head of the scheduler's queue, and only if the packet has not completed. No capture
  work goes through that queue, so this is never the capture channel.
- `RestartFromTimeout` (under `escape_mutex`) sets up the graphics channel again, or the 2D state on it, and the shared
  compute channel if the reset freed that one. Nothing else.
- `StopDevice` and `RemoveDevice` send the host no `FREE`, nor does anything they call, so they free no compute
  channel. The only frees that name a channel are the reset's and the one in the teardown of a process's channel.
  `osvgpu_wddm_free_unpublished` frees only the message page and the RPC rings, so a channel's pages are kept.
- `SetPowerState` changes no channel state.

So the capture channel gets what the shared compute channel gets when it does not hold the head: nothing.

**Pinned** in `test-wddm-c6-callbacks` with the switch: each run now ends with one `ResetEngine` of a graphics head that
never completes, beside a ready capture channel whose state and three pages must come through unchanged. The scheduler
stall matrix (`OSVGPU_C6_SCHEDULER_STALLS`, not part of the standard run) checks the same after each case: 198 cases
with graphics and copy heads, and 66 with compute heads (`OSVGPU_C6_SCHEDULER_COMPUTE`, SPIR-V compute and submit on).
The test writes that channel state itself; it does not come from the setup. The host is the replay's mock.

Controls, each one change to a copy of `wddm.c`, run with the switch:

| Change | Replay before this card | Replay now (default run) |
| --- | --- | --- |
| the reset sets the capture channel's stage to 0 | passes | fails at the state comparison |
| freeing the graphics channel also takes the capture channel back to stage 5 | passes | fails at the state comparison |
| the restart clears the capture push page | passes | fails at the page bytes |

**What the launch path will have to do** (conclusions from the code; none of it is built or tested):

- **Hold `escape_mutex` from writing the push buffer until it has seen the completion.** Reset and restart take that
  mutex, so neither runs in the middle of a launch. They also wait behind it, so the wait has to be short and bounded.
  `osvgpu_wddm_nvenc_submit`, which the card names as the model, returns right after the doorbell and does not wait.
- **Handle its own timeout.** No reset path frees the capture channel. A launch that has not completed may still write
  the caller's picture buffer. Until a `FREE` of the channel (parent: the graphics channel group) succeeds, the buffers
  it uses have to be kept; as `osvgpu_wddm_quiesce_scheduled_channel` says of its channels, a failed `FREE` proves
  nothing has stopped. Refusing every later capture and keeping the buffers is the other choice.
- If capture work were ever queued on the scheduler instead, the quiesce step would free the capture channel as it frees
  any compute channel, but the restart would not set it up again: it restores only the shared one.

**Not known:** whether on the real host a channel in the graphics channel group still runs after a reset freed another
channel in it, or after the host's own channel recovery. The miniport already leaves the shared compute channel in
place when it frees the graphics channel. That was not checked on a guest here, and a first guest run of the capture
channel has to watch for it. Whether Windows can call `StopDevice` while an escape is running was not examined.
