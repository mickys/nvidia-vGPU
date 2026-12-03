# D3D12 buffer copies on the process channel (card #264), 2026-12-03

Status: built and tested offline only. Not yet run on a guest.
Switches: `OSVGPU_INTERNAL_GPUMMU=1` (miniport) and `OSVGPU_INTERNAL_D3D12=1` (UMD). Both default to 0, and builds with both off are unchanged.

## Choice

A D3D12 direct queue submits through `DxgkDdiSubmitCommandVirtual` to the process's own virtual channel. That channel carries ADA_COMPUTE_A and ADA_A objects but no copy class. The smallest copy path makes FERMI_TWOD_A (0x902d) a child of that channel, on the GR engine that ADA_A also uses. Buffer copies then reuse the one-row Y8 copy (`osvgpu_encode_twod_bytes`). Vulkan COPY_BUFFER already uses this copy on the shared graphics channel, and it matched byte for byte on a guest (trials 2026.11.28.13002/13007).

The COPY0 engine (AMPERE_DMA_COPY_B) was rejected because it would need its own channel, a second VAS bind and cross-channel fencing.

- **Miniport:** escape `OSVGPU_ESCAPE_BIND_PROCESS_COPY` (14).
  - It resolves the process from hContext or hDevice and allocates 0x902d under the process's virtual channel, once per channel.
  - It never builds the channel: only CreateContext does, and in a build with card #175's overlap probe only after the probe's verdict 1. Without a channel the escape answers STATUS_DEVICE_NOT_READY and asks the host nothing.
  - The result is BOUND or REFUSED. A refusal is remembered, the host is not asked again, and nothing is poisoned.
  - A channel rebuilt after a quiesce or reset binds again. If the host refuses during that rebuild, context creation fails with STATUS_NO_MEMORY.
  - A channel that once had the object takes no submission while it lacks it (`osvgpu_wddm_virtual_channel_ready`). So after such a refused rebind the process's older contexts, whose lists may name 0x902d, are refused (`OSVGPU_VIRTUAL_REFUSE_CHANNEL`) with their fences completed, instead of reaching the channel with a SET_OBJECT it would fault on (review B1).
  - Traces: `GpuVaVirtualCopyStatusTrace` and `GpuVaVirtualCopyStateTrace` (stage << 32 | state).
  - The ALLOC_OBJECT encoder (`osvgpu_encode_alloc_twod_isolated`) is built only with the switch, so the default miniport is unchanged.
- **UMD:**
  - The first queue of a device issues the escape through `pfnEscapeCb(hRTAdapter, …)` with the queue's context and hDevice NULL. If that call fails before the miniport answers in the packet, it is made once more with hDevice = hRTDevice.
  - With `OSVGPU_DDI_TRACE=1`, each call leaves three lines (`D3D12 copy escape (hDevice NULL|runtime) call / packet status / class`) and then `D3D12 copy object bound 0|1`.
  - `CopyBufferRegion` records 49-dword 2D copies of up to 65280 bytes each.
  - Bad, out-of-range or overlapping ranges fail the list with E_INVALIDARG, checked over the whole range (the encoder checks each piece only).
  - A valid zero-byte copy records nothing, whether or not the object is bound.
  - Without a bound object, any other copy fails its list with E_OUTOFMEMORY and the device is not removed.
- **Ordering:**
  - The copy's words come before the submission's progress release (WFI).
  - The miniport fence (WFI) follows on the same channel.

## Host behaviour still assumed

1. The host accepts ALLOC_OBJECT 0x902d with an isolated process channel as parent.
2. The 2D engine translates through the process VAS, so the addresses VidMm gave the process are valid.
3. The WFI release orders the copy's writes and makes them CPU-visible. This was measured on the shared channel, not yet on this one.
4. The D3D12 runtime's pfnEscapeCb accepts the runtime adapter handle (hRTAdapter) as `hAdapter`, with the queue's hContext and hDevice NULL. The UMD trace tells the ways this can fail apart:
   - the NULL call fails, the runtime-device call binds: the runtime wants its device handle (handled by the second call);
   - both calls fail alike and `GpuVaVirtualCopyStatusTrace` did not change: the runtime refused the adapter handle or the escape itself;
   - a call succeeds with a non-zero packet status: the miniport refused (`GpuVaVirtualCopyStatusTrace`; a non-GPUMMU miniport does not know operation 14).

None of the four is marked as fact in the code: each place that depends on one says "assumed, not yet measured".

## Reading a fault

- An Xid 69 (class error) on the process channel means a SET_OBJECT of 0x902d reached a channel without the object, or a bad 2D surface. With the B1 check, the first should not happen from this driver.
- An Xid 31 (MMU fault) during a copy means either that assumption 2 is false, or that the application evicted or freed a resource between recording and execution. The miniport checks only the command range of a submission (`osvgpu_wddm_virtual.inc`), and copy addresses are checked only when the list is recorded. The second is an application error under D3D12. So an Xid 31 is evidence against assumption 2 only in a run whose resources stay resident, such as `test_wddm_virtual_native --copy`.

## Not covered

- **Texture copies** (`CopyTextureRegion`, `CopyResource` on textures) need:
  - texture resources with layouts, which are beyond card #29's row-major ones;
  - pitch-linear 2D copies with real formats, or a CE path;
  - block-linear (GOB/tile) layouts once textures are tiled;
  - placed-footprint handling for buffer↔texture copies.
- **Resolve** (`ResolveSubresource`) needs:
  - the MSAA resolve pass (`osvgpu_rgba8_4x_resolve`, a 3D pass) moved onto the process channel;
  - MSAA resources;
  - barriers and state tracking.
- **ResourceBarrier** still fails its list. Copies within a list that depend on each other are not ordered.
