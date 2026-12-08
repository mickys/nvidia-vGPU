# Shell hang with OSVGPU as the only display (2026-11-29, card #15)

With the emulated VGA disabled, the taskbar never answered and Start did not
open, while DWM kept one process and no fault was logged.

## Cause

Direct2D draws DWM's content with a sampler that has **border addressing and a
transparent black border**: `MIN_MAG_LINEAR_MIP_POINT`, `BORDER` on U and V,
`CLAMP` on W. The sampler encoder accepted only wrap, mirror and clamp, so
`osvgpu_draw_textures` refused every draw that bound it
(`DXGI_ERROR_UNSUPPORTED`). The UMD reported each refusal as
`pfnSetErrorCb(D3DDDIERR_DEVICEREMOVED)`. DWM then made a new device and reached
the same draw again.

How it was found, all on guest `c01`:

| Trial | Tree | Result |
|---|---|---|
| 5104 | main `de55223b` | OSVGPU only, one cold boot: taskbar 0/176, `dwm` and `explorer` at 60-75 % of a vCPU. Stack samples: the busy thread of each was building D3D11 devices, shaders and allocations over and over |
| 5105 | + DDI trace | `dwm`: `Draw` returns 0x887a0004, then `SetErrorCb(0x88760870)`, then a new device; 7 times in 48 s after the VGA was disabled in a running session, and once in a startup with both adapters. Each time after 4 good draws |
| 5106 | + file and line at every refusal | line 215 of `osvgpu_umd_draw.inc` at `de55223b`: the sampler check |
| 5107 | + the refused sampler's description, with the new refusal policy | 8 refused draws in `dwm`'s startup, all PS sampler slot 0 with the description above, none NULL or foreign. `dwm` made no new device after them and 68 later draws succeeded |

That the same refusal drove `explorer`'s loop was not traced. In the traces
`explorer` re-created no device. With the fix below it idled at about 0 % CPU in
boots 2 and 3; its stacks were not sampled again.

## Fix

1. **Border addressing.** `osvgpu_sampler_header` accepts address mode 4. It
   encodes selector 3, which reads the border colour from descriptor words 4-7.
   The draw packet has no colour, so those words stay zero and the UMD admits
   `BORDER` only with an all-zero border colour. The miniport validates packets
   with the same function, so the `.sys` changes too. The miniport's SPIR-V path
   clamps before calling the function and sets the selector itself; it behaves
   as before.
2. **A refused draw no longer removes the device.** For errors from a draw the
   WDK says "The only error a driver should encounter is
   D3DDDIERR_DEVICEREMOVED" and that the runtime treats any other code as
   critical ([pfnDraw](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3d10umddi/nc-d3d10umddi-pfnd3d10ddi_draw),
   [handling errors](https://learn.microsoft.com/en-us/windows-hardware/drivers/display/handling-errors)).
   So a draw cannot say "unsupported". Reporting removal when the device is fine
   makes the application rebuild everything and meet the same state again. A
   `DXGI_ERROR_UNSUPPORTED` refusal with no retained submission now drops the
   draw, counts it and writes one debugger message per device. Every other
   failure still removes the device, including a retained submission that can no
   longer be sent. **The cost: unsupported state now shows as missing content
   instead of a device error.** Draw, DrawIndexed and the instanced and
   indirect forms share this path.
3. In `DDI_TRACE` builds the refusals in `osvgpu_draw_textures` and the material
   checks after it now log their source line, like the other draw checks.

## Offline tests

Both new checks failed before their change.

- `test_umd_draw` (Wine): the DWM sampler is admitted; each non-zero border
  colour component is refused; a border sampler reaches the packet; refused
  Draw, DrawIndexed and DrawInstanced call no error callback and the same device
  draws again; a failed or unsendable submission still reports removal.
- `test_texture`: address mode 4 gives selector 3 with words 4-7 zero; 5 is
  refused.
- `make test` passes. Other Wine fixtures were not run. The 32-bit UMD was not
  built (the i686 compiler is damaged on the build machine).

## Native results

Signed trial 2026.11.29.5108 (this change on `2fc16f75`; main has since gained
only documentation and measurement tools). Child `c01`, base `b0003`. No
bugcheck, and no NVRM Xid on the host.

**Border sampling readback.** `osvgpu-d3d10-texture-test` has two new cases,
`point-border` and `d2d-border` (DWM's filter), shifted by half a texture so one
quadrant reads texels and the rest the border. As the logged-on user, after a
cold boot: `--matrix` 9/9 and `--bgra-immutable-updates` 11/11 cases, every one
with 0 wrong pixels of 1024. Shaders were compiled in the guest from
`tests/shaders/textured-draw.hlsl`.

In the boot where the driver had just been hot-installed, this test and
`osvgpu-d3d10-clear-test` both failed `D3D10CreateDevice` with 0x887a0020; both
passed after a cold boot. The cause was not examined.

**Three cold boots with OSVGPU as the only display**, probed with
the legacy desktop baseline probe (taskbar `WM_NULL`, 1 s limit; eight
Start open/close cycles):

| | boot 1 | boot 2 | boot 3 |
|---|---:|---:|---:|
| taskbar answered, all under 250 ms | 276/276 | 289/289 | 289/289 |
| Start opened | 8/8 | 8/8 | 8/8 |
| Start latency p50 / max, ms | 129 / 306 | 31 / 47 | 33 / 48 |
| DWM exits | 0 | 0 | 0 |
| idle: `dwm` / `explorer`, % of one vCPU | 33 / 62 | 0 / 0 | 0 / 0 |
| idle: guest CPU, % | 54 | 15 | 20 |
| window drag: DWM presents/s | 6.9 | 13.7 | 13.7 |

## What these runs do not show

- **Boot 1's idle CPU.** It was the first boot after the VGA was disabled;
  boots 2 and 3 settled. What `dwm` and `explorer` did then was not sampled, so a
  slower form of the loop is not ruled out for that boot.
- `d3d10warp.dll` was loaded in `dwm` next to our UMD in all three boots. Whether
  DWM renders anything with it was not examined.
- One `LogonUI.exe` `Windows.UI.Xaml.dll` c000027b fault in each boot (#38), and
  one in `TextInputHost.exe` in boot 1.
- DWM's present rate during a drag is still well below #1's control without the
  vGPU (45.7/s, one boot, different conditions).
- Border colours other than transparent black, `MIRROR_ONCE`, a NULL sampler (a
  legal D3D state meaning the default sampler) and an SRV slot the shader
  declares but nothing is bound to are still refused; such draws are now dropped.
- Three boots on one slot. No long soak.

The managed tests named desktop-baseline-watch and desktop-baseline-load emit
desktop JSONL in their stdout evidence. The system-sampler test emits process
and counter JSONL from the SYSTEM session. The desktop baseline collector
accepts those JSONL streams.
