# Fixed and resource handles in the 0xc1d30000 and 0xc1d90000 families (#339)

Offline work: nothing here was run on a guest, and no host refusal was observed.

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

- `tests/test_wddm_resource_handles.py` (part of `make test`):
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

- What the real host does with a second allocation of a live handle is not
  shown, in either order. The stand-in host's refusal is a model of it.
- The checks cover the two families resources allocate from. Other handle
  families were not audited.
- The number check reads handles spelled `0xc1d3....` or `0xc1d9....`. A handle
  computed from a family base plus a number, or from another constant, would
  pass it.
- `src/kmd/osvgpu.c` (the `osvgpu.sys` target, not the WDDM miniport) writes
  `0xc1d30001` to `0xc1d30003` as numbers. They are at or below the base; the
  number check does not read that file.
