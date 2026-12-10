# Swapchain 661

Run the executable from an interactive Windows desktop. Keep the test window visible and leave the desktop unlocked. WARP renders in software. Desktop duplication always uses a capture device on the adapter physically hosting the window’s output, as required by DXGI.

```powershell
Get-FileHash .\swapchain_661.exe -Algorithm SHA256
.\swapchain_661.exe --api 11        | Tee-Object swap11.log
.\swapchain_661.exe --api 12        | Tee-Object swap12.log
.\swapchain_661.exe --api 11 --warp | Tee-Object warp11.log
.\swapchain_661.exe --api 12 --warp | Tee-Object warp12.log
```

Each invocation selects one rendering API and prints one RESULT per step with the HRESULT, plus a pass/fail summary. A failing step sets exit code 1. An unsupported tearing capability is recorded by the query and counts as an unavailable feature in the tearing-present step. Query fallback values are printed for D3D12. The bgfx creation probe uses its own hidden HWND and reports the inner DXGI HRESULT.

PACING reports median and 95th-percentile milliseconds between completed Present calls, over 120 frames following one warm-up frame. PIXEL reports RGB from actual desktop duplication. The check requires two distinct presented colors in sequence. The two manifests run the hardware variants on the nvumd-discover profile. See swap.md for source-based expectations.

Apply `swap-fix.patch` and then `swap-probe.patch` to the helper 13 work5 and suite 649 baseline. The first patch contains the UMD, miniport and host regressions. The second contains the probe, manifests and build registration. Verify the delivered files with `sha256sum -c SHA256SUMS` from the artifact directory.
