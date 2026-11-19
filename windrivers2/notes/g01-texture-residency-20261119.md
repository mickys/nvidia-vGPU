# G01 device-only residency query on .336

G01 was running Windows build 26300 with WDDM 2026.11.19.336
(`oem4.inf`) and Code 0. The loaded SYS SHA-256 was
`a585405664f55eee3440aec00422b1031d5e454daf48f365f98c67a235616f59`.
The adjacent UMD SHA-256 was
`065d809b11759669161c2393610c50570bbb9f83966970989b128d0c53231911`.

The earlier same-binary presentation A/B returned public `S_OK` and status 2
for the app texture query, then failed the next Map and Present with
`DXGI_ERROR_DEVICE_REMOVED` and reason `DXGI_ERROR_DRIVER_INTERNAL_ERROR`.
The no-query hardware control submitted both frames. An earlier same-binary
hardware test also reproduced device removal after querying the swap-chain
back buffer (evidence commit `b825952`). The app-texture A/B stopped after
the first hardware removal and reused that back-buffer result. WARP
submitted both frames with either resource or with the query omitted.

The device-only probe uses the same explicit hardware adapter and requests
feature level 10.1 through D3D11. A clear, copy, and staging Map returned the
expected red pixel and a healthy removal reason. The probe queried a second
app-owned 64×64 default texture that had never been submitted, then sampled the
device removal reason before issuing any more rendering commands.

| Operation | Result |
| --- | --- |
| First Map and pixel check | `S_OK`, RGBA 255,0,0,255 |
| Removal reason after the first Map | `S_OK` |
| QueryResourceResidency | `S_OK`, status 2 |
| Immediately following GetDeviceRemovedReason | `0x887A0020` |
| Second clear, copy, and Map | Skipped after removal |

The initial service-session launch timed out and did not establish a query
result. The first console launch requested unsupported feature level 11.0
and stopped at device creation. The corrected console launch reached the
query once. The probe used no swap chain or Present. Its temporary guest
files and scheduled task were removed.

## Attribution

The device enters the removed state by the time the public residency query
returns. The next frame's Map and Present expose that state. They are
unnecessary to trigger it. DXGI documents status 2 as the fallback during
device removal, so the public query result cannot reveal the callback's
actual enum or the UMD's returned HRESULT. [IDXGIDevice::QueryResourceResidency](https://learn.microsoft.com/en-us/windows/win32/api/dxgi/nf-dxgi-idxgidevice-queryresourceresidency)

In the UMD, `osvgpu_dxgi_residency` queries the kernel allocation through
`pfnQueryResidencyCb`. It performs no MakeResident, fence wait, or render
submission. The cached `resident` bit is used for MakeResident/Evict
bookkeeping and is outside this path. Clearing that bit on query could
lead to an unbalanced residency reference. The callback's allocation-list
form and the UMD's enum and aggregate HRESULT mapping match the published
contract. [Query callback](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dumddi/ns-d3dumddi-_d3dddicb_queryresidency)
[DXGI DDI contract](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/dxgiddi/ns-dxgiddi-dxgi_ddi_arg_queryresourceresidency)
[MakeResident callback](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dumddi/nc-d3dumddi-pfnd3dddi_makeresidentcb)

The miniport has two relevant failure paths. BuildPagingBuffer handles
aperture map/unmap and returns `STATUS_NOT_SUPPORTED` for other operations.
SubmitCommand rejects paging packets. During the probe bracket, the
adapter-wide aperture map count increased from 540 to 559 and unmap count
from 305 to 309. Mode failure count and first submit reject stage stayed
zero, and the completed fence advanced from 2335 to 2388 with the last
submit status zero. These snapshots cover setup and teardown as well as
the query, and do not identify the associated context. The status counters
also have gaps, including the passive-only mode failure recorder. They do
not attribute the query failure to either miniport path.

The unresolved boundary is the return from `pfnQueryResidencyCb` versus
runtime handling of the DXGI DDI result. A correlated observation of the
callback HRESULT, callback enum and final DDI HRESULT would distinguish
those paths. This run does not justify changing driver residency or
paging behavior, so .345 received no driver code changes from this work.

### Trace-enabled .346 follow-up

The offscreen process (PID 5424, console session 1) again read back
the expected red pixel and reported a healthy device before querying.
The public query returned `S_OK` and status 2. The immediately following
device-status check returned `0x887A0020`, and the process exited 2.

Four decoded OSVGPU ETW events identify process 5424 and thread 5452
in their headers. Between 17:32:51.3272524 and 17:32:51.3277616 UTC
they show one queried allocation, callback HRESULT `S_OK`, callback residency 2
(shared memory), and UMD DDI result `0x08760876`
(`S_RESIDENT_IN_SHARED_MEMORY`). The Windows SDK defines that status
as `MAKE_D3DSTATUS(2166)`, and the DXGI DDI contract explicitly requires
it for this callback result. The trace rules out a failed query
callback or an incorrect shared-memory translation. The next
discriminator is whether the same runtime behavior occurs after querying
the already rendered target, with a no-query control on the same build.
Keep the separate gray-flip finding open.

Raw probe output, ETW capture, and the exported event headers with hex
UTF-16LE payloads are in `/tmp/g01-residency-b3SFSE/`
(`result.txt`, `residency.etl`, and `probe-events.xml.txt`).

## Regression

Build from `windrivers2` with
`make build/osvgpu-d3d11-residency-test.exe`. Run once from the interactive
console on the explicit OSVGPU adapter. The failure was reproduced on .336
with exit 2. A passing run requires a healthy device immediately after the
query, followed by a successful second Map with a green pixel. The probe
exits at the first removal and does not issue another query.

The same binary accepts `[hardware|warp [unused|target|none]]`. The
default remains `hardware unused`. Use a separate process for each case.
The `target` case queries the render target after its first successful
readback. The `none` case keeps both textures and skips the query.
The probe reports the adapter obtained from the created device in each run.

The CPU-only UMD harness (`make test-umd`) also checks the translation of
fully resident, shared-memory, and evicted callback statuses, including
aggregate precedence and propagation of a callback failure. It exercises
the DDI implementation with a mocked runtime callback. The native probe
remains the check for device removal across the Windows runtime boundary.
