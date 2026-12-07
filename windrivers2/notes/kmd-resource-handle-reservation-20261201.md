# Fixed and resource handles in the 0xc1d30000 and 0xc1d90000 families (#339)

#339's work, up to "Limits", was offline: it ran nothing on a guest. A later guest run is in the last section (#357).

## The overlap

A resource's memory handle is `0xc1d30000 | suffix` and its reservation handle
is `0xc1d90000 | suffix`. The allocator
(`osvgpu_wddm_reserve_resource_handle`) gave suffixes from `0x21` upward.
Without SPIR-V compute (`OSVGPU_INTERNAL_SPIRV_COMPUTE=0`, the Makefile
default), `osvgpu_wddm_setup_compute_channel` named the shared channel's GPFIFO
and push memory `0xc1d30021` and `0xc1d30022`: the memory handles of the first
two suffixes a new allocator gives.

Before commit `46726ebc`, `wire.h` gave the compute channel `0xc1d30020` to
`0xc1d30022`, and resource suffixes already started at `0x21`. That commit moved
the SPIR-V compute handles below the allocator's base and kept the old GPFIFO
and push values, as literals, for the path without SPIR-V compute. It also used
the base's new name in three places where a fence word's offset from a graphics
semaphore had been a plain `0x20u`.

## The change

- `OSVGPU_RUNTIME_RESOURCE_HANDLE_BASE` is `0x22`, the highest suffix a fixed
  handle has, so the allocator starts at `0x23`. It has 65,501 suffixes (65,503
  before). The change is the same with and without SPIR-V compute.
- The channel's handles keep their values. The two literals are now
  `OSVGPU_COMPUTE_LEGACY_GPFIFO_H_MEMORY` and
  `OSVGPU_COMPUTE_LEGACY_PUSH_H_MEMORY` in `wire.h`.
- Those three fence word offsets are plain `0x20u` again, as other uses of the
  offset in `wddm.c` are. Their value does not change.
- `wddm.c` has a `C_ASSERT` for each of the 62 fixed handles `wire.h` defines in
  the two families: the suffix is at or below the base. A new fixed handle above
  the base stops the miniport build once it is listed.

## Checks

- `tests/host/test_wddm_resource_handles.c` (part of `make test` and `make test-c`):
  - every define under `include/osvgpu/` with a value in either family has its
    line in that list;
  - `wddm.c` and the `src/kmd/osvgpu_wddm_*` files spell no handle of either
    family as a number other than the two family bases (comments are ignored);
  - its stand-in host holds all 62 fixed handles while the real allocate and
    free paths run 200,000 cycles and then fill every suffix. It refuses a
    handle it holds. With the base back at `0x20`, the test stops on that
    refusal.
- The compute replay (`test-wddm-c6-callbacks`): after the real shared channel
  setup, it takes every suffix a new allocator can give and compares both
  handles of each with the five the channel names. It prints the channel's
  GPFIFO and push handles. It fails on the unchanged `wddm.c` and `wire.h`, and
  on the changed ones with the base at `0x20` and the compile-time assertion
  disabled.

## Limits

- #339 did not show what the real host does with a second allocation of a live
  handle; the stand-in host's refusal is a model of it. One earlier run record,
  of one order, is in the last section.
- The checks cover the two families resources allocate from. Other handle
  families were not audited.
- The number check reads handles spelled `0xc1d3....` or `0xc1d9....`. A handle
  computed from a family base plus a number, or from another constant, would
  pass it.
- `src/kmd/osvgpu.c` (the `osvgpu.sys` target, not the WDDM miniport) writes
  `0xc1d30001` to `0xc1d30003` as numbers. They are at or below the base; the
  number check does not read that file.

## A default build on a guest (card #357, 2026-12-01)

**One run on c04.** Trial 2026.11.30.6419: `7b94af43` (clean tree, which has #339's merge `489e240a`), default
switches; the miniport compiles carry `OSVGPU_INTERNAL_SPIRV_COMPUTE=0`. Round r0009, one boot after the install boot:
`test_d3d11_byte_textures --filter`, the private compute probe (`tests/test_wddm_compute_native.cpp`, given the 80-byte
image of `wddm_compute_store_profile.h`) twice, then the D3D11 test again.

- The adapter showed Code 0. That the desktop came up was judged by a running `explorer` process and by the tests
  running as the signed-in user through an interactive scheduled task; no picture of the console was taken. The D3D11 test passed both times (34 checks, 0 failures, against WARP).
- Each probe run: the compute-prepare `D3DKMTRender` returned `0xC00000BB` (`STATUS_NOT_SUPPORTED`) and the control
  with an empty allocation list `0xC000000D`. By the code, a default build gives `0xC00000BB` on this path only after
  the packet and its two allocations have passed the checks and `osvgpu_wddm_setup_compute_channel` has returned
  success; nothing found in the setup returns that status itself. The probe prints `WDDM_PROBE=FAIL` and exits 1, as
  expected: a default build sets the channel up and then refuses the launch. The second run finds the channel set up.
  The driver writes no registry trace on this path, so the status is the guest's only record of the setup.
- Host: the vGPU manager's log from 18:39:15 to 18:44:15 has three c04 worker processes, one for each start. None
  logged a `VGPU message ... failed` line. Each logged the same three fail or error lines in the second its vGPU
  started. `journalctl -k` over the same window has 28 lines (header not counted) and
  no Xid; the control window 2026-11-30 16:25:00 to 16:26:00 has 3016 lines and one Xid 31. A live `journalctl -k -f`
  watch ran in both boots. No bugcheck, dump, display event 4101 or application fault in the guest after any step.
- Three starts: the first after reset 55 ended during boot (18:39:29 to 18:39:35); the script saw the domain off,
  waited at most 30 s for the first `child start` command to return, and started a second one at 18:40:05, which came
  up; the measurement boot's one start at 18:41:37 came up. c04 was reset before and after (resets 55 and 56) and is
  shut off (`virsh domstate`).

**Not shown by this run:** the resource handles the guest used (nothing reports them; that they start at `0x23` is the
source's), a compute launch, or the old base failing on this build: no build without #339 was run.

**An earlier record of the refusal.** Card F02-05 of an earlier sprint (2026-11-27, trial 369, c04; its handoff and
logs are in the qualification queue under `goal3/F02-05-compute-handle-collision`) saw the compute-prepare Render
return `0xC0000001`, with the empty-list control at `0xC000000D`. The c04 vGPU worker logged `VGPU message 4 failed,
result code: 0x19`, and the request it dumped names memory handle `0xc1d30022`, the channel's push page then, which the
resource allocator, then starting at `0x21`, also gave out. That is one order only (the refused allocation was the channel's). Neither its handoff nor its
logs show that a resource still held that handle when the host refused: that this was a duplicate-handle refusal is
F02-05's diagnosis. Its handoff also reports trial 370, with the three fixed handles moved to `0xc1d3001d`–`0xc1d3001f`;
that run's logs show the same render returning 0 and no `VGPU message ... failed` line. It does not
show what the guest or the shared transport could do afterwards.
