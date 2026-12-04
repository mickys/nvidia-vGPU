# Mixed native probe recordings

| Recording | Old-tool source under the project tmp tree |
| --- | --- |
| probe29e standard, custom and WARP | `runs/G02/29m-20261203T105300Z/evidence/run{4,5,6}.{stdout,exit}`, trial 2913. Converted stdout from UTF-16, removed CR and retained the start, allocation size, selected mode and copy verdict. WARP identifies the Microsoft control. The vGPU modes used the interactive session after a SYSTEM context-only step. |
| D3D10 present cost | First two cases from `qualification-queue/goal5/lane3-card3/evidence/matrix-5301.log`, 320×240, one depth-tested pair and 120 timed frames. Timing is a measurement. A current profile and deadline are pending. |
| WDDM capture | `qualification-queue/goal6/card186/evidence/native/outputs/capture-6111.txt`, trial 6111. Saves the old 1280×800 and 1920×1080 luma and chroma observations. |
| WDDM D16 | First six lines of `qualification-queue/goal3.5/BUNDLE-graphics/evidence/trials/14037/d16-msaa4.log`. D24S8 and the current profile still need native receipts. |
| WDDM virtual context and copy | `runs/G03/takeover-264c-20261203T060642Z/evidence/exec-boot2-{context,copy}.txt`. The two SYSTEM invocations use the same boot, Code 0 and d3d12-overlap-trace. PT-20-3 records the 600-second deadline. |
| Mixed native CLI | Legacy executables from `71259b487`, launched with `--unknown` using the private offline loader. Both recordings are argument-only. |

The WGL Microsoft control is Windows GDI Generic with `PFD_GENERIC_FORMAT` and renderer `GDI Generic`. It can check the RGB clear and readback behavior used by the legacy `--generic` mode. Its format need not have alpha storage. The OSVGPU ICD's matching RGBA resize and exact callback receipt still require native evidence. A Microsoft WARP or Basic Render OpenGL ICD capture is unavailable for that expectation. The WGL manifest remains unresolved. [Microsoft PIXELFORMATDESCRIPTOR](https://learn.microsoft.com/en-us/windows/win32/api/wingdi/ns-wingdi-pixelformatdescriptor) · [Microsoft glReadPixels](https://learn.microsoft.com/en-us/windows/win32/opengl/glreadpixels)
