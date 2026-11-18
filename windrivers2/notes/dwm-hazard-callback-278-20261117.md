# DWM output-to-input hazard callback

After .278 fixed R16G16_SINT vertex fetch, DWM's next captured fault changed
from MILERR_NO_HARDWARE_DEVICE to c0000409/subcode10,
FAST_FAIL_GUARD_ICALL_CHECK_FAILURE. Dump5400 is retained at
`tmp/g04-278-dwm-5400.dmp`; WER configuration and ACL were restored.

Cached-symbol CDB shows D3D11 SetShaderResources loading a callback from
context+0x690 and calling it with device, view and resource arguments.
Recovered frame RAX is0. The heap table is not present in the minidump, so
mapping that slot specifically to the hazard callback remains an inference.
The installed UMD definitively leaves both hazard notification pointers null.

Microsoft documents the notifications immediately before a prior GPU output
becomes an input:
- [ShaderResourceViewReadAfterWriteHazard](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3d10umddi/nc-d3d10umddi-pfnd3d10ddi_shaderresourceviewreadafterwritehazard)
- [ResourceReadAfterWriteHazard](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3d10umddi/nc-d3d10umddi-pfnd3d10ddi_resourcereadafterwritehazard)

The local fix registers both callbacks. It validates ownership and submits a
pending producer without changing bindings or CPU-waiting. Existing WDDM
allocation dependencies order producer and consumer; each draw invalidates
shader caches and textured draws invalidate texture/header caches. CPU tests
cover pending/no-pending cases, ownership/view mismatch, preserved bindings,
and submission failure translated to the permitted device-removed error.
Wine callback suite passes. The output-to-input hardware probe is ready;
its WARP reference passed three exact1024-pixel red/green/blue cases.
Hardware validation is still required.

Failure-only SRV descriptor/resource fields and device-error source file/line
logging are also added locally. They preserve validation and error behavior.
Signed .279 build/signature verification passed. Original stage upload is
running(session67387); observe without replaying. Installed baseline remains
.278/Code0.
No hardware probe, temporary WER capture, or debugger remains active.
