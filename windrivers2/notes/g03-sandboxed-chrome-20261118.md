# G03 sandboxed Chrome on .328

The test guest was `windrivers-w11-03` (domain
`db5dbac5-665e-4250-a037-07d8acc6e558`). Its NVIDIA adapter was Code 0 and
Chrome ran in the active console session (session 1). Both captures used the
stock Chrome for Testing executable with the GPU sandbox and Windows
application control enabled. The local evidence is under
`windrivers2/build/g03-presentation/logs/`.

| Run | Result |
| --- | --- |
| Default Chrome profile, prior .328 run | Chrome blocked WebGL 2 before context creation. |
| D3D11, NVIDIA adapter LUID, Chrome blocklist override, Ganesh with GPU compositing | GPU PID 9352 failed in Skia's output surface setup with `backend_format.isValid()=0` and `willGlFBO0=1`. The replacement GPU process also failed in the same path. The trace does not establish a successful swap-chain present. |
| D3D11, same NVIDIA adapter and blocklist override, offscreen WebGL workload with software browser compositing | The page reported NVIDIA ANGLE, lost context and read four transparent black pixels. GPU PID 12000 logged `0x887A0005` from `ID3D11Device::GetDeviceRemovedReason` and exited with code 34. |

Code Integrity event 3033 records the shader compiler DLL being rejected in
PID 12000 at 20:03:17.658 UTC. The requested signing policy was 8, the
validated policy was 1 and the status was `0xC0000428`. Chrome logged the
device-removed reason in that PID about 1.3 seconds later. Event 3089 under
the same activity ID identifies the test publisher. The compositor run
also logged compiler rejections in PIDs 9352 and 11796. A later Chrome
process, PID 12124, was denied the UMD DLL itself. Both files therefore need
signatures accepted by the Microsoft signing level required by the
sandboxed loader. The local package's valid test catalog and native ANGLE
success do not satisfy that requirement.

The GPU compositor failure still needs a fresh test with compliant
binaries. The earlier session-0 swap-chain error `0x887A0022`
(`DXGI_ERROR_NOT_CURRENTLY_AVAILABLE`) came from headless Chrome. The
console offscreen test reproduced device loss with browser GPU compositing
and DirectComposition disabled, with no interactive swap-chain requirement.
The default WebGL 2 blocklist remains a separate browser decision.

## ETW capture

Start a short private `logman` ETW session before launching the interactive
test profile. Enable the DxgKrnl, DXGI and Direct3D11 providers and collect
the Chrome GPU PIDs with command lines and session IDs. Stop the session,
then open the ETL alongside the Code Integrity Operational log and Chrome
log. Use event 3033's process ID for correlation and pair it with event
3089 via the activity ID. The .328 captures are `presentation-328.etl`
and `offscreen-328.etl`. The presentation capture included 22,595 DxgKrnl
records. The logs do not establish a kernel reset as the cause of the
device-loss HRESULT.

A UMD built with `OSVGPU_DDI_TRACE=1` can also emit its existing DDI trace
messages as ETW strings. Include
`{e8ee0453-1648-43f0-8c79-28577602a90c} 0xffffffffffffffff 4` in the
`logman -pf` provider file. ETW records the originating PID and TID
without requiring file write access in the GPU process. The compiler load
status is emitted before the first owned shader compilation returns. The
signed .329 diagnostic package built successfully and was kept local.
The installed driver stayed at .328.
