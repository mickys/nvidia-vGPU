# What ClearRenderTargetView stores in an RGBA8 target (card #238), 2026-12-01

**No driver change.** The one-step differences from WARP that card #211 found are
within the conversion tolerance Direct3D gives, as read below. The vGPU does not
always store the nearest byte; the furthest it was seen to go is 0.562241 of a
step from the exact value.

## The rule

[Direct3D 11.3 functional specification](https://microsoft.github.io/DirectX-Specs/d3d/archive/D3D11_3_FunctionalSpec.htm):

- 3.2.3.6, FLOAT -> UNORM: NaN gives 0; the value is clamped to [0, 1] and
  multiplied by 2^n-1; to convert to an integer, add 0.5 and drop the fraction.
  "This conversion is permitted tolerance of 0.6f ULP (on the integer side)."
  The SDK's `d3d11.h` has `D3D11_FLOAT32_TO_INTEGER_TOLERANCE_IN_ULP` as `0.6f`.
- 5.2.3.1, clears: "The floating point values passed in through the DDI must be
  converted to the fully qualified format type of the View desired to be
  cleared." and "The standard type conversion rules(3.2) indicate how to convert
  to most values".

**My reading:** 5.2.3.1 does not name 3.2.3.6 or repeat the tolerance. I take
its link to 3.2 to bring 3.2.3.6, tolerance included, to a clear of a UNORM
view, and "on the integer side" to mean that the stored byte may be at most 0.6
from the value times 255, computed exactly.

## What ran

`tests/test_d3d11_unorm_clear.cpp` (`make d3d11-unorm-clear-test`) clears
`R8G8B8A8_UNORM` targets on the vGPU and on WARP, reads them back and judges
every byte against the exact value of the 32-bit float times 255 (a double holds
it exactly). `--self-test` checks the judging and the search below without a
device, including conversions that must be refused.

Slot c03, base b0004, signed trial 2026.11.30.6317 (default switches, source
recorded by the trial script: `main` at `27906a58` plus only this test),
installed once. Two sessions, each one boot with the trial installed and under a
live `journalctl -k -f` watch on the host. The first ran the test as it was
before the switch-point search was added; its card-colour and sweep lines are the
same as the second's. The second ran the whole test, with the same installed
driver, and the numbers here are from it: its result line is `PASS checks=16
failures=0` (the guest job script did not record the exit code). Both sessions
read device problem none, no minidump, no bugcheck event and no application
error, with no display event; the host's kernel journal over the whole use of
the slot had no `NVRM: Xid`. No memory pressure.

## Card #211's colour

`(37/255, 0.9, 0.1, 211/255)`. The numbers of differing bytes are the ones #211
reported (4,000 of 8,000 and 263,682 of 527,364). **Every differing byte is
green or blue, one in each texel for each of the two channels:**

| channel | float times 255 | vGPU | WARP | vGPU off by | WARP off by |
| --- | --- | --- | --- | --- | --- |
| red | 37.000001594 | 37 | 37 | 0.000001594 | 0.000001594 |
| green (0.9) | 229.499993920 | 229 | 230 | 0.499993920 | 0.500006080 |
| blue (0.1) | 25.500000380 | 25 | 26 | 0.500000380 | 0.499999620 |
| alpha | 211.000002623 | 211 | 211 | 0.000002623 | 0.000002623 |

For green the vGPU's byte is the nearest one and WARP's is not; for blue it is
the other way round. All four bytes, on both, are allowed.

## Sweep

2,052 values, each given to all four channels of a 4 by 4 target. On both
devices every clear filled the target with one texel, the four channels stored
the same byte, and **no byte was further than 0.6 from the exact value**.

| set | values | values where vGPU and WARP differ |
| --- | --- | --- |
| k/255, k = 0..255 | 256 | 0 |
| the float nearest (k+0.5)/255 and its two neighbours | 765 | 381 |
| (k+0.35)/255 and (k+0.65)/255, where one byte is allowed | 510 | 0 |
| pseudo-random in [0, 1) | 512 | 13 |
| NaN, infinities, below 0, above 1, -0, a denormal | 9 | 0 |

The largest error in the sweep was 0.549923 (vGPU) and 0.500008 (WARP). The test
prints every value where the two differ, with both errors.

## Where the stored byte changes

For each k from 0 to 254 the test bisects between (k+0.35)/255 and (k+0.65)/255
to the two neighbouring floats where the stored byte goes from k to k+1. All 255
steps were found on both.

| | the first float that stores k+1, times 255, minus k | largest error at a step |
| --- | --- | --- |
| vGPU | 0.500244 to 0.562256 | 0.562241 |
| WARP | 0.499992 to 0.500023 | 0.500008 |

**What this bounds.** If a larger value never stores a smaller byte, no float in
[0, 1] is further from its byte than the worse side of these steps, so every one
is within 0.6. That order was checked over the values cleared (5,719 distinct
ones on the vGPU, 5,422 on WARP, sweep and search together) and held. **It is
assumed, not shown, for the floats that were not cleared.** Values outside [0, 1]
were checked only at the nine special values.

On the vGPU the first float that stores k+1 had at least 12 low zero bits at all
255 steps. That would fit the value losing precision before it is converted, but
nothing here shows how the hardware converts. The driver passes the
application's float bits to the 3D engine's clear
(`encode_color_clear_rect`, `src/wire.c`).

## Not covered

- Other formats: BGRA8, R8, A8, 10:10:10:2 and 16-bit UNORM targets; sRGB views
  (for those the driver converts the colour on the CPU first); 4x targets.
- What a pixel shader's output or a blend stores (the ROP's conversion).
- Other hardware or Microsoft's drivers on hardware. WARP is a second
  implementation, not the rule.
- One trial, one slot, one run of the whole test.
