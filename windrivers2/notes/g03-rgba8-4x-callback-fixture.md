# G03 RGBA8 4x callback fixture

The public D3D11 probe stopped at zero RGBA8 4x quality levels on the
installed G03 .330 NVIDIA adapter. Its child exit was 2. The matched WARP
control exited 0 after two exact 209-pixel readbacks. The WARP control
used a partial sample mask, which the experimental driver path rejects.
See [the native probe record](g03-rgba8-4x-milestone-20261119.md).

Use a local Windows or Wine process with the WDK ABI test executable and
the matching UMD DLL. Build `test_umd_draw.exe` and
`osvgpu-wddm-umd.dll` with `OSVGPU_ENABLE_D3D10_CLEAR=1`. Set
`OSVGPU_INTERNAL_RGBA8_4X=1` for the opt-in DLL and `=0` for the control
DLL. Use separate build directories.

```text
test_umd_draw.exe --rgba8-4x-on <absolute-path-to-opt-in-umd>
test_umd_draw.exe --rgba8-4x-off <absolute-path-to-control-umd>
```

The fixture logs the DLL path and enters through `OpenAdapter10`, device
creation, and the returned DDI table. In both modes it checks the public
format and quality gates. The control rejects private 4x creation before
allocation. The opt-in test creates a 9×5 RGBA8 4x render target and a
separate 1x resolve target. Mock runtime callbacks validate the allocation
descriptors, make the target resident, validate and encode the clear and
draw packets using the shared C997 encoders, and write their results into
allocation-specific software mappings. The draw uses mock uploaded shader
objects and models coverage for a triangle with a vertical edge at x=4.5.

The real UMD resolve reads the source lock mapping and writes the disjoint
destination lock mapping. The fixture compares all 45 pixels after clear
and again after draw, including the half-covered column and half-up
rounding. It also checks all destination padding, source unlock on failed
destination lock, the preserved first result after that failure, successful
retry, eviction, and deallocation. The lock mappings differ from the
pointers passed to allocation, so direct access to those original pointers
cannot satisfy the readback checks.

Native qualification still needs a supported private path to the candidate
on G03. This fixture provides offline allocation-to-resolve coverage with
a mock runtime and software raster output. It leaves real KMD allocation,
GPU shader execution, C997 raster output, and Windows scheduler lock
ordering unverified. The public capability rules and the G03 baseline
remain in place.
