# One display: a boot framebuffer and the vGPU's own output, no emulated VGA (card #111, 2026-11-30)

Trial on slot `c04` only. **In this trial the desktop did not reach VNC**, so c04
was put back to its normal definition, and the default is unchanged. **Card #115
has since made it work, at 1280x800: see "The desktop on VNC" at the end.** The
sections up to there describe the drivers of the first trial.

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

## What was missing

Driver work, filed as a follow-up card (#115; it took the second way). Two ways could be tried; **neither was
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

At the time neither worked, so the slots kept the VGA definition.

## Not covered

Input through VNC, mode changes, a resolution other than the two above, the
5514 trial with `child reset --start`, migration, and the other slots, whose
definitions were not touched.

## The desktop on VNC (card #115, 2026-11-30)

With no emulated VGA, VNC now shows the Windows desktop at **1280x800**, firmware
and boot pictures first. Trial 2026.11.29.5524 on `c04`.

### What the driver does

`DxgkCbAcquirePostDisplayOwnership`, at the end of StartDevice, is the only switch
(`osvgpu_wddm_post.inc`). There is no registry value or build option.

| | VGA definition | `ramfb` definition |
| --- | --- | --- |
| Answer | success, all zeros | success: 800x600, pitch 3200, `X8R8G8B8`, guest RAM (`0x7b826000`) |
| Result | nothing changes: the card keeps the boot display | the driver owns the framebuffer VNC shows |

With a framebuffer:

- A system thread copies the scanned primary into it. It looks about 30 times a
  second and copies when a present or flip happened since the last copy, otherwise
  at every eighth look. **DWM does not flip on this adapter** (no MMIO flip was
  counted); it presents by blt into one primary, so submissions with the
  `Present` flag are what trigger copies. (Card #120 changed what triggers a
  copy and where it reads from: see "Cheaper copies" at the end.)
- It asks ramfb for **1280x800** (`osvgpu_wddm_ramfb.inc`): it allocates a
  contiguous buffer and writes its description to the fw_cfg file `etc/ramfb`,
  only where fw_cfg answers `QEMU`, offers DMA and has that file. If any step
  fails it uses the firmware's framebuffer as it is.
- 1280x800 becomes the preferred mode, with its own EDID (product code 2, name
  `OSVGPU ramfb`). Windows chose it on a fresh child. The copy is then 1:1. Any
  other desktop mode is stretched over the whole framebuffer (bilinear), so that
  a VNC pointer position is the same relative position on the desktop; the aspect
  ratio is not kept.
- `SupportNonVGA` is TRUE only while it holds a framebuffer. With FALSE, disabling
  the device did not call `DxgkDdiStopDeviceAndReleasePostDisplayOwnership` and
  VNC went black. With TRUE it was called, ramfb got the firmware's description
  back, and VNC showed a live 800x600 desktop.
- On a bugcheck, `SystemDisplayEnable`/`Write` draw into the same buffer. A
  deliberate `CRITICAL_PROCESS_DIED` showed on VNC at 1280x800; the dump had no
  frame in the driver. The guest stayed on that screen.

### Why 1280x800 comes from the guest

- QEMU's `xres`/`yres` on the vfio-pci device do not work: c04 did not start,
  `xres and yres properties need edid support`. They fill the vfio display's EDID
  region, which this vGPU does not have.
- OVMF's `QemuRamfbDxe` has a fixed list, 640x480, 800x600 and 1024x768 (source
  of `edk2-stable202505` and of master that day; the source of edi's build was not
  checked). The firmware setup's preferred resolution can only pick from it.
- QEMU's `hw/display/ramfb.c` (v11.1.2) takes whatever size the guest writes.

Nothing on the host changes for this.

### Cost

| At 1280x800 | Copies a second | One copy | Share of one vCPU (of 4) |
| --- | --- | --- | --- |
| Idle desktop | 3.1 | 31 ms | 9.6 % |
| A window animating all the time | 13.5 | 32 ms | 43 % |

The time is all in reading the primary. Its pages (the standard shared primary,
VidMm's) are **uncached** for the processor: about 101 ns a load whatever its
width. A diagnostic build read a whole frame in 26.0 ms with `MOVNTDQA` and in
26.0 ms with `memcpy`; 4-byte loads took 8.3 ms for 64 rows; writing a frame took
0.19 ms. A first version that loaded one pixel at a time, scaling 1024x768 to
800x600, took 215 to 260 ms a copy. Making it cheaper was a follow-up card
(#120, "Cheaper copies" at the end).

### Limits

- VNC gets at most about 14 pictures a second. The copy is not synchronized with
  the GPU, and DWM draws into the primary being copied, so a picture can be partly
  updated until the next copy.
- The size is fixed at 1280x800.
- Not tried: pointer and keyboard through VNC, another desktop mode with this
  build (stretching was seen natively at 1024x768 into 800x600 with earlier
  builds), sleep or hibernation (the return to D0 is only in the replay), an
  in-place driver update, other slots, a long run.
- It needs this driver in the guest. Base `b0003` has release 357, which draws
  nothing into the framebuffer and crash-loops DWM under `ramfb`.
- The first cold start after `child reset` still ends itself under `ramfb`; a
  second start works.

### Tool

`vgpu-rounds child stop cNN --hard` powers a bugchecked or hung guest off at once
and keeps its disks. `child start` now gives up as soon as the domain is shut off
(2 s on the first start after a reset). `slot display` is unchanged. **The copy
installed on `edi` was not replaced**: it has no `slot display` or `--hard` and
still waits out its agent timeout; the repository's tool was piped into the
host's Python.

## Three review findings (card #121, 2026-11-30)

### The bugcheck pointer

The bugcheck path draws through `post.view` without a lock. It is now cleared
before what it points at goes: before the restore frees our buffer, and before
StopDevice unmaps a mapping of the firmware's framebuffer, which had the same
order.

### A hand-back that fw_cfg refuses

If ramfb will not take the firmware's description back, QEMU goes on showing our
buffer. `StopDeviceAndReleasePostDisplayOwnership` now succeeds with **that**
buffer's description (1280x800, black, left allocated for good). Failing the call
instead would leave the next display driver without a description of what VNC
shows. This path is covered by the replay only; fw_cfg has not refused natively.

### Sharing the fw_cfg ports

The miniport uses I/O ports `0x510`, `0x511` and `0x514` without owning them, and
nothing serialises it with another driver. In base `b0003` there is no other
driver (read in a fresh child of `c02`, and again with the trial installed):

- `ACPI\QEMU0002` (QEMU's fw_cfg) is present with problem 28, no service and no
  INF. Windows records ports `0x510`-`0x51B` against it.
- None of the 1747 INF files searched in `C:\Windows\INF` and the driver store
  names `QEMU0002`. There is no `fwcfg.sys`, no `FwCfg` service key, and no
  loaded module matching `fwcfg` (230 modules listed on release 357, 164 with
  the trial).
- `System32\fwcfg.dll` is Microsoft's Windows Defender Firewall netsh helper.

The virtio-win 0.1.302 ISO does carry such a driver: `fwcfg/<os>/<arch>/fwcfg.inf`
installs `fwcfg.sys` (service `FwCfg`) on `ACPI\QEMU0002`. `vgpu-rounds base
build --support` installs only `balloon.inf`. The ISO's other package for the
same ID, `qemufwcfg/<os>/qemufwcfg.inf`, names no service and ships no binary.
What the ISO's guest-tools installers add was not checked.

**Do not add `fwcfg.sys` to a base used without the emulated VGA** while the
miniport works as it does. (To name the unknown device, `qemufwcfg.inf` loads no
code.) fw_cfg has one selector and one DMA address register. Looking for
`etc/ramfb` is a selector write followed by many byte reads, which another
driver's access would move; the DMA address is written as two 32-bit halves, which
another driver's DMA could split. When `fwcfg.sys` touches the ports was not
examined. A lock only the miniport takes would stop nothing. If the driver is
ever needed, one of these has to come first:

1. `fwcfg.sys` and the miniport take the same lock (a change to both).
2. The miniport does not touch fw_cfg when the `FwCfg` service is installed. It
   then keeps the firmware's framebuffer (800x600, stretched), which needs no
   port access. This must be decided before its first access.

### Native run

Trial 2026.11.29.5291 on `c02`, vGPU-only definition, one run. VNC showed the
1280x800 desktop before and after a window was opened. A deliberate
`CRITICAL_PROCESS_DIED` showed on VNC at 1280x800, 0% and 100%; this time the
guest restarted by itself after the dump, which ends the domain. Started without
reset, the one dump had no stack address in the driver. Disabling the device
called the release DDI (status 0, restore 1), and a window opened afterwards
showed on VNC at 800x600.

## Cheaper copies (card #120, 2026-11-30)

While the desktop animates, VNC now gets every picture Windows presents, for
under 2 % of one vCPU instead of 43 %. Trial 2026.11.29.5171 on `c01`.

### Where the same pixels are cached

DWM presents by blitting one of its *optional* primaries onto the primary that is
scanned. This UMD makes an optional primary a linear surface over its own
`VirtualAlloc` pages (the tiled layout needs no `pPrimaryDesc`): locked user
pages, **cached** for the processor, and mapped snooped for the GPU. The UMD also
waits for the surface's rendering before it asks for the Present. So when a
Present copies all of such a surface, 1:1, over all of a primary, the primary
equals that surface once the packet has run, and the copy thread can read the
surface.

- `DxgkDdiPresent` records, in the packet's DMA private data, the primary it draws
  on and, only in that case, the source (`osvgpu_wddm_present_frame`). Partial,
  stretched, multipass and fill Presents, and sources VidMm backs, record no
  source.
- The record travels with the packet and is published when the GPU has **finished**
  it. That is now the trigger; before, it was the submission.
- A source is read only by the first copy after its Present finished, with no flip
  since, and only while that primary is the one scanned. Later its owner draws
  into it again. Every other case reads the primary, as before.
- Destroying an allocation removes it from the last record and from queued
  packets, then waits for a running copy.
- With nothing new, the primary is still read, for drawing that does not come
  through Present: at the eighth look, and, while such reads find the picture
  unchanged, at every thirtieth (before, always the eighth). With Windows'
  15.6 ms clock a 33.3 ms wait lasts about 47 ms, so a still screen is read
  about every 1.4 s (the run below averaged one direct read in 1.3 s). Drawing
  that starts on a still screen without a Present can take that long to show;
  before, about 0.4 s.
- The wait between looks is 30 ms after a cached copy (two ticks of the 15.6 ms
  clock) and 33.3 ms, as before, otherwise. Card #205 has since shortened the
  wait that directly follows a cached copy: see "Copy pacing" at the end.

No GPU work, allocation or mapping was added. The stop, restore and bugcheck
paths are unchanged.

### Cost

One counted item is one pass of the copy thread that writes the whole 1280x800
framebuffer, timed around that write (`PostDisplayFramesTrace`,
`PostDisplayCopyTotalUsTrace`, as in "Cost" above). Both builds ran on `c01`, one
boot each, on a child reset to `b0003`.

| | | Copies a second | One copy | Share of one vCPU (of 4) |
| --- | --- | --- | --- | --- |
| Idle | before (5170) | 2.8 | 30.2 ms | 8.38 % |
| | after (5171) | 0.9 | 33.1 ms mean: from the primary 38.3 ms, from cache 0.51 ms | 2.93 % |
| A window animating | before (5170) | 13.6 of 28.2 Presents | 31.9 ms | 43.30 % |
| | after (5171) | 28.2 of 28.3 Presents | 0.625 ms, all 600 from cache | 1.76 % |
| The same after a DWM restart | after (5171) | 28.1 | 0.661 ms, all 600 from cache | 1.85 % |

The direct reads that remain averaged more than before (38 ms against 30 ms when
idle). An idle one now also compares each row with what is shown; how much of the
difference that is was not measured.

### Whether the picture is right

- VNC and Windows' own screen capture were compared pixel by pixel: identical with
  a window open, after the animation, and after a DWM restart. After a switch to
  1024x768 and back, 34 pixels differed, all in the taskbar clock: VNC showed the
  next minute.
- Counters in the driver (`PostDisplayCheckTrace`,
  `PostDisplayCheckMismatchTrace`): each time an idle read of the primary
  followed a cached copy, it compared the whole frame with what was shown. 35
  such checks, 0 differed.

### Limits

- The saving depends on DWM presenting whole frames from its own surfaces, which
  it did for every counted animating copy here. Anything else costs what it did:
  about 30 to 40 ms a copy.
- Tearing was not measured. A cached copy takes under a millisecond instead of
  about 30, but reads a surface its owner will draw into again; this relies on DWM
  using several buffers in turn.
- A desktop mode other than 1280x800 was switched to and looked at, not timed.
- Not tried: pointer and keyboard through VNC, sleep or hibernation, an in-place
  driver update, a bugcheck with this build, an application presenting
  full-screen, a long run.

## A start after a refused hand-back (card #122, 2026-11-30)

After a refused hand-back Windows holds the description of our own buffer. A
later driver start in the same boot gets it back as the boot framebuffer. It is
ordinary RAM, and the start path mapped every such framebuffer with
`MmMapIoSpaceEx`, write-combined.

**Decision: reuse the mapping, and never map RAM as I/O space.**

- A refused restore keeps the buffer allocated **and mapped**, and the driver
  image records its physical address, size and pointer. A later start that is
  handed exactly that address and size (`Pitch * Height`) uses the recorded
  mapping. Stop does not unmap it. With this cached view a look at a still screen
  also compares what it copies with what is shown, as with a buffer we allocate.
- The record is lost when the image is unloaded (disable and enable, a driver
  update). So every other framebuffer is checked against
  `MmGetPhysicalMemoryRanges`: one that touches Windows' RAM is not mapped at
  all (`PostDisplayRamTrace`, bit 0; bit 1 is the kept mapping). Instead the
  start asks ramfb to take a new buffer of ours, even if the handed one already
  has the target size. Without that there is **no VNC picture** from this start.
  If the list cannot be read, the framebuffer counts as RAM.
- The firmware's framebuffer is expected to lie outside those ranges; it is
  mapped write-combined as before. After a move to a new buffer, the stop names
  the old RAM buffer to ramfb again without writing to it.

Keeping the pointer outside the image, so that it survived an unload, was not
chosen: the driver would write 4 MB through a kernel address read back from
somewhere another writer can reach.

**A bugcheck after a refused restore** shows no stop screen from this miniport,
and no cheap change is worth making. The restore withdraws the pointer the
bugcheck path draws through, and `StopDevice`, which follows at once, forgets the
framebuffer whether the hand-back worked or not. Keeping the pointer after a
refusal would cover only the few instructions in between. Whether Windows asks a
stopped miniport for the display at all was not established. A later start that
has the kept mapping or a new buffer draws a bugcheck into it.

**How it was tested:** `test-wddm-stop` only. fw_cfg has never refused natively,
and no guest run reaches this path without fault injection. The replay's
`MmMapIoSpaceEx` accepts the firmware's address and nothing else. It refuses the
hand-back, then checks: two starts on the kept mapping (copy, still-screen
compare, a second hand-back, bugcheck writes, no unmap); that another address or
size does not get it; a start with the record cleared while ramfb still refuses
(nothing mapped, no thread, the hand-back still works) and once it accepts (a new
buffer, the old one untouched); and the range arithmetic.

**Not shown:** that Windows really hands this description back at the next start;
natively, that the firmware's framebuffer is outside the ranges (if it is not,
the driver moves to a new buffer and the stop does not black the old one); and
sleep or hibernation after such a start. A start on the kept mapping does not
describe the buffer to ramfb again on a return to D0.

## Native pass for #122 (card #144, 2026-11-30)

Trial 2026.11.30.6302, built from `21066ca1`, on `c03` (base `b0004`, no
emulated VGA, `ramfb`). Installed on a fresh child, then one cold boot. Two
sessions were run; the numbers here are from the second one.

**The cold boot.** The adapter reported Code 0, so the driver loads with the
`MmGetPhysicalMemoryRanges` import. Windows handed over 800x600 at `0x7b826000`
(`PostDisplayStatusTrace` 0) and `PostDisplayRamTrace` was **0**: on this boot
the firmware's framebuffer was outside Windows' RAM ranges, and the list could
be read. ramfb took the 1280x800 buffer (`PostDisplayShownSizeTrace`), the copy
thread started, and `virsh screenshot` showed the desktop at 1280x800.

**Disable and enable in the same boot do not reach the new path.** The
`PostDisplay*` values and `StopReleasePostDisplayTrace` were deleted before each
step, so that a value read afterwards was new.

- Disable: `StopReleasePostDisplayTrace` status 0 and `PostDisplayRestoreTrace`
  1, so **ramfb accepted the hand-back**. VNC went to the desktop at 800x600; the
  first three screenshots, over about 6 s, were all black and the fourth was not.
- Enable: Code 43. `StartTrace` was stage 10 with `0xc0000182` and
  `RingInheritedDescriptorTrace` 1: both ring descriptors were still valid, the
  failure described in `g01-warm-restart-20261119.md`. No `PostDisplay*` value
  was written, so this start did not get as far as the display. VNC showed the
  800x600 desktop.
- `StartAttemptIdTrace`, a count kept in the driver image, was written again and
  was 1: the image had been loaded anew, so a record of a kept buffer would have
  been lost in any case.

Registry values outlast a driver start. In the first session they were not
deleted, and the `PostDisplayRamTrace` 0 read after enable was the boot's value.

**Still not shown natively:** a refused hand-back, that Windows hands that
buffer's description to a later start, the kept mapping, and the move to a new
buffer. A refusal is fw_cfg failing the DMA write or not finishing it; neither
session had a way to cause that from inside the guest with this driver, and
nothing on the host was changed. These paths have run in `test-wddm-stop` only.

## More cases, one native run (card #128, 2026-11-30)

Slot `c01`, base `b0004`, vGPU-only definition. Trials 2026.11.30.6103 and 6104,
both from `490ab80c` with default switches. One session, each case once. "VNC"
below means a picture from `virsh screenshot` or from a small RFB client. No
driver change.

### Pointer and keyboard through VNC: work

A full-screen guest window logged what arrived. The client clicked at four places
(left and right button), turned the wheel up once and typed `Ramfb 128`, Left
and Return.

- Every click and the wheel arrived. At 1280x800 each was **one pixel left of and
  above** the point sent (640,400 arrived as 639,399). Where that rounding happens
  was not examined.
- The text arrived with the right case, and so did Left and Return.
- At **1024x768** and **1920x1080**, stretched onto the 1280x800 console, each
  position arrived within one pixel of the same relative position (for example
  1200,700 as 959,671 and as 1799,944).

### Other desktop modes: the picture is right to the eye, the copy is not cheap

Counters as in "Cheaper copies", about 27 s each. A window repainting all the
time gave 28.3 Presents a second. Percentages are of one vCPU.

| Mode | State | Copies a second | One copy (mean) | Share | Read from |
| --- | --- | --- | --- | --- | --- |
| 1280x800 | animating | 28.1 | 0.68 ms | 1.9 % | cache, all 750 |
| 1280x800 | idle | 0.8 | 33.8 ms | 2.8 % | primary, 21 of 22 |
| 1024x768 | animating | **15.6** | **29.6 ms** | **46 %** | cache, all 450 |
| 1024x768 | idle | 0.8 | 54.7 ms | 4.3 % | primary |
| 1920x1080 | animating | **16.0** | **27.0 ms** | **43 %** | cache, all 450 |
| 1920x1080 | idle | 0.8 | 83.7 ms | 6.4 % | primary |

In another mode every copy is stretched, and that is expensive even from the
cached source: VNC then gets little more than half of the Presents. The
screenshots looked at (1024x768 and 1920x1080 while animating) showed the whole
desktop; they were not compared pixel by pixel with the guest.

Before the sleep test, 4 of 63 idle checks had differed from the primary (#120 saw 0 of 35).
All 4 happened before the 1024x768 idle measurement, in a part of the session
with probe windows, input and mode changes. What differed was not examined.
After the wake one more differed (5 of 64 in `sleep-events.txt`).

### Tearing: seen

A full-screen window moved a white bar 16 pixels each composed frame (GDI, one
`BitBlt` a frame, then `DwmFlush`). The client took 300 whole pictures at 12.5 a
second, 1280x800, and compared the bar's position in sampled rows above the
taskbar. **3 of 300 were torn** by the detector's count (it also counts a block of 8 or
more sampled rows with no bar); only 2 were saved and checked by eye, the third
was neither saved nor logged. In the two saved, the part above one row (672,
401) showed the bar 16 pixels further on than the part below. This does not say
where it tears: in the guest's own `BitBlt`, in the miniport's copy, or in QEMU
reading `ramfb` while the miniport writes it. A first run counted 298 because it
sampled the taskbar.

### Sleep (S3): the guest bugchecks after the wake

Windows offers S3 on this machine type (no hibernation). The base's power plan
never sleeps by itself ("Sleep after" is 0), so this takes an explicit request.

- `SetSuspendState` put the domain into `pmsuspended`. `virsh dompmwakeup` woke
  it: the agent answered 3 s later, and about half a minute later the device
  still showed no problem.
- VNC was black while suspended, and still black in the captures right after the
  wake and 10 s later.
- **About 45 to 70 s after the resume Windows bugchecked: `0x116`
  `VIDEO_TDR_FAILURE`**, parameter 2 `osvgpu-wddm.sys+0x7480`, parameter 3
  `0xC00000A3` (`STATUS_DEVICE_NOT_READY`). Windows named `osvgpu-wddm.sys`.
- The host logged no Xid. A cold start without reset worked, with the dump.

By reading the code, on the return to D0 `SetPowerState` only gives `ramfb` the
buffer again; nothing sets the vGPU's engine state up again. That a command then
hangs and the reset fails is the likely reading; it was not shown, and `+0x7480`
was not matched to a function. **Sleep does not work with this driver** (card
#160).

**Card #160, first step:** `tools/vgpu_rounds.py` now writes `<pm>` with
`suspend-to-mem` and `suspend-to-disk` disabled into every slot and base-builder
domain, so the guest should be offered neither S3 nor S4. On `edi`'s libvirt, converting c04's definition
with and without the element to a QEMU command line (`virsh domxml-to-native`,
which defines and starts nothing) differs only by `-global
ICH9-LPC.disable_s3=1` and `-global ICH9-LPC.disable_s4=1`; the XML also passes
the host's `domain.rng`. **No guest has run with it.** A slot gets it only when
it is redefined with this tool (`slot display <slot> ramfb` for the vGPU-only
display), and the tool installed on `edi` does not have it. The driver itself
still does not survive a D3 and D0.

### Updating the running driver: Code 43, and VNC comes back at 800x600

`pnputil /add-driver ... /install` of 6104 on the running 6103 (the repository's
installer does not do this; it selects the package for the next cold start).

- The device ended with problem 43 (`CM_PROB_FAILED_POST_START`), as
  `tools/select_wddm_deferred.c` says a live restart does.
- The VNC capture right after the install (16:44:29) was **black**. The captures
  at 16:44:52 and 16:45:02 showed a **live desktop at 800x600**, so the
  framebuffer handed back by the stopping driver came into use: a window opened
  afterwards showed, and so did the clock. No new bugcheck, no host Xid.
- After a clean shutdown and a cold start, 6104 ran with no problem code, at
  1280x800.

### A bugcheck with the current driver

A deliberate `CRITICAL_PROCESS_DIED` on 6104: the first VNC capture, about 10 s
later, showed the stop screen at 1280x800 at 100 %, with the stop code. Later
captures were identical. The guest stayed on it until a hard stop about 90 s
after the trigger. The dump read after a cold start without reset had no stack
address in the driver.

### Still not covered (card #161)

A full-screen exclusive application; the cost of partial, stretched, multipass
and fill Presents and of flips; where the tearing arises, and whether it was there
before #120; and the coordinator's suggestion on this card (read the primary on
the next look after a write that is not a qualifying Present), which is a
miniport change and was not made or measured here.

## Stretched copies: the per-pixel loops are now built with optimisation (card #161, first piece, 2026-11-30)

**Cause of most of the cost.** The miniport is compiled with no `-O` (debug information, `-g -gcodeview`, only with
`OSVGPU_KMD_SYMBOLS=1`; the Makefile default is 0), so the bilinear loop ran unoptimised.
Every offline replay builds the same source with `-O2`, so none of them could show it.

**Change.** The stretched row, the position of an output row or column, and the idle looks' changed-pixel comparison
moved to `src/kmd/osvgpu_wddm_stretch.c`, which the Makefile builds with `-O2`. The arithmetic is the same. The rest
of the miniport is built as before.

**Offline.** `tests/test_wddm_stretch.c` (in `make test`, with AddressSanitizer) compares rows of many sizes with a
per-channel reference. On the build host, not a guest, the old copy function built without optimisation took about
19 ms for 1024x768 or 1920x1080 into 1280x800; with the new file it took about 6 ms, and the whole output pictures had
the same checksums as the old code's.

**Native.** `c01`, base `b0004`, trial 2026.11.30.6114 from `cbf09187` plus this change, default switches, one boot,
each mode once, with #128's counter script and animation window. The "before" figures are #128's (trials from
`490ab80c`; `osvgpu_wddm_post.inc` and `osvgpu_wddm_ramfb.inc` did not change in between, the rest of the driver did).

| Animating | One copy, before → now | Copies a second | Share of one vCPU | Presents a second |
| --- | --- | --- | --- | --- |
| 1024x768 | 29.6 → **11.0 ms** | 15.6 → 20.8 | 46 → 23 % | 28.3 → 28.3 |
| 1920x1080 | 27.0 → **10.9 ms** | 16.0 → 16.7 | 43 → 18 % | 28.3 → 21.8 |
| 1280x800 (not stretched) | 0.68 → 0.81 ms | 28.1 → 27.8 | 1.9 → 2.3 % | 28.3 → 28.3 |

- At 1920x1080 the window gave fewer Presents this time, for a reason not examined, so the two copy rates there do not
  compare. The cost of one copy does.
- 1280x800 does not use the changed loops while animating; its small difference was not examined.
- Idle, nearly all reads from the primary, mean of all copies (reads from the primary alone): 1280x800 33.8 → 26.3 ms
  (30.0), 1024x768 54.7 → 30.1 ms (33.0), 1920x1080 83.7 → 61.3 ms (63.9). The first 1024x768 idle window overlapped
  the previous mode's animation and is not used; it was measured again after that window had closed. The read of
  uncached pages is still most of an idle copy.
- **The pictures.** With each mode set, a VNC picture, the guest's own screen capture and a second VNC picture were
  taken, and the capture was put through the new loops on the host. 1920x1080: **0 of 1,024,000 pixels differ**, in
  both VNC pictures. 1024x768: the 1280x800 step's animation window was still open and moving; the second VNC picture
  differs in 544 pixels, all within x 581..635, y 572..590, where that window's running clock is, and the first in
  17,575 (the box that holds its moving square and clock). 1280x800, copied 1:1: 25 pixels differ by up to 13 in both,
  not examined. The comparison uses the same loops, so it shows that what ramfb held is what they make of the guest's
  desktop; their arithmetic is checked by the offline test. (The 25 pixels: card #267, at the end of this note.)
- Still short of every Present: at 1024x768, 20.8 copies for 28.3 Presents. The likely reason, from the code and not
  measured, is that the copy thread waits 30 ms after a copy and the wait ends on a 15.6 ms clock tick, so an 11 ms copy
  and its wait take three ticks. Pacing by deadline would be a separate change.
- In the 1920x1080 animating window 1 of 31 idle checks (counted since the boot) differed from the primary.
- No problem code, minidump, bugcheck event, application error or display/TDR event. Host `journalctl -k` over the
  session: no Xid.
- Not measured here: tearing, writes that reach the primary without a Present, a full-screen application, and partial,
  fill and flip presents (the rest of #161, taken to card #205; what is left after #205's first piece is on #237).

## Copy pacing: the wait after a cached copy is what the copy left of 30 ms (card #205, one piece, 2026-11-30)

**Before.** After a copy from a cached surface the thread waited 30 ms, counted from the end of the copy. With an 11 ms
copy the wait ended later than the second 15.6 ms clock tick.

**Change** (miniport only, `osvgpu_wddm_post_thread`; it is in default builds). The wait that directly follows such a
copy is 30 ms minus that copy's time (`last_us`, the time of the copy itself), and at least 10 ms. A look that copies
nothing waits the whole 30 ms again, and the 33.3 ms period for other copies is unchanged. A copy longer than 20 ms
is followed by 10 ms.

**Offline.** In `tests/test_wddm_stop.c` the fixture's clock now advances by a set step, and the real thread is run
with cached copies of 0, 0.7, 11, 19.999, 20, 25, 31 and 1000 ms: the wait after the copy is 30, 29.3, 19, 10.001,
10, 10, 10 and 10 ms, and the wait after the following look, which copies nothing, is 30 ms. The replay fails when the
wait is left at 30 ms, when the 10 ms floor is replaced by 0, and when the shortened wait is not reset for the next
look.

**Native.** `c02`, base `b0004`, round r0009, default switches, one session: trial 2026.11.30.6229 (`c1702418`,
before) installed and cold booted, then trial 2026.11.30.6230 (the same source plus this change; the miniport, its
test and the test's extraction script differ) installed over it and cold booted. In each boot, each mode once, with
#128's animation window (its title changed, closing after 60 s instead of 90) and #161's counter script, here run as
the logged-on user, over windows of 26.5 to 28.9 s. The host is shared; other guests' load during the two boots was not recorded.

| Animating | Copies a second, before → after | Presents a second, before → after | One copy | Share of one vCPU |
| --- | --- | --- | --- | --- |
| 1024x768 | 20.9 → **28.1** | 28.3 → 28.3 | 10.6 → 11.8 ms | 22.1 → 33.1 % |
| 1920x1080 | 20.7 → **28.1** | 28.3 → 28.3 | 11.3 → 12.2 ms | 23.5 → 34.4 % |
| 1280x800 (not stretched) | 27.4 → 28.3 | 27.6 → 28.4 | 0.67 → 0.58 ms | 1.8 → 1.7 % |

- All copies in these windows came from the cached back buffer (600 per window before at the stretched modes and 750 at
  1280x800, 750 after).
- The result is what #161's explanation (copy plus a 30 ms wait took three ticks) predicts. The thread's waits and the
  guest's clock period were not measured.
- **The cost is CPU time**: in the stretched modes the thread now copies about 35 % more often and takes about 11 more
  percentage points of one vCPU.
- 28.1 copies for 28.3 Presents: the difference was not examined. The window shows copies against Presents, not what a
  VNC client received.
- The counter "idle checks since start, of them differing from the primary" ended at 9 to 15 checks and 0 differing in
  every window of both boots.
- Both boots: no problem code, minidump, bugcheck event, application error (event 1000) or display/TDR event in the
  searches made at the end of each. VNC pictures taken while animating and after the window closed show the desktop;
  they were looked at only for that (no pixel comparison, no tearing check). Host `journalctl -k` over the whole
  session: 152 kernel lines, no `NVRM: Xid`. The guest was shut down cleanly.
- From the code, not measured: a copy over about 21 ms and its 10 ms wait end after the second tick; the first look
  after the last cached copy now comes about one tick earlier, so the first read of the primary on a screen that has
  become still does too; and under a finer clock the period after a cached copy is about 30 ms rather than 30 ms plus
  the copy.
- Not taken here: tearing, writes that reach the primary without a Present, a full-screen application, partial, fill
  and flip presents, the cost of idle copies and the rest of the card.

## A full-screen application on this display (card #237, one piece, 2026-12-01)

**Full-screen frames reach VNC, in DXGI exclusive mode and in a covering borderless window.** No flip was seen while
the copy counters were measured (see below for what that covers). No driver change.

**Run.** Slot `c04`, base `b0004`, round r0009, trial 2026.11.30.6409 (`main` at `27906a58`, default switches; only
`tests/test_wddm_stop.c` was staged, and the build script recorded that), one cold boot after the install boot.
`osvgpu-d3d11-present-srgb-test hardware bgra8-unorm <mode> <prefix> --frames 600 --no-capture` at the desktop's
1280x800, once with `fullscreen` and once with `hwnd-covering`: a flip-discard swap chain of two buffers, sync
interval 1, frames alternating between two solid colours. The driver's counters were read over a window inside each
run, and whole pictures were fetched from the VNC server (QEMU's) while it ran.

| | `fullscreen` (exclusive) | `hwnd-covering` |
| --- | --- | --- |
| The test's own report | `SetFullscreenState(TRUE)` 0, `Fullscreen=1` | |
| Frames, each `Present` and device status 0 | 600 | 600 |
| DXGI's frame statistics | composed 599, unknown 1 | composed 598, none 1, unknown 1 |
| Counter window | 19.3 s | 19.2 s |
| Copies / `Present` calls a second | 15.6 / 15.5 | 15.6 / 15.7 |
| Copies in the window: from the cached back buffer / from the primary | 300 / 0 | 300 / 0 |
| One copy (mean) / share of one vCPU | 0.65 ms / 1.0 % | 0.62 ms / 1.0 % |
| VNC pictures, **by sampled pixels**: first colour / second / both / neither | 27 / 36 / 0 / 0, every sampled row | 56 of 56 one frame colour in the sampled rows above y 752; the sampled rows from y 752 down matched neither |

- **What was checked in each picture.** The pictures were fetched whole, but the script classified each from 1,000 of
  its 1,024,000 pixels: x = 100, 400, 640, 900 and 1180 on every fourth row. A row got a frame colour when at least four
  of its five pixels were within 3 per channel of it. So "one colour" and "no picture held both colours" are statements
  about those pixels only. The 5 saved sample pictures were also checked at every pixel, in the review and again for
  this note: the two from the exclusive run are one frame colour throughout, and the three from the covering run differ
  from their frame colour only in rows 752 to 799 (61,440 pixels each). The other 114 pictures were not saved.
- In the one covering sample that was looked at, rows 752 to 799 are the taskbar: the test's window does not take the
  focus, and the taskbar stays above it.
- By the sampled classification the picture changed colour between neighbouring VNC pictures 39 and 35 times, so VNC
  was following the frames. It was not matched frame by frame.
- **What the evidence shows about flips.** In each of the two counter windows, 19.3 and 19.2 seconds, all 300 copies
  came from the cached back buffer. By the code a copy made after a newly counted flip reads the primary, so no flip
  was seen in those two windows. This says nothing about the rest of either run, the switch to full screen included.
  `FlipArmCountTrace` and `FlipLatchCountTrace` read 0, which shows nothing here: only `ControlInterrupt` writes them
  to the registry, and its call count was not read. DXGI's frame statistics reported the frames as composed.
- **Cost per copy,** 0.65 and 0.62 ms, is within this note's earlier figures for a window animating at 1280x800, each
  from a separate single run: 0.625 and 0.661 ms (card #120), 0.68 ms (#128), 0.68 and 0.81 ms (#161, before and
  after), 0.67 and 0.58 ms (#205, before and after). The share of one vCPU is lower here, about 1.0 % against 1.7 to
  2.3 %, at about 15.6 copies a second against about 28.
- The frame rate is the test's (it sleeps 50 ms and calls `DwmFlush` after each frame). **Nothing here says how the
  copy does at a higher rate.**
- After each run a VNC picture showed the desktop again (looked at, not compared).
- **Tearing is not answered.** No picture held both colours in its sampled pixels; besides, about two pictures a second
  were fetched and a copy takes under 1 ms of a frame of about 64 ms, so a torn copy could easily be missed.
- **Idle checks that differed.** The counters read before the `fullscreen` run had 39 checks, 1 differing. The read
  that closed its counter window had 44 and 4, and the read after the run 45 and 4. An idle check is a copy from the
  primary, and the window had none. So all five checks from 39 to 44, **the three differing ones among them, happened
  before the counter window opened.** Within that earlier time (the desktop before the test, the test's start, its
  switch to full screen with a second without a `Present`, and its first seconds of presenting) they cannot be placed
  more precisely; the driver writes these values only every 150 copies or about every ten seconds. The sixth check,
  with no difference, came after the window. The covering run added 1 check, 0 differing. What differed was not
  examined. #205's two boots counted 0.
- Both parts of the session (install; boot and measurement; the guest off between them): after each run no problem
  code, minidump, bugcheck event, application error (event 1000) or display reset (4101). A live `journalctl -k -f`
  watch ran during each part; it and `journalctl -k` over the session (56 lines) showed no `NVRM: Xid`.
- Not tried: full screen at another resolution than the desktop's (a mode change), a game or other real application,
  Direct3D 9 full screen, flips, partial, stretched, fill and multipass Presents.

**Test gap from the #205 review, closed.** `tests/test_wddm_stop.c` now runs a look that follows a cached copy,
reaches the refresh and copies nothing (the primary is unreadable), and expects the whole 30 ms wait. With
`&& adapter->post.frames != frames` removed from `osvgpu_wddm_post_thread`, the replay fails there.

## The 25 pixels at 1280x800: the guest's capture never wrote them (card #267, one item, 2026-12-01)

**Windows' `Graphics.CopyFromScreen` loses every screen pixel of the colour RGB (13, 11, 12).** #161 compared the
console picture with a capture made by that call. In that saved capture, the 25 pixels that differ are exactly the 25
with alpha 0 (all other 1,023,975 have alpha 255); the capture shows them as (0, 0, 0, 0), and the console picture
shows each as (13, 11, 12). So those pixels were not a fault of the copy to `ramfb`. Why the call does this was not
examined.

**Checked on a guest.** `c01`, base `b0004`, signed trial 2026.11.30.6135 from `b11bfcaf` (`main` as it was, clean
tree, default switches), one boot after the install. A script run as the signed-in user showed four solid 120x120
patches, (13, 11, 12) and three near colours, and with them on screen captured the whole desktop twice: with
`CopyFromScreen`, and with GDI `BitBlt` from the screen into a 32-bit DIB section of its own, read before any other
call touched it. The host took two `virsh screenshot` pictures while the window was up.

| At the middle of the patch | (13, 11, 12) | (13, 11, 13) | (12, 11, 12) | (14, 11, 12) |
| --- | --- | --- | --- | --- |
| `CopyFromScreen` | **alpha 0**, (0, 0, 0) | exact | exact | exact |
| `BitBlt` | exact | exact | exact | exact |
| both console pictures | exact | exact | exact | exact |

- **The `BitBlt` capture equals each console picture in all 1,024,000 pixels.**
- The `CopyFromScreen` capture differs from each in 14,425 pixels: exactly those with alpha 0, each (13, 11, 12) on the
  console. 14,400 are the first patch. **The other 25 are at the same 25 positions as in #161's pictures**, on the same
  wallpaper.
- **For later comparisons:** capture in the guest with `BitBlt`, or leave out `CopyFromScreen`'s alpha-0 pixels.
  Earlier comparisons in this note that used `CopyFromScreen` could only show such pixels as differences.
- At both guest readings: code 0, no minidump, bugcheck 1001, application error or display or TDR event (events read
  once, at the end). A live `journalctl -k -f` watch on the host, separate from the session script, ran while the guest
  did; `journalctl -k` over the window (35 kernel lines) has no `NVRM: Xid`, and the same search over 2026-11-30 16:25
  to 16:26 finds that day's Xid 31. No memory pressure. The child was then reset to the base and shut off.
- **Not covered:** the stretched modes, a mode other than 1280x800, and the rest of #267. No driver change.

## What a differing idle check differs in is now logged (card #290, one piece, 2026-12-01)

**Before.** The miniport counted the idle checks that differed from the primary, and nothing else about them.

**Change** (miniport only, in default builds). For each differing check it now logs the check's number, the copy's
number, the time from the end of the cached copy the check follows to the check's start, and what the check changed in
the framebuffer's picture, in framebuffer pixels (after any stretching): how many pixels, the box around them, and the
first of them in row order, as `ramfb` showed it and as read from the primary. The unused top byte does not count. The
last 16 are in the binary value `PostDisplayCheckDiffTrace`, written whenever the other `PostDisplay*` counters are:
four 32-bit words (version 1, entry bytes 40, capacity 16, mismatches so far), then 16 entries of ten words: check,
copy, microseconds since the cached copy, pixels, left, top, right, bottom (both in the box), shown, read. Mismatch
number `n`, from 1, is in entry `(n - 1) % 16`. Any idle look that finds a change, a check or not, now also passes a
second time over each differing row to count it (built with `-O2`); that cost was not measured.

**Offline.** `tests/test_wddm_stop.c` checks the entries for a whole-picture difference, with its 70 ms; for three
lone pixels that move each side of the box; that a changed look after no cached copy adds none; that 18 mismatches
leave numbers 3 to 18; that the trace is the log; and that a restart empties it. `tests/test_wddm_stretch.c` checks the
per-row count and columns. Ten changed copies of the sources each fail the stop replay: the left, right or bottom side
kept from the first row, the two values swapped, the values taken from the last differing row, the end of the cached
copy not kept, a log that does not wrap, a log kept over a restart, the trace not written, and the top byte counted.

**On a guest: the log was read, and it was empty.** `c04`, base `b0004`, round r0009, trial 2026.11.30.6413
(`883cd20d` plus this change, default switches), one boot after the install. The value was read 25 s into the desktop,
and 25 s after each of #237's two runs of 600 frames (DXGI exclusive full screen, then a covering borderless window;
every frame presented, exit 0). Checks since the driver's start: 9, 13 and 14. **None differed**, so every reading was
version 1, 40, 16, 0 mismatches. This shows that the value is written and can be read on a guest. **No entry has been
written on a guest, and what differs is still unknown.** In #237, three of five checks differed between a reading
before such an exclusive run and a point early in it; nothing like that happened here, and the run was not repeated.
In a boot where a check differs, the value will say where. No problem code, minidump, bugcheck event, application error or display reset in the searches after the runs;
host `journalctl -k` over both parts of the session (61 kernel lines): no `NVRM: Xid`.

**Test gap from #290's review, closed (card #306; test only).** The replay's cached copy took almost no clock time, so
a time counted from that copy's start would have passed. In the first mismatch case of `tests/test_wddm_stop.c` the
cached copy now takes 30 ms of the replay's clock: the entry's 70 ms is the time from the copy's end, and counted from
its start it would be 100 ms. A changed copy of `wddm.c` that keeps the copy's start as `cached_end` passes the old
test and fails the new one. No guest ran, and the rest of card #306 is not taken here.

**Two test gaps left by #306, closed (card #323; test only).** The check's copy took one clock tick, so a time measured
to its end instead of its start still gave 70 ms; it now takes 20 ms of the replay's clock, and measured to its end the
entry would read 90 ms. The test also checks `max_us`, `total_us` and `cached_total_us` exactly after a cached copy of
30 ms, after the 20 ms check (the maximum stays, the cached total does not grow) and after a cached copy of 40 ms (a new
maximum). Changed copies of `wddm.c` that measure to the check's end, leave out the maximum's or either total's update,
take the last copy as the maximum, or add every copy to the cached total each fail the new test; the first, and the
three that leave out an update, pass the old one. No guest ran.

## Full screen without the test's sleep, and the first entries in the log of differing checks (card #338, one piece, 2026-12-01)

**In a covering borderless window with the test's sleep left out, 600 copies, all from the cached back buffer, ran at
26.1 a second against 26.7 miniport Presents a second, 0.69 ms each, 1.8 % of one vCPU.** With the sleep, #237 had
15.6 copies a second at 0.62 ms and 1.0 % (another slot and trial). In exclusive full screen there is no counter window,
only totals. **Two idle checks differed between the readings around the first exclusive run, each in every pixel.** This
note has no earlier entry from a guest. No driver change.

**Test change.** `osvgpu-d3d11-present-srgb-test` takes `--no-wait` before `--no-capture`: it leaves out the 50 ms sleep
after each frame; each frame still calls `Present` (sync interval 1) and `DwmFlush`. What sets the frame rate was
not measured. It also prints `FrameLoopMs`, and
`--frames` goes to 3600.

**Run.** `c01`, base `b0004`, round r0009, signed trial 2026.11.30.6143 (`f51df679` plus the test change, tree
`b562714a`, default switches), one test boot after the install, desktop 1280x800. Flip-discard chain of two buffers, two
solid colours in turn: A is RGB (64, 128, 191), B is (191, 64, 128).

| Run, in this order | Frames and rate (the test's own) | The miniport's counters |
| --- | --- | --- |
| 1. `fullscreen`, 1500 frames. `SetFullscreenState(TRUE)` 0, `Fullscreen=1` | all 1500 `Present` calls 0; 34.9 s, 43 a second | **No window:** my script missed the start and ended. Between a reading before the run and one after it (73 s, idle time on both sides): 851 copies, 821 of them from cache at 0.67 ms mean, 30 from the primary at 33.0 ms; 825 miniport Presents |
| 2. `fullscreen`, 3600 frames | **did not present:** `SetFullscreenState(TRUE)` returned `0x887a0022`, exit 1 | The window measured the idle desktop: 25.6 s, 22 copies (0.9 a second), 21 from the primary at 31.1 ms mean, 2.55 % of one vCPU |
| 3. `hwnd-covering`, 3600 frames | all presented, exit 0; 74.0 s, 48.7 a second; DXGI: composed 3595, none 4, unknown 1 | 23.0 s window: 600 copies (26.1 a second), all from cache, mean 0.69 ms, 1.80 % of one vCPU; miniport Presents 26.7 a second |

- **The miniport got fewer Presents than the application made** (26.7 a second in the window of run 3; 825 against 1500
  over run 1). DXGI reported the frames as composed. What sets the miniport's rate was not examined. In run 3's window
  the copy thread made 600 copies while the miniport counted about 614 Presents (26.7 times 23.0 s). The difference was
  not examined.
- **Exclusive full screen at this rate is not measured over a window.** Run 1's totals include the test's start and end.
  Why run 2 was refused was not examined, and it was not tried again.
- Flip counters (`FlipArmCountTrace`, `FlipLatchCountTrace`) read 0 at every reading, which shows nothing alone (above).
- A console picture taken during run 3 shows frame A over the whole screen above the task bar. Pictures were not
  classified, so **nothing here is about tearing**.

**The log of differing checks.** It had no entry at the reading before run 1 (38 checks) and two at the reading after it
(43 checks). The readings around runs 2 and 3 show more checks and no new entry (51 checks at the end).

| Entry | Check | Copy | After the cached copy's end | Pixels changed, box | First pixel: framebuffer before, primary |
| --- | --- | --- | --- | --- | --- |
| 1 | 40 | 314 | 251 ms | 1,024,000: (0, 0) to (1279, 799) | `0x00f0f0f0`, `0x004080bf` (frame A's colour) |
| 2 | 42 | 417 | 257 ms | 1,024,000: (0, 0) to (1279, 799) | `0x00bf4080` (frame B's colour), `0x004080bf` (A) |

- A check follows a copy from a Present's cached source when the miniport has counted no later Present or flip. It reads
  the primary into the framebuffer. **So twice, the framebuffer held one picture from that cached copy, and about 250 ms
  later the primary differed from it at every pixel;** after the check the framebuffer had the primary's picture.
- By the copy numbers both happened after the reading before run 1 (265 copies then). They are not placed inside the run
  more closely. #237 saw three differing checks between a reading before its exclusive run and a point early in it.
- **Which side was wrong is not known.** The entry keeps one pixel of each side and the size of the difference. From the
  code, the two can differ if the primary changed with no Present or flip that the miniport counts, if the source was
  drawn into again before the copy thread read it, or if the primary never held the source's picture. None of these was
  checked.

**Health.** After runs 2 and 3, which covers the whole test boot: device OK, no minidump, bugcheck event 1001 or
application error (event 1000), and no display event in the list. A live `journalctl -k -f` watch on the host ran
throughout; the host window 18:01:43 to 18:09:45 has 27 kernel lines and no `NVRM: Xid` (the same search over
2026-11-30 16:25 to 16:26 finds that day's one). No memory pressure. Starts (host time): 18:01:44 release driver, the
domain shut itself off (18:01:49); 18:01:49 release driver, trial installed, clean stop, off by 18:03:26; 18:03:26 trial
6143, the one test boot, clean stop, off by 18:09:06. Child reset 78 at 18:01:43, 79 at 18:09:43. `c01` was left shut
off.

**Not done:** an exclusive run with a counter window, a mode change, a real application, Direct3D 9 full screen, partial,
stretched, multipass and fill Presents, flips, tearing and drawing without a Present.

## Exclusive full screen over a counter window (card #355, one piece, 2026-12-01)

**In DXGI exclusive full screen with the test's sleep left out, a 24.1 s window inside the run had 600 copies, all from
the cached back buffer: 24.9 a second against 25.1 miniport `Present` calls a second, 0.64 ms each, 1.59 % of one
vCPU. In the same window the application made 1140 to 1260 frames, and the miniport counted 605 `Present` calls.** No
driver change.

**Test change.** With `--no-wait`, `osvgpu-d3d11-present-srgb-test` now also prints the time at frame 1, every 60th
frame and the last one (`FrameMark`, UTC milliseconds since 1601, flushed). The guest script prints the window's two
ends in the same clock. The 1140 and 1260 are the marks inside the window and around it; interpolating between the
marks at each end gives about 1207 frames.

**Run.** `c02`, base `b0004`, round r0009, signed trial 2026.11.30.6244 (`6100b175` plus the test change, tree
`e13920c6`, default switches), one test boot after the install, desktop 1280x800. One run, the first full-screen
program of that boot: `hardware bgra8-unorm fullscreen <prefix> --frames 3600 --no-wait --no-capture`.
`SetFullscreenState(TRUE)` 0, `Fullscreen=1`, every `Present` 0, exit 0; DXGI: composed 3599, unknown 1. The window
opened 6.7 s after the first mark and ended while the program was still running.

- **The application started slowly.** Frames 1 to 180 took 12.3 s (4.3 s, 5.0 s and 2.9 s per mark). From frame 180 to
  the end it made 60.4 a second; the whole loop took 69.0 s (52 a second). The window starts between frames 60 and 120,
  so it includes part of the slow start. Why it was slow was not examined.
- **The miniport got about half as many `Present` calls as the application made.** In the window: 605 against 1140 to
  1260. Between the readings before and after the whole run (97 s apart; the frame loop took 69.0 s), which also hold
some idle desktop, `PresentSequenceTrace`
  (the count of `DxgkDdiPresent` calls) rose by 1850 for the application's 3600 frames. DXGI reported the frames as
  composed. What sets the miniport's rate was not examined, and the window gives no rate for the steady part alone.
- **One idle check differed, and it differed in part of the picture.** The log was empty before the run (40 checks) and
  had one entry afterwards: check 43, copy 354, 254 ms after a cached copy's end, 272,408 pixels in the box (0, 586) to
  (1279, 799); first differing pixel, framebuffer before `0x00bf4080` (frame B's colour), primary `0x004080bf` (A).
  **It happened before the window opened:** the window had no copy from the primary, so no idle check, and its closing
  reading already counted the mismatch. By the copy numbers it came after the reading before the run (291 copies).
  The rows above 586 did not differ, unlike #338's two entries, which differed in every pixel. **Which side was wrong
  is still not known**; the entry keeps one pixel of each side.
- The flip counters read 0, which shows nothing alone (above).
- **Another guest was running on the same host:** `c03` (#354) was up from 18:35:58 to 18:38:43, which covers the whole
  window and all but the last 12 s of the frame loop. Host load was not measured; no conclusion is drawn from it.
- After the run: device OK, no minidump, bugcheck event, application error (event 1000) or display event. Host journal
  from before the boot to after the reset, 18:34:53 to 18:40:41: 48 kernel lines, no `NVRM: Xid` (the same search over
  2026-11-30 16:25 to 16:26 finds that day's one). No memory pressure.

**Still not done here (card #369):** why the miniport counts about half as many `Present` calls as the application
makes, the slow start, what differs in an idle check and
why, tearing, writes without a `Present`, non-whole presents and flips, a mode change, a real application, Direct3D 9
full screen.
