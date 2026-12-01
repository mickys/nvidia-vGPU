# `make test` and `OSVGPU_INTERNAL_D3D9_HAL=1` (card #341, 2026-12-01)

Offline only.

## What was wrong
`make -n test` printed the same commands with the switch off and on, so a "`make test` HAL 0 and 1" pair was one run
twice.

## What the switch can change
At `de5ed9b0`, `make test` was run with a stand-in for `CC` that preprocessed every source of every compile it was
given, with the switch at 0 and at 1 (the compiles started by the Python tests included). The text differed for the
sources of five programs: `test_texture`, `test_draw`, `test_draw_batch`, `test_draw_bgra8_4x` and the one
`tests/test_sampler_lod.py` builds. All come through `include/osvgpu/texture.h`. `test_d3d9_opaque_view` sets the switch
to 1 in its own source. Every other compile preprocessed to the same text. Forcing the switch to 1 in all compiles,
`make test` passed.

## Now
The five take the value `make` was run with (`HOST_TEST_SWITCH`). The four programs `make` builds also depend on
`host-test-switch.config`, so running again in the same `BUILD` directory with the other value rebuilds them; without it
the second run reuses the first one's programs. `test_texture` now checks that the B8G8R8X8 view of a BGRA8 surface is
refused with the switch off and made with it on, and prints which. Nothing else asserts anything new.

With the same comparison after the change, on `5bf6af3f`, no compile that lacks the switch on its command line depends
on it (`test_d3d9_opaque_view` apart). A new source in `make test` that depends on the switch would not get it by itself:
nothing checks for that.

**So "`make test` HAL 0 and 1" is two different runs for these five programs only.** Today only `test_texture`'s new
check runs switched code: the switch adds one B8G8R8X8-view branch to `texture.h`, and with a trap in its body, at 1,
`test_texture` alone stops, and nothing stops with that check removed. The other four programs compile the branch and
never enter it. The rest of `make test` is the same in both. The driver, the miniport and the Windows-built tests get
their HAL=1 coverage from the UMD sweep and the Wine replays, as before.

## Audit of earlier reviews
The card names the reviews of five cards that listed "`make test` HAL 0/1". In each, the HAL=1 `make test` run was the
default run again: it showed nothing about the switch, and the switched-on forms of the five programs above were not
built or run by it. This is from the review comments on the board, not from rerunning those trees.

| Card | HAL=1 coverage the same comment lists besides `make test` |
| --- | --- |
| #277 | UMD sweep 38 of 38; the user-mode DLL, with the 11.0 DDI switch on, built with HAL=1 |
| #293 | UMD sweep 38 of 38 |
| #302 | UMD sweep 38 of 38; miniport build; the callback, stop and present-pitch replays |
| #304 | first review: UMD sweep 38 of 38 (it lists the replays without saying at which values). Second review: note only; no `make test`, UMD sweep or replay checks (it built a print-and-exit copy of the callback replay seven times and ran it to read the feature words) |
| #309 | UMD sweep 38 of 38; the later review of its v2 already counts `make test` once |
