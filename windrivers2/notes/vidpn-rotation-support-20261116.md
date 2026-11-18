# VidPN rotation support on G04

The recovered `.220` dump `111626-13000-01.dmp` is 1902180 bytes and provides
the primary crash stack, unlike the earlier `.219` triage stack. It identifies:

- Bugcheck 0x113, subtype 0x1c, arguments 1 / 1 / 0.
- `DMMVIDPNPRESENTPATH::SetRotationSupport+0xac`, called by
  `DXGK_VIDPNTOPOLOGY_INTERFACE_V1_IMPL::UpdatePathSupportInfo+0x15a`.
- The captured implementation checks bit 0x10 (Offset0) for the primary path
  under test signing. With mask 1 (Identity alone), it issues this bugcheck.

The official rotation contract requires Offset0 TRUE and the other offsets
FALSE on the primary clone path, and explicitly documents a test-signing
bugcheck for violations:
https://learn.microsoft.com/en-us/windows-hardware/drivers/display/supporting-rotation-in-a-display-miniport-driver#clone-mode-requirements-starting-with-windows81-update

The earlier NO_DXGETWPROFILER_LOGGED description did not identify this cause.
The larger dump and exact checking branch now establish the missing Offset0
bit as the `.220` failure. Local debugger reports are under
`notes/evidence/wddm-20261116/g04-220-rotation/`; the raw dump remains local in
`g04-222-sequence/`.

`.223` activation still fails: SetDisplayConfig extend and explicit two-path
validate/apply return 0, but QueryDisplayConfig retains only Basic Display as
active. OSVGPU is available with preferred 800x600 but inactive. VidPN calls
advance, EnumCofunc succeeds, and Commit still has null primary. None of the
new DispatchIoRequest diagnostics exist, so the selected optional IOCTL ETL
failures do not currently establish a miniport IOCTL cause. Evidence is local
under `g04-223-ccd/`.

Candidate `.224` restores cofunctional support reporting while preserving
pinned transformations and enumeration pivots. Unpinned rotation support is
Identity plus Offset0; recommended paths use the same flags. It records the
scaling/rotation/pivot/update decision and support mask before updating.
The presentation probe now enumerates DXGI outputs and places its window on
an attached OSVGPU output when one exists, instead of always choosing Basic
Display coordinates. Installation passes with exact .224 / PnP Code 0 / StartTrace 0. The recorded
rotation support mask is 17 and UpdatePathSupportInfo returns 0. Activation
still leaves OSVGPU inactive, and the output-aware probe finds no attached
OSVGPU output and returns DXGI_STATUS_OCCLUDED. These changes do not implement shader/draw or hardware scanout.

Candidate `.225` addresses a separate missing contract: ControlInterrupt
accepted VSync-enable requests but never notified Windows of VSync. It adds
a high-resolution 60 Hz virtual raster timer and synchronized CRTC_VSYNC
notifications. The callback uses the current primary address and still runs
when source visibility is false, as required. Timer deletion waits before
Stop/Remove clear the adapter interface. Runtime validation is pending.
https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dkmddi/nc-d3dkmddi-dxgkddi_controlinterrupt

`.225` installs and remains healthy but its activation attempt still leaves
OSVGPU inactive. VSync snapshot keys are absent; a source-0 VBlank wait returns
STATUS_GRAPHICS_PRESENT_OCCLUDED immediately. Timer delivery remains
unproven. `.226` subsequently repairs client/runtime allocation backing and
passes 64 scheduled clears through actual LockCb mappings; activation remains
inactive. The next primary-memory work is described in
`primary-memory-20261116.md`.
