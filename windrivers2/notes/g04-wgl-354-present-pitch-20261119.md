# G04 .354 windowed presentation pitch

The matched WGL solid-clear probe used an application-owned HWND, hardware
pixel format 2 (RGBA, double-buffered, D16), client origin (80,80) on
OSVGPU DISPLAY2, and one context per case. It cleared and read back the
whole back buffer, called `SwapBuffers`, and sampled the same client with
a synchronized screen bitmap and an independent center `GetPixel`.
The decorated window overrode the minimum tracking width so the small
case had an actual 16×16 client. A grid hit test verified ownership on every
recorded desktop sample.

| Decorated client | Back buffer | Swap | Desktop |
| --- | --- | --- | --- |
| 16×16 | All 256 pixels per frame matched each of red, green, and blue | All three succeeded | All 256 pixels and the center matched each color at both capture points |
| 300×300 | All 90,000 pixels per completed readback matched red or green | Both recorded swaps succeeded | Center stayed black. The later red capture and the first green capture were entirely black. The process hit its deadline after those samples |

The untraced runs verified the loaded signed .334 UMD and .354 ICD. The
separate trace used hardware execution breakpoints in the launched probe
process and read the driver arguments. The first recorded swap in each
decorated case reached the .334 `osvgpu_dxgi_present` with blit flags,
subresource zero, a destination allocation, and a successful runtime
callback. Neither recorded swap called `osvgpu_dxgi_blt`. The Present
source used the expected RGBA render target. The destination was BGRA,
and its row pitch crossed the 2D encoder's alignment requirement.

| Client | Present source pitch | Present destination geometry and pitch | .334 2D encoder replay |
| --- | ---: | --- | --- |
| 16×16 | 256 B | 32×55 at 128 B | 49 dwords emitted |
| 300×300 | 1,280 B | 316×339 at 1,264 B | Range error, zero dwords |
| 300×300, destination pitch changed offline | 1,280 B | 316×339 at 1,280 B | 49 dwords emitted |

The exact .334 source revision is
`a6d12c504ef8484dc0023fccc13d1240c20d469e`. In that revision,
`osvgpu_wddm_get_standard_allocation_driver_data` computes packed
`width * 4` pitch, consistent with the observed application Present
destination descriptors. `osvgpu_wddm_present` passes that pitch through
to `osvgpu_encode_twod_rect` and maps an encoder error to
`STATUS_INVALID_PARAMETER`. The encoder's `osvgpu_twod_surface_valid`
requires pitch divisible by 64. The offline replay changed only the
destination pitch for the last decorated case, with aligned synthetic GPU
addresses held constant. This isolates a driver layout contract mismatch.
The runtime callback returned success in both decorated cases, so the trace
did not directly observe a frame-specific KMD return status.

Evidence and replay source are in the controller artifact directory
`windrivers2/out/g04-present-ab.tf0I0D/`. `qualification-abmatrix.log`
contains the original size A/B and the application-local UMD trace.
`replay-twod.log` records the exact-revision encoder replay.

## Follow-up and recovery

The initial popup attempts exited during window creation because the
wglgears-derived resize handler made GL calls before a current context
existed. A follow-up removed the unnecessary resize-time GL calls and added
an application-process breakpoint at the KMT Present entry. The recorded
16×16 decorated control reached KMT with its own HWND, redirected blit
flags `0x11081`, source rectangle 16×16, and the same allocation handles
seen by the UMD callback. G04 stopped responding before another case
completed. The popup comparison and the 304-pixel live pitch control
remain unverified.

Windows recorded `VIDEO_TDR_FAILURE (0x116)` with third parameter
`0xc00000bb` and saved `C:\Windows\Minidump\111926-171000-01.dmp`.
The available records do not attribute that bugcheck to a specific
submission. G04 accepted an ACPI shutdown request and was restarted
with the same child disk, private EFI and TPM state, and assigned mdev.
No mdev or shared service was cycled. Post-boot verification matched the
original topology with VGA primary and OSVGPU extended to its right.
The installed .334 and .354 signed images matched their preflight
hashes at Code 0, and the exported .353 rollback matched its manifest.
The reset prototype stayed offline. All driver argument tracing was
limited to the application process.

The recovery records are `recovery-events.log`, `host-final.log`,
`guest-final.log`, and `topology-final.log`. The partial KMT trace is
in `recovered-qga-status.log`.
