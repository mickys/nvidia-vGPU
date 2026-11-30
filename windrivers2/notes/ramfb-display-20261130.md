# One display: a boot framebuffer and the vGPU's own output, no emulated VGA (card #111, 2026-11-30)

Trial on slot `c04` only. **The desktop does not reach VNC**, so c04 was put back
to its normal definition, and the default is unchanged.

| Stage on VNC, no emulated VGA | Result |
| --- | --- |
| Firmware | **Shows** (TianoCore, 800x600) |
| Windows boot | **Shows** (boot manager text and the spinner) |
| Windows desktop with our driver | **Does not show.** VNC keeps the last boot picture, with the release driver and with current `main` |
| Fallback: our device disabled, then a cold boot | **Shows** the full desktop at 800x600, drawn with WARP |

## The definition

```
vgpu-rounds slot display c04 ramfb     # or vga, the default
```

It redefines that one shut-off slot and keeps its UUID. Compared with the
default, two things change: `<video><model type='none'/></video>`, and the mdev
`<hostdev … display='on' ramfb='on'>` instead of `display='off'`. VNC is
unchanged. It is not stored: `slot define` goes back to `vga`. Plain
`slot define N` was not usable for this, because it redefines every slot up to
`cN`. With the default, the XML for c04 built from the host's configuration is
byte-identical to what the tool built before this change.

libvirt 7.0.0 on `edi` accepted it, and QEMU 11.1.2 ran
`-device vfio-pci-nohotplug,…,display=on,…,ramfb=on`.

**The copy of the tool installed on `edi` was not replaced** and has no
`slot display`. For the trial the new version was piped into the host's
Python (`ssh edi 'python3 - --root /mnt/vgpu slot display c04 ramfb' <
tools/vgpu_rounds.py`). Resetting, starting and stopping used the installed copy.
Afterwards `slot display c04 vga` restored it, and `virsh dumpxml --inactive` was
byte-identical to the dump taken before the trial.

## The first boot ends itself

On both runs, the first cold start after `child reset` (NVRAM taken from the
base, made under the VGA definition) ended on its own (after 4 seconds the first
time, within 20 the second): the guest reset, and these domains end instead of rebooting (`on_reboot` is `destroy`). The
second cold start, which keeps that NVRAM, worked, and so did later ones. That
the firmware restarts once after the hardware change is the likely reading; it
was not shown. `child reset --start` does not retry, so with this definition its
first start fails.

## What Windows sees

One display adapter, our vGPU, and one monitor, `Generic Monitor (OSVGPU 800x6)`.
No Microsoft Basic Display Adapter, which the VGA definition has.

| Driver | Mode | DWM |
| --- | --- | --- |
| Release 2026.11.27.357 (base `b0003`) | 800x600 | **crash loop**: 26 `Application Error` events for `dwm.exe` in about two minutes, all `dwmcore.dll+0x2386e6`, exception `0x889800b3`; the two processes inspected had WARP loaded and no `osvgpu-wddm-umd.dll` |
| Trial 2026.11.29.5514, `main` at `1caac368` (D3D9 HAL switch on) | 1024x768 | one `dwm.exe` with `osvgpu-wddm-umd.dll` loaded, no application error |

With the trial, a capture taken inside the logged-on session showed the whole
desktop, composed on the vGPU, while VNC at the same time still showed the
800x600 boot picture. **So with current `main`, composition works and only the
way to VNC is missing.** With the release driver, DWM fails as well. Which change
since that release fixed it was not looked for. Earlier runs with the emulated
VGA only disabled inside the guest (`g03-only-display-drag-20261130.md`) used
newer trials and saw no DWM fault.

## Why VNC stays on the boot picture

**The driver shows nothing to anyone.** Its output is virtual
(`osvgpu_wddm_modes.inc`: "Nothing is scanned out").
`DxgkDdiSetVidPnSourceAddress` records the primary for a software raster clock;
it programs no display and sends the host nothing about it. The miniport also
never calls `DxgkCbAcquirePostDisplayOwnership`, and its
`StopDeviceAndReleasePostDisplayOwnership` returns `STATUS_NOT_SUPPORTED`, so it
does not use the boot framebuffer either. Once Windows hands the display to our
driver, nothing draws into that buffer any more.

**Whether the host answers the plane query:** QEMU never switched VNC to a vGPU
surface. Its log has no `ioctl VFIO_DEVICE_QUERY_GFX_PLANE` error. In QEMU's
`hw/vfio/display.c` (tag `v11.1.2`; the build on `edi` is `v11.1.2-dirty` and its
source was not compared), the region path logs every failed query, keeps showing
ramfb when the plane has no format or no size, and keeps the last surface,
without a message, when it does not know the format. The dma-buf path ignores
failures without a message. **Which of these happens here was not
determined**; QEMU has no trace event for the query, and the process was not
traced. The host's vGPU manager logged `display_init inst: 0 successful` for
each boot (the vGPU type allows 4 heads up to 7680x4320) and nothing about a
console surface.

## Fallback

Disabling our device in the running guest left VNC on the same picture, and no
other display adapter appeared. After a cold boot with the device still
disabled, VNC showed the desktop, 800x600, with the taskbar clock at the time of
the capture; DWM had WARP loaded. So the boot framebuffer and the VNC path work all the way to a desktop
when nothing else takes the display.

## What is missing

Driver work, filed as a follow-up card. Two ways could be tried; **neither was
tested**:

1. **Give the host a plane**: make the vGPU host's console follow the guest's
   primary, so that QEMU's query returns it. This needs the guest-to-host display
   protocol that NVIDIA's guest driver uses. Nothing in this repository
   implements or describes it.
2. **Copy the desktop into the boot framebuffer**: the host's query would still
   find no plane, so QEMU would keep showing ramfb, and the miniport would copy
   the visible primary into that buffer. Open questions: how the miniport gets
   the buffer's address (it is guest memory, not a BAR of the vGPU, so
   `DxgkCbAcquirePostDisplayOwnership` may not report it), its fixed 800x600
   size against the desktop's mode, and the cost of copying each frame.

Until one of them works, keep the VGA definition.

## Not covered

Input through VNC, mode changes, a resolution other than the two above, the
5514 trial with `child reset --start`, migration, and the other slots, whose
definitions were not touched.
