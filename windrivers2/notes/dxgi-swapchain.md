# HWND swap chains on the OSVGPU adapter, card 616

Both manifests exercise ten cases for each of DISCARD, FLIP_SEQUENTIAL and FLIP_DISCARD. They request feature level 10.0 on the selected hardware adapter through the D3D10.1 and D3D11 runtimes. The table describes callable paths in the source. Actual route selection, composition and displayed pixels require native results.

| Case | Windowed DISCARD | FLIP_SEQUENTIAL and FLIP_DISCARD | Source path and probe |
|---|---|---|---|
| Create | Implemented | Implemented allocation path | DXGI creates BGRA8 buffers through CreateResource or OpenResource. Check creation and a visible first frame. |
| Present interval 0 | Implemented blit | Implemented rotation and MMIO flip, DMA flip missing | UMD Present orders writes and calls pfnPresentCb. DXGI can invoke Blt or RotateResourceIdentities. The kernel supports blit DMA and plain MMIO flip. Check staging and desktop pixels. |
| Present interval 1 | Implemented blit | Same flip routes as interval 0 | The runtime schedules the interval. DxgkDdiSetVidPnSourceAddress and the virtual vblank path handle scanout. Check the next frame colour. |
| DXGI_PRESENT_TEST | Runtime | Runtime | Visibility query can complete above the UMD. Check that the desktop retains the prior colour and that the next real Present shows the new colour. |
| ResizeBuffers | Implemented | Implemented | Release back-buffer references, flush, destroy and recreate buffers. Check new client dimensions, staging and desktop. |
| ResizeTarget | Runtime window resize | Runtime window resize | Resize the windowed target, check its client area, resize buffers and present. A windowed resize need not invoke SetDisplayMode. |
| SetFullscreenState(TRUE) | Implemented mode callback | Implemented mode callback, flip route dependent | DXGI can invoke SetDisplayMode on a primary. The UMD submits pending work, makes the primary resident and invokes pfnSetDisplayModeCb. CommitVidPn validates a changed mode. Verify exclusive state, resize and present. |
| SetFullscreenState(FALSE) | Implemented mode transition path | Implemented mode transition path | DXGI restores windowed state and can change the VidPn. Check state, new buffer dimensions and the displayed frame. |
| GetFrameStatistics | Runtime, limited in windowed blit | Runtime, timing path implemented | No UMD statistics callback. Flip statistics depend on runtime present history and display timing. Check count progress and QPC order after a displayed flip. |
| Occlusion | Runtime | Runtime | Minimize and issue TEST. Expect DXGI_STATUS_OCCLUDED for blit and S_OK for flip. Restore and verify the next frame. |

The callbacks are published in src/um/osvgpu_umd_stub.c. The KMD in src/kmd/wddm.c advertises FlipOnVSyncMmIo and accepts a plain flip without a DMA buffer. Its DMA Present branch rejects Flip, RedirectedFlip and FlipWithMultiPlaneOverlay. A flip-model HWND alone does not establish that Windows selects any of these kernel requests. Neither manifest requires an overlay.

The probe compares a mapped staging copy before each visible Present and a 3×3 screen BitBlt at the client centre after it. Use an interactive desktop on the adapter's attached output. Local mock coverage includes residency failure before SetDisplayModeCb, propagation of callback failure, Present ordering, logical buffer rotation and pitched blits. The manifests judge native behaviour independently for each API and model.

Microsoft documents MMIO submission, flip statistics and the occlusion status in [DxgkDdiPresent](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dkmddi/nc-d3dkmddi-dxgkddi_present), [DXGI flip model](https://learn.microsoft.com/en-us/windows/win32/direct3ddxgi/dxgi-flip-model) and [DXGI status](https://learn.microsoft.com/en-us/windows/win32/direct3ddxgi/dxgi-status).
