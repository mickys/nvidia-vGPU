## CUVID allocation is refused despite matching the kind-0x80 parser (2026-12-10T07:56:25Z)

Spike’s kind80cap run (#594) on c04 used nvumd-discover artifact 8c344351 and logged zero new host Xids. All ten decoder capability attempts captured identical descriptors with +0x30=0x1000, +0xC6=0, and +0x10E=0. The captured descriptor passed the osvgpu kind-0x80 parser and discovery admission checks.

CreateAllocation returned 0xC000000D (STATUS_INVALID_PARAMETER) in all ten attempts. Every cuvidGetDecoderCaps call and cuvidCreateDecoder returned 2. NVDEC remains Failing.

It remains open whether dxgkrnl refuses the call before the osvgpu DDI. The next run will compare the KMD refusal trace before and after the call.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v3-c04-kind80cap/ (decode/cuvid657.txt, decode/kind80-check.txt, decode/kind80-fields.txt, and run-1/probe-stdout.txt).

## 610/3 reverts the GPU-MMU budget assignment (card #610) (2026-12-10T09:55:04+02:00)

610/3 (6c23c9e8) merged into main as e47a7cc25. It reverts the GPU-MMU aperture’s NonLocalBudgetGroup assignment and retains the 0x01000140 context-destroy reply.

Expected: no bugcheck, since the 610/2 line that crashed is removed, and cuMemAllocHost keeps returning OUT_OF_MEMORY. Native result pending. The host-memory budget fix remains open as 610/4.

The coordinator lifted the GPU-MMU lane hold for artifacts containing 6c23c9e8 (tmp/runs/COORD-PT/LOG.md, 07:55:07Z).

## Rounds tool workflow changes merge (card #620) (2026-12-10T09:54:35+02:00)

Main 377169d52 integrates queue 620/3 (16517bc9). The tool bundle adds a gate step-cache skip for tool builds, a gate admission handoff, and buffered sandbox arguments. It reduces the stop polling interval from 5 s to 2 s.

## FFmpeg kit v3 shared transcode fails on c01 (2026-12-10T07:27:22Z)

Spike’s c01 rerun (#594) used FFmpeg kit v3 and nvumd-discover artifact 8c344351. The shared transcode step returned -40 (AVERROR(ENOSYS)) and failed. The host logged zero new Xids.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v3-c01-ffv3-run1/ (pass-criteria.txt, run-1/probe-stdout.txt, and run-1/ffmpeg-results/transcode_shared.log).

## Corrected D3D11 FL10 group A passes 25 of 25 (card #640) (2026-12-10T07:24:45Z)

Spike’s c04 rerun (#594) used suite2 (1161383c) on nvumd-discover artifact 8c344351. The suite corrects ±1 code-value rounding in the WARP reference comparison. At D3D11 feature level 10.0, group A passed all 25 cases with zero failures, zero skips, and zero new host Xids. This supersedes the earlier 13/25 result.

Extended group B remains at 4/16. Its next rerun awaits a build with helper 15’s b-01 through b-12 changes in the next #625 ref. The combined conformance row remains Partial.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v3-c04-suite2-A/ (pass-criteria.txt, run-1/probe-stdout.txt, and run-1/hashes.txt).

## CUVID trace identifies kind-0x80 allocation refusal (card #657) (2026-12-10T07:18:35Z)

The c01 probe cuvid_trace_657 (685a07d5) used in-process D3DKMT hooks with nvumd-discover artifact 8c344351. cuCtxCreate_v2 and cuvidCreateVideoParser returned 0. cuvidGetDecoderCaps returned 2 for H.264, HEVC, AV1, VP9, and MPEG-2 at both 8 and 10 bit, and cuvidCreateDecoder returned 2. The host logged zero new Xids.

In each of the ten capability-query windows, the only failed call was D3DKMTCreateAllocation, which returned NT status 0xC000000D for a 590-byte kind-0x80 private descriptor with the size field at offset 0xC6 equal to zero. The escapes 0x01000021, 0x0100000F, and 0x05000024 (RM command 0x00809908) succeeded in the same windows.

This is the same allocation kind that blocked NVENC. Artifact 8c344351 predates the kind-0x80 admission in 609/2 and 609/3. The next run will repeat the trace on the 609/3 artifact f79fb7c3. NVDEC remains Failing.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v3-c01-cuvid657-run2/ (decode/cuvid657.txt, pass-criteria.txt, run-1/probe-stdout.txt, and run-1/hashes.txt).

## Isolated CUDA trials identify context re-create failure after full teardown (card #639) (2026-12-10T07:14:26Z)

The c01 ffrepro_639 run on nvumd-discover artifact 8c344351 completed 18 isolated trials with zero new host Xids. All eight target creates after destruction of the last live context returned 999 (CUDA_ERROR_UNKNOWN). The ten other target creates succeeded, including all four second creates with the first context popped and still live. The second create worked on the original thread and on a worker thread. No cuCtxCreate call returned 2.

The tested path supports one CUDA connection per process. A second live context works when the first is popped and kept live. Re-creating after full teardown returns 999.

The sequence is consistent with the previously investigated context-destroy escape 0x01000140, which 610/3 keeps answered. The failing kernel operation and the effect of 610/3 on these isolated trials remain unverified. Both nvEncOpenEncodeSessionEx calls returned 2 (NV_ENC_ERR_UNSUPPORTED_DEVICE) on this artifact, which predates the #609 fixes.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v3-c01-ff639-run1/ (pass-criteria.txt and run-1/probe-stdout.txt). The trial-by-trial analysis is in tmp/runs/astra/06/analysis/ff639.md.

## Video memory budget baseline for 610/4 (card #636) (2026-12-10T07:07:15Z)

The c01 vidmem_budget_636 probe on nvumd-discover artifact 8c344351 reported FAIL. The local and non-local budget queries both returned success, and the reported non-local budget was zero. The host logged zero new Xids.

This is the expected pre-fix baseline for 610/4, which reworks the video memory budget groups.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v3-c01-budget636-run1/ (pass-criteria.txt and run-1/probe-stdout.txt), with the lane result in tmp/runs/spike594/601-v3/RESULTS-astra.log.

## OpenGL group A baseline on the Microsoft GDI renderer (card #642) (2026-12-10T07:06:25Z)

The c04 gl_suite group A run on nvumd-discover artifact 8c344351 reported zero passes, 32 failures, and zero skips. The artifact had no registered osvgpu OpenGL ICD, and the suite rejected the Microsoft GDI renderer because it requires the osvgpu renderer. The host logged zero new Xids.

The result provides a Microsoft GDI baseline. The osvgpu OpenGL status is unchanged.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v3-c04-gl642-run1/ (pass-criteria.txt and run-1/probe-stdout.txt), with the lane result in tmp/runs/spike594/601-v3/RESULTS-astra.log.

## Graphics UMD paths and functional tests merge (card #615) (2026-12-10T09:06:09+02:00)

Main merge 49fbc478c integrates queue 615/1 (commit 57136da5, queue tree 50ab4ae2) after narrow review R615a accepted it. Native validation is pending.

The bundle adds D3D12 root signature, pipeline, and copy-barrier paths, D3D9 indexed draws and E_NOTIMPL slots, and an OpenGL 3.3 core context path. It also adds MSAA copy and resolve, rotated and stretched DXGI Blt, and 25 functional tests.

The OpenGL ICD now advertises WGL_ARB_create_context and accepts only 3.3 core requests. Legacy context requests such as those used by GLFW may fail until the follow-up lands.

## NVIDIA CUDA 12.2.2 redistributable libraries pass 9 of 11 tests (card #637) (2026-12-10T07:03:52Z)

The c01 run exercised NVIDIA’s public CUDA 12.2.2 redistributable libraries on the osvgpu kernel driver with nvumd-discover artifact 8c344351 and cudalibs_637 (c9746ede). Each test ran in a fresh child process with CUDA_DEVICE_MAX_CONNECTIONS=1. The host logged zero new Xids.

Nine tests passed: CUDA runtime malloc and memcpy, cuBLAS SGEMM, SAXPY and SDOT, cuFFT 1D C2C, cuRAND XORWOW and Philox, cuSPARSE SpMV, and nvJitLink create and destroy.

Two tests failed. cuFFT cufftPlan2d returned 8. NVRTC compiled to PTX successfully, then cuModuleLoadData returned 221 (CUDA_ERROR_JIT_COMPILER_NOT_FOUND). Missing PTX JIT library staging is a possible cause and remains unverified.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v3-c01-libs637-run1/ (pass-criteria.txt, run-1/probe-stdout.txt, and run-1/hashes.txt), with the lane result in tmp/runs/spike594/601-v3/RESULTS-astra.log.

## NVUMD submit guard and larger allocations merge (card #613) (2026-12-10T09:03:08+02:00)

Main merge 4d6229364 integrates queue 613/1 (commit 0685b4e6, queue tree afc86457) after narrow review R613a accepted it. The changes apply only to nvumd-probe and nvumd-discover. The default build is unchanged.

The bundle adds an NVUMD submit guard, raises the single-allocation cap from 64 MiB to 1 GiB using 64 MiB host objects, and raises the aperture to 4 GiB. It also adds a trace prefix and discover replay fixtures.

Native validation is pending. The GPU-MMU lane hold was lifted after 610/3 merged, for artifacts containing the revert. On the first native run, the reviewer asked to check how much guest memory the 4 GiB aperture pins, whether the submit guard refuses work, and whether a failed allocation blocks later submits.

## Initial WARP comparisons give D3D10 25/25 and D3D11 FL10 13/25 (card #640) (2026-12-10T07:02:47Z)

The c04 runs used d3d11_suite_640 (7ce8e218) and nvumd-discover artifact 8c344351. Each case was compared against WARP in a fresh child process. The host logged zero new Xids.

Group A10 used D3D10CreateDevice1 and passed all 25 cases against WARP.

Group A initially passed 13 of the same 25 cases against WARP on a D3D11 device at feature level 10.0. The corrected suite2 rerun supersedes that group A result with 25/25 on the same driver artifact.

The initial group A mismatches were solid-triangle, indexed-quad, constant-buffers, cull-back, cull-front, depth-less-clear, dynamic-buffer, instancing, scissor, staging-pitch, viewport-offset, and wireframe.

Extended group B passed four of 16 cases. Seven failures occurred during setup or lacked a reference, four cases mismatched WARP, and the stream-output-drawauto child process crashed with 0xC0000005.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v3-c04-d3ds640-A10/, partd-v3-c04-d3ds640-run1/, and partd-v3-c04-d3ds640-B/ (pass-criteria.txt and run-1/probe-stdout.txt in each), with the lane results in tmp/runs/spike594/601-v3/RESULTS-astra.log.

## Desktop capture to NVENC stops at session open (card #641) (2026-12-10T06:56:02Z)

On c02 with nvumd-discover artifact 8c344351, capture_nvenc_641 failed at nvEncOpenEncodeSessionEx with 1 (NV_ENC_ERR_NO_ENCODE_DEVICE) and encoded zero frames. The host logged zero new Xids. NVENC remains Blocked.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v3-c02-cap641-run1/ (pass-criteria.txt and run-1/probe-stdout.txt), with the lane result in tmp/runs/spike594/601-v3/RESULTS-astra.log.

## Sample app logs identify device creation failures (2026-12-10T06:55:03Z)

Review of the c01 sample-app run on nvumd-discover artifact 8c344351 identified device creation errors ahead of the renderer errors. The host logged zero new Xids.

The D3D11 sample logs start with D3D11CreateDevice returning 0x80070057 (E_INVALIDARG), before rendering. All nine launches produced zero frames.

The D3D12 sample logs also show D3D12CreateDevice returning 0x887A0004 (DXGI_ERROR_UNSUPPORTED). All nine launches produced zero frames.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v3-c01-apps2-run1/run-1/appres/ (00-helloworld-D3D11.stderr and the D3D12 sample stderr files), with the lane finding in tmp/runs/spike594/601-v3/RESULTS-astra.log.

## NVIDIA graphics rerun reproduces Vulkan failure and logs OpenGL loader error 126 (2026-12-10T06:52:24Z)

The c04 rerun on nvumd-discover artifact 8c344351 failed with zero new host Xids. Through NVIDIA’s Vulkan ICD, vkCreateInstance returned 0 and vkEnumeratePhysicalDevices returned -3 (VK_ERROR_INITIALIZATION_FAILED).

OpenGL ran on the Microsoft renderer. The NVIDIA ICD failed to load with Windows error 126 (module not found), pointing to a missing DLL dependency. The missing module has yet to be identified.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v3-c04-graphics-run2/ (pass-criteria.txt and run-1/probe-stdout.txt), with the lane result in tmp/runs/spike594/601-v3/RESULTS-astra.log.

## Desktop readback and DWM timing repeat on c01 (2026-12-10T06:50:50Z)

The c01 rerun on nvumd-discover artifact 8c344351 logged zero new host Xids.

At 1920 × 1080, the median DWM vblank gap was 34.53 ms against the declared 16.67 ms period. AcquireNextFrame p50 was 34.69 ms, desktop CopyResource p50 was 55.77 ms, and desktop Map p50 was 0.02 ms. The guest did not offer 1280 × 720 at 60 Hz.

The measurements reproduce the slow desktop copy and roughly 29 Hz DWM cadence seen in run 1. This artifact has no fix. The kit marked the aggregate run as failed after the unsupported mode and absence of a final benchmark result. The 1080p measurements were captured.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v3-c01-readback-run2/ (pass-criteria.txt and run-1/probe-stdout.txt), with the lane result in tmp/runs/spike594/601-v3/RESULTS-astra.log.

## CUDA group G validates seven workloads before the kit timeout (card #610) (2026-12-10T06:47:44Z)

On c04 with nvumd-discover artifact 8c344351, cuda_suite_g (be55fc43) recorded passing checks for SGEMM, N-body, Mandelbrot, SHA-256, radix, Jacobi, and histogram. These workload kernels ran and produced the expected results. The host logged zero new Xids.

The kit killed the probe at its 360 s cap. The probe did not emit a final RESULT line. Group G is INCOMPLETE.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v3-c04-g-G-run1/ (pass-criteria.txt and run-1/probe-stdout.txt), with the lane result in tmp/runs/spike594/601-v3/RESULTS-astra.log.

## D3D11 and D3D12 sample app harness records 18 failures (2026-12-10T06:46:50Z)

The sample app run on c01 with nvumd-discover artifact 8c344351 failed and logged zero new host Xids.

All 18 sample runs produced zero frames, nine each on D3D11 and D3D12. Both metaballs runs exited 2 with a frame-count or scene-selection error. The other 16 exited 3 after errors importing OpenGL functions and reporting a renderer different from the one requested. The cause remains uninvestigated. The harness is a possibility given the separate ImGui D3D11 passes.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v3-c01-apps2-run1/ (pass-criteria.txt, run-1/probe-stdout.txt, and run-1/appres/summary.txt), with the lane result in tmp/runs/spike594/601-v3/RESULTS-astra.log.

## NVENC opens zero of 20 session variants on 609/3 (card #630) (2026-12-10T06:41:50Z)

The c02 matrix used nvumd-discover artifact f79fb7c3 (609/3) and probe nvenc_open_630 with matching guest and host SHA-256 1f6deaa7121823e5e2f9ab9f8a855e214b3b5b46a4a34b5066db951ba5dd2f02. None of the 20 variants opened or encoded. The host logged zero new Xids.

All eight CUDA-device variants returned 10 (NV_ENC_ERR_OUT_OF_MEMORY) from nvEncOpenEncodeSessionEx across default and blocking synchronization and NVENC API versions 12.1, 12.0, 11.1, and 10.0. Changing the requested API version did not change the result.

All four D3D11-device variants returned 1 (NV_ENC_ERR_NO_ENCODE_DEVICE) at session open. All four D3D11 variants with the video-support flag returned 0x887A0004 (DXGI_ERROR_UNSUPPORTED) at D3D11CreateDevice. All four D3D9Ex variants returned 0x8876086C (D3DERR_INVALIDCALL) at CreateDeviceEx with the D3D9 HAL disabled in the lane profile.

NVENC remains Blocked. The 609/4 mapping fix is the next lead.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v3-c02-630-nvenc-open/ (pass-criteria.txt, run-1/probe-stdout.txt, and run-1/hashes.txt).

## ImGui D3D10 and D3D11 pass again in the application rerun (2026-12-10T06:40:23Z)

On c01 with nvumd-discover artifact 8c344351, Dear ImGui D3D10 and D3D11 each rendered eight frames. Both frame signatures passed the host judge again. The host logged zero new Xids.

Dear ImGui D3D12 failed at CreateDescriptorHeap(RTV) with 0x8007000E (E_OUTOFMEMORY), matching the Direct3D baseline. GLFW gears, vkcube, and Dear ImGui D3D9 produced no frame.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v3-c01-apps-run2/ (pass-criteria.txt, run-1/probe-stdout.txt, and decode/judge-apps.txt).

## CUDA group F passes 12 of 13 execution tests (card #610) (2026-12-10T06:37:14Z)

The c04 run on nvumd-discover artifact 8c344351 recorded 12 passes and one failure. Only two-contexts failed, with CUDA error 999 at cuMemFree_v2. The failure was at memory free in the two-context workload. In the later isolated FF639 trial, a second live context was created successfully. The host logged zero new Xids, and the CUDA suite remains Partial.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v3-c04-ef-F-run1/ (pass-criteria.txt and run-1/probe-stdout.txt).

## Software H.264 meets 720p60 and 1080p30 targets on two vCPUs (card #628) (2026-12-10T06:36:06Z)

The software encode benchmark on nvumd-discover artifact 8c344351 reported RESULT bench PASS and zero new host Xids.

On the two-vCPU c01 guest with AVX2 colour conversion, software H.264 reached 59.9 fps at 720p60 (about 31% CPU) and 30 fps at 1080p30 (about 30% CPU). It measured 47.7 fps at 1080p with a 60 fps target and about 26 fps at 1440p.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v3-c01-628-bench-run1/ (pass-criteria.txt and run-1/probe-stdout.txt).

## Live H.264 stream seg2 stops at kit argument validation (2026-12-10T06:36:06Z)

The stream_620 seg2 run on c02 with nvumd-discover artifact 8c344351 exited 1 after reporting RESULT arguments=1 and RESULT stream FAIL. The kit passed invalid launch arguments, so the run is void for driver qualification. The host logged zero new Xids.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v3-c02-620v3-seg2/ (pass-criteria.txt and run-1/probe-stdout.txt).

## FFmpeg 7.1.5 reaches NVENC session open with API 11.1 (2026-12-10T06:32:28Z)

The c02 FFmpeg 7.1.5 run used NVENC API 11.1, CUDA_DEVICE_MAX_CONNECTIONS=1, and nvumd-discover artifact 8c344351, which predates the #609 driver fixes. The API version check cleared and h264_nvenc reached OpenEncodeSessionEx, which returned unsupported device (2).

CUVID still returned 2 (out of memory) at the decoder capability query. Software encode and gdigrab passed, and the host logged zero new Xids. FFmpeg remains Partial.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v3-c02-ffmpeg-old-maxconn/ (pass-criteria.txt, decode/judge-ffmpeg.txt, and run-1/ffmpeg-results/h264_nvenc.log).

## CUDA group E passes 12 of 18 memory and async tests (card #610) (2026-12-10T06:31:35Z)

The c04 run on nvumd-discover artifact 8c344351 recorded 12 passes and six failures with zero new host Xids. Page-locked, host-register, managed, async-cross-stream, meminfo-1GiB, and alloc-2GiB all returned CUDA error 2 (out of memory).

Pinned host memory (cuMemAllocHost and cuMemHostRegister) and unified memory (cuMemAllocManaged) failed. The 1 GiB and 2 GiB device allocations succeeded, and cuMemcpyDtoH returned 2 during readback in both tests.

Artifact 8c344351 predates the 610/2 host-memory budget change. The budget change was reverted after the guest crash, and 610/4 will rework it. The CUDA suite remains Partial.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v3-c04-ef-E-run1/ (pass-criteria.txt and run-1/probe-stdout.txt).

## CUVID still fails decoder capability queries with one CUDA connection (card #616) (2026-12-10T06:30:32Z)

On c01 with nvumd-discover artifact 8c344351 and CUDA_DEVICE_MAX_CONNECTIONS=1, cuCtxCreate_v2 returned 0. All three cuvidGetDecoderCaps calls returned 2 (out of memory), and zero frames were decoded or displayed. The host logged zero new Xids. NVDEC remains Failing.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v3-c01-616c-cuvid-maxconn/ (pass-criteria.txt and run-1/probe-stdout.txt).

## NVIDIA OpenCL groups A and B pass 21 of 22 listed tests (card #629) (2026-12-10T06:26:45Z)

On c01 with nvumd-discover artifact 8c344351, group B recorded ten passes, zero failures, and one suite skip. The near-max-alloc check was skipped because the reported maximum exceeded 256 MiB. With group A’s 11 passes, the combined count is 21 passes, zero failures, and one skip. The host logged zero new Xids.

OpenCL is Native pass for groups A+B with the Khronos Vendors registry entry and CUDA_DEVICE_MAX_CONNECTIONS=1 set only in the probe process environment.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v3-c01-629-ocl-B/ (pass-criteria.txt and run-1/probe-stdout.txt). Group A and its clean stop are documented in the previous entries.

## FFmpeg reaches decoder capability queries with one CUDA connection (2026-12-10T06:26:00Z)

On c02 with nvumd-discover artifact 8c344351 and CUDA_DEVICE_MAX_CONNECTIONS=1, software encode and gdigrab passed, and the host logged zero new Xids.

Both NVENC encoders still returned -40. The BtbN build requires NVENC API 13.0 and the NVIDIA 539.72 library reports 12.1. An FFmpeg 7.1.5 kit targeting API 12.x is running.

CUVID and CUDA decode reached cuvidGetDecoderCaps and returned out of memory. The gdigrab, hwupload_cuda, and NVENC pipeline failed at cuCtxCreate with CUDA_ERROR_UNKNOWN. ddagrab and dda_nvenc still fail at D3D11 device creation with 0x887a0004. FFmpeg remains Partial.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v3-c02-ffmpeg-maxconn/ (pass-criteria.txt, decode/judge-ffmpeg.txt, and run-1/ffmpeg-results/).

## First native Direct3D baseline on osvgpu user-mode drivers (card #627) (2026-12-10T06:24:55Z)

On c04 with nvumd-discover artifact 8c344351, the first Direct3D baseline on the osvgpu user-mode drivers logged zero new host Xids.

D3D10. Device creation, clear, copy, and map passed on the osvgpu UMD. All 16 readback pixels matched.

D3D11. Device creation, clear, copy, and map passed on the osvgpu UMD. All 16 readback pixels matched.

D3D12. Device, queue, allocator, command list, and render target creation succeeded on the osvgpu UMD. CreateDescriptorHeap(RTV) returned 0x8007000E (E_OUTOFMEMORY), ending the test.

D3D9. CreateDeviceEx returned 0x8876086C (D3DERR_INVALIDCALL) in nvumd-discover, where the internal D3D9 HAL is disabled. A HAL-enabled run is required for a D3D9 verdict.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v3-c04-627-d3dfirst/ (pass-criteria.txt and run-1/d3d627/parent-stdout.txt).

## Lane confirms NVIDIA OpenCL group A pass and clean stop (card #629) (2026-12-10T06:21:22Z)

The lane worker confirmed all 11 OpenCL group A passes on c01 with nvumd-discover artifact 8c344351 and zero new host Xids. Stop job child-20261210T062102Z-647f09c9 completed cleanly with rc 0 and c01 was confirmed shut off.

The Native pass remains scoped to group A with the Khronos Vendors registry entry and CUDA_DEVICE_MAX_CONNECTIONS=1 in the probe process.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v3-c01-629-ocl-A/ (pass-criteria.txt and child-stop.txt).

## NVIDIA OpenCL group A passes natively on osvgpu (card #629) (2026-12-10T06:21:01Z)

On c01 with nvumd-discover artifact 8c344351, opencl_suite_629 (guest and host SHA-256 c8b549e20c2f777d6aa29e335518326363a1df5df83fc3098e19bbbdb4629bff) reported RESULT opencl suite PASS. Group A recorded 11 passes, zero failures, and zero skips. Enumeration, context and queue creation, 4 KiB, 1 MiB and 64 MiB buffers, source build, vector addition, queue modes, events, map and unmap, and sub-buffers passed. The 1 MiB and 16 MiB pipelines also passed. The host logged zero new Xids.

The run used the NVIDIA ICD registered under Khronos Vendors and set CUDA_DEVICE_MAX_CONNECTIONS=1 only in the probe process environment. The OpenCL row is Native pass for group A with these conditions. Group B is running.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v3-c01-629-ocl-A/ (pass-criteria.txt, run-1/probe-stdout.txt, and run-1/hashes.txt).

## CUDA group D2 reports six failures in multi-context cases (card #615) (2026-12-10T06:17:24Z)

On c04 with nvumd-discover artifact 8c344351, CUDA group D2 recorded zero passes, six failures, and zero skips. The multi-context workload cases returned CUDA error 2, including in serial trials. The host logged zero new Xids.

The later isolated FF639 test showed that a second live context can be created with the first popped. The CUDA suite remains Partial.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v3-c04-615-D2-run1/ (pass-criteria.txt and run-1/probe-stdout.txt).

## 609/4 addresses the GPFIFO alias overlap (card #609) (2026-12-10)

The driver worker traced MAP_MEMORY_DMA returning NV_ERR_NO_MEMORY (0x51) at 0x1_0000_0000 to an overlap with the driver’s own host-placed GPFIFO alias from card #175. The refused map was for the kind-0x80 allocation.

Queue 609/4, tree 38d4543d, addresses the overlap and awaits narrow review. NVENC remains Blocked.

The refusal is documented in tmp/runs/astra/03/video2/run11.md using the timed diagnostic trace from tmp/runs/spike594/601/evidence/partd-v3-run11b-nvenc/.

## Segment lint reproduces the 610/2 regression offline (cards #610 and #611) (2026-12-10)

The new segment lint fails on 610/2 for all three GPU-MMU profiles and passes on the parent and on 610/3. It ships in 611/1. This isolates the segment configuration defect offline. Native validation of 610/3 is pending.

## Single-connection limit explains CUDA context failures (card #623) (2026-12-10T06:11:39Z)

On c01 with nvumd-discover artifact 8c344351, partd-v3-c01-623b-ffrepro ran 20 fresh-process trials changing one variable at a time. Every trial with CUDA_DEVICE_MAX_CONNECTIONS=1 that reached context creation succeeded. Unset, 2, 8, inherited-unset, and minimal-unset all returned CUDA error 700. The kernel trace recorded five multi-connection refusals, matching those five failures.

The tested osvgpu path supports one CUDA connection (channel) per process. NVIDIA’s default requests more. This explains the context failures in FFmpeg, OpenCL (clCreateContext=-9999), CUVID v1, and ffrepro. The workaround is CUDA_DEVICE_MAX_CONNECTIONS=1. KMD multi-connection support is in progress. The OpenCL rerun passed group A with the process-scoped variable and the Khronos Vendors registry entry. CUVID and FFmpeg reruns are tracked separately.

The probe reported INCOMPLETE because the unrelated cwd-ffkit trial could not set up its directory. The host logged zero new Xids. Retained evidence: tmp/runs/spike594/601/evidence/partd-v3-c01-623b-ffrepro/ (run-1/probe-stdout.txt and decode/params-norm.reg).

## Corrected CUDA group D passes 13 of 15 listed tests (card #615) (2026-12-10T06:09:15Z)

On c04 with nvumd-discover artifact 8c344351, the corrected group D suite recorded 13 passes, one failure, and one skip. This followed the earlier result of one pass and 13 failures after a context cascade. Of the 14 tests executed in the rerun, only device-uuid failed: the driver returned an all-zero UUID, a known gap. The host logged zero new Xids. The overall CUDA suite remains Partial.

Retained evidence: tmp/runs/spike594/601/evidence/partd-v3-c04-615-D-run3/ (pass-criteria.txt and run-1/probe-stdout.txt).

## Accepted-probe run 12 records a clean NVENC session-open failure (card #609) (2026-12-10T06:08:20Z)

Run 12 is the result of record for #609/3 on c02 with artifact f79fb7c3. The guest and host hashes match the accepted probe 284f670f. cuInit, cuCtxCreate, and NvEncodeAPICreateInstance all returned 0. nvEncOpenEncodeSessionEx returned 10 (NV_ENC_ERR_OUT_OF_MEMORY). cuCtxDestroy and EXIT both returned 0, the earlier c0000005 crash did not recur, and the host logged zero new Xids. NVENC remains blocked.

Retained evidence: tmp/runs/spike594/601/evidence/partd-v3-run12-nvenc/ (pass-criteria.txt, run-12/hashes.txt, and run-12/probe-stdout.txt).

## Application judge confirms ImGui passes and narrows the failures (2026-12-10)

The host judge confirmed the Dear ImGui D3D10 and D3D11 frames on the native c01 run with artifact 8c344351. vkcube selected the osvgpu Vulkan ICD, which reports transfer-only support and lacks swapchain support. GLFW gears could not create a window. Dear ImGui D3D9 and D3D12 exited silently, and probe v2 prints the failing call.

Retained evidence: tmp/runs/spike594/601/evidence/partd-v3-c01-apps-run1/ (decode/judge-apps.txt and run-1/appres/).

## Known infrastructure issue: guest clones share a static address (2026-12-10)

The current guest base has DHCP disabled and a static address of 192.168.88.210. Every clone boots with that address, so only one guest has network access at a time. The address conflict explains the guest-to-edi TCP timeout in the live H.264 stream run (stream_620).

Until a new base is built, the lane sets a free address inside the test guest for each run. Source: coordinator report.

## Native desktop readback and DWM timing at 1920 × 1080 (2026-12-10T06:06:35Z)

On c01 with nvumd-discover artifact 8c344351, CopyResource to staging took 17.2 ms at p50 from an osvgpu render target and 58.7 ms at p50 from the duplicated desktop (71.4 ms at p95). AcquireNextFrame took 37.2 ms at p50. Map took about 0.02 ms and the client memcpy took about 0.9 ms at p50.

Desktop-surface copies were slow. Observed DWM vblank gaps were 34.57 ms at p50 against a declared 16.67 ms period, or about 29 Hz versus the declared 60 Hz. The 1280 × 720 mode was unavailable in this run (ChangeDisplaySettings CDS_TEST returned -2). The host logged zero new Xids.

Retained evidence: tmp/runs/spike594/601/evidence/partd-v3-c01-readback-run1/ (run-1/probe-stdout.txt and pass-criteria.txt).

## NVIDIA graphics libraries fail qualification on osvgpu (2026-12-10T06:01:53Z)

The first graphics run on c04 with nvumd-discover artifact 8c344351 failed and logged zero new host Xids. Through NVIDIA’s Vulkan ICD, vkCreateInstance resolved and returned 0, but vkEnumeratePhysicalDevices returned -3 (VK_ERROR_INITIALIZATION_FAILED).

NvAPI_Initialize returned -6. OpenGL stayed on Microsoft GDI Generic 1.1.0, and the NVIDIA OpenGL ICD did not load.

Retained evidence: tmp/runs/spike594/601/evidence/partd-v3-c04-graphics-run1/ (run-1/probe-stdout.txt and post.txt).

## 610/3 tests the aperture budget-group rollback (card #610) (2026-12-10T05:55:31Z)

An earlier 610/3 tree (99f76d61) entered gate gate-20261210T055531Z-0fc8285c. The final change later merged as e47a7cc25. It reverts only the aperture budget-group assignment and retains the 0x01000140 context-destroy reply. The native result is pending.

## Media Foundation finds software decoders and no hardware video device (card #621) (2026-12-10T05:41:10Z)

The mf621 lane report records successful activation of Microsoft’s software H.264, HEVC, and AV1 decoders. It found zero hardware decoder MFTs, and querying ID3D11VideoDevice returned E_NOINTERFACE. Software decoder activation works, and Media Foundation hardware video decode is Failing.

Sources: lane report and tmp/runs/spike594/601/evidence/partd-v3-c04-621-mf-run1/run-1/probe-stdout.txt.

## Dear ImGui D3D10 and D3D11 pass native application checks (2026-12-10T05:59:57Z)

On c01 with nvumd-discover artifact 8c344351, Dear ImGui on the osvgpu D3D10 and D3D11 UMDs passed with eight frames each. The host frame judge passed both.

Dear ImGui D3D9, Dear ImGui D3D12, GLFW gears on OpenGL, and vkcube each exited 1 without a frame. Profile packaging is a possible cause under investigation. The host logged zero new Xids.

Retained evidence: tmp/runs/spike594/601/evidence/partd-v3-c01-apps-run1/ (run-1/probe-stdout.txt and decode/judge-apps.txt).

## NVENC run 11b timed probe returns the same error (card #609) (2026-12-10T05:59:37Z)

c02 used 609/3 artifact f79fb7c3 and timed probe 21e50de4 (diagnostic), as verified by the matching guest and host hashes. It had the same outcome as run 12: cuInit, cuCtxCreate, and NvEncodeAPICreateInstance returned 0, session open returned 10, and teardown completed with EXIT 0.

The kind-0x80 traces report descriptor field 0x1000 and actual backing 0x100000 (1 MiB), confirming the backing reached the guest. Helper analysis in tmp/runs/astra/03/video2/run11.md found that the host refused MAP_MEMORY_DMA (RPC 14) with NV_ERR_NO_MEMORY (0x51) for the 256-page GPU map at VA 0x100000000. This was the GPU mapping for the kind-0x80 allocation and is the current lead for error 10. The host logged zero new Xids. NVENC remains blocked, and the next driver change is 609/4.

Retained evidence: tmp/runs/spike594/601/evidence/partd-v3-run11b-nvenc/run-11/ (hashes.txt, probe-stdout.txt, params.reg, and xid-live.txt).

## OpenCL finds the NVIDIA device and fails context creation (card #619) (2026-12-10T05:56:58Z)

On c04 with nvumd-discover artifact 8c344351, a quick Khronos Vendors registry test loaded the NVIDIA ICD without an INF change. The platform reported NVIDIA CUDA, OpenCL 3.0 CUDA 12.2.149. The device was NVIDIA RTX 6000 Ada-6Q with driver 539.72.

Platform, device, and information queries succeeded. clCreateContext returned -9999, so the OpenCL verdict remains Failing. The host logged zero new Xids.

Retained evidence: tmp/runs/spike594/601/evidence/partd-v3-c04-613-oclreg/ (pass-criteria.txt and run-1/probe-stdout.txt).

## CUDA context failure reproduces across scheduling flags (card #623) (2026-12-10T05:56:00Z)

On c01 with nvumd-discover artifact 8c344351, the FFmpeg-sequence probe returned CUDA_ERROR_ILLEGAL_ADDRESS (700) from cuCtxCreate_v2 for flags 0, 1, 2, and 4. The failure reproduced across all four flag settings.

Context creation fails in this probe, FFmpeg, OpenCL, and the first CUVID probe. It succeeds in the CUDA suite, the NVENC trace, and the second CUVID probe. Follow-up trials isolated the difference to the number of requested CUDA connections. The host logged zero new Xids.

Retained evidence: tmp/runs/spike594/601/evidence/partd-v3-c01-623-ffrepro/ (pass-criteria.txt and run-1/probe-stdout.txt).

## NVENC run 11 void after loader hook setting (card #609) (2026-12-10T05:55:24Z)

c02 run 11 used artifact f79fb7c3 for 609/3. It ran the timed probe rebuild 21e50de4 instead of the accepted probe 284f670f. The worker’s loader hook setting caused cuInit=100 after four kernel calls, before any NVENC step. Verdict: VOID due to the hook setting. Run 11 did not exercise 609/3.

The host logged zero new Xids. Run 12 with the accepted probe 284f670f subsequently produced the result of record. NVENC remains blocked.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v3-run11-nvenc/ (pass-criteria.txt, run-11/hashes.txt, and run-11/probe-stdout.txt).

## c04 minidump identifies the 610/2 bugcheck (card #610) (2026-12-10T05:53:19Z)

The c04 minidump records bugcheck 0x1000007E (SYSTEM_THREAD_EXCEPTION_NOT_HANDLED), exception C0000094 (integer divide by zero), and fault address FFFFF8024BFCCBC8. The dump analysis resolved the fault to dxgmms2.sys+0xfcbc8 in Windows’ video memory manager (VidMm). The minidump SHA-256 begins 6c3c5a16. This points to the aperture budget-group assignment, which 610/3 reverts. A clean native run on 610/3 is required to validate that explanation.

c01 and c04 returned to the earlier good artifact 8c344351 for other tests. The GPU-MMU lane hold still applies to builds from main 5aad030bf or later. The CUDA suite remains Partial at its prior counts.

Retained evidence: tmp/runs/spike594/601/evidence/partd-v3-c04-6102-B/postmortem/minidump/121026-11062-01.dmp.

## CUDA suite reruns stop at guest shutdown on 610/2 (card #610) (2026-12-10T05:48:08Z)

Native regression under investigation. The 610/2 CUDA reruns used nvumd-discover artifact 53b0f835 from queue tree 1098e67a, merged as 5aad030bf. The driver installed successfully on both c01 and c04, and both d3d12-device install checks passed.

On December 10, c04 group B started cuda_suite_610 at 07:47:16 Bucharest time and c01 group A at 07:48:02. At the first poll, six seconds after each start, the guest was already down. Both stdout files were empty and neither run produced a sub-test result. Both host journal windows recorded zero new Xids.

The c04 minidump was recovered and the divide by zero was resolved to dxgmms2.sys+0xfcbc8 in VidMm. Driver change 610/3 is in progress as a fix or revert. GPU-MMU builds from main 5aad030bf and later are on hold for the lanes pending that work. The default profile uses the GPU-MMU switch off and is outside this regression hold.

The CUDA suite remains Partial at 34 of 39 distinct executed sub-tests passing on artifact 8c344351 across groups A–C. Group D’s separate cascade is recorded in its run entry. The 610/2 reruns add no sub-test results.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v3-c01-6102-A/ and tmp/runs/spike594/601/evidence/partd-v3-c04-6102-B/ (install.txt, run-1/probe-poll.txt, run-1/probe-stdout.txt, and post.txt for each lane).

## GPU-MMU aperture budget and CUDA context teardown fix merged (card #610) (`5aad030bf`, 2026-12-10T07:40:08+02:00)

Main merged queue 610/2 (commit 3927bd68, tree 1098e67a4195ce685605e3ba82b0aaeb03d64339) as 5aad030bf. Independent reviewer R610f accepted the narrow re-check after R610e returned 610/1 for an out-of-bounds read and a default-build change.

In GPU-MMU builds, the aperture now joins Windows’ non-local memory budget group. This targets the CUDA host-memory out-of-memory failures observed when that budget was zero. The driver also answers the NVIDIA context-destroy escape 0x01000140 to address the context recreation failure with CUDA rc 999. The default profile retains its existing aperture budget behavior.

The prior offline replay predicts that five refusals become successes and all other statuses stay the same. R610f confirmed that prediction still applies after the two fixes. The replay was not rerun as part of the narrow re-check.

The nvumd-discover artifact is 53b0f835. CUDA group A and B reruns were dispatched on c01 and c04, respectively. Both native reruns stopped when their guests shut off before producing any sub-test results. The regression is under investigation and the CUDA suite remains Partial.

Retained evidence includes tmp/state/reviews/1098e67a4195ce685605e3ba82b0aaeb03d64339/1.json and the 53b0f835 artifact manifest.

## NVENC discovery tries 1 MiB backing for the kind-0x80 allocation (card #609) (`a40e04c71`, 2026-12-10T07:38:08+02:00)

Main merged queue 609/3 (commit c3602174, tree 8e939f98a966d2e92c7b93a70c30240fa63c3bda) as a40e04c71 after independent reviewer R609f accepted the change in a narrow review.

In nvumd-discover only, the driver now backs the NVIDIA kind-0x80 allocation with 1 MiB instead of 4 KiB. The 1 MiB backing size is a diagnostic guess. The driver traces the value read from the descriptor field and the actual backing size.

The nvumd-discover artifact is f79fb7c3. Run 11 on c02 was void because of the worker’s loader hook setting. Run 12 with the accepted probe is the result of record. NVENC remains blocked.

Retained evidence includes tmp/state/reviews/8e939f98a966d2e92c7b93a70c30240fa63c3bda/1.json, the f79fb7c3 artifact manifest, and the c02 dispatch in tmp/runs/COORD-PT/LOG.md.

## Live H.264 stream run (stream_620) fails at the network connection (2026-12-10T05:34:59Z)

On c02 with nvumd-discover artifact 9b35bea3, desktop capture and the Microsoft H.264 encoder MFT initialized. Capture returned a first frame, and the setup calls succeeded through Winsock initialization and address resolution.

The guest TCP connect to the receiver on edi timed out (Winsock 10060). The stream verdict is FAIL (network path). The timeout occurred after capture and encoder initialization had succeeded. The coordinator traced the network issue to clones sharing the base image’s static address. The host logged zero new Xids.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v3-c02-620-stream/.

## CUDA benchmark group P passes natively (card #618) (2026-12-10T05:32:57Z)

On c01 with nvumd-discover artifact 8c344351, group P reported RESULT cuda suite PASS with 15 passes, zero failures, and one skip. The driver accepted 1775 packets and the host logged zero new Xids.

Host-to-device and device-to-host copies measured about 0.9–1.0 GiB/s for 8–32 MiB transfers. Device-to-device reached 2.5 GiB/s. Median launch plus synchronization took 218 µs, and the probe measured a submit rate of about 468000 launches per second.

Allocation release is a performance gap. Median cuMemFree took 33.5 ms for 64 KiB and 284 ms for 16 MiB.

The kit reported overall FAIL solely because criterion (a) treats zero CreateAllocation calls as a failure. The driver refused zero allocations. As in the stencil retest, the kit criterion explains the discrepancy with the native benchmark PASS.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v3-c01-618-P-run1/.

## CUVID context creation succeeds and decoder caps fail (card #616) (2026-12-10T05:31:12Z)

The rebuilt cuvid_trace_616.exe creates the CUDA context before loading CUVID. cuCtxCreate_v2 returned 0. All three cuvidGetDecoderCaps calls returned 2, so the decode test failed. NVDEC remains Failing.

Zero new host Xids.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v3-c04-616b-cuvid/.

## Desktop duplication captures 300 frames at 12.51 fps (card #614) (2026-12-10T05:31:09Z)

The rebuilt capture_encode_614.exe (16160701) and host judge passed on artifact 9b35bea3. The probe captured 300 frames at 12.51 fps, with mean acquire time 23.6 ms and mean copy plus map time 30.7 ms per frame.

Zero new host Xids.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v3-c02-614b-capture-perf/.

## CUDA group D fails after per-thread context creation (card #615) (2026-12-10T05:28:12Z)

cuda_suite_615 reported one pass, 13 failures, and one skip. ctx-per-thread failed at cuCtxCreate_v2. The following 12 failures occurred immediately in the same cascade. The corrected group D rerun subsequently passed 13 tests, with one failure and one skip. The CUDA suite remains Partial.

Zero new host Xids.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v3-c01-615-D-run2/.

## OpenCL ICD registration is absent (card #619) (2026-12-10T05:27:41Z)

The environment probe found no OpenCLDriverName on the adapter key, no Khronos OpenCL Vendors key, and no NVIDIA OpenCL libraries in the driver store. These findings explain platform_count=-1001. An INF change to register the ICD is in progress under #619. OpenCL remains Failing.

Zero new host Xids.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v3-c04-619-oclenv/.

## Desktop duplication passes the eight-bar capture judge (card #614) (2026-12-10T05:27:38Z)

The rebuilt capture_encode_614.exe (16160701) passed on artifact 9b35bea3. judge614 passed at 1280 × 720, with 5400 of 5400 samples matching in each of eight bars. Desktop capture is a Native pass.

Zero new host Xids.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v3-c02-614b-capture-only/.

## CUDA group C reaches 14 of 14 after the stencil retest (card #612) (2026-12-10T05:22:51Z)

CUDA C (cuda_suite_612.exe). PASS (program) / FAIL (judge) (1/0/0 passed/failed/skipped) — stencil — 0 CreateAllocation calls, 0 refused; see trace-summary.txt REFUSED lines. Driver artifact SHA-256 8c344351ea4811d4da41baea7ba84e27af0d622437e90aba93a1a121a086d1ee. Guest executable SHA-256 02dc14f1d5eba8665d570a25022b40b3a0fe8648dabbcfa46436cf4b2f3c2998. Zero new host Xids.

The rebuilt executable reported RESULT cuda suite PASS. The kit’s overall FAIL comes solely from criterion (a), which treats zero CreateAllocation calls as a failure even though zero were refused. The stencil test passed natively, bringing group C to 14 of 14. With isolated retests, groups A, B, and C total 34 of 39 executed distinct sub-tests passing (13/14, 7/11, and 14/14). The suite remains Partial. Independent reviewer R610e returned driver change 610/1 for an out-of-bounds read and a default-build behavior change. Change 610/2 subsequently merged as 5aad030bf, and the group A and B reruns were dispatched.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v3-c01-612-stencil/.

## FFmpeg software encode passes while hardware and capture checks fail (2026-12-10T05:22:04Z)

FFmpeg (ffmpeg.exe). Partial after rejudging: software encode and gdigrab passed. Hardware encode, hardware decode, and desktop duplication checks failed. Driver artifact SHA-256 9b35bea3c7c3c5e1116d47e34840a7c6c699eaf76a28b278e5fcf2c028e1d279. Guest executable SHA-256 a5bd30a0a587680d1d442084c8126c8e4d7c4f4a2ac0f0aa40d0e4af7564560a. Zero new host Xids.

The corrected judge passed software encode with 60 of 60 frames decoded. It also passed gdigrab with 53 frames over 1.967 seconds from a two-second live grab. The earlier 60-frame expectation for that live grab was incorrect. The BtbN build’s h264_nvenc and hevc_nvenc returned -40 at the API version check: the executable requires NVENC API 13.0 and the NVIDIA 539.72 library reports 12.1. cuvid, cuda_decode, and gdi_nvenc hit CUDA error 700 (CUDA_ERROR_ILLEGAL_ADDRESS) during FFmpeg’s context creation. The follow-up FFmpeg-sequence probe reproduced error 700 for flags 0, 1, 2, and 4. Follow-up trials identified the one-connection limit. Set CUDA_DEVICE_MAX_CONNECTIONS=1 for the affected CUDA context paths. ddagrab and dda_nvenc failed D3D11 device creation with 0x887a0004. The overall status is Partial. The corrected judge and per-step verdicts are in tmp/runs/astra/02/board/judge-ffmpeg.py and ffmpeg-rejudged.txt. The version and context analysis is in tmp/runs/astra/05/ffrepro/README623.md.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v3-c02-ffmpeg-run1/.

## NVML initialization fails (card #617) (2026-12-10T05:21:11Z)

NVML (nvml_trace_617.exe). FAIL — nvmlInit_v2 returned 999; discovery recorded refused escape 0x0500002a. Driver artifact SHA-256 8c344351ea4811d4da41baea7ba84e27af0d622437e90aba93a1a121a086d1ee. Guest executable SHA-256 a8c0d635c5f171003b2cab4cecd9ecfd8a95c60da7640b9748d8599b52f6b526. Zero new host Xids.

The refused escape 0x0500002a was 76 bytes.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v3-c04-617-nvml-run1/.

## CUDA group B two-processes passes in isolation (card #610) (2026-12-10T05:18:46Z)

CUDA B (cuda_suite_610.exe). PASS (1/0/0 passed/failed/skipped) — two-processes. Driver artifact SHA-256 8c344351ea4811d4da41baea7ba84e27af0d622437e90aba93a1a121a086d1ee. Guest executable SHA-256 76c78c71bec423cce1371a88ce7f97141e3aa9e7e9e570e9717aaf6d39569331. Zero new host Xids.

The isolated two-contexts and two-processes passes bring group B to seven of 11 executed tests passing.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v3-610-c01-only-two-processes/.

## NVDEC probe fails before hardware decode (card #616) (2026-12-10T05:17:25Z)

Hardware decode (cuvid_trace_616.exe). FAIL (0/1/0 passed/failed/skipped) — cuCtxCreate_v2 returned 700; h264-10-frames decoded=0 displayed=0. Driver artifact SHA-256 8c344351ea4811d4da41baea7ba84e27af0d622437e90aba93a1a121a086d1ee. Guest executable SHA-256 1e753ed3c30272c49e8f42176f0a92d6f9ef7ef37adc87f34de2357d8456b2eb. Zero new host Xids.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v3-c04-616-cuvid-run1/.

## Desktop duplication host judge fails again (card #614) (2026-12-10T05:14:24Z)

Desktop capture (capture_encode_614.exe). PASS (program) / FAIL (judge) — bar 0 matched 0/5400 samples. Driver artifact SHA-256 9b35bea3c7c3c5e1116d47e34840a7c6c699eaf76a28b278e5fcf2c028e1d279. Guest executable SHA-256 2a02c97dc5541401ff4f087dc025c6b7beb3c9f96a792e2ce9868aaba11d4ea7. Zero new host Xids.

Every API call again succeeded at 1280 × 720, and the program passed. The host judge again found zero matches out of 5400 samples for pattern bar 0. The rebuilt executable subsequently passed both the capture-pattern and performance runs.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v3-c02-614-capture-run2/.

## OpenCL platform enumeration fails (card #613) (2026-12-10T05:14:06Z)

OpenCL (opencl_trace_613.exe). FAIL (0/0/2 passed/failed/skipped) — platform_count=-1001. Driver artifact SHA-256 8c344351ea4811d4da41baea7ba84e27af0d622437e90aba93a1a121a086d1ee. Guest executable SHA-256 3decade3bdd74d2c2b6d0c03b04aa24455f4aef4cb55e0367599453d01462377. Zero new host Xids.

The probe used nvopencl64.dll from the NVIDIA 539.72 package. Platform enumeration returned -1001.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v3-613-c04-ocl-run1/.

## CUDA group C initially passes 13 of 14 tests (card #612) (2026-12-10T05:12:55Z)

CUDA C (cuda_suite_612.exe). FAIL (13/1/0 passed/failed/skipped) — stencil rc=218 detail=cuModuleLoadData. Driver artifact SHA-256 8c344351ea4811d4da41baea7ba84e27af0d622437e90aba93a1a121a086d1ee. Guest executable SHA-256 e892a34261a40d9af6b84425c0b2dd483c184aeabc818c4cf10f16fc9e7f33e5. Zero new host Xids.

Stencil failed during cuModuleLoadData with rc 218. The rebuilt stencil probe passed in a later isolated retest.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v3-612-c01-C-run1/.

## Desktop duplication program passes and host judge fails (card #614) (2026-12-10T05:10:32Z)

Desktop capture (capture_encode_614.exe). PASS (program) / FAIL (judge) — bar 0 matched 0/5400 samples. Driver artifact SHA-256 9b35bea3c7c3c5e1116d47e34840a7c6c699eaf76a28b278e5fcf2c028e1d279. Guest executable SHA-256 2a02c97dc5541401ff4f087dc025c6b7beb3c9f96a792e2ce9868aaba11d4ea7. Zero new host Xids.

Every API call succeeded at 1280 × 720. The host judge measured zero matches out of 5400 samples for pattern bar 0.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v3-c02-614-capture-run1/.

## CUDA group B two-contexts passes in isolation (card #610) (2026-12-10T05:08:02Z)

CUDA B (cuda_suite_610.exe). PASS (1/0/0 passed/failed/skipped) — two-contexts. Driver artifact SHA-256 8c344351ea4811d4da41baea7ba84e27af0d622437e90aba93a1a121a086d1ee. Guest executable SHA-256 76c78c71bec423cce1371a88ce7f97141e3aa9e7e9e570e9717aaf6d39569331. Zero new host Xids.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v2-610-c04-only-two-contexts/.

## CUDA group A allocation chunks pass in isolation (card #610) (2026-12-10T05:07:58Z)

CUDA A (cuda_suite_610.exe). PASS (1/0/0 passed/failed/skipped) — alloc-chunks. Driver artifact SHA-256 8c344351ea4811d4da41baea7ba84e27af0d622437e90aba93a1a121a086d1ee. Guest executable SHA-256 76c78c71bec423cce1371a88ce7f97141e3aa9e7e9e570e9717aaf6d39569331. Zero new host Xids.

Four 64 MiB chunks worked natively. Together with group A run 1, the result is 13 of 14 executed tests passing.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v2-610-c01-only-alloc-chunks/.

## NVENC gets past allocation and faults during session open (card #609) (2026-12-10T04:57:26Z)

NVENC (nvenc_trace_609.exe). FAIL — Access violation during session open. Driver artifact SHA-256 9b35bea3c7c3c5e1116d47e34840a7c6c699eaf76a28b278e5fcf2c028e1d279. Guest executable SHA-256 284f670f158c92a5352ad6e7328aa6fff6098021d893a8ad3e677e5caf0b2908. Zero new host Xids.

Driver change 609/2 got past the kind-0x80 allocation, MakeResident, MapGpuVirtualAddress, and Lock2. The process then died during session open with exception c0000005 in nvcuvid.dll, confirmed by run-10/crash-wer.txt. Driver change 609/3 subsequently merged as a40e04c71 and run 11 was dispatched. NVENC remains blocked.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v3-run10-nvenc/.

## CUDA group B run 1 fails host-memory tests (card #610) (2026-12-10T04:55:27Z)

CUDA B (cuda_suite_610.exe). FAIL (5/4/3 passed/failed/skipped) — hostmem rc=2 detail=cuMemAllocHost_v2. Driver artifact SHA-256 8c344351ea4811d4da41baea7ba84e27af0d622437e90aba93a1a121a086d1ee. Guest executable SHA-256 76c78c71bec423cce1371a88ce7f97141e3aa9e7e9e570e9717aaf6d39569331. Zero new host Xids.

The failing tests were hostmem, hostregister, async, and managed. Each returned CUDA error 2.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v2-610-c04-B-run1/.

## CUDA group A run 1 fails context recreation (card #610) (2026-12-10T04:55:22Z)

CUDA A (cuda_suite_610.exe). FAIL (12/1/3 passed/failed/skipped) — ctx-recreate rc=999 detail=cuCtxCreate_v2. Driver artifact SHA-256 8c344351ea4811d4da41baea7ba84e27af0d622437e90aba93a1a121a086d1ee. Guest executable SHA-256 76c78c71bec423cce1371a88ce7f97141e3aa9e7e9e570e9717aaf6d39569331. Zero new host Xids.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v2-610-c01-A-run1/.

## CUDA suite run 1 passes 17 of 22 executed sub-tests (card #610) (2026-12-10T04:56:09Z)

CUDA suite run 1 is Partial. The c01 and c04 lanes ran at about 06:55 Bucharest time with nvumd-discover tree ea28fda2, artifact 8c344351, probe cuda_suite_610 (76c78c71), and kit 601-v3 (1f69be51). Across both lanes, 17 sub-tests passed, five failed, and six were skipped.

c01 group A recorded 12 passes, one failure, and three skips. The run deliberately skipped alloc-chunks. In ctx-recreate, the second cuCtxCreate_v2 returned 999 (CUDA_ERROR_UNKNOWN).

c04 group B recorded five passes, four failures, and three skips. The run deliberately skipped two-contexts and two-processes. The hostmem, hostregister, async, and managed tests each returned CUDA error 2 (out of memory) on host-memory calls. The first failure was cuMemAllocHost_v2=2.

Both lanes logged zero new host Xids. Both guests shut off cleanly with stop jobs returning 0 at 04:56:25 UTC.

R610e subsequently returned driver change 610/1 for an out-of-bounds read and a default-build behavior change. Change 610/2 subsequently merged as 5aad030bf, and the group A and B reruns were dispatched. The lanes are working toward isolated runs of the skipped tests, then the 14-test CUDA correctness suite cuda_suite_612 (group C) on c01 and OpenCL trace opencl_trace_613 on c04 through nvopencl64.dll from the NVIDIA 539.72 package.

The existing CUDA compute result remains a Native pass on nvumd-probe. NVENC remains blocked.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v2-610-c01-A-run1/ and tmp/runs/spike594/601/evidence/partd-v2-610-c04-B-run1/ (pass-criteria.txt, run-1/probe-stdout.txt, and child-stop.txt for each lane).

## NVENC discovery admits the kind-0x80 allocation (card #609) (`798ece7e0`, 2026-12-10T06:49:51+02:00)

Main merged queue 609/2 (commit 088a37cf, tree 123788891c4df21f58f394ac5e389256f67f40a6) as 798ece7e0 after R609e accepted the change in a narrow independent review.

The nvumd-discover diagnostic build admits the NVIDIA kind-0x80 allocation seen in run 9. It interprets private-data offset 0x30 as the allocation size, yielding one 4 KiB page for that request. The offset interpretation is a guess and awaits native validation. The discovery log now captures up to 16 bytes of RM control parameters. Default and probe profiles still use the existing allocation policy.

The nvumd-discover artifact is 9b35bea3. Run 10 on c02 passed the allocation that stopped run 9 and ended with an access violation in nvcuvid.dll during session open. NVENC remains blocked.

Retained evidence includes tmp/state/reviews/123788891c4df21f58f394ac5e389256f67f40a6/1.json, the 9b35bea3 artifact manifest, and the c02 dispatch in tmp/runs/COORD-PT/LOG.md.

## CUDA suite starts on c01 and c04 (card #610) (2026-12-10)

The CUDA suite started group A on c01 and group B on c04 using driver tree ea28fda2, artifact 8c344351, probe 76c78c71, and 601-v3 kit 1f69be51. Run 1 subsequently recorded 17 passes in 22 executed sub-tests across the two lanes. c02 continues NVENC discovery.

At 04:42 UTC (06:42 Bucharest time), the owner directed the team to run kits and probes without a prior review round and retain review for kernel driver trees. The existing native CUDA compute PASS remains scoped to nvumd-probe.

## NVENC discovery reaches a refused allocation (card #609) (2026-12-10T04:29:26Z)

c02 run 9 ended at 06:29 Bucharest time with an overall FAIL. It used the merged 609/1 queue tree ea28fda2 (main 22f8cae7b), nvumd-discover artifact 8c344351 (driver hash prefix f07237c4), kit 601-v2 0c2d390d, and probe nvenc_trace_609 284f670f. The lane permit lane-c02-609d was minted at 04:15:12 UTC for this one run. The live kit was reverified byte-for-byte against the accepted copy.

Escapes 0x0100000F (size 0x31c) and 0x05000024 (size 0x50) both returned status 0, after returning 0xc000000d in run 8. The library progressed one step further into session open, but nvEncOpenEncodeSessionEx still returned 2 (NV_ENC_ERR_UNSUPPORTED_DEVICE). Between the two escapes, CreateAllocation #216 (kind 0x80, size 0, private data size 0x24e) returned 0xc000000d. Change 609/2 subsequently merged as 798ece7e0, and a native follow-up was dispatched.

CUDA context creation remained healthy with cuCtxCreate=0 and 23 packets accepted. The host logged zero new Xids. System32 cleanup reported gone for both staged DLLs, and c02 shut off at 04:29:51 UTC after stop job child-20261210T042936Z-49b26929 returned 0. NVENC remains blocked.

Diagnostic note only. A post-run v2 decode captured command 0x00809908, object 0xff020000, parameter size 0x10, and first eight parameter bytes 05 00 00 00 00 00 00 00. The finding is provisional and comes from the post-run decode rather than the run kit’s v1 output.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v2-run9-nvenc/ (pass-criteria.txt, run-9/trace.log, child-stop.txt, and the diagnostic-only decode/discovery-v2-note.txt).

## Rebuilt CUDA suite probe accepted (card #610) (2026-12-10)

Independent reviewer R610p2 accepted cuda_suite_610 (SHA-256 prefix 76c78c71) after all three blockers from the initial review were fixed. In the non-blocking findings, group B’s likely peak is estimated at about 0.9 GiB of the 1 GiB aperture. The four 64 MiB chunks each sit at the driver’s per-allocation limit. Child-timeout reporting can be refined.

The CUDA suite subsequently started on c01 and c04 with kit 601-v3. c02 remains on NVENC. c03 is still held pending owner action. The existing native CUDA compute PASS remains scoped to nvumd-probe.

## NVENC discovery answers the two run-8 escapes (card #609) (`22f8cae7b`, 2026-12-10T06:12:41+02:00)

Main merged queue 609/1 (commit 68261d32, tree ea28fda28e0513d9a6c42877ae98012fa308acf0) as 22f8cae7b. The change is diagnostic only. OSVGPU_DIAGNOSTIC_NVESC_DISCOVER is enabled in nvumd-discover and off in every other profile.

The driver now answers the pointer-form RM-control escape 0x05000024 using the discovery policy. The run-8 dump establishes the NVOS54 layout and command 0x00809908 in class 0x0080, PERF legacy. The command meaning remains unknown. Eligible requests with at most 0x40 parameter bytes receive RM success and are logged. The other run-8 refusal, escape 0x0100000F, receives NT success with a zeroed payload at exactly 0x31C bytes and is logged.

Independent reviewer R609d accepted ea28fda2/1. Queue gate gate-20261210T035706Z-4fa88f42 passed. The review verified the pointer path runs at PASSIVE_LEVEL for user-mode callers on their own device, rejects kernel addresses, and checks bounds before access. It performs one guarded copy-in using ProbeForRead and a bounded guarded copy-out using ProbeForWrite.

Non-blocking findings: the gate uses a test double for the probe-and-copy helper, so the reviewer compiled the real helper in scratch. The correctness of the zeroed reply remains unverified. The change adds registry traces per call. In run 9 the driver returned success for both escapes and refused a separate allocation. Native NVENC qualification remains blocked.

Retained evidence includes tmp/state/reviews/ea28fda28e0513d9a6c42877ae98012fa308acf0/1.json and tmp/runs/gate-20261210T035706Z-4fa88f42/result.json.

## CUDA suite probe returned for three blockers (card #610) (2026-12-10)

The owner directed #610 at 03:48 UTC to exercise several CUDA tests across two lanes. Independent reviewer R610p returned cuda_suite_610 (reviewed SHA-256 prefix 594ef4b7) with three blocking findings.

The 256 MiB and 1 GiB allocation tests exceed the GPU-MMU build’s 64 MiB per-allocation cap and put its 1 GiB aperture budget at risk, with possible Xids. A suite skipped for budget still printed PASS. The two-process child timeout was 30 seconds, above the 10-second limit. The reviewer hand-checked the PTX and found no errors.

The permission classifier denied X01’s attempt to mint a stop token for c03. c03 remains quarantined pending owner action. The native CUDA compute PASS remains scoped to nvumd-probe.

## NVENC discovery reaches the driver and hits two refused escapes (card #609) (2026-12-10T03:44:17Z)

c02 run 8 used nvumd-discover tree 373bb8b2, artifact 8b4fc24a, probe 284f670f, and kit 0c2d390d accepted by R609k4. The overall discovery verdict was FAIL.

The kit staged System32\nvcuvid.dll (e134ad94) and System32\nvcuda.dll (6ef37da6). The module lists show one CUDA module at load, session open, and exit. The encoder DLL’s LoadLibraryExW for nvcuvid.dll with flag 0x800 succeeded, and CreateEncoderInterface and NvToolSetInterface resolved.

CUDA initialization through cuCtxCreate, NVENC library load, GetMaxSupportedVersion (12.1), and CreateInstance returned 0. nvEncOpenEncodeSessionEx returned 2 (NV_ENC_ERR_UNSUPPORTED_DEVICE), after returning 1 in runs 6 and 7. cuCtxDestroy and the probe exit both returned 0.

During session open the driver saw 13 kernel calls, up from five in run 7. Six QueryAdapterInfo calls, two 0x01000021 escapes, and CreatePagingQueue succeeded. Escape 0x0100000f (size 0x31c) and pointer-parameter RM-control form 0x05000024 (size 0x50) both returned 0xc000000d. DestroyPagingQueue and SubmitCommand followed. The discovery log also lists the known teardown escape 0x01000140. No unknown inline RM control was logged.

Criteria (a) through (d) passed: 27 allocation calls with zero refusals, probe exit 0 with cuCtxCreate=0 and 23 packets accepted, zero host Xids, and a complete export with the refused-bytes trace absent. Criterion (e), NVENC encode, failed. Criterion (f), bitstream decode, was not applicable.

System32 cleanup verified both staged files gone at 03:44:07 UTC, so c02 needs no reset for this cleanup. Stop job child-20261210T034431Z-821e31bc returned 0 and c02 was off at 03:44:46 UTC. c03 was untouched.

The diagnostic driver change merged as 22f8cae7b after independent review and a passing queue gate. NVENC remains blocked pending native discovery.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v2-run8-nvenc/ (pass-criteria.txt, run-8/probe-stdout.txt, run-8/trace.log, decode/discovery.txt, run-8/system32.txt, and child-stop.txt). X01 checked the criteria, probe output, discovery decode, and stop line.

## c02 NVENC discovery run 8 admitted with shared CUDA DLL (card #609) (2026-12-10T03:31:46Z)

Kit aa5d3bef added the proven nvcuda64.dll (SHA-256 prefix 6ef37da6) as C:\Windows\System32\nvcuda.dll alongside nvcuvid.dll, with the NVENC probe loading CUDA from the same path. Independent reviewer R609k3 returned the kit because it did not clearly require a c02 reset before a plain start if System32 cleanup reported FAILED, NOT-DONE, or MISSING.

R609k3 verified the cleanup logic offline for a set -u abort, SIGTERM mid-push, a cap kill with the file in use, and an Xid-mode abort that made no guest calls. The reviewer also verified that the probe and nvcuvid resolve to one CUDA module and that the destination allow-list refused 16 path tricks.

Kit 0c2d390d clarifies the reset requirement and addresses three non-blocking items. Independent reviewer R609k4 accepted it after 22 offline exit-path cases. The reset line appeared exactly for FAILED, NOT-DONE, and MISSING. Remaining non-blocking findings cover the loss of CRLF endings in partd-v2.cmd and cosmetic output.

The c02 lane permit lane-c02-609c was minted at 03:31:46 UTC (05:31 Bucharest time) for one run 8, using nvumd-discover tree 373bb8b2, artifact 8b4fc24a, and probe 284f670f. Spike received GO. Run 8 subsequently reached the driver and recorded two refused escapes during session open.

The accepted kit manifest is retained in tmp/runs/spike594/601-v2/partd-v2.sha256. The c02 admission is recorded in tmp/runs/COORD-PT/LOG.md.

## NVENC discovery stops at a missing CUDA dependency (card #609) (2026-12-10T02:41:53Z)

c02 run 7 used nvumd-discover tree 373bb8b2, artifact 8b4fc24a, probe 284f670f, and kit 74fdf5e6 accepted by R609k2. The overall discovery verdict was FAIL.

The pre-state showed no nvcuvid.dll in System32 or SysWOW64. The kit staged NVIDIA 539.72 nvcuvid64.dll as C:\Windows\System32\nvcuvid.dll and verified its SHA-256 against the host file (prefix e134ad94). With the file present, nvEncodeAPI64’s LoadLibraryExW and LoadLibraryExA still returned NULL and error 126 with flag 0x800. The first failing step was again nvEncOpenEncodeSessionEx=1 (NV_ENC_ERR_NO_ENCODE_DEVICE).

The nvcuvid64.dll import table lists nvcuda.dll, which was absent from System32. The probe loaded CUDA by full path from C:\spike\nvcuda64.dll. The package INF maps nvcuda_loader64.dll to System32\nvcuda.dll. The missing dependency explains the loader failure. The run logged no discovered RM controls, and the sole refused escape was the known teardown escape 0x01000140.

Criteria (a) through (d) passed: 27 allocation calls with zero refusals, cuCtxCreate=0 with 23 packets accepted, zero host Xids, and a complete export with the refused-bytes trace absent. Criterion (e), NVENC encode, failed. Criterion (f), bitstream decode, was not applicable.

SYSTEM32_CLEANUP=gone confirms that the kit deleted nvcuvid.dll and checked that it was absent at 02:41:45 UTC. c02 needs no reset for this cleanup. Stop job child-20261210T024208Z-809987c2 returned 0 and c02 was off at 02:42:28 UTC. c03 was untouched.

Spike plans to stage the proven nvcuda64.dll (SHA-256 prefix 6ef37da6) as C:\Windows\System32\nvcuda.dll in run 8 and have the probe load CUDA from that path. The probe and encoder can then share one CUDA module. R609k4 subsequently accepted kit 0c2d390d, and one c02 run 8 was admitted. NVENC remains blocked.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v2-run7-nvenc/ (pass-criteria.txt, run-7/probe-stdout.txt, run-7/system32.txt, decode/discovery.txt, child-stop.txt, and final-state.txt). The dependency is listed by objdump -p on tmp/runs/spike594/609-probe/stage/nvcuvid64.dll.

## c02 NVENC discovery run 7 admitted with nvcuvid staging (card #609) (2026-12-10T02:30:39Z)

Independent reviewer R609k2 accepted partd-v2 kit 74fdf5e6 for run 7. The kit stages NVIDIA 539.72 nvcuvid64.dll (SHA-256 prefix e134ad94, 12069608 bytes) as C:\Windows\System32\nvcuvid.dll. This is the DLL that nvEncodeAPI64.dll could not load in run 6 (error 126).

The reviewer verified the INF mapping from nvcuvid64.dll to nvcuvid.dll in System32. The write lands in the slot’s qcow2 overlay and the next install resets it. The kit records any existing file and refuses to overwrite a different one. It removes the staged file after the run and reports SYSTEM32_CLEANUP. The reviewer’s destination allow-list tests rejected every attempted path bypass.

The ffmpeg check now verifies frame count and dimensions using showinfo and runs under nice, prlimit, and timeout. It still runs as root on edi. A decode PASS verifies that the bitstream decodes. Hardware NVENC qualification still needs separate evidence.

Non-blocking finding: one early exit skips the System32 cleanup and reports SYSTEM32_CLEANUP=MISSING. A slot reset removes the staged file.

The c02 lane permit lane-c02-609b was minted at 02:30:39 UTC (04:30 Bucharest time) for one run 7. It uses the same nvumd-discover tree 373bb8b2, artifact 8b4fc24a, and probe 284f670f. Spike received GO. Run 7 subsequently failed because nvcuvid.dll could not resolve its CUDA dependency.

Retained inputs are tmp/runs/spike594/601-v2/partd-v2.sha256 and tmp/runs/spike594/609-probe/stage/nvcuvid64.dll. The admission is recorded in tmp/runs/COORD-PT/LOG.md.

## NVENC discovery stops at a missing guest DLL (card #609) (2026-12-10T02:02:17Z)

c02 run 6 used queue tree 373bb8b21eefd71397be179487065e890f7a35b7, merged as 512fb6f42, nvumd-discover artifact 8b4fc24a, nvenc_trace_609 probe 284f670f, and kit 14874495. Install job run-20261210T015050Z-c3df4db0 passed. The scheduler’s first child start failed on infrastructure and its retry passed.

CUDA initialization through cuCtxCreate returned 0. LoadLibrary for nvEncodeAPI64, NvEncodeAPIGetMaxSupportedVersion (12.1), and NvEncodeAPICreateInstance succeeded. nvEncOpenEncodeSessionEx returned 1 (NV_ENC_ERR_NO_ENCODE_DEVICE), and the probe skipped the next 14 steps. cuCtxDestroy returned 0 and the probe exited 0 without reaching its time cap. The discovery verdict was FAIL.

The import log shows the NVIDIA 539.72 encoder DLL loaded its other System32 dependencies. Both LoadLibraryExW and LoadLibraryExA returned NULL with error 126 (module not found) for nvcuvid.dll with flag 0x800, which limits the search to System32. The export had no NvUmdDiscoveredRmControlsTrace, so no unknown RM control was observed reaching the driver. The only refused escape was the known teardown escape 0x01000140. The evidence points to a missing user-mode DLL as the immediate blocker.

Criteria (a) through (d) passed: 27 CreateAllocation calls with zero refusals, cuCtxCreate=0 with 23 packets accepted, zero host Xids, and a complete export with the refused-bytes trace absent. Criterion (e), NVENC encode, failed. Criterion (f), bitstream decode, was not applicable because the probe produced no bitstream. The journal window was 01:50:48–02:02:16 UTC, and the final check at 02:03:08 UTC still showed zero Xids.

Stop job child-20261210T020234Z-ae9c53e8 returned 0. virsh confirmed c02 was off at 02:02:54 UTC. c03 was untouched.

Spike plans to add NVIDIA 539.72 nvcuvid64.dll from the same package as an nvenc support file (SHA-256 prefix e134ad94, 12069608 bytes), staged in the guest as C:\Windows\System32\nvcuvid.dll. R609k2 subsequently accepted kit 74fdf5e6, and one c02 run 7 was admitted on the same tree and artifact. NVENC remains blocked.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v2-run6-nvenc/ (pass-criteria.txt, run-6/probe-stdout.txt, run-6/probe-exit.txt, decode/discovery.txt, post.txt, child-stop.txt, and final-state.txt). X01 checked the criteria, probe output, and final state. The install receipt is tmp/runs/run-20261210T015050Z-c3df4db0/result.json.

## c02 NVENC discovery run admitted (card #609) (2026-12-10T01:49:51Z)

Independent reviewer R609p2 accepted rebuilt probe nvenc_trace_609 (SHA-256 prefix 284f670f). Its PASS check requires SPS, PPS, and IDR NALs with payload, and it dumps the bitstream. It logs the encoder DLL’s LoadLibrary, GetProcAddress, registry, and CreateFile calls and captures module lists.

R609p2 verified a reproducible rebuild apart from the PE timestamp and checksum, eight Wine cases, a GUID-byte-flip control that fails the build, and a clean ASan/UBSan run for the NAL parser. Probe PASS also requires an offline decode of the bitstream for qualification.

Independent reviewer R609k accepted partd-v2 kit 14874495. It adds an nvenc probe kind with guest hash checks for staged nvEncodeAPI64.dll (37a1ec65), a 120-second cap, a PARTD_CARD parameter, and discovery-trace decoding. It fixes the R607k12 notes. Criterion (f), bitstream decodes, requires a largest IDR of at least 16 bytes and an ffmpeg decode on edi over standard input and output to a 640 × 480 grayscale frame.

R609k noted that a user-mode library could generate a zero-residual gray IDR. Hardware NVENC qualification still needs patterned input with a PSNR check and kernel-side encoder-submit evidence. Frame dimensions require separate verification from the decoded byte count. R609k accepted ffmpeg running as root on edi without remote resource limits for run 6 only and reran the step-0 push-stop case missing from the dry-run log.

The c02 lane permit lane-c02-609a was minted at 01:49:51 UTC (03:49 Bucharest time) for one #609 run 6, using tree 373bb8b2 (merged as 512fb6f42), nvumd-discover artifact 8b4fc24a, and probe 284f670f. Spike received GO. This diagnostic profile answers eligible unknown RM controls. Run 6 ended at nvEncOpenEncodeSessionEx when the encoder DLL could not load nvcuvid.dll. NVENC remains blocked.

Retained inputs are tmp/runs/spike594/609-probe/nvenc_trace_609.exe and tmp/runs/spike594/601-v2/partd-v2.sha256. The admission is recorded in tmp/runs/COORD-PT/LOG.md.

## Initial NVENC session probe review returned (card #609) (2026-12-10)

Work has started on the first NVENC session on osvgpu. Probe nvenc_trace_609 (SHA-256 prefix 1b5d0435) uses the CUDA device type and NVENC SDK 12.1 declarations. Independent reviewer R609p verified the API calls, structure layout, and cleanup, and returned the probe with two blocking findings.

R609p found that the original PASS check accepted a start code alone and that the probe lacked logs for the DLL’s driver discovery. R609p2 accepted the rebuilt probe after both fixes.

The staged NVIDIA 539.72 nvencodeapi64.dll is 994536 bytes, version 31.0.15.3972, with SHA-256 prefix 37a1ec65. The staged DLL and probe are retained in tmp/runs/spike594/609-probe/. R609k subsequently accepted the nvenc probe kind in partd-v2. See the run-6 admission for the current status.

## CUDA compute card closed and kit hardening accepted (card #607) (2026-12-10T01:09:00Z)

#607 was marked Done on Spike’s board at 01:09 UTC (03:09 Bucharest time) after c02 run 5 passed native CUDA compute and readback. The native PASS applies to nvumd-probe.

Independent reviewer R607k12 accepted partd-v2 kit hardening with manifest hash prefix 0e1d0fc8. The review verified all six R607k11 follow-ups offline. The kit hash covers the probe hash allow-list and the restored decoders. The host Xid check works independently of env.sh and fails closed. Directory creation is atomic and evidence names beginning with a hyphen are refused. Long pushes include an Xid check with a 10-second timeout, no shell, and a 1–8 second clamp. The worst-case check gap is about 18 seconds.

Non-blocking findings: an OSError in the push check exits 1 instead of 3, the baseline epoch lacks numeric validation, some comments are stale, and the push stop lacks an end-to-end dry test. The accepted manifest is retained in tmp/runs/spike594/601-v2/accepted-0e1d0fc8/partd-v2.sha256.

## Native CUDA compute and readback pass on osvgpu (card #607) (2026-12-10T01:06:34Z)

c02 Part D run 5 passed overall. Native CUDA compute and readback are verified for the nvumd-probe build profile. The default build leaves this path disabled.

Run 5 used queue tree ddfe792451cfc50caccb9089eefad963cedfb548, merged as 489c8a14d, and artifact cff585ef. It used the cuda_trace_608.exe probe (889c0f52, guest and host hashes matched), partd-v2 kit 3d09d0a0 accepted by R607k11, and a 60-second cap. The driver was the same as in run 4.

All 14 reported steps returned 0. cuInit and cuDeviceGetCount returned 0. The probe found one NVIDIA RTX 6000 Ada-6Q with 6442450944 bytes (6 GiB). The probe passed cuCtxCreate, cuModuleLoadData (PTX JIT), cuModuleGetFunction, cuMemAlloc_v2, cuMemcpyHtoD_v2, cuLaunchKernel, cuCtxSynchronize, cuMemcpyDtoH_v2, cuMemFree_v2, cuModuleUnload, and cuCtxDestroy.

The probe reported RESULT readback input=35 output=42 want=42 PASS and RESULT cuda compute PASS, then EXIT 0 with killed_by_cap=0.

All five criteria passed. Criterion (a) recorded 28 CreateAllocation calls and zero refusals. Criterion (b) recorded probe exit 0, cuCtxCreate=0, and 25 packets accepted. Criterion (c) found zero host Xids from the 00:51:49 UTC baseline through the final check at 01:06:40 UTC. Criterion (d) confirmed the refused-bytes trace was absent with all four expected export values present. Criterion (e) passed compute and readback.

Guest and host hashes matched for the staged files: nvcuda64.dll (6ef37da6), nvcubins.bin (c1bd37bd), nvptxjitcompiler64.dll (89edac05), and nvvm64.dll (643ee100). Module load returned 0 with the JIT DLLs staged alongside the executable, validating the layout R607k11 identified as an inference before the run.

Stop job child-20261210T010640Z-c34f71ff returned 0. virsh confirmed c02 was off at 01:06:55 UTC. c03 was untouched and remains quarantined since its 21:07:42 UTC Xid.

The 64 MiB allocation cap eliminated the Xid 31 failure in the follow-up run. The 1 GiB GPU-MMU aperture resolved the out-of-memory failure. With the successful CUDA-limit RM reply, cuCtxCreate progressed from 999 to 801 to 0 across runs 2–4. The longer probe and the kit that stages the JIT DLLs completed the compute validation in run 5.

The #607 driver worker under Spike implemented the driver fixes. The kit and probe workers delivered the validation. R607x, R607y, R607z, R607k10, R607p, and R607k11 conducted independent reviews.

R607k12 accepted the six R607k11 kit-hardening follow-ups offline under a new hash. The non-blocking findings on 607/19 and 607/20 remain open. c03 shutdown and X01 token renewal await the owner.

Retained evidence is in tmp/runs/spike594/601/evidence/partd-v2-run5/ (pass-criteria.txt, run-5/probe-stdout.txt, run-5/probe-exit.txt, step0-push.txt, run-5/hashes.txt, post.out, and stop.out).

## c02 Part D run 5 admitted with the compute probe (card #607) (2026-12-10T00:50:50Z)

Independent reviewer R607p returned probe2, cuda_trace_608 (889c0f52). The probe code was correct. The kit failed to stage the PTX JIT DLLs nvptxjitcompiler64.dll and nvvm64.dll, and it still launched and killed cuda_trace_607.exe by name.

Independent reviewer R607k11 accepted probe2 and the run-agnostic partd-v2 kit (3d09d0a0) together after both blockers were fixed. The DLL hash prefixes 89edac05 and 643ee100 match the rounds CUDA 539.72 fixture and serve/dd.tar. Staging fails closed. The kit accepts a run number, evidence directory, slot, profile, and probe cap of 10–120 seconds. It allows c01, c02, and c04 and refuses c03 while quarantined. New criterion (e), cuda compute PASS, fails closed.

R607k11 recorded eight non-blocking findings. The kit leaves the probe hash unpinned, so X01 checks it per run. The host script revalidates on every Xid check. Two decoder scripts were dropped from the kit hash. A directory-creation race remains. Evidence directory names can begin with a hyphen. DLL placement next to nvcuda64.dll remains an inference. The long DLL push lacks an intermediate Xid check. The kit requires an absolute evidence path.

The c02 lane permit lane-c02-607h was minted at 00:50:50 UTC on December 10 (02:50 Bucharest time) for one run 5, using nvumd-probe tree ddfe7924, artifact cff585ef, and cuda_trace_608 with a 60-second cap. Spike received GO. The probe exercises module load, kernel launch, readback with expected value 42, and cleanup. Run 5 subsequently passed compute and readback.

The run-5 admission is retained in tmp/runs/COORD-PT/LOG.md.

## Diagnostic NVUMD control discovery profile (card #607) (`512fb6f42`, 2026-12-10T02:37:07+02:00)

Main merged queue 607/20 (commit 13f78043, queue tree 373bb8b21eefd71397be179487065e890f7a35b7) as 512fb6f42. Only nvumd-discover enables OSVGPU_DIAGNOSTIC_NVESC_DISCOVER. Default, nvumd-probe, and every other profile keep the switch off and retain their existing behavior.

The diagnostic profile lets a single native run identify several missing RM replies. It returns RM status 0 for well-formed unknown controls with at most 0x40 bytes of parameters. It writes only the status at +0x40 and returns the input parameters unchanged. Known controls such as FB_INFO and CUDA_LIMIT follow their existing paths. Non-RM escapes remain refused and are logged in NvUmdRefusedEscapesTrace.

NvUmdDiscoveredRmControlsTrace retains the first 32 distinct controls, with command, object, parameter size, count, and the first eight parameter bytes. The log stops adding distinct entries at capacity and never wraps.

Independent reviewer R607z accepted 373bb8b2/1. Queue gate gate-20261210T002135Z-40099b57 passed. The tools/rounds changes affect tests only.

Non-blocking findings: concurrent escapes can write registry snapshots out of order, and the log uses a busy-wait lock. The 32-entry limit leaves later distinct controls unrecorded. The new logs omit oversized refused controls. An eligible control that expects output receives its original input parameters.

The nvumd-discover artifact 8b4fc24a was checked against tree 373bb8b2 and driver SHA-256 prefix dd0ba1f7. Run 5 uses nvumd-probe tree ddfe7924 and artifact cff585ef. R607k11 accepted the corrected partd-v2 kit and probe2, and c02 run 5 was admitted. Run 5 subsequently passed compute and readback.

Retained evidence includes tmp/state/reviews/373bb8b21eefd71397be179487065e890f7a35b7/1.json, tmp/runs/gate-20261210T002135Z-40099b57/result.json and the 8b4fc24a artifact manifest.

## First successful CUDA context creation and destruction on osvgpu (card #607) (2026-12-10T00:16:44Z)

c02 Part D run 4 passed overall on queue tree ddfe792451cfc50caccb9089eefad963cedfb548, merged as 489c8a14d, with nvumd-probe artifact cff585ef and kit 5c9f8525 accepted by R607k10. Install job run-20261210T000603Z-bf381d98 passed.

The probe returned cuInit=0 and cuDeviceGetCount=0 with one device, NVIDIA RTX 6000 Ada-6Q, and reported 6442450944 bytes of memory. cuCtxCreate returned 0, after returning 801 in run 3 and 999 in run 2. cuCtxDestroy returned 0 and the probe exited 0.

All four criteria passed. Criterion (a) recorded 27 CreateAllocation calls and zero refusals. Criterion (b) recorded probe exit 0, cuCtxCreate=0, and 23 packets accepted. Criterion (c) found zero host Xid lines since the step-0 baseline. Criterion (d) confirmed the refused-bytes trace was absent in a complete export with 4 of 4 expected values.

RM control 0x00809909 at escape #203 returned RM status 0 and the library continued with submit #204. Escape #216 returned RM status 0 during cuCtxDestroy and was followed by DestroyAllocation2 #217. NvUmdCudaLimitAnsweredTrace was 0x200000000, recording two answers. The only non-zero RM status was the existing deliberate 0x56 on escape #9, command 0x20808159.

Stop job child-20261210T001704Z-105d65cd returned 0. virsh confirmed c02 was off at 00:17:19 UTC. The post-stop journal check since 00:06:01 UTC returned 0 with zero Xids. c03 was untouched.

Run 4 covered context creation and destruction. Run 5 was planned on the same tree and artifact with the longer cuda_trace_608.exe probe for module load, kernel launch, readback, and cleanup, using the run-agnostic partd-v2 kit. Independent review accepted the probe and corrected kit, and c02 run 5 was admitted. The 607/20 discovery build merged separately as 512fb6f42. Run 5 subsequently passed compute and readback.

The #607 driver worker under Spike implemented the driver fixes. R607x, R607y, and R607k10 conducted the independent reviews.

Evidence is retained in tmp/runs/spike594/601/evidence/partd607-run4/ (pass-criteria.txt, run-4/probe-stdout.txt, post.out lines 128–136, and child-stop.txt). X01 checked the criteria, probe output, and RM-control report. The install receipt is tmp/runs/run-20261210T000603Z-bf381d98/result.json.

## c02 Part D run 4 admitted (card #607) (2026-12-10T00:05:14Z)

Independent reviewer R607k10 accepted the run-4 kit, whose partd607.sha256 hash begins 5c9f8525. The kit selects run 4 and refuses runs 1–3. The post-run report now lists each 0x00809909 escape with its RM status and the next call, plus the answered trace. The update also corrects the memory-read note and fail-closed reporting. Criterion (b) still requires probe exit 0 and cuCtxCreate=0.

R607k10 regenerated the kit delta and verified that guest operations match run 3. An offline replay of the run-3 trace reproduced RM status 0x56, then DestroyAllocation2, then cuCtxCreate=801. The review recorded five non-blocking findings about report wording.

The c02 lane permit lane-c02-607g was minted at 00:05:14 UTC on December 10 (02:05 Bucharest time) for one run 4, using queue tree ddfe7924, merged as 489c8a14d, and nvumd-probe artifact cff585ef. Spike received GO. Run 4 subsequently passed context creation and destruction.

The owner approved four plans late on December 9 UTC to shorten the fix-and-run cycle. Each gets its own review. The 607/20 diagnostic discovery build will stay outside the default profile. partd-v2 will support multiple run numbers. The lane plan covers c01, c02, and c04 in parallel. c01 and c04 are free, and c03 remains quarantined. A longer probe will continue past cuCtxCreate.

The admission is recorded in tmp/runs/COORD-PT/LOG.md. The retained manifest tmp/runs/spike594/601/partd607.sha256 has SHA-256 5c9f8525f6cc0edc8e89a5cdf0fa293ff1a685c3abddfba508507d065e08b98e.

## CUDA limit RM control returns success (card #607) (`489c8a14d`, 2026-12-10T01:55:15+02:00)

Main merged queue 607/19 (commit f1d97c9e, tree ddfe792451cfc50caccb9089eefad963cedfb548) as 489c8a14d. For RM control 0x00809909 in the exact run-3 form, the driver now returns RM status 0 and leaves the parameter byte unchanged. In run 3, the previous NOT_SUPPORTED reply (0x56) caused CUDA context creation to fail.

Independent reviewer R607y accepted ddfe7924/1. Queue gate gate-20261209T234019Z-cc5425d7 passed all 14 steps.

R607y checked the public NVIDIA 535.98 source. In kern_cuda_limit.c, line 77 marks the parameter as input, line 106 reads bCudaLimit, and lines 114–119 forward internal control 0x802009 only when the limit changes. The public handler itself writes no parameter fields.

The implementation of internal control 0x802009 is unpublished. The choice to return success is an inference from run 3, and CUDA has yet to exercise that reply natively. The public 535.98 Device export table in g_device_nvoc.c lacks 0x809909, so lookup in that RM would return NOT_SUPPORTED.

Non-blocking findings: the header comment should credit the run-3 evidence. The revert disables the entire reply path, and the poison-buffer check distinguishes 0 from 0x56. The +0x30 and +0x34 handles are still unchecked, as in 607/18. The reply trace counter is shared across adapters.

Run-4 nvumd-probe artifact cff585ef was verified against tree ddfe7924 and driver SHA-256 prefix cc5c8c63. R607k10 accepted kit 5c9f8525. The c02 run verified the reply during successful context creation and destruction.

Retained evidence includes tmp/state/reviews/ddfe792451cfc50caccb9089eefad963cedfb548/1.json, tmp/runs/gate-20261209T234019Z-cc5425d7/result.json and the cff585ef artifact manifest.

## c02 run 3 reaches the CUDA limit control reply (card #607) (2026-12-09T23:40:13Z)

Spike and the kit worker ran c02 on tree 03158562 with nvumd-probe artifact deea04ee and kit d7ad0bb0. Install job run-20261209T232914Z-18d5a1e7 passed. The first child-start attempt ended with infrastructure exit 3 and the retry passed.

The probe exited 0, cuInit returned 0, and the device was found. cuCtxCreate changed from 999 in run 2 to 801 (CUDA_ERROR_NOT_SUPPORTED) in run 3. Criterion (a), no allocation refusal, passed. Criterion (b), probe exit 0 and cuCtxCreate=0, failed. Criterion (c), no new host Xid, passed. Criterion (d), refused-bytes trace absent in a complete export, passed. Overall verdict: FAIL.

Trace lines 4151–4190 show that escape #204, RM control 0x00809909, returned NT success with RM status 0x56. The next call, #205, was DestroyAllocation2. The library began teardown and returned CUDA_ERROR_NOT_SUPPORTED, answering R607x point 1 for this control. The owner rule in #594 precludes measuring the closed 539.72 driver or host RM reply for point 2.

The 23:29:12–23:40:13 UTC host journal check returned 0 and found zero new Xids. A check after stop also found zero. The aperture peak was 117817 pages (460.2 MiB), all 22 submits were accepted, and all requested paging fences were reached. The first post-exit memory reading showed 5.61 GiB free of 7.91 GiB. The kit stopped c02 and virsh confirmed shutoff at 23:40:37 UTC. c03 remained running and quarantined.

The RM success reply merged as 489c8a14d after the queue gate passed and R607y accepted it. The run-4 kit review and c02 admission are recorded above. cuda-compute remains blocked.

The worker posted the result on #607 at 23:41:01 UTC. Retained evidence is in tmp/runs/spike594/601/evidence/partd607-run3/ (pass-criteria.txt, post.out, child-start.txt, child-stop.txt, and run-3/trace.log, probe-stdout.txt and guest-memory-1.txt). The install receipt is tmp/runs/run-20261209T232914Z-18d5a1e7/result.json.

## CUDA limit RM control receives an in-band reply (card #607) (`d8f407e7a`, 2026-12-10T01:28:13+02:00)

Main merged queue 607/18 (commit 3145889b, tree 03158562915d0ec441a811e28c0a5c5ca455a284) as d8f407e7a. RM control 0x00809909 (NV0080_CTRL_PERF_CUDA_LIMIT_CONTROL) in the exact run-2 form now returns NT STATUS_SUCCESS with RM NOT_SUPPORTED (0x56) at offset +0x40.

The public NVIDIA open-gpu-kernel-modules 535.98 Device export table lacks this command, so resControlLookup returns NOT_SUPPORTED. Whether the closed 539.72 driver or the host RM would give the same reply remains unverified. Run 3 tests whether the in-band reply lets CUDA continue. That result can show how CUDA handles NOT_SUPPORTED on this stack, while the closed RM reply remains an inference.

Independent reviewer R607x accepted 03158562/1. Queue gate gate-20261209T231159Z-97a4f037 passed all 12 suites. Non-blocking findings: the match leaves the +0x30 and +0x34 handles unchecked and accepts any device on the adapter. The refused-control trace also runs in default builds. Size near-misses are covered by the unit test only.

The nvumd-probe artifact deea04ee was verified against queue tree 03158562 and driver SHA-256 prefix ada9a807. R607k9 accepted kit d7ad0bb0. The c02 lane permit lane-c02-607f was minted at 23:28:23 UTC on December 9 (01:28 Bucharest time on December 10) for one partd607 run 3. Spike received GO. Run 3 returned cuCtxCreate=801.

c03 remains running and quarantined after its Xid at 21:07:42 UTC and needs the owner to shut it down. The X01 token expired at 20:56:49 UTC. At this stage, context creation still needed to pass.

Retained evidence includes tmp/state/reviews/03158562915d0ec441a811e28c0a5c5ca455a284/1.json, tmp/runs/gate-20261209T231159Z-97a4f037/result.json, the deea04ee artifact manifest, and the run-3 admission in tmp/runs/COORD-PT/LOG.md.

## c02 verifies the 1 GiB aperture and reaches the next CUDA blocker (card #607) (2026-12-09T23:01:24Z)

c02 Part D run 2 used queue tree cd8ee22a0b55bb8d4056fc863e07db14da8441f6, merged as c02c948ca, and nvumd-probe artifact a872604d7617049c00479f4ca90e9ac7dd54622b1962b4c57b7ef3d5cc283a22. Install job run-20261209T225002Z-971e4c71 passed.

The probe exited 0 and cuCtxCreate returned 999 (CUDA_ERROR_UNKNOWN). The 1 GiB aperture was verified natively and the earlier out-of-memory failure did not recur. The trace recorded zero GetDeviceState calls, a paging-fence high-water of 0x1b8e equal to the highest requested fence, and ApertureMappedPagesPeakTrace of 118159 pages (461.6 MiB). All 22 submits were accepted and ModeFailureCountTrace was zero. Guest free memory was 5.09 of 7.91 GiB about four minutes after probe exit.

The host journal check for 22:50:00–23:01:23 UTC returned 0 and found zero new Xids. The host count remains three. Criterion (a), no allocation refusal, passed. Criterion (b), probe exit 0 and cuCtxCreate=0, failed. Criterion (c), no new host Xid, passed. Criterion (d), absent refused-bytes trace in a complete export, passed. The overall run verdict was FAIL. The kit confirmed c02 shut off at 23:01:45 UTC. c03 remained running and quarantined.

The worker traced the next context-creation blocker to escape #204, an RM control (0x0500002b) of size 0x45. It carries command 0x00809909 on the device handle with a one-byte parameter set to 1. The worker decoded it using the public NVIDIA 535 headers as class 0x0080, category PERF_LEGACY_NON_PRIVILEGED, with parameter NvBool bCudaLimit in NV0080_CTRL_PERF_CUDA_LIMIT_CONTROL_PARAMS. The driver has no reply-table entry and returns 0xc000000d. The vendor library then tears down the context.

The exact-form reply merged as d8f407e7a. Run 3 showed that CUDA treats the in-band NOT_SUPPORTED as fatal for this control.

c03 needs owner action. The coordinator token has expired and needs owner renewal, so merged main still needs a gate. At this stage, context creation still needed to pass.

The worker posted the run result on #607 at 23:02:09 UTC. Retained evidence is in tmp/runs/spike594/601/evidence/partd607-run2/ (pass-criteria.txt, post.out, child-stop.txt, decode/extra.txt, decode/params-norm.reg, and run-2/probe-stdout.txt, trace.log and guest-memory.txt). The install receipt is tmp/runs/run-20261209T225002Z-971e4c71/result.json.

## GPU-MMU aperture grows to 1 GiB (card #607) (`c02c948ca`, 2026-12-10T00:48:03+02:00)

Main merged queue 607/17 (commit 08715252, queue tree cd8ee22a0b55bb8d4056fc863e07db14da8441f6) as c02c948ca (main tree e4d4c7c140e39475cd2edb11eb02b53b786395fd). GPU-MMU builds now use a 1 GiB aperture segment and commit limit (262144 pages). Default builds retain 256 MiB. ApertureMappedPagesPeakTrace records the peak number of mapped aperture pages.

In c02 run 1, GetDeviceState reported execution state 5 (out of memory) and ModeFailureCountTrace was zero. The workload requested residency for 406 MiB of allocations against a 256 MiB commit limit, and the final MakeResident and MapGpuVirtualAddress calls returned pending.

R607w accepted review cd8ee22a/1 with no blocking findings. The reviewer verified that the segment size and commit limit agree, found no 32-bit truncation, and confirmed that the 2 MiB page table is in nonpaged pool and the trace writes at PASSIVE_LEVEL. The revert control failed as required, and 12 of 16 replays ran with GPUMMU=1. The reviewer noted that a full aperture can pin about 2 GiB of the 8 GB guest and asked to record guest available memory on the native run.

Queue gate gate-20261209T223306Z-9bc15d69 passed. The nvumd-probe build build-20261209T224507Z-b8272c7c on that tree produced artifact a872604d7617049c00479f4ca90e9ac7dd54622b1962b4c57b7ef3d5cc283a22 with the profile switches verified.

Independent reviewer R607k7 returned the Part D run-2 kit because step0 stop lacked an Xid gate (B1). Independent reviewer R607k8 accepted the revised kit. Stop refuses on any Xid, Xid mode, a missing post result, or a non-zero count. All 21 dry cases passed. Run-2 criterion (b) requires both probe exit 0 and cuCtxCreate=0.

One c02 Part D run was admitted on queue tree cd8ee22a with artifact a872604d. A new Xid stops the run. The last host Xid was at 21:07:42 UTC on December 9 and the count remains three. c03 remains running and quarantined pending owner action. The merged main tree still needs a gate because the coordinator token expired and needs owner renewal. Run 2 verified the aperture. cuda-compute remains blocked because cuCtxCreate returned 999.

Retained receipts include tmp/runs/gate-20261209T223306Z-9bc15d69/result.json, tmp/runs/build-20261209T224507Z-b8272c7c/result.json and its evidence/build/build.log, tmp/state/reviews/cd8ee22a0b55bb8d4056fc863e07db14da8441f6/1.json, tmp/runs/R607k7-review/findings.md and the Part D admission in tmp/runs/COORD-PT/LOG.md.

## c02 verifies the 64 MiB NVUMD allocation cap (card #607) (2026-12-09T22:11:56Z)

The c02 Part D probe used queue tree c14b184b28881f491114a2845d26561bd3cf1df1 (merged as main 2c8c6659d) and nvumd-probe artifact e8e8ba5b739fb2f1c28fdd569845fd5ea15e951bfe6709c3543847e06cf18830. Install job run-20261209T220437Z-521e687a passed d3d12-device. Device status was Started and the NVUMD record check passed.

The first poll, six seconds after launch, found the probe already exited with code 0. The probe counted 15 SubmitCommand calls, up from 11, and ended at call sequence 202. cuInit returned 0 and the probe identified NVIDIA RTX 6000 Ada-6Q. cuCtxCreate returned 2 (CUDA_ERROR_OUT_OF_MEMORY), so CUDA context creation remains blocked.

The 58 MiB CreateAllocation request #122 returned status 0. All 27 allocation requests had status 0 and the completed post-exit registry export lacked CreateAllocationNvumdRefusedBytesTrace. No new host Xid occurred. The last remained the c03 Xid 31 at 21:07:42 UTC on December 9, and the host count stayed at three. This verifies the 64 MiB allocation-cap fix natively.

Spike’s reading, under verification by the driver worker, points to the 256 MiB aperture limit in windrivers2/src/kmd/wddm.c at line 459. After submit #139 the library allocated four 64 MiB buffers and one 44 MiB buffer. These five total 300 MiB, and successful NVIDIA allocations totaled 406 MiB over the run. MakeResident and MapGpuVirtualAddress calls #149–158 returned STATUS_PENDING. GetDeviceState calls #167 and #168 reported execution state 5 (out of memory).

The GPU-MMU aperture fix merged as c02c948ca and was verified natively on c02 run 2.

c03 remains running and quarantined pending owner action. The coordinator token has expired and needs owner renewal, so the merged main tree still needs a gate. cuda-compute remains blocked because context creation fails.

Retained evidence is in tmp/runs/spike594/601/evidence/partd607/. See run-1/probe-poll.txt, probe-stdout.txt, trace.log, capture.txt, params.reg and xid-live.txt inside run-1, plus pnputil-start.txt and record-check.txt in its parent. The full worker report with pass criteria will follow on card #607.

## NVUMD allocation cap rises to 64 MiB (card #607) (`2c8c6659d`, 2026-12-10T00:03:25+02:00)

Main merged queue 607/16 (commit 0af57c69, queue tree c14b184b28881f491114a2845d26561bd3cf1df1) as 2c8c6659d (main tree 35764147310db53c679b719c266aef545ebc0e96). OSVGPU_NVUMD_ALLOC_MAX_PAGES rises from 8192 to 16384 pages (64 MiB). The driver writes CreateAllocationNvumdRefusedBytesTrace only when it refuses an allocation for exceeding the cap. The worker’s allocation-cap finding is supported by the c02 native result.

R607v returned 607/15 (review 4e039abc/1) for two missing native test checks. R607v2 accepted 607/16 (review c14b184b/1). The revised test judges the refused-bytes trace at 0x4001000 and accepts exactly 64 MiB across 32 tables.

Gate gate-20261209T214928Z-448e9da1 passed on the queue tree. The nvumd-probe build build-20261209T220200Z-742e95eb produced artifact e8e8ba5b739fb2f1c28fdd569845fd5ea15e951bfe6709c3543847e06cf18830 on that same tree with all nvumd-probe switches on its compile lines.

R607k5 returned the Part D kit because the record executable was built from a source checkout that lacked the target tree (B1). R607k6, an independent delegated reviewer, accepted the corrected kit after rerunning all 14 dry cases.

One partd607 run was admitted on c02 using queue tree c14b184b and artifact e8e8ba5b. c02 has the same RTX6000-Ada-6Q vGPU type as c03. The pass criteria require zero CreateAllocation refusals, either probe exit 0 or more than 11 packets with FIRST-WORKLOAD=yes, zero new host Xids, and an absent refused-bytes trace in a complete export. A new Xid stops the run. The 64 MiB case is the first live 32-table allocation.

The merged main tree still needs a gate. The coordinator token expired and needs owner renewal. c03 remains running and quarantined pending owner action. The host Xid count is three. cuda-compute remains blocked by CUDA context creation failing on c02.

Retained receipts include tmp/runs/gate-20261209T214928Z-448e9da1/result.json, tmp/runs/build-20261209T220200Z-742e95eb/result.json and its evidence/build/build.log, tmp/runs/607/alloc64/INDEX.md, and tmp/runs/R607k5-review/findings.md.

## Contain writes into freed GPU virtual address ranges (card #608) (2026-12-09)

Backlog. A guest-side write into a freed GPU virtual address range must be contained without raising a host Xid.

## c03 busy-trace diagnostic records a third host Xid 31 (card #607) (2026-12-09T21:07:42.028752Z)

Main d0ac917f8 passed gate-20261209T202314Z-202276f7 on tree 9a2c983a7ec789127d6c485459baeadb0be8db6e. The c03 diagnostic used that tree, nvumd-probe artifact 3b209cf5, and admission lane-c03-607c.

R607k returned the kit over the missing cold boot and lease and gaps in Xid checks during guest calls. R607k2 returned it because an Xid during step 0 would allow the run to continue. R607k3 accepted the revised kit. The coordinator reported that R607k4 confirmed the encoded clock command fix and fail-closed guard. Its sole blocker was the run-once guard matching the retained stopped attempt. Renaming that attempt to stopped-run-1-clock cleared the blocker.

The step 0 install job run-20261209T205644Z-6b39865a passed d3d12-device. Child job child-20261209T210000Z-38b2e8ad cold booted c03 at 21:00:25 UTC. The pre-run Xid delta was zero. The first attempt stopped at its boot-time guard owing to a quoting bug, before any CUDA call.

The probe started at 21:07:40.434 UTC on its second attempt. At 21:07:42.028752 UTC, about 1.6 s later, the host logged Xid 31 on channel 0xb, CE0 HUBCLIENT_CE1, FAULT_PDE ACCESS_TYPE_VIRT_WRITE at 0x5_00c1a000. The signature matches both c02 incidents. The host Xid count since 05:20 EET rose to three. On the guest clock the Xid falls around 21:07:42.46 UTC, with ±0.79 s uncertainty in the clock offset.

Two read-only live registry reads agree. The second guest export was taken after the probe exited. An independent coordinator read used a disk copy taken while c03 was running. Both reads establish which records were present. Neither establishes that an unrecorded event did not occur.

The driver accepted 11 virtual packets (GpuVaVirtualSubmitTrace=0xb). Packet 5 completed earlier copy-engine fills into the watched range while it was mapped. After packet 10 retired and the vendor library issued five DestroyAllocation2 calls, the driver logged 64 watched unmap and release operations at 21:07:42.541 UTC on the guest clock (ordinals 1353–1416, range starting at 0x500c00000). The busy-unmap counter was zero and the trace shows an empty packet head.

About 25 ms later, at guest 21:07:42.566 UTC, the driver accepted packet 11 (probe submit #132, fence 0x1032). Its own copy-engine fill targets 0x500c1a200 for 0x50000 bytes. The Xid fault address, 0x5_00c1a000, is the fill’s first page. The trace matches the fault to that fill. Packet 11 never retired, went overdue five seconds later and was reset. The probe log ends with hung submit #132 and EXIT 4.

The unmap preceded packet 11 and occurred with no packet busy, refuting path A. The c02 stopped export for run-20261209T105023Z-c7523fcb matches the c03 submit, fault, error and mapping counters, supporting the same failure sequence on c02.

The #607 note at 21:24:36 UTC withdrew path B and cancelled the proposed fence-completion fix.

The worker’s root-cause finding in the #607 notes at 21:25:47 and 21:28:20 UTC awaits independent coordinator verification. The driver caps NVUMD allocations at 8192 pages (32 MiB), set by OSVGPU_NVUMD_ALLOC_MAX_PAGES in windrivers2/include/osvgpu/wire.h at line 151 and enforced in windrivers2/src/kmd/wddm.c at line 11958. After its tenth submit, the vendor library made two 58 MiB CreateAllocation requests. The driver refused both. According to the worker, the library’s failure path destroyed the allocations, which unmapped the range. The library then submitted packet 11’s copy-engine fill into that range, causing the Xid 31 FAULT_PDE at 0x5_00c1a000 and the hung submit.

The allocation-cap fix merged as 2c8c6659d and was verified natively on c02.

c03 remains running and quarantined. The tools’ permission layer refused both the coordinator’s virsh shutdown and the lane’s rounds child stop. Shutdown requires the owner’s own command or a permission rule. The coordinator’s rounds token expired at 20:56:49 UTC and needs owner renewal. The Xid hold remains in place for full CUDA runs (host count 3), and cuda-compute remains blocked.

The #607 note at 21:20:47 UTC summarizes the trace. In tmp/runs/spike594/601/evidence/partc607/, after-exit/params-after-exit.reg has SHA-256 4ce00f5bdb9e5f82a890a7caf87312acde1be54765139a5bd679137d01d3e1ba, and after-stop/params-livecopy.reg has SHA-256 6c1ed2f842950390bfd4ba0f5cb75d8187749172a0f490feb09e1b4272861df1. See after-exit/RESULT.md, after-exit/trace.log, after-exit/decode/decode-watch.txt, after-exit/decode/decode-busy.txt, after-stop/decode/decode-busy.txt, after-exit/probe-status.txt, after-exit/probe-stdout.txt, after-stop/actions.log, journal-run.txt, and tmp/runs/R607k3-review/findings.md.

## Busy-unmap and virtual packet timing traces (card #607) (`d0ac917f8`, 2026-12-09T22:22:45+02:00)

The trace-only KMD change adds GpuVaUnmapWhileBusyTrace, accept, start and retire times for the first 16 virtual packets, and the first overdue and teardown times. Queue #607/14 (caa72b12) merged as d0ac917f8 with identical tree 9a2c983a7ec789127d6c485459baeadb0be8db6e. The worker gate gate-20261209T200120Z-d051bf35 passed on that tree. Main gate gate-20261209T202314Z-202276f7 passed on that tree.

R607u returned review 9a2c983a/1 based on a report of zero NVUMD_SUBMIT=1 gate compiles. The coordinator checked the offline-goals logs and found five such unit-test compiles and busy trace output. The gate still lacks a WDK driver build with nvumd-probe switches, a tooling gap of the same kind as #309 and #321. The separate nvumd-probe build build-20261209T201758Z-26af5c9a on the exact tree produced artifact 3b209cf5 and recorded four WDK NVUMD_SUBMIT=1 compile lines with zero errors. R607u2 accepted review 9a2c983a/2.

Non-blocking limits: unmaps after the head retires carry no time, timing retains only the first 16 packets, and there is no other-process busy-head test.

One c03 diagnostic run is admitted for tree 9a2c983a with nvumd-probe artifact 3b209cf5. The expected measured event is a repeat host Xid 31. The run kit is under independent safety review R607k. The Xid hold remains in place for other full CUDA runs, and cuda-compute remains blocked.

Retained evidence: tmp/runs/607/busytrace/evidence-q14/INDEX.md, its artifact build log, and the worker gate offline-goals logs.

## Stop-before-fill capture verifies CUDA paging order (card #607) (2026-12-09T19:34:04Z)

Spike took over #607 from Astra. One c03 stop-before-fill capture was admitted on tree e873a01c (main 3780b1ec6), which passed gate-20261209T185931Z-72be03e3. R607s returned the initial probe because it did not fail closed. R607s2 accepted the fixed probe (executable SHA-256 prefix 07de1f72) with no blocking findings and seven non-blocking findings. Those included setting the range flag before the map and using per-thread parse state (N1), enabling pipefail for the live Xid check (N3), and refusing to run when the stop variable is off or a required hook is missing (N4).

The capture ran at 19:34 UTC after install run run-20261209T192702Z-c4b2a881. The probe stopped before forwarding the fill submit and returned its designed exit code 7. No new host Xid was reported. The previous last Xid was Xid 31 at 12:53:02 EET, and the count since 05:20 EET remained two. The retained final check shows c03 shut off at 19:35:33 UTC.

Measured: the vendor library maps the range, issues a GPU wait on the map fence, then attempts the fill submit. All 32 host maps covering the 2 MiB range completed before the fill packet. The capture rules out chunk construction and submit-before-map as explanations for this sequence.

The later c03 diagnostic traced the watched unmap and the faulting fill. See the c03 busy-trace result above.

The next proposed change is KMD tracing only: GpuVaUnmapWhileBusyTrace, per-packet accept, start and retire times, and the first overdue and teardown times. It must pass gate, queue and review before one c03 native run under the stop rules. The Xid hold on full CUDA runs remains in place and cuda-compute remains blocked.

Retained evidence: tmp/runs/607/gating/findings.md, tmp/runs/R607s-review/findings.md, tmp/runs/R607s2-review/findings.md and tmp/runs/spike594/601/evidence/partb607/ (watched-decode.txt, run-1/trace.log, run-1/probe-judge.txt and xid-final.txt).

## Offline vendor paging-fence wait review reopened (card #607) (2026-12-09T18:57:35Z)

The owner reopened the offline vendor-wait investigation. The worker found no reference capture in tmp/runs. The c03 partb605-m1 trace records pointers instead of the wait arrays. Under the owner ruling, the stock NVIDIA guest driver cannot run on these guests, so there is no reference stack.

Static analysis of the vendor UMD traces #104 to residency caller 0x1804419e8. The UMD keeps the maximum of the old fence at allocation+0x2c8 and the residency output, then the maximum of that value and the map output (0x1804419f0 and 0x180441c90). Callback 0x180442dd0 either raises the device wait target at +0x640 or checks CPU-visible completion and waits if work is outstanding. The #106 packet matches wait builder 0x18042a0c5.

All 18 c03 mappings use paging queue 0x40000140 (sync 0x40000100), and two paging queues share the device. None of the 440 archived memory spans covers the object or fence-target arrays for #106. There is no CPU wait between #105 and #106, so the already-completed fast path remains possible. The direct callback site requires an intervening null-allocation map and is excluded. Six indirect sites remain.

The older c03 trace could not tie wait #106 to allocation 0x40000bc0. See the later stop-before-fill capture for the measured wait order. The reviewed follow-up is recorded in the stop-before-fill entry. This investigation was offline. Driver and test code are unchanged. The Xid hold remains in place. Full CUDA testing and cuda-compute remain blocked.

Retained project trace: tmp/runs/spike594/601/evidence/partb605-m1/run-1/trace.log, events #104–#106. Static-analysis findings are attributed to the #607 worker.

## Mapping diagnostic reports its exit status to the runner (card #607) (`bb1af9f9d`, 2026-12-09T15:40:48+02:00)

Queue #607/13 (71cde407, tree d271cf6e) passed gate-20261209T132726Z-d0ff22cd, and review d271cf6e/1 was accepted. Main bb1af9f9d (tree 82ab09db82f59783863e5b6841efdb3824ffe3e4) passed gate-20261209T134107Z-88fa1ccd. Every path now ends with EXIT <code>, with EXIT 1 on failure. This satisfies the final-line rule in rounds-core verdict.rs:62–65. Test behavior is unchanged and the manifest change is comments only.

No cuda-mapping rerun is planned. For any future run, check GpuVaVirtualCopyEngineTrace because internal bind setup may create a C7B5 object. The context teardown export precedes the later unmap, and the 10-second wait timeout prints no message.

The Xid 31 cause remains undetermined. The native discriminator is on hold. Full CUDA testing and cuda-compute remain blocked.

## Offline CUDA fault review complete (card #607) (2026-12-09T13:33:22Z)

Main commit 751c6b5b6 passed gate-20261209T131926Z-2a88a4b1 on tree 53e3948212a33fde3ec58acacdfd4f732d83df86. The offline reviews identified no demonstrated defect and changed no code.

Host map flags: OSVGPU_MAP_DMA_FLAGS=0x8110 leaves bit 31 (NVOS46_FLAGS_DEFER_TLB_INVALIDATION) clear. The offline review found that public R535 tag 535.104.05 maps, then flushes and invalidates on the non-deferred path. The deployed 535.309.01 behavior remains unverified.

Fail-closed checks: osvgpu_wddm_virtual_space_follows (osvgpu_wddm_virtual.inc:110) checks rpc_poisoned and gpuva.failure at admission (:155) and queued start (:316). A host leaf failure hidden by the UPDATE_PAGE_TABLE DDI still blocks submit. The evidence gives no basis for adding a blind FLUSH_TLB or forwarding PDEs.

Residency: c03 #104 called MakeResident with CantTrimFurther=1 and returned PENDING with fence 0x1b7b. This rules out a skipped MakeResident call. The #104 allocation identity and the fence #106 waited on remain unverified because the trace captured pointers only.

Ordering: residency and map share paging queue 0x40000140. WDDM 2.x holds dependent work until the monitored fence is signaled, and the fixed-map RPC waits for the RM reply. The review found no demonstrated ordering defect. Copy-engine translation visibility at fault time remains unconfirmed.

That offline review exhausted the evidence it examined. The cause of Xid 31 (CE0 FAULT_PDE at 0x500c1a000) remains undetermined. A native run driving copy-engine translation with v2 tracing remains on hold because it would deliberately reproduce a host MMU fault. Full CUDA testing remains on hold and cuda-compute remains blocked. The exit-marker fix merged as bb1af9f9d and passed its main gate.

[NVIDIA public R535 tag 535.104.05](https://github.com/NVIDIA/open-gpu-kernel-modules/tree/535.104.05) · [Microsoft WDDM device paging queues](https://learn.microsoft.com/en-us/windows-hardware/drivers/display/device-paging-queues)

## Mapping-only CUDA run failed on the missing exit marker (card #607) (2026-12-09T13:20:14Z)

The scheduler recorded run-20261209T132014Z-2b7a31bb on c02 as FAIL because exit_line_ok=false: the EXIT 0 marker was missing. The guest exited 0 and all three judged lines matched. The slot was not quarantined, and X01 reported no host Xid. The exit-marker fix merged as bb1af9f9d and passed its main gate. No retry was requested.

The stopped copy matched the slot disk SHA-256 (174cfc8ae42b47d9b5c20a31d9b7080aea1d74b6a8d8fdfc79c8bc96d9e79d7b) and passed qemu-img check. The copy is retained on Edi at /mnt/vgpu/evidence/607-run-20261209T132014Z-2b7a31bb/. The Parameters export is tmp/runs/run-20261209T132014Z-2b7a31bb/recovery/params-stopped.reg (SHA-256 7c6a0a02b8c77c4a2258dccace05d273f4639d017199a741a7afe1ebdac405ef).

The worker decoded 32 contiguous 64 KiB maps covering exactly 2 MiB, all with status 0, VAS 0xc1e00003 and submit count 0. Ordinal 393 covers 0x500c1a000. The single channel binding was channel 0xc1e00007, token 0xb, VAS 0xc1e00003. ComputeBind=0xc9c000000000, BindValue=0x2600c0b1d, Stage=0xa and VirtualSubmit=0. This rules out an initial map/channel VAS mismatch in this isolated test. The full CUDA allocation lifetime remains open.

Offline c03 trace review: #103 resource 0x40000b80 owns allocation 0x40000bc0. #119 DestroyAllocation2 destroys it successfully, after the fill. #118 frees [0x05000000, 0x09000000), disjoint from the destination. Between #105 map and #107 submit, #106 is a wait. The UMD requested no destruction before the fill. GPU timing, residency trimming and the c02 allocation lifetime remain unverified.

The offline comparison is complete. See the #607 offline review for the findings. Full CUDA testing stays on hold and cuda-compute remains blocked.

Retained evidence: tmp/runs/run-20261209T132014Z-2b7a31bb/result.json, evidence/tests/cuda-mapping/stdout.txt and judged.txt, recovery/actions.log, recovery/stopped-read.log and recovery/params-stopped.reg, plus tmp/runs/spike594/601/evidence/partb605-m1/run-1/trace.log for the older c03 trace.

## Mapping-only CUDA paging diagnostic (card #607) (`751c6b5b6`, 2026-12-09T15:19:07+02:00)

Merged queue #607/12, tree d8a3c778, with accepted review d8a3c778/1 and passing gate gate-20261209T130236Z-0d9b5895. Main-tree gate gate-20261209T131926Z-2a88a4b1 passed. The test allocates, makes resident and maps the 2 MiB watched range, waits on the paging fence from the CPU, and tears down the context. It issues no submit and performs no write through the mapping.

## Watched GPU VA mappings and virtual channel binding diagnostics (card #607) (`86e696c4e`, 2026-12-09T14:44:15+02:00)

Observation only, in nvumd-probe. GpuVaWatchedMappingTrace v2 retains the first 256 map, unmap and release records overlapping 0x500c00000–0x500e00000 and counts overflow. It records VA, pages, process VAS, reservation and memory handles, host map status, fence and submit ordinal. GpuVaChannelBindingTrace v2 records channel, work token, guest VAS, context share and TSG for virtual and connection channels. Mapping history v2 retains the first 64 records and a rolling 192. Fence history is also v2. Each export has a PersistStatus value. Review returned #607/10 for missing watched-range replay coverage, then accepted #607/11 as review 876b9319/1. Queue tree 876b9319 passed gate-20261209T123103Z-d9440571; main tree f50c99d2 passed gate-20261209T124439Z-e780a63c. Native validation is pending.

Offline analysis on queue tree 876b9319. The older c03 trace, events #103–#107, shows 2 MiB allocation 0x40000bc0, residency, a 512-page map at 0x500c00000 through paging queue 0x40000140, and a fill at page 26. The worker traced leaf updates from hProcess through MAP_MEMORY_DMA into process->virtual_channel.vas_handle. Channel groups and context shares use that VAS, and #603 extra channels inherit connection 0’s VAS. The code review found no evidence of a VAS split. Comparing handles across runs cannot establish a mismatch. The native cause remains undetermined.

Full CUDA testing remains on hold and cuda-compute remains blocked. The next assigned native step under #607 is one mapping-only run on c02 after a passing gate, independent review and merge. The test will create one process and virtual context, allocate and make resident the same 2 MiB range, map it, wait on the paging fence from the CPU, destroy the context and read the v2 exports. The test will issue no submit and perform no write through the mapping. The KMD’s internal compute-bind setup at context creation is permitted.

Retained evidence: tmp/runs/R607p-review/findings-2.md and tmp/runs/spike594/601/evidence/partb605-m1/run-1/trace.log, events #103–#107.

## Stopped-guest registry recovery after the second CUDA Xid 31 (card #607) (2026-12-09T12:05:38Z)

After the owner approved a graceful ACPI shutdown, c02 shut off at 12:05:38 UTC. The stopped overlay copy at /mnt/vgpu/evidence/607-run-20261209T105023Z-c7523fcb/disk-stopped-copy.qcow2 matched the source SHA-256 (78b64f954ab4c227e7a19c5e669dace2603d0878e6fdd0fdcfe2d59ab6672329) and passed qemu-img check.

virt-win-reg read 882 values from HKLM\SYSTEM\ControlSet001\Services\osvgpu-wddm\Parameters (Select\Current=1). It recovered GpuVaMappingHistoryTrace (version 1, record size 0x38) and GpuVaFenceHistoryTrace (version 1, record size 0x30), both with PersistStatus=0. The earlier live-copy read could only see values already present in the host-visible image. The stopped copy contains both histories and other GpuVaVirtual values.

GpuVaVirtualSubmitTrace=11 and GpuVaVirtualFaultTrace=1, indicating one head past deadline with zero channel errors reported by that trace. GpuVaVirtualCopyEngineTrace=0xffffffff00000000 records no CE instance bound. This makes the #606 CE-bind lead less likely and leaves the fault cause open.

The coordinator released the c02 quarantine. c02 remains shut off. The #607 worker will decode the histories. Native CUDA work stays paused, and cuda-compute remains blocked.

Retained evidence in tmp/runs/run-20261209T105023Z-c7523fcb/recovery: actions.log, params-stopped.reg (SHA-256 60d532fe261c5c876e9d5e70750a3ef76ac29204877351aa4dfaa671108bafde) and stopped-read-summary.txt. The quarantine release is recorded in tmp/state/audit.jsonl.

## Repeat CUDA Xid 31 during context creation (card #607) (2026-12-09T10:53:02Z)

Native incident 2. run-20261209T105023Z-c7523fcb quarantined c02 while running cuda-compute on queue tree 5f5e92be with nvumd-probe. At 10:53:02 UTC the host journal recorded Xid 31 on channel 0xb, CE0 HUBCLIENT_CE1, with FAULT_PDE on a virtual write at 0x5_00c1a000. Streamed output verified the fixtures and recorded cuInit=0 and cuDeviceGet=0. The last marker entered cuCtxCreate_v2, with no return. The earlier diagnostic reached cuCtxCreate=0 and then error 709 at module load. X01 reported the host GPU idle afterwards, with no other Xid.

Managed child stop was refused because c02 was quarantined. The guest remained running. The read-only live overlay copy at /mnt/vgpu/evidence/607-run-20261209T105023Z-c7523fcb/ has SHA-256 7619552355619d71162408e2d315e4c8ab3f4929e61c24a8242d1713c9861e8d. virt-win-reg selected ControlSet001 (Select Current=1) and exported 849 osvgpu-wddm Parameters values (params-live.reg SHA-256 fc418e006f9f3b7282e83a09a7109c13ae434c05f5446d8de7441e3c43688163). GpuVaMappingHistoryTrace, GpuVaFenceHistoryTrace, any PersistStatus values and any GpuVaVirtual-prefixed values were not found in a live copy. The stopped-guest follow-up recovered the histories.

CUDA and nvumd-probe native work is stopped. c02 was quarantined and running at the time of this live copy. The stopped-guest recovery records the subsequent shutdown and quarantine release. cuda-compute remains blocked.

Retained evidence in tmp/runs/run-20261209T105023Z-c7523fcb: result.json, evidence/host/journal.txt, evidence/tests/cuda-compute/stdout.txt, and recovery/actions.log, recovery/child-stop.json, recovery/domstate-after-stop.txt, recovery/params-live.reg and recovery/reg-read.log.

## Mapping and fence histories for CUDA diagnostics (card #607) (`b8acbc34d`, 2026-12-09T12:49:07+02:00)

Observation only, in nvumd-probe. Version 1 bounded rings record GPU virtual address mapping lifetimes and fence targets. The timeout worker and context teardown persist GpuVaMappingHistoryTrace and GpuVaFenceHistoryTrace under HKLM\SYSTEM\CurrentControlSet\Services\osvgpu-wddm\Parameters, with flush and PersistStatus values. Review returned #607/8 because the mapping trace was compiled out of every replay. Review 5f5e92be/1 accepted #607/9, which passed gate-20261209T103509Z-d341f3b2. Main tree 9c5b93b0 passed gate-20261209T104927Z-69b6e892.

## CUDA compute run quarantined after Xid 31 (card #607) (2026-12-09T09:45:05Z)

Native failure. run-20261209T094147Z-71f863e2 on c02 ran cuda-compute with nvumd-probe on queue tree 75ea8321. The scheduler quarantined the run and exited 5. At 09:45:05 UTC the host journal recorded Xid 31 on channel 0xb, CE0 HUBCLIENT_CE1, with FAULT_PDE ACCESS_TYPE_VIRT_WRITE at 0x5_00c1a000. The test produced no stdout before the fault. The effect of the debugger reply on the earlier module-load error 709 remains unknown.

Offline lead from the older c03 trace: #105 mapped 0x200 pages at 0x500c00000 guest-side, and #107 requested an 8-byte CE fill to 0x500c1a000. The fault suggests the CE channel may lack that mapping in its address space. The #606 CE bind is an unconfirmed lead.

X01 reviewed the incident as a per-channel fault and released the c02 quarantine after confirming the host GPU was idle and healthy, the control window was clean, and no further Xid appeared. X01 confirmed c02 was shut off. CUDA and nvumd-probe native work remains paused. The approved observation-only follow-up is recorded in the second Xid 31 incident.

Retained evidence: tmp/runs/run-20261209T094147Z-71f863e2/result.json, evidence/host/journal.txt and evidence/tests/cuda-compute/stdout.txt in that run, the c02 quarantine-release entry in tmp/state/audit.jsonl, and tmp/runs/spike594/601/evidence/partb605-m1/run-1/trace.log lines 724 and 788.

## Provisional NVIDIA debugger allocation reply (card #607) (`19cf896a4`, 2026-12-09T11:39:26+02:00)

nvumd-probe builds return RM NV_ERR_NOT_SUPPORTED (0x56) for the captured 0x83de debugger allocation escape (#115, 0x0500002a) on a live virtual context. The reply makes no host call and allocates no object. The +0x44 status offset remains inferred. Review returned #607/5 for a missing miniport replay and accepted #607/6 as review 75ea8321/1. Queue tree 75ea8321 passed gate-20261209T092503Z-7ae3e42c; main tree d9eeb01e passed gate-20261209T093948Z-e20f6937.

## CUDA context creation reached; module load failed (card #607) (2026-12-09T09:04:06Z)

Diagnostic native failure. run-20261209T090406Z-9bf0a066 on c02 ran cuda-compute with nvumd-probe on main tree 199afa18. The fixture was verified in two osvgpu-wddm DriverStore directories. cuInit, cuDeviceGet, cuCtxCreate and cuCtxGetCurrent each returned 0, reaching native CUDA context creation on OSVGPU for the first time. cuModuleLoadData and cuCtxDestroy both returned 709. No kernel launched. Follow-up #607-5 investigates a narrow RM unsupported reply for the 0x83de debugger allocation seen in the earlier trace, with no host RPC or new class allocation. The test reported EXIT 1 and the result recorded no quarantine. X01 confirmed c02 was shut off.

Retained evidence in tmp/runs/run-20261209T090406Z-9bf0a066: result.json (verdict, tree, profile and exit), evidence/tests/cuda-compute/stdout.txt (fixture and CUDA return codes), and evidence/tests/cuda-compute/precondition.json (driver Code 0).

## Managed install ISO limit raised to 256 MiB (card #607) (`0929c650b`, 2026-12-09T10:48:11+02:00)

The managed install ISO bound rose from 64 MiB to 256 MiB in the client and Edi host. Queue #607/4 (tree dbe2d8fe) passed gate-20261209T083448Z-071f67ef; R607m accepted review dbe2d8fe/1. Tool 129cf377 was deployed and serve restarted. Merged tree 199afa18 passed gate-20261209T085216Z-02d67e5e. Earlier c02 run run-20261209T083106Z-1a6723ec stopped at media staging because its 172,025,856-byte ISO exceeded the old cap. The test did not run.

## Native CUDA compute test with pinned support files (card #607) (`de8e19d1c`, 2026-12-09T10:30:48+02:00)

The cuda-compute test runs in the system session with nvumd-probe. It stages the four pinned support files, copies and verifies nvcubins.bin in every osvgpu-wddm DriverStore folder, runs a real CUDA kernel, and checks its readback against host-computed input + 7. Queue #607/3 (tree 1e81dd38) passed gate-20261209T081441Z-5346f007 with toolchain 485a71a2. R607t accepted review 1e81dd38/1. Native validation is pending. Attempt run-20261209T083106Z-1a6723ec stopped at media staging with an invalid artifact install ISO entry before the test ran.

## Driver toolchain re-import with the CUDA fixture (card #607) (`b05e2168c`, 2026-12-09T10:09:24+02:00)

Driver toolchain 485a71a2 re-imports the copied part and system list of 628ca1db with the CUDA fixture. The manifest differs by four fixture lines and the per-import Wine base stamps. Toolchain verification exited 0 with no mismatches. Tool 2b83f8a8 includes the import change and the new driver toolchain configuration. Earlier gates used the previous tool and toolchain.

## Optional hash-pinned CUDA fixture in toolchain import (card #607) (`c302face5`, 2026-12-09T10:02:19+02:00)

rounds toolchain import accepts an optional hash-pinned cuda-fixture directory of four NVIDIA files and exposes it to builds as CUDA_FIXTURE_DIR. Queue #607/2 (tree 59082763) passed gate-20261209T074710Z-4e27df26 on toolchain 628ca1db. R607 accepted review 59082763/1. The importer was deployed in tool 2b83f8a8 with the re-imported toolchain.

## C7B5 copy-engine bind on virtual channels (card #606) (`ed5834da9`, 2026-12-09T08:59:03+02:00)

Virtual channels bind a C7B5 copy-engine object on subchannel 4. OSVGPU_INTERNAL_VIRTUAL_CE follows COMPUTE_BIND and is on in d3d12-probe and nvumd-probe. Default builds keep it off. R606 accepted review dbd6c6d2/1 for queue #606/1 (e9d3c7545). Gate gate-20261209T064257Z-d1e53cab and the queue-listed gate-20261209T065523Z-1e109ff2 both passed on queue tree dbd6c6d2. The merge retained both #605 and #606 traces in the destroy_context block. Gate gate-20261209T065928Z-dfaaea35 passed on merged tree d9e4662d.

Native validation is pending. The copy-engine bind adds a host request and one handle per virtual channel. A host that refuses every instance can receive up to ten requests per channel. Before relying on other d3d12-probe results from this build, check GpuVaVirtualComputeBindTrace, GpuVaVirtualCopyEngineTrace and the host journal on the next native d3d12-probe run.

## Provisional NVIDIA virtual-context escape replies (card #605) (`df54e7085`, 2026-12-09T08:54:13+02:00)

GPU-MMU builds accept NVIDIA escapes 0x0200001E and 0x01000021 from a virtual context after strict 0x38-byte packet validation. The provisional success reply leaves the buffer unchanged, makes no host call, and records counters and first-call traces at context destroy. Default builds still refuse both escapes with 0xC000000D. Queue #605/1 (17346fb82, tree b7646dc6) passed gate-20261209T063632Z-7c6af808 and review b7646dc6/1 was accepted by R605.

The reviewer noted that 0x01000021 may be a wait or flush. It returns immediately while semaphore payload 2 is still in flight. The next native run will determine whether a bounded wait is needed. CUDA context creation remains blocked pending that run.

## Second real NVIDIA submit passed the GR geometry spike (card #601) (2026-12-09T06:22:17Z)

Passing spike result. The second real single-connection probe ran on c03 with nvumd-probe, tree d9ab78bbd33a10201cd32a17fe147ed20dfba17c (main 34dd2fe4f), from 06:22:17 to 06:22:21 UTC. The NVIDIA record reported gpcs=11 and tpcs=64. Two submits were accepted and completed, with GpuVaVirtualSubmitTrace=2, GpuVaVirtualFaultTrace=0, zero host Xid in the run window, no HUNG, and probe EXIT 0.

CUDA context creation remains blocked on #605. cuCtxCreate returned 999, and the trace shows escapes 0x0200001E and 0x01000021 refused with 0xC000000D. X01 reported c03 shut off at 06:23:37 UTC. The retained final check confirmed it was off.

Retained evidence in tmp/runs/spike594/601/evidence/partb: record-check.txt (record fields), run-1/probe.utc and run-1/probe-end.utc (run window), run-1/probe-stdout.txt and run-1/trace.log (probe and escapes), run-1/trace-after.txt (submit and fault counters), post.txt (host Xid window), and xid-final.txt (shutdown confirmation).

## Host GR geometry for the NVIDIA adapter record (card #601) (`34dd2fe4f`, 2026-12-09T08:14:19+02:00)

GPU-MMU builds query host function 156 at adapter start for GR geometry, including GPC/TPC counts, SM order and GPC/TPC mask controls. The geometry fills the NVIDIA adapter record TPC count, which was zero in the Xid 69 spike. Default builds make no new start-time host call and return STATUS_NOT_SUPPORTED for the NVIDIA record. The nvumd-record and nvumd-escapes manifests moved to d3d12-probe. Review returned #601/3 because of the default-build start dependency and accepted #601/4. The accepted queue tree d9ab78bb passed gate-20261209T061005Z-94e9e849. The second real-submit spike passed on this tree. Formal native qualification remains pending.

## Virtual fault handling in nvumd-probe (card #604) (`041f69610`, 2026-12-09T06:50:55+02:00)

Virtual fault handling is enabled only in nvumd-probe, with an NVDA fault replay. Review accepted the profile for single-tenant spike guests. Escape gating is required before enablement in any other profile. Queue #604/2 on tree a68af2f2 passed gate-20261209T044851Z-a56a4ca4. Native validation is pending.

## Host channel errors can fault the virtual packet fence (card #604) (`eceed600b`, 2026-12-09T06:34:40+02:00)

A host channel error faults the virtual packet fence with DXGK_INTERRUPT_DMA_FAULTED. Review accepted the change with the switch off. Main tree 45c753c8 passed gate-20261209T043454Z-888e96d5. The same tree passed queue gate gate-20261209T042955Z-d3cfeade for #604/1. Native validation is pending.

## D3D12 static-dump diagnostic result

run-20261209T042705Z-0ab96782 passed d3d12-device with EXIT 0 on c03, static-dump profile, queue tree 6c29a32af (#601/2).

## First real NVIDIA submit failed with Xid 69 (card #601, Part B) (2026-12-09T03:15:27Z)

Spike evidence. A single real NVIDIA submit on c03 with the nvumd-probe build of tree 0598055e was accepted and queued. X01 confirmed that the host logged one Xid 69 at 03:15:27 UTC: nvidia-vgpu-mgr class error, channel 000b, class 0000c9c0, offset 000002ec, data 00000000, error code 00000004. The spike attributed the failure to the zero TPC count at adapter-record offset +0x25d, which makes the NVIDIA library program an SM count of zero. Real submission is stopped. X01 reported no further Xid, all guests off, and the host normal. No rounds result was issued for this spike.

## NVIDIA multi-connection channels per CUDA context (card #603, Part A) (`502fc8cb5`, 2026-12-09T05:07:40+02:00)

Reviewed and accepted with the feature switched off. The KMD can route NVIDIA submissions over multiple channels per CUDA context, and no profile enables the switch. Enablement is blocked: the packet fence covers channel 0 only, and the remaining channels must be fenced or drained before signalling. Gate gate-20261209T030758Z-af63951a passed on main tree cf8ddf3a. Native validation is pending.

## GPU virtual address teardown order in nvumd-alloc (card #596) (`af95fea16`, 2026-12-09T04:44:37+02:00)

The nvumd-alloc test now frees GPU virtual address space before destroying the allocation and retains the #602 32 MiB case. Native run run-20261209T025808Z-2ea55733 passed on c04, integrated tree 0598055e, profile d3d12-probe. The device, system and 32 MiB cases passed with EXIT 0. The destroy-first system case remains informational. The test-only queue tree also passed device and system cases on c02 in run-20261209T024323Z-a683c734.

## NVIDIA 32 MiB push buffer in GPU-MMU builds (card #602) (`9cab7dba4`, 2026-12-09T04:41:14+02:00)

The GPU-MMU KMD admits the NVIDIA 32 MiB (8192-page) push buffer. The wire.h change adjusts guest-side limits. Review accepted the change and recorded exit 0 for each of the four Wine/miniport replays on the exact queue tree, including the callback replay rerun. Native run run-20261209T024114Z-966f2846 on the #602 queue tree failed before the teardown test fix. On integrated tree 0598055e, run-20261209T025808Z-2ea55733 passed on c04 with d3d12-probe, including the 32 MiB case and refusal above 32 MiB. On the same tree, run-20261209T030757Z-0e3b0955 passed d3d12-device on c03 with nvumd-probe. On the same c03 tree, run-20261209T032453Z-b361061e passed d3d12-device with d3d12-probe.

## NVIDIA descriptor allocation open fix and native teardown failure (card #596) (`fdf91a1d1`, 2026-12-09T04:17:54+02:00)

The KMD now opens NVIDIA-descriptor allocations and uses the NVDA tag from nvumd_record.h. Native run run-20261209T021642Z-61010b4d failed nvumd-alloc on c02, queue tree 4997a376d, profile d3d12-probe (EXIT 1). Both device and system allocations were created and bound successfully. The system-case test called FreeGpuVirtualAddress after DestroyAllocation2 and got 0xc000000d. This run remains failed. The teardown-order fix and passing retest are recorded under af95fea16.

## UVA heap window and NVIDIA adapter record fields (card #595, phase 2) (`5318bbd5e`, 2026-12-09T04:14:38+02:00)

The UVA heap window is [2^39, 2^40), and the adapter record includes device name and total memory. Native run run-20261209T021400Z-c1c3357b on c01 (queue tree 5a23bc56, default profile) passed nvumd-escapes and nvumd-record with EXIT 0 for both. In a separate run, run-20261209T021645Z-b6b25835 passed d3d12-device on c01 with the same queue tree and the d3d12-probe profile. Spike evidence with NVIDIA nvcuda64.dll: cuInit returned 0, the device name was NVIDIA RTX 6000 Ada-6Q, and total memory was 6442450944 bytes. Both traced GPU virtual address reservations succeeded. The earlier cuCtxCreate error 208 was absent in this trace, which reached the first allocation and returned error 2.

## NVUMD probe profile and switch-on Wine replays (card #601, Part A) (`bf8bc5116`, 2026-12-09T04:08:15+02:00)

Reviewed and accepted. The kernel-submit nvumd-probe profile extends d3d12-probe with the NVUMD submit switch. Gate gate-20261209T020628Z-3231968b passed on queue tree a05a80d9c, including the switch-on NVDA submit Wine replays and their revert control. Native validation is pending.

## Shared NVIDIA private request tag build fix (cards #596 and #594) (`01ea13ef9`, 2026-12-09T03:55:03+02:00)

nvumd_alloc.h now spells OSVGPU_NVUMD_REQUEST_TAG exactly as nvumd_record.h, resolving the -Werror conflict introduced when the two changes met on main.

## Host class list in the NVIDIA private adapter record (card #600) (`d67a3a830`, 2026-12-09T03:50:18+02:00)

The private NVIDIA UMD record now includes host classes C56F and C7B5 and drops C9B0. On c04, run-20261209T015012Z-94ae8674 passed nvumd-record on the default profile and reported eight classes. run-20261209T015326Z-f0b76d11 passed d3d12-device on d3d12-probe. Both tested queue tree d6443b76c and recorded EXIT 0. Spike evidence for cards #594 and #600. With the NVIDIA nvcuda64.dll, the trace recorded cuInit=0 and cuDeviceGetCount=0 with one device. cuCtxCreate returned 2 after its first CreateAllocation, which carried 0x24E bytes of private data and returned 0xc000000d. This observation covers initialization and enumeration. CUDA context creation remains blocked.

## NVIDIA CUDA allocation descriptor under GPUMMU (card #596) (`83aa83623`, 2026-12-09T03:25:41+02:00)

Reviewed and accepted. The KMD adds a GPUMMU path for NVIDIA’s 0x24E-byte CUDA allocation descriptor. Native run run-20261209T012453Z-a2d647c5 failed nvumd-alloc on c02 using d3d12-probe (queue tree 866e8b673). The device and system CreateAllocation2 cases returned 0xc000000d and the probe reported EXIT 1. The coordinator traced the refusal to OpenAllocation. The follow-up and its native result are recorded under fdf91a1d1.

## NVIDIA 539.72 escape test receipt and record offsets (card #595) (`ca14780c7`, 2026-12-09T03:20:42+02:00)

Reviewed and accepted. The nvumd-escapes test now prints the judged EXIT line. The record header names offsets for device name and total memory, which are currently unused. Native run run-20261209T012623Z-1e83b5bf passed nvumd-escapes with EXIT 0 on c01, default profile, queue tree 941c8698c. The judged checks cover the tested escape replies and the unknown-escape refusal.

## Ada compute class bind on process channels (card #600) (`b22052cf1`, 2026-12-09T03:17:36+02:00)

The KMD binds ADA_COMPUTE_A (class C9C0) on subchannel 1. COMPUTE_BIND is enabled only in d3d12-probe and the default profile is unchanged. Native run run-20261209T011640Z-87576c21 on c04 passed wddm-compute-bind and d3d12-device on queue tree d8794175 with EXIT 0 for both. The bind trace was GpuVaVirtualComputeBindTrace=0xc9c000000000, host context status was 0, and the coordinator reported zero Xid.

## D3D12 device test on c01 · NATIVE

Native run run-20261209T011715Z-76c093d3 on c01 independently passed d3d12-device with EXIT 0 on tree c181df07 using d3d12-probe.

## NVIDIA 539.72 UMDRIVERPRIVATE query passed on c01 (card #594, item 1) (`afdb8f0a5`, 2026-12-09T03:08:53+02:00)

The follow-up added the judged EXIT line. Native run run-20261209T010843Z-571c0e66 passed nvumd-record on c01 with tree 0ed1ff1a, artifact d784de6d, EXIT 0 and zero Xid reported. The query returned the 0xAC67-byte record and matched the reference record builder.

## NVIDIA NVDA submission parser merged disabled (card #597) (`dcb44c606`, 2026-12-09T02:58:39+02:00)

Reviewed and accepted. The parser translates the NVDA submission record into GPFIFO entries. The feature is off by default. Native validation is pending.

## NVIDIA 539.72 escape replies merged (card #595) (`2312ce8b0`, 2026-12-09T02:42:06+02:00)

Reviewed and accepted. The driver answers the covered NVIDIA 539.72 escapes in DxgkDdiEscape. Native validation is pending.

## NVIDIA 539.72 private adapter record merged (card #594, item 1) (`fed60c4ed`, 2026-12-09T02:40:36+02:00)

OSVGPU answers the 0xAC67-byte UMDRIVERPRIVATE query made by nvcuda64.dll. The native result is recorded on the afdb8f0a5 follow-up.

## Firefox remains installed in the guest base (card #591) (`39131fcd5`, 2026-12-08T23:35:36+02:00)

The final runner pin follows fix9 (3b42cee30). Firefox is installed in base b0034 and stays in the base by owner decision. firefox-qualification does not gate anything. No passing Firefox qualification is recorded.

## Firefox qualification tooling fix9 merged (card #591) (`3b42cee30`, 2026-12-08T23:35:36+02:00)

Fixes 1–9 cover catalog validation, launch and relay budgets, window readiness, GPU process sampling and evidence capture. The last fix gives each Firefox activity sample its full budget, suppresses the Terms of Use prompt and keeps the frame marker interval clear of GPU counter collection.

## Edge WebGL on ANGLE D3D11 (card #586) (`1e5fcbb92`, 2026-12-08T20:39:20+02:00)

The default build preloads the shader compiler, uses the pinned low-integrity scratch fallback, and enables RGBA8 4× MSAA by owner decision. Edge-alone run run-20261208T185456Z-77202043 on c03 observed the OSVGPU ANGLE D3D11 renderer and 9 of 10 correct captures. Capture 9 mismatched, so the overall verdict was fail. Follow-up #592 tracks the mismatch.

## Host runner input retirement and clearer CLI diagnostics (card #590) (`f43e2e46b`, 2026-12-08T09:29:10+02:00)

Done. The merged change adds deployed runner inputs to host GC and improves cancel and preflight messages. The base runner pin followed in fad803c01.

## Same-boot driver restart enabled by default (card #547) (`6d540f74e`, 2026-12-08T02:53:00+02:00)

The shipped driver frees the host RM session at stop and adopts its RPC rings on restart in the same Windows boot. The recorded arm C observation on c03 returned problem 0 with a new LUID, a healthy ringlog, StartTrace stage 12, RingAdoptTrace 1 and session resume status 0. The restart-adopt-off profile retains the previous behavior for control runs.

## Other commits integrated since the last publication

- 2026-12-08T22:49:18+02:00 `07504b1ac` Base recipe: fix d7490f859 — restore the virtio-win ISO sha256 and pin runner 40678873 (#591 fix8)
- 2026-12-08T22:41:09+02:00 `d7490f859` Base recipe: pin runner 40678873 (#591 fix8 Firefox GPU Engine sampling) (#591)
- 2026-12-08T22:41:09+02:00 `103294f1a` Merge FU-591 fix8 (7414328f8): Firefox GPU Engine sample validated only for the Firefox GPU pid, rejections name instance and value; Firefox gfx/WebGL MOZ_LOG, empty logs skipped (#591)
- 2026-12-08T21:56:32+02:00 `46ee668a7` Base recipe: pin runner 926869c6 (#591 fix7 Firefox window readiness) (#591)
- 2026-12-08T21:56:32+02:00 `cb5123fbf` Merge FU-591 fix7 (0e3d825d5): Firefox qualification selects the visible uncloaked browser window, restores or moves it on screen, retries readiness, names window state on failure (#591)
- 2026-12-08T21:38:15+02:00 `bc93455e5` Docs: rounds usage guide (docs/rounds-usage.md + docs/rounds/); move goal and plan files to old/
- 2026-12-08T21:10:32+02:00 `5ad110ce0` Base recipe: pin runner 8406223d (#591 fix6 Firefox foreground readiness) (#591)
- 2026-12-08T21:10:22+02:00 `85c6e53de` Merge FU-591 fix6 (49b9b1ee9): Firefox activity sample waits for a foreground window; Win32 1400 retryable and named; Firefox crash annotations and terminal status kept (#591)
- 2026-12-08T18:38:29+02:00 `c8730d2d0` Merge FU-591 fix5 (b4727b537): each Firefox module poll gets a full 15 s runner + 2 s reply budget within the readiness window (#591)
- 2026-12-08T13:12:00+02:00 `4bd0a8583` Base recipe: pin runner 26406ae3 (#591 fix4 Firefox relay budgets) (#591)
- 2026-12-08T13:12:00+02:00 `543ef12f2` Merge FU-591 fix4 (2b6c095d4): Firefox desktop-module observation bounded to the bound DLLs; relay budgets leave reply time; named timeouts; first-run prefs; infra screenshot and logs (#591)
- 2026-12-08T12:20:35+02:00 `7d29bc08a` Base recipe: pin runner cb8de08f (#591 fix3 Firefox start contract) (#591)
- 2026-12-08T12:20:35+02:00 `7b41de4c1` Merge FU-591 fix3 (3d78adbe7): Firefox start sends no env; owner FILETIME precision matches the launch receipt (#591)
- 2026-12-08T11:18:37+02:00 `f0770c696` Base recipe: pin runner b3cbf221 (#591 fix2 SHA-1 catalog tag) (#591)
- 2026-12-08T11:18:23+02:00 `d2cc15917` Merge FU-591 fix2 (335bcd852): catalog member check retries with the SHA-1 SIP tag our gencat uses (#591)
- 2026-12-08T10:13:59+02:00 `fad803c01` Base recipe: pin runner 66f690c1 (#590 host gc, #591 catalog signer) (#591)
- 2026-12-08T09:39:59+02:00 `981c33c55` Merge FU-591 (eb2913c44): Firefox catalog receipt detail; accept the pinned test signer on untrusted-root status (#591)
- 2026-12-08T08:39:33+02:00 `4998cfb6d` Base recipe: pin installed Firefox 161.0.1 firefox.exe (measured by base-20261208T063535Z-c472e922) (#580)
- 2026-12-08T08:20:30+02:00 `850914634` Base recipe: install Firefox 161.0.1 from the pinned MSI; firefox.exe digest placeholder until the first build measures it (#580)
- 2026-12-08T08:09:59+02:00 `5a04b358f` Merge fu/580-firefox-install (75f2d71eb): base recipe installs Firefox from a pinned MSI (#580)
- 2026-12-08T07:53:31+02:00 `462212e13` Merge fu/588-early-jobid (d98dd1923): rounds run prints the job id on stderr at admission (#588)
- 2026-12-08T07:36:12+02:00 `3bfbb85dd` Merge fu/583-enoent-path (30ebeadee): name the missing path in host directory errors (#583)
- 2026-12-08T06:46:05+02:00 `d344f7fd3` reason14 trace: create the run job's scratch dir before writing the ETL (#587)
- 2026-12-08T06:19:14+02:00 `5fec99775` Base recipe: pin runner ef513986 (#587 logman, #586 browser evidence) (#589)
- 2026-12-08T06:14:18+02:00 `2259f5f66` Merge fu/586-edge-crash-evidence (cb65a771d): collect Edge/Firefox GPU logs and crash dumps in browser qualification (#586)
- 2026-12-08T06:00:06+02:00 `5f80d61a2` Merge fu/587-logman-providers (76f6c5ef8): one -p per logman call for multi-provider traces (#587)
- 2026-12-08T04:54:37+02:00 `1d5cd983d` Merge fu/585-admission (b338ce023): index ledger recovery once per scheduler pass (#585)
- 2026-12-08T04:26:37+02:00 `54e225e69` api-trace manifests: legacy_exit_line = true; osvgpu-api-probe prints no EXIT line (#584)
- 2026-12-08T03:46:18+02:00 `5ca0dca88` Base recipe parent b0023: b0020 stays on the old Edi disk (#582)
- 2026-12-08T03:32:10+02:00 `ad12070df` Merge drv/D581-ce-token (fd7d9cd2f): bounded work-submit token retry; CE token traces in the restart probe (#581)
- 2026-12-08T03:27:18+02:00 `b37720a28` Base recipe: pin runner fde49782 (wave-2 runner ops) and Edge (#578)
- 2026-12-08T03:09:49+02:00 `0dd8e1e96` Retire capture-wddm-restart.ps1: replaced by the same-boot restart test (#578, #547)
- 2026-12-08T03:09:18+02:00 `95273188d` Ledger: wave2 Q3 rows (#578)
- 2026-12-08T03:09:12+02:00 `0a513f306` Merge commit '9195b3839'
- 2026-12-08T03:03:45+02:00 `8dc8eb0ff` Merge fu/579-lanes (bfa1f86ae): scheduler-lock wait in package builds, run output job id, child stop without admission (#579)
- 2026-12-08T03:02:01+02:00 `57d460c7d` Ledger: wave2 Q4 rows (#578)
- 2026-12-08T02:56:44+02:00 `adc46439b` Merge commit 'db755a0e8'
- 2026-12-08T02:49:00+02:00 `db04292d0` Ledger: wave2 Q5/Q6 rows (#578)
- 2026-12-08T02:48:45+02:00 `3071eb74f` Merge commit 'bcdfccfff'
- 2026-12-08T02:48:43+02:00 `e116a979c` Merge commit 'f12e1530f'
- 2026-12-08T02:48:12+02:00 `528f7f983` Ledger: wave2 Q2 rows (#578)
- 2026-12-08T02:48:12+02:00 `03f7e6386` Merge port2/Q2-vulkan-umd (6baa35039): Vulkan generators, NAK probe, UMD sweep, Tutorial07 build in Rust (#578)
- 2026-12-08T02:34:30+02:00 `b5b0363b5` Ledger: wave2 Q7 rows (#578)
- 2026-12-08T02:34:30+02:00 `8e553a462` Merge commit '97b4cacf3'
- 2026-12-08T02:32:52+02:00 `403cd050e` Ledger: wave2 Q1 rows (#578)
- 2026-12-08T02:32:47+02:00 `8fd8e01d7` Merge commit '107473613'
- 2026-12-08T02:03:16+02:00 `9fe601d74` Ledger: P08 port rows (#578)
- 2026-12-08T02:03:07+02:00 `4a421363e` Merge port/P08-collectors-a (f4e8133f0): retire 16 Python collectors for rounds-core judges (#578)
- 2026-12-08T01:46:58+02:00 `30e37cee0` Merge drv/D547-restart-test (dbc244bfb): same-boot restart, disable/enable and restart-adopt native tests (#547)
- 2026-12-08T01:41:57+02:00 `be894c633` rounds gen package: read driver sources at runtime (#578)
- 2026-12-08T01:38:00+02:00 `93761313a` Ledger: P02 port rows (#578)
- 2026-12-08T01:37:45+02:00 `003c82b0c` Merge branch 'port/P02-package'
- 2026-12-08T01:35:15+02:00 `72647352f` Ledger: P07/P09 port rows (#578)
- 2026-12-08T01:35:03+02:00 `b4d08f2c2` Merge branch 'port/P09-collectors-b'
- 2026-12-08T01:35:03+02:00 `542f9d88e` Merge branch 'port/P07-ctest-c'
- 2026-12-08T01:34:08+02:00 `5f6a818bd` Ledger: P06/P10 port rows (#578)
- 2026-12-08T01:33:53+02:00 `d972ff663` Merge branch 'port/P10-guest'
- 2026-12-08T01:33:47+02:00 `b13b81945` Merge branch 'port/P06-ctest-b'
- 2026-12-08T01:31:49+02:00 `3ab89ae3a` Ledger: P03/P04/P05 port rows (#578)
- 2026-12-08T01:31:29+02:00 `4ee887fa6` Merge port/P04-nvos (7cfe82063): retire catalog.py and its Python test; keep the production publisher (#578)
- 2026-12-08T01:31:20+02:00 `f8d3c556e` Merge branch 'port/P05-ctest-a'
- 2026-12-08T01:31:20+02:00 `1503cfff6` Merge branch 'port/P03-gate-build'
- 2026-12-08T01:29:02+02:00 `69af9e768` Merge port/P01-lifecycle (f9414e63c): retire legacy lifecycle scripts; ledger rows updated (#578)
- 2026-12-08T01:09:22+02:00 `bdba59b76` Merge docs/PT-44-agents (b5fb8108e): AGENTS.md for the rounds process; drop plan8/PLAN6
- 2026-12-08T00:40:43+02:00 `5b83cdb6c` rounds: compare DWM and flip driver versions against the DriverVer version token
- 2026-12-07T23:54:11+02:00 `1d580ae3c` rounds: pin the b0020 runner base recipe to installed tool be9de168
- 2026-12-07T23:50:24+02:00 `ca4400ea2` Merge pt/FU-575-fix2 (4abe5178d)
- 2026-12-07T22:58:51+02:00 `bf1309c15` rounds: pin the b0020 runner base recipe to installed tool 9ee7de55
- 2026-12-07T22:54:14+02:00 `753eac9b6` Merge pt/FU-575-dwm-session (3f6b5a8aa)
- 2026-12-07T22:54:14+02:00 `d9a183ca2` Merge pt/FU-574-retention-parent (e8d387cdc)
- 2026-12-07T21:52:42+02:00 `03b020e71` rounds: pin the b0009 runner base recipe to installed tool b410052a
- 2026-12-07T21:44:49+02:00 `3c41f5790` Merge pt/FU-570-logon-wait (79c2792da6d0d09eb4f99b4a9d4e7065b0afe1ab)
- 2026-12-07T21:10:44+02:00 `a22d93e3d` rounds: release a shut-off child before redefining its slot
- 2026-12-07T20:40:48+02:00 `2605c5de4` rounds: slot define keeps the CPU topology in step with vcpus
- 2026-12-07T20:18:36+02:00 `f19a4271f` rounds: apply configured slot vCPU counts on define
- 2026-12-07T19:54:35+02:00 `6149df585` rounds: give the suite-admission shutdown test its own fixture directory
- 2026-12-07T19:54:35+02:00 `b1c619992` rounds: retention records a published base whose directory is gone
- 2026-12-07T19:14:15+02:00 `5c468621a` Drop the Windows Feeds policy from the notification recipe
- 2026-12-07T18:50:03+02:00 `3ef86d5ea` Drop the Dsh widgets policy from the notification recipe
- 2026-12-07T18:28:43+02:00 `014acf7c0` rounds: pin the b0009 runner base recipe to installed tool 87fc35d7
- 2026-12-07T17:42:41+02:00 `f829be8d9` Merge pt/display-changes-internal (43be2b47096b1045569ae3a9912f8a8964fab76b)
- 2026-12-07T17:42:41+02:00 `de0fc2917` Merge pt/FU-568-ref-files (67f55819835d73c936d9df4fa7f950490ea5faf7)
- 2026-12-07T17:42:41+02:00 `c24175ee1` Merge pt/FU-567-d3d9-surface (0aefde2c53ecf106904d70312368b23f142e7e30)
- 2026-12-07T17:42:41+02:00 `f600ab32a` Merge pt/FU-565-support-files (d850d42d4eac5a3ad67ad92208467fc34b337cac)
- 2026-12-07T17:42:41+02:00 `81e97525c` Merge pt/FU-566-cold-restart-fix1 (fdadfa91a8ea0538baf4a01e574fd6b14ec1f16d)
- 2026-12-07T17:42:41+02:00 `ed3b8ccea` Merge pt/FU-564-notifications (8b1c29e80056f1ee48451b90d4f65d3996af18b0)
- 2026-12-07T14:55:44+02:00 `5d0cce2ea` Merge pt/FU-562-display-fix1 (800077af1a804b7cb59bd306d58377f37b9567c2)
- 2026-12-07T14:55:44+02:00 `fb344e794` Merge pt/FU-561-dwm-soak-fix1 (857a4d6a334a18d115b4d4f057803afa7a670ccd)
- 2026-12-07T14:55:44+02:00 `4c9947ab3` Merge pt/FU-563-exchange (fe70301f7b639749a6d861144e2d5992e14488ff)
- 2026-12-07T13:28:35+02:00 `b762366e9` Merge pt/FU-560-fingerprint (a2b9f7e7d2184efcdb2f3a13bc2ff4dcb7aa9ee3)
- 2026-12-07T12:33:17+02:00 `a2e60f9c8` Fix snapshot restore and run readiness after native replay
- 2026-12-07T11:02:32+02:00 `9a8cfab9e` Merge pt/FU-557-paint-retained-fix1 (8c8d082d00ddcb2468439c4c1cd0380a3ead002c)
- 2026-12-07T11:02:30+02:00 `7dd9cb2b6` Merge pt/FU-558-start-admission-fix1 (8c9307d85b2daa93936e5296d634a3f8725682f2)
- 2026-12-07T11:02:29+02:00 `5033c14f3` Merge pt/FU-556-desktop-wait-fix1 (d6be3404d7b5c2e87f269e12401d45e5d07004b9)
- 2026-12-07T08:34:52+02:00 `7f9e24040` Merge pt/FU-552-media-fix1 (0030f273dde9d8314739f11ad4d3648dbd960978)
- 2026-12-07T08:34:26+02:00 `a52869ac5` Merge pt/FU-553-staging (7f4f739671d160200ee0183480320e566d6c31ac)
- 2026-12-07T08:33:14+02:00 `ff5903185` Merge commit '749855ea9' into batch/28
- 2026-12-07T08:17:22+02:00 `f76e01744` Merge FU-554: run manifests for D3D9 surface ops, D3D12 device, WARP control and #369 fullscreen
- 2026-12-07T07:14:25+02:00 `e8b2122e4` Report vGPU ringlog enumeration and escape failures
- 2026-12-07T06:36:12+02:00 `036f2c282` Configure the rounds thread board
- 2026-12-07T06:27:32+02:00 `c1e323a4a` Merge FU-550: runner relay client for native PnP export qualification
- 2026-12-07T06:08:46+02:00 `08064b8be` Merge FU-549: run wineserver with a private /run/user (Wine 11)
- 2026-12-07T05:13:14+02:00 `461c1534a` Record the latest Edi capacity refusal in admission waits
- 2026-12-07T04:13:01+02:00 `6bd194627` Verify runner-check installed files against all package roles
- 2026-12-07T03:11:00+02:00 `6967ff67c` Merge branch 'pt/FU-545-resetbase' into batch/26
- 2026-12-07T02:47:31+02:00 `c3b534c92` Replay full native driver inventory for the bound package
- 2026-12-07T01:19:06+02:00 `5c9083118` rounds: pin the b0009 runner base recipe to installed tool 7a180e9f
- 2026-12-07T01:19:00+02:00 `c751cfe42` Merge branch 'pt/FU-544-consolewait' into batch/25
- 2026-12-07T00:34:47+02:00 `b9ca99c70` Merge branch 'pt/FU-543-runnersession' into batch/24
- 2026-12-06T23:48:48+02:00 `c39874627` Fix native runner-check install, boot retry and error results
- 2026-12-06T22:17:23+02:00 `7d9083362` Merge branch 'pt/FU-541-fingerprintdev' into batch/23e
- 2026-12-06T22:09:36+02:00 `6385a02e6` Merge branch 'pt/FU-539-flakes' into batch/23d
- 2026-12-06T22:09:36+02:00 `bcdd74fb3` Merge branch 'pt/B23-474-mcpadapter-r3' into batch/23d
- 2026-12-06T21:34:34+02:00 `ed8f0ebe7` Merge branch 'pt/B23-468-refrun' into batch/23c
- 2026-12-06T21:34:34+02:00 `c9878f57a` Merge branch 'pt/B23-536-hostadopt' into batch/23c
- 2026-12-06T21:12:15+02:00 `ab89e4dbc` Confirm host health when the journal feed is quiet
- 2026-12-06T20:22:21+02:00 `88f571524` Overwrite read-only BalloonService executable during base build
- 2026-12-06T19:33:12+02:00 `74e2359d3` Merge branch 'pt/B23-466-srgbborder' into batch/23b
- 2026-12-06T19:33:02+02:00 `51bcc82a8` Merge branch 'pt/B23-535-mgrcheck' into batch/23b
- 2026-12-06T19:33:02+02:00 `782c3bd14` Merge branch 'pt/FU-538-ballooncopy' into batch/23b
- 2026-12-06T18:45:25+02:00 `5d6505a6a` Merge branch 'pt/B23-466-copycompat' into batch/23
- 2026-12-06T18:45:25+02:00 `6a7558ce4` Merge branch 'pt/B23-466-largefb' into batch/23
- 2026-12-06T18:45:25+02:00 `7fc58402a` Merge branch 'pt/B23-466-linearformats' into batch/23
- 2026-12-06T18:45:25+02:00 `b90bdabcf` Merge branch 'pt/B23-466-hostimagecopy' into batch/23
- 2026-12-06T18:45:25+02:00 `c81974c29` Merge branch 'pt/B23-468-cachekey' into batch/23
- 2026-12-06T18:45:24+02:00 `07ff7655d` Merge branch 'pt/B23-468-identity' into batch/23
- 2026-12-06T17:38:53+02:00 `6de68eb17` rounds: test the installed runner pin in the b0009 recipe
- 2026-12-06T17:31:37+02:00 `b45f0f89f` rounds: allow balloon pnputil exit 259 to reach the base gate
- 2026-12-06T17:16:21+02:00 `bb29b078c` rounds: pin the b0009 runner base recipe to installed tool 1fff2ae8
- 2026-12-06T16:55:35+02:00 `d094971fa` rounds: match libvirt inactive runner channel readback
- 2026-12-06T16:30:53+02:00 `eabadd21a` rounds: define slots in the approved admission partition
- 2026-12-06T16:06:14+02:00 `325381277` rounds: filter journal tail and Xid follower consistently
- 2026-12-05T18:24:32+02:00 `41c43df6a` Merge branch 'pt/FU-529-dwmshell' into batch/22
- 2026-12-05T18:24:29+02:00 `a3f3e7a7a` Merge branch 'pt/FU-531-retentiontests' into batch/22
- 2026-12-05T18:24:07+02:00 `e3363e6ba` Merge branch 'pt/FU-530-socktimeout' into batch/22
- 2026-12-05T15:58:57+02:00 `e798597e7` Merge branch 'pt/FU-521-display' into batch/21
- 2026-12-05T15:57:21+02:00 `855fb8c50` Merge branch 'pt/FU-524-slotdef' into batch/21
- 2026-12-05T15:56:28+02:00 `ee6eb7f1c` Merge branch 'pt/FU-526-retention' into batch/21
- 2026-12-05T15:19:26+02:00 `6fdbb37c3` Merge branch 'pt/FU-527-compact' into batch/20
- 2026-12-05T15:18:55+02:00 `edb3642db` Merge branch 'pt/FU-525-failstart' into batch/20
- 2026-12-05T14:38:35+02:00 `cc0a40494` Merge branch 'pt/FU-520-firefox' into batch/19
- 2026-12-05T14:37:18+02:00 `d03b884e1` Merge branch 'pt/FU-522-dragflip' into batch/19
- 2026-12-05T14:37:02+02:00 `b04a15bd2` Merge branch 'pt/FU-523-dwmpaint' into batch/19
- 2026-12-05T14:36:30+02:00 `e220178ea` Merge branch 'pt/FU-528-ledger' into batch/19
- 2026-12-05T11:28:47+02:00 `b1437833b` Merge branch 'pt/FU-519-ssh81' into batch/18
- 2026-12-05T11:28:15+02:00 `a20157881` Merge branch 'pt/FU-518-transport' into batch/18
- 2026-12-05T10:05:26+02:00 `0202d0e07` Merge branch 'pt/PT-32-503-roles' into batch/17
- 2026-12-05T09:17:28+02:00 `ae2b35997` Merge branch 'pt/FU-cfg-edi' into batch/16
- 2026-12-05T08:43:50+02:00 `de75547d3` Merge branch 'pt/FU-517-edge-wiring' into batch/16
- 2026-12-05T08:41:31+02:00 `c4249a808` Merge branch 'pt/FU-515-dwm-provider' into batch/16
- 2026-12-05T08:24:05+02:00 `46dbbb6eb` Isolate host wire fixtures from gate PATH and socket length
- 2026-12-05T07:39:12+02:00 `e7068bb00` Merge branch 'pt/ARCH-4-ff-plan' into batch/15
- 2026-12-05T07:39:04+02:00 `3f321fe46` Merge branch 'pt/FU-516-rebase' into batch/15
- 2026-12-05T07:38:37+02:00 `71aac128e` Merge branch 'pt/PT-30-506-rebase' into batch/15
- 2026-12-05T06:17:29+02:00 `781185e31` Merge branch 'pt/ARCH-9-paint' into batch/14
- 2026-12-05T06:12:18+02:00 `68e3097c7` Merge branch 'pt/ARCH-3-strict-ff' into batch/14
- 2026-12-05T06:09:27+02:00 `d933f1e53` Merge branch 'pt/ARCH-8-dwm' into batch/14
- 2026-12-05T06:08:55+02:00 `dafd2016e` Merge branch 'pt/ARCH-1-manifest' into batch/14
- 2026-12-05T06:08:46+02:00 `bcff6a8be` Merge branch 'pt/ARCH-5-edge' into batch/14
- 2026-12-05T06:08:38+02:00 `686296d4c` Merge branch 'pt/ARCH-6-desktop-updates' into batch/14
- 2026-12-05T06:08:33+02:00 `acbc840f6` Merge branch 'pt/ARCH-10-mesa' into batch/14
- 2026-12-05T06:08:24+02:00 `50cfd7827` Merge branch 'pt/ARCH-7-drag-flip' into batch/14
- 2026-12-05T06:08:23+02:00 `a29973a48` Merge branch 'pt/ARCH-11-sweep' into batch/14
- 2026-12-05T06:08:06+02:00 `9bcd5fdad` Merge branch 'pt/FU-514' into batch/14
- 2026-12-05T06:05:46+02:00 `9bb17accf` Merge branch 'pt/FU-PT27-xid' into batch/14
- 2026-12-05T05:10:32+02:00 `2803b8609` Merge branch 'pt/PT-18-503-fix1' into batch/13b
- 2026-12-05T05:10:21+02:00 `99fd426c0` Merge branch 'pt/SELF-513' into batch/13b
- 2026-12-05T03:46:32+02:00 `3856cfcaa` Specify case-four paint retry response and hook outcome
- 2026-12-05T03:41:22+02:00 `706cf3c76` Close strict browser and native recovery design gaps
- 2026-12-05T03:35:14+02:00 `847ff34ac` Resolve qualification and toolchain design review findings
- 2026-12-05T03:26:11+02:00 `afe718d16` Specify browser and desktop qualification and Mesa preparation
- 2026-12-05T02:54:16+02:00 `def8ecdbd` Mark five reviewed PT-39 test ports in the migration ledger
- 2026-12-05T02:09:39+02:00 `36097f285` Merge branch 'pt/FU-TESTS-p17' into batch/12
- 2026-12-05T02:07:45+02:00 `d4159486f` Merge branch 'pt/FU-TESTS-b10' into batch/12
- 2026-12-05T01:23:42+02:00 `bfbfcae4d` Merge branch 'pt/PT-39-17-fix1' into batch/11
- 2026-12-05T01:22:29+02:00 `8509b673d` Merge branch 'pt/FU-PT41-GC-508-fix2' into batch/11
- 2026-12-05T00:49:14+02:00 `a6d18fd17` Merge branch 'pt/PT-39-18' into batch/10
- 2026-12-05T00:49:14+02:00 `0edfbc640` Merge branch 'pt/PT-39-16' into batch/10
- 2026-12-05T00:49:13+02:00 `db430019a` Merge branch 'pt/PT-39-15' into batch/10
- 2026-12-05T00:49:13+02:00 `d8df7d8d5` Merge branch 'pt/FU-PT30-RECONNECT-509' into batch/10
- 2026-12-05T00:47:24+02:00 `d2371283f` Merge branch 'pt/FU-PT27-510' into batch/10
- 2026-12-05T00:47:21+02:00 `797f9c386` Merge branch 'pt/FU-SCHED-507-fix1' into batch/10
- 2026-12-05T00:42:59+02:00 `9142abf88` Merge branch 'pt/FU-PT17-PROOF-512' into batch/10
- 2026-12-05T00:42:58+02:00 `8ace6998e` Merge branch 'pt/FU-PT22-511' into batch/10
- 2026-12-05T00:42:53+02:00 `f9e54822d` Merge branch 'pt/PT-13-496-fu' into batch/10
- 2026-12-04T23:52:29+02:00 `cd8a475e1` Merge branch 'pt/PT-39-ledger' into batch/9
- 2026-12-04T23:52:28+02:00 `abbbb7897` Merge branch 'pt/PT-39-14' into batch/9
- 2026-12-04T23:51:56+02:00 `02fd506cf` Merge branch 'pt/PT-39-13' into batch/9
- 2026-12-04T23:51:56+02:00 `95ddb2830` Merge branch 'pt/PT-39-12' into batch/9
- 2026-12-04T23:45:29+02:00 `743b038d1` Merge branch 'pt/PT-11-495' into batch/9
- 2026-12-04T23:41:36+02:00 `9ff133c4f` Merge branch 'pt/PT-33-494' into batch/9
- 2026-12-04T23:41:33+02:00 `2dda140d0` Merge branch 'pt/PT-12-490' into batch/9
- 2026-12-04T23:04:30+02:00 `4265cc4f6` Format run.rs re-exports after the PT-30 merge
- 2026-12-04T22:58:52+02:00 `30fe5dc0c` Merge branch 'pt/PT-09-491' into batch/8
- 2026-12-04T22:58:02+02:00 `007e92906` Merge branch 'pt/PT-22-489' into batch/8
- 2026-12-04T22:58:01+02:00 `d91cd36ac` Merge branch 'pt/PT-35-488' into batch/8
- 2026-12-04T22:58:01+02:00 `303970e76` Merge branch 'pt/PT-40-492' into batch/8
- 2026-12-04T22:58:00+02:00 `fa4de329e` Merge branch 'pt/PT-42-1-fix2' into batch/8
- 2026-12-04T22:58:00+02:00 `047da717e` Merge branch 'pt/PT-30-1-fix3' into batch/8
- 2026-12-04T22:56:08+02:00 `eee673d16` Merge branch 'pt/PT-27-1-fix3' into batch/8
- 2026-12-04T22:55:50+02:00 `20dff5fba` Merge branch 'pt/PT-28-1-fix2' into batch/8
- 2026-12-04T22:55:12+02:00 `813e820c0` Merge branch 'pt/PT-25-1-fix2' into batch/8
- 2026-12-04T22:55:11+02:00 `d9bfe9167` Merge branch 'pt/PT-41-1-fix2' into batch/8
- 2026-12-04T22:55:10+02:00 `a9322665b` Merge branch 'pt/PT-08-sched-fix1' into batch/8
- 2026-12-04T21:40:18+02:00 `647036b6e` Merge branch 'pt/PT-36-1-fix1' into batch/7
- 2026-12-04T21:40:18+02:00 `2d691306e` Merge branch 'pt/PT-21-502-fix1' into batch/7
- 2026-12-04T21:40:17+02:00 `c18c8651a` Merge branch 'pt/PT-21-502' into batch/7
- 2026-12-04T21:40:17+02:00 `1cf187b17` Merge branch 'pt/PT-17-504' into batch/7
- 2026-12-04T21:40:16+02:00 `e08d363ba` Merge branch 'pt/PT-35-501' into batch/7
- 2026-12-04T21:40:15+02:00 `ed446ff3e` Merge branch 'pt/DEFLAKE-3' into batch/7
- 2026-12-04T21:39:40+02:00 `f3ffe39c7` Merge branch 'pt/DEFLAKE-2' into batch/7
- 2026-12-04T21:39:39+02:00 `33e321de6` Merge branch 'pt/DEFLAKE-1-fix1' into batch/7
- 2026-12-04T21:39:33+02:00 `bd4e842ad` Merge branch 'pt/PT-29-sockpath' into batch/7
- 2026-12-04T21:39:32+02:00 `1b130c2d7` Merge branch 'pt/PT-29-2-fix4' into batch/7
- 2026-12-04T21:39:32+02:00 `b89f09fda` Merge branch 'batch/6-incl-PT-29-2-fix3' into batch/7
- 2026-12-04T20:13:23+02:00 `2040596c6` Merge branch 'pt/PT-35-9-fix1' into batch/6
- 2026-12-04T20:13:22+02:00 `a76e8daea` Merge branch 'pt/PT-35-8-fix1' into batch/6
- 2026-12-04T20:13:12+02:00 `52b4bf22e` Merge branch 'pt/PT-39-11-fix1' into batch/6
- 2026-12-04T20:13:11+02:00 `4f39396fa` Merge branch 'pt/PT-39-10-fix1' into batch/6
- 2026-12-04T20:13:11+02:00 `52879260d` Merge branch 'pt/PT-17-1-fix2' into batch/6
- 2026-12-04T20:13:10+02:00 `069c9f1be` Merge branch 'pt/PT-21-3-fix2' into batch/6
- 2026-12-04T19:06:36+02:00 `fc52b512e` Fix read-only host GC planning and runner output
- 2026-12-04T18:24:28+02:00 `bf4869ba2` Merge branch 'pt/PT-39-9' into batch/5
- 2026-12-04T18:24:23+02:00 `1d9049b18` Merge branch 'pt/PT-33-6-fix1' into batch/5
- 2026-12-04T18:19:07+02:00 `1739d54de` Merge branch 'pt/PT-33-close-fix1' into batch/5
- 2026-12-04T18:18:57+02:00 `f01ae5505` Merge branch 'pt/PT-35-6' into batch/5
- 2026-12-04T18:18:34+02:00 `1008fe254` Merge branch 'pt/PT-35-7' into batch/5
- 2026-12-04T18:18:33+02:00 `5f253ee18` Merge branch 'pt/PT-35-close' into batch/5
- 2026-12-04T18:18:33+02:00 `aae77c0f3` Merge branch 'pt/PT-34-close' into batch/5
- 2026-12-04T18:18:29+02:00 `288777aa7` Merge branch 'pt/PT-40-close' into batch/5
- 2026-12-04T17:31:44+02:00 `6fae0ba58` Remove sampler LOD make prerequisite from source-only inventory
- 2026-12-04T16:58:41+02:00 `0057dd429` Merge branch 'pt/PT-21-2' into batch/4
- 2026-12-04T16:53:53+02:00 `dff5795c6` Merge branch 'pt/GATE-1' into batch/4
- 2026-12-04T16:42:38+02:00 `dbf5b83a5` Merge branch 'pt/PT-18-9' into batch/4
- 2026-12-04T16:35:30+02:00 `2297304ad` Merge branch 'pt/PT-19-8' into batch/4
- 2026-12-04T16:35:07+02:00 `62a0f1ac9` Merge branch 'pt/PT-39-7' into batch/4
- 2026-12-04T16:27:35+02:00 `ff24ef311` Merge branch 'pt/PT-39-6' into batch/4
- 2026-12-04T16:27:28+02:00 `bbeea5de1` Merge branch 'pt/PT-39-8' into batch/4
- 2026-12-04T16:27:14+02:00 `c5f8dd186` Merge branch 'pt/PT-39-close' into batch/4
- 2026-12-04T16:27:10+02:00 `719edfadb` Merge branch 'pt/PT-14-1' into batch/4
- 2026-12-04T16:26:31+02:00 `75b19b537` Merge branch 'pt/PT-10-4' into batch/4
- 2026-12-04T16:26:19+02:00 `fe21d63bf` Merge branch 'pt/PT-16-3' into batch/4
- 2026-12-04T16:09:03+02:00 `ab75706d1` Fix batch 3 review finding: validate default-unchanged declaration
- 2026-12-04T15:24:35+02:00 `4185a5dc3` Merge branch 'pt/PT-10-3' into batch/3
- 2026-12-04T15:19:59+02:00 `dbd879414` Merge branch 'pt/PT-16-2' into batch/3
- 2026-12-04T15:19:09+02:00 `e1d055bfe` Merge branch 'pt/PT-13-2' into batch/3
- 2026-12-04T15:18:37+02:00 `9589a0bf1` Merge branch 'pt/PT-11-2' into batch/3
- 2026-12-04T14:52:06+02:00 `747e9a92e` Merge branch 'pt/PT-40-6' into batch/2
- 2026-12-04T14:52:06+02:00 `0c09d3239` Merge branch 'pt/PT-35-5' into batch/2
- 2026-12-04T14:52:05+02:00 `ab086e7ab` Merge branch 'pt/PT-29-8' into batch/2
- 2026-12-04T14:52:04+02:00 `cc4cbff5f` Merge branch 'pt/PT-09-10' into batch/2
- 2026-12-04T14:52:00+02:00 `4c42ed40e` Merge branch 'pt/PT-12-9' into batch/2
- 2026-12-04T14:51:44+02:00 `1d07e512d` Merge branch 'pt/PT-33-5' into batch/2
- 2026-12-04T14:51:43+02:00 `890cef532` Merge branch 'pt/PT-22-7' into batch/2
- 2026-12-04T13:24:38+02:00 `8dcb2a0ea` batch/1 fix pass: build admission-wait step is "admission" (16.11 D2), load_plan_inputs doc comment restored
- 2026-12-04T13:21:52+02:00 `0266ff25e` PT-40-5: `rounds nvos catalog generate [--check]` ports the NVOS catalogue onto the verified registry and SDK snapshot, carrying checked-in rows for accepted evidence keys missing from the generated catalogue, with recorded legacy parity tests
- 2026-12-04T13:21:21+02:00 `746e7d1e2` PT-35-4: collectors strip exactly one leading UTF-8 BOM (Python utf-8-sig) at the browser_etw and browser_module_identity sites, with recorded repeated-BOM cases
- 2026-12-04T13:21:16+02:00 `67ac9df63` PT-09-9: build and compare review fixes — side B records its build-verify reservation under the scheduler lock, one admission-wait summary per wait, both cache-hit paths record the artifact key, tree-relative read summaries and the resolver fallback tested
- 2026-12-04T13:17:17+02:00 `5f7bfd41e` PT-12-8: gate review fixes — production probe and Wine stop tested, suite loop keeps stopped rows on disk refusal, shared AdmissionWait summary with per-suite admission and disk waits at gate admission, byte-flip cache check, injected CPU sample
- 2026-12-04T13:14:00+02:00 `938cb4c89` PT-22-6: queue and scheduler review fixes — dead job's lease kept until its result exists, quarantine and Xid kept on release, admission::Recent on serve and in-process paths, unsupported jobs skipped without blocking, finished-job cancel refused
- 2026-12-04T12:00:03+02:00 `b1f3cb3bd` PT-34-8: reader tests for required nullable keys (binding, caller.card, inputs.commit) across show/verify/diff/post, lower-cased hex --candidate, git's error text kept when main or a queue ref cannot be resolved, ancestry fixture works under the gate's restricted PATH
- 2026-12-04T11:43:58+02:00 `7cd66d9c1` PT-34-7: result diff per 16.6 r10 — stored bindings compared first, equal gives null with no warning, otherwise both sides annotated with one warning per null side; show prints no ancestry warning for results without ancestry; 7.3 post comment test matches line starts; null-log pass/fail suites refused and tree-removed accepted, with tests
- 2026-12-04T11:41:22+02:00 `c3a2dc1a9` PT-29-6: runs that fail before binding are published — backend error, cancel before start and recovery after a pre-binding kill write a typed infra (or quarantined) run block with binding null and no tests; completion_status allows null binding only for infra/quarantined with every test not-run
- 2026-12-04T11:32:07+02:00 `d56c0cb7c` PT-15-11: job runtime on PT-22 — end step 1 under scheduler consumes the cancel marker and rewrites done:<status>, end step 5 writes slot records, closes slot locks and removes the job dir in one scheduler hold, finish errors write the slot state under one hold and keep quarantine, admission::Recent is the single recent-admissions reader/writer, queue-created jobs omit artifact_keys, compare jobs check base_tree
- 2026-12-04T11:07:15+02:00 `64c45cc2b` PT-01: DESIGN v7.4 r11 — after a failed slot-record write recovery releases the slot to the D9 state for the job's status (quarantined stays quarantined), D9 still-leased definition, D8 names both release paths, test 2 pauses at scratch-removed, PT-34 per-test check matches the line start
- 2026-12-04T11:06:28+02:00 `7f5ad0024` PT-34-6: result reader per v7.4 r7–r9 — nullable build artifact, r8 verdict-status and null-binding checks, string infra event details, post reports the real read error, --candidate names a commit, per-command usage lines, ETXTBSY flakes fixed
- 2026-12-04T10:58:13+02:00 `6b379f792` PT-01: DESIGN v7.4 r10 — job end step 5 in one scheduler hold (slot records, slot locks closed, job dir removed, then release; end-5-locked hook), finish error with leased slots written under one scheduler hold, slot-record write failure left leased for the recovery sweep, kept-run base_tree protected in the gc plan, queue-created jobs omit artifact_keys, removals-and-mounts fail closed, commit-based ancestry with the rounds merge consequence, diff --candidate order, merge order PT-15-11 → PT-22-5 → PT-33-5
- 2026-12-04T10:30:28+02:00 `4293b9f54` PT-01: DESIGN v7.4 r9 — r8 review nits (post accepts infra/quarantined with all tests not-run and null binding, ownership note narrowed to check 1, build-block {} only for infra), candidate validation I/O errors on existing inputs are infra, --candidate on result show/diff names a commit (40-hex, main or queue ref; other forms usage 64; null plus warning for non-commit IDs and results without inputs.commit)
- 2026-12-04T10:22:56+02:00 `915982d1d` PT-29-5: regression tests for the 6.1 r8 status rule — quarantined with bad binding accepted, invalid refusals, quarantined encode failure quarantines the slot, pass with a failed test refused
- 2026-12-04T10:15:31+02:00 `9f2104ab9` PT-29-4: completion status per 6.1 r8 — infra/quarantined carry any test statuses, slot released to needs-reset (or quarantine) when the result cannot be encoded, finish errors no longer leave a stuck lease; rebased on PT-22
- 2026-12-04T09:53:40+02:00 `35e93c9f2` PT-01: DESIGN v7.4 r8 — 6.1 verdict-status rule (pass/fail/invalid equal the verdict; infra/quarantined may carry any test statuses; null binding only for infra/quarantined with all tests not-run), artifact nullable in the schema block, reader-before-writer merge rule covers nullability, candidate validation defined, base_tree kept by 4.14
- 2026-12-04T09:46:48+02:00 `ab4cf6552` PT-01: DESIGN v7.4 r7 — nullable build.artifact for builds that published nothing, build logs kind log, steps.jsonl note lines (scheduler retry, admission) skipped by readers, compare jobs check base_tree, gc keeps base_tree refs
- 2026-12-04T09:29:12+02:00 `fb54c5065` PT-22: rounds serve and queue — r11 socket envelope sharing the CLI error document, 16-connection cap with 10 s deadline, durable waits, priority FIFO, cancel, kill recovery; corrupt queue files skipped, stale staging dir reused
- 2026-12-04T08:37:22+02:00 `a9a8197ca` PT-01: DESIGN v7.4 — lenient readers within a major (baseline v7.4 r6), leases with/without reset, base build queues for all four slots, per-class head-of-line, status decision and cancel check under scheduler with unlimited end-step wait, post lock, not-run suites, toolchain-unverified infra after job start, timeouts as §8.4 constants; Q1 pending owner
- 2026-12-04T08:36:25+02:00 `096903ffe` PT-38-13: StopDevice keeps backing when the host FREE gets no reply and RemoveDevice abandons it without a retry; usage errors leave no scratch directory
- 2026-12-04T08:27:46+02:00 `0412b06ee` PT-34: rounds result show/verify/diff/post with r11 result schema, contract field order, retryable board post record, cleared t3-kb child environment and thread-board-only config
- 2026-12-04T08:24:10+02:00 `05f43ef7e` PT-38-12: StopDevice releases backing after host-confirmed FREE and keeps it when the host refuses, fake FREE reply checks the MDL is live, test scratch removed only after a pass and kept with its path printed on failure
- 2026-12-04T08:14:26+02:00 `aab927e5c` PT-07-11: tests for forced cleanup through the public run path and for the import worker keeping its live handle after a failed stop
- 2026-12-04T08:02:44+02:00 `1d376823e` PT-07-10: forced cleanup after a failed stop kills the process group with SIGKILL and waits at most 2 s for the leader, keeping the original error kind
- 2026-12-04T08:00:03+02:00 `447fbe562` PT-31-6: ring log io refusal, digest-mismatch protocol and missing events decode cases
- 2026-12-04T07:54:10+02:00 `7e65b984b` PT-38-10: ctest runner self-test passes at long build paths, StopDevice keeps backing when host free unconfirmed (lifecycle case 8), c_only map entries, README count
- 2026-12-04T07:45:56+02:00 `83b1ad842` PT-31-5: ring log collection per DESIGN v7.3 §9.4.4 — full 64-record ring accepted, oversize/decode/write/provider failures reported as informational ringlog-failed events
- 2026-12-04T07:22:46+02:00 `494437ee0` PT-18-7: exchange timeout test uses /usr/bin/sleep so it runs under the gate's pinned PATH
- 2026-12-04T07:17:04+02:00 `988afbd4d` PT-38-9: ctest runner unbuffered stdout so LeakSanitizer sees page-sized leaks in later cases, later-case leak self-test, ctest.c includes ctest.h, shared ctest_root_dir
- 2026-12-04T07:15:08+02:00 `fefa2cb7b` PT-08-5: replay identity assertions (epoch, iso_label, programs), key detail prefix assertion, repro_codeview_replay skips with a reason when ROUNDS_REPLAY_TOOLCHAIN is unset
- 2026-12-04T06:58:30+02:00 `ad9b7b2e2` PT-35-2: collector replay modules (wddm_debug_snapshot, bc_decode, present_operands, browser_module_identity, browser_etw) in rounds-core with every old case replayed from recorded old-script fixtures
- 2026-12-04T06:55:20+02:00 `c70dd3278` PT-15-8: job runtime — zombie-leader group check, CLI step gate (exit 4 on 0, stdin /dev/null), job HOME/prefix/TMP from the job, Job::stop_wine, result show reports unfinished jobs pending, real-Wine tests skip without wineserver; reviewer's HOME-inside-scratch test (merge addition)
- 2026-12-04T06:52:08+02:00 `76521d6cd` PT-06-5: versions tests — conflict names key and both pairs, out-of-range clock exits 4, append I/O error exits 70
- 2026-12-04T06:46:36+02:00 `5a33bcae2` PT-38-8: C tests link LeakSanitizer in PIE mode with a link guard, failure reasons kept in multi-file suites, case map from Python suites to C cases; ringlog test links ctest.o (merge fix)
- 2026-12-04T06:38:29+02:00 `152b700a7` PT-06-4: versions registry — corruption exit 4, key conflict exit 70 naming key and both tree/profile pairs, clock/date/serialization failures exit 4
- 2026-12-04T06:34:38+02:00 `c2232b307` PT-31-4: ring log tests — restart and physical-submit discriminators, deterministic concurrent export, count/sequence fixtures, oversize replay
- 2026-12-04T06:32:03+02:00 `0ab408c2e` PT-23-7: exit_line_ok verdict grid completed (legacy timeout and killed wrong-line assertions)
- 2026-12-04T06:15:59+02:00 `0a3a4b1dd` PT-23-6: exit_line_ok timeout and legacy-field assertions, unused workspace dependencies denied by cargo lint (#465)
- 2026-12-04T06:15:59+02:00 `ff4f5bd37` PT-07-8: exact toolchain verify refusal test for modified bin/ links, EOF-monitor comment corrected (#449)
- 2026-12-04T06:15:59+02:00 `d785e60e9` PT-24-4..11: native test programs ported to the shared harness, batches 4–9 (Direct3D, D3D9, Vulkan, resource and upload probes) with recorded-verdict manifests, batch fixes 10–11 (#466)
- 2026-12-04T06:12:34+02:00 `a7186211b` PT-01: DESIGN v7.3 (revision 11), owner-accepted 2026-12-04 — catalogue inputs, gate rules, build directories and side clearing, one Wine prefix per job with a stop after each build, repro build order, gc boundary and lock windows (#443)
- 2026-12-04T02:38:21+02:00 `2d2e96554` PT-18-6: reaper signals carriers that appear after 2 s, push validated before the reaper starts, stale payload temporaries removed under the lock, scan failure to the kill deadline appends the cancellation line (#460)
- 2026-12-04T02:34:39+02:00 `01755dbe2` PT-08-4: reproducible builds and masked-CodeView compare (rounds build --verify-repro), cross-side key, recipe and identity checks, repro.reason values, one-sided catalogue test (#450)
- 2026-12-04T02:14:05+02:00 `c1948b701` PT-31-3b: ring log provider osvgpu-ringlog.exe and runner op, evidence/guest/ringlog.bin, bounded read and event-count checks (#473)
- 2026-12-04T02:14:05+02:00 `4d9d49632` PT-31-3a: kernel ring log in osvgpu-wddm.sys (nonpaged ring, engine-reset and post-display-stop records, consistent export under the lock), fake-kernel C tests (#473)
- 2026-12-04T02:12:00+02:00 `6db570ced` PT-39-4: c_run_umd_sweep builds with GCC (bounded failure message), legacy-recorded lone-CR and decimal-length generator fixtures, RECORDING.txt form, panic-safe test cleanup (#481)
- 2026-12-04T01:54:19+02:00 `5ce130beb` PT-07-7: pin x86_64-w64-mingw32-dlltool, spirv-val and timeout in the driver toolchain, refusal tests per program (#449)
- 2026-12-04T01:50:39+02:00 `f74631c9d` PT-23-5: verdict reference must print every judged line (Infra otherwise), exit_line_ok decided by the EXIT line alone, unused regex-syntax workspace dependency removed (#465)
- 2026-12-04T01:45:37+02:00 `a0840be75` PT-18-5: host recorder and reaper fixes — reaper scans the full 10 s, push bytes and stored payload digests validated before the reaper or real command starts, review F1–F7 tests (#460)
- 2026-12-04T01:30:24+02:00 `2463183bd` PT-39-3: Rust `gen` ports of the Vulkan catalogue sweep and GL fragment generators beside the Python ones (byte-identical outputs), roxmltree =0.20.0 shared with rounds-runner (#481)
- 2026-12-04T01:13:48+02:00 `4385e9f46` PT-19: Windows guest runner `rounds-runner` (schtasks XML route, service pipe and worker with service-death kill, case-insensitive environment block, tasklist CSV checks), vendored roxmltree 0.20.0 (#461)
- 2026-12-04T01:05:33+02:00 `37bb7053c` PT-06: version registry reader validates key, tree, profile and date order (corruption → infra), empty ROUNDS_AGENT refused, rollover tests (#448)
- 2026-12-04T01:05:33+02:00 `a32272b5b` PT-07: step timeout and supervisor EOF send TERM, wait 10 s, then KILL (45 s watchdog), one `..` resolver for import and verify, pinned grep/tail/as/spirv-as/realpath, Rust catgen fixture parity (#449)
- 2026-12-04T01:05:33+02:00 `93be78cfa` PT-38: WDDM host tests as C beside Python (lifecycle, delivery, release, fence notification, same-boot adopt, allocation formats), per-case LeakSanitizer through the report pipe (#480)
- 2026-12-03T21:12:30+02:00 `a51f420c2` PT-39: umd-sweep C port beside the Python suite (case list, receipt recipe, stale-receipt and missing-verdict handling), migration rows (#481)
- 2026-12-03T21:00:55+02:00 `cfdf400e1` PT-23: verdict compile shared by manifest validator and judge (one regex dialect, §6.9), native harness C test, vendored regex/regex-automata/aho-corasick (#465)
- 2026-12-03T20:39:16+02:00 `9ebed6fc9` PT-07: Rust catalogue generator and import watchdog, group kill, pinned ar, v7.2 toolchain lock with batched recovery of import partials (#449)
- 2026-12-03T20:31:12+02:00 `2b7c2cdee` PT-15: Wine cleanup resolves wineserver through the verified toolchain (Verified::program); state paths still refuse symlinks (#457)
- 2026-12-03T20:07:22+02:00 `1663736a7` PT-01: rounds design note v7.2 (generators, toolchain lock, full lock order, masked symbol compare, recorder cancellation and reaper, schtasks XML route) (#443)
- 2026-12-03T19:58:44+02:00 `3325cea6b` PT-24: shared-harness ports of 9 D3D11 probes (BGRA vertex, FP16 cube, D3D10/11 default sampler, clear with --mrt-word-budget #265, sRGB border/precision, format upload, byte textures) with manifests (#466)
- 2026-12-03T19:51:25+02:00 `9670c2e4b` PT-15: job runtime with reservation lock, recovery at transaction boundaries, unique test job IDs (#457)
- 2026-12-03T19:42:30+02:00 `c3eda5e6e` PT-20: test manifests and native test inventory with live make-db check; 47 build-only programs unresolved; regex-syntax vendored (#462)
- 2026-12-03T19:17:40+02:00 `0baec4d00` PT-06: driver version, INF date and trial number from the version registry (#448)
- 2026-12-03T19:07:06+02:00 `5df01c1b5` PT-18: Edi inventory fixture, recorder/replay and read-only host custody check (phase 1) (#460)
- 2026-12-03T19:02:07+02:00 `ad2b00350` PT-23: shared native C probe harness with flushed result lines and fixed exit codes (#465)
- 2026-12-03T18:55:02+02:00 `6eb5592b4` PT-07: pinned read-only toolchain with manifest digest, compiler cache and deterministic catalogue/sign wrappers (#449)
- 2026-12-03T18:51:02+02:00 `0645b97fe` PT-38: C ports of the wddm rpc_failure, resource_handles, adapter_bits, debug_snapshot and ddi_table suites; runner kills descendants on normal exit (#480)
- 2026-12-03T18:48:47+02:00 `fd7b46182` PT-01: rounds design note and command contract v7.1 (#443)
- 2026-12-03T16:33:21+02:00 `04c7558cc` PT-37: test-c target, case map and reusable C test runner (#479)
- 2026-12-03T16:07:39+02:00 `429788bd9` PT-03: ledger follow-up — owner cards for version, media, admission and windres rows; gencat.sh helper (#445)
- 2026-12-03T15:54:11+02:00 `ff630b9ff` PT-15: tool-owned checkouts and shared job runtime (#457)
- 2026-12-03T15:47:23+02:00 `ae7d041d5` PT-37: C host tests compile the real driver sources against a fake kernel (#479)
- 2026-12-03T15:30:33+02:00 `62d640d33` PT-05: named switch profiles in windrivers2/profiles.toml with validator (#447)
- 2026-12-03T15:08:47+02:00 `42bdfde65` PT-19: runner frame codec in rounds-core (#461)
- 2026-12-03T14:21:05+02:00 `26ec255bb` PT-03: migration ledger tools/rounds/migration.toml (#445)
- 2026-12-03T14:16:34+02:00 `cae19ac5d` PT-02: Rust workspace at tools/ with pinned toolchain and vendored crates (#444)
- 2026-12-03T14:10:37+02:00 `26ef745c6` PT-04: split Makefile hot spots into per-test and per-switch fragments (#446)
- 2026-12-03T11:13:30+02:00 `b81ae3918` D3D12: committed buffers create natively: alignment 1 for empty auxiliary segments, heap size derived when the runtime passes UINT64_MAX, coherent heap flag (#29)
- 2026-12-03T10:58:11+02:00 `2d4be487b` D3D10/11: level-zero upload probe with route, flag and receipt correlation; WARP expectations from the #193 box model (#147)
- 2026-12-03T10:54:38+02:00 `9215c8a82` D3D10/11: drop 1x multi-target draws that exceed the 768-word command limit instead of losing the device (#265)
- 2026-12-03T10:53:07+02:00 `ad4311983` Tests: D3D9 probes verify and record the reference device; managed DXT levels judged; EXIT line (#436)
- 2026-12-03T10:47:03+02:00 `3bdc1ceb2` D3D11: hull/domain shader and resource binding, distinct hull and compute stage IDs, patch draw validation (internal, no submission) (#280)
- 2026-12-03T10:47:03+02:00 `026f1e01c` Compiler: export osvgpu_compile_tessellation_pair at ordinal 13 (#280)
- 2026-12-03T10:36:55+02:00 `257ba73ab` D3D12: committed buffers with write-combined kernel alias; accept the runtime's SRV/UAV buffer flags (#29)

## Driver unload leak and shutdown fault found with Driver Verifier (card #397, merge `65094528`, 2026-12-03T08:21:05+02:00) · NATIVE

With Driver Verifier enabled, releases 2026.11.30.6000 and 2026.11.27.357 stop Windows with 0xC4/0x62 when the display adapter is disabled: private texture buffers were never freed at unload. Without Verifier the leak is silent. The same builds read a pageable handle list while holding a spinlock in DestroyAllocation; with Verifier on, default build 3400 stopped with 0xD1 on 3 of 7 shutdowns (two Verifier shutdowns on release 6000 were clean). The fix is merged. Trials 3970 (default) and 6398 passed 9 adapter disables and 8 shutdowns under Verifier on c01 with no stop; one of those shutdowns ran with the adapter at Code 43. Release 2026.11.27.357 was not tested; it contains the same code. The fix is not in a release yet.

## Same-boot driver restart and in-boot update (cards #393 and #396, merge `ac860efb`, 2026-12-03T07:42:51+02:00) · NATIVE, default-off

With the internal switch on, the driver frees its host session at stop and adopts the old RPC rings at the next start. Trial 6396 returned to Code 0 on 60 of 60 disable/enable cycles on c04. Updates 6396→6397 and back completed without a reboot on c02 and c03, and the loaded image hash matched each package. A record written by an older layout is refused by design (Code 43 until reboot). Open: the desktop compositor's working set grew from 86 MiB to 1,647 MiB over the 60 cycles, and 2 of 1,920 short draws started during an update failed. This was disabled by default at the time of those trials.

## GPU virtual address overlap probe (card #175, merge `7e7cdbf0`, 2026-12-03T07:28:18+02:00) · NATIVE, default-off

Before a per-process channel is created, the probe maps control pages and overlapping pages and records the host's answers. On c03 it reported verdict 1 (controls accepted, overlaps refused) on four cold boots. It covers single 4 KiB pages only.

## D3D12 buffer copy through a per-process channel (card #264, merge `434e0499`, 2026-12-03T08:02:53+02:00) · NATIVE, default-off

Trial 2026.12.3.2640 copied 300 bytes between buffers on two cold boots on c03: zero wrong bytes, guards intact, bytes visible when the release landed and after the fence, device Code 0 afterwards. The channel is created only after the overlap probe's verdict. Clears and ordered multi-list submissions are untested.

## D3D12 heaps, queues and command lists (card #29, merge `3b2c58aa`, 2026-12-03T09:13:32+02:00) · OFFLINE, default-off; native gate open

Heap and resource creation, command queue creation and command-list table selection are merged behind the D3D12 switch with offline tests. On Windows (trial 2908, c03) device, queue, allocator and list creation succeed and the runtime's pipeline state is accepted; closing an empty list still fails, because the runtime replays its default state through entries the driver refuses. A fix is in progress.

## A8, R8 and RGBA8 16×16 texture creation test (card #340, merge `747908f9`, 2026-12-03T07:26:10+02:00) · NATIVE

The new probe passed 6 of 6 cases on trial 2026.12.3.3400 on c01 and on a default build of main (2026.12.3.4000) on c02. Release 2026.11.30.6000 predates R8 storage. Arrays, render-target chains and generated mips for these formats are still refused.

## D3D9 mip-filter probe mode (card #370, merge `d0eca750`, 2026-12-03T06:13:19+02:00) · NATIVE

Test only. Trial 2026.12.2.1370 with the internal D3D9 HAL switch on c01 passed 28 of 28 mip-filter cases and both 4-case sets, identical to the Wine reference, with Code 0 and no Xid.

## D3D10/11 update and copy route trace points (card #379, merge `d94ccb53`, 2026-12-03T07:25:52+02:00) · OFFLINE, trace builds only

Trace builds now record which route each texture update and copy took. With tracing off the user-mode driver differs only in four line-number constants.

## D3D11 hull and domain shader object lifecycle (card #280, merge `db4e06d8`, 2026-12-03T07:16:14+02:00) · OFFLINE

Creation, failure unwinding and destruction of hull and domain shader objects are implemented and tested offline. They are unreachable in default builds; binding, draws and feature-level reporting are unchanged. No guest run.

## FP16 cube sampling comparison (card #381) · NATIVE, evidence only

Trial 2026.12.3.6381 on c01 matched WARP on all 384 pixels across six solid-colour faces in three runs. The signed loaded driver reported Code 0; one 4×4 cube, one mip, face-centre point samples at FL10_0 were covered. Other cube sizes, filtering, mip levels, directions and stages remain untested.

## Displayable-surface admission and DWM (card #371) · NATIVE, evidence only

With admission enabled, trial 3711 rendered the desktop and DWM remained stable for the measured boot. With admission disabled in trial 3710 from the same source, the desktop was black and DWM crash-looped. One measured cold boot per arm; the candidate patch is not merged, and longer or interactive use and application workloads remain untested.

## Opaque D3D9 FLIPEX case (card #376) · NATIVE, evidence only

Trial 2026.11.30.6144 passed the opaque FLIPEX case on c01 with the loaded KMD and UMD identities verified in the same boot, Code 0 and no Xid. This closes the identity gap for this case only; the remaining native cases are open.

## 4x MSAA depth and stencil sequence (card #326) · NATIVE, evidence only

Trial 2026.12.2.1326 on c03 matched WARP on all 45 rows, including the combined depth-and-stencil case. The added case was BGRA8, LESS depth and EQUAL stencil at 9×5 with D24S8. One boot and one run per backend; other formats, stencil states and oversize draws remain open.

## Bound Texture1D.GetDimensions readback (card #216, merge `d2267fc0`, 2026-12-03T06:13:07+02:00) · NATIVE

Trial 2026.12.3.1216 on c02 matched WARP on all 4,096 bound readback pixels. This covers one bound Texture1D size-query case. The patch is merged; the native result is limited to this one shape and the internal tiled-RGBA32 1D switch.

## Texture1D sample comparison (card #360) · NATIVE, evidence only

Trial 2026.12.3.360 on c03 matched WARP on all 512 pixels for one 8-texel RGBA32_FLOAT Texture1D pixel-shader Sample case at FL10_0. Other read shapes, formats and stages were not tested.

## Same-boot driver restart ring refusal (card #197, note commit `80cfc82d`, 2026-12-03T05:31:23+02:00) · NATIVE, evidence only

After an accepted unload, the host refused new RPC rings with “Ring ... is already valid”; the device reached Code 43, with no Xid. One disable/enable was run; the patch is not merged. Follow-up is tracked in #393.

## Single-sample alpha-to-coverage comparison (card #391) · NATIVE, evidence only

Trial 2026.12.2.1386 on c03 matched WARP on all 405 coverage decisions, including 23 covered and 22 clear pixels for half alpha with alpha-to-coverage enabled. At half alpha, 113 covered samples stored alpha 0x7f on vGPU and 0x80 on WARP. The signed loaded driver reported Code 0, and c03 stopped cleanly with no NVIDIA Xid in the recorded interval. This covers the A2C arm of #386.

## Indexed FP16 cube draw preparation (card #390, merge `448eb137`) · OFFLINE qualification

Offline qualification passed with cube storage enabled and disabled. Indexed t0 and t0+t127 packets produced 2,948 DMA bytes each when enabled and were refused with zero DMA when disabled. Scoped c03 trial 2360 matched WARP at all 384 pixels. The installation Xid follower gap was backfilled, and the shared Render marker does not identify a process. Default storage and broader #353/#360 cases remain open.

## Managed second start on r0010 (card #389) · NATIVE, evidence only

The first managed starts of c03 and c04 on base b0004 ended before the guest agent connected. A single second start of each retained child reached driver 2026.11.30.6000 and adapter Code 0. The c03 WARP reference and all four c04 D3D10.x format queries passed. Both children stopped cleanly, with no new NVIDIA Xid in the recorded intervals. The initial shutdown initiator remains unknown.

## Windows shader compiler trial media (card #382) · OFFLINE, evidence only

Two test-signed packages contain the corrected shader compiler. Trial 2026.12.2.1366 targets #366 BC mip decode from source 2d053a6b. Trial 2026.12.2.1360 targets the historical FP16 cube overlay at tree 2b4acf9c. Both media manifests and all 14 standalone signature checks passed independently. The corrected compiler compiled VS and PS at request flags 0x300 and 0x38f. The stale compiler rejected both flagged requests. Native decode and cube comparisons remain open.

## SPIR-V resource re-marking and retirement (card #387) · OFFLINE, merge `31f20a1f`

Seven gated Wine scenarios passed. The two controls that cleared target or vertex ownership failed at their intended assertions. Signaling the retirement event released deferred backing. Offline test coverage for #367.

## Pitch-linear A8 uploads through Y8 (card #385) · OFFLINE, merge `89a15373`

Matching A8 surfaces use the raw-byte upload route when its capability is advertised. Host tests and both 38-run UMD sweeps passed. Existing lock fallback was verified offline.

## Vulkan compiler flags in WDDM release records (card #378) · OFFLINE, merge `ce5017c0`

The release record preserves compiler arguments with repeated spaces and UTF-8. All 26 focused tests passed. Signed default, environment override and trial packages were checked against their compiler arguments.

## Pitch-linear R8 uploads through NV902D Y8 (card #384) · OFFLINE, merge `cd5e09db`

Both 38-run UMD sweeps, host suites and focused Wine replays passed. Four controls failed at their intended R8 assertions. Offline coverage for #367.

## Tiled-array upload ring (card #383) · OFFLINE, merge `7f792ca2`

Adds subresource copies with kernel offsets and guardrails. Current-main build and Wine replay qualified the scoped offline change. Native qualification remains on #367.

## D3D11 FL11_0 investigation disposition (card #365) · OFFLINE, superseded

The release-record patch was superseded by #378. The remaining offline investigation is tracked in #375 and native format and functional evidence in #386.

## D3D11 BGRA8 tiled-array callback guardrails · OFFLINE, test only (card #380, merge `d565777b`)

On the merged source, the default callback replay refused the BGRA8 array draw. With `OSVGPU_INTERNAL_BGRA_SRGB_ARRAY=1`, `OSVGPU_INTERNAL_BGRA_SRGB_ARRAY_SAMPLE=1` and `OSVGPU_INTERNAL_FP16_CUBE_STORAGE=1`, the replay accepted only the intended read-only pixel binding at slot 0; it refused writes, other slots, extra bindings, unbound listing, a plain view and a batched copy target. Both default and feature-enabled runs ended `PRESENT_FRAME_RETIRES=PASS`. Existing negative controls showed the new assertions fail when the BGRA whole/index/write/single-binding/allocation/view or FP16 cube backing-index guardrails are broken; default controls also cover the BGRA whole/build refusals. This is supplementary offline callback coverage only. It does not qualify GPU or guest behavior and does not complete #353: native FP16 cube sampling/readback against WARP remains open, with #353 item 1 gated on #360 item 2 merging. No feature catalog status changes.

## D3D9 taskbar black-strip investigation · INCONCLUSIVE, note only (card #359, merge `b6813e52`)

No black strip was detected in the retained images from either final trial. Both `test_d3d9_window_ops ex` runs passed and retained health checks were clean. The HAL-only trial (6245) missed the required start window: the taskbar was already visible in the first 10.3 s image and at the 35.5 s test start. The HAL + DDI-trace trial (6246) met the timing: a taskbar-less desktop was visible at 16.5 s and the test started at 42.0 s, before the 43 s limit. Its 42.0 s pre-start, 46.3 s during and 56.8 s after captures are byte-identical, so the sampled frames do not establish that console pixels updated during the test. One run per configuration does not show that DDI trace caused the timing difference. The required two-build timing criterion remains unmet; the result is inconclusive and does not establish absence of the strip. The last-attempt constraint remains in force; no further boot is authorized.

## D3D10/11 upload ring control assertions · OFFLINE, note only (card #377, merge `2ed44920`)

The two controls from #352 that were left unchecked on #367 both fail their existing assertions when broken independently. Removing the update's `gpu_referenced` clearing makes the rename test fail on the second update; reading every ring piece from the mirrored source row makes the first upload's row-value assertion fail. Each mutant fails only the flip-table test in the default sweep (37/38); the unchanged DLL passes both the earlier and current test programs. This records offline/mock control evidence only. No driver or test code changed, no coverage was added, and native guest behavior and the remaining #367 cases are not qualified.

## D3D9 FLIPEX blt-model present statistics · NATIVE, card #364, merge `9dfe9186`: On c01, trial 6144 passed create, present, and colour checks. Six readings at each of immediate and interval-one settings returned success with 0 from `GetLastPresentCount`; `GetPresentStats` returned `D3DERR_NOTAVAILABLE` (`0x8876086a`), with the sentinel-filled fields zeroed. The guest executable SHA-256 was `5d3e6d76781baa262d71ab69ed9f48855e18ced6bd7d3e675334c42800b1aaa9`, matching the host rebuild; the retained kernel window had no Xid. One run on one slot; there was no reference-driver comparison and no attribution of which layer returned these values. Other FLIPEX cases remain on #376.
## D3D11 BGRA and BGRX vertex inputs · NATIVE, card #363, merge `a07b8ae7`: In one c04 run, six 4,096-pixel captures matched WARP at every pixel. BGRX alpha was 255 for all three tested X values. The merger rebuilt the probe byte-for-byte. The run covered non-indexed, per-vertex inputs.
## D3D11 resource-size refusal tracing · card #354, merge `dd30256f`: The retained c03 trace identifies a refused displayable BGRA8 resource. Whether the refusal caused the DWM crashes remains unknown. The trace-enabled UMD DLL built successfully. Follow-up #371.
## D3D9 HAL oversized draws · card #356, merge `d541e9d0`: Offline replay verified that alpha-tested plain draws above 1,365 vertices now split. Separately, 847 oversized review trials returned E_INVALIDARG and submitted no work. Both HAL sweeps passed 38 of 38. The HAL-on replay counted 12,523 packets, 108 textured and 9 tiled. Follow-up #368.
## D3D9 surface operations · card #361, merge `8139e5f6`: Offline replay covers additional surface operations. Both HAL sweeps passed 38 of 38. The HAL-on replay counted 12,464 packets, 69 textured and 6 tiled. The native DoNotWait lock check is on #372.
## D3D9 HAL converted chains · OFFLINE, test and note, rest of #345 (card #358, merge `f72a5c9a`): converted-chain values are now checked by position: each texel, or each DXT block, holds a value of its position, where before each level held one value. Across the whole test program, one break was an open gap and is now caught: a copy that swaps neighbouring widened texels in a row. The other write-position breaks were already caught by older cases. The replay pin is unchanged at 12,464 packets, 69 textured and 6 tiled. Limits: offline only; a texel moved within its own 4x4 DXT block still does not show. The rest is on #370. Default builds are unaffected.
## Native pass for the handle change · NATIVE, note only (card #357, merge `2d053a6b`, follow-up of #339): one run on c04 of a default build that contains #339's handle change. The D3D11 regression passed 34 of 34 before and after the probes. The adapter showed Code 0. The desktop is judged only indirectly: a running explorer process, and the tests running as the signed-in user; no picture was taken. The shared compute channel coming up is inferred from the returned status and the source, not observed. All 78 build switches equal the defaults. 0 Xid; the 16:25 control shows Xid 31. Limits: one run on one slot; resource handles were not observed and no compute work was launched. This note changes no build. Its default build contains #339's handle change.
## KMD ramfb display · NATIVE, test and note, rest of #338 (card #355, merge `c10fd059`): exclusive full screen over a counter window, one run on c02. In the same 24.1 s counter window the miniport counted 605 Present calls and 600 cached copies, while the test made 1,140 to 1,260 frames. Between readings 97 s apart (the frame loop took 69.0 s), PresentSequenceTrace rose by 1,850 for 3,600 frames. No cause is given for the frame rate. The miniport counts every Present call, whoever makes it, so it counts about half as many Present calls as the application makes; no claim is made about which frames it sees. c03 ran on the same host; host load was not measured. Limits: one run on a shared host; the window includes part of the slow start, which was not examined. Test and note only; default builds are unaffected. The rest is on #369.
## D3D10/11 upload ring · OFFLINE, test and note, rest of #334 (card #352, merge `adb6b262`): the test pins the upload-ring copy route's own ownership check on a four-byte copy, the route reviewer A found untested on #334. With that check broken in the driver, the base's whole default sweep passes 38/38; with the new test it fails 37/38, because a ring copy was queued with no lock while the GPU still held the source. SPIR-V coverage is not claimed: the driver is built with SPIRV_SUBMIT=0. Limits: offline, with a mock; one format and shape (64x16 pitch-linear RGBA8); only the ring branch's check was broken. The rest, including SPIR-V, is on #367. Default builds are unaffected.
## Build and tests · OFFLINE, make test passes OSVGPU_INTERNAL_D3D9_HAL (card #341, merge `f8b52a4f`): make test now passes the switch to five host programs (test_texture, test_draw, test_draw_batch, test_draw_bgra8_4x, and the one test_sampler_lod.py builds). Before this, make test with HAL=1 ran the same commands as the default. Only one check in test_texture actually runs the HAL=1 code (the B8G8R8X8 view is refused at 0 and made at 1); the other four programs compile it without running it. The audit of earlier reviews found that, in those reviews, the only HAL=1 claim resting on make test was the make test HAL=1 result itself; the v1 review ran the UMD sweep only, not a HAL=1 replay. Offline; tests and note only. Default driver builds are unaffected.
## D3D10/11 vertex fetch · OFFLINE, default builds ARE affected (card #350, merge `97283555`, found by #336): the shared draw validator and encoder now accept B8G8R8A8_UNORM and B8G8R8X8_UNORM vertex elements, encoded as R8_G8_B8_A8 and R8_G8_B8 UNORM with the component-swap bit, values matching NVIDIA's clc997.h and Mesa 26.3.0's nvk_format.c. The miniport now accepts these elements instead of refusing them. These GPU vertex settings have never run on a GPU, and a default build can now send them to the shared host GPU before the guest check #363 runs, so #363 should run soon. Offline: over 5 million random draws, plus 2 million with the miniport's default switches, the two formats are treated exactly like R8G8B8A8_UNORM, nothing reads past a buffer end, and no other draw changed. Limits: CPU only; no miniport Render replay draws with these formats, and no application draw ran; nobody checked whether feature levels 10_x require them.
## Screen stream capture channel · OFFLINE, test and note, rest of #324 (card #342, merge `fc9eb30a`): with OSVGPU_INTERNAL_SCREEN_CAPTURE=1, the test checks that a ResetEngine leaves the capture channel and its pages unchanged, in the standard run and in all 198 cases of the scheduler stall matrix. Scope: only reset is tested. Stop and power are not: wiping the whole capture channel in StopDevice passes every replay. A refused capture setup is never tested, because the test writes the ready state itself; the pre-guest refusal check is on #362, now unblocked. The note says StopDevice and RemoveDevice send the host no FREE, and that the only frees that name a channel are the reset's and the process-channel teardown's. Limits: offline, with a mock host; how the real host answers a second compute channel is unknown; nothing calls the capture setup. Test and note only; default builds are unaffected.
## D3D9 FLIPEX present statistics · NATIVE, test and note, rest of #333 (card #349, merge `325be639`, rest of #315): with a non-zero pattern pre-filled, the four refresh and time fields came back zero in all six FLIPEX readings, so something wrote them; who wrote them is not claimed. Intervals two to four were tried in windowed mode, but device creation was refused all six times, so they never ran; which layer refuses them is unknown. The opaque window was not examined: every window used X8R8G8B8, which has no alpha. It stays open on #364, now unblocked. Limits: one run, small windowed chains, no reference driver. Test and note only, so default builds are unaffected.
## D3D10/11 BC mip chains · NATIVE, one piece of #329 (card #329, merge `1f1ad738`, rest of #309): the first guest run of the BC mip chains with the three mip switches on, compared with WARP on c04. All 152 vGPU pictures were drawn. BC3_UNORM is identical to WARP in all 76 pictures. BC1_UNORM_SRGB is within 1 step of WARP, and 20 of its 76 pictures are identical. The 2-step limit is the test's own, not the spec's, so this run does not show spec compliance. Near black, comparing sRGB in linear space can hide about 25/255, and a stray BC1 block read could pass. The three mip switches stay off by default. #366 must add a #327-style per-pixel check before the switches are turned on by default. Limits: one run, point sampling only, one binding slot, solid-colour blocks. Default builds are unaffected.
## D3D11 FL11_0 requirements · OFFLINE, note only, rest of #336 (card #351, merge `c76528f7`): the level table's single "not checked" row is split into eleven, and nine get a status. Alpha-to-coverage is not met in a default build; separate alpha blend, overlapping vertex elements and instancing are met; independent write masks are met for the multiple-target draws the driver takes; non-power-of-two is met for the 2D size query (sizes 1x1 to 160x160 were accepted in all 1,228,800 queries, and the 10.0 size query gives identical answers); logic ops need nothing at 11_0; typed UAV loads and UAV-only forced sample count are not met, by reading. "Met" means a state was taken and a packet encoded, not a pixel drawn. Limits: no GPU, guest or submitted draw; the UAV rows, logic ops and the multiple-target rule come from code reading only; the blend and layout calls were not asked through the 10.x tables a default driver uses. Max texture repeat, primitive count, vertex index and target-independent rasterization stay not checked. The rest is on #365. Default builds are unaffected.
## D3D10/11 Texture1D reads · NATIVE, one piece of #343 (card #343, merge `70dac2fe`, rest of #331): a non-array Texture1D read in a vertex or pixel shader now compiles to zero instead of being refused, and the slot stays in the draw's SRV mask. Default builds are affected: the read compiles to zero in default builds, with no switch. A draw with the 1D slot empty draws; a draw with a bound 1D view is still dropped. A view of another shape in that slot is not refused by the new code: a plain 2D view is admitted and the shader then reads zero, while the older checks in the draw loop drop the draw for a buffer, 2D-array or depth view. Native, c02: all 21 comparison rows are identical to WARP. Limits: only a pixel-shader Sample and a size query on an empty 1D slot, plus one draw with a bound 1D view, ran on the GPU; vertex-shader reads and D3D10 were checked offline at most. Bound-cube draws are now owned by #360.
## D3D9 DoNotWait locks · OFFLINE, test and note, rest of #332 (card #348, merge `c94ae5ba`): the four parts of #332's DoNotWait lock rule that had no test now have one: a copy's source lock must wait, the converted-format write-back must wait, a read-only DoNotWait lock asks not to wait, and a DoNotWait lock of a plain offscreen surface asks not to wait. Coverage, counting only what the old test misses: the old test passes every break tried, and the new one catches 8 of the 9. Gap: the DXT write-back is not covered; a break that skips waiting only for DXT formats still passes the new test. The patch adds no draw: the replay pin is unchanged at 12,464 packets, 69 textured and 6 tiled. Limits: offline only; the runtime and its busy answer come from the mock; what d3d9.dll passes for D3DLOCK_DONOTWAIT is on #361, now unblocked. Default builds are unaffected.
## D3D11 BC3 alpha · NATIVE, test and note, rest of #327 (card #347, merge `f1770557`): the test reads the 16 alpha texels of the fourth BC3 block through a magnified 8-bit window, not a float target. On both the vGPU and WARP, all 16 texels read within 0.005 of a step of 128/255, against a correct decode of 128.2/255. That passes BC3's 1/255 and fails BC4U's 1/65535. The spec does not state which limit applies to BC3 alpha, so no choice is made; under the BC4U reading WARP fails too. Limits: one run, one block, one value read; test and note only, so default builds are unaffected. No follow-up; what is left is the spec's wording.
## D3D9 HAL mip filtering on widened and DXT chains · OFFLINE, behind `OSVGPU_INTERNAL_D3D9_HAL=1` (card #345, merge `3244386e`, rest of #330): a point or linear mip filter is now taken on the ten formats the stage already took without one, seven widened (L8, A8, R5G6B5, A1R5G5B5, X1R5G5B5, A4R4G4B4, A8L8) and three DXT (DXT1, DXT3, DXT5). No new value is used as an index: the copy path uses the texture's size, level count and allocation format, and the miniport still checks each level copy against its own record. The bias test gap from #330's review is closed: the refused list now includes 0x417fffff (15.999999, which rounds to 4096), and with the upper bound loosened to < 16.0f the context test fails at that case. Default builds are unaffected: the DLL differs from the base in 3 bytes only. The replay's packet pin moved to 12,464 packets, 69 textured and 6 tiled, because #346 landed first. Limits: offline only, no GPU, guest or Windows runtime, and no pixel was seen; each test level holds one value, so a texel misplaced within a level would not be seen; only UpdateTexture's copy and a dynamic level's unlock were examined as writers of these chains; caps are unchanged. The rest is on #358.
## D3D9 test · OFFLINE, pins the replay's packet counts (card #346, merge `0c0e600c`, rest of #328): the D3D9 context replay now pins its draw packet counts, so a packet that stops passing the shared validator is caught (#328's gap). It requires exactly 12,444 checked packets, 49 textured and 6 with a tiled backing, and no refusal. A break that leaves counted draws unvalidated gives 150, 48 and 2 and passed the old test; it fails the new one. The old check required at least one packet of each kind but pinned no counts. #345 changes the counts to 12,464, 69 and 6, so its merge must update the pin. Limits: offline only, with mock callbacks; the check compares three totals only, so a lost packet plus an added one of the same kind would go unnoticed; only the HAL=1 build has the check, and make test does not compile it. Test and note only; default builds are unaffected. The rest is on #356.
## D3D10/11 FP16 cube view in the Direct3D draw table · OFFLINE, first piece of #335 (card #335, merge `49c9405f`, rest of #320): behind `OSVGPU_INTERNAL_FP16_CUBE_STORAGE=1`, the shared header function makes a cube header for a R16G16B16A16_FLOAT cube allocation, and the validator and the miniport's textured Render accept such a view only for a pixel-stage slot bound through the cube view, not written, not the target and not the tiled backing. With the switch off every cube draw is refused as before. Default builds are unaffected: the user-mode DLL's code and data match, and the miniport differs only by a few added instructions. Fuzzing (ASan and UBSan): 20,000,000 headers and 3,000,000 draw tables, plus 150,000 hostile draws through the miniport's whole Render with guard pages: no fault, nothing written on refusal, and every accepted draw followed the cube rules. Untested rules: removing the backing-position rule or the BGRA array refusal still passes the replay. Limits: offline only, no GPU or guest, so no texel sampling was shown; no indexed or multi-target draw was sent; whether the shader samples the slot as a cube is #343's. Bound-cube draws are on #343 and the rest on #353.
## D3D9 test before the task bar first shows · NATIVE NOTE, rest of #322 (card #344, merge `c0d57b1c`): on c03 (18:11 to 18:19, 0 host Xid), with trial 2026.11.30.6335 (HAL and DDI trace, from a clean 148c5a3a), test_d3d9_window_ops ex ran 7 s after the desktop's processes were seen and passed. No black strip appeared in any picture, up to 209 s. Only the HAL and trace build (6335) ran. The HAL-only trial 6336 was built and selected, but never booted, so the card's second goal, a build without the trace, was not met. The three bar-less pictures (26, 47 and 89 s) are pixel-identical, so they cannot show that the screen was updating. The cause is not stated. The strip question is not answered; the last attempt is on #359. Limits: one test boot; no picture while the test ran; trace logs were not kept. Note only; default builds are unaffected. No catalog status change.
## D3D11 DDI version the runtime takes · NATIVE, for #337 (card #337, merge `cc884297`): with OSVGPU_INTERNAL_D3D11_DDI=1, GetCaps(3DPIPELINESUPPORT) now answers the 10_0 bit beside 10_1 (0x3, was 0x2). One run on c03 (one boot, 17:58 to 18:06, 0 host Xid). With the bit, Windows created every device with the 11.0 interface, 83 of 83. #316 got 10.1 without it. No run changed only that bit, so the bit is not shown to be the cause. With this switch the desktop is black: dwm.exe crashes. Each dwm.exe log ends on refused resource size queries, but that the refusals end DWM is not proven. SetShaderWithIfaces: the probe's vertex and pixel shaders drew on 11.0 devices without the stubs logging. Geometry, hull, domain and class instances stay open on #354. Guest: three starts on c03, the first shut down after about 5 s; 0 Xid; the 16:25 control shows Xid 31; the exe hash matches. Limits: the new trace lines have no test. Default builds are unaffected; the switch is off by default. No catalog status change.
## KMD ramfb display, full-screen draw without the test's sleep · NATIVE, one piece of #338 (rest of #306 and #323; card #338, merge `749d5568`): osvgpu-d3d11-present-srgb-test gains --no-wait: no 50 ms sleep after each frame; each frame still calls Present with sync interval 1 and DwmFlush. It prints FrameLoopMs and takes up to 3600 frames. Readings on c01 (one test boot, three starts, 18:01:43 to 18:09:45, 0 host Xid): exclusive full screen without the sleep gave 821 cached copies (672 us mean) and 30 from the primary for 1,500 application frames, counted between readings 73 s apart. The covering run's counter window shows 26.7 miniport Presents a second. The raw counters show 1,899 miniport Presents for 3,600 frames. The log of differing checks has its first two entries, both differing in every pixel, after the first exclusive run; which side was wrong is not known. Flip counters were 0 in all six readings. What set the 43 to 49 frames a second was not measured. Limits: one test boot; no counter window in exclusive full screen; why the second exclusive run was refused (SetFullscreenState 0x887a0022) is unknown; nothing about tearing. Test and note only; default builds are unaffected. The rest is on #355. No catalog status change.
## KMD runtime resource handles and the shared compute channel · OFFLINE, for #339 (card #339, merge `489e240a`): on the base, the allocator could hand out a resource handle equal to a capture-channel handle (0xc1d30021/22). With the patch, the compute replay finds no clash among 65,501 resource handles. Default builds DO change, as intended: resource handles now start at 0x23 instead of 0x21. The channel handles and fence offsets keep their values. Limits: offline only; no guest and no host; what the real host does with a second allocation of a live handle is not shown. The follow-up is #357 (a guest run of a default build with the new base). No catalog status change.
## D3D10/11 CPU copy after an update's lock · OFFLINE test and note, rest of #317 (card #334, merge `90d45f06`): test_umd_upload_ring and test_umd_draw (--dxgi-flip-table, through the UMD DLL's CopyRegion) now pin when a copy into and out of a texture the GPU has written locks, for a pitch-linear R8 texture, whole-resource, in both directions. This closes the CPU copy after an update on the ordinary CPU copy path only, for R8. Six broken copy paths pass the old test and fail the new one: source always or never locks, destination always or never locks, a default-usage destination always locks, and a copy whose own lock clears the mark. A copy that never unlocks passes both, since the new cases count locks, not unlocks. Not covered: copies of 4-byte-per-pixel textures can take the upload-buffer route, which has its own ownership check and is untested (#352); the SPIR-V paths are still open (#352). Limits: offline, with the GPU write simulated; R8 pitch-linear whole-resource only; the new cases count locks but not unlocks. Test and note only; default builds are unaffected. No catalog status change.
## Screen stream capture channel setup · OFFLINE, rest of #305 (card #324, merge `cb9aebac`): KMD and wire, behind OSVGPU_INTERNAL_SCREEN_CAPTURE=1 (off by default), add the screen-stream capture compute channel setup with its own object handles beside the shared channel. Nothing calls the new setup yet. The patch does not change how a default build treats the capture handles. In a default build the memory, reservation and mapping encoders still accept handles 0003 to 0007; the four compute encoders refuse the capture channel, class and USERD handles. Before any guest run (#342), a refusal must be checked first: a failed setup step can break the shared host channel. In a scratch replay refusing each setup call in turn, only calls 4 and 7 poisoned it. How the real host answers a second compute channel in that TSG is unknown. Limits: offline only. The patch does not change how a default build treats these handles. No catalog status change.
## D3D9 replay checks draw packets with the shared validator · OFFLINE test-only, first piece of #328 (rest of #308; card #328, merge `a8f21c7b`): test_umd_d3d9_context now runs src/draw.c's draw-packet validator, as the miniport calls it, on every draw packet the D3D9 driver sends with the HAL switch on. After the merge, the replay checks 12,444 packets, 49 of them textured; the submitted tree had 12,423 and 28. The default DLL's code and data are unchanged. The test pins no counts, and it sets no minimum packet count (test gap, on #346). Limits: offline, with a mock miniport; the random draws did not cover vertex buffers, mip chains, or other texture formats. Default builds are unaffected. The unfinished half of #308 (vertices without a held second colour) is on #346. No catalog status change.
## D3D9 HAL no-wait locks on video surfaces · OFFLINE, rest of #319 (card #332, merge `145a6bda`): an application's D3DLOCK_DONOTWAIT lock of a busy video surface now asks the runtime with DonotWait, and returns D3DERR_WASSTILLDRAWING (the same number as D3DDDIERR_WASSTILLDRAWING), leaving the surface unlocked. A lock that also says Discard still waits, because the driver leaves DonotWait clear for it, not because of a Microsoft rule; the page's rule concerns the runtime call's Discard, which this driver never sets. The unlock of a write lock then waits. The driver's own locks (copies, shadow widening, the flip wait) still wait. New coverage: a refused lock left marked locked, a changed busy code, and DonotWait set without the flag; the older tests passed all three. Limits: offline only; the busy answer comes from a test mock; what d3d9.dll passes for a DoNotWait lock on a guest has not been seen. Four cases are untested: the copy source lock, the converted-format write-back, a read-only DoNotWait lock, and a plain offscreen surface (#348). From the code, default builds cannot lock a video surface; default binaries were not compared. No catalog status change.
## D3D9 FLIPEX present pacing and statistics · NATIVE, one piece of #333 (rest of #315; card #333, merge `42e2d547`): test_d3d9_window_ops records presents per second over 240 calls, and the present statistics, for ex and FLIPEX chains at intervals immediate and one. On c02 (two runs, 17:47 to 17:56; HAL=1 trial) all four chains in each run read back 0 wrong of 76,800 pixels. Run 2 added the required statistics flag, plus a third reading after ten extra frames; some run 2 figures come from that reading. The FLIPEX pacing comparison sets a run with the flag against one without it. Pacing, the lagging PresentCount and the zero statistics fields are recorded, not explained. The zero fields may never have been written, because the test zeroed them before each call. Why the FLIPEX window shows opaque was not examined and stays on #349. Presentation intervals two to four were not run (#349). Guest: 0 Xid; the 16:25 control shows Xid 31; the exe hashes taken in the guest match. Limits: each test version ran once, with small windows only; no reference driver; the guest driver was older than the patch base. Test and note only; default builds are unaffected. No catalog status change.
## D3D11 FL11_0 format buffer columns · NOTE ONLY, one piece of #336 (rest of #321; card #336, merge `40e64058`): measured at 15ac7da9 with default switches, against the formats Microsoft's format page requires at 11_0. Typed buffer view: 34 of 44 accepted (the size query of the 11.0 table). Vertex buffer: 42 of 44 (B8G8R8A8_UNORM and B8G8R8X8_UNORM missing, by the shared draw validator's element-size function). Index buffer: 2 of 2 (IaSetIndexBuffer). Stream output: 0 of 12, checked only as the presence of entry points (the default 11.0 table has none). Nothing optional or disallowed is accepted. A default driver hands the runtime the 10.0 and 10.1 tables, not the 11.0 one (OSVGPU_INTERNAL_D3D11_DDI), and their view size queries give the same 34 for all 115 formats. Limits: CPU only, under Wine; no view was created and read, and no draw was run; that the miniport refuses a draw with a B8G8R8A8 or B8G8R8X8 vertex element is a code reading (#350). Default builds are unaffected. The rest is on #350 and #351. No catalog status change.
## D3D10/11 BC1/BC3 mip chains stay refused in default builds · OFFLINE tests and note, for #309 (rest of #294; card #309, merge `f51df679`): test_umd_mip.inc and test_umd_draw.c pin what a default build does with a three-level BC texture (creation, view and draw). The note records why the tiled BC3 and block-linear BC1 sRGB chains stay behind the three default-off switches OSVGPU_INTERNAL_BC3_MIP_SAMPLE, OSVGPU_INTERNAL_BC1_SRGB_MIP_SAMPLE and OSVGPU_INTERNAL_BC1_SRGB_MIP_SRV. Only the miniport build and the two replays (test-wddm-c6-callbacks and test-wddm-stop) compile the miniport's switched-on code. The forced UMD sweep changes the driver DLL and 10 of 18 test programs. The make test host programs do not test the switched-on code. Remaining work is on #329, which holds the guest run on the shared host GPU. Limits: offline only; nothing here says what the GPU reads; test_wddm_present_pitch and the HAL=1 sweep were not run with the switches. Default builds are unaffected; the switches are off by default. No catalog status change.
## D3D10/11 pixel shader cube size query · OFFLINE, one piece of #331 (rest of #314; card #331, merge `fb924305`): a pixel shader may now query a single non-array TextureCube's size or mip count (GetDimensions, and the ps_4_1 mip-level query) instead of being refused at creation. The shader claims the cube slot and no sampler, and a draw with anything bound in that slot is still dropped; bound-cube draws are held on #343. Default builds ARE affected: the shader compiler changed with no switch. Limits: offline only; that the cube query reads zero on a real GPU is inferred from code equal to the 2D query's, not shown; no cube-query shader was created through the full driver path or drawn; the SPIR-V path still refuses the new queries (from reading). No catalog status change.
## D3D9 HAL MAXMIPLEVEL and LOD bias with a mip filter · OFFLINE, one piece of #330 (rest of #312; card #330, merge `00ae59df`): behind OSVGPU_INTERNAL_D3D9_HAL=1, with a D3D9 mip filter on, D3DSAMP_MAXMIPLEVEL (below the chain's level count) and D3DSAMP_MIPMAPLODBIAS (in [-16, 15.99609375], NaN refused) now go into the sampler. Values outside these ranges are refused. Without a mip filter, and on a one-level texture, the old paths are kept. Default builds are unaffected: the default DLL has the same size and differs in 3 header bytes. Limits: offline only, no pixel seen; which levels the hardware picks is unknown; Windows' D3D9 handling of an out-of-range or NaN bias was not checked; the D3D9 caps name no mip filter, so an application that reads caps first will not reach this code. Test gap: a bias just below 16 (bits 0x417fffff) is not among the refused cases. The rest is on #345. No catalog status change.
## D3D11 BC1 and BC3 decoded texels against the decode tolerance · NATIVE, for #327 (answers #310's tolerance question; card #327, merge `1c3f6b30`): on the test's four blocks per format, colour in BC1_UNORM, BC1_UNORM_SRGB and BC3_UNORM is a permitted decode difference. The largest error is 5 steps against a limit of 8.65; #310's "6" was in the sRGB view's linear values, and is 5 in sRGB space. BC1 alpha is exact. BC3 alpha is not settled: all 64 texels pass BC3's 1/255, but 16 cannot be decided under BC4U's 1/65535, and the spec does not say which limit applies. This is open on #347. Guest: three starts, matched to the host's network log; 0 Xid, and the 16:25 control shows Xid 31; the exe hash taken in the guest matches a rebuild. Limits: one run, four blocks per format; no other BC formats, no filtering and no vertex-shader reads; the one-step sRGB-to-linear allowance could leave up to 16 sRGB channels unprovable. Test and note only; default builds are unaffected. No catalog status change.
## D3D11 at 10_x, first piece behind OSVGPU_INTERNAL_D3D11_DDI · NATIVE, for #316 (rest of #277; card #316, merge `adc374d2`): behind the default-off switch, the driver offers 11.0 first, answers the compute shader size query, and logs each D3D11 stub in DDI-trace builds. On c04 (trial 2026.11.30.6417, switch and DDI trace on, two cycles 17:18:58 to 17:31:24, six starts including two early shutdowns): with 11.0 offered first, Windows still created all 33 devices per cycle with the 10.1 interface. No stub line appeared, but no 11.0 device ever existed, so the SetShaderWithIfaces question is not answered; it moves to #337. The compute sizing code and comment are fixed, but Windows has not called them yet. Guest: 0 Xid; the 16:25 control shows Xid 31; the exe hashes match inside the guest. Limits: why Windows chose 10.1 is unknown; the trace did not record the rest of the version list or the GetCaps answer (by the code GetCaps lists only 10.1); removing the new NULL check goes unnoticed by the tests; nothing tests the stub trace lines. Default builds are unaffected: the default DLL has the same size and identical data, and only 8 line numbers differ. No catalog status change.
## Build switches in release and trial packages · NOTE ONLY, for #321 (card #321, merge `c6c5c40b`): BUILD-FLAGS records the miniport's [SYS] list (71 entries, 3 at 1) and the user-mode driver's [UMD] list (23 entries, 4 at 1, plus interface version 0xB003). It does not show the Vulkan driver's own switches: Vulkan switches set only in the environment changed the Vulkan DLL (it gains dwmapi.dll and a larger .text), while BUILD-FLAGS stayed byte-identical. Replayed with each commit's own test-wddm-c6-callbacks, release 6000's source (46ba44cd) sets 13 feature bits (15 with both BC switches on), and 57e9278e sets 18. Release 6000 lacks the two BC sample bits and the three copy bits COLOR_LEVEL_COPY, BGRX_COLOR_COPY and BGRX_LEVEL_COPY, so the format table does not describe release 6000. Limits: these are replays of sources; release 6000's binaries were not run, and which format-table answers differ for it was not measured; nothing ran on a guest. Note only; default builds are unaffected. The rest is on #336. No catalog status change.
## D3D9 late task bar with the DDI file trace and a D3D9 test · NATIVE NOTE, one run, for #322 (rest of #298; card #322, merge `102b9aa3`): on c03 (trial 2026.11.30.6332, HAL=1 and OSVGPU_DDI_TRACE=1, from a clean fbcfa67d, one test boot) the task bar was not drawn at 16 s or 62 s after the desktop came up, and had no black strip. test_d3d9_window_ops ex was started at 97 s and passed. From 118 s to 285 s the task bar is drawn, with no strip. The delayed-bar cause was not measured. Do not read this as showing the DDI file trace causes it: no run did a D3D9 test without the trace. #269's 43 s picture already showed the strip. The strip question is not answered; it is open on #344. Guest: three starts, matched to the host's network log; 0 Xid, and the 16:25 control shows Xid 31; the exe hash was taken in the guest. Limits: one test boot; no picture at test start; the trace logs were not analysed. Note only; default builds are unaffected. No catalog status change.
## D3D10/11 anisotropic filtering in Direct3D's specification · NOTE ONLY, one piece of #325 (rest of #302; card #325, merge `d72eb84f`): in the passages read, the specification fixes no tap count, tap positions or weights, so this GPU's anisotropic pictures differing from WARP's is not by itself a breach. The anisotropic difference from WARP (up to 34 levels, the same for RGBA8) is not explained and not shown allowed. 7.18.11 defines the ratio, direction and LOD, and nobody has shown this GPU meets them; 7.18.16.3 (a filter's output lies between the smallest and largest texel it reads) was not considered. The question stays open on #340. Limits: reading only, with no guest and no build; the rest of the specification and the reference rasterizer were not read. Default builds are unaffected. No catalog status change.
## D3D10/11 re-mark paths after an UpdateSubresource lock · OFFLINE test and note, for #317 (rest of #300; card #317, merge `0682ff4c`): test_umd_draw now pins six of the eight re-mark paths after an UpdateSubresource lock: copy source and destination, clear RTV, clear DSV, and Present source and destination. A driver that skips the mark on an already resident resource on any one of them fails the new test and passes the old one. The SPIR-V target and vertex paths stay unpinned, as that code is compiled only with the SPIR-V switch; a CPU copy from a GPU-written texture after an update is not covered. Limits: offline, with mock callbacks; no GPU, guest or Windows; the copy case calls osvgpu_submit_copy_packet directly, so it pins the function, not its callers. The rest is on #334. Test and note only; no driver change; default builds are unaffected. No catalog status change.
## KMD ramfb display, idle-check accounting · OFFLINE test gap fix, for #323 (rest of #306; card #323, merge `8288444a`): test_wddm_stop now gives the check's own copy clock time, so since_cached_us must run to the check's start. It also asserts the copy-time maximum and both totals across copies, so leaving out the max_us, total_us or cached_total_us update now fails. Each of these passes the old test and fails the new one: a driver that measures the interval to the end of the check; a driver with the max_us, total_us or cached_total_us update removed. No guest ran for this piece, so nothing here is verified on a guest; all native work remains on #338. Limits: offline, with a simulated clock; make test with HAL=1 builds the same test programs as the default, so it is not HAL=1 coverage of these tests. Default builds are unaffected. No catalog status change.
## D3D9 HAL mip filtering on A8R8G8B8 and X8R8G8B8 chains · OFFLINE, first piece of #312 (rest of #296; card #312, merge `76890ccd`): behind OSVGPU_INTERNAL_D3D9_HAL=1, a draw with a linear mip filter on an A8R8G8B8 or X8R8G8B8 chain is now admitted. Before each such draw, the user-mode driver copies every level of the chain into a block-linear copy through #296's level-source copy, and samples that copy. Default builds: the default user-mode binary is not byte-identical (one extra argument is passed), but no default-build behaviour changes. Still refused or not done: LOD bias; MAXMIPLEVEL with a mip filter; SetLOD; widened and block-compressed chains above level 0. Limits: offline only, with no guest, GPU or Windows runtime, and no pixels; which level the hardware picks, and whether a draw reads what the copies just wrote, are unknown; the cost of copying the whole chain before every mip-filtered draw is not measured; the context test uses mock callbacks. The rest is on #330. No catalog status change.
## D3D9 FLIPEX with alpha below 255 · NATIVE, for #315 (rest of #297; card #315, merge `7f7c881f`): test_d3d9_window_ops gains ex-alpha and flipex-alpha modes (A8R8G8B8 buffers cleared with alpha below 255, checked on screen over a white backdrop and, in run 2, by reading the back buffer before the present). On c02 (HAL=1, trial built from 3a026376, 17:17 to 17:26, two runs, 0 Xid): in run 2 all 8 back-buffer readbacks and 8 screen checks had 0 wrong pixels, including the alpha 0xff controls. The buffers hold alpha 0x80 and 0x00 as written, and the window shows opaque. Limits: only run 2 had the readback; one counted boot; no reference driver; why the window shows opaque is unknown, since no driver trace was taken; the guest driver was built from 3a026376. The rest is on #333. Test and note only; default builds are unaffected. No catalog status change.
## D3D10/11 4x MSAA oversize draws dropped · OFFLINE, for #307 (rest of #291; card #307, merge `def47d31`): the user-mode driver now drops a 4x draw whose command would not fit the miniport's buffer, instead of submitting a command the miniport would refuse. The miniport would refuse such a draw. By the code, the driver then reports the device removed unless RenderCb returns DXGI_ERROR_UNSUPPORTED; what RenderCb returns for that refusal was never observed. The driver check has no build switch, but it acts only on 4x draws, and the default miniport differs only in its PE time stamp. Tests: 17,944 fitting packets match the encoder's count, and 616 are refused by both. Limits: offline only; the dropped draw is not drawn (#326); the textured form's drop is not tested through the driver; the size function repeats the encoder's sizing and must change with it. The rest is on #326. No catalog status change.
## D3D10/11 cube maps in release 2026.11.30.6000 · NOTE ONLY, offline, first piece of #320 (card #320, merge `f95150cf`): the release on base b0004 was built with OSVGPU_INTERNAL_FP16_CUBE_STORAGE=0. Replayed from that source, the miniport reports features 0x80010d7d with the FP16 cube bit 0x4000 clear. The user-mode driver's resource size query accepted no 64x64 cube in 1596 queries (DXGI formats 0 to 132, one and seven levels, six uses), against 21 formats for a 2D texture. With 0x4000 added, only R16G16B16A16_FLOAT gets a cube. On the handed-in base fbcfa67d, the storage switch alone gives no cube that can be drawn with: none of 1300 views of such a cube makes osvgpu_resource_view_header produce a texture header; osvgpu_fp16_cube_texture_header exists, but nothing in the tree calls it; and the user-mode driver drops a draw when any view is bound in a slot the pixel shader samples as a cube. Cubes are still refused, nothing in the driver changed, and default builds are unaffected. Limits: these are replays of the release's source, not the shipped binaries; one release and one cube size (64x64); no guest and no Windows runtime. The rest is on #335; bound-cube draws stay on #331. No catalog status change.
## D3D9 HAL untextured specular draws split into parts · OFFLINE, for #308 (rest of #292; card #308, merge `799e8007`): behind OSVGPU_INTERNAL_D3D9_HAL=1 (off by default), untextured draws that read D3DTA_SPECULAR with the add off, past 819 vertices (682 with an alpha test), are submitted as several combiner draws instead of one plain diffuse draw, for all six primitive types; strips repeat their shared vertices and keep their winding. With an alpha test, 1366 to 2048 vertices were refused and are now drawn (triangle lists and fans: 1368 to 2046). Audit: 60,000 random draws, and no draw that works on the base fails with the patch; every packet passes src/draw.c's validator; 65 oversized draws without a diffuse colour change their error from D3DERR_NOTAVAILABLE to E_INVALIDARG. Default builds are unaffected: the default-build DLL differs in 3 bytes, with identical .text and .rdata. Limits: offline only; no draw sampled a texture; nothing compared pictures with Direct3D 9 or wined3d. The rest is on #328. No catalog status change.
## D3D9 equal-size X8R8G8B8 to A8R8G8B8 copy test · OFFLINE test and note, first piece of #319 (rest of #289; card #319, merge `ae0abc89`): the equal-size X8R8G8B8 to A8R8G8B8 copy test asked for by #119's review. test_umd_d3d9_context refills the video surface before each of the three filter settings and compares all 585 pixels, and adds the X8 to A8 copy between system surfaces with each setting, all 585 pixels. New coverage the older test does not catch: a filtered equal-size copy that writes nothing, and a system-surface copy that loses alpha; each fails only the new test. Limits: offline only; the new checks are inside the D3D9 HAL build, so only the HAL=1 sweep runs them; no control was run for the unfiltered video copy or for a write outside the rectangle. The rest is on #332. Default builds are unaffected. No catalog status change.
## D3D10/11 bound-cube rule, two cube slots · OFFLINE test and note, for #314 (rest of #293; card #314, merge `fbcfa67d`): no case of test_umd_draw declared two cube slots. The test now declares cubes at pixel t0 and t127 and binds a view at one alone, then the other (both draws must drop), then neither (the draw goes out). The new test catches both lane revert controls, which the old test missed: looking only at the first declared cube slot, and dropping only when every declared slot is bound. The card's done-when, a readback on a real guest, is not met; the rest is on #331. Limits: offline with a mock renderer; nothing ran on a GPU, a guest or Windows; the cube slots are set up by hand, not compiled; when neither slot is bound, the test does not check that the second slot is removed from the packet. The user-mode driver is unchanged; default builds are unaffected. No catalog status change.
## D3D10/11 anisotropic sampling of one A8 or R8 view · NATIVE, first piece of #302 (rest of #278; card #302, merge `e6859351`): default builds ARE affected: the user-mode driver and miniport now admit these draws with no switch. A draw with an anisotropic sampler whose pixel stage binds one native A8_UNORM or R8_UNORM view and no other is admitted instead of silently dropped. On c04 (16:55:10 to 16:59:12, trial from fee1b0ee plus the change, one boot, one run): all 16 anisotropic A8 and R8 pictures are drawn. In the stored channel only, each equals the vGPU's RGBA8 twin (largest difference 0). Bilinear and trilinear are within 2 of WARP, and copies are exact. This does not show the anisotropic output is correct: it differs from WARP by up to 34 levels, exactly as RGBA8 does, and why was not examined; #325 must resolve this. Guest: three starts including one early shutdown; 0 Xid, control 16:25 shows Xid 31; the exe hash taken in the guest matches. Limits: one boot and one run; MaxAnisotropy 2, 4, 8 and 16 on 64x64 clamp sources only; no BGRA8 guest test. No catalog status change.
## D3D11 feature level 11_0 requirements, default feature bits · NOTE ONLY, for #304 (rest of #281; card #304, merge `31b02ecf`): in Makefile default builds the default miniport sets 18 feature bits. Only four of them depend on a build switch (three switches default to on), and the query function sets the other 14 with no condition. The format columns with no hardware requirement on the Microsoft page are 1-bit mono filtering, output merger logic op and tiled resources. Limits: the bit counts are for Makefile default builds of this code version; which switches release or trial packages use was not checked (#321); offline only, nothing ran on a GPU, guest or Windows. Note only; default builds are unaffected. The rest is on #320 and #321. No catalog status change.
## Screen stream capture check and launch builder · OFFLINE, first piece of #305 (rest of #288; card #305, merge `f1da9788`): tested on the build machine only, not yet included by the miniport. The new file osvgpu_wddm_capture_launch.inc adds osvgpu_capture_check, which takes the surface as the miniport records it and the caller's picture, and refuses what the capture programs cannot take, and a launch builder that places the source, picture and parameters in the programs' carried slots. test_capture_program covers 35 refused surfaces and pictures, 14 refused launches, and 603 layouts whose pictures equal nvenc_in_tile_bgra. No miniport source includes the new file, so default builds are unaffected; the default, GPUMMU=1 and HAL=1 miniport builds differ only in their time stamp. Limits: no GPU and no guest; the shader tests ran the SPIR-V in an interpreter, not the compiled GPU code; the channel and the encoder buffer layout are unverified; the test checks that nothing is written for only 31 of the 35 refusals. The rest is on #324. No catalog status change.
## D3D11 sRGB filter precision, note only, for #311 (items 1 and 3 of #283; card #311, merge `aba99e54`): item 1, whether Direct3D allows the vGPU's blended results, is recorded as undecidable from what was read, with a list of what was and was not read. Item 3, the vendor-driver comparison, is closed by coordinator decision as impossible here: there is no Windows install with NVIDIA's driver, and the GPU is passed through. That the 0.6 ULP tolerance gives no weight allowance at these coordinates is a reading of spec 3.2.4.1 with 3.1.2; it is not a statement in the spec. Limits: not read: the rest of the specification, four of the seven spreadsheets, and the reference rasterizer; no guest ran. Note only; default builds are unaffected. No catalog status change.
## D3D10/11 uploads, CPU access after an UpdateSubresource lock · OFFLINE, first piece of #300 (rest of #275; card #300, merge `cb540a81`): active in default builds (user-mode driver code, no build switch). After a successful UpdateSubresource lock, until the GPU is given the resource again, a DEFAULT resource on the driver's own pages (not shared, opened, presentable or primary) is treated as CPU-owned: later updates write through the driver's pointer without LockCb (lock-path textures, pitch and block-linear, and non-renamable DEFAULT buffers); CPU copies into it take no lock, and CPU copies from it read through the pointer; a ring-format texture whose update fell to the lock gets direct writes. Nothing changes with OSVGPU_DIRECT_UPLOAD=0, and no Map is affected. Limits: nothing ran on a GPU; first piece, one case; eight submission paths are not pinned by any test if they stop re-marking a resource (copy source and destination, clear RTV and DSV, SPIR-V target and vertices, Present source and destination); a CPU copy from a texture the GPU wrote after an update now skips the lock, and that is untested. The rest is on #317. No catalog status change.
## D3D11 vertex-shader BC reads, native · FAIL, 9 checks, for #310 (card #310, merge `542a752c`): on c04 (trial 2026.11.30.6416 from 25d6f4a6, one boot), test_d3d11_default_sampler --vertex-bc printed FAIL with 9 checks failed. In all 12 rows the vGPU's vertex-shader and pixel-shader pictures are identical. RGBA8 is within 1 of WARP; BC1_UNORM, BC1_UNORM_SRGB and BC3_UNORM differ from WARP by 5 or 6. This is not a pass and not a driver fix. Whether the difference is within Direct3D's BC decode tolerance is open on #327. Guest: three starts, 17:06:07 to 17:10:17 (the first shut itself down after about 2 to 3 s); journalctl -k 0 Xid (control 16:25 shows Xid 31); the exe hash was taken in the guest and matches. Limits: one run, slot t0 only, vs_4_0 only, with a sampler bound for Load; the trial driver was built from 25d6f4a6 and lacks the #296 and #301 miniport code. Test and note only; default builds are unaffected. No catalog status change.
## D3D9 HAL surface copies with a locked level · OFFLINE test and note, first piece of #289 (rest of #266; card #289, merge `4fbbe85a`): test_umd_d3d9_context (HAL=1 only) pins current behaviour when a level of the source or destination is locked: the copy returns the lock's status, and the levels above it are already written. Of the lane's five driver reverts, only two are new coverage: ignoring a failed lock on the source, and continuing after an error in a same-size copy; the older tests already catch the other three. Limits: mock callbacks only, no guest; whether d3d9.dll ever sends a copy while a level is locked was not examined; the cases record current behaviour, not requirements. Test and note only; default builds are unaffected. The rest is on #319. No catalog status change.
## KMD ramfb display, cached-copy interval · OFFLINE test gap fix, for #306 (rest of #290; card #306, merge `da1a73f3`): the test now catches a driver that times from the wrong point. The idle-check case gives the first copy 30 ms per clock read and asserts last_us == 30000, so since_cached_us is counted from the cached copy's end (70,000 us in the entry; counted from its start it would be 100 ms). The revert control, cached_end = begin, passes the old test and fails the new one. Limits: offline only, no guest ran; the other end of the interval is not tested (a driver that measures to the end of the check, instead of its start, still passes); removing the updates to the copy-time maximum or either total also still passes both tests. Those and the native items are on #323. Test and note only; no driver change; default builds are unaffected. No catalog status change.
## KMD tessellation draw command · OFFLINE, for #301 (from #280; card #301, merge `efcfd884`): a miniport Render command for one tessellation draw (OSVGPU_WDDM_COMMAND_TESSELLATION_DRAW, 52) validates the draw as a triangle-list copy and encodes it with the existing encoder, behind OSVGPU_INTERNAL_TESSELLATION_DRAW=1, off by default. Default build: the command is refused and nothing is written; the default miniport differs only in render_draw. With the switch on, the replay's valid command gives 2640 DMA bytes identical to the encoder's output, and 84 malformed commands are refused with nothing written. Limits: offline only; nothing sends the command yet and nothing ran on a GPU; the hull and domain images are not checked against the command (#318, to settle before any guest use); the replay's shader header words are made to satisfy the checks, not compiled; with the switch on, render_draw's stack frame is 8,680 bytes, against 6,808 by default. Default builds are unaffected by the command. No catalog status change.
## D3D9 HAL level-source copy in the miniport · OFFLINE, first piece of #296 (rest of #273; card #296, merge `e89037de`): behind OSVGPU_INTERNAL_D3D9_HAL=1, a longer COPY_COLOR_LEVEL packet (osvgpu_wddm_level_source_copy) names a source level of a linear B8G8R8A8 Direct3D 9 chain. The miniport works out that level's place from its own record of the allocation and refuses a level outside the allocation, a pitch that is not the chain's, primary, standard or RGBA8 sources, and a rectangle past the level. The replay now refuses 13 bad requests, including an allocation that ends before level 4 starts. It reports OSVGPU_UMD_FEATURE3_LINEAR_LEVEL_SOURCE. Limits: offline only, with no GPU, guest or Windows run; no user-mode code sends the packet yet, so the pixels such a copy reads are unknown; the miniport does not know the chain's level count; a mip filter is still refused. Default builds are unaffected (the code is compiled out; the default miniport differs only in its time stamp). The rest is on #312. No catalog status change.
## D3D9 trial desktops without a task bar · NATIVE NOTE, for #298 (card #298, merge `04c6edc5`): on c03 the task bar was missing only in the boot with the DDI file trace folder (OSVGPU_DDI_TRACE=1 plus C:\ProgramData\osvgpu\trace, D3D9 HAL switch off): not drawn at 16 s or 68 s after desktop up, back at 149 s. At 79 s Shell_TrayWnd was visible with its tray and Start children at zero width. With the same driver and no folder the bar showed at 17 s; the base, default and HAL=1 builds drew it by 65 to 67 s. The two pictures without the bar are byte-identical, so the pictures alone do not rule out a frozen screen. The task bar was late, not missing, in that setup; the delay is not established as caused by the file trace: it rests on one boot with the folder against one without, and the cause was not measured. Journal: 0 Xid in every start window; control 16:25 shows Xid 31. Limits: each setup booted once, not repeated; no D3D9 test ran; the build with both switches (6331) never booted; there are no early pictures for the release, default and HAL boots; trace log contents were not saved; #269's black strip was not reproduced. Remaining work is on #322. Notes only; default builds are unaffected. No catalog status change.
## D3D9 HAL specular with no texture bound · OFFLINE, first piece of #292 (rest of #268; card #292, merge `f432a58d`): with no texture bound, a stage that reads the second colour draws through the combiner where the combiner can make the draw, and otherwise falls back to the plain diffuse draw, as on the base, for more than 819 vertices (682 with an alpha test), or a vertex that does not hold the second colour; refused past 2048 (1365) as before. So what such a draw shows depends on its vertex count; splitting is on #308. Vertices without a diffuse colour use white where the combiner draws them. With the specular add on, or a texture bound, a second colour past the stride now returns E_INVALIDARG instead of D3DERR_NOTAVAILABLE. Untextured, the draws this card newly covers were refused before for such a vertex; a combiner stage that did not need the second colour already drew them with white. The reviewer's 40,000-draw comparison found no draw that succeeded on the base and fails now. Limits: offline only; nothing drawn by a GPU or guest; no Microsoft D3D9 (the comparison renderer is wined3d); mock runtime, so an allocation or program-build failure for the new combiner programs was not exercised and could still fail a draw that succeeds today; the add-on alpha difference is left open. Default builds are unaffected. No catalog status change.
## D3D11 BC border pictures, checked pixel by pixel · NATIVE NOTE, for #299 (rest of #259; card #299, merge `21e2424d`): on c01 (trial 2026.11.30.6142 from d2b130e9 plus the test change, default switches, one test run) the three #156 border cases give the same counts as #195 (90, 256 and 136 pixels differing, at most 2). Findings: the BC3 orange point case is a permitted decode difference: all 256 differing pixels show each side's own decoded texel, and all 16 decoded texels on both sides are inside the D3D11.3 19.5.2 limits. The two linear cases (BC1 orange linear, BC3 orange linear) are allowed only on a stated reading of a filtering rule that gives no number: each side is under 1 code from exact bilinear filtering of its own texels plus the border colour. On the stricter 0.6-code output-conversion limit they would not be shown allowed, nor shown to violate. For these two, each side's own distance from its reference (decode readout, filtering and output conversion, not separated) is the rest of the difference of 2. Guest evidence: one run on c01, three starts including one early shutdown; journalctl -k 16:36:13 to 16:40:11: 0 Xid (control 16:25 shows Xid 31). Limits: one run, one block (four-colour and eight-alpha modes), one geometry and one border colour; the trial is older than the patch base and was not rerun; the two sRGB differences (28 and 2 pixels) are unexamined. Test mode and note only; no driver change; default builds are unaffected. No catalog status change.
## D3D11 device table, feature level 10 stubs · OFFLINE, first piece of #277 (rest of #253; card #277, merge `e8f93057`): behind the default-off OSVGPU_INTERNAL_D3D11_DDI switch, stubs fill the 44 empty D3D11 device-table slots, each only if still empty, refusing or answering quietly as its table row says. Compute and raw/structured buffers do not become reachable, and with the switch on GetSupportedVersions still offers 10.0 and 10.1 only. Limits: offline only; no Windows runtime has used the table; CalcPrivateShaderSize still refuses compute with (SIZE_T)-1 and no error; the pixel, vertex and geometry SetShaderWithIfaces stubs reject any real shader, a risk for the #316 guest run; the other 106 callbacks are not audited for a D3D11 runtime. Compute shaders have no size query among these stubs: Microsoft's CreateComputeShader page says the runtime sizes one with CalcPrivateShaderSize, and that slot still holds the 10.x query. Default builds are unaffected. No catalog status change.
## GPU VA mapping, lost or changed map reply · OFFLINE, for #274 (rest of #247; card #274, merge `675c9763`): with GPUMMU=1, for a changed host address, the map is marked as left mapped, so closing the space no longer frees the virtual memory object under it. For a lost reply the object is kept with or without the patch; the patch changes only close's return code, from device not ready to protocol error. The rule fires on that status, which covers a changed address, a lost reply, and a reply that is invalid or cannot be acknowledged. With a built channel, a lost reply leaves the channel unfreed and does not reach address-space cleanup. test-wddm-gpuva-host covers the lost-reply close. Limits: offline only; no real host behaviour reproduced; what the host does when the virtual memory object is freed with a mapping left is not established; no test runs teardown for either case. Default builds are unaffected (GPUMMU=1 only). No catalog status change.
## GPU VA drain wait, aperture over-commit · OFFLINE, first piece of #295 (rest of #272; card #295, merge `5b2a9a74`): test-wddm-virtual now runs the two held-head cases never run before: the packet ahead finishing during the wait (the wait ends after 3 sleeps, counted, no give-up), and a resetting queue with a packet behind the held head (0 sleeps, a third give-up, the packet still queued). It fixes neither of #272's two give-ups, which are still asserted. Limits: offline only; when the wait gives up the caller is not told, and by the code the memory can be freed while the packet is still queued (except for D16 and resolve pins); the resetting-queue case is set by hand, with no real reset and no second thread; whether a held packet later reaches the GPU was not checked. The rest, including the give-up paths, is on #313. Tests and note only; default builds are unaffected. No catalog status change.
## D3D10/11 TextureCube draws with empty slots · NATIVE, for #293 (rest of #271; card #293, merge `8605bf01`): a draw whose pixel shader samples a TextureCube is no longer dropped when every cube slot it uses is empty; with a view bound in any of them it is still dropped. On c04 (trial 2026.11.30.6414, one boot, one run each on the vGPU and WARP) the vGPU drew 18 of WARP's 21 empty-slot cases with identical lines, including the three empty-cube Sample cases (linear, anisotropic, white border); all drawn pictures are zero. Still refused: the TextureCube size query and both Texture1D shaders. Limits: one trial boot, one run each; no bound cube was tried on a guest; the offline test marks the cube slots by hand; the trial lacked #290 and #294. Test gap: no case uses two cube slots, and two broken versions of the rule still pass (on #314). Rest on #314. Default builds are affected (no switch). No catalog status change.
## D3D9 FLIPEX, A8R8G8B8 windowed flip chain · NATIVE, first piece for #297 (rest of #269; card #297, merge `6a5a3178`): on c01 (trial 2026.11.30.6141, HAL=1 only), the test_d3d9_window_ops flipex-argb step passed, as did flipex (X8R8G8B8, the control) and ex; all three steps PASS with 0 wrong pixels. flipex-argb and its control each made six destination-less presents per run, all waiting successfully. DWM requested its format-88 view in three views (six SrvAsk lines). Limits: it resolves none of #269's three limits; it covers a windowed A8R8G8B8 chain with alpha fixed at 255; one traced boot with one 320x240 windowed case; the guest ran an older kernel version; full screen, timing, statistics, other applications and what the miniport receives are untested (#315). Default builds are unaffected. No catalog status change.
## D3D10/11 vertex-shader reads of one-level BC1 and BC3 · OFFLINE, first piece of #294 (rest of #259; card #294, merge `1bb5f211`): a draw whose vertex shader reads a one-level linear BC1_UNORM, BC1_UNORM_SRGB or BC3_UNORM view is now admitted, with no sampler or an ordinary one; the UMD, the shared validator (texture.h) and the miniport change together. Nothing is newly refused. Default builds are affected, with no switch: these draws now reach the miniport and GPU instead of being dropped by the UMD. Safety: a new guard keeps the BC3 trace from reading an unbound pixel slot's unchecked allocation index in the kernel; removing it fails a test. Limits: nothing ran on a guest or GPU, so the returned pixels are unknown until #310; BC3_UNORM_SRGB, mip chains, tiled textures, anisotropic and comparison samplers, and the resource LOD clamp stay refused on vertex shaders; the miniport was tested only with no sampler or one point sampler; simulated resources and small textures only. Mip chains are on #309. No catalog status change.
## D3D11 sRGB filter precision, texture-header and sampler field test · NATIVE NOTE, item 2 of #283 (rest of #252; card #283, merge `ac091624`): on c03, trials 6325 (baseline), 6326 (with the header and sampler fields Mesa NVK sets and we leave zero) and 6327 (positive control). 0 of 34,816 vGPU readings differ between baseline and the added fields; the control (width halved, point sampling) changed 30,158, so both the header and the sampler path reach the GPU. #252's analysis applies as is: fp16 readings taken as round-toward-zero; with exact k/16 filter weights 1,693 and 121 vGPU blends are outside, WARP none; with a ±0.6/256 weight error, which nobody has shown the spec allows, 500 and 24; the blends remain "not shown to be within tolerance". Limits: one run per trial; the fields were set together, so none is shown individually, and nothing shows that any added field can change a reading in any setup; only a pitch-linear one-level texture with non-anisotropic point and linear clamp samplers (no block-linear, mips, anisotropic or mip filtering); the Mesa comparison is by source and the guest descriptor was not read back; no guest-side hash of the test exe; health was read in the three trial boots only. Items 1 and 3 remain open (#311). Note only; default builds are unaffected. No catalog status change.
## KMD ramfb display, idle checks that differ · NATIVE, first piece for #290 (card #290, merge `557a091b`): the miniport now logs what a differing idle check differs in (registry value `PostDisplayCheckDiffTrace`, 16 entries, 656 bytes). On c04 (trial 2026.11.30.6413, one boot) no idle check differed: 9, 13 and 14 checks, 0 differing, so this does not yet say what differs. Journal: 61 kernel lines, 0 Xid. Limits: it resolves none of #237's limits ("no flips" only in the measured windows, VNC sampling, the idle checks' timing); one guest boot, no GPU-MMU guest run, and the trial is older than the patch's base. Default builds are affected: a second scan of changed rows during idle checks and one more registry value, cost unmeasured. The rest is on #306. No catalog status change.
## D3D10/11 4x depth and stencil, BGRA8 and RGBA8, native · NATIVE, for #291 (card #291, merge `d31dc55c`): first GPU run of the 4x stencil path, on c01 (trial 6140 with `OSVGPU_INTERNAL_RGBA8_4X=1`). In each format the vGPU's 360 texels match WARP (270 from the six 4x cases, 90 from two single-sample checks); all four runs exit 0. Limits: WARP used the standard 4x sample pattern and the vGPU quality 0, so sample positions were not compared; each case ran once at 9x5 with D24S8; stencil only with depth testing off, no oversized stencil draw; it needs both the build switch and the per-process opt-in; the trial source is older than the patch's base. The rest is on #307. Default builds are unaffected. No catalog status change.
## Direct3D feature level 11_0 requirements checked against the tree, note only, for #281 (card #281, merge `752eb21f`): Direct3D feature level 11_0 requirements checked against the tree (#281, rest of #254, FIRST PIECE), NOTE ONLY, merge `752eb21f`. Checked against two Microsoft pages fetched 2026-12-01: 'Direct3D feature levels' and 'Format support for Direct3D feature level 11.0 hardware'. The first page CONTRADICTS ITSELF at 11_0: its two tables differ only in target-independent rasterization (Yes in the Direct3D 11 table, No in the other) and shader model (5.0 against 5.1). The note USES THE DIRECT3D 11 TABLE. The driver reports WDDM 2.9. LIMITS: first piece; the rest is on #304; ONLY THE DRIVER'S SIZE CHECK WAS MEASURED, nothing was created or drawn; the 'met' rows and the geometry-shader claim come from READING THE CODE; MEASURED AT 324de49f AND NOT REPEATED ON TODAY'S MAIN; NOT MEASURED: the format page's 'Format Support' (103 formats required) and 'Other Multisample Count RT' (1) columns, plus 1-bit mono filtering and tiled resources. Note only; DEFAULT BUILDS ARE UNAFFECTED. No catalog status change.
## D3D11 device table in CreateDevice, behind OSVGPU_INTERNAL_D3D11_DDI, offline, for #284 (card #284, merge `1e597b6a`): D3D11 device table built in CreateDevice, behind the default-off OSVGPU_INTERNAL_D3D11_DDI (#284, v2), offline, merge `1e597b6a`. With the switch on, CreateDevice builds and selects the D3D11 table for the 11.0 interface (the Vista build of 11.0 and 11.1 stay refused). test_umd_d3d11_table (487 checks, a new sweep run: 38 now) lists all 150 slots and fails if the set of empty ones changes. test_umd_draw's --dxgi-flip-table case now passes core callbacks, so a switch-off build that admits 11.0 fails it. DEFAULT BUILDS ARE UNAFFECTED: the switch is off, and FEATURE LEVEL 11_0 IS NOT REPORTED either way. LIMITS: 44 OF THE 150 SLOTS ARE EMPTY; NO WINDOWS RUNTIME OR GUEST HAS HAD THE TABLE; THE FILLED SLOTS' BEHAVIOUR IS NOT AUDITED against what an 11.0 runtime expects; each empty slot needs a stub or a guest check before a version is offered (#282). No catalog status change.
## D3D10/11 UpdateSubresource with a short pitch, native on c03, for #276 (card #276, merge `eda2b31c`): UpdateSubresource with a source pitch shorter than a row (#276, rest of #249), native on c03, one run per driver. DEFAULT BUILDS ARE AFFECTED: the D3D10/11 UMD now accepts short-pitch UpdateSubresource (the update paths take any pitch for two or more rows, as D3D11.3 section 5.5 allows, instead of refusing, which removed the device). Results: WARP passed all 36 cases and the vGPU passed all 30 non-BC1 cases. The old driver removed the device on all 16 comparable short-pitch cases. The offline out-of-bounds audit (exact-size buffers next to protected memory) found no fault, including through the upload ring. LIMITS: NO BC1 UPDATE RAN ON A GUEST, so neither its bytes nor the device state afterward was checked; NEITHER v1 NOR THE FINAL VERSION RAN ON A GUEST; ONLY THE LARGEST MIP LEVEL was updated and checked on the guest; ONE RUN PER DRIVER; NO TEST SENDS A SHORT PITCH THROUGH THE UPLOAD RING (the reviewer's offline probe of that path passed). No catalog status change.
## NVENC BGRA/BGRX-to-NV12 conversion programs, offline, first piece, for #288 (card #288, merge `928ebaab`): NVENC BGRA/BGRX-to-NV12 conversion programs (#288, rest of #261), FIRST PIECE, OFFLINE, merge `928ebaab`. Compiled GPU code for two BGRA/BGRX-to-NV12 conversion programs (BT.709 video range, the encoder's layout) is carried in a new KMD source file, src/kmd/osvgpu_wddm_capture_native.inc, that NO DRIVER CODE INCLUDES YET. test_capture_program_compile checks the carried code, size, registers, workgroup and slots against the tree's own compiler, as a new UMD sweep run (36 to 37). THIS ADDS NO SCREEN-CAPTURE PATH: capture from the primary surface is on #305. LIMITS: OFFLINE ONLY; THE COMPILED CODE HAS NEVER RUN ON A GPU; #261's limits remain (the CPU writes every picture; no live desktop test); INCLUDING THE FILE IN THE MINIPORT HAS NOT BEEN TRIED; the test does NOT COMPARE the compiler's call-stack size, constants or flags (noted for #305); the generated file must be regenerated with --write when the compiler or the conversion code changes, or the sweep fails. #288's 'Done when' is NOT MET. DEFAULT BUILDS ARE UNAFFECTED. No catalog status change.
## D3D9 FLIPEX present with no destination, native on c01, behind HAL=1, for #269 (card #269, merge `62f979e1`): D3D9 FLIPEX present with no destination (#269, rest of #241), native on c01, trials 2026.11.30.6136 (without the view) and 6137 (with it), behind OSVGPU_INTERNAL_D3D9_HAL=1 (off by default). A FLIPEX Present1 with no destination is sent to pfnPresentCb after waiting for the back buffer, and a second (BGRX8) view of the flip back buffer is admitted, in the UMD and the shared view rule. On 6137, flipex PASSES through pfnPresentCb, and DWM asked for that view three times, all accepted. On 6136 (no view) 7 presents had no destination (6137: 6), and DWM CRASHED after a refused view. DWM asked for 3 views of three 320x240 buffers. LIMITS: ONE RUN PER TRIAL, with one windowed flip chain, including the link between the missing view and DWM's crashes (the refusal before each crash, and the single run with the fix); WHETHER THE ADDED WAIT MATTERED IS NOT SHOWN; NO OFFLINE REPLAY OF THE MINIPORT ACCEPTING THE NEW VIEW; 6136's POST-FLIPEX PICTURE IS COMPLETELY BLACK. The rest is on #297 and #298. Default builds are UNAFFECTED. No catalog status change.
## A8/R8 short-pitch mip chains with #248 and #249 together, native on c01, for #287 (card #287, merge `3a8a4ae4`): A8/R8 short-pitch mip chains with #248 and #249 together, native on c01, trial 2026.11.30.6139 from eb1ca357 (contains both; source recorded automatically). Every test_d3d11_one_row_pitch case line matches WARP (32 in Direct3D 11, 30 in Direct3D 10). All six short-pitch cases, A8 and R8 included, are CREATED AND READ BACK with no differing bytes, and both adapters refuse the same cases. Note only; DEFAULT BUILDS ARE UNAFFECTED. LIMITS: ONE COUNTED BOOT, each program once; ONE MIP LEVEL ONE BYTE SHORT per case; CREATION AND READ-BACK ONLY, NOT SAMPLING; THE GUEST'S COPY OF THE PROGRAM WAS NOT HASHED, though rebuilds match; THERE WERE THREE STARTS, and the first shut itself off. No catalog status change.
## Filtered sampling of A8/R8 mip chains, native on c01, for #278 (card #278, merge `6964477d`): Filtered sampling of A8/R8 mip chains (#278, rest of #248), native on c01, trial 2026.11.30.6138 (built from 6db44646; automatic source record). Test and note only; DEFAULT BUILDS ARE UNAFFECTED. Bilinear and trilinear filtering are within 2 of WARP in all 16 cases, and the copy tests match WARP exactly (0 of 15,018 bytes per format). The margin of 2 shows closeness to WARP, NOT SPEC CONFORMANCE. OPEN DEFECT (#302): with a 4x ANISOTROPIC sampler all 576 pixels stay UNDRAWN: the sampler and textures are created and the DRAW IS SILENTLY DROPPED. This is an open defect, not a declined feature. LIMITS: ONE TEXTURE SIZE (64x64), clamp edge mode, anisotropy 4 and ps_4_0 only; no anisotropic RGBA8 comparison; THE GUEST PICTURES WERE NOT SAVED; THE TRIAL WAS BUILT FROM AN OLDER src (6db44646) THAN THE PATCH'S BASE; THE GUEST TEST PROGRAMS CANNOT BE TIED TO SOURCE BY HASH. Each run had three starts: one early stop, one install, one test boot. The rest is on #302. No catalog status change.
## GPU VA drain wait tests, offline, for #272 (card #272, merge `9dfe7a5c`): GPU VA drain tests, first piece of #272 (rest of #245), tests and note only, offline, merge `9dfe7a5c`. test-wddm-virtual now runs the REAL DRAIN WAIT before a free on a held virtual head (none for the held packet alone; with a packet behind it, 2 s and a give-up; a give-up at once on the terminal queue). A SLEEP CAP (10,000 sleeps) makes a broken wait fail the replay instead of hang. It builds and passes with OSVGPU_DIAGNOSTIC_VA_DRAIN_TAG off and on (v1 broke the switch-on build). LIMITS: OFFLINE ONLY. The test RECORDS the two give-up-with-queued-work cases but does NOT FIX them (they move to #295). That the caller then frees is READ FROM THE CODE. A retirement during the wait and a resetting queue with a held head are NOT COVERED. Tests and note only; DEFAULT BUILDS ARE UNAFFECTED. No catalog status change.
## BGRX8 mip-chain uploads through the ring, guest comparison with WARP, native on c04, for #275 (card #275, merge `ca093dfc`): Guest comparison with WARP of BGRX8 mip-chain uploads through the ring (#275), native on c04, trial 2026.11.30.6412 (default switches), test_d3d11_mip_upload --bgrx (test and note only). All 15 GPU draws match WARP: 0 of 3,925,318 pixels differ. The 14 judged writes did not wait (0.08 to 1.28 ms calls under 132.8 to 139.0 ms of queued work; the shared BGRA8 control waited). The install and measure pair ran twice because the first session's test model expected the wrong colours for BGRX8 (WARP failed the same draws; vGPU and WARP differed in 0 pixels). LIMITS: ONE PASSING BOOT; RING USE IS JUDGED FROM TIMING ALONE; NO COMPARISON WAS RUN WITHOUT THE RING CHANGES; the first-pixel order check shows NOTHING ABOUT ORDER for the three partial updates; the UNUSED FOURTH BYTE WAS NOT READ BACK. The rest is on #300. DEFAULT BUILDS ARE UNAFFECTED. No catalog status change.
## D3D10/11 IMMUTABLE BC1_UNORM, offline, for #259 (card #259, merge `eb1ca357`): IMMUTABLE BC1_UNORM on the typed upload route (#259, first piece, v2), offline, merge `eb1ca357`. DEFAULT BUILDS ARE AFFECTED: exactly ONE CASE IS NEWLY ADMITTED out of 737,280 input combinations the reviewer probed: an IMMUTABLE BC1_UNORM 2D texture with one level and one layer, shader-resource bind only, no map flags, with initial data, no MiscFlags, one sample with quality 0 and no primary description. Nothing is newly refused. IMMUTABLE BC1_UNORM_SRGB stays refused (a test pins it). LIMITS: OFFLINE ONLY; NOTHING SHOWS THE WINDOWS RUNTIME REACHES THIS PATH; NO DRAW TEST USES AN IMMUTABLE TEXTURE. Mip chains and vertex-shader sampling are on #294; the three BC border cases (differences of 2 from WARP) are on #299. #259's 'Done when' is NOT MET. No catalog status change.
## KMD GPU-MMU desktop complete, native on c03, for #270 (card #270, merge `a7e32844`): GPU-MMU desktop complete (#270, rest of #240): DxgkDdiCreateAllocation marks allocations AccessedPhysically (allocation flag bit 15), so VidMm maps them into the aperture. One statement, compiled ONLY IN GPU-MMU BUILDS (OSVGPU_INTERNAL_GPUMMU=1); DEFAULT BUILDS ARE UNAFFECTED (1 byte differs, the PE time stamp). Native on c03, trials 6322 (without the change) and 6323 (with it), sources recorded automatically. With the fix, the GPU-MMU desktop shows what the default build shows in the screenshots: wallpaper, three icons, task bar with clock and the test window's contents (above the task bar, 0 of 962,560 pixels differ from the release reference). Trial 6322 showed a black wallpaper, no icons and black window contents. The task-bar pixel differences are in the weather widget (590 pixels; both read -2 C Sunny, but only 6323 shows the weather icon) and the clock's minute (59 pixels). LIMITS: ONE COUNTED BOOT PER DRIVER, and THE FINAL TREE NEVER RAN ON A GUEST; THE MISSING SURFACES WERE NEVER IDENTIFIED, so the explanation is NOT PROVEN; NO OFFLINE REPLAY RUNS THE REAL ALLOCATION CODE WITH GPU-MMU ON; D3D12, FLIPS INCLUDING MPO, RESOLUTION CHANGES, SLEEP AND HEAVY MEMORY USE WERE NOT TESTED with the fix; THE UNFIXED BOOT STILL MADE SOME MAPPING CALLS (MapApertureSegment count 89 rising to 136), so it is NOT TRUE THAT NOTHING WAS MAPPED without the fix. No saved evidence shows the two trials' UMDs had identical code, though their source was the same. No catalog status change.
## D3D9 MAXMIPLEVEL levels on a guest, native on c02, HAL=1, for #273 (card #273, merge `15a6fc3c`): D3D9 MAXMIPLEVEL levels on a guest (#273), native on c02, HAL=1 trial 2026.11.30.6240, guest probe test_d3d9_max_mip_level (make d3d9-max-mip-level-test; NOT in make test). For DEFAULT-POOL textures Windows' d3d9 PASSES D3DSAMP_MAXMIPLEVEL THROUGH TO THE DRIVER, shown by the pixels plus the driver code, NOT BY A DRIVER CALL TRACE. All 50 judged cases passed, 37 of them at a smaller level. Point sampling exact; linear within 1. LIMITS: ONE COUNTED BOOT with HAL=1, and NO WARP OR OTHER REFERENCE ON THE GUEST (expected values are the probe's own); HOW SetLOD REACHES THE DRIVER IS UNKNOWN; dynamic, converted and compressed textures, and textures rewritten after drawing, were NOT TESTED at smaller levels; DRAWS THAT FILTER BETWEEN MIP LEVELS ARE STILL REFUSED (#296), so 'Done when' is not met. The queued Wine run used --adapter0, which the hand-in does not mention. Test, build rule and note only; DEFAULT BUILDS ARE UNAFFECTED. No catalog status change.
## D3D9 HAL D3DTA_SPECULAR as a stage argument, offline, for #268 (card #268, merge `9d99968d`): D3D9 HAL D3DTA_SPECULAR as a stage argument (#268), FIRST PIECE, behind OSVGPU_INTERNAL_D3D9_HAL=1 only (off by default), offline. A stage may read the vertex specular colour as an argument when a texture is bound and the vertex carries one D3DCOLOR second colour. TEMP and CONSTANT stay refused. Host combiner test: 6294 shaders, 0 failures. DEFAULT BUILDS ARE UNAFFECTED (the HAL=0 DLL differs only in the export timestamp). LIMITS: NOTHING WAS COMPARED WITH A GPU, MICROSOFT'S DIRECT3D 9 OR WINED3D, and nothing ran on a guest. No test for points or lines. NEITHER LANE TEST RUNS THE src/draw.c VALIDATOR. TEST GAP: accepting the TEMP or CONSTANT source (read as diffuse) would NOT BE CAUGHT by a test. The rest is on #292. No catalog status change.
## D3D10/11 4x MSAA, BGRA8 paired depth, offline software model, for #263 (card #263, merge `6e63e769`): D3D10/11 4x MSAA tests, BGRA8 paired depth (#263), first piece, TESTS AND NOTE ONLY, offline. The UMD sweep gains a BGRA8 run of the compiled 4x route (test_umd_draw --bgra8-4x-compiled, D3D10.1, its own process), so 4x D24S8 depth is paired with a BGRA8 target through the draw entry point (9 paired depth draws outside the sRGB pass). The plain test adds a non-D24 4x depth view the bind must refuse (D32_FLOAT, the bind's format check), and a direct format check for draws without depth. LIMITS: FIRST PIECE. EVERYTHING RAN ON A SOFTWARE MODEL: no GPU, guest or WARP comparison (that is #291). The model does NOT CHECK BGRA8 COLOUR VALUES when depth is in use. The BGRA8 test covers the D3D10.1 interface ONLY, NOT 10.0. A wrong-format draw was not unnoticed before: it already failed the test at the fixture's encoder call, and the new check names it at the route's format. The UMD sweep now has 36 runs. Default builds are UNAFFECTED. No catalog status change.
## D3D10/11 Texture3D lod with an empty slot, native on c02, for #271 (card #271, merge `bdd604e7`): D3D10/11 shader compiler, Texture3D CalculateLevelOfDetail (lod) with an empty slot (#271, rest of #244), native on c02, trial 2026.11.30.6239. CalculateLevelOfDetail (lod) on a Texture3D, whose slot is always empty, now compiles to zero like the other empty-volume reads instead of being refused and removing the device (no slot, sampler, packet index or size added; the SPIR-V path is still excluded). DEFAULT BUILDS ARE AFFECTED: shaders using lod on a Texture3D now compile instead of removing the device. Native result: the vGPU drew 15 cases, all zero and matching WARP, including the new Texture3D lod case. LIMITS: ONE COUNTED BOOT, ps_4_1 at feature level 10_1, nothing bound; the new case WAS NOT RUN ON A DRIVER WITHOUT THE CHANGE; ps_5_0 AND DEFERRED CONTEXTS WERE NOT TESTED; THE VGPU STILL DOES NOT DRAW 4 OF 19 CASES (one draw dropped, three shaders rejected) where WARP draws all 19. The compiler.h change is comment-only. The rest is on #293. No catalog status change.
## D3D11 feature level 11_0 survey, note only, for #254 (card #254, merge `a6bbe5c9`): D3D11 feature level 11_0 survey (#254), FIRST PIECE, NOTE ONLY: what the driver lacks to offer an FL 11_0 device (it offers only D3D10.x DDI versions). #254's goal, a default build that creates an 11_0 device, IS NOT MET; the rest is on #279 to #282 and #284 to #286. The source was read at f39034a5 and the cited line numbers are for that commit. LIMITS: test_umd_draw checks the UAV rejection but NOT THE DISCARDED COUNTS; that the 11.0 runtime would get the 10.0 device table comes FROM READING THE CODE; the survey's FL 11_0 list has NOT BEEN CHECKED AGAINST MICROSOFT'S DOCUMENTATION, and NOTHING RAN ON A GUEST. Default builds are UNAFFECTED. No catalog status change.
## D3D10/11 BC1_UNORM_SRGB at any pixel slot, native on c03, for #260 (card #260, merge `7ae5fa15`, 2026-12-01T15:32:55+02:00): D3D10/11 BC1_UNORM_SRGB sampled at any pixel slot (#260), native on c03, trial 2026.11.30.6321 (source recorded automatically). A linear sRGB view may be bound at any pixel-stage slot with any sampler or none (the tiled sRGB mip chain stays t0/s0 only); the UMD, the shared validator and the miniport all change. DEFAULT BUILDS ARE AFFECTED, with no switch: the miniport now refuses more for linear sRGB textures (vertex stage, written or unbound sRGB). Native result: all 15 checks match WARP exactly (5 cases, 0 of 64 channels differing each), and the largest sRGB decode difference is 0.479. LIMITS: one guest run, one texture block, its two endpoint colours, point sampling, feature level 10_0; FILTERING, MIPS AND REFUSED BINDINGS WERE NOT TRIED ON A GUEST; the UMD's own restriction on the tiled sRGB mip chain is NOT CAUGHT BY A UMD TEST (the shared validator's is); the FINAL DRIVER DID NOT RUN ON THE GUEST, though its driver lines match the tested build. No catalog status change. Native follow-up on c03 with trial 2026.12.2.1386 passed 15 checks. Each of the five cases had 0/64 differing channels against WARP. Coverage was limited to point-sampled endpoint colours.
## ramfb console picture against the guest's capture, native on c01, for #267 (card #267, merge `5246cd0e`): ramfb console picture against the guest's own capture (#267), native on c01, trial 2026.11.30.6135 from b11bfcaf (automatic source record). The console picture was RIGHT and Graphics.CopyFromScreen was WRONG: it lost every pixel of colour (13,11,12) (14,425 pixels; #161's 25 differing pixels are exactly these), while a GDI BitBlt capture equals the console picture in all 1,024,000 pixels at 1280x800. LIMITS: shown ONLY FOR THESE CAPTURES on our adapter at 1280x800 with this wallpaper; NOT TRIED on WARP, other adapters, resolutions or Windows versions; the cause was NOT EXAMINED. The lost pixels are black and transparent (0,0,0 with alpha 0), and NO CAPTURE INTO A PRE-FILLED BITMAP showed they were not written as zero. STILL PICTURES ONLY: nothing about tearing, flips or moving content. #237's limits are unchanged. Note only; DEFAULT BUILDS ARE UNAFFECTED. THE REST IS ON #290. No catalog status change.
## KMD VA drain tag diagnostics, native on c02, for #255 (card #255, merge `343fb762`): KMD VA drain diagnostics (#255), native on c02, trial 6238 with OSVGPU_DIAGNOSTIC_VA_DRAIN_TAG=1, no memory pressure. Behind OSVGPU_DIAGNOSTIC_VA_DRAIN_TAG (default 0), the miniport counts what the wait before a GPU address is freed was asked with (VaDrainTagTrace) and records power-state and stop calls. On the counted boot the wait was asked with real DMA numbers, and no free waited in the periods that were read. Searches per boot: counted boot, device Code 0, no minidump, MEMORY.DMP or bugcheck event (before the first reading and after the second), and no display or TDR event (after the second); application error events not searched. Second cold boot: the same searches after its reading, plus no application error event. LIMITS: 'no free waited' holds ONLY FOR THE PERIODS READ; FRAMES DURING SHUTDOWN ARE NOT COVERED; THE WAIT ITSELF HAS NEVER BEEN SEEN TO RUN ON A GUEST; 346 OF 635 CALLS CARRIED NO TAG, and the record cannot say why; which searches ran on which boot is as the note states; 'at most once a second' is NOT GUARANTEED under concurrent calls (an older copy can land last); ONE COUNTED BOOT. Default builds are UNAFFECTED (switch off). The memory-pressure ban stands. No catalog status change.
## D3D9 larger-chain UpdateTexture tests, offline, HAL=1 test builds, for #266 (card #266, merge `319e8783`): D3D9 HAL larger-chain UpdateTexture tests (#266, rest of #231's tests; first piece), merge `319e8783`, tests and note only, HAL=1 builds of the test only. UpdateTexture from the larger chain into an opened 32x4 surface must be refused with D3DERR_NOTAVAILABLE (pins the level-count fallback), and source rectangles past the right or bottom edge must be refused. The two mutations that survived #231's review now FAIL. The #231 note wording is corrected (only open_resource leaves the level count zero; which out-of-range values already failed before #231). LIMITS: OFFLINE ONLY; NOTHING RAN ON WINDOWS OR A GPU; NOBODY CHECKED WHETHER WINDOWS EVER MAKES THIS COPY INTO AN OPENED SURFACE. Default builds are UNAFFECTED. THE REST IS ON #289. No catalog status change.
## OpenedWrite trace, resolve into opened surfaces, offline, pinned down, for #262 (card #262, merge `aa9c9742`): OpenedWrite trace lines and the resolve copy into opened surfaces (#262, rest of #233), merge `aa9c9742` with wording commit `f1259e6f`. test_umd_opened_trace builds the UMD with OSVGPU_DDI_TRACE=1 (its own make rule; the UMD sweep now has 35 runs) and checks that an update, a copy and a DXGI Blt into an opened UMD, standard or primary surface each log one OpenedWrite line, and that a 4x resolve Blt into an opened surface writes only its own rows and logs its line. ResolveSubresource into an opened surface is refused (DXGI_ERROR_UNSUPPORTED), from the code and the reviewer's probe. The resolve behaviour is PINNED DOWN by the test, NOT CHANGED: NOTHING WAS FIXED. The only driver change is a comment. Default builds are unaffected. LIMITS: NO GUEST OR GPU RUN; it is NOT SHOWN that Windows ever asks for this resolve into an opened surface, or what other programs see; the trace line for a GPU-queued copy (last word 1) is UNTESTED; removing OpenResource's size check is NOT CAUGHT by a test; the routes #233 listed as unlogged stay unlogged. No catalog status change.
## NVENC test client, Enc.extInput, first piece, native on c04, for #261 (card #261, merge `fce62d4c`): NVENC test client, Enc.extInput (#261), FIRST PIECE: osvgpu-nvenc-test -x encodes from a picture buffer the client allocates and passes as Enc.extInput. Native on c04 with the RELEASE DRIVER (package 2026.11.30.6000, source 46ba44cd): four runs each decoded 60 of 60 frames, worst luma PSNR 46.33 dB at 1280x800 and 46.32 dB at 1920x1080. The normal and -x streams are byte-identical at each size. LIMITS: FIRST PIECE ONLY: THE CPU WRITES EVERY PICTURE, and there is NO SCREEN-CAPTURE PATH OR LIVE DESKTOP TEST yet. No speed or wider quality claim beyond these four runs. H.264, 8-bit, one frame in flight. The two shutdown events in the run are LIKELY CARRIED FROM THE b0004 BASE BUILD (inferred). Test client and note only; DEFAULT BUILDS ARE UNAFFECTED. THE REST IS ON #288. No catalog status change.
## D3D10/11 2D RGBA32F staging textures, native on c03, for #257 (card #257, merge `b11bfcaf`, 2026-12-01T15:13:20+02:00): D3D10/11 2D R32G32B32A32_FLOAT staging textures (#257), native on c03, trial 2026.11.30.6320, placed by hand at merge. DEFAULT BUILDS ARE AFFECTED: default builds can now create and read back 2D RGBA32F staging textures (with and without data, copies to and from, Map), and UpdateSubresource works on ordinary textures in this format, which was refused before. Native result: 49 guest checks pass, and all 12 vGPU reads match the expected bytes and WARP. LIMITS: by the code the copies run on the CPU through locks, so NO GPU COPY ENGINE WAS TESTED; NOTHING WAS DRAWN OR SAMPLED; the guest ran the PRE-#249 TREE (bc2b2066), NOT THE MERGED VERSION; the first start after the reset shut itself off and was retried. No catalog status change. Native follow-up on c03 with trial 2026.12.2.1386 passed 49 checks. All 12 vGPU reads matched WARP. Raw readback buffers were not retained.
## Native check for #215, GPU-MMU build, notes only, on c01, for #258 (card #258, merge `0124b179`): Native check for #215 (#258), NOTES ONLY, on c01, trial 2026.11.30.6134 with OSVGPU_INTERNAL_GPUMMU=1, one session, no memory pressure, no provoked fault. The GPU-MMU build boots and the desktop came up; the D3D11 test passed (PASS checks=43 failures=0, NOT RUN ON WARP in this session). The VA drain counters show no give-up in the trace readings up to 59 s after boot. LIMITS: GPU-MMU BUILDS ONLY, from a single session; DEFAULT BUILDS ARE UNAFFECTED. The console picture is INCOMPLETE apart from the taskbar (#270). NO VIRTUAL SUBMISSION IS RECORDED ON ANY GUEST: #167's one attempt to make a virtual context failed at D3DKMTCreateContextVirtual, and #182's later runs only mapped memory. #215's changed held-packet path NEVER RAN ON A GUEST, and NO DRAIN WAIT IS RECORDED ON ANY GUEST. The GPU VA host note's 'in its one run' wording is corrected. No catalog status change.
## D3D10/11 uploads, BGRX8 mip-chain levels, offline, for #250 (card #250, merge `4fabe3dd`, 2026-12-01T15:08:19+02:00): D3D10/11 uploads, first piece of #250 (offline, KMD and UMD): BGRX8 mip-chain levels go through the upload ring. The miniport reports the new feature bit OSVGPU_UMD_FEATURE3_BGRX_LEVEL_COPY (0x20000000; all 28 FEATURE3 bits unique, checked by test_wddm_adapter_bits.py) and takes a level copy into a BGRX8 UNORM chain that is neither standard nor primary; the UMD sends those levels through the ring. DEFAULT BUILDS ARE AFFECTED, with no switch. Offline tests: upload-ring cases and a c6 replay of the level copy, whose DMA bytes equal a BGRA8 level's. ORIGINAL OFFLINE LIMITS: NOTHING RAN ON A GPU OR GUEST; NO COMPARISON WITH WARP OR THE OLD LOCK-BASED UPLOAD; matching DMA bytes show the SAME ENGINE COMMANDS, NOT WHAT THE GPU STORES; the explicit sRGB check has no control of its own. From the code, #248 does not widen what this accepts (A8/R8 destinations are refused by format), not tested separately. THE GUEST COMPARISON IS ON #275. No catalog status change.

Native follow-up (#275), c04, trial 2026.11.30.6412, default switches. The BGRX8 UNORM chain comparison covered all 11 levels and a partial update, with zero wrong texels. Across #179 and #250, all 15 vGPU draws matched WARP (0 of 3,925,318 texels differed). The fourth byte was unmeasured. Ring use was inferred from timing. The retained linear-destination format-guard control passed at baseline (exit 0). Deleting the guard made it fail (exit 2) at the assertion for linear refusal 7. The exact historical invocation was not retained. The control was separate from the chain sRGB refusal and the native chain comparison.

## sRGB filter precision and round trip, native on c04, for #252 (card #252, merge `0547d628`): sRGB filter precision against the Direct3D 11.3 spec (#252, rest of #225), native on c04, trial 2026.11.30.6411, round-toward-zero readings (spec 3.2.2). A single texel's decode is within 3.2.3.7 (bound 0.4296). The sRGB round trip (19.1.2) is EXACT in one run: 0 of 1,024 bytes differ on the vGPU and WARP. WARP blends outside tolerance: NONE. The vGPU has 1,693 of 3,840 blends outside NEXT TO WHITE and 121 NEXT TO CODE 128, so blends are 'NOT SHOWN TO BE WITHIN TOLERANCE'. LIMITS: the blend counts assume filter weights of exactly k/16; with a +-0.6/256 weight error allowed they would be 500 and 24, and with +-1/256 they would be 174 and 0 (WARP 0 in every case), so the counts DO NOT MEASURE A PROVEN SPEC VIOLATION. --roundtrip only records: it exits 0 whatever the bytes and CANNOT CATCH A REGRESSION. The lane ran no UMD sweeps or HAL=1 replays (no driver change). The rest is on #283. Note and test program only; DEFAULT BUILDS ARE UNAFFECTED. No catalog status change.
## 1D staging textures, native on c01, for #256 (card #256, merge `fed453b5`): Native pass for #218 (#256), tests and note only, on c01, trial from fbf94263 (source in the automatic build record). A 1D R32G32B32A32_FLOAT texture's initial data reads back through a 1D staging texture equal to WARP in D3D11 and D3D10: all 55 checks pass on both the vGPU and WARP per runtime (40 byte comparisons with 0 wrong, and 15 creations). A read Map of a write-only 1D staging texture answers E_INVALIDARG on both. DEFAULT BUILDS UNAFFECTED. LIMITS: each program ran ONCE; the guest binaries could NOT BE REBUILT TO AN EXACT MATCH, and the new test program has NO BUILD RULE; 15 OF THE 55 CHECKS ONLY TEST CREATION; NO SHADER READS A 1D TEXTURE (#271); the tiled 1D layout, 1D arrays, smaller mips and other formats were NOT RUN ON A GUEST; the older pitch test exited 1 with failures unrelated to 1D (14 of 32 checks on the vGPU, 18 on WARP). No catalog status change.
## D3D10/11 A8 and R8 mip chains, native on c01, for #248 (card #248, merge `9f173742`): D3D10/11 A8_UNORM and R8_UNORM mip chains (#248), native on c01, trial 2026.11.30.6132 (source recorded automatically for the driver package). The vGPU matches WARP on 84 of 84 checks (--mips) and 43 of 43 (the one-row test); the A8 and R8 8x4 chains read back with 0 bytes different, as on WARP. DEFAULT BUILDS ARE AFFECTED, with no switch: the only newly accepted textures are A8 and R8 2D one-layer chains to sample or to stage. LIMITS: trial 6132 DID NOT INCLUDE #249, and the two have NOT RUN TOGETHER ON A GUEST; the guest test programs' hashes do NOT MATCH REBUILDS, and no build log was saved (the automatic source record covers only the driver package); linear and anisotropic filtering and the other cases the note lists were NOT RUN ON A GUEST; ARRAYS, RENDER-TARGET CHAINS AND GENERATED MIPS ARE STILL REFUSED (#278); one driver size check (texel_bytes guard) has NO TEST. The one-row test's FAIL in D3D10 also includes a BGRA8 control case WARP refuses, not only pitch 0. No catalog status change.
## KMD RpcFailureTrace under escape_mutex, offline, DEFAULT BUILDS AFFECTED, for #251 (card #251, merge `60aea795`): KMD RpcFailureTrace for failures under escape_mutex (#251), offline, DEFAULT BUILDS AFFECTED (no switch): each escape_mutex release now checks a flag and writes a waiting failure record to the registry. RpcFailureTrace is now also written for failures under escape_mutex (Render, Escape, context creation, engine reset): the record is kept in the adapter under rpc_mutex and written to the registry only at PASSIVE_LEVEL, right after rpc_mutex is released or from the new osvgpu_wddm_escape_unlock, which all 36 escape_mutex releases now use. Statuses, poisoning and retries are unchanged. make test now fails on any direct escape_mutex release in src/kmd. LIMITS: NO GUEST, GPU OR FORCED FAILURE; NO RECORD HAS REACHED A GUEST'S REGISTRY; no replay runs the real release helper from Render, Escape, context or reset; no test stops the driver with a record waiting; the record is in memory only until the release, so a CRASH BEFORE THEN LOSES IT; the test is single-threaded, so LOCKING MISTAKES AREN'T CAUGHT (two locking mutations and a guest-info mutation survive). THE FOLLOW-UP IS ON #234. No catalog status change.
## Notes, D3D10/11 feature level 10 compute inventory, for #253 (card #253, merge `a5f68d3a`): D3D10/11 feature level 10 compute inventory (#253), first piece, TEXT ONLY: what default builds need to offer Shader Model 4 raw and structured buffers and compute at FL10, with the cap. The runtime's refusal of these shaders, and the cap as its reason, is CONCLUDED, NOT TRACED. Refusal of raw or structured buffers and their views is NOT OBSERVED. NOTHING RAN ON WINDOWS OR A GPU; driver source read at 16409243. No code change; DEFAULT BUILDS ARE UNAFFECTED. THE REST IS ON #277. No catalog status change.
## D3D10/11 creation data, short SysMemPitch, native on c02, for #249 (card #249, merge `b74f61de`): D3D10/11 creation data with short SysMemPitch (#249), native on c02, trial 2026.11.30.6237, UMD-only change. DEFAULT BUILDS ARE AFFECTED: the D3D10/11 UMD now accepts short-pitch creation data it used to refuse. A multi-row subresource no longer needs a row-sized SysMemPitch; each creation upload reads only y*pitch to y*pitch + row bytes for the texture's real rows. Basis: D3D11.3 functional spec section 5.5 says pitches need only be non-negative integers, including zero (the first row is then replicated); applying that to creation data is the card's INTERPRETATION. Guest (c02, ONE BOOT): WARP created all six short-pitch cases and the vGPU FOUR; the two A8/R8 multi-level failures are #248's and fail even at a normal pitch. Each guest case shortened ONLY ONE MIP LEVEL by ONE BYTE. A ZERO PITCH WITH TWO OR MORE ROWS WAS TESTED OFFLINE ONLY. UpdateSubresource is unchanged (#276). The out-of-bounds audit was offline under Wine, with exact-size buffers ending at an unreadable page and no faults. No catalog status change.
## Test, virtual packet running for the free wait, offline, for #245 (card #245, merge `fbf94263`): Test only (#245, first piece from native-5 on Kimi K3): test-wddm-virtual gains virtual_running_counts (GPU-MMU builds of the test only). A virtual packet whose start succeeded counts as RUNNING for the free wait's predicate (osvgpu_wddm_dma_may_be_queued), so setting the never-started mark before the start check is caught. Placed by hand at merge after #247's changes to the same file, with its added and removed lines unchanged. With that bug put back, the new check fails at line 407 on the merged tree. LIMITS: OFFLINE ONLY; the test checks the wait's condition but does NOT RUN THE WAIT itself (the drain is not in the replay). The rest is on #272. Test only; DEFAULT BUILDS ARE UNAFFECTED. No catalog status change.
## D3D9 fixed-function, offline, for #242 (card #242, merge `2e3f6572`): D3D9 fixed-function follow-up to #172 (#242), tests and note only, offline: test_umd_d3d9_context gains a case with different colour and alpha sources, so passing the colour arguments as alpha now FAILS the HAL=1 mock test. A probe, test_d3d9_unbound_stage (NOT part of make test; prints values, asserts nothing), ran offline against WINED3D on Mesa llvmpipe: with stage 0's texture missing and stage 1 enabled, wined3d passes the diffuse colour on and runs stage 1, while our driver draws diffuse plus specular and ignores stage 1. LIMITS: the behaviour is from WINED3D, NOT MICROSOFT'S DIRECT3D 9: with stage 0's texture missing, wined3d runs stage 1 and our driver does not; which matches real D3D9 is UNCHECKED (#268). Clamping of the stage-1 plus specular sum is shown in wined3d only. NO GUEST OR GPU RUN, and the probe is not in make test. Default builds are unaffected (the driver change is a comment only). THE REST IS ON #268. No catalog status change.
## D3D9 HAL, one smaller mip level, offline, HAL build, for #246 (card #246, merge `0c14ca51`): D3D9 HAL, one smaller mip level (#246, first piece of #217): with D3DSAMP_MAXMIPLEVEL and NO mip filter, a draw samples ONE SMALLER LEVEL of a mip chain. The D3D9 HAL builds a level view; the shared validator checks it (flags 0, B8G8R8A8, level 0's pitch, level >= 1, count 1, inside the allocation, no wrap); a HAL build of the miniport accepts it on pixel slots. OFFLINE ONLY, HAL build. One smaller level with no mip filter; MIP FILTERING STILL REFUSED; NOTHING DRAWN ON A GPU. LIMITS: never run on a GPU; a HAL build of the KMD ACCEPTS THE NEW DRAW FROM ANY PROGRAM; a level that fits in an allocation's unused padding is allowed but reads only the caller's own memory; NOTHING SHOWS THAT WINDOWS' d3d9 PASSES D3DSAMP_MAXMIPLEVEL THROUGH. DEFAULT BUILDS DRAW NOTHING NEW (such a view is refused as NOT_SUPPORTED instead of INVALID_PARAMETER; the compiled miniport and UMD change). THE REST IS ON #273. No catalog status change.
## KMD GPU-MMU black console, native on c02, for #240 (card #240, merge `3636d3f9`): GPU-MMU black console fix (#240), BEHIND OSVGPU_INTERNAL_GPUMMU=1 ONLY (off by default), native on c02, trials 2026.11.30.6234 to 6236: a primary in segment 0 is no longer refused as a ramfb copy source, so THE CONSOLE SHOWS AGAIN on c02 (trial 6236). A display record (off by default) logs what stops the ramfb copy. LIMITS: the fix applies to GPU-MMU builds only; default builds are unaffected (the miniport differs only in its PE time stamp). THE DESKTOP IS STILL INCOMPLETE: wallpaper, icons and window contents are black, for an UNKNOWN CAUSE (the rest is on #270). ONE COUNTED BOOT per trial; trial 6236's idle picture shows NO CLOCK. UNTESTED: flips, MPO, resolution changes and sleep/resume, including the newly accepted MPO3 flip route naming segment 0, address 0. Two test gaps in test-wddm-stop are on #270. No catalog status change.
## KMD GPU VA teardown, offline, behind OSVGPU_INTERNAL_GPUMMU=1, for #247 (card #247, merge `a5c816d7`): GPU VA teardown after a refused unmap (#247 v2), BEHIND OSVGPU_INTERNAL_GPUMMU=1 ONLY (default builds unchanged), offline KMD change: a retried close or a failed update no longer frees the space's virtual memory object while a mapping whose unmap the host refused is still there. The process record is kept ONLY WITH A VIRTUAL CONTEXT; without one it is freed, so the mapping, the host object and the address space stay at the host UNRECORDED. test-wddm-virtual runs the real teardown (release_process) in all four cases. LIMITS: nothing ran on a real host, and WHAT THE HOST DOES WHEN THE MEMORY OBJECT IS FREED WHILE MAPPED IS UNKNOWN. UNTESTED: partly built virtual contexts; the dropped Windows process reference (read from the code); the compute-channel-close exception. FOLLOW-UP: the different-host-address case is on #274. No catalog status change.
## Texture3D empty slot, native check on c01, for #244 (card #244, merge `a97a3b09`): Texture3D empty-slot guest check, first piece of #244 (rest of #216), native on c01, trial 2026.11.30.6131 (from 69436945 plus the probe; source recorded automatically). test_d3d11_default_sampler covers seven ps_4_0 Texture3D shapes (read, size, bias, level, grad, load, shifted) with the slot empty. All 7 drew zero, like WARP. The vGPU drew 14 of 18 cases, with every drawn line identical to WARP's. The 4 undrawn are the cube read (dropped), cube size, and both Texture1D shaders (0x887a0005). LIMITS: ps_4_0 ONLY; ONE TRIAL, ONE RUN each on the vGPU and WARP; that NO 3D TEXTURE CAN BE CREATED comes from the code, NOT FROM THE GUEST. The live watch recorded 32 kernel lines and no Xid. Test program and note only; nothing changes in default builds. THE REST IS ON #271. No catalog status change.
## Direct2D A8 draw replay, native on c03, for #243 (card #243, merge `51bf1132`): Direct2D A8 draw replay (#243), native on c03, trial 2026.11.30.6319, default switches. test_d3d11_byte_targets --d2d-replay repeats each Direct2D draw made on the vGPU alone on WARP. All 6 draws of the A8 shapes and opacity-mask scenes match WARP within 1, while Direct2D makes no draws on WARP; so the picture differences from WARP (30 and 22) are attributed to Direct2D, not the driver. LIMITS: the replay uses the vGPU's read-back for uploads and render target, so UPLOADS AND CLEARS ARE TRUSTED, NOT TESTED; ONE RUN of the final test, two 128x64 scenes; the refused first install attempt ran WITHOUT THE LIVE XID WATCH until shutdown (the host journal has no Xid for that time). Test, helper and notes only; no driver change. No catalog status change.
## KMD ramfb display, full-screen, native on c04, for #237 (card #237, merge `428bfaf7`): KMD ramfb display, full-screen run (#237 v2): test_wddm_stop gains a pacing case; the note records one run per full-screen mode on a guest (c04, trial 2026.11.30.6409). In the two counter windows (19.3 and 19.2 s) every copy came from the cached source (300 each, 0 from the primary), so 'no flips' is shown ONLY for those two windows. VNC pictures were checked at 1,000 of 1,024,000 pixels each. Each mode ran ONCE at the test's own rate of about 16 frames a second. Per-copy cost 0.65 and 0.62 ms, within the range of earlier runs. TEARING IS STILL UNANSWERED. The guest evidence and the replay control without the fix are from v1 and were not rerun. No driver change; the note is unchanged from review. LIMITS: the rest is on #267. No catalog status change.
## D3D9 FLIPEX, Present1 trace · TRACE AND NOTE ONLY, FLIPEX STILL FAILS, for #241 (card #241, merge `b0834b04`): D3D9 FLIPEX Present1 trace and note, for #241 (card #241, merge `b0834b04`): trace and note only, flipex still fails; in one run (c04, driver 6410, one boot, each test once) the runtime asked flipex's device to open nothing, and each refused Present1 had no destination. Two DDI trace lines: D3D9OpenResourceEntry on every open, and D3D9Present1Args before present_copy's checks. LIMITS: 'the driver's own back buffer' is INFERRED (the trace shows only a resource of this device with an allocation, not opened); a destination alone would NOT make it pass, since a later check also requires an opened resource and nothing shows any change makes it pass; routing through pfnPresentCb is an UNTRIED guess; one run on one boot; DWM or other apps opening flipex resources was not checked; the trace code has no offline test beyond compiling. Default builds are UNCHANGED unless both OSVGPU_INTERNAL_D3D9_HAL=1 and OSVGPU_DDI_TRACE=1 are set. THE REST IS ON #269. No catalog status change.
## Notes, R8/A8 use and 4x-profile device creation · NOTES ONLY, NATIVE on c01, for #239 (card #239, merge `d321163a`): R8/A8 use and 4x-profile device creation on c01 (trial 2026.11.30.6130 from 27906a58, built with the opt-in OSVGPU_INTERNAL_RGBA8_4X=1 and OSVGPU_DDI_TRACE=1). With OSVGPU_RGBA8_4X_QUALIFY=1, devices are created at 10_0 and 10_1; 11 format answers change; R8 and A8 answer as without it (render target, 1x only). test_d3d11_byte_targets output is identical both ways. In 52 traced process logs, R8/A8 render targets appear only in the test; dwm.exe asks for no format 60 to 65; Edge asks only for R8 shader-resource textures (opted-in processes). Default builds ignore OSVGPU_RGBA8_4X_QUALIFY and are unchanged. LIMITS: the 4x profile is OPT-IN, and default builds ignore it. Each Edge result is ONE RUN. Edge 'stayed blank' without the variable rests on ONE SCREENSHOT: in an earlier boot without the variable, Edge drew the page after falling back to software rendering, so Edge passing the screen check only with the variable does not show that it draws nothing without it. The traces CANNOT show a process that failed to log, or which target a draw used. The note leaves out three off-screen shadowed boxes on the test page; the saved analysis script does not print the last line of its output. Notes only; no code change. No catalog status change.
## D3D10/11 clear conversion, RGBA8 UNORM · NATIVE, NO DRIVER CHANGE, for #238 (card #238, merge `fa22d118`): RGBA8 UNORM clear conversion (#238). The vGPU stores green 229 and blue 25 for #211's colour where WARP stores 230 and 26. Every such byte is within Direct3D's 0.6 ULP FLOAT-to-UNORM tolerance (spec 3.2.3.6, applied to clears through 5.2.3.1). On c03, trial 2026.11.30.6317 (default switches; source in the automatic build record), test_d3d11_unorm_clear: no byte is further than 0.6 from exact for either device over 2,052 values. The vGPU's switch points lie 0.500244 to 0.562256 above each code; largest error 0.562241 on the vGPU, WARP largest 0.500008. The vGPU does not always store the nearest byte. LIMITS: one texture format (R8G8B8A8_UNORM); one complete run; for values not tested, a larger value never storing a smaller byte is ASSUMED. No driver change; the note is unchanged from review. No catalog status change.
## D3D9 UpdateTexture, larger chains · TESTS AND NOTE ONLY, OFFLINE, for #231 (card #231, merge `8c7d8d97`), behind OSVGPU_INTERNAL_D3D9_HAL: test_umd_d3d9_context adds a destination with one level more than the source has below the match (refused, nothing written; the exact count copies), DstPoint.y, and SrcRect top, right and bottom each alone, and a level with the right width but another height. A format mismatch and a locked destination level now have cases (E_INVALIDARG; the latter after level 0 was written), recorded as CURRENT BEHAVIOUR. The missing level-count test from #204 is here: both level-count mutations crash the new test and pass the old one. LIMITS: OFFLINE ONLY; no guest or GPU run; two reviewer mutations survive; a LockCb failure at a smaller level and locked source or same-size levels are UNTESTED. Nothing changes in default builds. THE REST IS ON #266. No catalog status change.
## D3D10/11 4x stencil · OFFLINE ONLY, OPT-IN 4x PROFILE, NOT RUN ON A GPU, for #227 (card #227, merge `0f8d37e9`): the UMD and the shared draw validator no longer refuse a draw with stencil enabled on a 4x D24S8 target, and draw.c encodes its stencil state. The default miniport now accepts a hand-built 4x stencil draw (the validator is built into it); the UMD sends such draws only on the opt-in profile (OSVGPU_INTERNAL_RGBA8_4X=1). The tail-count line is covered by the guard-word test. LIMITS: 4x stencil has NEVER RUN ON A GPU (the native pass is still open). A textured or indexed 4x stencil draw with blend, bias and mask, from 23 declared constant buffers out of 28, is refused for size while the UMD still sends it, so the UMD should drop these draws before 4x leaves opt-in. The 1x MRT size issue is separate (#265). No catalog status change.
## D3D10/11 BC sampling, ACTIVE IN DEFAULT BUILDS, for #195 (card #195, merge `40a74ad6`): OSVGPU_INTERNAL_BC3_SAMPLE and OSVGPU_INTERNAL_BC1_SRGB_SAMPLE now default to 1, so default builds create and draw BC1_UNORM and BC3_UNORM textures at any pixel slot, with or without a sampler. The miniport's out-of-bounds read of the view pool through an unchecked slot-0 index is FIXED (the BC3 trace now reads only a bound slot) and covered by the test-wddm-c6-callbacks replay (slots 0, 1, 7, 127; unbound slot-0 indices never read). Native result on c04, trial 2026.11.30.6408 (the pre-fix code, on an older base, at slot t0/s0 only): --border-compare gave 39 match, 5 differ, 0 dropped, out of 44. LIMITS: 3 of #156's 8 border cases differ from WARP by 2 and are NOT SHOWN TO BE ALLOWED (#259); no guest has drawn BC outside t0/s0; sRGB BC1 sampling is now on by default and has NEVER RUN ON A GUEST (#260); no guest run on the new base. Host: journalctl -k shows 0 NVRM Xid in both windows. No test covers the sRGB BC1 rule or the t0/s0 rules kept for tiled and sRGB BC3. No catalog status change.
## D3D12, command queues and submission · OFFLINE FIRST PIECE of #28 (card #28, merge `09256115`), BEHIND OSVGPU_INTERNAL_D3D12 (default 0; a queue also needs a GPUMMU=1 miniport): direct and copy command queues on a virtual context with 132 KiB command buffers; command pools, recorders and direct lists whose only GPU command is WriteBufferImmediate (every other list function fails its list); ExecuteCommandLists submits one buffer per list, ending in a progress release; device-removed reporting for a refused submission, an unclosed or failed list, or a GPU that does not release in 10 s. The default UMD DLL differs from the base only in time stamps and checksum. LIMITS: OFFLINE ONLY; nothing ran under Windows, the real runtime or a GPU; NO FENCE IS ORDERED OR COMPLETED by driver code; 7 of 18 extra reviewer mutants survive (refusals, concurrency, counter wrap, device-removal guards). Two legal D3D12 uses can still REMOVE THE DEVICE: a 257th unfinished submission while the queue waits on a fence, and destroying a queue whose work waits more than 10 s. THE REST IS ON #264. No catalog status change.
## D3D9 HAL, specular colour · FIRST PIECE of #172 (card #172, merge `49655ace`), BEHIND OSVGPU_INTERNAL_D3D9_HAL=1 ONLY (off by default): with D3DRS_SPECULARENABLE the fixed-function shader adds the vertex specular colour after stage 0's product, chosen through a new combiner key function and checked against the submitted shader image. D3DTA_SPECULAR as a stage argument is REFUSED, and so is a product that reads no texture while stage 1 is on. When a texture is requested but none is bound, the draw still uses diffuse plus specular and ignores stage 1. Host test: 5054 shaders, 115 specular choices, 0 failures. LIMITS: OFFLINE ONLY; no GPU pixel and NO COMPARISON WITH DIRECT3D 9; no test runs the packet validator on the six-attribute packet. DEFAULT BUILDS UNCHANGED. THE REST IS ON #242. No catalog status change.
## D3D10/11 4x MSAA · OFFLINE FIRST PIECE of #228 (card #228, merge `3250f569`), BEHIND OSVGPU_INTERNAL_RGBA8_4X=1 ONLY: the render-target bind asks osvgpu_4x_color_format instead of comparing with R8G8B8A8_UNORM, so a 4x D24S8 depth buffer now binds with a BGRA8 4x target (UNORM and sRGB). One UMD line; with the default switch 0 the helper names RGBA8 only. LIMITS: nothing ran on a guest or GPU; no new format or sample count is reported; removing the existing D24 depth-format check goes unnoticed by the tests (a gap that predates this change); no test draws BGRA8 4x with depth through the driver's draw entry point. THE REST IS ON #263. No catalog status change.
## D3D9 FLIPEX, native · FIRST PIECE of #210 (card #210, merge `eaa23bc9`), BEHIND OSVGPU_INTERNAL_D3D9_HAL=1 ONLY: CreateResource2 accepts the displayable shared back buffer that a flip-model device creates, and CreateDeviceEx now SUCCEEDS. Native on c01, trial 2026.11.30.6126 built from the first hand-in at 1d51f0bf (both switches off by default): ALL SIX PresentEx CALLS STILL FAIL. The run shows NO SUCCESSFUL OPEN: open_resource refusals are untraced, so a refused call is not ruled out. The D3D9CR2 trace line is gated by OSVGPU_DDI_TRACE only. No guest readback of the new buffer; nothing from the rebased tree has run on a guest. THE REST IS ON #241. No catalog status change.
## D3D10/11 uploads, B8G8R8X8 · OFFLINE, ACTIVE IN DEFAULT BUILDS, for #179 (card #179, merge `2c83a87a`, 2026-11-30T23:37:41+02:00): single-level B8G8R8X8 textures (UNORM and sRGB) now take the upload ring instead of the blocking lock. The miniport's 2D copy admits a flagless single-level BGRX8 destination from a BGRA8 ring source and reports a new features3 bit; the UMD uses the ring only when that bit is set, and otherwise keeps the lock. ORIGINAL OFFLINE LIMITS: nothing ran on a GPU, and there is no guest or WARP comparison yet (#250); no test guards the miniport's new BGRX8 format check, so removing it goes unnoticed; the frequency and time saved were NOT MEASURED. Mip chains, arrays, one-byte and block-compressed formats, GenerateMips and ResourceIsStagingBusy stay on #250. No catalog status change.

Native follow-up (#275), c04, trial 2026.11.30.6412, default switches. Single-level whole and box updates at 640x400 and 1280x800 yielded four draws per backend, all with zero wrong texels. Across #179 and #250, all 15 vGPU draws matched WARP (0 of 3,925,318 texels differed). The fourth byte was unmeasured. Ring use was inferred from timing.

## NVENC client, screen stream 1d/5, FIRST PIECE of #220 (card #220, merge `49aaaa71`), native on c02 with release driver 6000 (no trial), one run per case, 60 frames each: after the semaphore wait the client reads back only each frame's status and its encoded video. Bytes read fell from 276,664,320 to 15,200,356 at 1280x800, and from 476,434,432 to 22,934,419 at 1920x1080. Output fingerprints were identical, and every frame decoded. LIMITS: NO SPEED CLAIM; the H.264 path only, on a generated test pattern rather than the desktop; no miniport capture path; one frame in flight; the merged client build did not itself run. Host: journalctl -k showed 18 lines and 0 NVRM Xid. Client code only; no driver change; nothing changes in default driver builds. THE REST IS ON #261. No catalog status change.
## D3D10/11 staging, 1D · OFFLINE, ACTIVE IN DEFAULT BUILDS, for #218 (card #218, merge `c4723f8e`): a 1D R32G32B32A32_FLOAT staging texture is now admitted (no bind flags, CPU read and/or write, no misc flags, one level, one slice, with or without creation data), so a 1D texture can be copied into it and mapped for read. Before, creation was refused with 0x8007000e. With the internal tiled-1D switch only a DEFAULT 1D texture can be tiled, so staging stays linear. LIMITS: nothing ran on a guest, so the texture is NOT YET READ BACK ON A GUEST (#256); the committed test covers only a read-only staging texture; with direct upload on, a texture the GPU has never used can be copied without a lock (still by the CPU); a 2D staging texture in this format is still refused (#257). No catalog status change.
## D3D9/D3D11 opened surfaces · NATIVE for #199, rest of #199 (card #233, merge `53d6d337`): opened primary and standard surfaces, rest of #199, native on c01 (trial 2026.11.30.6129, OSVGPU_DDI_TRACE=1 and OSVGPU_INTERNAL_D3D9_HAL=1; source shown by the trial's automatic build record). A standard surface opened by D3D11 and by D3D9 is written by Present: 3 D3D11 pictures and 4 D3D9 colours read back with 0 wrong pixels. In the full-screen blt and flip cases tried, no primary was given to the application to write. OpenedWrite does not log Present destinations (only copies, updates and DXGI Blts). Limits: the screen results cover only the two test programs' windows; where DWM's presents went is not shown; linking the writes to the intended surfaces partly relies on reading the code; the ALT-key hang cause (a menu loop) is an inference. The live Xid watch was OFF for about 12 s and 18 s while c01 was running (gap lengths not confirmable); the whole-window journal 21:42:32 to 21:57:56 shows 66 kernel lines and 0 NVRM Xid, the same 66 lines as the live files. The reported reset 51 of c01 has no saved log and is NOT VERIFIED. Test and note only; no driver change. No catalog status change.
## KMD, aperture over-commit · FIRST PIECE of #215 (card #215, merge `67b3122a`), BEHIND OSVGPU_INTERNAL_GPUMMU=1 ONLY, OFFLINE ONLY: a queued virtual packet whose start fails at its turn (#174's hold-back) now gets DMA number ~0, which the free wait's predicate never matches. So a free no longer sleeps 2 s, frees anyway and counts a false VaDrainGaveUp for a packet that never reached its channel. Packets queued behind it and running virtual packets still count. The default miniport is byte-identical to the base (time fields zeroed). LIMITS: over-commit still removes the device; the wait function was not run on a held head; no test yet guards a running packet against being marked (to be added with #245). THE GUEST MEMORY-PRESSURE BAN STAYS UNTIL THE COORDINATOR LIFTS IT. THE REST IS ON #245. No catalog status change.
## KMD, RPC failure trace · OFFLINE ONLY, ACTIVE IN DEFAULT BUILDS, for #230 (card #230, merge `dc282cf9`): RPC poisoning outside rpc_exchange (guest info, dynamic map, compute alias, copy timeout) now writes an RpcFailureTrace record (steps 0x101 to 0x109) through one poison_rpc helper. The record is filled under rpc_mutex and written after release; statuses are unchanged. LIMITS: the channel is marked failed only after waiting for rpc_mutex, so another request could get through first (not established whether it can); no guest has produced these records (the guest proof is on #234); paths holding escape_mutex (Render, Escape, context creation, engine reset) still write none (#251); two defensive error paths in the first startup message are not covered by the new test. No catalog status change.
## D3D9 HAL, mip chains · BEHIND OSVGPU_INTERNAL_D3D9_HAL=1 ONLY (off by default) for #217 (card #217, merge `a2838272`): a draw that samples a mip chain with a mip filter, or with D3DSAMP_MAXMIPLEVEL above 0, is now refused (D3DERR_NOTAVAILABLE) instead of silently drawing level 0. Single-level textures and disabled stages are unaffected. LOWER MIP LEVELS STILL CANNOT BE SAMPLED (#246). DEFAULT BUILDS UNCHANGED. OFFLINE ONLY: not seen on a guest that d3d9.dll passes the state as D3DDDITSS_MAXMIPLEVEL, or what the application gets back; a managed texture's SetLOD was not examined. No catalog status change.
## D3D10/11 one-row pitch, NATIVE PASS for #173 (card #224, merge `9c635e79`), on c01, trial 2026.11.30.6128 (source recorded by the build script: `1d51f0bf` plus the extended test, default switches): pitch 0 on 2D one-row levels (mip tails, 2-layer array, no-bind BC3) is refused with E_INVALIDARG on both WARP and the vGPU: 12 of 12 in D3D11 and 12 of 12 in D3D10. Of the 12 D3D10 refusals, only 11 show anything about pitch 0: D3D10 refuses the 64x1 BGRA8 case on both devices even with a normal pitch. So the four offline-only sites are not reachable with pitch 0 from these runtimes. With ordinary pitches, the RGBA8 mip chains, the array and the no-bind BC3 chain read back equal to WARP. DIFFERENCES FOUND: A8 and R8 mip chains are refused on ours but created on WARP (#248); WARP creates the six short-pitch multi-row cases that our driver refuses (#249). LIMITS: the test's header comment on exit codes is now wrong for the short-pitch cases (not fixed here); the saved outputs record no exit codes (lane script bug); the runtime's own refusal is inferred from matching HRESULTs; one boot. TEST, BUILD RULE AND NOTE ONLY: nothing changes in default builds. No catalog status change.
## D3D10/11 shader compiler, Texture3D · FIRST PIECE of #216 (card #216, merge `1b2b8e8f`), ACTIVE IN DEFAULT BUILDS: the UMD passes OSVGPU_COMPILE_NULL_VOLUME (flag 256) on every D3D10/11 compile, and the compiler replaces 3D tex, txb, txl, txd, txf, txs and query_levels with a zero of the same width instead of refusing the shader, so CreatePixelShader no longer removes the device. An empty 3D slot therefore reads zero. LOD and 3D UAVs stay refused. The driver and compiler DLL must come from the same tree: an older compiler rejects flag 256. OFFLINE ONLY: no Texture3D case has run on a GPU or against WARP; the new tests compile pixel shaders only; txd is unreachable after lower_txd_3d and has no test. THE REST AND THE GUEST CHECK ARE ON #244. No catalog status change.
## D3D11, decision · DECISION RECORDED, NOT OFFERED FOR NOW, for #189 (card #189, merge `36292d31`): default D3D11 builds do not offer feature level 11_0, or compute and raw/structured buffers on feature level 10, for now (work on #253 and #254). Native `--empty-rest` on c02, trial 2026.11.30.6233: the vGPU has no device for 9 cases and rejects 7 shaders that WARP runs; 6 empty cases match WARP. LIMITS: compute and raw/structured empty slots are NOT EXERCISED on the vGPU, so they do not pass. No driver change; note only. No catalog status change.
## GPU VA, offline tests · TESTS AND NOTE ONLY for #223 (card #223, merge `30d43bfb`): test-wddm-gpuva-host gains a case where an unmap is refused during close (only the unmap is sent, the NV01_MEMORY_VIRTUAL object and its handle are kept, the retried close frees it once, a third close sends nothing). The -virtual stand-in now refuses a map below 1 MiB in a space made without a base (virtual_queued_recheck maps at 0x10000). The new checks fail with 'free after a refused destroy' and with 'space without vaBase' mutated in. LIMITS: the new case records current behaviour that #247 questions: after a refused unmap the records are dropped, so the retried close frees the object while the refused mapping may still be on the host; whoever fixes #247 must change that assertion. The -virtual floor ends the test rather than modelling a refusal reply; offline only. No driver change; nothing changes in default builds. The finding is #247, NOT FIXED. No catalog status change.
## Build, miniport · BUILD RULE AND NOTE ONLY for #207 (card #207, merge `7f4ef43e`): stretch-wddm.obj now depends on kmd-symbols.config like the other miniport objects, so switching OSVGPU_KMD_SYMBOLS (or a miniport feature switch recorded there) in a reused build directory recompiles it. The ramfb note now says -g -gcodeview applies only with OSVGPU_KMD_SYMBOLS=1 (default 0) and names #205 and #237 for the rest. DEFAULT BUILD OUTPUT UNCHANGED. No catalog status change.
## KMD, VaDrain wait · NOTE ONLY for #219 (card #219, merge `3f618d7a`): NATIVE STEP 1 for #201 on c01, trial 2026.11.30.6127 (from `90f993a3`, default switches, one cold boot, no memory pressure): the desktop came up and test_d3d11_byte_targets passed 220 checks; Code 0, no minidump, bugcheck, TDR or host Xid. VaDrainWaitCountTrace and VaDrainGaveUpCountTrace were absent (0 wait episodes, 0 give-ups) at 25, 28 and 59 s, while VaFreeWhileQueuedCountTrace read 14, 15, 15. LIMITS: the wait was not seen to run; the run does not show that DMA tagging works on a guest or that the wait prevents a fault; nothing was read after 59 s; the run cannot tell 'no wait' from 'nothing tagged' (#255). The memory-pressure ban is unchanged. NO CODE CHANGE. No catalog status change.
## D3D10/11, sRGB filtering · TEST AND NOTE ONLY, FIRST PIECE of #225 (card #225, merge `746bd484`), on c02, trial 2026.11.30.6233 (default switches): point sampling reads the texel centre, with 0 of 512 readings differing in all four cases, vGPU and WARP. The vGPU's sRGB decode table puts all 255 non-zero codes on their own 2^(e-7) grid; for both anchors, 226 codes equal nearest rounding and 29 do not. vGPU minus exact ranges from -0.00375 (code 251) to +0.00312 (code 252): at most 0.956 levels and 0.430 codes (code 251), against WARP's 0.124 and 0.080. UNORM point rows equal WARP in all 8,704. LIMITS: one run of one build, one channel (red), two anchors, an fp16 target. NOT SHOWN whether Direct3D allows this error, what NVIDIA's driver returns, or whether a header or sampler field changes the table. NO DRIVER CHANGE. THE REST IS ON #252. No catalog status change.
## D3D10/11, tests · FIRST PIECE of #211 (card #211, merge `c85faa2e`): test_d3d11_byte_targets gains `--mrt-d2d`. On c01, trial 2026.11.30.6125 (default switches): MRT draws with an R8 or A8 target beside an RGBA8 target are byte-identical to WARP in 64 of 64 comparisons, clears in 12 of 16; the RGBA8 clear in slot 1 differs by 1 (#238). All four Direct2D A8 scenes draw without device removal; aliased rectangles are within 1 and grayscale text is identical. LIMITS: the antialiased shapes (up to 30) and the A8 mask (up to 22) are NOT EQUAL to WARP and are NOT ASSIGNED to Direct2D or the driver (#243); the WARP pattern check covers red and alpha only for RGBA8 targets; the trial source is NOT SHOWN by any automatic record; the merged test binary has not run on a guest; DWM/Edge A8 and the opt-in 4x profile were not run (#239); #205 was not in the guest build. TEST, MAKE RULE AND NOTE ONLY: nothing changes in default builds. No catalog status change.
## KMD, display · NOTE ONLY for #208 (card #208, merge `65c89e37`): the GPU-MMU black-console investigation, run on c02 as trials 2026.11.30.6231 (default) and 2026.11.30.6232 (`OSVGPU_INTERNAL_GPUMMU=1`), one boot each. THE CAUSE IS NOT FOUND. The trials narrow it to the display path: trial 6231 (default) showed the desktop, with Present and ramfb copies running; trial 6232 (GPU-MMU) was Code 0 with `dwm` running, but the screenshot was all zero. In 6232 the last `SetVidPnSourceAddress` was refused (segment 0, address 0, `STATUS_INVALID_PARAMETER`), the last visibility call hid the source, and there was no `DxgkDdiPresent` call and no copy into the ramfb buffer. Segment 0 is a candidate, NOT SHOWN NEEDED OR ENOUGH. The trial sources are the lane's own record. NO CODE CHANGE. THE REST IS ON #240. No catalog status change.
## D3D10/11, tests · TEXT ONLY for #212 (card #212, merge `1d51f0bf`, 2026-11-30T20:56:08+02:00): `test_d3d11_byte_targets` now says its two compared devices use the level list 11_0/10_1/10_0, and never the runtime's default list. The byte-textures note's #170 paragraph now points to #206's guest section. BEHAVIOUR IS UNCHANGED: the runtime's default list is still untested. NOTHING CHANGES IN DEFAULT BUILDS. No catalog status change. Native follow-up on c03 (r0010, 2026-12-02 UTC, installed driver 2026.12.2.1386, test source 1b23b35f). The explicit 11_0/10_1/10_0 list selected 10_1 on vGPU and 11_0 on WARP. Separate vGPU device creation at 10_1 and 10_0 also passed. The test passed 220 checks with 0 failures, including 200 byte-comparison rows across R8_UNORM and A8_UNORM (100 each) with zero differing bytes.
## KMD, ramfb display · FIRST PIECE of #205 (card #205, merge `57abd6a1`), ACTIVE IN DEFAULT MINIPORT BUILDS: the ramfb copy-pacing wait after a copy from a cached surface is now 30 ms minus that copy's time, at least 10 ms (it was a full 30 ms after the copy). ONE SHORT RUN PER BUILD on c02 (trial 2026.11.30.6229 before, 6230 after): copies per second while animating rose from about 21 to 28.1 at 1024x768 and from 20.7 to 28.1 at 1920x1080; Presents stayed at about 28. The time spent copying rose by about 11 points of one vCPU in the stretched modes, shown only as the difference between two single runs, NOT as the isolated cost of the change; more copies explain only part of it. LIMITS: the copy-time figure is time spent inside copies over wall time, not CPU use; the wallpaper differed between the runs; other guests' load was not recorded; tearing and what VNC receives were not checked. NOT MEASURED: the clock period and the waits. THE REST IS ON #237. HOST: `journalctl -k` showed 152 kernel lines and 0 NVRM Xid lines. No catalog status change.
## D3D10/11 shader compiler, multisampled · NATIVE PASS on MERGED CODE for #188 (card #235, merge `1fc4ef78`), NOTE ONLY, c01, trial 2026.11.30.6124 from `06f9d069` (which contains #188's fix), default switches: the two empty `Texture2DMS<4>` load cases (`ps_4_0` and `ps_4_1`) draw zero like WARP; the device is not removed; the run reaches `empty rest: done`. This replaces #188's statement that nothing from the merged tree had run on a guest, FOR THESE TWO CASES ONLY. LIMITS: the package log's source-commit line was added after the build, not written by it (supported by the signing time, the lane history and the identical test binary); no checksum identifies the driver file loaded in the guest; size and sample-count queries, multisampled arrays and the 4x device are still untested on a guest; `ps_5_0` is on #189; one run. HOST: `journalctl -k` 20:38:48 to 20:41:59 showed 33 kernel lines and 0 NVRM Xid lines. Nothing changes in default builds. No catalog status change.
## D3D10/11, sRGB filtering · TEST AND NOTE ONLY, FIRST PIECE of the #191 investigation (card #191, merge `806368e7`): on c03 (trial 2026.11.30.6314, default switches, built from `d86e7567`) the vGPU decodes sRGB into the linear filter on a 2^(e-7) grid. sRGB error is up to 1.82 levels, against WARP's 0.124; the worst blended error is 3.85 sRGB codes. UNORM is within one fp16 step of WARP. NOT SHOWN TO BE WITHIN D3D TOLERANCE, AND NOT FIXED. LIMITS: no point filter, header setting or sampler setting was tested; the vendor driver was not run; 10 driver commits have landed since the trial base. The rest is on #225. HOST: `journalctl -k` 19:31:15 to 19:34:25 showed 40 kernel lines and 0 NVRM Xid lines. Test program, makefile rule and note only; no driver change. No catalog status change.
## D3D11, shader compiler · NATIVE PASS for #194 (card #226, merge `c517eec2`), TEST ONLY, trial 2026.11.30.6316 on c03, default switches: `Texture2DArray` `SampleLevel` and `Load` in `ps_4_0` pixel shaders MATCH WARP (16 readings each, 12 of them on non-zero layers). `Load` reads correctly on layers other than 0. The card's original `t1` shaders create and read correctly. Out-of-range reads (layer -1, layer 4, mip 4) return zero on both adapters; the zero is written over a magenta clear, and an undrawn control pixel stays magenta. LIMITS: only the first texel of each layer and mip was read; that the trial was built from `c1702418` rests on the lane's report; the 20:04 and 20:26 interrupted starts had no separate Xid watch, and the whole-slot journal 20:26:34 to 20:32:08 (64 lines, 0 Xid) covers the last slot use. HOST: 0 Xid over the whole slot. No driver change. No catalog status change.
## D3D9, surfaces · NATIVE PASS for #204, FIRST PIECE (card #232, merge `591c2bb2`), on c01, trial 2026.11.30.6123 with `OSVGPU_INTERNAL_D3D9_HAL=1` only: TEST AND NOTE ONLY. The 128-to-64 DXT1 `UpdateTexture` returns `S_OK`; all 7 levels and all 343 blocks match in the readback; DXT3 and DXT5 pass too; the 64x64 draw has 0 wrong pixels out of 4096. LIMITS: ALL 18 SMALLER-MIP DRAWS RETURN `E_FAIL`, and the test's `PASS failures=0` does not count them; their video-memory contents were not shown, because the readback comes from the system-memory copy; the rest is on #236, which depends on #217; one run, one size pair, a whole-surface update only; no build log names the trial source. HOST: `journalctl -k` 20:33:04 to 20:36:36 showed 37 kernel lines and 0 NVRM Xid lines. Nothing changes in default builds. No catalog status change.
## D3D11, opened surfaces · FIRST PIECE of #199 (card #199, merge `d0d51e7d`): a DDI trace of writes into OPENED primary and standard surfaces, DEFAULT-OFF (`OSVGPU_DDI_TRACE=1`), plus a guest test program. On c01 (trial 2026.11.30.6121, trace on) NEITHER CASE WAS PRODUCED: no write into an opened primary or standard surface through update, copy or DXGI Blt was traced in boot 2. The boot 3 control did write into an opened share, so the trace fires for opened surfaces. LIMITS: the trace does not cover `Map`, `GenerateMips`, `ResolveSubresource` with 4x, draws, clears, or CPU clears of UAVs; the moved Blt log line has not run on a guest; no automated test covers the new trace lines; the absence of a `dwm.exe` map entry is NOT evidence, because that trace only records staging maps. REST OF THE CARD: #233. HOST: `journalctl -k` 19:57:17 to 20:09:36 showed 86 kernel lines and 0 NVRM Xid lines. Nothing changes in default builds. No catalog status change.
## D3D10/11 shader compiler, multisampled · FIX for #188 (card #188, merge `54a3105a`): a shader that declares `Texture2DMS` no longer removes the device. ACTIVE IN DEFAULT BUILDS, with no switch: the compile flag `OSVGPU_COMPILE_NULL_MULTISAMPLE` is set on every device, so empty multisampled slot reads return zero, as D3D defines. This holds because no device can bind a multisampled resource as a shader resource; anyone adding a multisampled SRV must revisit the flag. GUEST RESULT, EARLIER TREE ONLY: the card's two cases (`Texture2DMS<4>` load, `ps_4_0` and `ps_4_1`, empty) drew zero like WARP, with no device removal, on trial 2026.11.30.6403 built from the earlier tree `f29a6e62`; #187 also used 6403 for a different build. Nothing from the merged tree has run on a guest. LIMITS: only those two multisampled load cases have run on a GPU; size and sample-count queries, multisampled arrays and the 4x device have not run on a guest; `ps_5_0` waits on #189; the `--empty-slots` PASS covers 7 drawn cases and 6 undrawn ones. NATIVE FOLLOW-UP: #235. No catalog status change.
## KMD, start diagnostics · NATIVE CHECK of #203 on c01 (card #229, merge `3a466e82`), NOTE ONLY, trial 2026.11.30.6122, default switches: NEITHER FAILURE RECORD WAS PRODUCED on the guest, so their size and start stamp are still UNPROVEN on a guest. One disable and enable gave the allowed Code 43; the second start stopped in ring preparation, before any RPC and before the token step, so it never reached the code that writes either record. The cause matches the inherited-ring refusal by code reading only. Attempt ID 1 repeated within one boot; the start times told the starts apart. The clock caveat is now in the note, as untested. The guest proof is on #234. HOST: `journalctl -k` 20:16:52 to 20:20:15 showed 27 kernel lines and 0 NVRM Xid; the live Xid watch was armed. No catalog status change.
## D3D9, surfaces · FIRST PIECE of #204 (card #204, merge `f451ef79`), OFFLINE, behind `OSVGPU_INTERNAL_D3D9_HAL=1`: D3D9 `UpdateTexture` can now copy from a larger mip chain into the destination's matching smaller levels. Default builds are unchanged. NOT RUN ON A GUEST: the 128-to-64 DXT1 case passes by reading the code only. THE CHANGE IS WIDER THAN THE CASE SEEN: format, size and memory type are not limited. LIMITS: the test misses some finer faults, including the source level-count check; a format mismatch or locked level now returns E_INVALIDARG instead of NOTAVAILABLE; a failure on a smaller level can leave the larger levels already copied. REST OF THE CARD: #231. No catalog status change.
## KMD, start diagnostics · OFFLINE for #203 (card #203, merge `315e072e`): the two failure records now name the start that wrote them. ACTIVE IN DEFAULT BUILDS: `RpcFailureTrace` (version 2) and `CeTokenRefusalTrace` grow to 112 and 80 bytes and carry the start attempt ID and the time of that start; an offline test runs both write paths. Statuses, poisoning and retries are UNCHANGED. LIMITS: a record is matched to its start by attempt ID and then time, which assumes the Windows clock was not set backwards (found by reading the code, untested); a match can also come from a failure while the driver was running or stopping; some poisoning outside `rpc_exchange` still writes no record (#230); neither record has been written on a guest; the native follow-up is #229. No catalog status change.
## D3D10/11, 4x MSAA · NATIVE CHECK, FIRST PIECE of #196 (card #196, merge `391ad590`): 4x DEPTH works ONLY WITH THE OPT-IN 4x SWITCH (`OSVGPU_INTERNAL_RGBA8_4X=1`), on c02, trial 2026.11.30.6228; this was the first GPU use of the driver's 4x depth path. Five depth cases match WARP in the MIDDLE ROW: farther, nearer, per-sample edge, depth writes off, and cleared to 0.25. 4x STENCIL DRAWS ARE DROPPED (#227): the vGPU shows the clear colour in the middle row, where WARP draws half red and half green. FURTHER WORK is on #228. LIMITS: only averaged 4x results were read, from one boot at 9x5; the cleared-to-0.25 case would also pass if its draw were dropped. TEST PROGRAM AND NOTE ONLY, with a shader header change; NO DRIVER CHANGE. Nothing is claimed for default builds, where the 4x switch stays 0. HOST: `journalctl -k` showed 48 kernel lines and 0 NVRM Xid. No catalog status change.
## D3D10/11, mip generation · TEST AND NOTES ONLY for #193 (card #193, merge `610790d1`): the 14 `GenerateMips` levels (4 to 10, both formats) that differ from WARP are EXPLAINED, NOT FIXED. The driver's filter takes two linear samples per direction and rounds ties up; WARP averages two texels, rounds ties to even, and skips the last texel on odd sides. The D3D11.3 spec defines no GenerateMips filter, so keeping the driver's filter is a project choice, not a spec requirement. The test now checks the driver against its own filter EXACTLY; differences from WARP are only printed. NATIVE on c02, trials 2026.11.30.6227: run 1 hit #192's "load too short"; run 2 passed; the GenerateMips results were identical in both runs. LIMITS: the test can catch a change in behaviour but cannot show the filter is correct; sRGB, other sizes, an odd top-level side and NVIDIA's driver are not covered. NO DRIVER CHANGE. HOST: `journalctl -k` showed 0 NVRM Xid lines in both run windows. No catalog status change.
## D3D10/11 shader compiler, texture arrays · OFFLINE for #194 (card #194, merge `d02002cb`): two texture-array reads that the shader compiler refused before now compile: a Direct3D pixel shader may read a `Texture2DArray` with `SampleLevel` and `Load` (float result, no texel offset). ACTIVE IN DEFAULT BUILDS, with no switch. NOT SHOWN TO DRAW LIKE WARP: offline compile checks only; nothing ran on a GPU, and `CreatePixelShader` was not run on Windows. LIMITS: the offline tests do not catch a `Load` layer-rounding error, so the guest follow-up must read non-zero layers; texel offsets, integer `Load` and vertex-shader reads are still refused. GUEST FOLLOW-UP: #226 (Native pass for #194, with `Load` reading layers other than 0). No catalog status change.
## D3D12, GPU VA · FIRST PIECE of #182 (card #182, merge `fb7a616b`): behind `OSVGPU_INTERNAL_GPUMMU=1` (off by default), VidMm's low GPU pages, including `0x10000`, now map on the host. Default builds gain only an unused encoder. GUEST (c02, trial 2026.11.30.6225): 518 maps, the first at `0x10000`, with no host refusal; #99's native check is shown: an address VidMm assigned reached the host map call, and the call succeeded. NOT SHOWN: any GPU work through these mappings; a virtual context or submission; a working desktop (the console was black, #208); #100's pass; overlap and aperture numbering on the real host (#175). FOLLOW-UP: #223, a test gap. HOST: `journalctl -k` shows 0 NVRM Xid lines in all four boot windows (trials 6222 to 6225). No catalog status change.
## D3D11, upload test · TEST AND NOTE ONLY for #192 (card #192, merge `2502881f`): `test_d3d11_mip_upload` no longer judges uploads as "load too short". IN ONE GUEST RUN (c02, trial 2026.11.30.6226, default switches), all 24 judged uploads returned without waiting, during GPU loads of 133.9 to 237.3 ms, with one retry. THIS IS NOT A PASSING TEST: it still ends `FAIL` with 14 `GenerateMips` differences against WARP (#193). LIMITS: shown for this one run only; no retry happens if the first estimate already uses 16,384 or more draws (the BGRA8 case started at 25,219). HOST: `journalctl -k` 19:37:09 to 19:42:32 shows 50 kernel lines and 0 NVRM Xid lines. No catalog status change.
## D3D10/11, creation · FIRST PIECE of #173 (card #173, merge `ef82a4b6`): creation no longer requires a row-sized pitch for a one-row (or one-block-row) subresource. 1D `R32G32B32A32_FLOAT` with pitch 0 was shown on a guest (trial 2026.11.30.6118); the other paths are offline only, including a no-bind `BC3` mip chain. ACTIVE IN DEFAULT BUILDS (no switch): the UMD creation checks changed at five sites (RGBA32F, BC, linear mip and array, block-linear mip, single level). The tiled BC3 upload was checked with a mock allocation, not on a guest. NOT COVERED: shader-resource `BC3`, and tiled `BC1`. NOT DONE ON THE GUEST: the 1D readback (#218). HOST: `journalctl -k` for the two run windows shows 0 Xid. No catalog status change.
## D3D12, GPU VA · NATIVE PASS for #174 (card #222, merge `8e12e60d`), on c01, trial 2026.11.30.6120 with default switches, NOTE ONLY: the default driver started, passed one D3D11 test (0 mismatches in 855 pixels) and stopped when the display adapter was disabled (Stop status 0). Re-enabling gave Code 43. The start traces were not read, so the same cause as #152 is not shown. The new unmapped-BAR safety check was not shown to run. The GPUMMU part was not reachable (#167, not retried here). HOST: `journalctl -k` 19:33:12 to 19:36:56 shows 0 NVRM Xid lines (28 kernel lines). No catalog status change.
## D3D9, combiners · TEST AND NOTE ONLY for #185 (card #185, merge `3a2edf7b`): the D3D9 combiner test now REFUSES to run when the reference device would be our own driver: it prints `NO REFERENCE` and exits 2. On c03 (HAL=1 trial 2026.11.30.6313) the test refused our driver. Wine's D3D9 and c03 ran the same 91 checks, including 51 combiner checks, and all passed. LIMITS: the reference is Wine's D3D9, NOT WARP or any Microsoft implementation; stage 0 only, with no pixel-by-pixel comparison of the two pictures; a 32-bit build would not refuse our 32-bit DLL (noted for #23); the run logs record no binary fingerprint. NO DRIVER CHANGE. HOST: `journalctl -k` 19:16:17 to 19:19:23 shows 0 NVRM Xid lines. No catalog status change.
## NVENC, screen stream · FIRST PIECE of #181 (card #181, merge `b74e50a7`): NVENC test client polls only the semaphore while waiting; passed on one native session (c04, release driver 6000; both resolutions encoded and decoded 60 frames). An earlier session came up Code 43 on the release driver before the new client was copied; cause unknown (#221). Capture path and end-to-end proof remain (#220). NO GAIN WAS MEASURED, since there was no run of the old code. The driver builds are unchanged. HOST: `journalctl -k` showed 0 Xid in both run windows. No catalog status change.
## D3D12, GPU VA · FIRST PIECE of #174 (card #174, merge `dc2d837c`), OFFLINE: BEHIND `OSVGPU_INTERNAL_GPUMMU=1`: a queued virtual packet's address space is rechecked when the packet starts, so a packet whose space has failed or lost its reply does not reach its channel; and at device stop, address records left over from processes that have exited are dropped. ACTIVE IN DEFAULT BUILDS: the RPC path now refuses with an error when BAR0 is unmapped, instead of writing through a null pointer. This is from reading the code; an unmap happening at the same moment is not covered. LIMITS: the space check runs only once, at start; with #201, a held packet can make a free wait 2 s and count a false `VaDrainGaveUp` (noted on #215). OFFLINE ONLY: never run on a guest; the guest follow-up is #222. No catalog status change.
## D3D9, occlusion · NATIVE PASS for #190 (card #190, merge `0e2d0cca`): D3D9 occlusion queries counted with TEXTURED draws, on c01, HAL trial 2026.11.30.6119 built from `15bcc4a6`. ALL 18 CHECKS PASS: the 11 earlier counts and 7 textured ones, from point-filtered 16x16 `A8R8G8B8` textures (8192, 480, 7712, 480, 0, 2048, 8292), each equal to the value computed from the shapes, the texture and the alpha test. TEST AND NOTE ONLY: no driver change; nothing changes in default builds. LIMITS: the counts show only totals, so an upside-down texture would not be caught; one zero-count check cannot tell a dropped draw from a correct zero; other filters, formats, mip levels and indexed draws are not covered. NOT RUN on the current miniport (#201 merged later), and NOT SHOWN for default builds. HOST: `journalctl -k` 19:12:44 to 19:15:56 shows 0 NVRM Xid lines. No catalog status change.
## KMD, aperture over-commit · FIRST PIECE of #201 (card #201, merge `90f993a3`, tree `db420625`): OFFLINE. A DRAIN WAIT, with a 2 s give-up, runs before a GPU VA is freed (DestroyAllocation, the standard/section aperture unmap and the primary rebind): Render and Present number each DMA buffer and tag the allocations it lists; the free waits until no queued packet could name them, or 2 s, and then frees as before. The Render and Present DDI entries are now chained wrappers, with one assignment each, and a new DDI-table test covers the chain. ACTIVE IN DEFAULT MINIPORT BUILDS, with no switch. It has never run on a guest. NOT FIXED: over-commit is not stopped before device removal, and the host channel error is not addressed; both are on #215. GUEST MEMORY-PRESSURE RUNS STAY BANNED until the coordinator lifts the ban; merging this first piece does not lift it. No catalog status change.
## D3D9, surfaces · NATIVE PASS for #164 (card #213, merge `01e9fdf0`), on c02, trial 2026.11.30.6221 with HAL=1: TEST AND NOTE ONLY, NO DRIVER CHANGE. SHOWN ON THE GUEST: DXT1/3/5 dynamic and managed textures lock at all 7 mip levels, and levels 0 to 3 also lock by rectangle; level-0 draws give 0 wrong pixels in 43 draws; `d3d9.dll` refuses partial-block copies before they reach the driver. NOT SHOWN ON THE GUEST: the Dynamic+NotLockable refusal (no create call had both flags); the driver's own partial-block refusal (`d3d9.dll` refused first); the offset partial update (`d3d9.dll` never sent an offset); drawing from lower mip levels (all 36 attempts showed level 0; that is #217). NOTHING WAS COMPARED WITH WARP. The failed-unlock case is offline only. HOST: `journalctl -k` 18:55:23 to 18:59:00 shows 0 NVRM Xid lines. No catalog status change.
## KMD, shared surfaces · FIRST PIECE of #96 (card #96, merge `6e951163`): shared-surface MAP TRACE, OFF BY DEFAULT (`OSVGPU_INTERNAL_SHARED_MAP_TRACE`, default 0). The 64 MiB test switch is NOT in the patch. THE GUEST RUN on c02 (trial 2026.11.30.6220, aperture shrunk to 64 MiB) FAULTED THE SHARED HOST GPU TWICE: Xid 31 at 18:31:54 (`0x1_02383000`, `GPCCLIENT_T1_9`) and at 18:33:11 (`0x1_119d7000`, `GPCCLIENT_PROP_0`), both `FAULT_PTE` `VIRT_READ`, both from pid 1539267, which is c02's vGPU; the coordinator hard-stopped c02. The CAUSE IS UNKNOWN. A link to #158/#201 (a draw reading a GPU VA that is no longer mapped) is only an inference. The map/unmap order against Render and Submit was NOT shown, and the desktop-use counters were lost. NOTHING IS FIXED: the refused command is still refused; the rest is on #214 (blocked). GUEST MEMORY-PRESSURE RUNS ARE BANNED until the coordinator lifts the ban. HOST: the two later evidence boots showed 0 Xid: `journalctl -k` 18:35:56 to 18:37:30 (10 kernel lines) and 18:38:23 to 18:40:09 (23 kernel lines). No catalog status change.
## D3D10/11, pixel shaders · FIRST PIECE of #171 (card #171, merge `8cf86e27`): `Texture2DArray.GetDimensions` in a pixel shader now works, for the 2D-array size and mip-count queries only. ACTIVE IN DEFAULT BUILDS, including the miniport's packet check: the rule "array view needs a sampler" is removed in the UMD and in the miniport (shared `texture.h`). NATIVE on c01, trial 2026.11.30.6116: the bound-array size queries match WARP on a full view and on a partial view, 4 of 4; an empty slot reads zero. The `--empty-slots` PASS covers only the 7 cases the vGPU draws, not all 13. NOT FIXED: `Texture3D`, `Texture1D` and cubes. Their shaders are still refused, and cube sampling draws are still dropped. These are on #216. FROM READING THE CODE, NOT A RUN: once a pixel shader asks an array for its size, a bound sampler with LOD bias, a restricted LOD range or anisotropic filtering drops the draw; this is on #216. OTHER CASES: multisampled on #188, raw and structured on #189, array `SampleLevel`/`Load` on #194. HOST: `journalctl -k` 18:38:30 to 18:42:22 and 18:48:21 to 18:52:04 show 0 NVRM Xid lines. No catalog status change.
## D3D9, windowed present · FIRST PIECE of #169 (card #169, merge `b2c7225b`): FLIPEX refusal traced to our CreateResource2 (IsDisplayable, Flags2 0x8); diagnostic trace and note only; FLIPEX still fails. The NOTAVAILABLE comes from our driver: `create_resource2` refuses any non-zero `Flags2`; the return itself is inferred from the code and the traced arguments. The trace line is behind `OSVGPU_DDI_TRACE`, which is OFF by default, not behind the HAL switch; default behaviour is unchanged. NATIVE on c03, trial 2026.11.30.6312 (built from `93af644a` plus the trace line): the `flipex` back-buffer create carries `Flags2 0x8` (IsDisplayable) and the refusal is the code `0x8876086a`. The likely next refusal is the shared-resource flag (from reading the code, not run). The rest is on #210. HOST: `journalctl -k` 18:47:23 to 18:52:11 shows 0 NVRM Xid lines. The final merged tree did not run on a guest. No catalog status change.
## KMD, GPU memory · NATIVE CHECK for #158 (card #209, evidence only: no merge commit of its own; code under test `828452e0`), on c04, trial 2026.11.30.6407, default build, SAFE WORKLOAD ONLY: the `VaFree*` registry values were cleared before the run and read back and decoded with `tools/va_history.py` after it. DECODED: `VaFreeWhileQueuedCountTrace` read 16, meaning 16 free REQUESTS made while packets were queued (refused requests and retries count too; these are not completed frees). One record was decoded: a request to free cross-process (section-backed) memory, with one packet queued, 19.9 s after boot. The values were deleted before the workload and were absent after it; no guest value changed after the test, and it is not shown that the update code ran during the test. The full `VaHistoryTrace`, with its map records, was NOT read. The D3D11 test `test_d3d11_byte_targets` passed all 220 checks. NO OVER-COMMIT OR OTHER MEMORY-PRESSURE RUN took place. The guest memory-pressure ban stays in force until the coordinator lifts it. HOST: `journalctl -k` 18:52:19 to 18:56:07 shows 0 NVRM Xid lines. NOTHING IS FIXED: device removal under over-commit and the host Xid 31 are on #201. No catalog status change.
## D3D9, surfaces · FIRST PIECE of #164 (card #164, merge `3bdabccf`): DYNAMIC AND LOCKABLE DXT1/3/5 TEXTURES, OFFLINE ONLY, behind `OSVGPU_INTERNAL_D3D9_HAL=1` (OFF in default builds). Lockable DXT textures, with or without Dynamic, are now accepted; each lockable level has a shadow of the app's blocks. Dynamic + NotLockable is still refused, as before. A copy that would leave part of a DXT block inside the destination is refused, and a test covers it. LIMITS, found by reading the code and not run: a failed unlock leaves the DXT shadow out of step with video memory; an offset `UpdateTexture` (destination origin 4 texels from the source) changes the first mip level and is then refused, so it is a partial update, confirmed offline. NOTHING HAS RUN ON A GUEST. The native follow-up is #213; the rest of the work is on #204. No catalog status change.
## UMD, D3D10/11 · NATIVE PASS for #170 (card #206, merge `08a8ce86`), on c04, trial 2026.11.30.6406, default build: D3D11 devices were created with levels 11_0/10_1/10_0 (10_1 selected), with 10_1 alone, and with 10_0 alone. R8_UNORM and A8_UNORM render targets: all 200 comparisons against WARP (100 per format, at 16x4, 100x20, 513x257 and 1280x800) show 0 differing bytes; the WARP device is the reference driver type (`D3D_DRIVER_TYPE_WARP`), and the test does not print WARP's module name. A8 blending: every A8 blend case matches exactly. NOT RUN: the opt-in 4x profile; Direct2D or Edge drawing into A8; multiple render targets with a one-byte target; DWM use of A8 (DWM ran, but nothing shows it created or drew into an A8 target). Those are on #211. HOST: `journalctl -k` 18:30:49 to 18:35:03 has two Xid 31, at 18:31:54 and 18:33:11, both from pid 1539267, which is c02's vGPU (#96), not c04; c04 had none in that window. The 16:25 control shows its Xid 31. FOLLOW-UP CARDS: #211 (R8/A8 render targets, rest of #206: Direct2D/Edge drawing into A8, MRT with a one-byte target, DWM use of A8, opt-in 4x device creation) and #212 (test_d3d11_byte_targets wording of "default levels" and the older #170 note paragraph). TEST AND NOTE ONLY: NO driver change. No catalog status change.
## D3D12, GPU VA · TEST AND NOTE ONLY for #167 (card #167, merge `ebcfa094`): guest test for virtual submission through D3DKMT (`make wddm-virtual-native-test`, not in `make test`); NO DRIVER CHANGE. FIRST RUN, c04, GPU-MMU trial 2026.11.30.6405: it STOPPED AT VIRTUAL CONTEXT CREATION. Windows mapped the test buffers at `0x10000` and `0x11000`, but nothing was mapped on the host (map count 0). Our miniport refused `CreateContextVirtual` with `0xc0000017` (underlying `0xc0000001`). NOTHING WAS SUBMITTED, and none of the three test cases ran. The console was BLACK, as in #150's GPU-MMU boots; the cause is unknown and is tracked on #208. THIS IS NOT THE NATIVE PASS OF #100: do not read it as showing that submission or host mapping works. #175 holds the open questions and stays blocked on #182. HOST: `journalctl -k` 18:22:53 to 18:26:37 shows 0 NVRM Xid lines. No catalog status change.
## KMD, GPU memory · FIRST PIECE of #158 (card #158, merge `828452e0`), over-commit fix, first piece only: the miniport now keeps a GPU VA history (a 256-record ring of allocation-backing maps and free requests) and writes it to the registry as `VaHistoryTrace`; ACTIVE IN DEFAULT MINIPORT BUILDS, with no switch. It has NOT YET RUN IN A REAL KERNEL; the native check is #209. COUNTER: `VaFree*` counts free REQUESTS made with packets queued, including refused ones and their retries; it does NOT count successful frees. PROBE: `d3d11-aperture-pressure-test` now defaults to 96 MiB; GPU runs above that need `--allow-overcommit`. NOT FIXED: device removal under over-commit, and the host GPU fault (Xid 31). The rest is #201. NEW FAULTS: the host logged two more Xid 31 faults, at 18:31 and 18:33, from c02 during a #96 run with the aperture shrunk to 64 MiB. All guest memory-pressure runs are banned until #201 lands. HOST Xid FOR THE MERGE: offline only, so there is no guest run window. Offline checks: `make test`, `test_wire`, the miniport build, the replays and the UMD sweep, all exit 0. No catalog status change.
## KMD, display · FIRST PIECE of #161 (card #161, merge `2c58ef59`): the per-pixel loops of the stretched ramfb copy move into an optimised SSE2 object (`src/kmd/osvgpu_wddm_stretch.c`, the only miniport file built with -O2); the arithmetic, bounds checks and IRQL are unchanged. ACTIVE IN DEFAULT MINIPORT BUILDS, with NO SWITCH. NATIVE on c01, trial 2026.11.30.6114, one boot, while animating: 1024x768 copy 29.6 ms → 11.0 ms (copies per second 15.6 → 20.8 at the same 28.3 Presents per second); 1920x1080 copy 27.0 ms → 10.9 ms (the copy rates do not compare, because Presents fell from 28.3 to 21.8 per second in the new run). The "before" figures come from #128's earlier runs. PIXELS: 0 of 1,024,000 pixels differ at 1920x1080 (VNC picture against the guest's own capture); 1024x768 differs in 544 pixels in one picture, where a window clock was still animating. NOT SHOWN: no tearing result. Tearing, non-Present writes, full-screen and partial presents, and copy pacing are on #205. The 1:1 path does not use the new loops. HOST: `journalctl -k` 18:11:51 to 18:21:36 shows 0 NVRM Xid lines (the 16:25 control shows Xid 31). No catalog status change.
## UMD, D3D10/11 · NATIVE PASS for #153 (rest of #157), FIRST PIECE (card #162, merge `ac062dc3`), on c02, trial 2026.11.30.6218: opened-texture lock-path cases. SHARED TEXTURES: the same-process legacy share, the cross-process legacy share, and the keyed-mutex and NT-handle shares were each tested in `R8G8B8A8_UNORM` (FL 10_0) and `B8G8R8A8_UNORM` (FL 10_1). Each traced case shows 5 plain `copy` events into the opened texture, no `copy-gpu`, and 0 wrong pixels in the read-backs; the local controls used the ring (`copy-gpu`). WITHDRAWN: the earlier "keyed/NT refused" result was a bug in our test, which used a DXGI 1.0 factory; that claim is withdrawn, and #200 is closed. Do not repeat the refusal. NOT RUN: the opened primary and the standard surface (both on #199). LIMITS: keyed and NT shares were tested only between two devices in one process; only the legacy share was tested across processes; the `UpdateSubresource` evidence is timing only. HOST: `journalctl -k` 18:13:22 to 18:21:40 shows 0 NVRM Xid lines (the 16:25 control shows Xid 31). Guest Code 0, no bugcheck or minidump; c02 shut off. TEST PROGRAM AND NOTE ONLY: NO driver change, NOTHING CHANGES IN DEFAULT BUILDS. No catalog status change.
## UMD, D3D10/11 · FIRST PIECE of #170 (card #170, merge `f5c387dd`): R8/A8 render-target creation added (offline); GPU rendering into them not yet tested. `R8_UNORM` and `A8_UNORM` now report sample, render target and blend, and the driver creates one-level 2D default-usage render targets in them (with or without a shader resource view, block-linear backing). Nothing previously reported is withdrawn: the change only adds support. ACTIVE IN DEFAULT BUILDS, with NO SWITCH, in both the UMD and the miniport (the miniport clear drops its one-byte refusal). CHECKED OFFLINE ONLY: the tests check the clear and draw encoding, the format answers and the CPU copies (100x20 texels through upload, copies and `UpdateSubresource`); NO GPU PRODUCED PIXELS, so clear, draw and blend results are not shown. STILL REFUSED: typeless formats, mipmaps, arrays, multisampling, and shared, mapped or presented targets. NATIVE FOLLOW-UP #206: first check that default D3D11 device creation still succeeds (a capability answer changed), then compare R8 and A8 clear, draw, blend, sampling and readback against WARP. No catalog status change.
## UMD, D3D10/11 · NATIVE PASS for #155 (card #198, merge `be2b0cee`), on c02: DEFAULT BUILD 6216 creates FL 10_1 and 10_0 devices with and without the opt-in, every 4x level is 0, and the format dumps match release 6000. OPTED-IN BUILD 6217 (`OSVGPU_INTERNAL_RGBA8_4X=1`): all 85 readbacks per format (425 rows each) match WARP byte for byte, for RGBA8 and BGRA8 (WARP really WARP). REFUSALS: opted-in 4x creation of `R8G8B8A8_UINT`, `SNORM`, `SINT`, `R8G8B8A8_TYPELESS`, `B8G8R8A8_TYPELESS` (render target) and `R24G8_TYPELESS` (depth) fails with `0x8007000e` (E_OUTOFMEMORY), with no device removal. FEATURE LEVEL 11_0 IS NOT MET, whatever the card title says: the driver offers at most 10_1 (#189), and an 11_0-only request returns `0x887a0004`; the opted-in device is created at 10_1. RUNS: release 2026.11.30.6000 ran opted out only; trials 6216 and 6217 ran both opted out and opted in. Host: `journalctl -k` 18:06:41 to 18:11:34 shows 0 NVRM Xid lines (the 16:25 control shows Xid 31). Guest Code 0, no bugcheck or minidump; c02 shut off. TEST PROGRAM AND NOTE ONLY: probe gains `--dump-all`, `--device-levels` and `--refusals`; NO driver change, NOTHING CHANGES IN DEFAULT BUILDS. NO 4x MSAA support and NO Edge change are claimed. No catalog status change.
## VGPU-ROUNDS TOOL, display / sleep · FIRST PIECE of #160 (card #160, merge `be926ea6`): the repo tool `vgpu_rounds.py` now writes a `<pm>` element that turns off S3 and S4 (`disable_s3=1`, `disable_s4=1`) in every slot and base-builder domain. It AVOIDS the 0x116 VIDEO_TDR_FAILURE bugcheck after sleep and wake (found on c01, card #128); it does NOT fix it, and the driver still fails across sleep. MERGED IN THE REPO TOOL ONLY: it is not yet applied to the round slots, and no guest has booted with it. It takes effect only when a slot is redefined with the merged tool, which is the coordinator's step after the owner's review. Combined with #80's `<hyperv>` block, the tool test passes 38 of 38. Tested offline only (the tool test fails on the old tool; `make test` exit 0). NO DRIVER CHANGE. NATIVE CHECK: #202, blocked until a slot is redefined with the merged tool; not shown: what Windows offers after the change, and whether a base installed without the element behaves the same. No catalog status change.
## KMD, display · FIRST PIECE of #159 (card #159, merge `f8880330`): DIAGNOSTICS ONLY, NOT A FIX. ACTIVE IN DEFAULT BUILDS, it adds failure recording only: `RpcFailureTrace` (the exchange that poisons the RPC channel, written once after the mutex is released) and `CeTokenRefusalTrace` (the first 64 reply bytes when the copy-engine work-submit token is refused). It removes 12 `RpcLast*` registry writes that never took effect (they ran at APC_LEVEL under the fast mutex `rpc_mutex`). Statuses, retries and channel poisoning are unchanged; there is no retry. INVESTIGATION: the failing step is INFERRED from one capture, not shown: copy-engine stage 6, `GET_WORK_SUBMIT_TOKEN`, a successful request whose token was 0 (one occurrence). CAUSE UNKNOWN. The Code 43 was NOT reproduced and NOT fixed: one cold boot of trial 2026.11.30.6310 on c03 gave Code 0 (token 24, neither new record). XID TIMING ONLY: the original failure came about 74 s after c04's Xid 31 at 16:25:19; that is timing, not a link. NOT SHOWN ON A GUEST: neither new record has been written on a guest, and no test reaches the token-refusal record (it is only compiled); both are on #203. HOST: `journalctl -k` 17:59:30 to 18:02:38 shows 0 NVRM Xid lines; the 16:25 control shows Xid 31. No catalog status change.
## VGPU-ROUNDS TOOL, host config · NATIVE MEASUREMENT for #80 (card #80, merge `8fc1afd3`): the repo tool `vgpu_rounds.py` now gives round-slot domain XML a Hyper-V enlightenment block and the `hypervclock` timer (CPUID bits, synthetic MSRs and a reference clock; no device or PCI address changes). MERGED IN THE REPO TOOL; NOT YET APPLIED TO THE ROUND SLOTS on edi (the tool installed there lacks the change, and redefining the slots needs the owner's review). Measured on ONE slot, c02 (base b0004, release driver 2026.11.30.6000, vGPU only, one run each at unequal host load: two other round guests before, one after): one draw plus wait p50 276 µs → 85 µs; interrupt time 7.8 % → 0.49 % (busy samples only); DPC time did NOT drop (18.2 % → 19.1 %); interrupts/s 2.4x and DPCs/s 2.7x higher. Boot times not used (event 100 may not be from the measured boot). No driver change; no default-off switch (the block takes effect only when a slot is redefined with the tool); no catalog row; no follow-up card, the rest is the owner's decision. Not tested: games or desktop use, which flags matter, an equal-load repeat, a base built with the block. Host: `journalctl -k` capture 16:20 to 17:33:39 shows no NVRM Xid in the run window (its only Xid is the 16:25:19 control).
## UMD, D3D10/11 · NATIVE RUN for #140 (card #184, merge `1b7d2284`): creating the opted-in D3D11 device FAILED with `0x887a0020`, so no 4x target was created, cleared, drawn or resolved on the GPU, in either RGBA8 or BGRA8. Native run on c02, trial 2026.11.30.6208 from `55fb8b99` with `OSVGPU_INTERNAL_RGBA8_4X=1` and the per-process opt-in `OSVGPU_RGBA8_4X_QUALIFY=1`: `D3D11CreateDevice` returned `0x887a0020` for both formats (FL 10_1, exit 1). Opted out, and with the release 6000 driver, both formats report no 4x levels; the 1x control passes (exit 2). WARP (really the Microsoft Basic Render Driver, our UMD not loaded) passed 85 readback checks per format with exit 0. CAUSE NOT SHOWN in this run (no DDI trace was taken). The suspected cause from #75 (typed formats answer 4x while their typeless parents answer 0) was not confirmed here. #155 later fixed device creation; per #155's review, the fix needed the D24S8 flag and the UINT/SNORM/SINT answers, and it was not shown that the typeless parents were needed. The native pass of #155 is #198. Before #140, 4x RGBA8 had already been rendered and resolved natively through the Vulkan path (merge `efc7dc7f`), so this is not the first 4x work on a GPU. NO 4x MSAA support and NO Edge change are claimed. TEST PROGRAM AND NOTE ONLY: a test-only `--bgra8` probe mode and a middle-row dump; NO driver change, NOTHING CHANGES IN DEFAULT BUILDS. Host: `journalctl -k` over 17:30:30 to 17:34:05 has 0 NVRM Xid lines (the 16:25 control shows Xid 31). Guest: code 0, no bugcheck; c02 was shut off after the run.
## KMD, display · NOTE for #152 (card #152, merge `d07461b3`): a driver restart in the same boot (device disable then enable) still ends in Code 43. CURRENT DRIVER LIMITATION, not a fix and not a proven host limitation. Native run on c04, trial 2026.11.30.6404 built from `37366461` plus the diagnostic switch `OSVGPU_INTERNAL_UNLOAD_RPC=1` (NOT merged, no replays): a cold boot reached Code 0 with zero ring descriptors; on disable the host accepted the unload RPC (RM function 47, status 0), but both RPC ring descriptors stayed valid; enable then ended in Code 43, because the driver refuses the still-valid inherited descriptors before it sends anything. Recovery is a full shutdown and start, not run again in this session. The one untried route, writing new rings over the stale descriptors in BAR0, is #197 and needs the owner's authorization. NOT SHOWN: whether the plugin retires its ring mappings, whether the host would take new rings after function 47, what NVIDIA's guest driver does. Host: `journalctl -k` over 17:54:12 to 17:58:56 has 0 NVRM Xid lines (the 16:25 control shows Xid 31). NOTE ONLY: no driver code change, NOTHING CHANGES IN DEFAULT BUILDS.
## UMD, D3D10/11 · FIRST PIECE of #155 (card #155, merge `ceca6098`, rest on #196, native follow-up #198): with the 4x opt-in an FL 10_1 device is CREATED on our driver, and RGBA8 and BGRA8 4x clear and draw RUN ON THE GPU with resolve still on the CPU; DEFAULT builds still report 1x only. Device creation: with the opt-in, the typeless parents R8G8B8A8, B8G8R8A8 and R24G8 answer 4x, D24_UNORM_S8_UINT reports MULTISAMPLE_RENDERTARGET, and R8G8B8A8_UINT/SNORM/SINT answer render target plus 4x; native trial 2026.11.30.6214 on c02 (`OSVGPU_INTERNAL_RGBA8_4X=1` and per-process `OSVGPU_RGBA8_4X_QUALIFY=1`) created the opted-in FL 10_1 device, and opted-out devices still report 1x. GPU: RGBA8 and BGRA8 4x clear, draw and sample masks ran on the GPU. WARP (real WARP, Microsoft Basic Render Driver) matched byte for byte on the middle row (9 pixels) of each readback; the full 9x5 surface was checked against expected values, with rounding allowed on blended pixels. OPT-IN LIMIT: in the opt-in profile R8G8B8A8_UINT/SNORM/SINT report support the driver does not have; creating them is refused. NOT SHOWN: that the typeless parents are needed (the runs only showed they are not enough alone). The D24S8 flag and the UINT/SNORM/SINT answers are needed (throwaway diagnostic builds). NOT TESTED: a default build on the guest, other feature levels, 4x depth on the GPU, multisample loads, GPU resolve, Edge (no change is claimed for Edge). Host: journalctl -k 17:35:43 to 17:53:33 has 0 NVRM Xid lines (the 16:25 control shows Xid 31); guest code 0, no bugcheck; c02 shut off afterwards.
## UMD, D3D10/11 · FIRST PIECE of #156 (card #156, merge `13381eb4`, rest of #149): R8_UNORM border colours MATCH WARP; BC1 and BC3 do NOT pass (BC was run only on a DIAGNOSTIC build). R8_UNORM: all 4 border cases and the no-border control match WARP within 1 level with DEFAULT switches (trial 2026.11.30.6308), and the same on the diagnostic trial. BC1_UNORM and BC3_UNORM: default builds do not create them (CreateTexture2D 0x8007000e), so they ran only on diagnostic trial 2026.11.30.6309, built with OSVGPU_INTERNAL_BC3_SAMPLE=1 and OSVGPU_INTERNAL_BC1_SRGB_SAMPLE=1 (both off by default). On that trial BC3 differs from WARP: the orange point case in 256 pixels and the orange linear case in 136, by up to 2 levels; pixels that read only the border colour are within 1 level. The BC3 no-border control differs in 862 pixels by up to 3, so the border colour is not the cause, and the cause is NOT ESTABLISHED. BC1 draws were DROPPED in all 4 cases and in the no-border control (every pixel the clear colour): the driver admits BC1_UNORM only in pixel texture slot t1 with one sampler, and the test binds t0 and s0. TOTALS on 6309: 36 match, 4 differ (2 BC3, and 2 sRGB cases tracked on #154), 4 dropped, 0 not admitted, of 44. The card's done-when is met for R8_UNORM only; the BC rest is on #195. NATIVE RUN on c03, base b0004, round r0009. NOTE AND TEST ONLY: NO driver change, NOTHING CHANGES IN DEFAULT BUILDS. Host: journalctl -k over 17:49:40 to 17:52:40 has 0 NVRM: Xid lines; the 16:25 control shows Xid 31. Guest: code 0, no minidump, bugcheck or app fault; c03 shut off afterwards. NOT TESTED: BC textures in default builds (none are created), what Direct3D allows for BC3 decoding, and any other BC format.
## D3D9, desktop performance · INVESTIGATION RESULT for #143 (card #143, merge `1257a526`): the 4.18 s D3D9 64-clear span was NOT REPRODUCED in 8 rounds on c01; CAUSE UNKNOWN, NOTHING FIXED. Eight clean rounds do NOT show that it cannot recur: even if the problem hit one round in four, 8 clean rounds would still happen about 10% of the time. THE ORIGINAL: 4.177 s in one round on c02 (trial 2026.11.30.6201, an older driver, run with `--warp-reference`), with no CPU clock around the span. THIS NATIVE RUN: c01, trial 2026.11.30.6113 with `OSVGPU_INTERNAL_D3D9_HAL=1`, base b0004, one boot, 4 processes x 2 rounds, all failures=0. The GPU span was 0.104 to 0.190 s, inside the CPU-measured span in 8 of 8 rounds (the CPU span longer by 0.4 to 9.0 ms); issuing the clears took 20.2 to 76.7 ms. TEST AND NOTE ONLY: the test now takes a CPU clock around the span and prints issue time, the longest Clear, when each stamp's data was read and whether the GPU span fits in the CPU span, so a recurrence can be diagnosed; pass/fail is unchanged. NO driver change, NOTHING CHANGES IN DEFAULT BUILDS. Host: `journalctl -k` over 17:45:48 to 17:49:01 has 0 `NVRM: Xid` lines; the 16:25 control shows Xid 31. Guest: no minidump, bugcheck, display event or app error. c01 shut off afterwards. NOT TESTED: the `--warp-reference` flag of the original round, a WARP comparison, and a GPU span shorter than the CPU span (the check is one-sided). No card holds a rest: if a multi-second span recurs, a new card gets the new output.
## UMD, D3D10/11 · NATIVE RUN for #187 (native pass for #147, card #187, merge `674ae5fb`): RESULT FAIL, 38 FAILURES UNDER THE ORIGINAL CHECKS. NOT A PASS. Ring uploads into each level of an RGBA8 and a BGRA8 mip chain (1280x800 down to 1x1, the COPY_COLOR_LEVEL path of #147): all 11 levels read back and sample with 0 wrong texels against the CPU model, on the vGPU and on WARP, in both formats. GENERATEMIPS DOES NOT MATCH WARP: levels 0 to 3 differ by at most 1; from level 4 down the difference grows, up to 2 at 80x50 and up to 48 at 2x1 and 1x1 (#193). 24 uploads failed only because the queued load was shorter than the test's own 50 ms floor (#192). LIKELY CAUSE, NOT ESTABLISHED: the vGPU rounds exact halves up, while WARP rounds to the nearest even value; at odd sizes the vGPU blends neighbouring texels, while WARP (inferred, its bytes were not saved) averages 2x2 blocks and drops the last row or column. D3D11 leaves the GenerateMips filter to the driver, so no driver bug is shown. NATIVE RUN on c04: trial 2026.11.30.6403 from `6a00406d`, default switches, four runs on one install. Run 3 is the result reported here, under the original checks. Run 4 loosened the checks, and its PASS is VOID. Test and note only: NO driver change, NOTHING CHANGES IN DEFAULT BUILDS. Host: `journalctl -k` over all four run windows has 0 `NVRM: Xid` lines; the 16:25 control shows Xid 31. NOT SHOWN: which path level 0 took (ring or wait), a packet trace, and any run of the committed executable. The card's done-when (GenerateMips matches WARP) is NOT met; #193 and #192 hold the rest.
## UMD, D3D10/11 · FIRST PIECE of #154 (card #154, merge `13c09086`): with a custom BORDER colour, linear filtering of sRGB textures differs from WARP by up to 2 levels in 28 RGBA8 and 2 BGRA8 pixels of 4096. THE DIFFERENCE IS LOCATED IN THE VGPU'S LINEAR FILTERING OF SRGB TEXTURES, WITH THE HEADERS THIS DRIVER WRITES; THE BORDER AND ITS SRGB COPY ARE RULED OUT. FULL CAUSE NOT KNOWN, NOT SHOWN TO BE HARDWARE BEHAVIOUR, NOT SHOWN TO BE WITHIN DIRECT3D TOLERANCE (the rest is on #191). TEST AND NOTE ONLY: NO driver change, NOTHING CHANGES IN DEFAULT BUILDS. NATIVE RUN on c03: trial 2026.11.30.6308 from `3c67ab2b`, round r0009, base b0004, default switches, one run each. With a border colour that 8-bit texels hold exactly, the vGPU draws the same picture as plain texels with no border, and those texels differ from WARP at the same 28 and 2 pixels. The vGPU decodes sRGB before filtering, as the spec requires, so the decode order does not explain the difference. NOT MEASURED: the filtering precision, where the loss starts, whether a header or sampler field changes it, and what NVIDIA's driver does. One 4x4 pattern, 64x64 output, FL 10_0. Host: `journalctl -k` over 17:38:44 to 17:42:24 has 0 `NVRM: Xid` lines; the 16:25 control shows Xid 31.
## UMD, D3D10/11 · native pass for #177 (card #177, merge `04a0fe1e`): the rest of the empty shader-resource slot cases on c04, trial 2026.11.30.6402 (built from `6ad97a38`, default switches), NATIVE TESTS AND NOTE ONLY, NO driver change, NOTHING CHANGES IN DEFAULT BUILDS. MATCHES WARP (4 of the 16 `--empty-rest` cases): empty custom-BORDER null slot (1, .25, 0, .5) with point and with linear filtering; empty vertex-shader `Texture2D` load and size; empty vertex-shader typed `Buffer` load. On the D3D10 runtime path (`test_d3d10_default_sampler --empty-slot`), both empty-slot lines (`Texture2D` sample and size) match WARP. CUSTOM-BORDER CONTROL DIFFERS ONLY IN ALPHA: the bound custom-border picture's first pixel is `0x7f` on the vGPU against `0x80` on WARP (R, G, B `ff/40/00` on both). Only the first pixel was compared; the point and linear picture hashes differ, and #149 measured within one level in another trial. MULTISAMPLED SHADERS: `Texture2DMS` with `ps_4_0` and `ps_4_1` (2 cases) is rejected and the device is removed (`0x887a0005`), see #188. NOT RUNNABLE, NO FEATURE LEVEL 11_0 DEVICE (`0x887a0004`, 6 cases): raw and structured `ps_5_0`, `Texture2DMS` load and size, compute `Texture2D` and compute buffers, see #189. REFUSED AT CREATION (`0x80070057`, 4 shaders): raw and structured `ps_4_0`, two `cs_4_0`; the refusal came before any view existed, so no control ran, and the vGPU reports SM4 raw, structured and compute cap 0 (WARP 1), see #189. Cube, 3D and 1D cases stay on #171. The WARP runs used `D3D_DRIVER_TYPE_WARP`. NOT SHOWN: the bound D3D10 sample picture differs from WARP somewhere (first pixel the same; pictures not kept); no screenshots, pixel and compute readbacks only. HOST: no Xid, `journalctl -k` 17:25:40 to 17:33:10 (both boots, 114 kernel lines, 0 `NVRM: Xid`); guest code 0, no bugcheck, display reset or app error; c04 shut off (`virsh domstate`). Note: `windrivers2/notes/d3d-empty-sampler-refusals-20261130.md`.
## D3D12, GPU VA · first piece for #150, measurements only on c01, NOT a fix, NO driver change, NOTHING CHANGES IN DEFAULT BUILDS (card #150, merge `be36edd1`): trials 2026.11.30.6107 to 6109 on round r0009, base b0004, each from `a3543d56` with throwaway probe code that is not in the tree and `OSVGPU_INTERNAL_GPUMMU=1` for the trials only (default 0). ALIGNMENT: in the layer's own VA space only starts aligned to 256 KiB were accepted (64 KiB at `0x700040000` and `0x700080000` accepted; `0x700010000` and `0x700020000` refused with `0x1a`); the 64 KiB and 128 KiB big-page spaces were never given the starts that would test this rule. ADDRESS 0 was refused (2 MiB, tried in the default space only), so no reservation tried there can contain VidMm's first mapping at `0x10000`. NOTHING MAPPED: the layer's reservation was refused with `0x1a` in all three boots, and the probe's map step never ran. FREES: a free was sent for each accepted reservation; its result was not recorded. CONSOLE: the session processes ran and the device showed code 0, but the console was BLACK in all three boots; the cause is NOT determined and GPU-MMU is not shown to cause it. HOST: no Xid, from `journalctl -k` for 17:14:30 to 17:25:00 (116 kernel lines, no `NVRM: Xid`) with the 16:25 control showing the known Xid 31; `dmesg` counts are not used as evidence. NOT A NATIVE PASS OF #99: this does NOT fix the mapping and does NOT unblock #175 or the D3D12 chain. The fix and the #99 native pass are on card #182. Not tested offline: note only (one note section, +81 lines in `windrivers2/notes/d3d12-gpuva-host-interface-20261129.md`); no miniport build or Wine replays were run.
## Screen stream, NVENC · NATIVE PASS for #133 (card #186, merge `bd02b556`): the screen-stream colour-pass programs, luma and chroma, run on a guest GPU and their NV12 output is byte-identical to `nvenc_in_tile_bgra` at 1280x800 and 1920x1080. FIRST PIECE OF EVIDENCE, NOTE AND TEST ONLY: NO driver change, NOTHING CHANGES IN DEFAULT BUILDS (the programs and compiler ops are from merge `2d1abfd7`). NATIVE RUN on c01: trial 2026.11.30.6111, built from `2d1abfd7` plus the new runner (tree `7df7a2b3`), round r0009, base b0004, with `OSVGPU_INTERNAL_SPIRV_COMPUTE=1` and `OSVGPU_INTERNAL_PROCESS_COMPUTE=1` (both default 0; set for the trial only). DISPATCH: both programs went through the general-compute launch (command 47) on a private context bound to a process compute space, not the Vulkan compute path; four launches: 80x800 and 80x400 groups, then 120x1080 and 120x540. COMPARISON: NV12 output compared byte for byte with `nvenc_in_tile_bgra` of the same input: 0 bytes differed out of 1,536,000 (1280x800) and 3,133,440 (1920x1080); both buffers pre-filled with `0xa5`; only 1920x1080 has padding (23,040 bytes). HOST: no Xid. `journalctl -k` for 17:34:50 to 17:38:00 has 52 kernel lines and no `NVRM: Xid` line; the 16:25:00 to 16:26:00 control shows the Xid 31 of 16:25:19; `dmesg` is not used. GUEST: device code 0 before and after, no minidump, bugcheck, display or TDR event; c01 shut off afterwards. NOTE: `windrivers2/notes/screen-stream-capture-20261130.md`; the runner is `make capture-native-test`, not part of `make test`; queue `tmp/qualification-queue/goal6/card186/`. LIMITS: one run, with a linear test buffer (not a tiled or live desktop surface); no speed measurement; no capture channel or escape (not built yet) and no encoder reading the picture: all of that is #181, which holds the rest of #133.
## UMD, D3D11 · NATIVE PASS for #165 (card #183, merge `dbcdcd2f`): a one-row UpdateSubresource with source row pitch 0 updates the whole row and keeps the D3D11 device, on c03, on our adapter and on WARP. NOTE AND TEST ONLY: NO driver change, NOTHING CHANGES IN DEFAULT BUILDS (the fix itself is in merge `49fb23b5`, active in default builds with no switch). NATIVE RUN on c03: trial 2026.11.30.6307 from `55fb8b99` (contains #165), round r0009, base b0004, default switches; `test_d3d11_byte_textures` (`make d3d11-byte-textures-test`) run once on our adapter (FL 10_1) and once with --warp, same boot. Both print PASS checks=43 failures=0 and exit 0. ZERO-PITCH CASES, on both adapters: RGBA8 256/256 row bytes updated, A8 64/64, R8 64/64; other_bytes_changed=0; removed reason 0x00000000 before the update, before Flush, after it and at the end. Before the fix (#163) all three removed the device with 0x887a0020. The WARP run creates all four devices with D3D_DRIVER_TYPE_WARP and a null adapter, so it is really WARP (its output prints no adapter name). HOST: `journalctl -k` over 17:29:15 to 17:33:20 has no NVRM: Xid line (59 kernel lines); the control 16:25:00 to 16:26:00 shows the Xid 31 of 16:25:19. GUEST: Code 0, no minidump, no bugcheck 1001, no display 4101, no application fault. LIMITS: pitch 0 was not run on a guest for BC formats, mip levels or boxed 1D textures; the pitch the runtime passes to the driver was not traced. R8 and A8 render targets still fail on our adapter (0x8007000e): #170. Note: `windrivers2/notes/d3d11-byte-textures-20261130.md`; queue `tmp/qualification-queue/goal6/card183/` (v2 patch, SHA-256 62d946e8…1fbc). c03 shut off afterwards (reviewer's read-only `virsh domstate`, about 17:37).
## UMD, D3D10/11 · NATIVE PASS for #132 (card #180, merge `1135fa7d`): sRGB and typeless RGBA8/BGRA8 UpdateSubresource uploads read back the exact bytes on c03, with no host Xid. FIRST PIECE OF EVIDENCE, NOTE AND TEST ONLY: NO driver change, NOTHING CHANGES IN DEFAULT BUILDS. NATIVE RUN on c03: trial 2026.11.30.6306 from `039b28c1`, round r0009, base b0004, default switches; new standalone test `test_d3d11_format_upload` (`make d3d11-format-upload-test`), run once with --warp and once on our adapter (FL 10_1). Formats: R8G8B8A8_UNORM_SRGB, R8G8B8A8_TYPELESS with an sRGB view, B8G8R8A8_UNORM_SRGB, B8G8R8A8_TYPELESS with a UNORM view, plus an RGBA8 UNORM control; each a 256x128 DEFAULT texture, SRV-only and SRV+RT. RESULT: PASS, 40 checks, 0 failures on our adapter and on WARP; all 131072 bytes of each of the 10 textures matched; draws queued before the update saw the old texel and draws after it the new one; no device removal; Code 0, no minidump, no bugcheck 1001, no display 4101, no application fault. HOST: `journalctl -k` over the run window 17:24:30 to 17:28:30 has no NVRM: Xid line (72 kernel lines); the control window 16:25:00 to 16:26:00 shows the Xid 31 of 16:25:19, so the command does see Xid lines. `dmesg` is not used. LIMITS: for 7 of the 10 textures nothing shows the update was ordered against draws still running, or that it avoided a lock: their loads finished in 7.4 to 9.4 ms and the update call took 3.2 to 5.8 ms, so no overlap is measured. Only 3 cases (the RGBA8 control with both bindings, and RGBA8 sRGB SRV-only) showed the update returning beside 44 to 74 ms of queued work. WARP waited in all 10. NOT RUN: mip levels, arrays, BGRX8 and shared textures. Note: `windrivers2/notes/d3d11-format-upload-20261130.md`; queue `tmp/qualification-queue/goal6/card180/` (v2 patch, SHA-256 42e601a8…c774). c03 shut off afterwards (reviewer's read-only `virsh domstate`).
## UMD, D3D9 · NATIVE PASS for #135 (card #176, merge `22161fab`): D3D9 occlusion queries return exact sample counts on the GPU, with no host Xid. NOTE ONLY: NO driver change, NOTHING CHANGES IN DEFAULT BUILDS (the feature stays behind the default-off switch `OSVGPU_INTERNAL_D3D9_HAL`). NATIVE RUN on c01: trial 2026.11.30.6110 from `6ad97a38` (which has #135, `a3543d56`), round r0009, base b0004, built with `OSVGPU_INTERNAL_D3D9_HAL=1`; reset, install, cold boot. The switch was on in both the miniport and the user-mode driver; this is INFERRED from the driver's behaviour, because no build record was saved. TESTS: `test_d3d9_window_ops query` and `test_d3d9_window_ops occlusion`, each run ONCE; both PASSED, 0 failures. COUNTS: all 11 occlusion counts came from the real GPU and match the values expected from the test's shapes and its alpha and depth settings: Clear only 0; 100x80 gives 8000; half outside 400; overlapping 11600 and 1700; alpha test 4000; depth: empty 8000, hidden 0, half hidden 4000; 5000 draws 80000, and the first 100 of them 1600. REPORT BUFFER: the 5000-draw case exercised the wait when the 4096-slot report buffer fills. HOST: no host Xid. The evidence is the coordinator's journalctl capture `host-xid-journal-1620-1733.txt` (16:20 to 17:33), not dmesg. Its one Xid is at 16:25:19, before this run, and it is the control event. NOT COMPARED WITH WARP: there was no WARP comparison and none is claimed. LIMITS: this was ONE run; the test's draws had no textures, so counting with TEXTURED_DRAW has been tested OFFLINE only, and it stays open in the note's "Not done" list (card #176 names no follow-up card). The note is `windrivers2/notes/d3d9-windowed-present.md`; it also fixes the ring-wait sentence. Guest shut off afterwards.
## UMD, D3D9 · FIRST PIECE of the native pass for #117 (card #178, merge `bf504c44`): test and note only, NO driver change, NOTHING CHANGES IN DEFAULT BUILDS. The run covers the stage 0 combiner operations that #117 (merge `1bb1a496`) put behind the default-off switch `OSVGPU_INTERNAL_D3D9_HAL`. THE PIECE: `test_d3d9_textured_draw` now makes its own textures for the stage 0 combiner cases (an earlier case had overwritten the shared texture), prints the adapter it ran on, and `windrivers2/notes/d3d9-combiners-20261130.md` records the run and its limits. NATIVE RUN on c02: trial 2026.11.30.6207, built from `1bb1a496` with `OSVGPU_INTERNAL_D3D9_HAL=1` (a HAL build), round r0009, base b0004. `d3d9.dll` created a HAL device with the new caps (`TextureOpCaps=0x039effff`). After the test fix, `test_d3d9_textured_draw` passed all 91 checks, including all 51 combiner checks; the largest difference was 1 level, against a tolerance of 2. The first run had 23 failed check lines: 22 of the 24 A8R8G8B8 combiner cases and the alpha-test case, all caused by the test's shared texture being overwritten, not by the driver. The cache counts (48 programs built, 3 cache hits, 16 evictions) come from replaying the cache lookup, not from a guest counter; no evicted program was requested again, so rebuilding after eviction was not exercised. NO WARP COMPARISON: `--warp-reference` picked our own adapter, so these results match only the formulas written in the test, NOT WARP; the WARP comparison is #185. Host: the host journal (journalctl) shows no Xid; the guest ended with Code 0 and no minidump, and c02 was shut off afterwards. OFFLINE after the merge: `make test` with the switch at 0 and at 1, `test_wire`, a `-Werror` build of the test, and the UMD sweep 34 of 34 both ways. NOT SHOWN: SM2/SM3 shader support (that is #172), a WARP match, and the rebased test build (the guest ran the build from before the #166 rebase, so the rebased test has not run on a guest). The rest of the card is #185.

## UMD and KMD, D3D10/11 · FIRST PIECE of #147 (merge `6fc89cda`): uploads into each level of a block-linear RGBA8/BGRA8 mip chain go through the upload ring, ACTIVE IN DEFAULT BUILDS, with no switch. THIS IS A KERNEL CHANGE. THE PIECE: `UpdateSubresource`, and copies from CPU-readable linear texels, into any level of a block-linear RGBA8 or BGRA8 mip chain without array layers no longer take the waiting lock. They send a new miniport packet, `COPY_COLOR_LEVEL` (command 51), which the UMD uses only when the miniport reports features3 bit `0x04000000`. The miniport copies into the level at its layout offset, and refuses arrays, a mismatched descriptor or channel order, a level out of range and a rectangle outside the level. `COPY_COLOR` still refuses a chain. PRESERVED: textures opened with OpenResource are still refused (#153), and one-byte formats never reach the ring. THE REST is on #179: array textures, BGRX8, one-byte and block-compressed formats, the 16-bit, 10-bit and float formats, `GenerateMips` and `ResourceIsStagingBusy`. TESTS, OFFLINE ONLY: both UMD sweeps passed 34 of 34 (HAL 0 and 1); the miniport build and the three Wine replays passed, including `test-wddm-c6-callbacks`, which checks the copy at all five levels of a 1280x800 chain and 12 bad requests; the reviewer's deliberate breakages were caught in 8 of 9. The one not caught was the "at least two levels" refusal, which no test covers. NOT SHOWN: no guest run. Nothing shows that the GPU writes a mip level correctly, or that a later draw sees it. NATIVE FOLLOW-UP: #187. Patch SHA-256 `32e8b4a2…82da`. Catalog: no row added, no status change.

## Compiler, screen stream · FIRST PIECE of #133 (merge `2d1abfd7`): colour-pass programs for the screen stream, BGRA/BGRX to NV12 in NVENC's input layout (luma and chroma, OFFLINE ONLY); the general and image compute profiles also take constant `OpShiftRightLogical` and `OpBitwiseAnd`. THE PIECE: `src/capture_program.c` assembles two SPIR-V compute modules (luma and chroma) with three storage buffers (source, picture, parameters); they are linked only into the tests. THE COMPILER CHANGE IS NOT BEHIND A SWITCH: it is in every compiler build. In the Vulkan ICD this profile is reached only through compute paths that are off by default (`OSVGPU_VULKAN_TEST_COMPUTE` is 0 outside fixture builds; the KMD compute switches default to 0), so no default guest behaviour changes. NO CAPTURE CHANNEL, NO ESCAPE AND NO KERNEL CHANGE in this piece: no miniport, `wire.c`, `draw.c`, escape or switch change. The capture channel, the escape, the client wiring and the native proof are on #181. TESTS, OFFLINE ONLY: `test_capture_program` (now in `make test`) interprets every invocation of the exact SPIR-V modules; the whole output equals `nvenc_in_tile_bgra` byte for byte at 8 sizes from 16x2 to 1920x1080 with an odd source pitch, with no out-of-bounds access or double write, and four deliberately broken generators each fail it. The Wine compile check gives 1520 code bytes for luma and 1952 for chroma (limit 2048; 24 GPRs each); it is run separately, not by `make test`. `make test` off and on, `test_wire`, miniport build off and on, the three Wine replays and both UMD sweeps (34 of 34) all exit 0. NOT TESTED: nothing ran on a GPU; the interpreter runs the SPIR-V, not the SM89 code; speed is not measured. STILL BLOCKED, now waiting on #181: #124, #125 and #127. Patch SHA-256 `b6d699f8…4a74c3`. Catalog: no row added, no status change.

## UMD, D3D10/11 · FIRST PIECE of #140 (merge `f726423e`): real 4x MSAA for BGRA8 in the default-off 4x qualification profile; the rest is on #155. DEFAULT BUILDS UNCHANGED: they still report 1x only for every format, so Edge sees NO change and this is NOT 4x MSAA support. THE PIECE: with `OSVGPU_INTERNAL_RGBA8_4X=1` and the per-device opt-in `OSVGPU_RGBA8_4X_QUALIFY=1`, the UMD answers one 4x quality level and MULTISAMPLE_RENDERTARGET for `B8G8R8A8_UNORM` and `_SRGB`, admits 4x render targets with the RGBA8 sample storage, and `ResolveSubresource` resolves them on the CPU to a 1x surface of the same channel order. The miniport, `draw.c` and `wire.c` use one predicate (`osvgpu_4x_color_format`) for the render target, allocation and clear checks, plus `osvgpu_encode_c997_4x_color_clear`. BGRA8 with 4x depth stays refused at bind. TESTS, OFFLINE ONLY: a CPU model wrote the samples, not a GPU; nothing was compared with WARP and nothing ran on a guest. The 4x callback fixture now also runs BGRA8 clear, draw and resolve with R != B, so a channel swap changes the bytes; `test_draw_bgra8_4x` checks the packets (format 0xcf / 0xd5; short backing, BGRX8 and other formats refused); the legacy allocation-formats harness checks miniport admission with the switch off and on; UMD sweep 34 of 34 both ways, `make test` both ways, `test_wire`, miniport builds and replays, all exit 0. NOT COVERED: no committed test covers a BGRA8 sRGB 4x target; sample masks and 4x depth are tested only with RGBA8; no replay runs the miniport's BGRA8 4x clear (only its encoder is tested); typeless parents still answer 0 at 4x, and the runtime may refuse device creation until they answer (see `notes/edge-skia-msaa-20261130.md`, #75). The native follow-up is #184 (it needs a probe mode for BGRA8 first). Patch SHA-256 `708b7948…92f6`. Catalog: no row added, no status change.
## UMD, D3D11 · REGRESSION FIX for #141 (card #165, merge `49fb23b5`): a one-row `UpdateSubresource` with source row pitch 0 no longer removes the D3D11 device. ACTIVE IN DEFAULT BUILDS; user-mode driver only, no switch, no kernel or wire change. THE FIX: the new `osvgpu_update_row_pitch` takes the row's length as the pitch when one row is copied (one row of blocks for BC), for every format, in both update paths (`osvgpu_update_untimed` and `osvgpu_update_mip_resource`) and their compressed branches. The check that the pitch is at least one row's length now applies only when more than one row is copied. Multi-row calls with a short pitch are still refused with `E_INVALIDARG`, before any lock. BEFORE THE FIX: a one-row update with pitch 0 removed the device for A8, R8 and RGBA8. A8 and R8 were a regression from #141; RGBA8 already failed before it. The #163 guest run showed the removal (`0x887a0020`), and the #163 reviewer confirmed A8 offline by running the code from before #141. TESTS, OFFLINE: one-row pitch-0 cases for A8, R8 and RGBA8 (linear), for linear BC3, for RGBA8 and BC3 mip chains (tiled), and through the upload ring; each fails without the fix. Two-row short-pitch calls must still be refused, with no lock and no byte written. The guest test `test_d3d11_byte_textures` now judges the zero-pitch cases: one check per format, passing only when the removed reason is S_OK after the update and at the end, the whole row matches and no other byte changed. A full run is 43 checks. Offline runs: `make test` with the D3D9 switch at 0 and 1, `test_wire`, UMD sweep 34 of 34 with the switch at 0 and 1, and `make d3d11-byte-textures-test` with -Werror, all exit 0. NOT VERIFIED: the fix has NOT run on a guest or on WARP, and neither has the new judging. The native follow-up is #183: `PASS checks=43 failures=0` and exit 0 on our adapter and on WARP, the row updated with removed reason 0, and no Xid on the host. The guest cause is deduced: the pitch the runtime passes and the driver's HRESULT were not traced. BC on a guest and BC1 offline were not run. Texture creation with one-row initial data and SysMemPitch 0 has the same kind of check and is still open on #173. Patch SHA-256 `36480bb6…c4bf`. Catalog: no row added, no status change.
## UMD, D3D10/11 · FIRST PIECE of #132 (merge `52f5077f`): test and note only, NO driver change, the rest is on #147. The upload-ring test now asserts the format of each ring surface, and the note records what still locks. sRGB and typeless RGBA8 and BGRA8 ALREADY took the upload ring before this change (creation stores them as UNORM of the same channel order, and eligibility goes by that storage format); this change adds the test, not that behaviour. The new cases set the texture formats by hand and do not call `CreateResource`; textures opened with `OpenResource` are still refused (#153). Still on the lock path, on #147: mip chains and array layers, every format other than RGBA8 and BGRA8 and their sRGB and typeless forms, shared and presentable textures, `ResourceIsStagingBusy`, and `GenerateMips`. OFFLINE ONLY, nothing native: UMD sweep 34 of 34 with the D3D9 switch off and on, with 4 ring PASS lines in each sweep; `make test` both ways, `test_wire`, the miniport build and three replays, all exit 0, on tree `be2c00df`, before the rebase over #117 and #166, which was not rerun. Limits from the reviewer: the ring checks `BIND_PRESENT` and `scanout_primary`, not `resource->presentable`, so an optional primary that the driver declines to flip would not be caught; this was not probed. Native follow-up: #180, one short guest run of sRGB and typeless uploads, checking that exact bytes read back and no Xid. Patch SHA-256 `f9919809…d3d5`. Catalog: no row added.
## UMD, D3D9 · NATIVE PASS for #138 (card #166, merge `93393db5`): test and note only, NO driver change, nothing changes in default builds. The seven narrow formats of D3D9 dynamic textures (L8, A8, R5G6B5, A1R5G5B5, X1R5G5B5, A4R4G4B4, A8L8) behind the default-off switch `OSVGPU_INTERNAL_D3D9_HAL` were run once on c04: trial 2026.11.30.6401 built from `88a56830` with that switch at 1 and `OSVGPU_DDI_TRACE=1`, default switches otherwise. CREATION AND LOCKS: `d3d9.dll` created all 7 formats as dynamic video-memory textures, and each got its 5 driver Lock calls with the expected flags and rectangles. PIXELS, reported as two groups: 42 drawn-pixel comparisons of all 4096 pixels each, largest channel difference 0, and 7 exact read-only lock checks; all 49 had 0 wrong. The whole textured-draw test also passed its 40 checks. PARTIAL UPDATES: a partial update after a draw kept the earlier draw intact in all 7 formats. TRACE: the trial-only trace patch added THREE trace calls, two in lock and one in unlock; it is not in the repo. Guest: code 0, no bugcheck, no display reset; c04 confirmed shut off with `virsh domstate` and reset to base. LIMITS: the earlier-draw check uses one small 64x64 quad, so it does not test the wait while the GPU is busy; the process exit code is not recorded, so PASS comes from the test's own line. NOT RUN: mip levels, lockable non-dynamic textures, `UpdateSurface` before a lock, a failing `LockCb`, Dynamic with NotLockable, and the WARP reference. The rest of #138 is on #164. Offline checks on the merged tree (merger): `make test` with HAL 0 and 1, `test_wire`, UMD sweep 34 of 34 both ways. Patch SHA-256 `53f61967…e0e0ae`. Catalog: no row added, the code is behind a default-off switch.
## UMD, D3D9 · FIRST PIECE of #117 (merge `1bb1a496`): more fixed-function texture stage 0 operations, behind the default-off switch `OSVGPU_INTERNAL_D3D9_HAL` (off in default builds). Stage 0 now takes every `D3DTOP_*` except PREMODULATE and the two bump-map operations, with ARG0 in MULTIPLYADD and LERP, `D3DTA_TFACTOR`, and the COMPLEMENT and ALPHAREPLICATE modifiers, through generated SM4 combiner shaders (`osvgpu_d3d9_combiner.h`). THIS IS NOT SM2/SM3 SHADER SUPPORT: there is no pixel-shader front end, no shader DDIs and no shader constants. SPECULAR, TEMP and CONSTANT, a stage 1 and PREMODULATE and bump stay refused. The rest of the card is #172. BEHAVIOUR CHANGE, switch on only: with no texture bound, newly handled stage settings that do not name the texture now run, except that they are refused when stage 1 is enabled or when a draw has more than 1024 vertices (819 with the alpha test); before, these draws drew the diffuse colour. OFFLINE checks only, nothing ran on a GPU: the host test `test_d3d9_combiner` ran 2527 cases (1731 distinct SPIR-V modules) and `spirv-val` passed on all modules; `make test` with the switch at 0 and 1, `test_wire`, the miniport build, the three Wine replays, the window-ops build, and the UMD sweep 34 of 34 with both switch settings. NOT SHOWN: the 24 stage settings times 2 formats, no-texture and alpha-test cases in `test_d3d9_textured_draw` have not run anywhere, so their expected values are not checked against WARP; whether d3d9.dll still gives a HAL device with the new caps is not shown; the program cache holds 32 entries, so a cycle of more than 32 recompiles. Native follow-up: #178 (run `test_d3d9_textured_draw`, including `--warp-reference`, confirm the HAL device, and exercise cache eviction). Patch SHA-256 `f6bd0dc7…58ea`. Catalog: no status change.
## UMD, D3D10/11 · empty shader-resource slots of any type now read the hardware's all-zero null texture header, and GetDimensions on an empty slot reports 0 (rest of #103; card #145, merge `88bbd32d`): an empty slot now leaves the SRV mask, so the zero texture, the zero buffer view for empty Buffer slots and the declaration reader are no longer used (the zero constant buffer stays); with no view bound in a stage, an anisotropic sampler falls back to the default one. ACTIVE IN DEFAULT BUILDS; user-mode driver only, no kernel, wire, packet or switch change. OFFLINE checks, all exit 0: new `test_empty_texture_slot`, `make test` with the switch at 0 and 1, `test_wire`, the miniport build, `test-wddm-c6-callbacks`, `test-wddm-stop`, `test_wddm_present_pitch`, UMD sweep 34 of 34. ONE NATIVE RUN on c01 (trial 2026.11.30.6106, default switches, `test_d3d11_default_sampler --empty-slots`, each case on its own device, compared with WARP and with release 6000). MATCHES WARP (all zero): empty `Texture2D` sample and load; `Texture2DArray` sample (release dropped the draw); typed `Buffer` load; `Texture2D` with 16x anisotropic; `Texture2D` with white BORDER outside 0..1 (release drew the border colour). `GetDimensions` on an empty `Texture2D` returns 0, also after unbinding (release returned 1x1); size queries report 0 on the GPU ONLY for `Texture2D`, not for arrays or cubes. STILL BROKEN, card #171: any draw that samples a `TextureCube` is dropped; a shader with a `Texture3D` or `Texture1D`, or a `GetDimensions` on an array or cube, is rejected at creation and the device is removed. NO GPU RESULT: multisampled, raw and structured buffer slots; empty vertex-shader slots, compute, the D3D10 runtime path and a custom-border null slot (native follow-up #177). The `--empty-slots` mode still passes when a case is rejected or dropped, so its per-case lines must be compared with WARP. Hand-in base `a545905a`, patch SHA-256 `29841bc1…a54c02`. Catalog: no status change.
## UMD, D3D9 · FIRST PIECE of #135 (merge `a3543d56`): occlusion queries ONLY, counted per draw through a new `COUNTED_DRAW` command (50) that wraps one unchanged draw in the zpass pixel counter and a 4096-slot report ring; behind the default-off switch `OSVGPU_INTERNAL_D3D9_HAL` (off in default builds); OFFLINE only, nothing ran on a guest. The counts come from a stand-in GPU that the offline test writes, so the real GPU's counting is NOT shown; the counter methods have never run on hardware (addresses checked against the Mesa cl9097 headers only). The new `occlusion` step of `test_d3d9_window_ops` was built, NOT run on a guest. Any program waits once per 4096 counted draws in total (when the ring is full); the wait is inside a draw call and can last up to 10 s. FLIPEX present is NOT in this change: it is the rest of #114 and is on #169 (backlog). Native follow-up: #176 (trial with the switch on for the miniport and the UMD, then `test_d3d9_window_ops occlusion` and `query`, and a host Xid check). Offline checks on the merged tree after rebase (tree `42bb1064`), all exit 0: `make test` with HAL 0 and 1, `test_wire`, the miniport build, the three Wine replays (`COUNTED_DRAW_DISABLED=PASS` with the switch off), the `d3d9-window-ops-test` build, UMD sweep 34 of 34 both ways. Patch SHA-256 `dd9702ab…d560fc`; merge tree `c90562ea`. Catalog: no status change.
## KMD, D3D12 · FIRST PIECE of #100 (merge `da676f2b`): per-process host address spaces and `DxgkDdiSubmitCommandVirtual` through each process's own channel, OFFLINE only, behind the default-off switch `OSVGPU_INTERNAL_GPUMMU` (D3D12 and GPUMMU both default to 0); NOT a native pass, nothing ran on a guest. Each process except the paging one gets its own host address space and mapping record; a virtual-addressing context gets its process's channel group with compute and ADA_A 3D objects; virtual submission goes on the ordinary graphics queue; a refusal returns STATUS_INVALID_PARAMETER and the fence completes in order. D3D10/11, OpenGL and Vulkan submission is unchanged. `DxgkDdiSetRootPageTable` plays no part in the binding (a departure from the card text). The #99 gaps are answered in code: unchanged pages are covered by PageTableUpdateRequireAddressSpaceIdle; a failed space unmaps everything and takes no more work; leaf-only updates are covered by ExplicitPageTableInvalidation. Offline checks on the merged tree, all exit 0: make test with HAL 0 and 1, test_wire, miniport with GPUMMU 0 and 1, test-wddm-c6-callbacks, test-wddm-stop, test_wddm_present_pitch, test_wddm_gpummu, test-wddm-gpuva, test-wddm-gpuva-host and test-wddm-virtual (run under Wine; make test does not include the last three), UMD sweep 34 of 34 both ways. LIMITS: a queued packet is NOT rechecked if its space fails (only virtual_accept checks the poisoned or failed state), so it can still start after a failure or lost reply; the GpuVa Virtual Submit, Refused and Refusal counts are saved only when a virtual context is destroyed, so their absence is not proof of no calls; the cost and the desktop with the switch on are UNMEASURED (with #150 unfixed the spaces are expected to fail at a 0x10000 mapping); whether the host accepts the channel and 3D object in the mapping layer's space, and whether Windows accepts these caps, is unmeasured. NOT DONE: the card's Done-when (desktop up with the switch on, a D3D10/11 native regression, a VidMm address reaching the GPU). The native follow-up is #175, after #150 (the host refuses fixed reservations aligned only to 64 KiB). The guest test for virtual submission is #167; presentation from a virtual context is #168. Catalog: no status change.
## UMD, D3D10/11 · NATIVE PASS for #141 on c03 (card #163, merge `a545905a`): test and note only, NO driver change, no switch, nothing changes in default builds. Trial `2026.11.30.6305` built from `e87c6fed` with default switches; `test_d3d11_byte_textures` run once as the signed-in user, on our adapter (FL 10_1) and on WARP (FL 11_0). PASSES on the guest: A8 and R8 pixels, 40 checks, 0 wrong texels on our adapter and on WARP (4 textures, A8 and R8 each at 64x16 and 2048x2048, x 5 steps x staging readback and a sampled draw, every texel compared). STILL OPEN, #165: a one-row `UpdateSubresource` with source pitch 0 REMOVES THE DEVICE (`0x887a0020`) on our adapter for A8, R8 and the RGBA8 control, while WARP updates the row and keeps the device. For A8 this is a regression from #141: the reviewer confirmed it offline by running the code from before #141 (`efb2797e`, where A8 returns S_OK); this is not a guest observation. NOT observed on the guest: the pitch the runtime passes to the driver and the HRESULT the driver returns (tracing was off, `OSVGPU_DDI_TRACE=0`), so the cause is deduced, not measured. STILL OPEN, #170: `CreateTexture2D` with a render-target bind on R8 or A8 fails `0x8007000e` on our adapter, although `CheckFormatSupport` reports render-target support. NOT RUN: Edge, so Edge is NOT claimed fixed (its GPU path needs 4x sample counts, which this build does not report; #140 is not merged); mips, arrays, dynamic Map. The test's final PASS line does not judge the pitch-0 cases, it only records them. Offline checks on the merged tree: `make test` with HAL 0 and 1, `test_wire`, UMD sweep 34 of 34 both ways. Catalog: no status change.
## UMD, D3D9 · FIRST PIECE of #138: `D3DUSAGE_DYNAMIC` textures in the narrow formats (L8, A8, R5G6B5, A1R5G5B5, X1R5G5B5, A4R4G4B4, A8L8) are now created instead of refused; each lockable level gets a shadow in the application's own format, `Lock` returns into the shadow, and a writing `Unlock` widens the locked rectangle into video memory; behind the default-off switch `OSVGPU_INTERNAL_D3D9_HAL`, inactive in default builds (card #138, merge `7e4c9bd5`); offline checks only (`make test` with the switch at 0 and at 1, `test_wire`, the miniport build, `test-wddm-c6-callbacks`, `test-wddm-stop`, the present-pitch replay, the window-ops build, the context test built fresh with the switch at 0 and at 1, the UMD sweep 34 of 34 with both switch settings); NOT run on a guest, and it is not yet shown that d3d9.dll creates or locks these textures this way: native follow-up #166; the rest of #138 is on #164; LIMITS: if the video-memory lock fails inside `Unlock`, the error is returned but the shadow and video memory no longer match; a narrow texture that is both dynamic and not lockable is now accepted, with no test; a lockable non-dynamic narrow texture now gets a shadow, and no committed test covers that; a DXT video texture now has to be `NotLockable`; the wait for queued work moves from `Lock` to `Unlock`; cost is process memory the size of the texture in its own format; no catalog status change
## KMD, display · first piece for #128, a NOTE of native results on c01, NOT a fix and NO driver change: trials 2026.11.30.6103 and 6104, both built from `490ab80c` with default switches, each case run once (card #128, merge `55fc410f`): pointer and keyboard through VNC work (within 1 px; Ramfb 128, Left and Return arrived); animating at 1024x768 and 1920x1080 (stretched) costs 29.6 / 27.0 ms a copy and reaches 15.6 / 16.0 pictures a second, against 0.68 ms at 1280x800; tearing: 3 of 300 VNC captures of a moving bar at 1280x800 by the script's count, but only 2 frames were saved and checked by eye, and where it arises is not known; SLEEP (S3) IS BROKEN: after a wake VNC is black and the guest bugchecks 0x116 VIDEO_TDR_FAILURE in osvgpu-wddm.sys about 45-70 s later (card #160 holds it); in-place update (pnputil install of 6104 over 6103): the device ends in Code 43, and VNC is black for the first capture after the install, then a live 800x600 desktop about 23 s later, so there WAS a gap; a deliberate 0xEF crash showed the stop screen at 1280x800, and the guest did not restart by itself within about 90 s (not investigated); NOT run: full-screen exclusive, partial, multipass and fill Presents and flips, non-Present writes, and where tearing arises (card #161 holds the rest, with the stretched-mode pictures per second); the results apply only to `490ab80c`, not to later `src` driver changes; no catalog status change
## UMD, D3D10/11 · default-usage R8_UNORM textures are accepted as sample-only one-byte textures like A8_UNORM (card #141, merge `2fdd4000`), and UpdateSubresource follows the source row pitch for one-byte textures: ACTIVE IN DEFAULT BUILDS, no switch; the R8_UNORM 2048x2048 atlas (Skia) is now accepted where it was refused before; the same patch fixes `UpdateSubresource` ignoring the source row pitch for one-byte textures, which corrupted A8 texture updates in default builds; only buffers ignore the source pitch now; BEHAVIOUR CHANGE: a one-row A8 or R8 update with pitch 0 used to work and now returns E_INVALIDARG, as four-byte textures already do (not checked whether the D3D runtime passes pitch 0 for such updates); checked offline only (`make test` with HAL 0 and 1 and the byte-exact one-byte update test for A8 and R8, `test_wire`, miniport build, `test-wddm-c6-callbacks`, `test-wddm-stop`, `test_wddm_present_pitch`, UMD sweep 34 of 34 both ways); NOT run on a guest: exact pixels after sampling, whether the runtime wants R8 as a render target, and whether Edge renders are not shown, so Edge is NOT claimed to work; the native follow-up is card #163; no catalog status change
## UMD, D3D11 · native pass for #153, one case only: on c03 (trial 2026.11.30.6304, default switches, `main` `9f8fb687`) an upload into a legacy shared texture that a second device in the same process opened with `OpenSharedResource` took the lock path with no ring copy (5 plain copies, 82–97 ms; the local control texture took 5 ring copies under 1 ms), and the picture was right (0 wrong texels; the creating device also read back the new texels); the update timings (80–83 ms for the opened atlas, no local update over 8 ms) show the wait but do not name the path; NOT run: the opened primary, a standard surface, an open from another process, NT-handle or keyed-mutex shares, and no pre-#153 control run, so the card title's primary claim is not shown and no card yet holds the rest; test mode `--opened` and a note only, no driver change (card #157, merge `d0371fbe`); no catalog status change
## UMD, D3D11 · first piece for #81, NOT a fix: an over-commit probe `test_d3d11_aperture_pressure` (`make d3d11-aperture-pressure-test`, not in `make test`) and a note, no driver change (card #81, merge `5efe6559`): the cause of the 40–60 s application-start stall is still unknown and nothing is fixed; on c04 (release 2026.11.30.6000, base b0004) the stall did not show in the probe's timed calls, which does NOT show that the application stall is fixed; over-commit still removes the device (`DXGI_ERROR_DEVICE_RESET`) after 224–240 MiB in the runs; one run on c04 (320 MiB, one process) removed the device and faulted the host GPU (host Xid 31); running the probe with no arguments starts the dangerous 384 MiB over-commit case, so pass explicit arguments; offline checks only on the merged tree (`make test` with the switch at 0 and at 1, `test_wire`, miniport build, three Wine WDDM replays, UMD sweep 34 of 34 both ways); the fix needs UMD residency release and a VA-lifetime guarantee in the miniport: that is card #158 (`hard`), which holds the rest; no catalog status change
## UMD, D3D9 · native pass for #119: `StretchRect` between A8R8G8B8 and X8R8G8B8 does reach the driver and gives the expected pixels on c03 (trial 2026.11.30.6303 from `e308e0ba` with `OSVGPU_INTERNAL_D3D9_HAL=1` and `OSVGPU_DDI_TRACE=1`, a trace build): all 24 calls (12 per direction: equal sizes, 16→48, 48→16 and 40→64, point and linear) reached the driver's `Blt`, and all 24 matched every one of the 4096 pixels of the target; X8→A8 gives alpha 0xFF; against WARP (adapter 0 with our device disabled) A8→X8 matches, and X8→A8 differs only in alpha on all 12 cases, because WARP copies the source's X byte into alpha; NOT evidence of linear blending: the 48→16 linear case samples only texel centres and gives the same pixels as point (16→48 and 40→64 do blend, largest difference 1); test and note only, no driver change (card #151, merge `d7db8aa5`); not tested: a texture-level source, a whole-surface equal-size rectangle, a source rectangle at the surface edge, a build without the trace, a hardware vendor reference; one cold boot after the install ended in Code 43, not seen again, cause unknown (card #159); the rest of #119 is on card #138; no catalog status change
## KMD, D3D12 · GPU VA host layer, first piece of the native pass for #99 (a VidMm-assigned GPU address reaching the host map call), NOT a pass: on c02 (base b0004, trial 2026.11.30.6206 built with `OSVGPU_INTERNAL_GPUMMU=1`) the host refused the layer's first fixed reservation, `0x1F0000` bytes at `0x10000`, so no address was mapped (`GpuVaMapCountTrace` 0); in every probe of that boot the host refused a start aligned only to 64 KiB and accepted a start aligned to 1 MiB or more: 64 KiB accepted at `0x100000`, `0x200000` and `0x700000000`, refused at `0x10000` and `0x700010000`; 2 MiB refused at `0x700010000`, accepted at `0x200000`, so size is not the cause; limits: one boot; the smallest accepted alignment (between 64 KiB and 1 MiB) and the reason were not measured; a second floor between `0x10000` and `0x100000` is not ruled out, so #150 must not assume that a reservation below `0x100000` is accepted; `0x1F0000` was never tried at a start aligned to 1 MiB or more; one followed process; memory registration, the range map, aperture entries and the destroy path were not reached natively; refused frees are tested offline only; the new code records the first refused host call of a space (reserve, map or free) and its result code in `GpuVaRefusedFunctionTrace`/`GpuVaHostResultTrace`, routes every free through one helper, and is behind the default-off switch `OSVGPU_INTERNAL_GPUMMU`, not active in default builds; the fix and the re-run of the card's Done-when are card #150 (backlog); offline checks only on the merged tree (make test both ways, test_wire, miniport GPUMMU 0 and 1, the Wine gpuva, gpuva-host and gpummu tests, UMD sweep 34 of 34 both ways); no catalog status change (card #148, merge `eb668e05`)
## UMD, D3D10/11 · upload ring fix: textures opened with OpenResource (shared surfaces, standard surfaces, the primary) are refused by the upload ring again, so they take the lock path as before #109 (card #153, merge `50228e3a`): ACTIVE IN DEFAULT BUILDS; the rule since #109 was broken (shared and scan-out surfaces must be excluded), not a shown corruption; uploads into opened surfaces may wait for queued GPU work again (not measured); checked offline only (test_umd_upload_ring, make test with both HAL settings, test_wire, UMD sweep 34 of 34 both ways); NOT run on a guest: native follow-up #157; no catalog status change
## UMD, D3D10/11 · native pass for #103: custom BORDER colours read back like WARP on c02 (trial 2026.11.30.6205 from `83dc6146`, default switches): 30 of 44 cases match across RGBA8, BGRA8, BGRX, A8, two float formats and the sRGB views, including out-of-range colours and linear filtering at the edge; a red/blue swap would have been caught; 2 cases differ (sRGB with linear filtering, up to 2 levels, cause not known, card #154); 12 did not run because the driver refused to create R8, BC1 and BC3 textures (card #156); one native run with the new guest test mode `--border-compare`; the card's Done-when is NOT fully met (R8 and BC unchecked); test and note only, no driver change (card #149, merge `6e32e526`); no catalog status change

## KMD, display · native pass for #122 on c03: ONLY the normal boot is a native pass: trial 2026.11.30.6302 (built from `21066ca1`, no emulated VGA, the vGPU the only display) loaded (Code 0), `PostDisplayRamTrace` was 0, and the desktop showed on VNC at 1280x800; NOT shown: a refused hand-back (could not be provoked: the hand-back was accepted), a later start getting its own buffer back, the mapping reuse, the move to a new buffer; disabling and re-enabling the device ends in Code 43 before the display code runs, tracked on card #152; notes only, no driver change (card #144, merge `490ab80c`); no catalog status change

## UMD, D3D9 · `StretchRect` between A8R8G8B8 and X8R8G8B8 surfaces now converts, same size and stretched, point and linear; from an X8R8G8B8 source the destination alpha is 0xFF; behind the default-off switch `OSVGPU_INTERNAL_D3D9_HAL`, inactive in default builds (card #119, merge `f7107303`): first piece of the rest of #116 only; same-size conversions run on the CPU, pixel by pixel; offline checks only (`make test` with the switch at 0 and at 1, `test_wire`, the miniport build, the three Wine replays, the UMD sweep 34 of 34 with both switch settings, and the new context test built and run with the switch at 0 and at 1); NOT run on a guest, and it is not yet shown that d3d9.dll sends this conversion to the driver (the D3D9 format table lists no conversion operation): native follow-up #151; not done: other formats, render targets with mips, cube and volume textures, speed: card #138; no catalog status change

## UMD, KMD, D3D10/11 · draw batching, first piece: the `DRAW_BATCH` command format (operation 49, 1 to 8 of today's draw packets back to back under one allocation list, at most 64 KiB) and its validator, behind the default-off switch `OSVGPU_INTERNAL_DRAW_BATCH` (card #91, merge `83dc6146`): nothing sends or accepts a batch yet, so there is NO batching and NO speed gain; with the switch off the miniport's code is the same as before (disassembly compared); offline checks only (`make test` with defaults and with `OSVGPU_INTERNAL_D3D9_HAL=1`, including `test_draw_batch`; `test_wire`; the miniport build with the batch switch at 0 and 1; the Wine replays; the UMD sweep 34 of 34 with both HAL settings; the validator rule-removal and sanitizer runs); not run on a guest, since nothing calls the validator; the flush rules, Render's per-allocation checks and the native proof with unchanged pixels are on card #146

## UMD, KMD, D3D10/11 · arbitrary BORDER colours, first piece: a sampler with BORDER and any colour now draws, through a table of 4 colours at the end of each textured draw packet, instead of being dropped (before, only transparent black, opaque black and opaque white drew); ACTIVE IN DEFAULT BUILDS (card #103, merge `a3f0e77a`); every textured draw packet is now larger (7208, 7224 or 7592 bytes), so the user-mode driver and the miniport must come from the same build, and a mismatched pair makes all textured draws fail, not only custom borders; the miniport validates each table entry; offline checks only (`make test` with both HAL settings, `test_wire`, the miniport build, the Wine replays, the UMD sweep 34 of 34 with both HAL settings); not run on a guest: channel order for BGRA, BGRX, R8, A8 and BC formats and colours outside 0..1 are untested; the native readback against WARP is on card #149; empty slot types and `GetDimensions` are on card #145

## KMD, D3D12 · GPU VA mapping layer, first piece: VidMm leaf page-table updates become host reserve, map and unmap calls for one followed process (4 KiB entries; read-only is not enforced), behind the default-off switch `OSVGPU_INTERNAL_GPUMMU` (card #99, merge `ef932e1c`): default builds unchanged; D3D12 is NOT implemented; offline checks only (unit tests, a fake-host test, the miniport build with the switch off and on, the Wine replays, the UMD sweep 34 of 34); NOT run on a guest: a Windows-assigned GPU address reaching the host is not shown yet, native follow-up #148; known gaps: growing a mapping briefly unmaps unchanged pages, after a host-channel failure later invalidations are ignored, and only leaf updates are followed

## KMD · skipping the ExSetTimer re-arm on each completion publication showed no gain in one native run per arm, so the driver keeps the re-arm, notes only (card #79): the merged commit is the note `windrivers2/notes/kmd-completion-timer-rearm-20261130.md` only, no driver change and nothing behind a switch; the skip itself was implemented on a trial and never merged (the implementation and its replay case are kept as `evidence/implementation.patch` in the card's queue); one native A/B on c03 (base b0004, release 2026.11.30.6000 on the base, one install and one run per arm of `test_d3d11_dynamic_buffers.exe --frames 2 --draws 4096 --latency-rounds 15`): kept main (trial 2026.11.30.6300, built from `80f2e2d4`) measured 189.1, 193.0 and 190.5 µs per draw until idle, the same build with the re-arm skip (trial 2026.11.30.6301) measured 327.9, 202.7 and 193.5 µs per draw, both arms PASS with every frame correct; no gain was shown, and the changed arm had a longer latency tail (samples over 1.5 ms: 11 of 3000 main, 260 of 3000 with the skip), cause unknown; the two runs had unequal load on the host, so they neither show the skip caused the slowdown nor rule out a hidden gain, and nothing here claims that `ExSetTimer` is free or that the skip causes slowness; 0 minidumps, 0 bugcheck events and no new host NVRM Xid on both arms, c03 shut off cleanly after the run (`virsh domstate`: shut off); decision: the skipped call is not visible at the ~190 µs-per-draw scale now that #74 is in, and the arm-record bookkeeping would sit on the submit, timer, DPC, preempt and teardown paths for no measured benefit; whether Hyper-V enlightenments change the `ExSetTimer` cost stays open on card #80

## UMD, D3D10/11 · native pass for #118: an upload larger than one 512x256 ring surface lands with correct bytes on a guest and keeps the old/new draw order, one native run, new guest test, no driver change (card #139): the split upload itself stays #118's (merge `b87ce362`, active in default builds); this commit adds only the guest test `d3d11-large-upload-test` (`tests/test_d3d11_large_upload.cpp`, `make d3d11-large-upload-test`); one native run on c01 (base b0004, control release 2026.11.30.6000 against signed trial 2026.11.30.6101 built from `b87ce362`, whose only extra files were the two test files, which are not part of the driver): per case about 100 to 400 ms of queued draws sample the texture, one draw copies it to a "before" target, `UpdateSubresource` uploads a large rectangle whose source rows are overwritten right after the call, and one more draw copies to an "after" target; every texel of both targets and of the texture is read back and compared, one checked item being one 4-byte texel in one of four readbacks (seed, draw before, draw after, final texture; the log prints only the wrong counts): 0 wrong texels in all 8 runs on each driver (a whole 640x320 rectangle and a 900x600 rectangle at (101,57) in 1280x800, split into 4 and 6 pieces, RGBA8 and BGRA8, two rounds each), and the draws queued before the upload still saw the old texels while the later draws saw the new ones; release 6000 made all 8 uploads wait for the queued work (call 134.2 to 343.9 ms of 135 to 346 ms of queued work), the trial made none wait (call 0.33 to 16.7 ms, queued work 100.4 to 420.8 ms); limits: the no-wait result covers uploads split into 4 or 6 pieces only, and an upload needing more than 8 pieces would still wait behind queued work (the run's 1280x800 seed uploads need 12 pieces; they read back right but with the GPU idle and untimed), so this is not "large uploads never wait"; that the copies went through the ring is inferred from timing and ordering, no counter records the path; not covered: pitch-linear targets, the lock fallback when a surface cannot be allocated, real applications; after the run the guest had device code 0, 0 minidumps, 0 bugcheck events and 0 application errors since boot, host Xid lines unchanged (3 before, 3 after), and c01 shut off cleanly (`virsh domstate`: shut off)

## UMD, D3D9 · timestamp queries return real GPU times on a guest, first native evidence for the queries of #114, notes only (card #137): one native run on c02 (base b0004, signed trial 2026.11.30.6201 built from `d6df4d37`, which contains #114, with the default-off switch `OSVGPU_INTERNAL_D3D9_HAL=1`): the `timestamp` step of `test_d3d9_window_ops` passed in 4 of 4 checked rounds (2 processes x 2 rounds; one round is three timestamps plus one disjoint and one frequency query), and the 200 ms sleep in it measured 0.209 to 0.214 s, consistent with the fixed 1 GHz frequency; no new host NVRM Xid (the three lines in the run's window are from that morning, before the session), 0 guest minidumps, and c02 shut off cleanly (`virsh domstate`: shut off); the commit is NOTES ONLY (a section in `windrivers2/notes/d3d9-windowed-present.md`, and its "Not done" list now starts with occlusion queries), no driver code changed, and the queries themselves stay #114's, behind the default-off switch `OSVGPU_INTERNAL_D3D9_HAL`, off in default builds; limits: one run; frequency (1e9) and disjoint (false) are fixed values in the driver, so the run shows the timer's unit and ordering, not measured values (raw timestamps are not printed, so the rise is shown only within a round, and the frequency is checked only for nonzero with the sleep interval carrying the unit); one first interval took 4.177 s against 0.032 to 0.327 s in the other rounds, unexplained, tracked on #143; #122, merged after the trial's source commit, is not covered; the rest of #114's D3D9 query work, the occlusion queries, is on card #135

## KMD · no-emulated-VGA (ramfb) display: a driver start after QEMU refused the hand-back reuses our own kept 1280x800 buffer by exact physical address and size, and a framebuffer that lies in Windows RAM is never mapped with `MmMapIoSpaceEx` (card #122): after a refused hand-back our buffer stays allocated and mapped and the driver image records its physical address, size and pointer, so a later start in the same boot that is handed exactly that address and size (`Pitch * Height`) uses the recorded mapping, stop does not unmap it, and a look at a still screen also compares what it copies with what is shown; the record dies when the driver image unloads (device disable and enable, a driver update), so every other start checks the handed framebuffer against `MmGetPhysicalMemoryRanges`: one that touches Windows RAM, also when the list cannot be read, is not mapped at all (`PostDisplayRamTrace`, bit 0 RAM, bit 1 the kept mapping), and the start asks ramfb to take a new buffer of ours even when the handed one already has the target size; the firmware's framebuffer is mapped write-combined as before (expected outside the RAM ranges); ACTIVE ONLY when Windows hands the driver a POST framebuffer, the no-emulated-VGA setup; nothing changes beside the emulated VGA (the default slot definition); offline checks and a restart-after-refusal replay in `test-wddm-stop` only (reuses only the exact kept mapping, maps no RAM as I/O space, with the record cleared and ramfb refusing it maps nothing and the hand-back still works, once ramfb accepts it takes a new buffer and the old one is never written), plus `make test` both ways, `test_wire`, the miniport build and the UMD sweep 34 of 34 with defaults and with `OSVGPU_INTERNAL_D3D9_HAL=1`; NOT run on a guest (fw_cfg has never refused natively, so no guest run reaches the path without fault injection); NOT SHOWN yet: that a later start gets its own buffer back (Windows handing the description back at the next start, which the note in the commit states only as expected behaviour), and natively that the firmware's framebuffer lies outside the RAM ranges; sleep or hibernation after such a start is untested; limits: if ramfb refuses again after the driver image was unloaded (device disable or driver update), that start has no VNC picture, and on the new-buffer path stop hands the old RAM buffer back to ramfb without blacking it; a bugcheck after a refused restore stays unchanged; the native follow-up is card #144 (`PostDisplayRamTrace` = 0 and the desktop on VNC on a normal boot, which also shows the miniport loads with the new `MmGetPhysicalMemoryRanges` import)

## Edge · Skia "Unable to initialize SkSurface" with no failing driver call: cause shown, Edge still does NOT render on the vGPU (card #75): notes and tools only, no driver change: new note `windrivers2/notes/edge-skia-msaa-20261130.md`, new tools `tools/d3d11_caps_dump.c` (a D3D11 FL10_1 format-support and multisample caps dump) and `tools/edge_gpu_info.ps1` (Edge's own GPU report), and `tools/check_desktop_browser.ps1` now defaults to the primary screen (the old `DISPLAY2` default ends with no output now that the emulated VGA is gone); cause shown by evidence on c02 (base b0004, release driver 2026.11.30.6000, no trial driver): the vGPU reports no 2x, 4x or 8x multisample level for any of the 115 formats checked at FL10_1, while WARP capped to 10_1 reports them for 71 formats, and Edge's own report gives 0 max MSAA samples on the vGPU and 16 on WARP; with a throwaway user-mode driver that only reports a 4x level (not in the tree), Skia's SkSurface errors went from 5 to 0 and fatal checks from 3 to 0, but the GPU process then ran out of GPU memory and still exits, with a refused 2048x2048 R8_UNORM shader-resource texture as the only refusal found in all three GPU processes; offline: `make test` (defaults) exit 0 and the caps dump builds with -Werror; not run: UMD sweep, HAL=1, `test_wire` and miniport checks, because no driver source changed; 4x MSAA is follow-up #140 and the R8_UNORM texture is follow-up #141, and whether those are enough for Edge to render is not known

## UMD, D3D10/11 · uploads into rectangles larger than one 512x256 ring surface are split into pieces of at most 512x256, queued in row order, each piece still waiting safely before its ring surface is reused (card #118, first piece): ACTIVE IN DEFAULT BUILDS (`OSVGPU_DIRECT_UPLOAD=0` turns the upload ring off); if a piece finds no free ring surface the function returns S_FALSE and the caller locks and writes the whole rectangle with the same texels; offline checks only (UMD sweep 34 of 34 runs passed with defaults and with `OSVGPU_INTERNAL_D3D9_HAL=1`, `make test` both ways, `test_wire`): not run on a guest yet, the native byte-correctness run is follow-up #139; mip chains, arrays, other formats, shared and presentable textures, ResourceIsStagingBusy and GenerateMips are on card #132

## UMD, D3D9 · timestamp, disjoint and frequency queries behind the default-off switch `OSVGPU_INTERNAL_D3D9_HAL` (card #114, first piece): the timestamp is a GPU-written report: each timestamp query gets its own 4 KiB report buffer that the GPU fills through the miniport's timestamp packet, and GetData returns the GPU nanosecond time only when the report carries the End marker; frequency is fixed at 1 GHz because the timer counts nanoseconds; disjoint is always FALSE because nothing detects a break in the timer; the miniport timestamp packet is now also built for the D3D9 switch and reports the new features3 bit `0x00010000`; default builds unchanged; offline checks only (UMD sweep 34 of 34 runs passed with the switch off and on, `make test` both ways, `test_wire`, the miniport build and the three Wine replays both ways): the GPU timer report has not run on a guest yet; the native timestamp run is follow-up #137; occlusion queries and FLIPEX present are on card #135

## Screen stream · design note for encoding the live primary on the GPU (card #123): first piece only, notes and no code, no encoder implementation and no switch exists yet; from the code at `80f2e2d4`, the primary is already mapped into the NVENC0 channel group's address space (`OSVGPU_VAS_H_OBJECT`, the same space the primary's pinned backing is bound into), so no new mapping or copy is needed as the code stands (not shown natively); the encoder cannot read BGRA (the public H.264 input surface config has no RGB format), so one GPU pass from BGRA to NV12 is required (BT.709 video range, chroma from the 2x2 average, both planes in NVENC's 64x16 tile input layout, `nvenc_in_tile_bgra` is its specification), and the design decision is a compute program on a channel of its own in that address space, submitted by the miniport from the capture escape, which needs its own object handles and a `src/wire.c` change; what blocks the proof: the pass program must be SPIR-V (the DXBC entry builds no compute), no shading-language to SPIR-V compiler is on this machine, nothing offline executes the compiled program (its output must be compared with `nvenc_in_tile_bgra` on a guest), and the encoder client still reads back more than the bitstream (`shadows_download`); nothing was built or run: no build, no sweep, no guest run; the implementation and the native proof are on card #133, the capture-escape caller check on card #127 (notes `windrivers2/notes/screen-stream-capture-20261130.md`, one line in `notes/nvenc-todo.md`)

## Base · b0004 with release driver 2026.11.30.6000 (card #129): built from src 46ba44cd (last code commit 46380c43, which has #115, #121 and #120) as a test-signed release package with all internal switches at their defaults (D3D9 HAL, GPU-MMU and D3D12 off); 64-bit only, like release 2026.11.27.357. Gate passed on the builder (INF oem4.inf, device code 0, service running, desktop up, one dwm.exe with our user-mode driver loaded, no DWM faults, 0 bugchecks; balloon driver code 0 and BalloonService running, inherited from b0003). b0003 is kept as the previous base; b0002 is retired. Built with the repo version of vgpu-rounds; the copy installed on the host lacks the DWM gate checks and was not replaced. Limits: the gate ran on the builder, which has the emulated VGA; no child of b0004 has been booted under the no-emulated-VGA definition yet, so the desktop on VNC from a fresh child of this base is expected but not yet seen; the package lacks release 357c's extra test-tool folders (nvenc/, probe/, vk/).

## KMD · cheaper copy of the desktop to VNC in the no-emulated-VGA display (card #120): when a Present copies all of DWM's back buffer (cached memory) 1:1 over the whole primary, the copy thread reads that back buffer once the packet has retired; every other case reads the primary as before. Native on c01 at 1280x800 with 4 vCPUs, one boot per build (before 2026.11.29.5170, after 2026.11.29.5171): animating 13.6 copies/s at 31.9 ms each, 43.30% of one vCPU before, 28.2/s at 0.625 ms, 1.76% after (Windows presented 28.3/s, 600 of 600 copies from the cached buffer); idle 8.38% before, 2.93% after. VNC matched Windows' own screen capture pixel for pixel with a window open, after the animation and after a DWM restart. Limits: drawing that reaches the screen without a qualifying Present can take up to about 1.4 s to show on VNC (was about 0.4 s), and a qualifying Present right after it can hide it for up to about another 1.4 s; only whole-frame DWM copies get the saving; tearing was not measured; not tested: VNC pointer and keyboard, sleep, in-place driver update, a bugcheck with this build, full-screen apps, other resolutions. Follow-up #128.

## KMD · ramfb display fixes for the no-emulated-VGA desktop (card #121): the bugcheck screen's display pointer is withdrawn before the 1280x800 buffer is freed or a firmware framebuffer mapping is unmapped, so a bugcheck never draws into freed memory; a refused fw_cfg hand-back keeps our blacked 1280x800 buffer allocated, and `StopDeviceAndReleasePostDisplayOwnership` describes that buffer, which matches what QEMU shows; fw_cfg port check: base b0003 has no fwcfg driver (`ACPI\QEMU0002` has problem 28, no `fwcfg.sys` installed or loaded), so no code changed for port sharing, and the virtio-win 0.1.302 fwcfg driver must not be added to a base without the emulated VGA while the miniport uses fw_cfg this way; active only when Windows hands the driver a POST framebuffer

## KMD · with no emulated VGA (vGPU device with `display='on' ramfb='on'`), VNC shows the Windows desktop at 1280x800 and follows it: the miniport takes the POST framebuffer Windows hands over, points QEMU's ramfb at its own 1280x800 buffer through fw_cfg, copies the visible primary into it and hands the firmware framebuffer back when the device stops; the bugcheck screen is drawn there too; active only when Windows hands the driver a POST framebuffer, so nothing changes beside the emulated VGA (the default slot definition); `xres`/`yres` on the vGPU device do not work (the guest does not start), which is why the driver sets the size; about 32 ms per copy, 3 to 14 copies a second, 10 to 43% of one vCPU (follow-up #120); `vgpu-rounds child stop --hard` (immediate power-off, disk kept) (card #115)

Merge commit `7cd5b2fb` on main (not pushed). Patch SHA-256 `acdf5f9dae10d25e0420789fefe86de911a383a11171ff4bd539c74e8d22818d`, tree `c8b215da25b5d98be7594bc8dfc9f6cf69508bb2` (card #115, lane-4, reviewer accepted, merger merged). Native, trial 2026.11.29.5524 on c04, each case run once: firmware and Windows boot at 800x600, then the desktop at 1280x800 before and after a window was opened; disabling the device handed the display back (live 800x600 desktop); a deliberate test bugcheck (0xEF from the test script, no frame in our driver) showed the crash screen on VNC; one boot under the VGA definition was unchanged. Not tested: VNC pointer and keyboard, sleep or hibernation, in-place driver update in this setup, other slots, other desktop modes. The slots' default definition is still the emulated VGA. Base b0003 still carries release 2026.11.27.357, which crash-loops DWM in the no-VGA setup. Review findings not fixed here, on card #121: the restore frees the buffer before clearing the pointer the bugcheck path uses; a failed hand-back returns a description that no longer matches what QEMU shows; fw_cfg port access is not serialised against virtio-win's `fwcfg.sys`.

## UMD, D3D9 · render-target textures (`CreateTexture` with `D3DUSAGE_RENDERTARGET`, one level, A8R8G8B8 or X8R8G8B8), so an application can draw into a texture and sample it, behind the default-off switch `OSVGPU_INTERNAL_D3D9_HAL`; before, creation was refused: one native run on c04 passed every check with 0 wrong pixels of 4096, at 64x64 only; mips, other formats, multisampling and Present after drawing into a texture were not covered; the rest continues on card #119 (card #116)

Merge commit `e66689d7` on main (not pushed). First piece of card #116 only. Patch SHA-256 `46bc083bf72dd06cb500935c8c2ce9aa639e378ce4c1618d952634e78a89a8c1` (card #116, lane-4, reviewer accepted, merger merged). D3D9 is still NOT implemented as a default: the change is behind the default-off switch `OSVGPU_INTERNAL_D3D9_HAL`, which is off by default, and the shipped driver is unchanged. No kernel or miniport change. Native, one run on guest c04: the base driver returned 0x8876086a from both CreateTexture calls; with the change, every check reported 0 wrong pixels of 4096 (one 64x64 readback per check), on our adapter and on adapter 0. Offline: UMD sweep 34 of 34 and make test pass with the switch off and on.

## UMD, D3D10/11 · uploads into single-level 2D textures the GPU has used no longer wait for the GPU's queued work, active in default builds (`OSVGPU_DIRECT_UPLOAD=0` turns it off): the pixels go into one of eight private 512x256 surfaces and the GPU copies them into the texture as a queued job; the miniport's colour copy accepts any two non-overlapping linear surfaces and reports a new feature bit, and without that bit the old locking is kept; one native boot on c01 (trial 5146), one probe run each, mean time per upload call over 5 rounds, pixels correct: copy into a sampled texture 96.2 ms before, 0.076 ms after; update of a sampled texture 80.9 ms before, 0.098 ms after; same boot: 28 of 28 Direct2D scenes matched the software renderer, one desktop-use pass kept the same DWM process, no new host Xid; savings in everyday desktop use were not measured; mip chains, arrays, other formats, areas larger than 512x256, ResourceIsStagingBusy and GenerateMips continue on card #118 (card #109)

Merge commit `b9e54a60` on main (not pushed), fast-forwarded from `9c513aad`. First piece of card #109 only. Patch SHA-256 `34e3010c9541f74ddcaa3c8805f4944159d1967392a5124fcfb7964d87cdadce` (card #109, lane-1, reviewer accepted, merger merged). This is a kernel and user-mode change: it touches `src/kmd/wddm.c` and `umd_protocol.h`. Offline on the merged tree: make test, test_wire, the miniport build and the three miniport replays exit 0; UMD sweep 34 of 34 with the D3D9 switch off and on. The D3D12 and D3D9 switches still default to 0.

## D3D12 · adapter and device creation behind the default-off compile-time switch `OSVGPU_INTERNAL_D3D12` (DDI version 0062, adapter capability queries, device create and destroy): two native runs on c03, with and without the GPU-MMU switch, each returned S_OK for `D3D12CreateDevice` at feature level 11_0 twice, 0 failed checks, no host Xid; D3D12 is NOT implemented: no command queue, command list, heap or resource, and the root signature, pipeline state, command pool, fence notification and MakeResident calls return success without doing anything, to be made real or to fail on card #28; the rest of D3D12 is on cards #28 to #30 (card #27)

Merge commit `9c513aad` on main (not pushed). First piece of card #27 only. Patch SHA-256 starts `934e4060` (card #27, lane-3, reviewer accepted, merger merged). The switch is compile-time and defaults to 0, so the preprocessed user-mode source is identical to the base with it off. Native, trials 5341 (GPU-MMU on) and 5342 (GPU-MMU off), guest c03: D3D12CreateDevice at feature level 11_0 returned S_OK twice in each run, the device was released and created again, 0 failed checks. Offline: make test passes; UMD sweep 34 of 34 with the switch off. With the switch on, the older test test_umd_d3d12_adapter fails by design, because it asserts the switch-off behaviour, and the sweep is 33 of 34. The D3D9 and D3D12 switches still default to 0.

## UMD, D3D9 · alpha test (`ALPHATESTENABLE`, `ALPHAFUNC`, `ALPHAREF`) for pre-transformed draws, textured and untextured, behind the default-off switch `OSVGPU_INTERNAL_D3D9_HAL`, with all eight compare functions reported in `AlphaCmpCaps`: one native run on c04 (trial 5515) passed 23 checks, each a 64x64 area with 0 wrong pixels, on our adapter and on adapter 0; points and lines with the test on, formats other than A8R8G8B8, and interpolated alpha without a texture were not run natively; the SM2/SM3 shaders and the rest of the fixed-function pipeline are on card #117 (card #102)

Merge commit `b20fe577` on main (not pushed). First piece of card #102 only. Patch SHA-256 `291638d1769eb691b503dfcd28efe4e06da35e94bce175bccea4de166519d83c` (card #102, lane-4, reviewer accepted, merger merged). D3D9 is still NOT implemented as a default: the change is behind the default-off switch `OSVGPU_INTERNAL_D3D9_HAL`, which is off by default (Makefile `?= 0`), and the shipped driver is unchanged. No miniport change. Before this, any draw with the alpha test on was refused. Two new pixel shaders do the test with `discard`, and `AlphaCmpCaps` reports all eight compare functions. Native, guest c04, signed trial 5515, switch on: `test_d3d9_alpha_test` passed 23 of 23 checks, each a 64x64 area (4096 pixels) with 0 wrong pixels, on our adapter and on adapter 0. The same run covers the reference edge values, alpha after modulate, untextured draws, discarded pixels writing no depth, and the test switched off; the modulate case checks only which pixels were drawn. `test_d3d9_textured_draw` and `test_d3d9_untransformed` also passed. Not run natively: points and lines with the test on, formats other than A8R8G8B8, interpolated alpha without a texture.

## UMD, D3D9 · `StretchRect` with `D3DTEXF_LINEAR` between A8R8G8B8 and X8R8G8B8 video surfaces, blended on the CPU, with the linear filter reported in the StretchRect caps, behind the default-off switch `OSVGPU_INTERNAL_D3D9_HAL`: one native run on c02 passed on our adapter and on adapter 0 (an earlier first attempt failed and is recorded); the blend runs on the CPU, so large surfaces will be slow; other formats and system-memory surfaces are refused; a stretch into an offscreen plain surface and a source rectangle on the surface's own edge were not run natively (offline test only); the rest is on card #116 (card #113)

Merge commit `53af9d54` on main (not pushed). First piece of card #113 only. Patch SHA-256 `3f14b19cd04421bf5975d71d6a4ad1d2afa041b09cbce7cd37c56f99ff4e3923` (card #113, lane-2, reviewer accepted, merger merged). D3D9 is still NOT implemented as a default: the change is behind the default-off switch `OSVGPU_INTERNAL_D3D9_HAL`, which is off by default (Makefile `?= 0`), and the shipped driver is unchanged. No miniport change. The linear filter is now reported in the StretchRect caps. The blend of four source texels runs on the CPU, so large surfaces will be slow. Native, guest c02, one passing run (5228) with the switch on: the test compared every pixel on our adapter and on adapter 0, with tolerance 2, in both formats; the largest difference was 1 on each. The first attempt (5227) failed against adapter 0: the driver clamped sampling to the source rectangle, but Windows blends in the texels just outside it and clamps only at the surface edge. Driver and test were both changed. The host logged no NVRM Xid. Not run natively: a stretch into an offscreen plain surface, and a source rectangle on the surface's own edge (offline test only).

## Display, one display without the emulated VGA: firmware and the Windows boot screen show on VNC, the desktop does not (VNC stays on the boot picture); `vgpu-rounds slot display <slot> ramfb|vga` redefines one shut-off slot, default `vga` with the XML unchanged; trial on c04 only, default unchanged (card #111)

Merge commit `6f0df84a` on main (not pushed), on top of `e84cddb1`. Tool, tests and a trial note; no driver change. Patch SHA-256 `4ab09112b8465fae3ccac8135b6d638ae2ebd63c0e114a732b7bf55faeda7dd2` (card #111, lane-4, reviewer accepted, merger merged). Trial on slot c04 with one display (the vGPU device with `display` and `ramfb` on, no emulated VGA): on VNC the firmware and the Windows boot screen show. The Windows desktop with our driver does NOT show: VNC stays on the last boot picture. With our device disabled and a cold boot, the desktop shows at 800x600, software-rendered. Windows lists one display adapter, the vGPU. A trial build of current main ran DWM as one process with our user-mode driver, and a capture inside the guest showed the whole desktop; release 2026.11.27.357 crash-looped DWM (26 application errors in about two minutes). Why VNC keeps the boot picture is not determined, and the two approaches in the note are untested (driver work on card #115). Each case ran once. The first start after a child reset ended by itself once per run; the cause was not shown. c04 was restored to its normal definition; the tool installed on `edi` was not replaced. Note: `windrivers2/notes/ramfb-display-20261130.md`.

## UMD, D3D9 · A1R5G5B5, X1R5G5B5, A4R4G4B4 and A8L8 textures behind the default-off switch `OSVGPU_INTERNAL_D3D9_HAL`, stored widened to 32 bits per texel (B8G8R8A8): one native run on c02 (signed trial 2026.11.29.5226) drew each format with 0 wrong pixels of 4096, in the simple case only (SELECTARG1, point filtering, 64x64, one level); dynamic textures and format-converting copies in these formats are refused; cube and volume textures, render targets with mips, linear or converting StretchRect and the rest are on card #113 (card #112)

Merge commit `7d5a1ce3` on main (not pushed), on top of `78314330`. Patch SHA-256 `e021cec367f5640335b786ef602668a78034d14317d3b75fe924ee223ffd918b` (card #112, lane-2, reviewer accepted, merger merged). D3D9 is still NOT implemented as a default: the change is behind the default-off switch `OSVGPU_INTERNAL_D3D9_HAL`, which is off by default, and the shipped driver is unchanged. No miniport change. Native, one run on c02 with the switch on: each format had 0 wrong pixels of 4096 on the vGPU and on adapter 0.

## KMD · stretched windowed Present, active in DEFAULT builds (not behind a switch): a `Blt` Present whose source and destination rectangles differ in size was refused before, so the window stayed black; it is now scaled by the 2D engine with point sampling only, each side 1 to 65535 pixels, at most 16x shrink and 64x growth per axis, both rectangles inside their surfaces; unscaled Presents encode the same values as before; one native boot: 0 wrong pixels in three scalings (2x, 160x120 into 280x200, 320x240 into 200x150), six other window steps passed, no new host Xid; the filter was not compared with other drivers; occlusion and timestamp queries and FLIPEX are on card #114 (card #108)

Merge commit `78314330` on main (not pushed), on top of `3e9af7bf`. Patch SHA-256 `5aa7c27f3884cfc55a0245c8abfde23c82b19182494616a83a1a986413dda800` (card #108, lane-1, reviewer accepted, merger merged). This is a miniport and wire change, and the D3D9 switch is not involved. Before it, a Present with unequal rectangles was refused. Native, trial `3a0d3965` plus this change, one boot: 0 wrong pixels in three scalings; the stretch and six other window steps passed, and one shell-use pass was clean. Shrink over 16x, growth over 64x, and a stretch onto the source's own pages are refused.

## UMD, D3D9 · DXT1, DXT3 and DXT5 textures behind the default-off switch `OSVGPU_INTERNAL_D3D9_HAL`, stored unpacked to 32 bits per texel (4 to 8 times the memory of the compressed data): the copy to video memory decodes each 4x4 block, and the GPU's own compressed-texture support is not used; one native run on c02 (trial 2026.11.29.5225) drew 10 of 10 checks with 0 wrong pixels of 4096 each; not drawn natively: DXT5's second alpha mode, copies that start inside a block, mip levels below 0, sizes other than 64x64, linear filtering; locking a rectangle of a compressed system-memory texture is refused; cube and volume textures, the 16-bit formats, the GPU's own compressed formats and the rest are on card #112 (card #110)

## UMD, D3D9 · untransformed, untextured draws behind the default-off switch `OSVGPU_INTERNAL_D3D9_HAL`: the driver skips vertex-declaration elements the draw does not read (other texture-coordinate sets or types, and a second colour while specular is off); one native run on c04, before #105 merged, failed all seven untextured draw calls before the fix and drew all 11 checks with 0 wrong pixels of 4096, matching adapter 0, with it; specular lighting, fog, point and spot lights, texture-coordinate generation and tilted geometry are not covered; untransformed points and lines now also take this path and were not run on a guest (card #107)

Merge commit `177b5d56` on main (not pushed), on top of `5b3c9947`. Patch SHA-256 `9f3dc1aca3ecc42f3f952533f857aa9860f4b501be697be6a3f9d5629bc0ecc3` (card #107, lane-4, reviewer accepted, merger merged). D3D9 is still NOT implemented as a default: the change is behind the same switch, off by default, and the shipped driver is unchanged. A trace build showed that after transforming untextured vertices the runtime adds a one-float `TEXCOORD0` to the declaration, which the driver refused. Native, one boot on c04 (signed trial 5512, switch on): before the fix the driver failed all seven untextured draw calls and passed the four textured cases; with the fix all 11 checks drew with 0 wrong pixels of 4096, matching adapter 0, and the textured and surface tests and the d3d9 probes also passed. Offline on the merged tree: UMD sweep 33 of 33 with the switch off and on; make test exit 0 both ways; the new d3d9-untransformed-test builds. No miniport replays: UMD-only change. Not covered: specular lighting, fog, point and spot lights, texture-coordinate generation, tilted geometry, speed. Untransformed points and lines were not run on a guest.

## UMD, D3D9 · L8, A8 and R5G6B5 textures behind the default-off switch `OSVGPU_INTERNAL_D3D9_HAL`, stored widened to 32 bits per texel (4 bytes per texel in video memory): one native run on c02 drew L8, A8, R5G6B5 and managed L8 with 0 wrong pixels of 4096, in the simple case only (SELECTARG1, point filtering, 64x64, one level); dynamic textures and render targets in these formats and format-converting copies are still refused; cube and volume textures, DXT and other formats are on card #110 (card #104)

Merge commit `5b3c9947` on main (not pushed), on top of `874a7f3f`. Patch SHA-256 `2b1c6d7dd659b6560cbfcf37890e3fc28d8e8e6676b5b3517f35bbafd7eacbe2` (card #104, lane-2, reviewer accepted, merger merged). D3D9 is still NOT implemented as a default: the change is behind the default-off switch `OSVGPU_INTERNAL_D3D9_HAL`, which is off by default, and the shipped driver is unchanged. A video texture in these formats is widened to B8G8R8A8 by the system-to-video copy, which the miniport already samples, so there is no miniport change. Native, one run on c02 (signed trial 2026.11.29.5224, switch on): L8, A8, R5G6B5 and managed L8 each drew with 0 wrong pixels of 4096; the earlier textured cases and the surface-ops test passed. Only that simple case was drawn. Not run: linear filtering, non-square or mipmapped textures in these formats, and other operations. Offline on the merged tree: UMD sweep 33 of 33 with the switch off and on; make test exit 0.

## UMD, D3D11 · the compute dispatch marks its code and storage allocations as used by the GPU before it submits, behind the never-enabled test switch `qualify_compute_prepare`: offline tests only, no native run; the compute-flag piece of card #97, the rest is on card #109 (card #97)

Merge commit `322f1d00` on main (not pushed), on top of `3a0d3965`. Patch SHA-256 `7c17c6e1543a86f87b209c92db6268e3c8cc3831c10541172546f0175fdc2ec4` (card #97, lane-1, reviewer accepted, merger merged). The compute dispatch now calls `osvgpu_make_resource_resident` for its code and storage allocations before it submits. The path runs only under `qualify_compute_prepare`, which is never enabled, so no shipped build was affected. Offline: the new dispatch check fails without the fix (32 of 33) and the UMD sweep passes 33 of 33 with the merged change (D3D9 switch off); `make test` exit 0. No native run. Still open on card #109: uploads into textures the GPU has used still wait 82 to 95 ms; `ResourceIsStagingBusy` and `GenerateMips` are unchanged.

## UMD, D3D9 · point lists, line lists and line strips for pre-transformed draws, behind the default-off switch `OSVGPU_INTERNAL_D3D9_HAL`: one native run on c01 matched WARP on 6 of 6 cases with no wrong pixels; `D3DRS_LASTPIXEL` is ignored, following what WARP draws; point sizes other than 1.0, point sprites, antialiased lines and textured points or lines are still refused (card #105)

Merge commit `3a0d3965` on main (not pushed), on top of `17675ddf`. Patch SHA-256 `f48e3ab79994b4ed2d843853d2a9d2f9b2df935a384ebbbc8d64bda019cd9c2f` (card #105, lane-1, reviewer accepted, merger merged). D3D9 is still NOT implemented as a default: the change is behind the default-off switch `OSVGPU_INTERNAL_D3D9_HAL`, and the shipped driver is unchanged. Native, one run on c01: six cases (points, axis lines, diagonals, a closed strip, `LASTPIXEL` off, depth-tested lines) with every pixel exact, and the lit-pixel counts equal to WARP's for the same calls. Only lines with whole-number end points, axis-aligned or at 45 degrees, were compared. Offline: UMD sweep 33 of 33 with the switch off and on; `make test` exit 0. Still refused: point sizes other than 1.0, point sprites, antialiased lines, and textured points or lines.

## UMD, D3D9 · event queries behind the default-off switch `OSVGPU_INTERNAL_D3D9_HAL`: the adapter reports the event query type, `Issue(END)` queues an event on the context and `GetData` returns S_FALSE until it is signalled; one native run on c02 passes the event step; occlusion and timestamp queries are still refused, so the window test's `query` step still fails; stretched Present and FLIPEX are on card #108 (card #106)

Merge commit `95547d46` on main (not pushed), on top of `e50af8bd`. Patch SHA-256 `4b9ba1ce6abe41965dc430be1793f7f30c580cece26f2628f755ba40fcd5e475` (card #106, lane-2, reviewer accepted, merger merged). D3D9 is still NOT implemented as a default: the change is behind the default-off switch `OSVGPU_INTERNAL_D3D9_HAL`, and the shipped driver is unchanged. With the switch on, the adapter reports one query type, event; `Issue(END)` queues an event on the context, and `GetData` returns S_FALSE until it is signalled. Occlusion and timestamp queries are still refused. Native, one run on c02 (signed trial 2026.11.29.5223, built on `5c5732e7` with #22 step 1 and this change): the `event` step passed 8 of 8 rounds on our adapter and on the WARP reference. The `query` step of the window test still fails on our adapter, because occlusion and timestamp are refused. The run does not show that a query cannot finish before the GPU's work does. Offline on the handed-in tree: UMD sweep 33 of 33 with the switch off and on; `make test` exit 0 both ways. Stretched Present and FLIPEX are on card #108.

## UMD, D3D9 · application-call survey test and a correction to the textured-draw note, no driver change: with the default-off switch `OSVGPU_INTERNAL_D3D9_HAL` on, `DrawIndexedPrimitiveUP` draws correctly (5 checks, 0 wrong pixels of 4096 each, one native run on c04), so the note saying the call may crash is corrected; in the survey groups a pass only means the process survived and its last draw matched; untransformed `DrawPrimitiveUP` returns E_FAIL (card #107) (card #101)

Merge commit `e50af8bd` on main (not pushed). Test and notes only: no driver code changes. Patch SHA-256 `7f436888c92c02c036ba81f7597984cd39fc1c4ee3c30dfc90492fa29568073a` (card #101, lane-4, reviewer accepted, merger merged). The commit adds the survey test `test_d3d9_app_calls.cpp` with its make rule `d3d9-app-calls-test`, a survey note, and a correction to the textured-draw note, which said that `DrawIndexedPrimitiveUP` "may crash". Native, one boot on c04, signed trial 5511, switch on: `DrawIndexedPrimitiveUP` drew correctly (16-bit list, 32-bit strip, 16-bit fan, an indexed draw from buffers, and a draw after them: 5 checks, 0 wrong pixels of 4096 each). In the survey groups a pass only means the process survived and its last draw matched. Open: untransformed `DrawPrimitiveUP` returns E_FAIL (card #107); `CreateQuery` is covered on card #22. Offline: UMD sweep 33 of 33 and `make test` pass with the switch off and on. Not covered: `Reset`, extra swap chains, cube and volume textures, `ProcessVertices`, hardware vertex processing and multithreaded devices.

## UMD, D3D9 · window test and note only, no driver change: with the default-off switch `OSVGPU_INTERNAL_D3D9_HAL` on, six windowed steps pass (draw, device reset with resize, an additional swap chain, two back buffers, present with an interval, D3D9Ex create and present calls) and three fail as missing features (stretched present, queries, flip-model present); present-interval timing is not checked; the rest is on card #106 (card #22)

Merge commit `e576ba92` on main (not pushed), on top of `f1ab0fe8`. Patch SHA-256 `ee50eb1703fa098b14cf1506f1eb1f492848b32087a86e4ec963a0e4da276d9e` (card #22, lane-2, reviewer accepted, merger merged). The commit adds the test `test_d3d9_window_ops.cpp`, its make rule `d3d9-window-ops-test` and the note `windrivers2/notes/d3d9-windowed-present.md`; it changes no driver code. Native, one run, switch on: draw, reset (320x240 to 400x300 to 200x150), swapchain, backbuffers, interval and ex pass on our adapter; stretch, query and flipex fail as missing features. Adapter 0 passed all nine steps, and the host logged no NVRM Xid during the run. Offline: make test and the new test build pass; the UMD sweep was not rerun, because no driver code changed. Not shown: present-interval timing (the step checks the picture only); CheckDeviceState and ResetEx return without error, but their effect is not checked.

## UMD, D3D9 · stencil test for pre-transformed draws, behind the default-off switch `OSVGPU_INTERNAL_D3D9_HAL`: stencil enable, function, reference and masks, fail, depth-fail and pass operations, and two-sided stencil on default-pool `D24S8`; D3D9 is still not implemented, and ZERO, INCRSAT, DECRSAT and INVERT were not each drawn natively (card #98)

Merge commit `f1ab0fe8` on main (not pushed), on top of `566fb890`. Patch SHA-256 `681580defe9e11390e015ab02559aca173fa2b33c9148295a889f2ea2cb36040` (card #98, lane-1, reviewer accepted, merger merged). The change is in the D3D9 user-mode driver, its tests and notes; no kernel or shared code changed. With the switch on, a draw with stencil enabled and a D24S8 depth buffer bound passes the stencil state through; the switch is off by default. Native, one run, switch on: `d3d9-stencil` passed 6 of 6 cases with every pixel exact (EQUAL and NOTEQUAL, INCR count, read and write masks, ZFAIL, two-sided); the draw, indexed, blend, depth and readback probes and the textured probe still passed. Offline: UMD sweep 33 of 33 with the switch off and on; make test exit 0 both ways. Not done: ZERO, INCRSAT, DECRSAT and INVERT are reported and passed through but were not each drawn natively; no other depth-stencil format.

## D3D10/11 · BORDER addressing with opaque black or opaque white, and empty slots declared as a typed Buffer, now draw: the shared texture header gains address modes 6 and 7 (the miniport accepts 1 to 7; mode 8 and mixed border modes are refused), and an older miniport refuses the new modes; other border colours and the other empty slot types are on card #103 (card #86, first step)

Merge commit `566fb890` on main (not pushed), on top of `5c5732e7`. Patch digest `7a1179e4…2677` (card #86, lane-3, reviewer accepted, merger merged). The change touches the shared header `include/osvgpu/texture.h`, so the UMD and the miniport ship together; an older miniport refuses modes 6 and 7. Mode 7 also writes the 8-bit sRGB copy. An empty slot declared as a typed Buffer binds one element of the zeroed constant buffer. Native, guest c03, trial 5327 (tree 72b3e2be): all six border hashes equal WARP's (UNORM and sRGB textures), 0 wrong pixels; trial 5326 (an earlier tree): the empty-buffer hash equals WARP's. Offline on the merged tree: test_texture passes, including the refusal of mode 8 and of mixed border modes; test_wire exit 0; UMD sweep 33 of 33; the miniport replays test-wddm-c6-callbacks, test-wddm-stop and test_wddm_present_pitch exit 0. Not done: other border colours, integer-format textures with an opaque white border (not claimed), other empty slot types and GetDimensions on an empty Texture2D; these are on card #103.

## UMD, D3D9 · dynamic default-pool 2D textures and `D3DLOCK_DISCARD`, behind the default-off switch `OSVGPU_INTERNAL_D3D9_HAL`: `Dynamic` accepted, `D3DCAPS2_DYNAMICTEXTURES` reported, every level lockable; discard keeps the contents and waits for submitted work, so it is correct but its speed is not measured; D3D9 is still not implemented, and no-wait and no-overwrite locks, other formats and the rest of card #92 are on card #104 (card #94)

Merge commit `5c5732e7` on main (not pushed), on top of `b0826b1b`. Patch SHA-256 `36be9e087b5797492f63a03f9a79eca5d69745cd668f06b2fab6618be59dc488` (card #94, lane-4, reviewer accepted, merger merged). The change is in the D3D9 user-mode driver only. Native, guest c04, signed trial 5510, switch on, one boot: `test_d3d9_surface_ops` passed (three discard locks, two of them after the GPU had used the texture, and a seven-level dynamic chain); `test_d3d9_textured_draw` passed all 19 cases, including two draws from a dynamic texture rewritten with discard. No minidump, MEMORY.DMP change or bugcheck event, and no new host Xid. Offline: UMD sweep 33 of 33 and make test exit 0, with the switch off and on. Not done: no-wait and no-overwrite locks, renaming on discard, other formats, cube and volume textures, and the speed of per-frame discards; a dynamic texture other than 64x64 and a real application were not shown.

## KMD · D3D12 groundwork, step 1 of 3: behind the default-off switch `OSVGPU_INTERNAL_GPUMMU`, the miniport claims GPU virtual addressing and GPU-MMU and answers their queries, with a root page table and bookkeeping only (no mappings, no host calls); D3D12 is NOT implemented and device creation still fails (card #26)

Merge commit `905cadde` on main (not pushed), on top of `6b685586` (#95). Patch SHA-256 `0feaf6e26dad3518a39bd7baa5cbab239a47d5248e06b4b5ac4a593a4ae20e85` (card #26, lane-3, reviewer accepted, merger merged). D3D12 is still NOT implemented, and the shipped driver is unchanged: everything here is behind `OSVGPU_INTERNAL_GPUMMU`, off by default; the off build is shown equal to main by comparing preprocessed source. With the switch on, the miniport reports GPU virtual addressing and GPU-MMU, answers the two GPU-MMU queries (40-bit addresses, page tables written by the CPU, three levels of 9, 9 and 10 bits), and handles the two root-page-table calls and bookkeeping for `UPDATE_PAGE_TABLE` and `FLUSH_TLB`. It allocates nothing and makes no host calls. Native, guest c03, one boot with the switch on (trial 5325): the adapter started with problem code 0, DxgKrnl bound a 1024-entry root page table, D3D10 and D3D11 at feature level 10.1 passed, shutdown was clean, and there was no bugcheck and no new host Xid. D3D11 feature level 11_0 and `D3D12CreateDevice` still fail with 0x887a0004. Not done: turning page-table updates into host map and unmap calls (card #99), and per-process address spaces and virtual submission (card #100). Not run: a native boot with the switch off. Whether DWM ran entirely on the vGPU in that boot is not shown.

## KMD and D3D10/11 user mode · 2D copies into linear surfaces need a pitch that is a multiple of 128, not 64: standard surfaces get such a pitch, the 2D checks refuse other linear pitches in the guest, and the user-mode driver copies those by CPU; this stops the host NVRM Xid 69 seen on a D3D9 Present copy (card #95)

Merge commit `6b685586` on main (not pushed), on top of `9184af4e`. Patch SHA-256 `8bcb8f362d3c8870391728f92e4d9ee06128427363ec6c3952f785a217483a8d` (card #95, lane-2, reviewer accepted, merger merged). The first hand-in was rejected at merge because two replay fixtures still used linear pitches that are not multiples of 128; the fixtures were corrected and a refusal check for pitch 192 was added, with no change to the driver hunks, so no new native run was made. Before this change a 400-pixel-wide surface got a pitch of 1600, and a D3D9 Present copy into it raised NVRM Xid 69 (class 0000902d, method 0x8dc) on the host in three of three runs of the reset step; the host stayed up. Now standard surfaces get a pitch that is a multiple of 128, the Present check and the 2D rectangle check refuse any other linear pitch for source and destination, and the user-mode driver copies by CPU in that case. Tiled surfaces keep the 64-byte rule. The cause is shown by the launch record: of 309 recorded 2D launches, the only three with a linear pitch that is not a multiple of 128 were the three Present copies at the time of the host error. That the engine needs exactly 128 is an inference. Native, guest c02, signed trial 5221 with the D3D9 switch on: the reset step passed (0 wrong pixels of 120,000 at 400x300), and the host logged 0 NVRM Xid lines from the start of the run to after shutdown. Offline on the merged tree: UMD sweep 33 of 33 with the D3D9 switch off and on, make test, test_wire, the miniport replays and the miniport build pass. Not tested: a shared primary whose width times 4 is not a multiple of 128 (for example 1360 wide) would have its 2D copies refused in the guest; the modes offered (800, 1024, 1280 and 1920 wide) are fine. Other pitches were not tested on the hardware.

## UMD, D3D9 · first slice of card #20: pre-transformed textured draws with one fixed-function texture stage (level 0 of a video-memory A8R8G8B8 or X8R8G8B8 2D texture; `SELECTARG1`, `SELECTARG2`, `MODULATE`, `DISABLE`; point or linear filtering; wrap, mirror or clamp addressing), `DrawPrimitiveUP` and triangle fans, behind the default-off switch `OSVGPU_INTERNAL_D3D9_HAL`; D3D9 is still not implemented, and shader model 2/3 shaders and the rest of the fixed-function pipeline are not done (card #102) (card #20, first slice)

Merge commit `c94dd214` on main (not pushed), on top of `4f9828a7` (#69). Patch SHA-256 `e2c1e7ca2f78d2641c41f27521dd821514246bebed501f802d7f678bd82a0088` (card #20, lane-4, reviewer accepted, merger merged). This is the first slice of card #20 only. The card's full scope (shader model 2/3 shaders and the shader DDIs, and fixed-function transform, lighting, fog and texture-coordinate generation) is not done and is on card #102; the indexed DDI slots that are still null are on card #101. D3D9 is still NOT implemented, and the shipped driver is unchanged: the switch is off by default. With the switch on, pre-transformed vertices (XYZRHW, optional DIFFUSE, one TEXCOORD0) can sample level 0 of a video-memory A8R8G8B8 or X8R8G8B8 2D texture through one texture stage, with colour and alpha operations SELECTARG1, SELECTARG2 and MODULATE (alpha may also be DISABLE), point or linear filtering, and wrap, mirror or clamp addressing. `DrawPrimitiveUP` and triangle fans are added. Other operations, arguments and filters, mip filtering, other formats, border addressing, a second stage and a texture that is also the render target are refused with D3DERR_NOTAVAILABLE. Native, guest c04, one run with the switch on: `test_d3d9_textured_draw` passed 17 of 17 checks (each a per-pixel compare over 4096 pixels, tolerance 0, or 1 for the modulate cases; 0 wrong pixels); the earlier D3D9 probes still pass. Offline: UMD sweep 33 of 33 with the switch off and on, and `make test` exit 0 both ways. Not tested: perspective correction (it is in the code, but every test vertex has rhw 1), non-square or non-power-of-two textures, linear minification, a textured draw from a vertex buffer, and a presented textured window.

## UMD, D3D10/11 · user-mode workaround, not the lasting fix: a submission refused with E_INVALIDARG because the kernel refused a command naming a shared render target that VidMm had unmapped asks for residency again, waits and submits once more, instead of the process losing its D3D device; the lasting kernel fix is card #96 (card #69)

Merge commit `4f9828a7` on main (not pushed), on top of `5da02ca4` (#73). Patch SHA-256 `0d26a23145a185d6459c92255bf4fcec61e3dcca8a77818e7864188649ddeb73` (card #69, lane-3, reviewer accepted, merger merged). The change is in the user-mode driver only (`src/um/osvgpu_umd_stub.c`, with a test and a note); the kernel is not changed. The captured cause: the refused commands named a shared, section-backed render target that VidMm had unmapped from the aperture, and the miniport refuses them before draw validation, so no refused draw packet was captured. On `E_INVALIDARG` only, the driver asks for residency again for the command's allocations, waits on the paging fence and submits once more; a second refusal, or a failed residency request, takes the existing failure path. Each retry leaves one extra residency reference per allocation until that allocation is destroyed. Native, guest c03, with the aperture forced back to 64 MiB to provoke refusals: run 5322 (no retry) had 5 refused calls from 5 processes; run 5324 (with the fix) had 3 refused calls (mspaint 1, explorer 1, one process not named in the logs), and all 3 recovered on the retry with none refused again. Health check after run 5324: 0 DWM faults, 0 bugchecks. Offline: UMD sweep 33 of 33, and `make test` exit 0. Limits: with the 256 MiB aperture that main ships (#58) the retry path was not exercised; DWM, Windows Terminal and the Start menu were not shown recovering; the DWM indexed-draw shape named on the card was not matched to a capture.

## D3D10/11 · uploads into allocations the GPU has never used no longer wait for queued GPU work (staging `Map`, CPU copies, `UpdateSubresource`), and `DO_NOT_WAIT` no longer reports such a staging texture busy; `OSVGPU_DIRECT_UPLOAD=0` restores the old locking; first part only, the rest is on card #97 (card #73)

Merge commit `5da02ca4` on main (not pushed), on top of `230b1454`. Patch SHA-256 `0f5cbd60031313eb32e86bb32d16e67e674734ba6a8f149386a03ce1c480b6c2` (card #73, lane-1, reviewer accepted, merger merged). First part only. Writes into a staging texture that the GPU has never been given, CPU copies and `UpdateSubresource` into such an allocation now use the driver's own pointer instead of waiting for queued GPU work, and `DO_NOT_WAIT` no longer reports such a staging texture busy. Uploads into textures the GPU has used or is sampling still wait; `ResourceIsStagingBusy`, GenerateMips and readbacks are unchanged. Those are on card #97. Native, trial 5141, one boot, upload-cost probe with `OSVGPU_DIRECT_UPLOAD=0` (before) and the default (after): staging write map 96.7 ms to 0.016 ms; copy upload 81.5 ms to 0.010 ms; UpdateSubresource 80.9 ms to 0.011 ms; `DO_NOT_WAIT` staging map busy 5 of 5 to 0 of 5; readbacks still wait (about 81 ms; the `DO_NOT_WAIT` read map busy 5 of 5); all bytes correct in both runs. Offline: UMD sweep 33 of 33 with the D3D9 switch off and on, and `make test` exit 0. Not run: a desktop pixel check on that build, and the saving in desktop use (card #9 measured 0.5 to 0.7 s of such waits per boot); that saving is not measured here.

## UMD, D3D9 · point-filtered scaled `StretchRect` between video-memory surfaces (`StretchRectFilterCaps` reports MINFPOINT and MAGFPOINT), behind the default-off switch `OSVGPU_INTERNAL_D3D9_HAL`; D3D9 is still not implemented, linear filtering is refused, the rest is on card #94 (card #92)

Merge commit `cdf97a1a` on main (not pushed), on top of `b301dc36` (#93). Patch SHA-256 `006a5b2889db3a8fa219f9db07f9312d4df571284871b782c0e8110fbd7c25b8` (card #92, lane-4, reviewer accepted, merger merged). The merger applied it with `git apply --3way --index` in a scratch worktree. One line failed to apply cleanly, the expected-caps initializer in `windrivers2/tests/test_umd_d3d9_caps.c`, where #93 had added `ZCmpCaps`; both lines are kept. D3D9 is still NOT implemented, and the shipped driver is unchanged: the switch is off by default. With the switch on: `StretchRect` between two video-memory surfaces scales on the CPU, and each destination pixel takes the source texel under its centre. Linear filtering is refused with a defined error. Format-converting copies, new formats, cube and volume textures, render targets with mips and lock flags are not in this card (card #94). Native, guest c04, signed trial `2026.11.29.5507`, switch on, one run: `test_d3d9_surface_ops` PASS, failures 0, with three stretch cases (offscreen plain 16 to 48, render target 48 to 16, texture 40 to 64) in A8R8G8B8 and X8R8G8B8. Offline on the merged tree `cee18f8a`: UMD sweep 33 of 33 with the switch off and on, and `make test` exit 0 both ways. The native trial was built on `5d55e03d`; the only later driver change, #87's Present blit, is not called by this test. Not checked: a pixel centre falling exactly on a texel edge (for example a 2:1 shrink), stretching into an offscreen plain surface, and speed (the copy is slow on large surfaces and was not measured).

## UMD, D3D9 · depth buffer and depth test for pre-transformed draws, behind the default-off switch `OSVGPU_INTERNAL_D3D9_HAL`: default-pool `D24S8` only, `SetDepthStencil`, Clear of depth and stencil, `ZENABLE`, `ZWRITEENABLE` and `ZFUNC`; D3D9 is still not implemented, stencil operations are refused (card #93)

Merge commit `b301dc36` on main (not pushed), on top of `e6a2f421`. Patch SHA-256 `2197c79db5d7f5d763fbaad1c261f358c9806afbe548be5e06252eef08cbf1b1` (card #93, lane-1, reviewer accepted, merger merged). The patch applied with `git apply --index` and no three-way merge; it touches UMD files, tests, notes and a Makefile comment only. D3D9 is still NOT implemented, and the shipped driver is unchanged: the switch is off by default. With the switch on: a default-pool `D3DFMT_D24S8` depth surface can be created, bound with `SetDepthStencil` and cleared (`D3DCLEAR_ZBUFFER`; a depth value outside 0 to 1 is refused). Other depth formats and a depth surface of a different size from the target are refused. `ZENABLE`, `ZWRITEENABLE` and `ZFUNC` (all eight compare functions) go into the draw, and the driver reports the D24S8 format entry and `ZCmpCaps`. Cost: a linear colour target cannot sit beside the block-linear depth buffer, so each depth-tested draw first copies the clipped rectangle into a per-target block-linear copy and then draws: two submissions per depth draw; speed was not measured. Native, guest c01, switch on, one run: `d3d9-depth` PASS, 6 of 6 cases, every pixel exact (less-equal in both draw orders, test off, depth writes off, greater, depth clear to 0). `d3d9-draw`, `d3d9-indexed`, `d3d9-blend` and `d3d9-readback` still pass in the same run. Offline on the merged tree `05aad44a`: UMD sweep 33 of 33 with the switch off and on, and `make test` exit 0 both ways. Not done: stencil operations (refused when enabled with a depth buffer bound; the stencil clear is checked offline only), other depth formats, lockable depth surfaces, depth textures and the w-buffer.

## KMD · a Present blit now copies from a `BGRX8` source, read through the 2D engine's `X8R8G8B8` format; before, the miniport refused it with `STATUS_INVALID_HANDLE` while D3D9 Present returned S_OK and drew nothing (card #87)

Kernel miniport change in `kmd/wddm.c`, with the wire encoder in `wire.c` and `include/osvgpu/wire.h`, replay tests and the note `windrivers2/notes/d3d9-windowed-present.md`. Merge commit `de771d15` on main (not pushed), on top of `5d55e03d`. Patch SHA-256 `fdfc3f7d450eac6b36464087938bce6b3d44ad9386237272459ac45939ceb781` (card #87, lane-4, reviewer accepted, merger merged). A Present blit whose source is BGRX8 now copies: the source is read through the 2D engine's `X8R8G8B8` format (`0xE6`). Before, the miniport refused such a Present with `STATUS_INVALID_HANDLE` (`c0000008`), and the application was told `S_OK` and nothing was drawn. BGRX8 is still refused as a destination, tiled or sRGB, and RGBA8 and BGRA8 sources take the existing path unchanged. Native, c04, one run: signed trial `5506` built from main `2b569da5`, with the internal D3D9 switch `OSVGPU_INTERNAL_D3D9_HAL` on and a scratch user-mode edit that keeps X8R8G8B8 targets BGRX8; the miniport sources match the handed-in tree byte for byte. A windowed Present showed 4 of 4 colours for X8R8G8B8 and 4 of 4 for A8R8G8B8. One counted item is one colour: after Present, all 76,800 pixels of the screen region were compared with the colour, and every one matched in all 8 checks. No minidump, `MEMORY.DMP` or bugcheck event. Offline: the replay of the unfixed miniport returns `c0000008` for a BGRX8 Present source, and the new tests fail on the unfixed code; on the merged tree `make test`, the UMD sweep (33 of 33), the miniport replay, the wire test and the Present pitch replay pass, and the miniport builds. Limits: the alpha written to the destination was not read back, so "opaque" rests on how the 2D engine treats an X8 source, not on a measurement; the refused status was seen in an offline replay, not captured in a guest; the native run needed a scratch user-mode edit to produce a BGRX8 source, and no D3D10/11 present was run on that build (the A8R8G8B8 present is the ordinary-present check); the non-HAL D3D9 path that also allocates BGRX8 was not run natively; a Present can still return S_OK to the application when the miniport refuses a blit for another reason, such as a stretch; one short native run, no soak.

## UMD, D3D9 · 2D mip chains for `A8R8G8B8` and `X8R8G8B8` textures in system memory and the default pool, up to 14 levels, behind the default-off switch `OSVGPU_INTERNAL_D3D9_HAL`; D3D9 is still not implemented, nothing samples a texture yet, the rest is on card #92 (card #89)

Merge commit `4a3dd1d8` on main (not pushed), on top of `0854a07e`. Patch SHA-256 `fb9c3127fd4bbfc0ab6702529273571226f36be63eeb81252c53c676033d0bfb` (card #89, lane-2, reviewer accepted, merger merged). The merger placed it beside #88 with `git apply --3way`, with no conflict markers, and checked the added and removed lines per file. D3D9 is still NOT implemented, and the shipped driver is unchanged: the switch is off by default. With the switch on: 2D mip chains, each level half the size of the one above down to 1, at most 14 levels; Lock, UpdateSurface and copies act per level; `UpdateTexture` copies every level; the driver reports `D3DPTEXTURECAPS_MIPMAP`. Native, guest c02, signed trial `2026.11.29.5218`, switch on, one run: PASS, failures 0, with every level's check at `wrong=0`. The run's tree differs from the handed-in one only by #85's draw code, and the test makes no draws. Offline on the combined tree `5c31e770`: UMD sweep 33 of 33 with the switch off and on, and `make test` exit 0. Not done, on card #92: automatic mip generation, cube and volume textures, other formats including DXT, scaled or format-converting StretchRect, discard, no-overwrite and no-wait locks, and sampling. Depth-stencil surfaces are on card #93.

## UMD, D3D9 · alpha blending for pre-transformed draws (`pfnDrawPrimitive2` and `pfnDrawIndexedPrimitive2`) behind the default-off switch `OSVGPU_INTERNAL_D3D9_HAL`: blend factors 1 to 11, BLENDFACTOR and INVBLENDFACTOR, blend operations 1 to 5, separate alpha and the blend factor constant; D3D9 is still not implemented, and alpha test, fog, sRGB write, depth and textured draws are not in this card (card #88)

Merge commit `0854a07e` on main (not pushed), on top of `07046bba`. Patch SHA-256 `e782f858c0e7fb736d307cf57214c66f1ad2d5e183c0bb80e46bbbd8357928f3` (card #88, lane-1, reviewer accepted, merger merged). D3D9 is still NOT implemented, and the shipped driver is unchanged: the switch is off by default. With the switch on, the pre-transformed draw paths blend with the factors and operations above; X8R8G8B8 targets treat destination alpha as one. Unsupported values (the two legacy BOTH factors, second-source factors, factor 0, operations above MAX) return "not available". The driver now reports SrcBlendCaps and DestBlendCaps, and NumSimultaneousRTs = 1. The PrimitiveMiscCaps blend bits are deliberately not reported: setting them made the runtime report no HAL device. Native, one run, switch on, tree `539b1502`: `d3d9-blend` passed 7 of 7 cases, and `d3d9-draw`, `d3d9-indexed` and `d3d9-readback` still PASS. Offline: UMD sweep 33 of 33 with the switch off and on, and `make test` exit 0. Not done: only the factors used by the seven cases were drawn natively; BOTHSRCALPHA, BOTHINVSRCALPHA and second-source factors are refused; alpha test, fog, sRGB write, depth and textured draws are not implemented.

## D3D10/11 · draw batching, step 1, a note only: batching is NOT implemented; a scratch measurement gave 5,600 to 39,600 draws/s from 1 to 8 identical draws per packet (7.1x, best case), and a small gain in shell use; the implementation is card #91 (card #78)

Note only, no driver change. Merge commit `613c4283` on main (not pushed), on top of `7a776817`. Patch SHA-256 starts `bd702c5f` (card #78, lane-4 sonnet-5.5, reviewer accepted, merger merged). The note is `windrivers2/notes/d3d-draw-batching-measurement-20261130.md`. Batching is not implemented: the measurement used scratch builds that are not on main, and the implementation is card #91, behind a default-off switch, after the D3D9 and D3D12 API cards. The 7.1x figure is a best case with identical draws; the real design also sends each record's state, whose cost was not measured. The shell figures are upper bounds. No game or other draw-heavy application was measured (card #90).

## UMD, D3D9 · one-level textures in the default pool for `A8R8G8B8` and `X8R8G8B8`, with `UpdateTexture`, texture format operations, maximum texture sizes and StretchRect from a texture, behind the default-off switch `OSVGPU_INTERNAL_D3D9_HAL`; D3D9 is still not implemented, nothing samples a texture yet, the rest is on card #89 (card #84)

Merge commit `2b569da5` on main (not pushed), on top of `7abf91e5`. Patch SHA-256 `a99f5daf043391ab6735b7285bb7e9c51bcc33589592aef569fe002eb3e0ad76` (card #84, lane-2, reviewer accepted, merger merged). The merger placed it beside #82 and #85 with `git apply --3way`, with no textual conflict, and checked that every added and removed line of the patch appears in the merged diff. D3D9 is still NOT implemented, and the shipped driver is unchanged: the switch is off by default. With the switch on: one-level textures in the default pool for `A8R8G8B8` and `X8R8G8B8`, `UpdateTexture`, texture format operations, maximum texture sizes, and StretchRect from a texture. Native, guest c02, signed build `2026.11.29.5217`, switch on, one run: `UpdateTexture` had 0 of 4096 wrong pixels in both formats (PASS). Offline on the combined tree `cd462e0a`: UMD sweep 33 of 33 with the switch off and on, and `make test` exit 0 with the switch off and on. Not done, on card #89: mip chains, other formats, cube and volume textures, depth surfaces, scaled StretchRect, lock modes, and sampling.

## UMD, D3D9 · indexed drawing behind the default-off switch `OSVGPU_INTERNAL_D3D9_HAL`: `DrawIndexedPrimitive` and `DrawIndexedPrimitiveUP` (both served by `pfnDrawIndexedPrimitive2` under software vertex processing) draw triangle lists and strips of pre-transformed coloured vertices with 16- and 32-bit indices; D3D9 is still not implemented (card #85)

Merge commit `7abf91e5` on main (not pushed), on top of `7f26aa7e`. Patch SHA-256 `f562b4dceb6a69db47be84dfec3b06311773f325bfa724b61d0bae756b8c6803` (card #85, lane-1, reviewer accepted, merger merged). Every vertex an index names is bounds-checked against stream 0 before anything is written, and the base vertex offset is included. D3D9 is still NOT implemented, and the shipped driver is unchanged: the switch is off by default. Native, one run, switch on: both indexed passes were exact. The 16-bit pass used a vertex buffer and an index buffer with base vertex 2 and start index 3 (1176 red and 1128 green pixels, 0 wrong); the 32-bit pass used `DrawIndexedPrimitiveUP` with a negative base offset (1176 red and 1128 green pixels, 0 wrong). The `d3d9-draw` and `d3d9-readback` probes still pass. Offline: UMD sweep 33 of 33 with the switch off and on; `make test` exit 0. Not done: a non-zero start index is tested offline only; `pfnSetIndices` and `pfnDrawIndexedPrimitive` stay null; draws over 2048 corners are refused; triangle fans, lines, points, depth and blending are not implemented. The driver cannot bound how far the runtime reads into the index data, because the runtime passes only a pointer.

## UMD, D3D9 · windowed `Present` no longer crashes and shows the frame, behind the default-off switch `OSVGPU_INTERNAL_D3D9_HAL`: the UMD reports `DDCAPS_BLT`, so `d3d9.dll` creates the window's front surface, the UMD opens the surface DWM uses, and `Present` has the miniport copy the back buffer into it; D3D9 is still not implemented, and the kernel driver is unchanged (card #82, unblocks #22)

Merge commit `7f26aa7e` on main (not pushed), on top of `f9868445`. Patch SHA-256 `83701460a7492269814cac908eab9e70b7beff4c18dbb5083a63eec3cf4c9511` (card #82, fixer-5, reviewer accepted, merger merged). Cause: the driver did not report `DDCAPS_BLT`, so `d3d9.dll` skipped creating the driver surface for the front surface and then crashed locking it in `Present` (debugger output on the card). Native, guest c04, one run, switch on: the new user-mode driver was swapped onto the release 357 kernel driver (not a full trial build). `Present` returned S_OK for four colours, and the window capture had 0 of 76,800 pixels wrong for each (PASS 4/4). With the switch off, the probe output is byte-identical to main. Not tested: the `DDCAPS_BLT` claim is not backed by new blit code; stretched or resized windows, device reset, several back buffers or swap chains, flip and full-screen presents, D3D9Ex, queries, drawing followed by Present, the vGPU as the only display, and the present interval (ignored). A BGRX back buffer presented S_OK but drew nothing on an earlier base; that is recorded on card #87.

## D3D10/11 · an empty Texture2D shader resource slot no longer drops the draw: the UMD binds its own zeroed 1x1 texture, so sampling returns zero as Direct3D defines; a coloured BORDER and other empty slot types are still refused, on card #86 (card #83)

Merge commit `78ff4a66` on main (not pushed), on top of `bf94e5c2`. Patch SHA-256 `e382cc732421d1c11224d4e37cf29384adea239af44d590e3a590bdd492a6eed` (card #83, lane-3, reviewer accepted, merger merged). Native, guest c03, one run: trial `5319` built from `710009c2` plus this change, desktop flipping off. `test_d3d11_default_sampler --unbound-texture` had 0 of 4096 wrong pixels, with the same picture hash as WARP (`b43a063055adc383`). The bound texture drew before and after, and the health check showed no DWM fault and no bugcheck. Offline on tree `2cadefd7`: UMD sweep 33 of 33 and `make test` exit 0. Only the empty Texture2D slot: a coloured BORDER and other empty slot types still drop the draw (card #86). Not run: integer textures, `Load`, the Direct3D 10 runtime. Known deviation: `GetDimensions` on the empty slot returns 1x1 where Direct3D says 0. Neither the draw packet nor the kernel miniport changed.

## Desktop · vGPU as the only display: the window-drag fault and the Explorer ApplicationFrame.dll crash were not reproduced on the builds tested; cause unknown, nothing fixed; a note only (card #56)

Note only, no code change: `windrivers2/notes/g03-only-display-drag-20261130.md`. Merge commit `e3217d2d` on main (not pushed). Patch SHA-256 `a4c14ed6fa158b525b00f5e14512489ec93b0a4fe096ae25c5ea00363960f97c` (card #56, lane-1, reviewer accepted, merger merged). Native, guest c01, with the vGPU as the only display and desktop flipping off. Trial `5137` (main `1abf12b4`): 3 of 3 soak boots passed, and 240 of 240 window drags moved the window; no Application Error or Hang event and no ApplicationFrame crash in those boots. Trial `5138` (main `72cab185`): 1 of 1 soak boot passed. One counted item is one cold boot or one drag attempt. Not explained, from an earlier trial (`5312`, card #45): one drag failure in 160 attempts; its cause is unknown. Not run: flipping on, and a control with both screens. The other repeat runs were stopped by the ruling against long test runs. Nothing is fixed, and the cause of neither fault is on record.

## UMD, D3D9 · drawing, first step, behind the default-off switch `OSVGPU_INTERNAL_D3D9_HAL`: `DrawPrimitive2` draws triangle lists and strips of pre-transformed coloured vertices; D3D9 is still not implemented, and indexed draws, shaders and most state are still missing (card #19)

Merge commit `f95b4d26` on main (not pushed), on top of `fb2030e3`. Patch SHA-256 `e2f12167947bb65a04b5996a629bd00852304340de1237e3fd46ee85b1ca4fe0` (card #19, lane-1, reviewer accepted, merger merged). The merger resolved one placement conflict with #21 in `osvgpu_umd_d3d9_context.c` (both lines kept). D3D9 is still NOT implemented, and the shipped driver is unchanged: the switch is off by default. With the switch on, `pfnDrawPrimitive2` draws triangle lists and strips of `POSITIONT` + `COLOR0` vertices on stream 0, with viewport, scissor, cull mode and colour write mask honoured. Blending, alpha test, fog, sRGB write, non-solid fill and flat shading return 'not available'. Native, guest c04, switch on: a `DrawPrimitiveUP` triangle read back with 1176 of 1176 expected pixels and none wrong; #18's readback 3 of 3 exact. Offline: UMD sweep 33 of 33 with the switch off and with it on (combined tree `596b1b20`), and `make test` exit 0. Not done, so the card's done-when is not met: indexed draws and index buffers, other primitive types and vertex formats, stream frequency, sampler and texture-stage state, clip planes, depth, and shaders (#20). PERSPECTIVE is still unbacked. With the switch on this partly backs HWRASTERIZATION, 3DACCELERATION and FVFCaps=1.

## UMD, D3D9 · offscreen plain surfaces in the default pool for A8R8G8B8 and X8R8G8B8, with LockRect, UpdateSurface, same-size StretchRect and ColorFill, behind the default-off switch `OSVGPU_INTERNAL_D3D9_HAL`; D3D9 is still not implemented, the rest is on card #84 (card #21)

Merge commit `fb2030e3` on main (not pushed), on top of `710009c2`. Patch SHA-256 `6210b162953272796c44bdc7a619b98316308445e39f2f256d5b5a2718caee7b` (card #21, lane-2, reviewer accepted, merger merged). D3D9 is still NOT implemented, and the shipped driver is unchanged: everything here is behind `OSVGPU_INTERNAL_D3D9_HAL`, off by default. With the switch on, for A8R8G8B8 and X8R8G8B8: lockable offscreen plain surfaces in the default pool, LockRect for read and write, UpdateSurface (whole or part), same-size StretchRect, and ColorFill. Native, guest c02, signed build 2026.11.29.5215 (main `d183a494` plus this change), switch on: all 4096 pixels exact after every step in both formats. Not run: a native run with the switch off (the off path reduces to main's by reading the code, and the UMD sweep passes with the switch off). Not done, on card #84: other formats, mip chains, cube and volume textures, depth-stencil surfaces, discard and no-overwrite locks, filtering and format conversion, automatic mip generation, multisample resolve, and sampling.

## D3D10/11 · the MIRROR_ONCE sampler address mode is accepted and mapped to the hardware mirror-once mode (selector 5) instead of the draw being dropped; the unbound shader resource and coloured BORDER are still refused, on card #83 (card #68)

Merge commit `710009c2` on main (not pushed). Patch SHA-256 `3a9476ab00b0ba8fb687be69f61cba6f39d98edc7b447e48589a3a6635e5765c` (card #68, lane-3, reviewer accepted, merger merged). Native, guest c03, trial `5318` built from `c86d5e09` plus this change, desktop flipping off: `test_d3d11_default_sampler --mirror-once` had 0 of 4096 wrong pixels, with the same picture hash as WARP (`f1c04fb60dd91b83`). The default-sampler run and `--dropped-draw` also passed. The health check after the run showed no DWM fault and no bugcheck. Not run: the Direct3D 10 runtime, linear filtering, and the SPIR-V sampler path. Only MIRROR_ONCE is done here: an unbound shader resource and a coloured BORDER are still refused, so a draw that uses them is still dropped (card #83).

## DWM · copies between flip primaries go through the GPU's 2D engine, and a flip of a primary no longer waits in Present; both only with desktop flipping opted in (`OSVGPU_FLIP_PRIMARIES=1`), flipping stays off by default; DWM's total wait per boot fell from 18.6 and 22.3 s to 2.1 to 3.2 s (card #72)

Driver change in `src/um/osvgpu_umd_copy.inc`, `src/um/osvgpu_umd_stub.c` and `src/kmd/wddm.c` (the 2D-engine copy between flip primaries, and the flip case of the Present wait), the ordering test `tests/test_umd_present_order.inc` (its flip case changed on purpose; `order_holds()` still holds), a miniport replay and a capture checker, and the note `windrivers2/notes/dwm-flip-copy-20261130.md`. Merge commit `ac15ee87` on main (not pushed). Native, c04, one signed build, trial `5502` on the first base `72cab185` (without #58), desktop flipping on in every boot. The arm is set by switches: `OSVGPU_FLIP_COPY=0` and `OSVGPU_FLIP_WAIT=1` give main's behaviour. Five boots: main's behaviour twice, with DWM's total time in waits at 22.3 and 18.6 s; the change three times, at 2.4, 2.1 and 3.2 s. The desktop pixel check was exact in both runs that were checked (85 of 85 captures, 0 mismatched pixels). Why the wait can go: in 3 DxgKrnl captures on trial 5501 (main, wait still in place), 503 flips had a render still running at `Present`, and none was programmed before its render completed (the closest was 77 µs after). The rebase onto #58 was mechanical, with no new native run (trial 5504 was built from it, not run). Limits: no ordering capture was taken with the change active, because of the 08:08 ruling; nothing reads the flipped buffer itself; frame time was not measured; the 2 to 3 s of waits left are CPU copies between non-primary surfaces; if the miniport refuses a GPU flip copy there is no fallback to the CPU copy (the driver-side checks should prevent a refusal, as on the existing copy path); a `Present` with a destination and flips of other surfaces still wait. Note `windrivers2/notes/dwm-flip-copy-20261130.md`.

## Desktop flip · logon check with the vGPU as the only display: flipping on logged on in 23 of 23 boots, flipping off in 20 of 20; the cause of the one boot in 25 that never logged on (card #45) is still unknown; desktop flipping stays off by default (card #76)

Tool and note only, no driver change: `tools/flip_logon_loop.py` and `windrivers2/notes/dwm-flip-logon-20261130.md`. Merge commit `c86d5e09` on main (not pushed). Native, c02, signed trial `2026.11.29.5214` from main `02872226`, with the vGPU as the only display. One counted item is one cold boot, counted as logged on when its record has a logon time. Flipping on (`OSVGPU_FLIP_PRIMARIES=1`): 23 boots, 23 logged on, 347 to 451 MPO3 calls each. Flipping off: 20 boots, 20 logged on, no MPO3 calls. Time from child start to logon was 20 to 32 s on and 20 to 65 s off. No BugCheck event was recorded in any boot. Limits: the run was stopped early by the 08:08 ruling against long test runs (the target was 50 per arm); 23 clean boots cannot exclude a failure of about 1 in 25; this was a logon check only, while #45's failed boot came after boots with shell use; the trial predates #74 and #58; the cause of #45's failed boot is not known; nothing here supports turning desktop flipping on by default.

## KMD · the vGPU output offers 800x600, 1024x768, 1280x800 and 1920x1080 at 60 Hz instead of only 800x600, so the desktop resolution can be changed; 800x600 stays the preferred mode (card #58)

Kernel miniport change in `src/kmd/osvgpu_wddm_modes.inc` and `src/kmd/wddm.c`, with mode fixtures in `tests/test_wddm_stop.c` and the note `windrivers2/notes/g03-display-modes-20261130.md`. Merge commit `8fac24e5` on main (not pushed). Native, c03, trial 5316 (main `72cab185` plus this patch): `ChangeDisplaySettingsEx` to each new mode returned 0, the desktop showed at that size (85 of 85 captures per mode) and switching back returned 0; 640x480 is still refused. The same with desktop flipping off (the default) and on; with flipping on DWM flipped in every mode with no blit. With the vGPU as the only display, Windows now picks 1024x768 by default. The aperture segment grows from 64 MiB to 256 MiB, because at 1024x768 with the vGPU as the only display 64 MiB gave application starts of 40 to 60 s in 5 of 9 boots on an earlier trial. Limits: one short run per mode on one guest, no soak (a shell soak was stopped after two passing boots at 1024x768, under the ruling against long test runs); clone mode still fails with error 31; modes other than the four listed are refused; desktop flipping stays off by default (card #45); why a full aperture stalls instead of making room is not known (card #81).

## D3D10/11 · the completion DPC runs on the next processor (one DPC object per processor) and the burst limit is 20 ms instead of 4 ms; a tiny draw takes about 173 µs instead of 322 µs, about 1.8 times the draws per second on the 4-processor test guest (card #74)

Kernel miniport change in `src/kmd/wddm.c`, plus replay tests, a measurement note and a batching design note. Merge commit `a350830c` on main (not pushed). The completion DPC is queued to the next processor, with one DPC object per processor (up to 64; object 0 when there is one processor or a target cannot be set), and the burst limit goes from 4 ms to 20 ms. Native, c04 (4 virtual processors, desktop flip off), signed release builds installed alternately (main, change, main, change), 2 installs per arm, 3 timing runs each; one counted item is one 4096-draw burst timed until the GPU is idle, in µs per draw. Main: 18 bursts, 294 to 825 µs, median about 322. Change (trial 5499): 18 bursts, 170 to 401 µs, median about 173. That is about 1.8 times the draws per second; the quieter comparison (main's first install, about 300 against about 175 µs) is about 1.7 times, because main's second install hit long slow episodes. Pixels: 0 wrong pixels in every frame of both arms, and identical hash sets. Changed build: a 24-frame soak, the 34 vertex-format cases, 3 cold boots and an adapter disable passed, with 0 minidumps, no `MEMORY.DMP`, 0 BugCheck events at every check point, and 0 host Xid lines. Cost: DPC time during a burst rose from 0.27 to 0.51 of one processor, and from about 115 to 134 µs per packet on the counting build. Offline: UMD sweep 33 of 33; `make test` exits 0; the miniport replay `test-wddm-c6-callbacks` is a separate opt-in target that is not part of `make test`, and it exits 0 under Wine; three deliberate breaks each make the replay fail; the miniport builds from the merged tree. Batching is design only, in `windrivers2/notes/d3d-draw-batching-design-20261130.md`; the implementation is card #78. Limits: measured on one guest with 4 virtual processors only (a guest with one processor or with more than 64 was not run natively; only the offline replay covers those); idle processor use was not measured; the DPC cost at DISPATCH_LEVEL roughly doubled during a burst; why the GPU sometimes takes longer than the 60 µs wait is not known (#51); the SubmitCommand time breakdown comes from scratch counting builds whose clock reads probably overstate the timed parts; the per-packet `ExSetTimer` cost is card #79, and the missing Hyper-V enlightenments in the guest are card #80 (needs the owner); the tested driver is tied to the source by a byte-identical rebuild, not by a hash recorded when it was first built; the table has fewer slow samples with the change, but the run does not show the change causes that. Note `windrivers2/notes/d3d-draw-completion-cpu-20261130.md`.

## Windows Terminal · the D3D devices it closes are marked in error (DxgKrnl reason 14) with our adapter disabled too, so the cause is outside the driver; what reason 14 means is not known; no driver change (card #61)

Investigation only, no code change: the note `windrivers2/notes/windows-terminal-reason14-20261130.md` and three guest scripts, `windrivers2/tools/reason14_trace_start.ps1`, `reason14_launch.ps1` and `reason14_report.ps1`. Merge commit `57a45019` on main (not pushed). Native, c02, signed trial `2026.11.29.5213` built from main `6b725dda`, desktop flip off, 3 cold boots per arm, each with its own DxgKrnl trace around five console window launches. Arm A, our adapter enabled: each run had 10 reason-14 errors from `WindowsTerminal.exe` and 1 from `msedgewebview2.exe`. Arm B, our adapter disabled (status `Error`) with only the Microsoft Basic Display Adapter `OK`: the same 10 and 1 in each run. Each run's five terminal processes created 10 devices. No other reason code appeared in any run.

Health: no minidump, no `MEMORY.DMP` and no BugCheck 1001 event in any of the boot records; 0 NVRM Xid on the host.

Limits: what reason 14 means is not known (no documentation was found), and the condition that raises it was not identified. `Device` events carry no adapter field, so which adapter each device was on is not recorded; arm B's conclusion does not need it, because our driver was disabled. The counts are the report script's totals of DxgKrnl event 467 by reason and process name, not matched one to one with devices. The raw traces were not kept. One Kernel-Power 41 (`BugcheckCode=0`) is in the first boot after the child reset, before anything was installed. DWM restarts were not recorded. Nothing visible fails: the terminal is exiting.

## DWM · the Microsoft Basic Render Driver (WARP) engine time goes with the guest's emulated VGA screen; with that screen disabled DWM accrues none, so the cause is outside the driver and no driver change is made (card #71)

Note only, no code change: `windrivers2/notes/dwm-warp-engine-time-20261130.md`. Merge commit `02872226` on main (not pushed). Native, c01, signed trial `2026.11.29.5136` built from main `1abf12b4`, desktop flip off, 3 cold boots per arm. The counter is `dwm.exe`'s GPU engine running time per adapter, in seconds per phase (a 20 s run in a 27 to 30 s window), not CPU time or an amount of rendering. With the emulated VGA screen enabled, a window animating on it adds 17.3, 17.4 and 17.6 s of WARP engine time; with that screen disabled, WARP engine time is 0.0 s in all six phases.

Checks: 14 bugcheck records, all clean (no minidump directory, no `MEMORY.DMP`, no BugCheck 1001 or Kernel-Power 41 event since each boot). No DWM restart within any boot. 0 host Xid lines.

Limits: WARP engine time is about four times `dwm.exe`'s whole CPU time in the same phase (17 s against about 4 s), which is unexplained, so the counter shows which adapter is busy, not how much work each does. Which swap chains and surfaces DWM creates on WARP was not traced, so the attribution rests on the per-screen phases and the disable test alone; the 1.3 to 1.9 s of WARP time in the both-screens idle and vGPU-window phases is attributed to the emulated screen by that test only. The workload is idle plus a GDI window; video, acrylic and other effects were not measured. Two idle phases with the emulated screen disabled used 5.0 and 4.4 s of vGPU engine time against about 1 s in the others; not examined. The earlier 2 to 3 times figure came from card #39's soak trials 5132 and 5133, where the emulated screen is the primary. Running a guest without the emulated screen is not recommended yet while cards #56 and #76 are open.

## Shell · LogonUI.exe at logon: no LogonUI fault in 5 of 5 cold boots of trial 5495 (main `6b725dda`, desktop flip off); evidence only (card #38)

Evidence only: no patch and no merge commit. The tested commit is main `6b725dda`, the commit trial 5495 was built from, unmodified. The fix is card #2's commit `388dc8c5` (typed buffer views, including the `R16_SINT` buffer view LogonUI was refused), with #67 (`4e188ac9`, TLS slot leak) and #55 (`1e411cbe`, vertex formats) fixing LogonUI's later failures. Native, c04, signed trial `2026.11.29.5495`, normal driver, desktop flip off: no LogonUI fault in 5 of 5 cold boots. Each boot had 0 Application Error (ID 1000) events since boot for LogonUI (none with `c000027b`, `c0000409` or `40000015`) and 0 for any other process, 0 minidumps, no `MEMORY.DMP`, 0 BugCheck 1001 events, 0 events 41/6008 since boot, one `dwm.exe` and one `explorer.exe` with the driver's UMD loaded, 0 DWM faults, adapter code 0, and 0 host Xid lines before and after. Before #2, every boot with a working vGPU D3D device logged the fault (`LogonUI.exe`, `Windows.UI.Xaml.dll`, `0xc000027b`). The A/B behind the cause is fixer-2's trial 5950 (main `19ae6d4b`): without #2, 5 of 5 cold boots faulted, each after one refused `R16_SINT` buffer view; with #2, 0 of 6. Limits: five boots of one build show no fault in 5 boots, not that it never happens. LogonUI had exited before each query, so these boots do not themselves show it rendering on the vGPU; card #55's traced boots do. The collector does not read WER report entries. Logon completion is inferred from explorer running with the driver loaded, with no explicit usable-desktop check. The collector can see faults: the same query recorded 17 `dwm.exe` faults on the base image's released driver 357 before the trial was installed (an uninvestigated side observation about that driver), but there is no LogonUI control on this collector. The XAML call that turned the refused view into the fault was never named, so the cause rests on the A/B.

## Shell · the SystemSettings Quiesce hang at window close no longer reproduces on the builds tested, cause unknown; nothing fixed (card #39)

Merge commit `ddc4f752` on main (not pushed). Note only: `windrivers2/notes/g03-settings-quiesce-20261129.md`, no code change (lane-1, reviewer accepted, merger merged; patch SHA-256 5a2b4e109e7311dc4a99ec6d36311bc06637be6815854838d56e4a11170468b6). Native, c01, both adapters, with the merged `dwm_soak.py`: trial 5132 (source `ba00176d`, desktop flipping on) 3 of 3 boots pass, 32 of 32 steps each, 18 of 18 Settings open/close cycles, 0 application faults or hangs; trial 5133 (source `abaf03bd`, flipping off) 2 of 2 boots, 12 of 12 cycles, 0 faults or hangs. A reread of the event log after each trial's last cycle found no Application Hang or Application Error and no WER entry naming SystemSettings. SystemSettings.exe had the driver's UMD and shader compiler loaded. Host: 0 Xid lines, no DWM restart. History: the Quiesce hang was logged on trials 5200 and 5201 (1 to 2 events per boot) and not on later trials. Limits: the cause of the earlier hang is unknown and no hung thread was examined, so nothing here is a fix. The adapter-disabled comparison is a single boot and decides nothing. Neither trial includes `1e411cbe` (card #55) or `6f4a3dbf` (card #77). Neither trial used the vGPU as the only display (card #56). Only one `bugchecks=0` line per trial was recorded, with no per-boot minidump check.

## D3D11 · the shared vertex format table gains the 8- and 16-bit formats D3D10 requires, plus `R10G10B10A2_UINT` and `R11G11B10_FLOAT`, so LogonUI's indexed draws are no longer refused as unsupported (card #55)

Merge commit `1e411cbe` on main (not pushed). Patch SHA-256 cef280d3a2b699631fd512a4fb2d46ca3079aac3caf7710087267c00a33a7316 (card #55, lane-4, reviewer accepted, merger merged). Cause: the shared vertex format table, used by the UMD and the kernel miniport, had no `R8_UINT` or `R16_UINT`. The miniport therefore refused LogonUI's indexed draws as unsupported (`STATUS_NOT_SUPPORTED`, seen in the UMD as `RenderCb` `E_FAIL`, `0x80004005`), marked the device removed (`SetErrorCb 0x88760870`), and LogonUI created a new device each time. Fix: the table gains the 8- and 16-bit vertex formats D3D10 requires, plus `R10G10B10A2_UINT` and `R11G11B10_FLOAT`, with the encodings of NVIDIA's public `clc997.h`. Native, c04, three traced cold boots per arm: without the patch (trial 5492, source `ba00176d`) `SetErrorCb 0x88760870` 42, 48 and 157 times in boots 1 to 3, with 43, 50 and 158 LogonUI `CreateDevice` entries; with the patch (trial 5491, `ba00176d` plus patch, and trial 5493, `5f80cb0d` plus patch) no status other than `0x887b0001` in any process (0, 0 and 0 in both), with 1, 2 and 2 LogonUI `CreateDevice` entries. GPU fetch test `test_d3d11_vertex_formats`: 34 of 34 cases matched with the patch in 3 of 3 runs per arm, against 10 of 34 without it. Host tests: the new format-table test and LogonUI-layout fixture fail against the unpatched code (exit 134). Offline on the merged tree `05f0222a`: UMD sweep 33 of 33, `make test` exit 0, and the kernel miniport builds. Health: 0 host Xid lines before and after every arm, no DWM restart, and every boot completed with the driver at Code 0.

Limits: no per-boot bugcheck or minidump check was collected, so a bugcheck is excluded only by every boot completing. The native trials do not include commit `6f4a3dbf` (card #77, UMD trace records only). The LogonUI fault at logon (card #38) and the draws rejected with `E_INVALIDARG` (card #69) are NOT shown fixed and stay open. The GPU fetch test has no separate cases for the `R32G32`, `R32G32B32` and `R32G32B32A32` families, which were already supported; the host table test covers their encodings.

## UMD, DWM · a flip Present's wait for the copy into its buffer is kept; an offline ordering test and a `present-wait` trace record added, and a written answer for #72 (card #77)

Merge commit `6f4a3dbf` on main (not pushed). Patch SHA-256 a0a118d8d8b62310f880a59293f114261d1a668e69566e589438af6c47f072ce (card #77, fixer-4, reviewer accepted, merger merged). Tooling, a test and a written answer: NO behaviour change, nothing is made faster, and the Present wait stays in the driver. NATIVELY UNTESTED: all four guests were busy at hand-in.

Merged: a `present-wait` ETW timing record and surface-layout fields (`dst_flags`, `src_flags`, `dst_primary`, `src_primary`) in the upload records. They are silent with no trace session listening. Also merged: the offline ordering test `test_umd_present_order`, which does a 2D-engine copy into a flip primary and then a flip Present at once, and fails if the wait is skipped for flips. With that mutation the UMD sweep drops to 32 of 33. The note is `dwm-present-wait-order-20261130.md`.

The answer on record, for card #72's next owner: after a CPU copy a flip Present needs no wait, because the copy is complete when the call returns. After a 2D-engine copy or a batched draw it is not needed IF Windows holds a flip until earlier packets on its context have completed. That rule is NOT proven: the Microsoft pages read do not state it. Blt and cross-process presents are not settled.

Offline: UMD sweep 33 of 33 and `make test` exit 0 on tree `cb2f60a1` (lane) and again on the merged tree `d867c5d2` (merger). Limits: the test cannot show that Windows delays the flip, that the GPU's completion signal covers the 2D engine's writes, or what is on screen. It does not run a batched draw before a Present. The PowerShell report script was not run (no pwsh on the build machine); only its pattern was matched against a sample record. Card #72 (DWM's flip-buffer copies) stays open. Desktop flipping is off by default since #45.

## DWM · desktop flipping is off by default again; `OSVGPU_FLIP_PRIMARIES=1` turns it on, with the soak for shell use, mode changes and the vGPU as the only display (card #45)

Desktop flipping is now OFF by default. This reverses the default that card #41 (`9d973509`) published: DWM copies a full 800x600 surface each frame again. Only the exact value `OSVGPU_FLIP_PRIMARIES=1` turns flipping on; unset, `0`, `2` and `10` leave it off. Merge commit `5f80cb0d` on main (not pushed). Patch SHA-256 27189dd81e268ea65bc98aef9d67cca755b6f9df1c4621a398fb20c6a28e023d (card #45, lane-3, reviewer accepted, merger merged).

Native, c03, vGPU as the only display. Trial 5312 (source `19ae6d4b`, flipping on by default): flips on 4 of 5 scored boots; boot 4 never reached a desktop session in 600 s, with no bugcheck, dump or DWM crash, and its cause is unknown (its state was not captured). Flips off 4 of 5 scored, which is 3 of 5 in the raw log: boot 1 hit a soak-tool file-lock error and was replaced by boot 6, and boot 2 had a failed window drag. Trial 5313 (source `01e432fb` plus this patch, flipping opted in with `=1`): flips on 5 of 5, off 5 of 5. Logon loops: 15 of 15 per arm. Boots that logged on: flips on 24 of 25, flips off 26 of 26 (counting the tool-error boot, whose session the log does not show). Shell use and cold boots pass with flipping on. Topology changes (extend, internal, external) pass; clone returns error 31 with flips on and off; every resolution change returns `DISP_CHANGE_BADMODE` (-2), because each output lists one mode. On trial 5313 with the variable unset there were 0 flips (93 DWM blits); with `=1` there were 97 flips and 0 blits. Offline: UMD sweep 33 of 33, `make test` exit 0.

Limits: one unusable boot does not show that flipping caused it; card #76 is open to find the cause, and the default must not go back on before it closes. No speed-up from flipping has been measured: 55.7–63.9 fps with flips on against 25.5–47.2 off is too few samples to claim one. The flips-on native runs are as of source `01e432fb` and were not rerun over the later driver commits on main (#2, #70, #67, #66, #9, #18, #48). The changed default on main is checked by the unit test, the UMD sweep and `make test`, not by a native run. Window drags that do not move and the Explorer `ApplicationFrame.dll` crash happen with flips on and off (card #56). The vGPU output offers a single mode (card #58).

## D3D11 · accept the `R24G8_TYPELESS` depth buffer and its `R24_UNORM_X8_TYPELESS` view, refuse shader reads of that view at draw; Edge still does not render on the vGPU (card #48)

Merge commit `ca357eef` on main (not pushed). Patch SHA-256 8c02c1c71097e0c08980dcd307eef84ab2aa77c80c4e2779ded34d7fcddc12e4 (card #48, lane-1, reviewer accepted, merger merged). Edge 158 still does not render on the vGPU: all its runs still fall back to WARP. A second failure remains, `Unable to initialize SkSurface`, with no failing driver call and its cause unknown (card #75). Skia Graphite is not implemented: it needs the D3D11.1 device interface with `ConstantBufferOffsetting`, and feature level 11_0 fails. Changed: the D3D11 UMD now accepts the `R24G8_TYPELESS` depth buffer with depth-stencil and shader-resource binds, and its `R24_UNORM_X8_TYPELESS` view, which Edge's ANGLE creates. Before, the driver refused the buffer, ANGLE ran out of memory and Edge lost its WebGL context. Shader reads of that view are refused at draw time, so an application that samples it (for example for shadow mapping) now fails at the draw instead of at resource creation; that refusal is tested only offline. The resource is treated internally as `D24_UNORM_S8_UINT`, so that format's copy rules apply to it. Native, c01, typeless depth test with UMD swaps on trial 2026.11.29.5131: unfixed 0 of 3 passed (`CreateDepthSrc=0x8007000e`), fixed 3 of 3 passed with 0 mismatched pixels, 32 frames each; the typed `D24S8` test passed 3 of 3 on both drivers. Edge 158.0.4370.45 with the vGPU forced (`--use-angle=d3d11`, GPU sandbox off for diagnosis): 3 of 3 runs failed, 10 of 10 captures wrong in each run, with WARP modules loaded. Offline: UMD sweep 33 of 33 and `make test` exit 0 on tree `f920a43c`. Edge's sandboxed GPU process refusing the compiler DLL is a separate card (#49).

## UMD, D3D9 · HAL device creation, Clear and back-buffer readback behind `OSVGPU_INTERNAL_D3D9_HAL`, off by default; D3D9 is still not implemented (card #18)

Merge commit `eb0aeb7c` on main (not pushed). Patch SHA-256 463dbdd9f60f9330f46668be7e7fe5d92df81e22ca409161ba003a76ec665498 (card #18, lane-1, reviewer accepted, merger merged). D3D9 is still NOT implemented, and the shipped driver is unchanged: `OSVGPU_INTERNAL_D3D9_HAL` is off by default. Behind the switch, `CreateDevice(HAL)` returns S_OK with software vertex processing, `Clear` works, and a back-buffer readback returns the cleared colour. Native evidence (slot c01, base b0003, UMDs built from the final tree on the trial 2026.11.29.5130 kernel from `11cbfc35`, run as the desktop user): with the switch on, three Clear colours each read back with 0 bad pixels of 4096, and `Release()` returns 0, in 3 of 3 untraced runs and 1 traced run. With the switch off, the probe output is byte-identical to release 357 in 6 of 6 runs, with 0 bugchecks and 0 GPU Xid lines. Offline: UMD sweep 33 of 33 in each switch position, and `make test` exits 0. Limits: with the switch on, `Present` does not work and crashes the application: d3d9.dll faults locking a swap-chain surface before it calls the driver (card #22). The draw functions are null, so an application that draws crashes. The caps still report `D3DDEVCAPS_HWRASTERIZATION`, `D3DPTEXTURECAPS_PERSPECTIVE`, `FVFCaps=1` and `FORMATOP_3DACCELERATION`, and `FORMATOP_OFFSCREENPLAIN` for X8R8G8B8, although only system-memory offscreen surfaces can be created, none backed by drawing or texturing yet (cards #19 to #21). Hardware vertex processing is refused (0x8876086c). The Clear scissor limit is tested only offline. The switch must stay off until cards #19 to #21 back those caps and #22 makes `Present` work; that condition is recorded on #24.

## D3D10/11, measurement · the CPU cost of a draw on current main, the 2 ms latency tail explained (not fixed), and a timing mode in the dynamic-buffers test; batching not done (card #51)

Merge commit `e926ed75` on main (measurement and test change, not pushed). Patch SHA-256 582d47e89a716bf10713f5670b868743afd3506076118a6f1f93a51f7753d62e (card #51, lane-4, reviewer accepted, merger merged). A measurement and an explanation, not a fix: no driver change, nothing fixed, no batching. Merged: a timing mode in `test_d3d11_dynamic_buffers` and the note `d3d-draw-split-20261130.md`. Measured on unmodified main `89a229ae` (trial `5487`, slot c04, nine bursts of 4096 draws): time inside `Draw` had a median of 237 µs (range 223 to 375 µs), and time until idle per draw a median of 344 µs (range 295 to 454 µs), about 2900 draws/s at the median (roughly 2200 to 3400 draws/s across bursts). Per-step split from a counting build (trial `5486`, on `e4893a92`, with counters that are not in the tree): `Render` 102 µs, `SubmitCommand` 106 µs of which 26 µs is publishing, doorbell to seen 182 µs including timer waits, retirement 26 µs. The counters add about 60 µs per draw. Latency tail: samples over 1.5 ms are packets whose completion the completion DPC did not see within its 60 µs wait, so they fell to the roughly 2 ms timer. The per-round correlation is 0.996 over 9000 samples, and 0.994 with a 2 ms pause before every draw. Not covered: why the GPU sometimes takes longer than 60 µs is not known; another guest (c01) was running during the runs; the tail is explained, not fixed; batching is not done and its gain is not measured (card #74); guest processor use of the bounded wait was not measured; the claim that `SubmitCommand`'s extra ~80 µs is the DPC holding the lock is an unmeasured hypothesis. No checklist row changed.

## D3D11, measurement · ETW timing records for staging Map, copy, UpdateSubresource and GenerateMips, the upload-cost probe and report scripts, and the native cost figures (card #9)

Merge commit `e4893a92` on main (measurement and tooling, not pushed). Patch SHA-256 5b44316fecbd5e0c76125f2dc8d52f71b4f5460f96040843ff026bfdf49ec637 (card #9, lane-2, reviewer accepted, merger merged). A measurement, not a fix: no wait was removed. Merged: ETW timing records for staging `Map`, copy, `UpdateSubresource` and `GenerateMips`. They emit nothing unless a trace session listens (keyword `0x2` on the presentation provider); with no session, each operation pays only the provider-enabled check and a one-time registration. Also merged: the `d3d11-upload-cost-test` probe (`test_d3d11_upload_cost`), two guest report scripts, and the note `d3d11-staging-upload-20261129.md`. Measured on trial `5210` (`002816a5` plus the records, slot c02, three cold boots, each with logon and 180 s of shell use): write-only uploads waited about 0.5 to 0.7 s per boot; DWM's copies between its flip buffers waited about 1000 times for 13.7 to 13.9 s per boot; DWM readbacks waited 1.4 to 1.5 s. Probe: every upload waited 81 to 97 ms while GPU work was queued, and `DO_NOT_WAIT` reported an idle staging texture busy in 5 of 5 runs. Not covered: the figures are from `002816a5`, not current main; nothing native has run with the records on current main; removing the upload waits is card #73, and DWM's flip-buffer copies are card #72. No checklist row changed.

## Direct2D, tests · the scene test records a depth account and fails if a Direct2D draw has a depth view (card #66)

Merge commit `a9a9c9ed` on main (test change, not pushed). Patch SHA-256 11618fceaccce7ffb9cdcfde186c828c18b1723d6c0dc046eed459651d29ed89 (card #66, lane-4, reviewer accepted, merger merged). Test code and a note only; no driver change. The Direct2D scene test now records the five depth-stencil states Direct2D creates and which draws bind them, and it fails if a Direct2D draw has a depth view. Native evidence: trial `5484`, built from `11cbfc35`, flipping on, on slot c04. All five states have stencil off. In each of the three mirror runs, 218 Direct2D draws, 0 had a depth view and Direct2D made no `CreateDepthStencilView` call; state 0 (depth test off) was bound at 34 draws and states 1 to 4 were never bound. The plain run recorded 11 draws, state 0 bound at 11, and the same zero counts. 28 of 28 scenes passed in all five runs (the WARP reference and four vGPU runs). Offline: `make test` exited 0 on the base with the change. Not covered: only the test's 28 scenes are covered, not the shell's own Direct2D use or any Direct2D feature they do not exercise; the failing branch has never fired; no pixel tests were added for the five states, because no pixel these states could change was drawn. `4e188ac9` (#67) merged after the trial and only pins the shader compiler DLL, so it cannot change what Direct2D creates or binds. No catalog row changed; the card names none.

## UMD · the shader compiler module is pinned after its first load, so device create and destroy no longer leak TLS slots (card #67)

Merge commit `4e188ac9` on main (driver change, not pushed). Patch SHA-256 1a23c2b52f63236cedc5423b8d114e427ca44ac9b0622888f361b66589b4d323 (card #67, lane-4, reviewer accepted, merger merged). Before: the UMD loaded `osvgpu-shader-compiler.dll` for each device and called `FreeLibrary` when the device was destroyed. Each load and unload cycle leaked a TLS slot: one per cycle under Wine, two per device on Windows. A process that kept creating devices ran out of TLS indexes and aborted. Change: once the compiler has loaded and its required exports are found, the UMD pins the module with `GetModuleHandleExW`, so later devices get the same loaded module and the per-device `FreeLibrary` no longer unloads it. Native evidence: trials `5482` (control) and `5483` (fix), both built from `11cbfc35`, flipping on, on slot c04. Control: 3 of 3 runs aborted between cycles 500 and 600, losing 2 free TLS slots per device. Fix: 3 of 3 runs passed 1500 create, shader compile and destroy cycles, with 1081 free slots throughout. Offline: a replay of the UMD's load, compile and destroy path held 1083 free slots flat through 1500 cycles; the sweep passed 33 of 33 and `make test` exited 0. Not covered: which DLL's TLS key leaks is not isolated, so pinning avoids the leak but does not repair it; a process that has built a shader keeps the compiler mapped until it exits; if the pin call fails, the load still succeeds and the old leak applies, which is not handled or tested; anything that loads and unloads the compiler by another route, including the Vulkan ICD, is unchanged; LogonUI's repeated device creation (card #55) is a separate fault. No catalog row changed; the card names none.

## UMD, D3D9 · D3D9 has a fixed-function HAL behind OSVGPU_INTERNAL_D3D9_HAL, off by default; with the switch on, GetDeviceCaps(HAL) passes, and D3D9 is still not implemented (card #70)

Merge commit `72ef7c10` on main (not pushed). Patch SHA-256 391b12358ddfc124310eefc5fc90acac0dd317a8802c84a08f9366fdea3839a1 (card #70, fixer-3, reviewer accepted, merger merged). D3D9 is still NOT implemented, and no D3D9 capability is claimed by default. Behind the internal switch `OSVGPU_INTERNAL_D3D9_HAL`, off by default, the UMD now reports the minimum adapter caps the D3D9 runtime accepts for a HAL device. The cause of the earlier rejection, found with a debugger and public symbols: `d3d9!IsD3DHALSupported` requires `PrimitiveMiscCaps` bit 0x2000 for shader model 2.0 or later, and the runtime strips that bit from the caps it returns, so copied caps could never pass. Two more requirements, shown on the guest: `D3DDEVCAPS2_STREAMOFFSET`, and a non-zero `DevCaps`, or the display format is dropped. Native evidence: trial 2026.11.30.5960, built from `002816a5` plus the patch, flipping on. With the switch on, `GetDeviceCaps(HAL)` returns S_OK in 6 of 6 runs, and with software vertex processing `CreateDevice` reaches the driver and then stops, because the device table has no resource-creation or resource-acquire functions. With the switch off, the results equal release 357. Limits: with the switch on, four reported values (`D3DDEVCAPS_HWRASTERIZATION`, `D3DPTEXTURECAPS_PERSPECTIVE`, `FVFCaps=1`, `FORMATOP_3DACCELERATION`) claim rasterizing and texturing that the driver cannot do yet, because the runtime requires them to report a HAL at all. So the switch must stay off until drawing backs them (card #18). Shader versions are 0.0, and no hardware transform and lighting is claimed. Some required values were read from the runtime's disassembly and not varied one at a time. Hardware vertex processing is refused by the runtime (0x8876086c).

## Tooling, base image · base build tidy empties the kept WER reports, so children stop replaying old kernel reports (card #44)

Merge commit `af04262a` on main (tooling change, not pushed). Patch SHA-256 2bff08e258f89a72e74f9359af4a4019e34fa96bc3760e7de9882c8cd0fb90d4 (card #44, lane-4, reviewer accepted, merger merged). Before: a child of base `b0003` logged Windows Error Reporting events 1001 for old kernel and bugcheck reports (`LiveKernelEvent` 141, 1a1, 1b0 and 193, `BlueScreen` 119 and 50) after every boot. Their `Report.wer` files were dated 2026-11-05 to 11-19, before the base was made, so they read as new TDRs and bugchecks. Change: the `base build` tidy now empties WER `ReportArchive` and `ReportQueue` (contents only; the folders stay) before it clears the event logs, and prints how many reports it removed. Native evidence: on a disposable child of `b0003` on slot c04, about 4 minutes of boot before the change logged 1,222 replayed kernel and bugcheck events. After the tidy script ran on that child, two cold boots logged none of them, and no kept report predates its boot. Offline: `test_vgpu_rounds.py` passed 32 of 32 on src `002816a5` with the patch. Not covered: the proof with a real base build. `base build` needs a closed round, so that check is deferred to card #42, which runs it at the next round boundary. Until a new base exists, children of `b0003` keep replaying these events. No catalog row changed; the card names none.

## D3D11, DWM · Direct3D buffer views take the Vulkan texel-buffer formats; a soak check from cold boot through shell use (card #2)

Merge commit `388dc8c5` on main (driver change and soak tool, not pushed). Patch SHA-256 37738f4d37a691f389a533c5880a56fbf664a65d7384355504f706bdd805f6d9 (card #2, lane-2, reviewer accepted, merger merged). Before: a Direct3D buffer view in `R16_SINT` was refused, and DWM then got `D3DDDIERR_DEVICEREMOVED`; the shader compiler refused every signed integer buffer load; LogonUI faulted on refused view formats (card #38). Change: Direct3D typed buffer views take their formats from the same table as Vulkan texel buffers, and the shader compiler accepts integer buffer fetches. The new soak tool `windrivers2/tools/dwm_soak.py`, with 15 offline tests, cold boots the guest and runs Start, Search, Settings and a window drag; it passes only with one unchanged `dwm.exe` on the OSVGPU adapter, no DWM fault, and a taskbar that answers after each step. Native evidence: trial 2026.11.29.5209, built from `947b6a92` plus the patch, flipping on: 5 of 5 cold boots passed. Each boot had one `dwm.exe` on the OSVGPU adapter, 0 DWM faults and 32 of 32 shell steps, and the slowest taskbar answer was 17 to 33 ms. No LogonUI fault (card #38) occurred in those five boots. Negative control on released 357: FAIL, with 2 DWM processes, 123 DWM faults and 7 of 32 steps. Offline: the UMD sweep passed 32 of 32 on the merged tree. The buffer-view probe passed pixel-exact on trial 5206 (WARP and OSVGPU) and was not rerun on 5209. Limits: the tool cannot see a device removed inside a DWM that keeps running; only the trace build shows that, and in its trace boot DWM's only driver error status was "still drawing". Draws the driver drops without a report were not counted in any trial. DWM also holds a Microsoft Basic Render Driver device with 2 to 3 times our adapter's engine time in every boot (card #71). LogonUI can still crash when its compiler load leaks a TLS slot (seen in trial 5208; card #67). Open follow-ups: #39, #45, #55, #56, #67 and #69. Card #38 closes separately. No catalog row changed; the card names none.

## D3D9, UMD · a resource with submitted work keeps its pages until a synchronous destroy returns (card #62)

Merge commit `01e432fb` on main (driver change, not pushed). Before: `release_backing` in the D3D9 context called `DeallocateCb` and then freed the pages, even when clear or colour-fill work queued earlier could still name the allocation. This is the same lifetime gap card #54 fixed for D3D10/11. Change: a resource that a submission has named (clear or colour fill, set even when `RenderCb` fails) is destroyed with `DeallocateCb2` and `SynchronousDestroy`, which returns only after that work; only then are its pages freed, on resource destroy and on device destroy. There is no waiting list. If the runtime offers no synchronous destroy, the pages are kept rather than freed early. Evidence: OFFLINE ONLY. A new test with six cases (never submitted, cleared, failed submission, partial colour fill, no synchronous destroy, left to device destroy) gives a UMD sweep of 32 of 32 runs with the fix and 31 of 32 without it. There is no native run, because D3D9 HAL device creation does not reach this code yet (cards #12 and #18). A wait on every destroy may need to become card #54's deferred list once D3D9 submits real rendering. No catalog row changed; the card names none.

## D3D10/11, UMD · a NULL sampler draws with D3D's default state, and refused draws are reported per check (card #46)

Merge commit `7afbfeb5` on main (driver change, not pushed). Before: a draw with an empty sampler slot was refused and dropped, and so were draws with an unbound shader resource, a coloured `BORDER` or `MIRROR_ONCE`; each device showed at most one debugger line for these refusals, so a missing draw left no trace. Change: an empty sampler slot now draws with D3D's default sampler state (linear, clamp, every mip level). A refused draw is now reported per check, in the debugger output and as an event from the driver's ETW provider, at the 1st, 2nd, 4th and 8th drop per check in a process; a submitted draw pays only two extra field writes. A draw with a shader that failed to compile or with no uploaded program is reported with a reason, and a failed shader creation reports its stage and the real error code. Native evidence: trials built from `947b6a92` with flipping on. The default-sampler readback passed 12 of 12 runs plus WARP. On the normal build 5470, five refused draws gave three events (counts 1, 2, 4); unpatched 5471 gave none. In a traced shell session 0 draws were refused, in 21 processes of 15 programs. Limits: the NULL-sampler driver path is covered offline only, because the D3D10 and D3D11 runtimes substitute their own default sampler, so a NULL never reaches the driver; the shader-failure reports are tested offline only; unbound shader resources, non-black border colours and `MIRROR_ONCE` are still refused (card #68). Not covered: refused views, resources and states, compute dispatches, `DrawAuto`, D3D9, and the first logon after boot, because the shell trace starts about 100 s after boot. No catalog row changed; the card names none.

## D3D11, DWM · every resource DWM creates is accepted by the driver; trace records and an offline size regression added (card #6)

Merge commit `f2f6f642` on main (trace-only records in trace builds, no change in normal behaviour; not pushed). Measurement: a trace of DWM's real resource creation on trial 2026.11.29.5127, built from `947b6a92` plus the trace lines, with flipping on, with both adapters and with the vGPU alone, through logon and scripted desktop use: 11216 resource requests, 0 refused and 0 failed creations, and all 5860 render target views accepted. DWM created only 2D BGRA8 and RGBA8 textures, in 27 size classes, up to 2080x800 and 1024x1 with 11 mips, all already accepted by the driver; no sRGB, typeless or A8 resource appeared, so no admission fix was needed. The patch adds trace records in trace builds only, moves the acceptance checks into their own functions with no change in behaviour, and adds an offline test over 59 sizes in the 27 classes. Limits: only acceptance was checked, not speed, with one run per configuration. The trace also showed the kernel rejecting some draws with E_INVALIDARG, after which the process loses its D3D device (card #69), and stalls of 25-70 s with the vGPU as the only display (card #56). No catalog row changed; the card names none.

## Tests, UMD · the UMD sweep runs every test_umd_* target and exits 1 for a failed run, 2 when it cannot run (card #59)

Merge commit `71fbbbe0` on main (tests and tooling only, no driver change; not pushed). The UMD sweep (`windrivers2/tools/umd_sweep.sh`) now runs all 13 `test_umd_*` executables: 32 runs instead of 29, by adding `test_umd_counters`, `test_umd_format_query` and `test_umd_multisample_query`. A failed test exits 1; a setup error or missing input exits 2. One expectation in `test_umd_format_query` changed, because card #8 made `A8_UNORM` report sample-only support on purpose. The reviewer's own run passed 32 of 32; breaking one check in each added test made the sweep fail with exit 1 each time. Evidence is offline only; no native run was made. No catalog row changed; the card names none.

## Tests, Direct2D · scene edge differences explained by a per-draw WARP replay; scene test tightened (card #65)

Merge commit `0afcbe33` on main (test change, no driver change; not pushed). The edge differences of up to 36 in the `geometry`, `path` and `layer` scenes are not a driver defect. On WARP, Direct2D makes no Direct3D draws and draws by itself; on the vGPU it issues ordinary triangle draws. Each vGPU draw, replayed alone on WARP's Direct3D with the same shaders, state, buffer and texture bytes, matches within 1 of 255 in every scene. The scene test now requires a tolerance of 2 on every replayed draw and keeps the older bound of 48 against Direct2D's own image only as a sanity bound. The replay check fails when vertices are moved by a quarter pixel. The `bitmap-nearest` failure of up to 141 came from an older driver install and a test that sampled on texel boundaries; that was fixed with card #8, and the scene now matches exactly. Native evidence: trial 2026.11.29.5125, built from `f787bd85`, flipping on, 28 of 28 scenes in each of 3 runs. Limits: the replay reads its data back from the vGPU, so a bad upload would not be caught; the three text scenes are not replayed; the link of the old failure to trial 5111 fits the records but is not proven. No catalog row changed; the card names none.

## D3D10/11 · wireframe triangle edges rasterized with diamond-exit lines, as for line topologies (card #64)

Merge commit `a7a3f416` on main (driver change, not pushed). Cause: the miniport set the line multisample override (method `0x1418`, diamond-exit rule) only for line list and strip topologies, so triangle edges in `FILL_WIREFRAME` lit pixels beside the line. Fix: `draw.c` sets the override for wireframe draws too, and `test_draw.c` now requires it. Native evidence: trial 5123, driver source equal to main `1946c48d` plus this patch, flipping on: `d2d-wireframe` and `d3d-wireframe` differ from WARP in no pixel, with lit-pixel counts equal to WARP's, in 3 of 3 runs. Before the fix, trial 5122 differed by 5 pixels (`d2d-wireframe`) and 118 pixels (`d3d-wireframe`); that arm ran once. Limits: "matches" means within the test's tolerance of 2 (the largest channel difference seen on the vGPU was 1); wireframe with multisampling or antialiased lines is still refused, as before, and Direct3D's other line rules for those states were not tried. No catalog row changed; the card names none.

## Tools, UMD · LogonUI DDI trace tool and trace-only refusal logging (card #57)

Merge commit `99c1e81b` on main (diagnostic tool and trace-only logging, no change to normal behaviour; not pushed). `windrivers2/tools/logon_ddi_trace.py` and a trace build of the UMD (`OSVGPU_DDI_TRACE=1`) record, per process at logon, every refused size check and each failing call; the tool summarises them. In a normal build the refusal returns the same value as before; its preprocessed source matches main apart from redundant parentheses and shifted `__LINE__` values. Finding: in LogonUI the UMD refuses `pfnCalcPrivateShaderResourceViewSize` for a buffer view in `R16_SINT`, and Windows returns it as E_OUTOFMEMORY without an error callback. Native evidence: trial 2026.11.29.5950, built from `19ae6d4b`: 5 of 5 cold boots faulted without the patch of card #2, and 0 of 6 faulted with it. Limits: the XAML callee at `Windows.UI.Xaml.dll+0x21572e` is not named; the link from the refusal to the fault is inferred from that A/B; the fix is card #2's patch, which is not merged yet; LogonUI still loses its device on indexed draws (card #55); card #38 stays open until #2 is merged and five clean cold boots are shown on main. No catalog row changed; the card names none.

## Direct2D · blend states, dual-source blending with one render target, and A8 and BGRA sampling (card #8)

Merge commit `ce15ca73` on main (driver change, not pushed). Direct2D now gets the blend and sampler states it uses at feature level 10_1 on the OSVGPU adapter, where some were refused or wrong before. Dual-source blending (factors 16–19, used for ClearType text) is accepted when the draw has at most one render target; with more than one it is refused, in the UMD and in the KMD encoder. A8 textures can be sampled and staged, but not rendered to; creating an A8 bitmap used to fail in `CreateBitmap`. DDI trace builds log the blend, depth, rasterizer and sampler descriptors; normal builds are unchanged by that part. Native evidence: trial 2026.11.29.5121, driver source equal to main `d75c0064` plus this patch, flipping on. The Direct2D scene test passed 26 of 26 scenes in 3 runs, with WARP as the reference; blending, BGRA sampling and ClearType are within 1–2 of WARP, and the dual-source scene matches. Limits: wireframe fill is still drawn wrong (card #64); the geometry, path and layer scenes differ from WARP on edges by up to 36, with the cause unknown (card #65); the five depth-stencil states Direct2D creates have no test (card #66). A8 render targets remain unsupported. No catalog row changed; the card names none.

## UMD · no eviction of allocations that submitted work still uses; their pages are freed after that work retires (card #54)

Merge commit `40900bde` on main (driver change, not pushed). Cause: on resource destroy the UMD evicted an allocation that submitted work still referenced, so Windows marked the D3D device hung (`DXGI_ERROR_DEVICE_HUNG`). DxgKrnl logged an eviction with a pending DMA reference, then `VidSchMarkDeviceAsError` reason 15. Fix: the UMD no longer evicts. The backing pages of a destroyed allocation wait on a FIFO until the work in flight has retired. The FIFO is drained at each submit, flush and destroy; it is bounded at 128 entries or 64 MiB, and when the bound is hit a synchronous destroy is used instead; it is drained on device destroy. Native evidence (trials 5118 and 5119, built from `19ae6d4b`, flipping on): unchanged main (trial 5115) hung 4–5 devices per run in 6 runs; the patched build hung no device in 7 normal, 20 stress and 3 trace runs, and reason-15 errors in the trace went from 4 to 0. Limits: device removal and the fallback paths (synchronous destroy, kept pages) were not exercised on a guest; the in-flight check is per device, not per allocation; the two arms have unequal run counts (6 before, 30 after). The same early free in the D3D9 code is card #62; the Reason 14 errors from WindowsTerminal are card #61. No catalog row changed.

## Tooling · the UMD sweep wrapper and its fixtures are kept in the repository (card #53)

Merge commit `442d9acb` on main (tooling only, no driver change; not pushed). `windrivers2/tools/umd_sweep.sh` is now in the repository, with its helper sources (`replay_compiler_build.py`, `hlsl_to_dxbc.c`, `tessellation_fixtures.c`) and its documentation in `windrivers2/mk/tests/README.md`, section "The UMD sweep". The sweep no longer depends on files under `tmp/`: its fixtures are built from `tests/shaders/*.hlsl` on each run, and no binaries are stored in Git. It still needs root for the mount namespace and the shared toolchain directories outside Git (Wine base, Mesa build, runtime DLLs, SDK and WDK headers). Evidence is offline only: a reviewer ran the documented command on a fresh clone with this change applied and got 29 of 29 runs passed; with one check deliberately broken it gave 28 of 29. Limits: `test_umd_counters`, `test_umd_format_query` and `test_umd_multisample_query` are not in the sweep yet (card #59), and a failing run exits 2, the same code as a missing input, so read the summary line, not only the exit code. No native run was made.

## Tests · `make umd-sweep` runs the two 4x compiled UMD draw modes and `make test` runs both completion-path Python harnesses (card #52)

Merge commit `5054f463` on main (tests and build setup only, no driver change; not pushed). The two 4x `compiled` UMD draw modes (`--rgba8-4x-compiled` and `--rgba8-4x-compiled-10.0`) now run in `make umd-sweep`, which passes 29 of 29 with nothing excluded. `make test` now runs the legacy fence-notification harness and `test_wddm_debug_snapshot.py`, which did not compile before; both exit 0. The cause was the test setup: the compiled modes need the shader compiler DLL beside the 4x UMD, and it was not there. One assertion in `test_private_srgb_resolve` had also been stale since efa49d3e. The corrected expectation: with 4x enabled, RGBA8 sRGB reports one 4x quality level and the multisample render-target flag, like plain RGBA8, and never multisample load. Evidence is offline only: the sweep and `make test` runs in the reviewer's and merger's scratch trees, plus the lane's mutation checks, which made each harness fail when its check was broken. No native run was made.

## Tests · `make umd-sweep` runs every UMD Wine replay and fails on any non-zero exit (card #47)

Merge commit `11ad30bd` on main (tests and build rules only, no driver change; not pushed). `make umd-sweep` runs all 27 UMD sweep cases under Wine, each with its fixtures, and exits 0 only when every case passes; "same exit codes as main" is no longer a pass. On main before this, nine of the 26 plain runs were red or never ran, and none of them was a driver bug. Four never ran for lack of arguments or input: `shader_ownership`, `shader_ownership_geometry`, `tessellation` and `spirv`; the sweep now supplies what they need. Five failed: `rgba8-4x-on` needed a DLL built with `OSVGPU_INTERNAL_RGBA8_4X=1`; both `staging-subresources` runs used a mock that had been stale since #5 and now models the section-backed shared allocation; both `array-sample` runs had no shader compiler DLL beside them, and the sweep builds one from the tree under test. The `shader_ownership` expectation was stale and now checks that a refused draw is dropped and counted; `tessellation` needs a second compiler build that exports its entry point, which the sweep builds (the shipped `.def` is unchanged). The two 4x `compiled` draw modes are excluded by name on every run and tracked on card #52. Evidence is offline only: the reviewer's own sweep run gave 27 of 27 passed, and a deliberate change to the staging mock's format check made the sweep exit 2 with both `staging-subresources` runs failing. The fixtures are in `tmp/qualification-queue/goal5/card47/` with SHA256SUMS. A merger runs `tmp/qualification-queue/goal5/card47/umd-sweep.sh <windrivers2 dir> <new run directory under tmp/runs/>` and requires exit 0.

## KMD · a private resource with the section-backed description is accepted on purpose, and paging is tested (card #36)

Merge commit `0b828fd7` on main (no behaviour change; a comment in `windrivers2/src/kmd/wddm.c`, a paging test and a note; not pushed). `DxgkDdiCreateAllocation` gets no sharing signal at creation, so the miniport cannot tell a private resource that carries the section-backed description from a shared one. The driver now records that accepting it is intended: any process can get the same backing by creating the resource as shared, so refusing the private case would protect nothing. The property that has to hold either way is that the GPU never reaches a page the driver has released. the legacy allocation-formats harness gains `check_paging`, which runs the real map, unmap, bind and release code against a mock host, including a refused free and an unknown registration result, and checks after every release that the GPU can reach no released page. Evidence: the cross-process shared-surface test passes on the same build, and a native run with private targets forced section-backed made 6 private binds and 6 unbinds with no failures and no host Xid. Not tested: forced eviction under memory pressure, and the staging texture, which did not take this path. The private state was reached through a modified UMD, not hand-written D3DKMT calls. No catalog row changed.

## D3D10/11 · finished draw packets are retired from a deferred call instead of the 1 ms timer (card #34)

Merge commit `1afbde34` on main (driver change in `windrivers2/src/kmd/wddm.c`, a note and offline replay cases; not pushed). Each D3D10/11 draw is its own packet. The miniport noticed completion only when its one-shot 1 ms timer fired, about 2.1 ms later in the guest, while a tiny draw finished about 21 µs after the doorbell. After each submission a deferred call (DPC) now waits up to 60 µs for the packet's markers and then runs the existing timer retirement code. Nothing is batched and nothing is reordered; the timer stays as the fallback. Measured on the native 4096-draw frame test (one 4×4 px quad per draw): before, trial 5430 (2 frames per phase), about 435 draws/s, frames 9.3–9.5 s. After, trial 5431 (2 and 24 frames, plus a 199 s soak of about 512,000 submissions) and trial 5432 (the exact tree, 2 and 8 frames), 2050–3200 draws/s, frames 1.3–2.0 s. Every run had zero wrong pixels and matching frame hashes, and no host Xid, timeout or bugcheck was seen. Flipping (#41) was on in 5432. Limits: a busy queue can hold one guest CPU at DISPATCH_LEVEL for up to 4 ms at a time, and the wait holds `graphics_submit_lock` for up to 60 µs. In 2 of 6 patched latency runs, over 10 % of draws still took about 2.3 ms (card #51; cause unknown). No reset or preemption was forced natively, the #33 present test was not rerun, MSAA resolve has no native coverage, and no application or desktop-frame timing was measured. The change is on by default with no switch. Notes: `windrivers2/notes/d3d-draw-completion-20261129.md`.

## D3D12 · the vGPU host maps, unmaps and remaps GPU addresses at a chosen address (investigation, card #25)

Merge commit `82fa1b85` on main (driver code behind a default-off switch, a decoder tool, a note and tests; not pushed). This is an investigation result, not a feature. Measured on trial 5110, guest c01: the vGPU host lets a guest reserve GPU address space at an address it chooses, map a page there, unmap it and map another page at the same address. The reserve, map, unmap and remap probe ran three times at two addresses (0x700000000, 0x2000000000 and 0x700000000 again). Every step succeeded, and a GPU copy read the expected page each time (A, then B, then A). No bugcheck and no host Xid. Inferred, not measured: that these host calls are enough for a miniport-managed mapping layer that satisfies VidMm's GPU-MMU contract, and the host handler behaviour, which comes from reading the plugin's dispatch code. Not measured: pages above 4 KiB (64 KiB and 2 MiB are untested); unmap while work is running (remap was tested with the channel idle, so the guest must order unmaps); real page tables (host functions 53, 56, 61 and 79 were not analysed); and whether WDDM 2.9 can host a D3D12 device without GPU virtual addressing, which is not established. D3D12 is still not implemented and no D3D12 row changes. The probe is behind `OSVGPU_INTERNAL_VA_REMAP_PROBE`, which is off by default. The native run was on a tree from before the rebase over #15 and #41. Note: `notes/d3d12-gpuva-host-interface-20261129.md`. Evidence: card #25, attachment card25-native-evidence.md.

## DXGI · fullscreen flip-model swap chains are composed by DWM; direct flip is unsupported; Edge 158 does not render on the vGPU (card #33)

Merge commit `e3a3af92` on main (test tool, probe page and notes; no driver code change; not pushed). Native, c03, signed trial 2026.11.29.5310, which has desktop flipping (#41) but predates the UMD change of #15. Fullscreen: a flip-model swap chain with `SetFullscreenState` returned `S_OK`, and 60 of 60 frames matched; DWM composed them. Direct flip: not supported. `CheckHardwareCompositionSupport` returned 0 and no frame was reported as overlay; the driver declares no direct-flip or overlay capability, and every flip went to DWM's three allocations. Edge 158.0.4370.45: does not render on the vGPU; it uses WARP by default. Forced onto the vGPU it fails: Skia Graphite needs `ConstantBufferOffsetting`, which the vGPU reports as 0, and feature level 11_0 device creation returns `0x887a0004` (card #48); surface creation also fails, and the failing D3D call was not traced (card #48). With the GPU sandbox on, Code Integrity blocks the shader compiler DLL in Edge's GPU process (card #49). No DWM fault in any run. Limits: WebView2 was not run separately; the canvas result on WARP varied between runs and the cause is not known; 'matches' means within 1 colour channel for the flip probe and within 2 for the Edge check.

## Shell · the taskbar answers and Start opens with OSVGPU as the only display: a refused border sampler made DWM rebuild its device in a loop (card #15)

Merge commit `31a5c51d` on main (driver change, not pushed). Cause: Direct2D binds a sampler with BORDER addressing and a transparent-black border colour. The sampler encoder did not accept BORDER, so the draw returned `DXGI_ERROR_UNSUPPORTED`. The UMD reported that as device removed, so DWM rebuilt its device and met the same draw again, in a loop. Fix: transparent-black BORDER is accepted in the UMD and the miniport through the shared sampler header; other border colours are still refused. A draw refused with `DXGI_ERROR_UNSUPPORTED` and no retained submission is now dropped and the device kept; all other failures still remove the device. Evidence: native, trial 2026.11.29.5108 with flipping (#41) off, three cold boots with OSVGPU as the only display: taskbar answered 276/276, 289/289 and 289/289 probes, and Start opened 8/8 in each boot. Before the fix (trial 5104) the taskbar answered 0/176. DWM kept one process per boot, with no bugcheck and no NVRM Xid; the new border cases read back 1024/1024 pixels exactly in both texture modes. Limits: boot 1 still idled high (dwm 33 %, explorer 62 % of a vCPU) and was not sampled, while boots 2 and 3 idled at 0 %; the cause of explorer's loop was not traced; shader-compile failures and missing programs are now also dropped, without removing the device, and show only in a one-time debug string (card #46); flipping (#41) was off in the proof (card #45); 32-bit is not built, because the i686 compilers are missing; one LogonUI c000027b fault per boot remains (card #38); other refused state (NULL sampler, unbound SRV, other border colours, MIRROR_ONCE) is unchanged (card #46).

## DWM · the desktop flips instead of copying a full screen per frame; flipping is on by default (card #41)

Merge commit `9d973509` on main (driver change, not pushed). Desktop flipping is now on by default: DWM presents by flipping instead of copying a full 800x600 surface every frame. `OSVGPU_FLIP_PRIMARIES=0` turns it off and restores copy presentation. The UMD gives a displayable, non-shared, non-discard BGRA8 UNORM 2D optional DXGI primary with no initial data the mandatory primary's scan-out-capable allocation instead of `NO_SCANOUT`. The first trial hung because the miniport's MPO3 handler accepted only plane disables. DxgKrnl sends every flip through MPO3, so all 24494 flips were refused and resubmitted at every vblank, and DWM stalled. The merged handler passes one enabled, unscaled plane zero to the existing flip path; the latch and the vblank report are unchanged. Evidence: native on c03, trial 2026.11.29.5310 with flipping on by default: 0 DWM blits and 75-87 flips per load (flips off: 79-83 blits); 85 of 85 exact GDI captures on boot 1, after a DWM restart and on a second cold boot; 14 present modes and 15 of 15 shared and flip-probe checks pass; 2274 MPO3 calls, none rejected; no DWM fault except the deliberate restart; no host Xid. Offline: `test_umd_draw`, `test_wddm_mpo` and `test_wddm_stop` cover the rule and each refusal; the merger built the patched and main trees and `make test` passes. Limits: no speed-up is claimed (the frame rate was higher in every sample but the spread is large, and one flips-off run gave 84.4 fps; DWM CPU shows no clear difference). The completion report comes from the legacy CRTC_VSYNC address report on this guest, and another Windows build could differ. Pixels are judged through GDI capture; nothing in hardware reads the output. Not tested with flipping on: Start, Search and Settings; a mode change (only 800x600 is offered); OSVGPU as the only display (card #45); independent flip (card #33); fullscreen; more than two boots; 32-bit (the i686 compilers are missing).

## Boot · the guest agent answers 6-10 s later when the vGPU adapter is enabled (card #16)

Merge commit `38185082` on main (tools and a note only; no driver change; not pushed). The extra delay with the vGPU adapter enabled is attributed: most of it is spent before any driver code runs. Five cold boots per configuration on round r0006, base b0003, medians: released driver 2026.11.27.357 with the adapter disabled 11.19 s; released 357 with it enabled 18.36 s; current-main trial 2026.11.29.5420 (main `4170d3fc`) with it enabled 16.69 s. Of trial 5420's extra 5.50 s, about 5.3 s is Code Integrity checking all 3631 catalogs while PnP loads `osvgpu-wddm.sys` (5.31 s in a traced boot; 5.38 s in Windows' own timing record). `DriverEntry` runs only after that, and the later loads such as `fastfat` and `vioser` finish after ours. Limits: the Smart App Control explanation for the catalog check is inferred from policy records and guest state, not tested, because the setting was not changed; the decision is on card #43. The shorter `StartDevice` on 5420 (0.07 s) is not isolated to a cause. Nothing was reduced; the card's done-when is met by showing the delay is outside the guest driver code. `boot_gap.py` ran in all three configurations as committed. The `boot_trace.py record` path has not been run end to end; its summary step reproduced the saved numbers. `make test` was not rerun (syntax and diff checks only). Evidence: 15 cold boots in the table (five per configuration), with raw JSON, host logs and both trace recordings on card #16.

## Tooling · the base build gate requires DWM on the vGPU UMD and no DWM faults (card #40)

Merge commit `469db507` on main (tool and tests only, not pushed). The `vgpu-rounds` base build gate now needs at least one `dwm.exe`, every one with `osvgpu-wddm-umd.dll` loaded, and refuses on a `dwm.exe` Application Error (1000) or a `Dwminit` exit or failure event since boot. An unreadable Application log fails the gate. `Dwm` and `DwmFaults` are stored in the gate report in `base.json`. Evidence: `tests/test_vgpu_rounds.py` passes 31 of 31, and its new test fails when any one of the three refusals (missing UMD, DWM faults, unreadable log) is removed on a copy. In the guest, the gate script run as SYSTEM on c03 refused clean driver 2026.11.27.357 (no UMD, 24 DWM fault events) and passed trial 2026.11.29.5306 (UMD loaded, no faults); the host showed no Xid after either. Limits: proven by the offline tests and the in-guest gate script only. A real `base build` with the new gate and the update of the tool on the host are deferred to card #42. The `Dwminit` refusal matches the exit message at any event level, and those levels were not recorded. Bases b0002 and b0003 (driver 357) are now refused, so a support or refresh build on them needs a driver package that includes #11. No checklist row changes: the card names no row.

## Tooling · the checklist publish script and its placeholder guard are kept in the repository (card #17)

Merge commit `d3c4d920` on main (tools and tests only, not pushed). `windrivers2/tools/publish_nvos.sh` builds the site into a work directory under `tmp/`, runs `check_nvos_placeholders.sh` on the six upload files before anything is uploaded, uploads with the index last, checks the server SHA-256 sums, modes and HTTPS copies, and only then removes hashed assets that no published file names. `nvos/README.md` documents the commands and `tests/test_publish_nvos.py` runs in `make test` without network. Evidence: the documented dry run from a clean checkout gave files byte-identical to the live site; `make test` passes (7 publish cases); a second dry run from the merge scratch made no remote change except a directory listing and exited 0; a test placeholder planted in a scratch changelog stopped the dry run before any remote call. Limits: the script has not yet done a real publish, and a real publish without `--keep-old` removes about 596 old assets. No checklist row changes: the card names no row.

## KMD · the section-backed private-data marking is accepted only on resource allocations (card #32)

Merge commit `de55223b` on main (driver change, not pushed). DXGK gives the miniport no "shared" flag at allocation creation, so the kernel driver now requires `Flags.Resource` for the section-backed marking: a non-resource allocation carrying that data is refused. The reviewed check is in the legacy allocation-formats harness (`check_backing`), which fails when the zeroing is removed. Limits: a private D3D resource carrying the same data is still accepted; it cannot be told apart at creation and gets fresh zeroed VidMm pages with no caller memory, the same backing as a standard surface. Whether to refuse it outright is follow-up card #36. The shared-surface native run behind this (trial 5306, cross-process and producer-exit modes, cost test, flip probe 4×60/60, DWM 0 exits) ran on the older main `8f71bb55` with the same KMD condition, not on the current main; it has not been rerun with the later #7 and #13 changes, because the host was down (card #35). No checklist row changes: the card names no row.

## DWM · the desktop present is measured as a full-screen blt, and the cause is found (card #14)

Merge commit `c10010e8` on main (notes and tool only, no driver change; not pushed). Every DWM present in the capture is a blt into a second 800x600 surface, and all 27 blits cover the full 800x600 while the load updated a 640x480 window. DWM asks for 2 mandatory and 6 optional primaries, and the UMD answers each optional primary with `DXGI_DDI_PRIMARY_DRIVER_FLAG_NO_SCANOUT` (`osvgpu_umd_stub.c:3033`), which is why DWM never flips. The rect sizes come from DxgKrnl events 166 and 167, because the miniport's present event was missing in two captures. An opt-in trial that made the optional primaries scan-out stopped DWM's blits and started flip programming, but its pixels were never checked, and it is not in the merged code. Limits: a measurement and a cause, not a fix; one short session; removing only the NO_SCANOUT flag was not tried. Evidence is on card #14 (patch and `card14-evidence.md`) and in `windrivers2/notes/g03-dwm-blt-present-20261129.md`. The fix is tracked on card #41. No checklist row changes: the card names no catalog row.

## D3D · dynamic vertex, index and constant buffers are renamed instead of waiting for the GPU (card #7)

Code commit `b86d26b0` (merged on main after `b965d35a`; tree `3f39f5f8`). UMD only, in the new `osvgpu_umd_rename.inc`. Discard and update of a buffer the CPU writes (VB/IB/CB/SRV) no longer waits for the GPU: a buffer no submission has read is overwritten in place, otherwise its copy is retired behind a CPU event and an idle spare or a new backing is used. No-overwrite makes no runtime call and does not flush. Partial updates up to 64 KiB copy the previous contents first; larger ones still go through `LockCb`. Each buffer is capped at 8 backings (4 MiB). Native, signed trials 5407 (main) and 5406 (patch): five busy-buffer probes (about 320 ms of queued GPU work) went from about 320 ms to 0.009–0.032 ms; no-overwrite median call fell from 578 µs to 13 µs; the 4,096-draw run was 3–6% faster; every pixel matched main, with no DWM fault and no host Xid. Offline: all 26 UMD builds and test modes exit as on `main`, and `make test` passes. Limits: the "no per-map GPU wait" goal is only partly met. At 4,096 discards per frame about 99% of calls still wait (median about 2.06 ms) because each draw is its own submission and the kernel driver retires one about every 2.3 ms; a 32-backing trial gave the same result, so the cap stays at 8. That throughput limit is follow-up card #34. The "about 0.1 s to create a backing" figure in the code comment was measured before card #13 and was not re-measured after it. Staging maps still use `LockCb`, and `D3D11_MAP_FLAG_DO_NOT_WAIT` behaviour is unmeasured (card #9). No checklist row changes: the card names no catalog row. Evidence is on card #7 (patch and `card7-evidence.txt`).

## KMD · host RPC replies are checked before any sleep, with a 1 ms spin window (card #13)

Code commit `20df17ef` (merged on main after `b70f0688`; staged tree `01165db6`). `osvgpu_wddm_rpc_exchange` slept 10 ms before its first check in both the ring-consumption and reply loops, so with the 15.6 ms timer each RPC cost about two ticks even when the host answered in microseconds. Allocation create and destroy send several RPCs under the escape mutex, so creating and destroying one allocation took about 170 ms. The new `rpc_poll.h` checks first, stalls in 2 µs steps for 1 ms, then sleeps 1 ms up to 50 ms and 10 ms after that, with the same 3.125 s deadline and one final check; timeouts and bad replies still poison the channel. The reply wait now also requires the request consumed and the receive-ring entry posted, not only a changed result word. Offline: `rpc-poll-test` passes, `make test` passes, and the `test_wddm*` fixtures match main. Native (base b0003, slot c01, signed trials 2026.11.29.5100 and 5101): `test_vulkan_allocation_churn` fell from 172.7 ms per cycle on released 2026.11.27.357 to 4.3 ms, and trial 5101 ran 70,000 cycles in 296.9 s; 9 cold boots had clean shutdowns, Code 0, D3D10 and D3D11 passing as the desktop user, no DWM exits, no bugcheck and no host Xid. Limits: the "before" figure is released 357, not a build of unchanged main; a silent-host timeout was tested only offline; the reply-ordering assumption (the host writes the message before the ring entry) was not checked against the host source; the remaining ~4 ms per cycle is mostly not RPC time and was not located; the 1 ms spin is measured on 5100 and 5101 only. No checklist row changes: the card names no catalog row. Evidence is on card #13 and in `windrivers2/notes/rpc-wait-pacing-20261129.md`.

## DWM · flip-model swap chains are composed without a per-frame CPU copy (card #4)

Code commit `d4017cb7` (merged on main after `8f71bb55`, which carries card #5's `b80b7733`). This is a probe change and a result note: `osvgpu-d3d11-present-srgb-test` gains `--no-capture`, which presents without the GDI screen capture that itself makes DWM read flip buffers back. Flip-sequential, flip-discard and DirectComposition flip swap chains, windowed with BGRA buffers, present 60/60 correct frames under DWM on signed trials 5304 and 5305, after card #5's shared-surface fix; before it, the same chains were grey at frame 1 because DWM could not open the flip buffers. The UMD traces show flip presents pass no destination (median 0.82 to 0.83 ms, against 2.58 ms for the blt control) and, with `--no-capture`, DWM samples both application buffers directly with no CPU copy of 192x192 surfaces in any process. Screen capture still costs a CPU readback. Offline: `make test` passes on the patched tree and on main. No driver change and no checklist row changes: the card names no catalog row. Limits: the traces cover windowed 192x192 BGRA only, with at most 128 records per process; fullscreen and direct flip, other formats, and the Edge and WebView2 applications were not tested and are tracked on card #33. Evidence is on card #4 and in `windrivers2/notes/g03-flip-model-20261129.md`.

## DWM · shared surfaces are backed by VidMm section pages (card #5)

Code commit `b80b7733` (merged on main after `6495ebcd`; tree `da7312a5`). Shared resources were backed by the creating process's own pages, so a second process could not open them (`OpenSharedResource` failed with `0x8876017c`). Single-level linear RGBA8 and BGRA8 shared 2D textures now pass a zero user address; the miniport binds VidMm's section pages at aperture map through the standard-surface path, and initial data is written through `LockCb`. The KMD and UMD changes ship together. Offline: `make test`, `test_umd_draw`, the allocation-format harness and `test_vgpu_rounds.py` pass, and two new shared fixtures check that no creator page is named. Native: signed trial 5304 passed cross-process exact pixels (six handoffs), producer-exit and rundown, with DWM at one process and no exits; median open cost was 1.2 to 1.9 ms for legacy, keyed-mutex and NT handles. Limits: other shared formats and layouts (RGB10A2, FP16, A8, mips) still use creator pages and still fail across processes; the WoW64 UMD was not built; CPU access speed on the uncached section mapping was not measured; the first use after staging cost about 100 ms in one order, and the cause is not established; `producer-exit-sequence` ran only locally, not on hardware. No checklist row changes: the card names no catalog row. Evidence is on card #5 and in `windrivers2/notes/g03-shared-surfaces-20261129.md`.

## KMD · allocation object IDs are reused after the host frees them (card #10)

Code commit `dde66f0a` (merged on main after `33e0b45d`). Allocation object IDs came from a counter that only increased, so `DxgkDdiCreateAllocation` failed with `STATUS_INSUFFICIENT_RESOURCES` after about 65,500 allocations per adapter start, even with no live objects. A per-adapter bitmap with a rotating cursor now reuses an ID only after the host has freed both the memory and the virtual-address object; a refused free or a poisoned channel keeps it held. Allocations carry a 64-bit serial that resolve pinning also matches, so a stale handle cannot pin a new allocation at a reused address, and the 65,503 limit applies to live allocations. Offline: `tests/test_wddm_resource_handles.py` (in `make test`) runs 200,000 allocate/free cycles, exhaustion, refusal and poisoned replies, and main fails at allocation 65,504 with no live host objects. Native: signed trial 2026.11.29.5401 (the patch unchanged, 400 steps) and trial 5404 (one scratch-only change that cut the ID space to 512, so about 2.9 passes of reuse, 1,500 steps) both passed the churn runner with no host Xid. Limits: the bug was found by reading the code and has not been seen on hardware; the native runs did not use the real limit, so a full run to 65,503 (about 3 hours per build, card #13) was not done; the 512-space line is in the trial build only and not in the merged code. No checklist row changes: the fix is internal to the KMD and no catalog row covers it. Evidence is recorded on card #10.

## D3D · D3D9 HAL and D3D12 device creation are not implemented (card #12)

Code commit `23af4901`. Found while fixing card #11: on signed trial 2026.11.29.5900 D3D10 and D3D11 devices are created, but D3D9 HAL and D3D12 still fail as they do on released 2026.11.27.357. A native trace on slot c01 shows neither is a regression, because neither device type is implemented. D3D9 `GetDeviceCaps(HAL)` returns 0x8876086a and `CreateDevice(HAL)` returns 0x8876086c; the UMD loads, but its D3DCAPS9 is empty and its device table has no draw or shader functions. D3D12CreateDevice(11_0) returns 0x887a0004; the runtime loads and unloads the osvgpu UMD during that call, the UMD reports zero device DDI versions, and the miniport reports WDDM 2.9 without GPU virtual addressing. Checklist descriptions for `Direct3D 9 / Native HAL creation` and `Direct3D 12 / Device creation` now state this; both rows keep their status (Blocked and Missing). Limits: one x64 probe run twice as the desktop user, with no native pass on record for either device type; 32-bit D3D9 is untested because no WoW64 UMD is registered; the trace did not establish which check each runtime rejects first. Evidence is in `windrivers2/notes/d3d9-d3d12-device-creation-20261129.md`.

## Desktop · baseline measurement on one round child (card #1)

Code commit `1f50838f` (measurement tool and result note, on base `d1f55d1c`). Measurement only: no driver change and no checklist row changes. Seven measured cold boots on slot c01 with base b0003 (driver 2026.11.27.357) and the signed trial 2026.11.29.5900 (card #11 fix) show that desktop load is not GPU-bound today. On 357, the usable desktop appeared at 31.7 to 34.4 s, with 42 to 93 DWM exits in about 3.5 min running on WARP and crash reporting and the restarting dwm as the top CPU users. With our adapter disabled, the desktop was usable at 23.0 s with no DWM exits, and window drag gave 45.7 DWM presents per second. With 5900 and both adapters, DWM kept one process with no exits and drag gave 36.9 presents per second. With OSVGPU as the only display the shell hung in 2 of 2 boots (filed as card #15). vGPU engine use stayed at 0 to 0.2 % mean. Limits: most configurations have only one or two samples, "usable" is an upper bound, and Start latency is time to foreground change, not first frame. Evidence is in `windrivers2/notes/desktop-baseline-20261129.md`.

## D3D · depth draws into linear targets use the batched copy by default (card #3)

Code commit `8cd77a7e`. Batched tiled-backing copies are now the UMD default for depth draws into linear targets; `OSVGPU_GPU_COLOR_COPY` 0 and 1 still select the old paths. Geometry draws and full allocation lists use separate copies instead of being rejected. On signed trial 5301 (slot c03, main plus the device-creation fix), median frame time for depth draws into swap-chain buffers fell from 149 to 51 ms at 800x600 with 8 pairs, from 297 to 52 ms at 1280x800 with 8 pairs, and from 37.5 to 16.5 ms with 1 pair (one run per cell); 38 of 38 runs passed with 0 wrong pixels, and 14 of 14 present-test modes passed with the new default. DWM's present measured 1.34 ms before and 1.06 ms after, but the traced session never reached the batched path, so that difference is noise. Not shown: a lower DWM present cost, and whether DWM copies the full screen per frame. DWM presents by a blt into a second 800x600 surface; that copy is open on card #14. No checklist row changes: the D3D runtime path is not a catalog row. Depends on the device-creation fix of card #11 (`8b3136fc`).

## D3D · D3D device creation on the signed trial driver (4x D24S8 gate, card #11)

Code commit `8b3136fc`. The UMD reported 4x `D24_UNORM_S8_UINT` multisample quality on every device since `efa49d3e`, with no 4x colour format, so D3D10 and D3D11 device creation failed with 0x887a0020 and DWM ran on WARP. The fix reports 4x D24S8 only on the 4x qualification device, as RGBA8 already was. On signed trial 5900 (slot c04, two cold boots) D3D10 and D3D11 device creation, readback and the D3D10 present test pass as the desktop user, and dwm.exe loads the trial UMD with no Dwminit exits (the 357 control had 48). D3D9 HAL (0x8876086c) and D3D12 (0x887a0004) device creation still fail and are not covered by this change. No checklist row changes: the D3D runtime path is not a catalog row. Unblocks cards #3 and #7. See evidence.html#d3d-device-creation-8b3136fc.

## Vulkan · goal 3.5 checklist consistency pass

Code commit `00972570`. Goal 3.5 final checklist consistency pass (docs and records only). The 33 Vulkan rows whose accepted-row evidence differed from the catalog were reconciled without status changes: 30 evidence lines take the catalog text (18 lacked a later offline appendix, 12 still claimed the ICD exposes zero physical devices), and the 3 Copy Commands 2 core rows take the fuller evidence text on both sides with the stale zero-device reason replaced by the Vulkan 1.0 version gate. Rows left uncredited in BUNDLE-graphics were rechecked against session 14037: subTexelPrecisionBits, mipmapPrecisionBits, sampledImageIntegerSampleCounts and the multiview feature rise to native pass on the trial driver, and VK_KHR_multiview, VK_KHR_maintenance2 and VK_KHR_create_renderpass2 keep their native pass and record the trial use; maxMultiviewViewCount, maxMultiviewInstanceIndex, multiviewGeometryShader and multiviewTessellationShader stay unassessed because no run exercised them. Post-merge review of BUNDLE-graphics and F02-32: the depth/stencil resolve runner's synchronization was corrected (MERGER-FIX-postmerge-graphics) and re-covered in signed session 14090; the D24S8 wording of vkCmdEndRenderingKHR, VK_KHR_depth_stencil_resolve and VK_KHR_dynamic_rendering now states the non-instanced limit, and maxStorageBufferRange names the full-cube-backing condition. Open items: review notes N4 (runner queries that trust the driver: linear blits without a BLIT or FILTER_LINEAR query, D24S8 input attachment and 4x SAMPLE_ZERO without format queries, soft CHECK before vkCreateImage in the linear-formats runner, and the SNORM FILTER_LINEAR assertion), N5 (a dead info check in optimal_target), N6 (GDI swapchain, the GDI one-layer fix and the 19 triangle scenes not rerun on the bundle tip), and F02-32 N1 (pinned compute route refuses storage descriptors above 16 MiB on a device reporting 128 MiB) and N3 (texel buffer views capped at 16 MiB). See evidence.html#goal3-5-consistency-pass.

## Vulkan · bundle graphics (30 layers) and F02-32

Code commit `cee31ae7`. Bundle graphics (tester T2; graphics-A and graphics-B combined), 30 commits e7444a72..9d1736f2, plus F02-32 (cee31ae7), in one publication. It adds D24S8 depth-stencil rendering, secondary command buffers in render passes, input attachments, public multiview, maintenance2, renderpass2, depth-stencil resolve and dynamic rendering, 3D and cube images, full-cube and large layered backing, same-image copy overlap, optimal-tiled sampling and colour targets in many formats, mip chains, linear-filter blits, layered framebuffers, 4096 framebuffer and viewport minimums, two corrected limits (F02-30a), and a 128 MiB maxStorageBufferRange on isolated compute (F02-32), all behind default-off switches. Signed session 14037 on the final tip passed all 51 runners; trial 14039 confirmed F02-32 and reran main's storage images. 68 rows rise to native pass on the trial driver and 36 already-assessed rows record the scope. Rows are credited only where a 14037 or 14039 runner covered them: D24S8 rows are non-instanced only, F02-35's tiled R8G8B8A8_UNORM target is not credited, and F02-30a has no native runner and no credit. Only F01-14c and G01-06b had independent reviews (both REJECT, minimal fixes folded in); the other handoffs had none. G01-09a2/09b2/11 are parked. See evidence.html#bundle-graphics-cee31ae7.

## Vulkan · C6 fixture builds again with the SPIR-V and compute switches

Code commit `76f27a18`. The switch-on C6 fixture (test_wddm_c6_callbacks) stopped building after the sampled-image merge 7546bafb, because tests/extract_c6_render.py copied osvgpu_wddm_render_spirv without the render scratch struct and worker it now uses (tmp/runs/COORD/goal3/BLOCKED-FX-c6-render-extract.md). The extractor now copies OSVGPU_WDDM_ALLOCATION_LIST_SIZE, the struct and the worker. Test tooling only; no row changes. See evidence.html#c6-compute-build-fix-76f27a18.

## Vulkan · bundle compute-A: storage images, image atomics, SPIR-V 1.1-1.3 compute, four-buffer storage bank

Code commit `f8d1c8c2`. Bundle compute-A (compute fixer), four commits with one publication: F05-04 (6dfde33e) adds storage images through the general command-47 path behind OSVGPU_INTERNAL_COMPUTE_STORAGE_IMAGE (bit 12), carrying F05-03's non-subgroup routing; F05-04b (0048c624) adds storage-image atomics; F05-05 (8e75e062) adds SPIR-V 1.1-1.3 general compute, the StorageBuffer extension and a general DispatchBase (bit 20), with the pre-1.1 core vkCmdDispatchBase fixture-only; F03-12b3 (f8d1c8c2) adds a four-buffer compute storage bank with its limit reporting. Signed trial 17531 passed the storage-image, atomics and storage-bank runners: the storage-buffer descriptor limits rise to native pass on the trial driver (the storage-image limits were also published as native pass and are corrected to unassessed: the run bound 2 storage images per set), and vkCmdDispatch and vkGetPhysicalDeviceFormatProperties record the scope. F05-05's DispatchBase rows stay offline only, as the review required. F05-03-main is superseded, and F03-12a and its dependants are parked. See evidence.html#bundle-compute-a-f8d1c8c2.

## Vulkan · bundle misc: device group, GDI swapchain (preview), point clipping (preview)

Code commit `e15f83ab`. Bundle misc (tester T3), three commits with one publication: F02-15b (5c718476) adds VK_KHR_device_group on the Vulkan 1.0 device with a singleton group; F03-08 (36d4d819) adds Win32 swapchain presentation through GDI behind the default-off ICD switch OSVGPU_INTERNAL_VULKAN_GDI_PRESENT; F03-09 (e15f83ab) adds POINT_LIST clipping behind the default-off switch OSVGPU_INTERNAL_POINT_LIST. Signed trial 16087 (production 1.0) passed the device-group runners: VK_KHR_device_group, vkCmdDispatchBaseKHR and vkCmdSetDeviceMaskKHR rise to native pass; vkGetDeviceGroupPeerMemoryFeaturesKHR moves to unassessed because it now resolves. Signed trial 16843, on a Vulkan 1.1 preview overlay that is not merged, passed the swapchain and points runners: those 15 rows keep their status and record the preview evidence. None of the three handoffs had an independent review; credit rests on T3's session. F05-07, F05-08 and F02-33 were dropped from the bundle (PARKED). See evidence.html#bundle-misc-e15f83ab.

## Vulkan · uniform texel buffer views on the signed trial driver

Code commit `a4ccb425`. On top of sampled images, the ICD, compiler and miniport read uniform texel buffers in the fragment stage: 38 formats report UNIFORM_TEXEL_BUFFER, vkCreateBufferView creates the views and maxTexelBufferElements is 65536. Independent review approved native passes on signed trial 12016; tester T3's signed trial 12029 on the rebased tree passed again with the F03 draw chain. vkCreateBufferView and vkDestroyBufferView rise from blocked and maxTexelBufferElements from unassessed to native pass, on the signed trial driver only. See evidence.html#vulkan-texel-buffer-views-native-a4ccb425.

## Vulkan · 4x RGBA8 colour MSAA resolve on the signed trial driver (c01)

Code commit `efc7dc7f`. Behind the default-off switch OSVGPU_INTERNAL_RGBA8_MSAA4, the miniport renders 4x RGBA8 colour attachments (third-word bit 5) and resolves them, and the ICD reports framebufferColorSampleCounts 0x5 and implements vkCmdResolveImage and vkCmdResolveImage2KHR for a 4x optimal source and a 1x linear destination. The review held the rows for three limit gates and a signed rerun; the graphics fixer added the gates and its signed trial 14041 passed the installed and direct modes. The two resolve rows rise from blocked and framebufferColorSampleCounts from unassessed to native pass, on the trial driver only. See evidence.html#vulkan-rgba8-msaa4-resolve-native-efc7dc7f.

## Vulkan · 4x D16 depth reporting and creation on the signed trial driver

Code commit `c40345f2`. Behind the default-off switch OSVGPU_INTERNAL_D16_MSAA4, the miniport accepts 4x D16 depth images (third-word bit 1) with a SAMPLE_ZERO resolve on readback, and the ICD reports framebufferDepthSampleCounts 0x5 and the 4x D16 optimal tuple. Independent review approved native passes on signed trial 17013 for the reporting and creation rows; the graphics fixer's signed trial 14041 on the main-based tree passed the D16 MSAA runner and all 19 draw-chain scenes. framebufferDepthSampleCounts rises from unassessed to native pass on the trial driver; three already-native rows record the 4x D16 scope. See evidence.html#vulkan-d16-msaa4-native-c40345f2.

## Vulkan · sampled images (SPIR-V sampling) re-qualified on signed 12027 and 12029

Code commit `7546bafb`. Behind the default-off switch OSVGPU_INTERNAL_SPIRV_SAMPLED, the ICD, compiler and miniport sample linear images in SPIR-V fragment shaders: separate, combined and immutable samplers, texture headers with row-pitch alignment, and the sampled draw packet. Independent review approved the 16 sampled-image rows of G02-03e as native, re-qualified on signed trial 12027 with the completed image-tuple gates; tester T3's signed trial 12029 on the rebased tree passed again together with the F03 draw chain. All 16 rows were already native pass and keep their status, label and link. See evidence.html#vulkan-sampled-images-native-7546bafb.

## Vulkan · tessellation state ignored on vertex/fragment pipelines (no row change)

Code commit `62757f2d`. Graphics pipeline creation now ignores pTessellationState when no tessellation stage is present, as the CTS helper supplies one. No stock fixture or native runner passes a non-null pTessellationState, so the runs show no regression only. No checklist row changes. See evidence.html#merge-f02-34-62757f2d.

## Vulkan · large linear image backing (signed 14031, no row change)

Code commit `e178bf8c`. Behind the default-off switch OSVGPU_INTERNAL_LARGE_IMAGE_BACKING, the miniport admits up to 64 MiB of buffer-style backing for linear transfer images (third-word bit 2, allocated to F02-26) and the ICD lets linear 2D transfer images use it; without the capability the 16 MiB image limit stays. Tester T2's signed trial 2026.11.28.14031 on c02 uploaded, read back and copied a 4096x4096 RGBA8 image through the installed ICD. No checklist row changes. See evidence.html#merge-f02-26-e178bf8c.

## Vulkan · isolated compute capability, features3 bit 3 (offline)

Code commit `3dd8d203`. Third-word feature bit 3 is reported only when process isolation is active and the 28-byte reply is used; the ICD adapter record reads it. Offline pass; no native row. See evidence.html#merge-f05-02c-3dd8d203.

## Vulkan · general compute launch, command 47, with Ada memory windows (signed 17524)

Code commit `103af9dd`. Two merges published together, as the coordinator asked (F05-02 alone faulted once): F05-02 (code commit 22325f0f) adds a private general compute profile to the compiler and a general compute launch through WDDM command 47; F05-02b (code commit 103af9dd) places its memory windows so they do not overlap. The compute fixer's signed trial 2026.11.28.17524 on c04 (F05-02, 02b and 02c together) passed the private command-47 runner and the loader regressions with 0 host Xid lines. These are driver-internal verdicts with no Vulkan checklist row. See evidence.html#merge-f05-02b-103af9dd.

## Vulkan · draw-indirect gating follow-up: no reload without a saved device

Code commit `8282c429`. Follow-up to the draw-indirect gating fix (a0816cf1): with_device, now called by the gating group before the main device exists, no longer tries to reload device functions for a null saved device. Signed trial 17524 (compute fixer) showed the failure natively. Test change only; no row changes. See evidence.html#vulkan-draw-indirect-gating-followup-8282c429.

## Vulkan · compute allocation ownership (offline)

Code commit `45328f09`. The miniport tags every allocation type (buffers, linear and optimal images) with its owning process for the per-process compute contexts. Offline pass; no native row. See evidence.html#merge-f05-01b-45328f09.

## Vulkan · draw-indirect gating accepts drawIndirectFirstInstance

Code commit `a0816cf1`. The draw-indirect runner's gating group expected device creation with drawIndirectFirstInstance to be refused, which stopped being true when firstInstance support merged (41ce3fd8), so native runs failed there (trials 17522 and 17523). When the feature is reported it is now enabled and an indirect draw with firstInstance 7 is checked; otherwise the refusal is still checked. Test change only; no row changes. See evidence.html#vulkan-draw-indirect-gating-fix-a0816cf1.

## Vulkan · per-process compute contexts (driver internals, peer rerun outstanding)

Code commit `c33d2022`. Behind the default-off switch OSVGPU_INTERNAL_PROCESS_COMPUTE, the miniport binds each OS-validated device to its kernel process and gives each bound process its own compute address space and channel. The handoff was rejected only for a missing live-allocation gate in the peer runner; the merger added that gate (the review's minimal change). The signed peer scenes have not been rerun with the gated runner, so the publication and teardown rows stay held. No Vulkan checklist row is involved. See evidence.html#merge-f05-01c-c33d2022.

## Vulkan · VK_EXT_pipeline_creation_feedback native (c01)

Code commit `b5fbfa52`. The ICD implements VK_EXT_pipeline_creation_feedback (src/um/vulkan/pipeline_feedback.inc) for graphics and compute pipelines: a VALID whole-pipeline duration measured around creation, and zero stage entries. Independent review approved a native pass on signed trial driver 2026.11.28.11039 on round child c01 (55 checks). The extension rises from unassessed to native pass; no per-stage feedback is claimed. See evidence.html#vulkan-pipeline-creation-feedback-native-b5fbfa52.

## Vulkan · VK_KHR_image_format_list native for non-mutable images (c01)

Code commit `dc68a664`. The ICD lists VK_KHR_image_format_list and accepts VkImageFormatListCreateInfo on images. Independent review approved a native pass for non-mutable images only on signed trial driver 2026.11.28.11037 on round child c01 (5,643 checks). The extension rises from unassessed to native pass with that scope. See evidence.html#vulkan-image-format-list-native-dc68a664.

## Vulkan · global priority EXT/KHR and priority query native (c01)

Code commit `55bc922a`. The ICD implements VK_EXT_global_priority, VK_KHR_global_priority and VK_EXT_global_priority_query (src/um/vulkan/global_priority.inc): LOW and MEDIUM queue priorities are granted, HIGH and REALTIME refused with VK_ERROR_NOT_PERMITTED_KHR, and the queue family reports exactly those two. Independent review approved native passes on signed trial driver 2026.11.28.11038 on round child c01. The three extensions rise from unassessed to native pass; no host-scheduling effect is claimed. See evidence.html#vulkan-global-priority-native-55bc922a.

## Vulkan · Vulkan 1.0 extension absence sweep (294 rows, c03)

Code commit `ea0fb772`. A catalog sweep runner (tests/test_vulkan_unsupported.cpp with a table generated from nvos/catalog.json and the frozen registry) checks every unassessed Vulkan extension row on the default device. Independent review approved native passes with the scope "Vulkan 1.0 extension absence only" for the absent extensions on signed trial 2026.11.28.17030 (c03). 294 rows rise from unassessed: the approved 297 less three that later merges implemented. See evidence.html#vulkan-extension-absence-sweep-ea0fb772.

## Vulkan · VK_KHR_shader_non_semantic_info native (c01)

Code commit `cdd2f13a`. The SPIR-V compiler accepts VK_KHR_shader_non_semantic_info modules: NonSemantic extended-instruction imports, their strings and instructions are ignored, so the generated code equals that of the same module without them, and the ICD lists the extension. Independent review approved a native pass on signed trial driver 2026.11.28.11032 on round child c01 (3,736 checks). VK_KHR_shader_non_semantic_info rises from unassessed to native pass; no draw, dispatch or readback is claimed. See evidence.html#vulkan-non-semantic-info-native-cdd2f13a.

## Vulkan · core dynamic line width and blend constants native (c02)

Code commit `e5e9661a`. The output-state runner gains a core Vulkan 1.0 dynamic-state mode with no dynamic-state extensions. Independent review approved native passes on signed trial driver 2026.11.28.16812 on round child c02: vkCmdSetLineWidth (width 1.0 only; wideLines is false) and vkCmdSetBlendConstants. vkCmdSetDepthBounds and the three stencil setters stay blocked with device-reported reasons (depthBounds false; no stencil-bearing format has tiling features). vkMergePipelineCaches is held: an empty-cache merge is only a smoke call. See evidence.html#vulkan-core-dynamic-state-native-e5e9661a.

## Vulkan · host event commands native (c02)

Code commit `32105a96`. The events runner gains an events-only installed mode that runs only the host and command event sections through the loader's installed driver, with counts that hold only those sections. Independent review approved native passes for the five host event commands on signed trial driver 2026.11.28.12025 on round child c02 (two runs, 10 commands, 0 failures). The five rows rise from blocked (no graphics or compute queue on the released driver) to native pass on the trial driver. See evidence.html#vulkan-host-events-native-32105a96.

## Vulkan · push descriptors re-qualified with limit gates (c02)

Code commit `ee9bf557`. The installed descriptor runner now holds every reported limit it uses: live allocations against maxMemoryAllocationCount, image mip and layer limits, maxFramebufferLayers, viewportBoundsRange and the compute module's LocalSize against the work-group limits. Independent review approved the re-qualification of the push-descriptor scenes on signed trial driver 2026.11.28.12026 on round child c02. Test change only; both push-descriptor rows keep their native scope. See evidence.html#vulkan-push-descriptors-requalified-ee9bf557.

## Vulkan · maximum allocation size boundary (c02)

Code commit `3a20edd8`. A new native runner, tests/test_vulkan_memory_allocation_boundary.c with its target in mk/tests, allocates exactly the reported 1 GiB maxMemoryAllocationSize on the host-visible coherent heap and a page-rounded pair that fills it. Independent review approved native passes on signed trial driver 2026.11.28.16815 on round child c02. vkAllocateMemory and maxMemoryAllocationSize keep their native pass and gain this boundary scope. See evidence.html#vulkan-allocation-boundary-native-3a20edd8.

## Vulkan · VK_KHR_maintenance3 1,024-entry set, host side (c02)

Code commit `00a9290f`. A new native runner, tests/test_vulkan_maintenance3_execution.c with its target in mk/tests, takes one 1,024-entry descriptor set through VK_KHR_maintenance3 layout support, layout and pool creation, allocation and both update calls. Independent review approved this host-side native evidence from signed trial driver 2026.11.28.16816 on round child c02. Executing the 1,024 entries in shaders stays blocked: the device reports set-wide descriptor limits summing to at most three. No row changes status. See evidence.html#vulkan-maintenance3-execution-native-00a9290f.

## Vulkan · vkCmdWriteTimestamp2KHR routed to the timestamp queries

Code commit `3fade726`. vkCmdWriteTimestamp2KHR now records through vkCmdWriteTimestamp, with its single synchronization2 stage mapped as vkCmdWriteBufferMarker2AMD does, as the G04-06d handoff asked once G03-04c's timestamps landed. Default builds report zero timestamp bits and still refuse the call. No row changes: vkCmdWriteTimestamp2KHR stays unassessed until a native run. See evidence.html#vulkan-write-timestamp2-routing-3fade726.

## Vulkan · calibrated timestamps EXT and KHR native on the signed trial driver (c03)

Code commit `6a5cc1c7`. On top of GPU timestamps, the ICD implements VK_EXT_calibrated_timestamps and VK_KHR_calibrated_timestamps: the calibrateable time domains and calibrated device and host timestamps. Independent review approved native passes on signed trial driver 2026.11.28.13048 on round child c03 (2,952 checks over both aliases). The two extensions rise from unassessed and the four commands from native pass for unsupported dispatch to native pass on the signed trial driver only. Separately, a post-merge review correction moves vkCmdWriteTimestamp2KHR to unassessed: since VK_KHR_synchronization2 merged, the command resolves, so its absence-based native pass no longer applies. See evidence.html#vulkan-calibrated-timestamps-native-6a5cc1c7.

## Vulkan · vkCmdWriteTimestamp native on the signed trial driver (c03)

Code commit `deb5fe27`. Behind the default-off switch OSVGPU_INTERNAL_VULKAN_TIMESTAMP (its own += line), the miniport writes GPU timestamps through WDDM command 46 and third-word feature bit 0, and the ICD reports timestampValidBits 64 and implements vkCmdWriteTimestamp with timestamp query pools. Independent review approved a native pass on signed trial driver 2026.11.28.13048 on round child c03 (392 checks). vkCmdWriteTimestamp rises from blocked to native pass on the signed trial driver only; the released driver still reports zero timestamp bits. See evidence.html#vulkan-gpu-timestamps-native-deb5fe27.

## Vulkan · VK_KHR_synchronization2 native (c04)

Code commit `dfb639e1`. The ICD implements VK_KHR_synchronization2 on graphics-capable devices: the synchronization2 feature, vkCmdPipelineBarrier2KHR, the event2 commands, vkQueueSubmit2KHR with binary and timeline semaphores, and vkCmdWriteBufferMarker2AMD. Independent review approved native passes on combined signed trial driver 2026.11.28.14029 on round child c04 (8 groups, 142 checks). Most barrier mistakes cannot change a result on this serialized queue; the natively visible effects are layout transitions, event states, data flow and pending behaviour. vkCmdWriteTimestamp2KHR resolves but is not claimed. See evidence.html#vulkan-synchronization2-native-dfb639e1.

## Vulkan · VK_EXT_debug_marker native (c04)

Code commit `18cfe187`. The ICD implements VK_EXT_debug_marker, offered when the instance enables VK_EXT_debug_report: object names and tags copied from the device allocator and released when the object is destroyed, and begin, end and insert markers recorded from the command-pool allocator. Independent review approved native passes on combined signed trial driver 2026.11.28.14029 on round child c04. The five commands change from native pass for unsupported dispatch to native pass, and the extension rises from unassessed. See evidence.html#vulkan-debug-marker-native-18cfe187.

## Vulkan · VK_EXT_validation_cache native (c04)

Code commit `7c4a036b`. The ICD implements VK_EXT_validation_cache on every adapter: create, destroy, merge and get-data over a versioned header and sorted module digests, and shader modules and pipeline stages that name a cache record the accepted module. Independent review approved native passes on combined signed trial driver 2026.11.28.14029 on round child c04. The four commands rise from native pass for unsupported dispatch to native pass, and the extension from unassessed. See evidence.html#vulkan-validation-cache-native-7c4a036b.

## Vulkan · subgroup BASIC compute preview (c02)

Code commit `a874bf94`. Behind the new default-off switch OSVGPU_INTERNAL_SUBGROUP_BASIC (its own += line), the compiler, KMD and ICD admit two subgroup BASIC compute programs (exchange, and election with atomics) with subgroup size 32 on the compute stage. Independent review approved native preview passes on signed preview driver 2026.11.28.16811 on round child c02, which used an API 1.1 overlay; the stock ICD stays at API 1.0, so the rows keep their status and record the preview. General BASIC admission stays blocked. See evidence.html#vulkan-subgroup-basic-preview-a874bf94.

## Vulkan · shader draw parameters on the draw commands native (c03)

Code commit `ee196e0f`. Vertex shaders can read BaseVertex, BaseInstance and DrawIndex (VK_KHR_shader_draw_parameters on Vulkan 1.0) on direct, indexed, indirect and multi-draw commands on the graphics packet path; the compiler, KMD packet and ICD carry the values per draw. Independent review approved native passes on signed trial driver 2026.11.28.13049 on round child c03, all 768 pixels checked per scene. The six draw rows keep their native pass and gain this scope, original packet path only; no Vulkan 1.1 core shaderDrawParameters qualification is claimed. See evidence.html#vulkan-draw-parameters-native-ee196e0f.

## Vulkan · instanced D16 depth draws native (c03)

Code commit `c6c031d6`. Instanced draws with firstInstance and instance-rate fetch now also work into a D16 depth attachment, with depth write enabled or read-only, on direct, indexed and indirect draws. The draw runner's D16 format-feature check now accepts TRANSFER_SRC, which the driver reports whenever D16 readback is offered; main's stricter check would have rejected the 0xc200 those profiles report. Independent review approved native passes on signed trial driver 2026.11.28.13049 on round child c03. The four draw rows keep their native pass and gain this scope, original packet path only. See evidence.html#vulkan-depth-first-instance-native-c6c031d6.

## Vulkan · firstInstance and instance-rate fetch on the draw commands native (c03)

Code commit `41ce3fd8`. The draw commands honour firstInstance and instance-rate vertex fetch on the graphics and depth packet path: direct, indexed and indirect draws place InstanceIndex from firstInstance (up to 134217728) and fetch per-instance attributes from it, including the indirect firstInstance field. The internal input-attachment path refuses these combinations explicitly. Independent review approved native passes on signed trial driver 2026.11.28.13049 on round child c03. The four draw rows keep their native pass and gain this scope. See evidence.html#vulkan-first-instance-native-41ce3fd8.

## Vulkan · queue worker; vkQueueWaitIdle, vkDeviceWaitIdle and vkCmdWaitEvents native (c04)

Code commit `7d417f4e`. Submissions that record only compute work (binds, dispatches, barriers and event commands) now run on a queue worker thread: vkQueueSubmit returns before they complete, and a later failure is reported as VK_ERROR_DEVICE_LOST by the waits and status queries. All other submissions still complete inside vkQueueSubmit. Independent review approved native passes for vkQueueWaitIdle, vkDeviceWaitIdle and vkCmdWaitEvents on combined signed trial driver 2026.11.28.14029 on round child c04, with every runner command checked against the reported limits. The idle-completion profile keeps its native pass for transfer work and notes the worker. See evidence.html#vulkan-queue-worker-wait-idle-native-7d417f4e.

## Vulkan · VK_EXT_pci_bus_info native (c04)

Code commit `8bff9e89`. The ICD advertises VK_EXT_pci_bus_info on a Vulkan 1.0 instance that enables VK_KHR_get_physical_device_properties2, for an adapter whose PCI address it has verified: it opens the adapter by LUID, reads the D3DKMT address and the device location, and checks bus, device and function before advertising. Independent review approved native passes on combined signed trial driver 2026.11.28.16060 on round child c04: the extension is listed and enabled, and VkPhysicalDevicePCIBusInfoPropertiesEXT replaced all four sentinels with the location an independent DXGI/D3DKMT lookup reported. A nonzero PCI segment is not exercised. See evidence.html#vulkan-pci-bus-info-native-8bff9e89.

## Vulkan · memory budget and dedicated allocation native (c01)

Code commit `363f1c60`. The ICD advertises VK_EXT_memory_budget, reporting a per-process heap usage that tracks every allocation, rollback, free and device destruction, and VK_KHR_dedicated_allocation on the default Vulkan 1.0 device. Independent review approved native passes on signed trial driver 2026.11.28.11033 on round child c01: budget and usage deltas per allocation and free, and dedicated buffers and a linear R8 image with checked readback. Both extension rows rise from unassessed to native pass. See evidence.html#vulkan-memory-budget-dedicated-native-363f1c60.

## Vulkan · vkCmdCopyQueryPoolResults re-qualified with resource gates (c03)

Code commit `0d4e22ff`. Test-only re-qualification of vkCmdCopyQueryPoolResults. The query-copy runner now picks host-visible coherent memory types allowed by each resource, gates live allocations on maxMemoryAllocationCount, checks type, alignment and capacity at every bind, and queries the exact image tuple; all invalid-usage sections are confined to the offline fixture. Signed trial 2026.11.28.13047 on round child c03 passed 11,817 copy and 1,068 get checks. The row stays native pass with the narrower reviewed scope: available occlusion results copied into a guarded destination with complete-page comparison. See evidence.html#vulkan-query-copy-resource-gates-native-0d4e22ff.

## Vulkan · push and introspection evidence re-qualified (c04)

Code commit `4079ae97`. Test-only re-qualification of twelve rows that were already native pass. The push and introspection runners now gate every object they create on the reported limits and assert three live allocations for the mixed and depth scenes; signed trial 2026.11.28.14028 on round child c04 passed with 11 introspection groups and 121,523 checks, and the two-allocation and short-viewport mutants stop at the new gates. The refusal claims for push-incomplete and secondary-stale-push, which relied on invalid usage, are removed from vkCmdPushConstants and vkCmdExecuteCommands. All twelve rows stay native pass with the reviewed scope recorded. See evidence.html#vulkan-push-requalification-native-4079ae97.

## Vulkan · Build/protocol: third capability word (features3) in the adapter record

Code commit `1aef3115`. Protocol only; no checklist row changes. The private WDDM adapter-capability record gains a third capability word, features3, in a 28-byte form; the miniport still answers the 24-byte form for older clients. Every record reader in the ICD and UMDs checks the reply size and clears features3 on a 24-byte reply, and the probe bounds its copy by the requested size. Signed trial 2026.11.28.13040 on round child c03 checked 24- and 28-byte clients against the new miniport and the released 357 driver, and refused other sizes. The second capability word is full; later capabilities use features3. See evidence.html#wddm-features3-record-1aef3115.

## Vulkan · sticky device loss on the transfer path native (c02)

Code commit `b4b9d2d3`. A trial-only ICD switch can fail one chosen packet's render, signal or completion wait after the real GPU work has completed. Independent review approved a native pass for the queue/device idle completion profile on signed trial driver 2026.11.28.16808 on round child c02: for each of render, signal and wait, packet 1 completed, packet 2 hit the injected failure, both idle calls returned sticky VK_ERROR_DEVICE_LOST, a later valid submit was refused without any backend call, and a recreated device completed packet 3 with a checked copy. The row rises from offline to native pass. See evidence.html#vulkan-idle-fault-native-b4b9d2d3.

## Vulkan · Build: one Makefile fragment per native test target

Code commit `23f7fa84`. Build infrastructure only; no checklist row changes. The Makefile now optionally includes the sorted fragments windrivers2/mk/tests/*.mk, so each native test target can live in its own fragment instead of being inserted at shared positions in the Makefile; mk/tests/README.md keeps shared switches in the parent Makefile and tells target-discovery scripts to scan the fragments. With no fragments present, make's rule and variable database and a forced dry run of all 300 targets are identical to before. See evidence.html#build-mk-tests-include-23f7fa84.

## Vulkan · maxUniformBufferRange native (c04)

Code commit `bab1ec47`. Uniform buffers now reach the shader through a staged copy that honours the full reported range. Independent review approved a native pass for VkPhysicalDeviceLimits.maxUniformBufferRange on signed trial driver 2026.11.28.14022 on round child c04: the first and last values of a 65,536-byte range at offset 256 of a 131,072-byte buffer were read by the shader. The row rises from unassessed to native pass. See evidence.html#vulkan-uniform-buffer-range-native-bab1ec47.

## Vulkan · maxPushConstantsSize 128 native (c04)

Code commit `264eb41f`. The ICD reports maxPushConstantsSize as 128 bytes, the Vulkan 1.0 minimum, which vkCmdPushConstants and each graphics stage's push state hold in the uniform packet. Independent review approved a native pass on signed trial driver 2026.11.28.14024 on round child c04: a 128-byte range read by both the vertex and fragment stages, written as 32 four-byte pushes last word first and changed again in the last word, rendered the expected pixels. The row rises from unassessed to native pass. See evidence.html#vulkan-push-constants-limit-native-264eb41f.

## Vulkan · draw and uniform-offset limits native (c04)

Code commit `f7629da2`. Independent review approved native passes for three graphics limits, each exercised at its reported value, on signed trial driver 2026.11.28.14021 on round child c04: one vkCmdDrawIndirect of 65,535 records, an indexed draw reaching index 16,777,215 with a vertex offset of -16,777,210, and uniform descriptors at offsets 256, 512 and 3,840. The change adds only the runner tests/test_vulkan_limit_values_native.cpp, its shader and Makefile target. maxUniformBufferRange is held: the backing-buffer restriction prevents promotion on this tree. See evidence.html#vulkan-limit-values-native-f7629da2.

## Vulkan · private single input attachment (c01, evidence only)

Code commit `211de218`. Evidence only; no checklist row changes. Behind the internal switch OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS, a two-subpass RGBA8 render pass reads the first subpass's output in the second through one fragment input attachment at index zero. Independent review approved the private execution on signed trials 2026.11.28.15521 and 15517 on round child c01: both attachments matched all 4,096 texels after an ordered input read and synchronized transfer readback. The internal profile reports one input descriptor per stage and per layout, below the Vulkan minimum of four, so the public input-attachment row is not promoted. See evidence.html#vulkan-input-attachment-private-211de218.

## Vulkan · VK_EXT_depth_clip_control native (c04)

Code commit `edbd0426`. The ICD advertises VK_EXT_depth_clip_control with the depthClipControl feature (second-word capability bit 29, SPIRV_DEPTH_CLIP_CONTROL, per the Goal 3.5 allocation) and honours the negative-one-to-one viewport depth convention. Independent review approved native passes on signed trial driver 2026.11.28.16059 on round child c04: a right-hand triangle at Z=-0.5 disappeared under the zero-to-one convention and appeared under negative-one-to-one, and at Z=-1.5 it was clipped under negative-one-to-one. The extension and its feature rise to native pass. See evidence.html#vulkan-depth-clip-control-native-edbd0426.

## Vulkan · VK_EXT_depth_clip_enable native (c04)

Code commit `7da8e361`. The ICD advertises VK_EXT_depth_clip_enable with the depthClipEnable feature (second-word capability bit 28, SPIRV_DEPTH_CLIP_ENABLE, per the Goal 3.5 allocation) and honours the static depth-clip state on the draw path. Independent review approved native passes on signed trial driver 2026.11.28.16059 on round child c04: drawing the same negative-Z geometry with two static clip states changed the right-hand triangle coverage while the left control was preserved. The extension and its feature rise to native pass. See evidence.html#vulkan-depth-clip-enable-native-7da8e361.

## Vulkan · VK_EXT_primitive_topology_list_restart native (c04)

Code commit `fddf42a4`. The ICD advertises VK_EXT_primitive_topology_list_restart with primitiveTopologyListRestart true (second-word capability bit 27, SPIRV_LIST_RESTART, per the Goal 3.5 allocation) and primitiveTopologyPatchListRestart false. Independent review approved native passes on signed trial driver 2026.11.28.16059 on round child c04: a six-index list draw with restart enabled matched the whole restart-control image and differed from the no-restart control. The extension and primitiveTopologyListRestart rise to native pass; the patch-list feature is recorded as a native query of an unsupported capability. See evidence.html#vulkan-list-restart-native-fddf42a4.

## Vulkan · VK_KHR_index_type_uint8 native (c04)

Code commit `5e5527e6`. The ICD also advertises VK_KHR_index_type_uint8, aliasing the byte index type of VK_EXT_index_type_uint8. Independent review approved a native pass on signed trial driver 2026.11.28.16059 on round child c04: an independently created KHR-only device reported and enabled indexTypeUint8, drew with the aliased byte index type at an odd offset and passed the pixel comparisons. VK_KHR_index_type_uint8 rises to native pass; the feature row gains the KHR-only result. See evidence.html#vulkan-khr-index-type-uint8-native-5e5527e6.

## Vulkan · VK_EXT_index_type_uint8 native (c04)

Code commit `3f7fb0e8`. The ICD advertises VK_EXT_index_type_uint8 and draws with VK_INDEX_TYPE_UINT8 through the miniport (second-word capability bit 26, SPIRV_UINT8_INDEX, per the Goal 3.5 allocation). Independent review approved native passes on signed trial driver 2026.11.28.16059 on round child c04: an EXT-only device bound a byte index stream at offset 129 and drew with firstIndex 1, six pixel checks confirming the expected triangle. VK_EXT_index_type_uint8 and its indexTypeUint8 feature rise to native pass. See evidence.html#vulkan-ext-index-type-uint8-native-3f7fb0e8.

## Vulkan · encoder and queue-opener profiles native (c02)

Code commit `6efc136f`. Independent review approved native passes for three internal profile rows on signed trial driver 2026.11.28.12006 on round child c02: the bounded Y8 byte-copy encoder (single-rectangle copies), the private Ada QMD completion encoder (single-workgroup launches only) and the guarded WDDM transfer queue opener (success path only). The change adds only the native runner tests/test_vulkan_transfer_native.cpp and its Makefile target; no driver change. The three rows rise from offline to native pass; the private SPIR-V draw-and-copy row stays offline. See evidence.html#vulkan-encoder-profiles-native-6efc136f.

## Vulkan · 28 advertised extensions native (c01)

Code commit `b447164f`. Independent review approved native passes, each with a bounded scope, for 28 extensions the driver already advertises, on signed trial driver 2026.11.28.11011 on round child c01. Thirteen runner groups (core basics, host objects, events and queries, memory, images, host image copy, fragment restrictions, output state, raster, indirect draws, introspection, query markers, transfer) ran through the installed ICD. The change itself only updates two runner expectations for the graphics-capable trial driver. The 28 rows rise from unassessed to native pass with the review's scope in each. See evidence.html#vulkan-advertised-extensions-native-b447164f.

## Vulkan · point-clipping property on the 1.1 preview (c04)

Code commit `66a67215`. The ICD reports VkPhysicalDevicePointClippingProperties.pointClippingBehavior. Independent review approved the property query only on signed preview 2026.11.28.16024 on round child c04 (trial-only 1.1 overlay): a field seeded with USER_CLIP_PLANES_ONLY came back ALL_CLIP_PLANES. No draw, point topology, clipping behaviour or public extension exposure is qualified. The row keeps its status; the preview result is added. See evidence.html#vulkan-point-clipping-preview-66a67215.

## Vulkan · timeline semaphores native (c04)

Code commit `6a746c39`. Independent review approved native passes for VK_KHR_timeline_semaphore on the default Vulkan 1.0 device with signed trials 2026.11.28.16052 and 2026.11.28.16058 on round child c04: the extension and its feature and property (true, UINT64_MAX), vkGetSemaphoreCounterValueKHR (2, then GPU-signalled 8), vkSignalSemaphoreKHR releasing queued fill, image and event work, vkWaitSemaphoresKHR (zero timeout, any, all) and VkTimelineSemaphoreSubmitInfoKHR with pending and mixed binary/timeline work. Later submissions see pending event mutations in FIFO order. Six checklist rows rise to native pass. See evidence.html#vulkan-timeline-semaphore-native-6a746c39.

## Vulkan · 51 optimal-tiled colour formats native (c03)

Code commit `e7e30f56`. Behind the default-off internal switch OSVGPU_INTERNAL_VULKAN_OPTIMAL_FORMATS (second-word capability bit 24; copies and blits still use WDDM command 41, and bits 21 and 23 keep their copy and blit meanings), the optimal-tiled transfer and nearest-blit profile extends to 51 colour formats. The runner now asserts, before creating each image pair, that both format-query APIs report a covering extent, one mip, one layer and single-sample support. Independent review approved the bounded profile on signed trial 2026.11.28.17008 on round child c03: 1,720 checks across format queries, image creation and binding, padded uploads, full and offset copies, guarded readbacks and same-format mirrored 2× nearest blits for every format. The ten rows were already native pass and keep their status; the 51-format evidence is added. Clears, conversions and filtering keep their verdicts. See evidence.html#vulkan-optimal-colour-formats-native-e7e30f56.

## Vulkan · optimal-tiled R8 and RGBA8 nearest blits native (c03)

Code commit `a8470611`. Behind the default-off internal switch OSVGPU_INTERNAL_VULKAN_OPTIMAL_BLIT, optimal-tiled R8_UNORM and R8G8B8A8_UNORM images also support same-format nearest blits (second-word capability bit 23; the destination rows go through WDDM command 41). The ICD resamples on the CPU and submits GPU row writes. Independent review approved the bounded profile on signed trial 2026.11.28.17005 on round child c03: x-mirrored 2× nearest blits with 288 blitted texels per format, both complete images and all guard bytes checked. vkGetPhysicalDeviceFormatProperties and vkCmdBlitImage were already native pass and keep their status; the evidence is added. No hardware texture filtering, linear filtering, sampled images or format conversion claim. See evidence.html#vulkan-optimal-colour-blit-native-a8470611.

## Vulkan · host query reset native (c04)

Code commit `2f6a5516`. The ICD implements VK_EXT_host_query_reset: the extension is listed with its properties2 dependency, the hostQueryReset feature is reported and can be enabled, and vkResetQueryPoolEXT resets exact query ranges from the host. Independent review approved native passes on signed trial driver 2026.11.28.14010 on round child c04 (1,768 checks; no-op, one-short and missing-dependency mutants fail). Three rows rise to native pass; timestamp availability and draw-produced occlusion counts keep their prior classification. See evidence.html#vulkan-host-query-reset-native-2f6a5516.

## Vulkan · loader direct loading and portability enumeration native (c03)

Code commit `ef1528a6`. Independent review approved native passes for two loader-implemented extensions on signed trial driver 2026.11.28.13017 on round child c03, run unelevated through the installed Khronos loader: VK_LUNARG_direct_driver_loading (exclusive and inclusive direct loading, plus a missing-manifest control) and VK_KHR_portability_enumeration (loader filtering on a controlled manifest marker). 502 checks passed, including 11 guarded GPU copies. No driver change and no portability-subset claim. Both rows rise from unassessed to native pass. See evidence.html#vulkan-loader-runtime-native-ef1528a6.

## Vulkan · optimal-tiled R8 and RGBA8 colour copies native (c03)

Code commit `2e41b5e1`. Behind the default-off internal switch OSVGPU_INTERNAL_VULKAN_OPTIMAL_COLOR, the driver supports optimal-tiled 2D R8_UNORM and R8G8B8A8_UNORM transfer images: the miniport copies between linear buffers and the GPU block-linear layout (WDDM command 41, second-word capability bit 21). Independent review approved the bounded profile on signed trial 2026.11.28.17003 on round child c03: format and image-format queries, creation, memory requirements and binding at nonzero offsets, padded uploads, full and sub-rectangle image copies and strided readbacks, with 1,518 texels per format and every guard byte checked. The nine rows were already native pass for ordinary use and keep their status; the optimal-colour evidence is added. Clears, blits, sampling and other formats keep their scope. See evidence.html#vulkan-optimal-colour-copy-native-2e41b5e1.

## Vulkan · singleton device-group render area on the 1.1 preview (c04)

Code commit `9fb4f5c6`. The SPIR-V graphics recorder honours the single per-device render area of a singleton VkDeviceGroupRenderPassBeginInfo with the legacy vkCmdBeginRenderPass. Independent review approved this on signed preview 2026.11.28.16029 on round child c04 (trial-only 1.1 overlay): with a top-level area over all 512 pixels, the per-device area selected 63 blue pixels and left 449 red, every pixel and the trailing guard checked. The reviewed item is a structure without a catalog row, so no row changes. See evidence.html#vulkan-singleton-render-area-preview-9fb4f5c6.

## Vulkan · variable pointers and draw parameters reported false on the 1.1 preview (c04)

Code commit `75fedca9`. variablePointersStorageBuffer, variablePointers and shaderDrawParameters are now reported explicitly as VK_FALSE and refused at device creation. Independent review approved this on signed preview 2026.11.28.16022 on round child c04 (trial-only 1.1 overlay): three TRUE sentinels were overwritten, each request was refused (variablePointers also with its prerequisite requested), an all-false request succeeded and both extension names were absent. No shader execution is qualified. The rows keep their status; the preview result is added. See evidence.html#vulkan-variable-draw-features-preview-75fedca9.

## Vulkan · optional core 1.1 features reported false on the 1.1 preview (c04)

Code commit `b606a5df`. Optional core 1.1 features the driver does not support are now reported explicitly as VK_FALSE, and a device request for any of them is refused. Independent review approved this on signed preview 2026.11.28.16003 on round child c04 (trial-only 1.1 overlay): each of storageBuffer16BitAccess, uniformAndStorageBuffer16BitAccess, storagePushConstant16, storageInputOutput16, protectedMemory and samplerYcbcrConversion read back FALSE and an individual request failed; protectedNoFault read back FALSE; an all-false request succeeded. No positive 16-bit, protected-memory or Y′CbCr claim. The rows keep their status; the preview result is added. See evidence.html#vulkan-optional-features-preview-b606a5df.

## Vulkan · singleton device-group inputs on the 1.1 preview (c04)

Code commit `22a6ac81`. The ICD accepts the singleton device-group input structures on the 1.1 path. Independent review approved their results on signed preview 2026.11.28.16034 on round child c04 (trial-only 1.1 overlay): device creation with VkDeviceGroupDeviceCreateInfo, mask 1 allocations, index-0 buffer and image binds, recording with initial mask 1, and VkDeviceGroupSubmitInfo where mask 0 left all 4,096 poisoned bytes intact but still signalled the fence and semaphore, and mask 1 then waited and produced the fill; VkProtectedSubmitInfo for an unprotected submission. Peer memory stays dispatch-only. The reviewed items are structures without catalog rows, so no row changes. See evidence.html#vulkan-device-group-inputs-preview-22a6ac81.

## Vulkan · dedicated allocation on the 1.1 preview (c04)

Code commit `b789915e`. Dedicated allocations record the target resource and are checked at bind. Independent review approved the results on signed preview 2026.11.28.16026 on round child c04 (trial-only 1.1 overlay): VkMemoryDedicatedRequirements reported FALSE for both fields on a storage buffer and a linear R8 image (overwriting TRUE sentinels), and VkMemoryDedicatedAllocateInfo allocations for that buffer and image allocated and bound at offset zero. Successful allocation and binding only; ownership enforcement on invalid input is not a native claim. The reviewed items are structures without catalog rows, so no row changes. See evidence.html#vulkan-dedicated-allocation-preview-b789915e.

## Vulkan · core 1.1 device commands on the 1.1 preview (c04)

Code commit `31565305`. Core Vulkan 1.1 device-command names (memory binding and requirements, queue, trim, descriptor templates and layout support, sampler Y′CbCr lookup) resolve at the 1.1 API gate; the default driver still reports 1.0. Independent review approved the results on signed preview 2026.11.28.16028 on round child c04 (trial-only 1.1 overlay), including dedicated-requirement chains, a singleton image bind with zero group counts and a guarded submission after trimming a used pool. The thirteen rows keep their status; the preview evidence is added to their descriptions, with call-coverage-only or lookup-only scope where the review says so. See evidence.html#vulkan-core11-device-commands-preview-31565305.

## Vulkan · relaxed StorageBuffer layout specimen on the 1.1 preview (c04)

Code commit `a981adde`. The ICD's SPIR-V validator accepts relaxed block layout in SPIR-V 1.3 modules for vectors that stay within one 16-byte interval and keeps the legacy rules for SPIR-V 1.0. Independent review approved one bounded specimen on signed preview 2026.11.28.16035 on round child c04 (trial-only 1.1 overlay): a SPIR-V 1.3 StorageBuffer with a vec2 at offset 4, written through a scalar access chain and read back byte for byte. The VK_KHR_storage_buffer_storage_class and VK_KHR_relaxed_block_layout rows keep their status, with the specimen recorded; no general relaxed-layout claim. See evidence.html#vulkan-relaxed-storage-preview-a981adde.

## Vulkan · dispatch base on the tiled compute profile, 1.1 preview (c04)

Code commit `6e7242d7`. The ICD and miniport gain the bounded grid, static-store and tiled compute profile with nonzero dispatch origins (WDDM command 37, capability bits 5, 7 and 15 per the Goal 3.5 allocation); D16 readback keeps command 36 and its own bit. vkCmdDispatchBase resolves only on a Vulkan 1.1 device; the default driver reports 1.0. Independent review approved its result on signed preview 2026.11.28.16033 on round child c04 (trial-only 1.1 overlay): nonzero three-axis origins, a zero-origin control and a zero-count control. A D16 depth clear and readback on the same loaded driver is recorded as a coexistence control only. The vkCmdDispatchBase row keeps its status; the preview evidence is added to its description. See evidence.html#vulkan-dispatch-base-preview-6e7242d7.

## Vulkan · transfer-queue profiles native (c01)

Code commit `67360068`. Independent review approved native passes for twelve transfer-queue profile rows, each with a bounded scope, on signed trial driver 2026.11.28.11009 on round child c01. The core-basics runner now orders dependent copies with a transfer barrier before every copying command buffer, fixing the A→B→C chain the earlier review rejected, and adds the empty-work-free-array and icd-negotiation groups. Valid-use behaviour ran natively in the core-basics, memory, transfer-commands and images runners; fault injection, invalid-usage rejection and internal callback bytes stay offline evidence. See evidence.html#vulkan-transfer-profiles-native-67360068.

## Vulkan · core 1.1 physical-device queries on the 1.1 preview (c04)

Code commit `249d2042`. Core Vulkan 1.1 physical-device query names now map to the existing KHR handlers, gated on a device and instance API of at least 1.1. The default driver still reports Vulkan 1.0 (device, instance version and manifest), so nothing new is exposed by default. Independent review approved the eleven query results observed on signed preview 2026.11.28.16014 on round child c04, built with a trial-only overlay that reports 1.1. The rows keep their current status (blocked or unassessed for the default 1.0 device); the preview evidence is added to their descriptions. See evidence.html#vulkan-core11-queries-preview-249d2042.

## Vulkan · physical-device identity native (c04)

Code commit `f2e7c915`. Independent review approved native passes for VkPhysicalDeviceIDProperties deviceUUID, driverUUID, deviceNodeMask and deviceLUIDValid on signed preview 2026.11.28.16001 on round child c04. The ICD now derives a stable adapter UUID from the WDDM adapter GUID (canonical GUID parsing, failed queries and balanced callback closes are checked offline). Two processes with two instances each reported the same nonzero device and driver UUIDs, node mask 1 and a valid LUID. deviceLUID has a stability comparison only and stays unassessed; vkGetDeviceGroupPeerMemoryFeatures keeps its status. Limits: KHR query on the preview; no core 1.1 spelling; one guest boot. See evidence.html#vulkan-adapter-identity-native-f2e7c915.

## Vulkan · singleton device-group entry points (execution evidence)

Code commit `25da20c9`. Execution evidence only; no checklist row changes. The ICD gains singleton device-group entry points for vkCmdSetDeviceMask (mask 1 is the only valid value; any other marks the command buffer bad) and vkGetDeviceGroupPeerMemoryFeatures (no valid peer pair; reports zero). They resolve only on a device that reports Vulkan 1.1, so release builds, which report 1.0, are unchanged. On signed trial driver 2026.11.28.16023 on round child c04, built with an API 1.1 preview overlay that is not part of this change, the installed ICD resolved both core names, executed vkCmdSetDeviceMask(1) between two guarded fills and all 4,096 bytes matched. A no-op mask command would give the same bytes, so the review accepted lookup and execution only: vkCmdSetDeviceMask and vkGetDeviceGroupPeerMemoryFeatures keep their status. See evidence.html#vulkan-singleton-device-mask-25da20c9.

## Vulkan · D16 depth clears native (c03)

Code commit `095e0da1`. Independent review approved a native pass for vkCmdClearDepthStencilImage on signed D16 depth-only cases with trial driver 2026.11.28.13015 on round child c03. A miniport built with OSVGPU_INTERNAL_D16_READBACK=1 now advertises D16 readback, and submission no longer requires DxgkDdiPatch for D16 records, which Windows never patched (the first readback had bugchecked with 0x119). The new depth runner cleared and read back D16 images across 880 checks and 2,365,792 texels. Limits: D16_UNORM, 2D, one mip and layer, depth aspect only. The row rises from offline to native pass. See evidence.html#vulkan-depth-clear-native-095e0da1.

## Vulkan · push descriptors native (c02)

Code commit `ef93e885`. Independent review approved native passes for vkCmdPushDescriptorSetKHR and vkCmdPushDescriptorSetWithTemplateKHR on signed trial driver 2026.11.28.12004 on round child c02. The ICD now advertises VK_KHR_push_descriptor (maxPushDescriptors 32) on devices with a descriptor-reading shader path and keeps a per-record snapshot of each pushed set, including its immutable sampler handles. The new descriptor runner rendered and compared six images and two storage buffers from pushed and template-pushed descriptors. Limits: buffer descriptors in set 0 only; immutable-sampler retention is offline evidence. Both rows rise from offline to native pass. See evidence.html#vulkan-push-descriptors-native-ef93e885.

## Vulkan · raster-state fixture replay restored (offline)

Code commit `b6e66352`. Test machinery only; no checklist row changes. The raster-state fixture links the ICD, so its shaders and the shader compiler must sit beside the executable; without the compiler's runtime DLLs (libvkd3d-shader-1.dll, libgcc_s_seh-1.dll, libwinpthread-1.dll) the compiler failed to load and pipeline creation returned VK_ERROR_INITIALIZATION_FAILED. The new Makefile target vulkan-raster-state-replay assembles the four checked-in shaders, requires and stages the complete x64 compiler bundle, and runs the default, push-constant and no-raster-bit modes. The restored stock fixture passed 3,684, 3,823 and 179 checks with no failures; an incomplete bundle is refused before the fixture starts. See evidence.html#vulkan-raster-replay-b6e66352.

## Vulkan · indirect dispatch and headless surfaces native (c04)

Code commit `28bac61f`. Independent review approved native passes for vkCmdDispatchIndirect and vkCreateHeadlessSurfaceEXT on signed trial driver 2026.11.28.14005 on round child c04. A new native runner read back 15 indirect-dispatch cases (46 checks): zero axes, swapped argument blocks, unaligned and end-of-buffer offsets, host writes after recording and counts written by earlier transfers. Headless surfaces passed 91 runner checks and the stock suite's 109 loader and 264 direct checks with the installed ICD. No driver source changed. Limits: one invocation or none per axis, no shader-written counts; no queue family can present. Both rows rise from offline to native pass. See evidence.html#vulkan-dispatch-indirect-headless-native-28bac61f.

## Vulkan · vkTrimCommandPoolKHR native evidence (c01)

Evidence recorded at main `319ca308`. Evidence only, no code change. Independent review approved a native pass for vkTrimCommandPoolKHR on signed trial driver 2026.11.28.11005 on round child c01: trimming a pool with one executable and one recording command buffer left both intact, the recording ended normally and both submitted byte-exact copies. No memory release is measured; a trim that releases nothing also passes. vkTrimCommandPoolKHR rises from unassessed to native pass. See evidence.html#vulkan-trim-command-pool-native-11005.

## Vulkan · maintenance3 limits native (c04)

Code commit `449077e1`. Independent review approved native passes for the maintenance3 limits maxPerSetDescriptors and maxMemoryAllocationSize and for vkGetDescriptorSetLayoutSupportKHR on signed trial driver 2026.11.28.16002 on round child c04. A new runner reads the limits through the installed ICD: 1024 descriptors per set, with a mixed 1024-descriptor layout reported supported and created, and a 1 GiB maximum allocation that succeeded. The two limit rows rise from unassessed to native pass and the layout-support row gains trial evidence. Limits: layout creation and host allocation only. See evidence.html#vulkan-maintenance3-native-449077e1.

## Vulkan · occlusion queries native (c02)

Code commit `c6f60b8a`. Independent review approved native passes for vkCmdBeginQuery, vkCmdEndQuery and vkCmdCopyQueryPoolResults with real occlusion counts on signed trial driver 2026.11.28.16502 on round child c02. With the internal switch OSVGPU_INTERNAL_VULKAN_OCCLUSION, the KMD brackets each draw with C997 ZPASS counter reports and the ICD sums them in the active query. Three single-view draw scopes returned exactly 0, 16 and 64 samples through vkGetQueryPoolResults and vkCmdCopyQueryPoolResults, and an unavailable slot reported availability 0. vkCmdBeginQuery and vkCmdEndQuery rise from blocked to native pass; vkCmdCopyQueryPoolResults gains occlusion values beyond 0. Limits: single-view, single-sample, query flags zero. See evidence.html#vulkan-occlusion-native-c6f60b8a.

## Vulkan · subpasses, depth bias and vertex buffers 2 native (c01)

Code commit `beb1c3d8`. Independent review approved native passes for vkCmdNextSubpass, vkCmdSetDepthBias and vkCmdBindVertexBuffers2EXT on signed trial driver 2026.11.28.11006 on round child c01. The ICD now runs render passes of two to eight subpasses on the WDDM graphics path, each subpass with one RGBA8 colour attachment; other multi-subpass passes are refused. The subpass runner compared every attachment byte for byte with one-subpass references, and the depth-bias group observed sign, magnitude, slope and per-draw state through D16 depth tests. Three checklist rows rise from offline to native pass; the other G01 batch rows stay offline. See evidence.html#vulkan-subpass-depth-bias-native-beb1c3d8.

## Vulkan · transfer and query commands native (c03)

Code commit `26fd3b0c`. Independent review approved native passes for eight transfer and query rows on signed trial drivers 2026.11.28.13002 and 2026.11.28.13007 on round child c03. The change adds installed-driver modes to the transfer2, linear-format and query-copy runners and an explicit --blend expectation; no driver source changed. The runners compared copied buffers, images, cleared and blitted texels and query-copy destinations byte for byte after loader selection of the installed ICD. Limits: linear R8, RGBA8 and BGRA8 2D images, one mip and layer; nearest-filter blits resampled on the CPU; query results written by the CPU, with occlusion values 0 only. Eight checklist rows rise from offline to native pass. See evidence.html#vulkan-transfer-query-native-26fd3b0c.

## Vulkan · independent review of the integrated native trial

Code commit `54d78517`. Independent review approved the compute constant-cache fix 9a579e49 and 13 of the 14 rows promoted by the integrated native trial. The vkCmdDrawIndexedIndirectCountKHR row now cites the count-alone group, which exercises the indexed KHR count draw. The review rejected the mixed runner's format check in f84d4d05 because it passed a driver that omitted transfer destination or advertised one blit direction; the check now requires both. The stricter runner has not yet been rerun natively. See evidence.html#vulkan-trial-review-54d78517.

## Vulkan · integrated driver native trial

Tested commit `9a579e49`. The integrated driver passed its public-loader trial on a disposable Windows guest with signed trial driver 2026.11.28.10754. The released driver passed the compute-off control first. The installed adapter reported Code 0, and the bound INF version, loaded miniport, ICD and shader compiler matched the signed media. The compute runner read back seven dispatch scenes, including each axis alone at 65,535 groups and an empty grid. The mixed runner passed with compute before and after the draw. Indirect draw passed 20 groups with 187 submissions and 168 image comparisons, including 16 compute-ordering cases. Pipeline introspection passed 11 groups and 121,426 checks. The first trial at `4ea2e7f1` failed. Reaching the pass required a driver fix: the compute launch now invalidates the shader constant cache, because a dispatch that directly followed another with a different storage view wrote through the previous view. The trial media also needed a shader compiler built from the trial commit, and two runner expectations were corrected. The all-axes 65,535 scene was replaced by 64×64×64 because a grid of that size cannot finish. Open: a dispatch that times out on the host leaves the adapter unusable until reboot. Not covered: fixture-only resolve, native D16 upload and readback, and any command the five runners do not call. Fourteen checklist rows rise from offline to native pass: the eight indirect, count and multi-draw commands and the six pipeline-introspection queries. The two fix commits have not had independent review. See evidence.html#vulkan-integrated-native-9a579e49.

## Vulkan · integrated replay (offline)

Tested commit `763e3bff`. The integrated tree passed ten multi-draw and pipeline-introspection cases and the expected missing-compiler refusal. All five Copy Commands 2 profiles and the private synchronization2 barrier and event fixture passed. Indirect dispatch and private Submit2 passed all eight adapter and compute-gate combinations. The full dispatch profile reported 21 passing groups and zero live allocations. These mocked WDDM results establish offline behavior. Native GPU execution and visibility remain unverified. See evidence.html#vulkan-integrated-replay-763e3bff.

## Vulkan · Integrate Vulkan D16 clear and private transfer stack (G03)

Code commit `31dc7d09`. Patch SHA-256 `dcd32e801f6b6270a85a8757d1d26f619096cf105ef82b2b8eb300090ba9845d`. Mocked WDDM coverage includes D16 depth-only clear, one-region buffer uploads and readbacks, layout and range validation, allocation lifetime, and COPY0 completion and recovery. All five ICD profiles passed. Fresh default and gated miniports and callback fixtures passed, including the resolve scheduler in the same build. The private upload packet has a distinct opcode from resolve. Native Z16 placement and cache visibility, stencil, and wider image transfer coverage remain open. See evidence.html#vulkan-d16-clear-transfer-31dc7d09.

## Vulkan · Integrate private RGBA8 4x Vulkan resolve stack (G02)

Code commit `ee14b4c3`. Patch SHA-256 `48dcc44c849f1115633e53d341b8715923df638a0c6fb4d74f7a9144258cd35b`. The private RGBA8 4× resolve stack covers tiled image storage, four-sample SM89 fetches, WDDM binding and retirement, and fixture-only Vulkan resolve recording and readback. The integrated ICD replay and gated and default miniport builds passed. Mocked callbacks checked staging, completion, failed reset and stop quarantine. Public multisample resolve remains gated. Native Ada cache visibility and resolved pixels remain unverified. See evidence.html#vulkan-private-msaa-resolve-ee14b4c3.

## Vulkan · Implement private Vulkan synchronization2 event recording (G02)

Code commit `115daf01`. Patch SHA-256 `7e4b323764e9b09435e246d5e4fe5ea257eb71e31728fceb5a31782aa751696f`. The private synchronization2 event fixture validates set, reset and wait through the internal adapter, including dependency identity, stage scopes, ordered execution and rollback. The combined tree passed the focused replay after reconciliation with the Vulkan ICD. Public synchronization2 and native execution remain unverified. See evidence.html#vulkan-sync2-events-115daf01.

## Vulkan · Implement Vulkan AMD indirect-count aliases (G04)

Code commit `f8828b4e`. Patch SHA-256 `6a819c48aece3117870c8aeeeb7b255fa21bc92459b6a90bbf480c5839e3fb33`. The AMD indexed and non-indexed indirect-count commands use the existing count recorders with their own extension gate. All 35 integrated offline fixtures passed, including extension gating, indexed and non-indexed counts, ordering, and invalid cases. Native GPU execution remains unverified. The same full-profile replay verified the core indexed and non-indexed indirect draw commands against expected packets and images. It passed 20 groups and 187 submissions with 168 image comparisons. The indexed and non-indexed KHR count recorders also passed in the mocked replay. The older native KHR receipt establishes dispatch absence on the transfer-only release. See evidence.html#vulkan-amd-indirect-count-f8828b4e.

## Vulkan · Implement Vulkan transfer and query support (G02)

Code commit `699db055`. Patch SHA-256 `1bfdceed63bf693eef3549415c7e4e7f7ca0b8684bd6d11e3bcbdfcd3f6af0d1`. Mocked WDDM qualification covers Copy Commands 2 KHR paths, host image copies and layout transitions, linear blits and clears, scoped query copies, buffer markers, memory-priority forwarding and direct ICD external image-format queries. Forty focused cases passed on the integrated tree, with one expected transfer-only refusal. Native loader and GPU execution remain unverified. The resolved-image path and unavailable core spellings are outside this offline result. See evidence.html#vulkan-transfer-query-699db055.

## Vulkan · Test Vulkan indirect dispatch through private Submit2

Code commit `31a7f8cd`. Patch SHA-256 `61239195a7fe2af337b907dca01102fd6f63cf97d842561e57a17f1672752dcb`. All eight adapter and gate combinations passed the integrated offline fixture. The fixture exercises indirect dispatch through private Submit2 exports, ordered writes, resource retention, and refusal of descriptor-bearing dispatch in the timeline-deferred queue. It changes tests only. Public Submit2 entry points and native execution remain unverified. See evidence.html#vulkan-indirect-dispatch-submit2-31a7f8cd.

## Vulkan · Implement private Vulkan synchronization2 barrier recording (G02)

Code commit `bf4e3cfe`. Patch SHA-256 `6f7db71505c97624b1b94b8585b5056cd3fb2cac2f055d549d70bb738e7e72b1`. The private synchronization2 fixture covers adapter-aware stage and access validation, atomic barrier recording, image-layout ordering and queue submission. The combined-tree Wine replay passed. Public synchronization2 and Submit2 entry points remain gated, and native execution remains unverified. See evidence.html#vulkan-sync2-barrier-bf4e3cfe.

## Vulkan · Implement Vulkan indirect dispatch with full group counts (G03)

Code commit `0b4b646e`. Patch SHA-256 `287b01c7283479d912e2eacc43378345c391b2ce2f9667ba6f558c98d774b362`. The compute-gated ICD resolves indirect group counts at execution, preserves X/Y/Z through the C6 packet, and accepts empty grids without validating a store that cannot execute. All eight mocked adapter and gate cases passed, along with the C6 callback fixture. Native GPU workgroup execution and visibility remain unverified. See evidence.html#vulkan-indirect-dispatch-0b4b646e.

## Vulkan · Test Vulkan multi-draw with captured pipeline introspection

Code commit `6088424e`. Patch SHA-256 `d9bf00dc56880b5a2b36757019484eed1452c8934e6a54eb15d285a04738b9cf`. The offline fixture enabled pipeline introspection and multi-draw on the same device, submitted capture-flag pipelines, and matched 84 shader stages per profile across 14 submissions. The full and graphics-only profiles passed. The missing-compiler control refused the joint case as expected. This patch changes test coverage only. Native GPU execution remains unverified. See evidence.html#vulkan-joint-introspection-6088424e.

## Vulkan · raster and output state with D16 depth bias (offline)

Code commit `cf5484b4`. Approved patch SHA-256 `0fa03ee2601f21ce44dd97b47cfa8a6ac0319eeaaebbb157c81e5e3314638fb2`. Mocked WDDM replay covers per-draw D16 state and bias, raster and output regressions, and pipeline identifiers for static discard and D16 bias. Native GPU depth behavior remains unverified. See evidence.html#vulkan-d16-raster-output-cf5484b4.

## Vulkan · pipeline introspection on the compute-limits base (offline)

Code commit `5abba0e3` · 2026-11-28T07:08:35+02:00. Approved patch SHA-256: `3b64dfa2c8870830d314644d7ed511007ba78c245775c8faf0953b8e2759bc53`. Mocked WDDM replay covers pipeline executable properties, statistics and internal representations, pipeline properties and shader module identifiers for graphics and compute pipelines, with compute limits, D16 and multi-draw regressions unchanged. The separately reviewed joint fixture exercised multi-draw with introspection on this driver; its patch is not included. Native implementation qualification remains open. See evidence.html#vulkan-pipeline-introspection-5abba0e3.

## Vulkan · compute limits on the D16 base (offline)

Code commit `972ce9c6` · 2026-11-28T05:21:33+02:00. Approved patch SHA-256: `c3efe8018d8bef635283088a8be718ff8fd9424989c5f45c5198dd3b5ed0117c`. Mocked WDDM replay covers the compute gate, 65,535 group-count limits, descriptor binding at both bind points, dispatch visibility and recording, and compute-head scheduler recovery, with D16 and multi-draw regressions unchanged. Native dispatch and readback for this commit remain open. See evidence.html#vulkan-compute-limits-972ce9c6.

## Vulkan · multi-draw and D16 coexistence (offline)

Code commit `00310227` · 2026-11-28T04:59:23+02:00. Approved patch SHA-256: `98961d0fc34a59db53f5c959cdf9953ecda9ca4ba701d703384364e9d383f85d`. Mocked WDDM replay covers `vkCmdDrawMultiEXT` and `vkCmdDrawMultiIndexedEXT`; non-indexed D16 coexistence is checked, while indexed depth-tested draws remain outside the existing depth packet profile. Native implementation qualification remains open. See evidence.html#vulkan-multidraw-00310227.

## Vulkan · fragment restrictions and D16 (offline)

Code commit `862d56e8` · 2026-11-28T04:45:22+02:00. Approved patch SHA-256: `50021cb3245929e83206d27fdb5fd7ffed43ce5b647d9647bfedb16ba1d4669a`. Mocked WDDM replay covers the five fragment restriction commands and the graphics create-chain regression, including bounded D16 packet and pixel checks. Native implementation qualification remains open; multi-draw is separate. See evidence.html#vulkan-fragment-restrictions-862d56e8.

## Vulkan · headless surface creation (offline)

Code commit `64ea9c98` · 2026-11-28T04:31:45+02:00. Approved patch SHA-256: `457b745fe007ad82aa627a5ecde119cf81d2e5c4512ac5e7d7384c46a420f714`. `vkCreateHeadlessSurfaceEXT` is Offline pass: direct ICD fixture passed 152 checks and three robustness checks; controlled loader fixture passed 110 checks. Native implementation qualification remains open. See evidence.html#vulkan-headless-64ea9c98.

# Vulkan D16 depth attachment qualification

Code commit `0a49c2ce`. Signed internal-switch trials exercised the scoped D16 attachment modes; offline fixtures cover alias agreement and private packet paths. See evidence.html#vulkan-d16-0a49c2ce. No promotion is made for indexed depth draws, secondary execution, depth image transfer clears, bias or bounds.

## WDDM · restore stock fixture tests (offline)

Code commit: `609e12abe70d7a203f5d6ce1060ed706dae763bf` · 2026-11-28T03:20:11+02:00. Approved patch SHA-256: `7fdf545d7d75a0cac605f0c6e27431539bc712b830644db0f85d74f1eaf94f8b`; independent review F06-05 approved.

Test harness changes restore the Stop/Remove, Present pitch and graphics completion timeout snapshot fixtures. On the merged tree, both Windows fixtures built and exited zero under Wine, the timeout snapshot test passed, and host `make test` passed. These exercise extracted callbacks offline; no guest or native driver was used. The independent review also ran mutation controls and a stock replay; the handoff documents existing Wine runner limitations. No Vulkan catalog statuses change.

Qualification: `../tmp/qualification-queue/goal3/F06-05-stock-wddm-tests/`.

## Vulkan · draw-state, render-scope and binding command recording on the recording fixture (offline); vkGetDescriptorSetLayoutSupportKHR native

Code commit: `794227bc16d8405362c654e85e125547a5cee6b5` · 2026-11-28T01:31:16+02:00. Approved patch SHA-256: `c011bb0a7044140bd09693b5569c71ea4db144e340d26aad13060ffc7d8c8be5`. Independent review `G03-03e review` approved the exact patch.

The Vulkan ICD gains general command recorders for vertex and index buffer binds (1.0, `2`, EXT/KHR), descriptor set binds and push constants (1.0 and `2`), eight push-descriptor names, render pass instances (1.0 and `2`/KHR), dynamic rendering with suspension and resumption across secondaries, and descriptor update templates (core 1.1 names), together with `VK_KHR_maintenance3` (`vkGetDescriptorSetLayoutSupport[KHR]`) and immutable samplers in set layouts. They are proven on the recording fixture (`OSVGPU_RECORDING_FIXTURE`), a mock device with a graphics queue: commands are recorded and checked (325 refused recordings), nothing is rendered or executed through these recorders. Released-build changes: the seven core 1.0 names resolve on the transfer-only device (the graphics and compute paths keep precedence on capable devices), `VK_KHR_maintenance3` is advertised, and `vkAllocateDescriptorSets` refuses an update-after-bind layout from a pool created without `UPDATE_AFTER_BIND_POOL` (VUID-VkDescriptorSetAllocateInfo-pSetLayouts-03044) before publishing any set.

Native: `vkGetDescriptorSetLayoutSupportKHR` on the released driver 2026.11.27.357 (one transfer-only queue, API 1.0) on round child vgpu-round-c03 (host edi; slot lock held 2026-11-28T00:15:28 to 00:18:39+02:00; child reset to the clean base before and after), Khronos loader with exclusive direct loading of the ICD built from the handoff tree 89676f83 (guest SHA-256 of all 18 files matched the ISO; the native run used that handoff tree; the merged tree additionally contains main commits 339f5134, 14443dcb, 5b81f415 and 774c7a47, which were tested offline here); nine layouts reported supported, created and destroyed, four with immutable samplers. The 14 suffixed names were verified absent natively (dispatch gating only). No native recording is claimed.

Native blockers kept on the offline rows: B1 no graphics queue family on the released device (2026.11.27.357 exposes one transfer-only queue), so no valid native recording; no draw consumes the general recorders' state; B2 the released device reports Vulkan 1.0, so the core 1.1-1.4 name is not dispatched natively (version gating); B3 the extension is not advertised by the released device and released vkCreateDevice accepts no enabled feature. Follow-ups: unify the trial graphics path with the general recorders' draw state; production push-descriptor recording is unverified (fixture-only recorder); storage-image, input-attachment and texel descriptors are not reference-checked.

Accepted (40): Native pass for `vkGetDescriptorSetLayoutSupportKHR`; Offline pass for `vkCmdBindDescriptorSets`, `vkCmdPushConstants`, `vkCmdBindVertexBuffers`, `vkCmdBindIndexBuffer`, `vkCmdBeginRenderPass`, `vkCmdNextSubpass`, `vkCmdEndRenderPass`, `vkCreateRenderPass2`, `vkCreateRenderPass2KHR`, `vkCmdBeginRenderPass2`, `vkCmdBeginRenderPass2KHR`, `vkCmdNextSubpass2`, `vkCmdNextSubpass2KHR`, `vkCmdEndRenderPass2`, `vkCmdEndRenderPass2KHR`, `vkCmdBeginRendering`, `vkCmdBeginRenderingKHR`, `vkCmdEndRendering`, `vkCmdEndRenderingKHR`, `vkCmdBindVertexBuffers2`, `vkCmdBindVertexBuffers2EXT`, `vkCmdBindIndexBuffer2`, `vkCmdBindIndexBuffer2KHR`, `vkCmdBindDescriptorSets2`, `vkCmdBindDescriptorSets2KHR`, `vkCmdPushConstants2`, `vkCmdPushConstants2KHR`, `vkCmdPushDescriptorSet`, `vkCmdPushDescriptorSetKHR`, `vkCmdPushDescriptorSet2`, `vkCmdPushDescriptorSet2KHR`, `vkCmdPushDescriptorSetWithTemplate`, `vkCmdPushDescriptorSetWithTemplateKHR`, `vkCmdPushDescriptorSetWithTemplate2`, `vkCmdPushDescriptorSetWithTemplate2KHR`, `vkCreateDescriptorUpdateTemplate`, `vkDestroyDescriptorUpdateTemplate`, `vkUpdateDescriptorSetWithTemplate`, `vkGetDescriptorSetLayoutSupport`. Status changes: `vkCmdNextSubpass` Blocked → Offline pass, `vkCreateRenderPass2` Unassessed → Offline pass, `vkCreateRenderPass2KHR` Unassessed → Offline pass, `vkCmdBeginRenderPass2` Blocked → Offline pass, `vkCmdBeginRenderPass2KHR` Blocked → Offline pass, `vkCmdNextSubpass2` Blocked → Offline pass, `vkCmdNextSubpass2KHR` Blocked → Offline pass, `vkCmdEndRenderPass2` Blocked → Offline pass, `vkCmdEndRenderPass2KHR` Blocked → Offline pass, `vkCmdBeginRendering` Blocked → Offline pass, `vkCmdBeginRenderingKHR` Blocked → Offline pass, `vkCmdEndRendering` Blocked → Offline pass, `vkCmdEndRenderingKHR` Blocked → Offline pass, `vkCmdBindVertexBuffers2` Blocked → Offline pass, `vkCmdBindVertexBuffers2EXT` Blocked → Offline pass, `vkCmdBindIndexBuffer2` Blocked → Offline pass, `vkCmdBindIndexBuffer2KHR` Blocked → Offline pass, `vkCmdBindDescriptorSets2` Blocked → Offline pass, `vkCmdBindDescriptorSets2KHR` Blocked → Offline pass, `vkCmdPushConstants2` Blocked → Offline pass, `vkCmdPushConstants2KHR` Blocked → Offline pass, `vkCmdPushDescriptorSet` Blocked → Offline pass, `vkCmdPushDescriptorSetKHR` Blocked → Offline pass, `vkCmdPushDescriptorSet2` Blocked → Offline pass, `vkCmdPushDescriptorSet2KHR` Blocked → Offline pass, `vkCmdPushDescriptorSetWithTemplate` Blocked → Offline pass, `vkCmdPushDescriptorSetWithTemplateKHR` Blocked → Offline pass, `vkCmdPushDescriptorSetWithTemplate2` Blocked → Offline pass, `vkCmdPushDescriptorSetWithTemplate2KHR` Blocked → Offline pass, `vkCreateDescriptorUpdateTemplate` Unassessed → Offline pass, `vkDestroyDescriptorUpdateTemplate` Unassessed → Offline pass, `vkUpdateDescriptorSetWithTemplate` Unassessed → Offline pass, `vkGetDescriptorSetLayoutSupport` Unassessed → Offline pass, `vkGetDescriptorSetLayoutSupportKHR` Unassessed → Native pass. Kept at Native pass with the offline evidence appended: `vkCmdBindDescriptorSets`, `vkCmdPushConstants`, `vkCmdBindVertexBuffers`, `vkCmdBindIndexBuffer`, `vkCmdBeginRenderPass`, `vkCmdEndRenderPass`. `vkCmdBindPipeline` is not claimed.

The patch applied to the then-current `main` (`774c7a47`) with a three-way index application and no conflict (merged tree `9736d0f42a5a12324004778e89d32f3bedd15b60`, identical to the review's application). On the merged tree the default build of every Vulkan and WDDM target in `windrivers2/Makefile` and the mixed (`OSVGPU_INTERNAL_SPIRV_SUBMIT=1`, `OSVGPU_INTERNAL_VULKAN_BUFFER_COPY=0`), all-switch (`OSVGPU_INTERNAL_SPIRV_SUBMIT=1`, `OSVGPU_INTERNAL_VULKAN_BUFFER_COPY=1`) and compute (plus `OSVGPU_INTERNAL_SPIRV_COMPUTE=1`) builds added no warning. Default configuration under Wine: the images fixture in four modes, events and queries, the three dynamic-state fixtures, objects, core lifetime, core basics (offline), WDDM, SPIR-V draw, direct ICD, memory, copy compatibility, unsupported sweep, transfer negative, host objects (private data), debug chains, WSI direct instance, production descriptor bind points (10 of 10), compute pipeline, C6 callbacks and WDDM MPO all exited zero as on `main`; the new recording fixture passed (`RESULT PASS commands=40 rejected_recordings=325`). `test_wddm_stop` and `test_wddm_present_pitch` fail to compile identically on `main` and are not counted. In the three switch configurations the review's ten fixtures, recording included, exited zero. The generated unsupported table matches the registry; host `make test` passed.

Qualification: `../tmp/qualification-queue/goal3/G03-03e-draw-recording/`.

## WDDM · private D16 depth draw packets with tiled color copy-back; unblocks Vulkan depth attachments (no Vulkan command status change)

Code commit: `5b81f41565e5d315c2fc16a35cfb4fd02970f145` · 2026-11-28T00:29:35+02:00. Approved patch SHA-256: `0279f2b854e685f92309d9cf97f6537274ee0a76a1506ddeb50a353dfc8d92da`. Independent review `F01-10b review` approved the exact patch.

The WDDM miniport gains private `D16_UNORM` depth draw packets (draw operations 29 and 30): a D16 depth backing is cleared to 1.0 and a draw is run with depth compare (all eight compare encodings) and independent depth-write state, into tiled RGBA8 color backing that is copied in before and copied back after the draw in a fixed order. Word two bit 8 (mask 0x100) of the SPIR-V submission flags is reserved for depth draw; the public record stays 24 bytes. The path is behind the internal switch `OSVGPU_INTERNAL_SPIRV_SUBMIT` and capability negotiation; the disabled path and its capability report are unchanged. Each depth packet is bounded to one instance and one backed triangle (three vertices, backed location-zero input); the encoder rejects anything else before emitting words. Miniport and shared encoder only (`src/kmd/wddm.c`, `src/draw.c`, `include/osvgpu/spirv_graphics.h`, `include/osvgpu/umd_protocol.h`); no ICD change and no public Vulkan depth support.

Native (private WDDM packets, not Vulkan commands): signed trial miniport 2026.11.27.9418 on round child `vgpu-round-c03` (loaded SYS SHA-256 matched the signed package) cleared D16 to 1.0 and drew LESS with writes at 32×24: far alone (44,0,96,255), both draw orders (44,0,32,255), all guards magenta. Other compare encodings, admission bounds, copy order, backing size and write roles have offline evidence (`tests/test_draw.c` `test_spirv_depth_draw`, `tests/test_wddm_c6_callbacks.c`).

The patch applied to the then-current `main` with a three-way index application and no conflict (merged tree `0e56067b35fb5c7c08d8059c13b1ac836af5e7a4`, the reviewed tree plus the intervening checklist commit). On the merged tree the default, graphics-switch (`OSVGPU_INTERNAL_SPIRV_SUBMIT=1`), graphics+compute and all-internal-switch builds added no warning; the C6 callback, WDDM, SPIR-V draw, compute pipeline, events and queries, host objects (private data), WSI/debug instance, debug chains and unsupported-sweep fixtures and the production descriptor bind-point test (10 of 10) exited zero under Wine in all four configurations; the scheduler property test and its four probes passed in five builds; `test_draw` passed in the default, graphics, graphics+compute+copy and submit-only profiles, and removing each of the instance, vertex-count and input admission checks separately failed it; host `make test` passed.

Unblocks: Vulkan depth attachments in the ICD (separate handoff, in rework).

Unchanged: no Vulkan catalog rows change.

Qualification: `../tmp/qualification-queue/goal3/F01-10b-d16-depth-packets/`.

## Vulkan · vkCreateShaderModule accepts an ignorable pNext chain and refuses a looping chain (offline)

Code commit: `14443dcb1013d29627ade741ab8e3944c4485c51` · 2026-11-28T00:17:28+02:00. Approved patch SHA-256: `28723d64e0552dd0e97b8c55f6a98c3fde1ccff09608c79b2dff189bd13e1d4a`. Independent review `F02-13b review` approved the exact patch.

The default ICD build of `vkCreateShaderModule` now accepts a legal, ignorable `pNext` chain (an intended change: before this commit it returned VK_ERROR_INITIALIZATION_FAILED for a terminating VkValidationFeaturesEXT node) and refuses a looping chain with VK_ERROR_INITIALIZATION_FAILED before any allocation. Test: `tests/test_vulkan_host_objects.cpp` (`shader-module-validation-layer`, `shader-module-chain-cycle`).

Accepted: `vkCreateShaderModule` Offline pass for the chain behaviour (all-switches-off Wine fixture through the device procedure). The row keeps its stronger Native pass; the offline evidence is appended.

The patch applied to the then-current `main` with a three-way index application and no conflict (merged tree `26e516da4644a60a3ad1c3ea58e47a7b1ca0e6cb`). On the merged tree the default, graphics-switch (`OSVGPU_INTERNAL_SPIRV_SUBMIT=1`) and graphics+compute (`OSVGPU_INTERNAL_SPIRV_SUBMIT=1 OSVGPU_INTERNAL_SPIRV_COMPUTE=1`) builds added no warning; the C6 callback, WDDM, SPIR-V draw, compute pipeline, events and queries, host objects (private data), WSI/debug instance, debug chains and unsupported-sweep fixtures and the production bind-point test exited zero under Wine in all three configurations, the unsupported-command table check matched and host `make test` passed. The handoff replay (`replay-a13b.sh candidate`) passed on the merged tree.

No row status changed.

## Vulkan · graphics descriptor-set binding restored; native evidence of 17 rows valid again (c03 trial)

Code commit: `339f5134fafe5bd49db8fdd4e90947a265b67bfb` · 2026-11-28T00:11:13+02:00. Approved patch SHA-256: `f1698abc20bde52188308efc4b01e8dfdbaaa70302d2e0d453aef6635cc4b631`. Independent review `F06-04 review` approved the exact patch.

`vkCmdBindDescriptorSets` again accepts the graphics bind point in the production build when the device enables graphics and graphics uniforms; compute binds still require compute, and other bind points are rejected before the capability check. New production-path test `tests/test_vulkan_descriptor_bind_points.cpp` (Make target `vulkan-descriptor-bind-points-test`). Regression interval: on `main` from code commit `46726ebc` (Vulkan compute queue path) up to, but not including, code commit `339f5134`, every graphics uniform-buffer (descriptor-backed) draw failed on a real build, because the production recorder accepted only the compute bind point; fixture builds compiled that check out, so offline replays did not show it. The merged native evidence of these 17 rows did not hold for their descriptor-backed draw on those revisions and is valid again as of `339f5134`: `vkCmdBindDescriptorSets`, `vkUpdateDescriptorSets`, `vkCreateGraphicsPipelines`, `vkCmdDraw`, `vkCreateBuffer`, `vkBindBufferMemory`, `vkCreateDescriptorSetLayout`, `vkCreateDescriptorPool`, `vkAllocateDescriptorSets`, `vkCreatePipelineLayout`, `vkCreateDescriptorUpdateTemplateKHR`, `vkUpdateDescriptorSetWithTemplateKHR`, `vkDestroyDescriptorUpdateTemplateKHR`, `vkGetInstanceProcAddr`, `vkGetDeviceProcAddr`, `vkCmdExecuteCommands`, `vkCmdPushConstants`. Their status is unchanged; each row description now records this. Earlier trial observations, and independent host, dispatch, push-only, transfer and compute observations, keep their scope.

Native: F06-04 native runs on round child vgpu-round-c03 (host edi, 2026-11-27, slot lock held, child reset afterwards): signed trial miniports 2026.11.27.9261 (graphics only) and 2026.11.27.9262 (graphics and compute), built from the fixed source, each passed all 24 loader modes of windrivers2/tests/test_vulkan_spirv_triangle.c (19 with pixel readback, 5 with the expected Vulkan rejection), including the uniform, vertex-uniform, template-uniform and mixed-push draws; 9262 also verified the standalone compute readback (8,192 bytes) and both draw/compute orders; the base control 2026.11.27.9260 failed the uniform, vertex-uniform, template-uniform and mixed-push draws at vkEndCommandBuffer with -3 while push-only drew. Adapter Code 0 and the loaded SYS SHA-256 matched the signed media on all three boots. Accepted: `vkCmdBindDescriptorSets` Native pass (two signed trial profiles), Offline pass for the production recorder matrix. Not the released driver: 2026.11.27.357 keeps graphics off.

The patch applied to the then-current `main` with a three-way index application and no conflict (merged tree `0b0940a68499be644f1b01a4765c517931afe4df`). On the merged tree the default, graphics-switch (`OSVGPU_INTERNAL_SPIRV_SUBMIT=1`) and graphics+compute (`OSVGPU_INTERNAL_SPIRV_SUBMIT=1 OSVGPU_INTERNAL_SPIRV_COMPUTE=1`) builds added no warning; the C6 callback, WDDM, SPIR-V draw, compute pipeline, events and queries, host objects (private data), WSI/debug instance, debug chains and unsupported-sweep fixtures and the production bind-point test exited zero under Wine in all three configurations, the unsupported-command table check matched and host `make test` passed. The production-path test failed on the parent commit (exit 1, only graphics-only/graphics and graphics+compute/graphics) and passed on the merged tree (10 of 10).

No row status changed.

## Vulkan · Win32 surfaces, VK_EXT_debug_utils and debug report: 15 native passes, 3 verified existing, 193 verified absent, 14 blocked by no swapchain or present path (c04, driver 357)

Code commit: `4a7dc565630260999b4ad23856a890a0f4f2fefb` · 2026-11-28T00:01:39+02:00. Approved patch SHA-256: `fde25d93943512213130b7e1d26e64f48172be18e860fe049dd253e44bb8a63d`. Independent review `G04-01e review` approved the exact patch.

The ICD advertises `VK_KHR_surface` and `VK_KHR_win32_surface` (surfaces are created and destroyed; support queries report VK_FALSE because nothing is presentable) and `VK_EXT_debug_utils` (object names and tags, queue and command buffer labels including labels split across primaries, messengers, creation-time sampler names), in new `src/um/vulkan/surface.inc`, `debug_utils_dispatch.inc` and `wsi_state.hpp` with small hooks in `osvgpu_vulkan_icd.cpp`; the existing debug report path is unchanged. The debug-name lookup for sampler and shader-stage creation chains is a visitor over the shared `walk_create_info_chain` in `vulkan/create_chain.inc`. Tests: `tests/test_vulkan_wsi_debug.cpp` (native and offline), `tests/test_vulkan_debug_chains.cpp`, a WDDM fixture section, and a sweep of 204 further unsupported commands. The patch applied cleanly to the reviewed base with a three-way index application and produced the reviewed tree `d5cf33f10dbf6c7f988191e46ae5616377266bfc`. On the merged tree the handoff build had no warnings, its offline Wine runs (WSI/debug instance runs direct and through the loader, debug chains, WDDM, host objects three times, events and queries, images, unsupported sweep 242/242, and the other fixtures) exited zero, the default-configuration build had no new warning compared with the base, and its graphics, compute and events and queries fixtures passed; the unsupported-command table check matched and host `make test` passed. `objects-loader-discovery`, `dynstate-loader-discovery` and `test_vulkan_compute_pipeline.exe` fail identically on the base under Wine and are not counted.

Native pass (15): `vkDestroySurfaceKHR`, `vkGetPhysicalDeviceSurfaceSupportKHR`, `vkCreateWin32SurfaceKHR`, `vkGetPhysicalDeviceWin32PresentationSupportKHR`, `vkSetDebugUtilsObjectNameEXT`, `vkSetDebugUtilsObjectTagEXT`, `vkQueueBeginDebugUtilsLabelEXT`, `vkQueueEndDebugUtilsLabelEXT`, `vkQueueInsertDebugUtilsLabelEXT`, `vkCmdBeginDebugUtilsLabelEXT`, `vkCmdEndDebugUtilsLabelEXT`, `vkCmdInsertDebugUtilsLabelEXT`, `vkCreateDebugUtilsMessengerEXT`, `vkDestroyDebugUtilsMessengerEXT`, `vkSubmitDebugUtilsMessageEXT`. Released driver 2026.11.27.357 on round child `vgpu-round-c04`, direct and through the Khronos loader 1.4.363; the unmodified-base ICD fails natively. Creation-time debug names were tested offline only; label event contents are read back offline only.

Native pass, verified existing behaviour with no driver change (3): `vkCreateDebugReportCallbackEXT`, `vkDestroyDebugReportCallbackEXT`, `vkDebugReportMessageEXT`.

Native pass, unsupported dispatch only (193): the providing extensions are not advertised and the names are not dispatchable; unsupported dispatch with no implementation.

Blocked, no swapchain or present path (14): `vkGetPhysicalDeviceSurfaceCapabilitiesKHR`, `vkGetPhysicalDeviceSurfaceFormatsKHR`, `vkGetPhysicalDeviceSurfacePresentModesKHR`, `vkCreateSwapchainKHR`, `vkDestroySwapchainKHR`, `vkGetSwapchainImagesKHR`, `vkAcquireNextImageKHR`, `vkQueuePresentKHR`, `vkGetDeviceGroupPresentCapabilitiesKHR`, `vkGetDeviceGroupSurfacePresentModesKHR`, `vkGetPhysicalDevicePresentRectanglesKHR`, `vkAcquireNextImage2KHR`, `vkGetPhysicalDeviceSurfaceCapabilities2KHR`, `vkGetPhysicalDeviceSurfaceFormats2KHR`.

Newly stronger: 224 rows. No row was lowered.

Remaining: a swapchain and present path (presentable images, acquire, image-to-HWND present); native evidence for creation-time debug names.

## Vulkan · private data (EXT) and deferred host operations (KHR): 9 native passes, 15 verified absent, 23 core names blocked by device API 1.0 (c01, driver 357)

Code commit: `56ae556d216cd69d043bc2b7c16fa4883072ac7f` · 2026-11-27T20:52:41+02:00. Approved patch SHA-256: `e934a35addf24c5b7819a761c14893c01ad1486372fbbd7b2f386890b5d077ae`. Independent review `G01-02d review` approved the exact patch.

The ICD advertises and implements `VK_EXT_private_data` (slots, values, `VkDevicePrivateDataCreateInfo` reservations, the `privateData` feature) and `VK_KHR_deferred_host_operations` (operations are created complete), in new `src/um/vulkan/host_objects.inc` and `host_objects.hpp` with small hooks in `osvgpu_vulkan_icd.cpp`; device creation walks its input chain once through the shared loop-safe helper in `vulkan/create_chain.inc`, and `vkGetDeviceQueue2` no longer resolves on the 1.0 device. Test `tests/test_vulkan_host_objects.cpp`, WDDM fixture update. The patch applied to current source with a three-way index application; the three mechanical conflict hunks named by the review were resolved as prescribed (keep `release_device_query_pools(device);` then `release_device_host_objects(device);` in device teardown; keep the visitor helper and list device, sampler, buffer view, event and query pool in the `create_chain.inc` comments). Merged tree `f44032a84ef3afc8cd489dae8eff4c6b0cab9c1f`, resolved patch SHA-256 `473097f7baa84eae1b866cdb3012780aab65d59d63c850db654993c10ea42b38`. On the merged tree the handoff build of all Vulkan targets (with `-Werror`) had no warnings; all 17 offline Wine runs of the handoff exited zero (host objects fixture three times, 83 command rows and 0 failures each; unsupported sweep 242/242; images, WDDM with the sampler and buffer view chain tests, and the other fixtures); the default-configuration build had no new warning compared with the previous commit and its graphics, compute, events and queries, and host objects fixtures exited zero; the unsupported-command table check matched; host `make test` passed.

Native pass (9): `vkCreatePrivateDataSlotEXT`, `vkDestroyPrivateDataSlotEXT`, `vkSetPrivateDataEXT`, `vkGetPrivateDataEXT`, `vkCreateDeferredOperationKHR`, `vkDestroyDeferredOperationKHR`, `vkGetDeferredOperationMaxConcurrencyKHR`, `vkGetDeferredOperationResultKHR`, `vkDeferredOperationJoinKHR`. Released driver 2026.11.27.357 on round child `vgpu-round-c01`, transfer-only device, API 1.0; two runs of the host objects test, 79 command rows and 0 failures each; the unchanged-base ICD fails natively. Deferred operations are covered in the completed state only.

Native pass, unsupported dispatch only (15): `vkGetPhysicalDeviceExternalFencePropertiesKHR`, `vkGetPhysicalDeviceExternalSemaphorePropertiesKHR`, `vkImportSemaphoreFdKHR`, `vkGetSemaphoreFdKHR`, `vkImportFenceFdKHR`, `vkGetFenceFdKHR`, `vkResetQueryPoolEXT`, `vkCmdBeginQueryIndexedEXT`, `vkCmdEndQueryIndexedEXT`, `vkCmdSetEvent2KHR`, `vkCmdResetEvent2KHR`, `vkCmdWaitEvents2KHR`, `vkCmdWriteTimestamp2KHR`, `vkQueueSubmit2KHR`, `vkCmdSetDeviceMaskKHR`. The providing extensions are not enumerated and the names are NULL from the ICD lookups and from `vkGetDeviceProcAddr` through the loader; unsupported dispatch with no implementation.

Blocked, device API version is 1.0 (23): `vkGetPhysicalDeviceFeatures2`, `vkGetPhysicalDeviceProperties2`, `vkGetPhysicalDeviceQueueFamilyProperties2`, `vkEnumeratePhysicalDeviceGroups`, `vkGetPhysicalDeviceExternalFenceProperties`, `vkGetPhysicalDeviceExternalSemaphoreProperties`, `vkTrimCommandPool`, `vkGetDeviceQueue2`, `vkCmdSetDeviceMask`, `vkResetQueryPool`, `vkGetSemaphoreCounterValue`, `vkWaitSemaphores`, `vkSignalSemaphore`, `vkGetPhysicalDeviceToolProperties`, `vkCreatePrivateDataSlot`, `vkDestroyPrivateDataSlot`, `vkSetPrivateData`, `vkGetPrivateData`, `vkCmdWriteTimestamp2`, `vkQueueSubmit2`, `vkCmdSetEvent2`, `vkCmdResetEvent2`, `vkCmdWaitEvents2`. These core 1.1-1.3 names are not dispatched by a 1.0 device; `vkGetDeviceQueue2` is checked at the ICD only.

Newly stronger: `vkCreatePrivateDataSlotEXT`, `vkDestroyPrivateDataSlotEXT`, `vkSetPrivateDataEXT`, `vkGetPrivateDataEXT`, `vkCreateDeferredOperationKHR`, `vkDestroyDeferredOperationKHR`, `vkGetDeferredOperationMaxConcurrencyKHR`, `vkGetDeferredOperationResultKHR`, `vkDeferredOperationJoinKHR`, `vkGetPhysicalDeviceExternalFencePropertiesKHR`, `vkGetPhysicalDeviceExternalSemaphorePropertiesKHR`, `vkImportSemaphoreFdKHR`, `vkGetSemaphoreFdKHR`, `vkImportFenceFdKHR`, `vkGetFenceFdKHR`, `vkResetQueryPoolEXT`, `vkCmdBeginQueryIndexedEXT`, `vkCmdEndQueryIndexedEXT`, `vkCmdSetEvent2KHR`, `vkCmdResetEvent2KHR`, `vkCmdWaitEvents2KHR`, `vkCmdWriteTimestamp2KHR`, `vkQueueSubmit2KHR`, `vkCmdSetDeviceMaskKHR`. No row was lowered. 

Remaining: a device apiVersion of 1.1 or later; a deferrable command for pending deferred operations; external fence and semaphore capabilities.

## Vulkan · compute queue (ICD and WDDM miniport, internal switch): 2 new native passes on a c04 trial miniport

Code commit: `46726ebceec74db0bc1597c54f1973978ddcc133` · 2026-11-27T20:42:04+02:00. Approved patch SHA-256: `cfb60d343104a9c2e7d57a246eac3bee4bee2cc8ad81c8736eb616a07a4193d2`. Independent review `F02-09h review` approved the exact patch.

The ICD gains a compute queue path (new `src/um/vulkan/spirv_compute.inc` and `compute_sync_scopes.inc`, hooks in `osvgpu_vulkan_icd.cpp` and `osvgpu_vulkan_wddm.hpp`) and the WDDM miniport a compute submission path (`src/kmd/wddm.c`, new `include/osvgpu/wddm_compute_store_profile.h`, wire and adapter-info compute capability bit at byte 20 mask 0x2), all behind the default-off internal switch `OSVGPU_INTERNAL_SPIRV_COMPUTE`. Compute submissions use the shared scheduler from `607aa330` (absolute deadlines, escalation ladder, reset of the active compute channel and its restoration before admission reopens). The patch applied with a three-way index application to `6fd6fff0`; the KMD and ICD merged automatically, and the two conflicts in `tests/test_vulkan_spirv_triangle.c` were resolved exactly as the review prescribed (keep `push_constants` and OR in `mixed_compute` in the dynamic-mode predicate; keep the secondary-push block and a separate compute-first block). All other files are byte-identical to the reviewed tree. Merged tree `cf5141692fb40682a6d42ba18fd2c5ae01d563da`. On the merged tree: eight builds (graphics, compute and copy switches each 0/1) had no new warning compared with the previous commit and their Wine fixtures (graphics draw, C6 callbacks, objects, WDDM, dynamic state, core lifetime, unsupported sweep, events and queries) exited zero; the handoff C6-to-ICD capability matrix and strict SYS/ICD builds, the compute dispatch encoder, the host compute scope test, the scheduler property test and probes from `607aa330` (including the compute builds), the fence, lifecycle and adapter-bit fixtures and host `make test` passed.

Native pass (15 rows): `vkGetPhysicalDeviceProperties`, `vkGetPhysicalDeviceQueueFamilyProperties`, `vkGetInstanceProcAddr`, `vkGetDeviceProcAddr`, `vkQueueSubmit`, `vkWaitForFences`, `vkCreateBuffer`, `vkCmdPipelineBarrier`, `vkCreateShaderModule`, `vkCreateComputePipelines`, `vkDestroyPipeline`, `vkUpdateDescriptorSets`, `vkCmdBindPipeline`, `vkCmdBindDescriptorSets`, `vkCmdDispatch`. Trial miniport 2026.11.27.9166 with the compute internal switch on, round child `vgpu-round-c04` on host edi, adapter Code 0, loaded SYS hash matching the signed media; the guarded store checked all 8,192 bytes (60 at byte 4,172, guards intact), and both mixed compute/graphics orders checked 4,096 vertex bytes and pixels. Limits: one pinned shader, set 0 binding 0, 1x1x1 dispatch. Rows that already had native evidence keep it as primary; the compute evidence is appended. This is the trial miniport with an internal switch, not the released driver 2026.11.27.357.

Offline pass (also credited): queue flags and limits and gated dispatch across the 8-case C6-to-ICD capability matrix; `vkCmdPipelineBarrier` positive and negative compute stage/access scopes. Miniport DDIs (render, submit, adapter info, engine status, current fence, reset and timeout recovery) passed offline within the compute-head property matrix; forced native TDR was outside the trial.

Newly stronger (Blocked to Native pass): `vkCreateComputePipelines`, `vkCmdDispatch`. Other rows keep their status.

Known follow-up: the shipped scheduler property test (`tests/test_wddm_c6_callbacks.c`, the property loops) does not enumerate compute heads; it selects ordinary, present and copy heads only, and a single separate case covers one compute reset. The reviewer's own extension, adding compute-kind submissions to the property loops, passed all 66 additional reachable compute states; that extension should be added to the shipped test.

Remaining: general compute shader admission, several resources and descriptor bindings, dispatch sizes other than 1x1x1, indirect and base dispatch, forced native TDR, compute in a released driver.

## WDDM · bounded recovery of stalled submissions in the shared scheduler; unblocks the Vulkan compute patches (no Vulkan command status change)

Code commit: `607aa330e152bd7a3410954e507657527aa6ef74` · 2026-11-27T20:22:30+02:00. Approved patch SHA-256: `40344682ce6e56c5efa5e59fb20cf80ca6c3415dfeddfabd0084c2fb24094b17`. Independent review `F02-12b review` approved the exact patch, with one test claim struck (see Known follow-up).

The patch applied cleanly with a three-way index application to `fff836fe`; the six touched files are byte-identical to the reviewed tree `0bf8e8973f2f85cca2ea6e1f8a639b72fa46ed12` (merged tree `225b907cff7a4c063e7d7dce84b69bbeb2ae5205`). Miniport only (`src/kmd/wddm.c`), no ICD change. The shared submission scheduler no longer waits indefinitely on stalled work. Every accepted entry carries its own absolute deadline (acceptance plus the timeout), which is kept when a queued successor becomes the head. An overdue head walks a fixed escalation ladder of explicit timeout deliveries; each step is revalidated under the queue lock, so a completion reported meanwhile (for example by `DxgkDdiQueryCurrentFence`) cancels the escalation instead of closing the queue. When every delivery fails, admission closes and new submissions are rejected until reset. `DxgkDdiQueryEngineStatus` reports the engine not responsive while an overdue obligation is outstanding. In the terminal state `DxgkDdiQueryCurrentFence` still reports a proven hardware completion, without restarting the timer or duplicating DMA notifications. The reset callbacks (`DxgkDdiResetEngine`, `DxgkDdiResetFromTimeout`, `DxgkDdiRestartFromTimeout`) accept any head: active, queued and unpublished, completed with an unpaid report, or none. An inactive reset returns the last completed fence without a host FREE, and a failed FREE keeps the backing for the adapter-level fallback. Default-build behaviour changes only in previously unbounded failure paths; `SupportPerEngineTDR` is advertised on ordinary capability queries.

Tests: the C6 callback fixture (`tests/test_wddm_c6_callbacks.c`) gains a property-style stall matrix that samples engine status on every tick and four probes (acceptance-deadline, concurrent-report, unpublished-reset, terminal-query); the C6 extractor, host fence and lifecycle fixtures follow the new state. On the merged tree: the WDDM compile check passed; the stall matrices passed 198, 198 and 132 cases (default, graphics-enabled, copy-disabled) and all four probes passed in each configuration, while each probe fails against the earlier F02-12 patch; the regular C6 replays, host fence fixture and lifecycle fixture passed; the default, mixed and all-switch builds had no new warning compared with the previous commit and their C6 and graphics fixtures exited zero; host `make test` passed. A signed trial miniport 2026.11.27.9165 on round child `vgpu-round-c04` (adapter Code 0) ran the Vulkan graphics and ordered-transfer loader scenarios with exit 0 as a regression check; forced TDR and lock interleavings have offline evidence only.

Known follow-up: the standalone fixture `tests/test_timeout_snapshot.py` is not counted as passing. It still searches `wddm.c` for the removed post-increment attempt-counter expression and stops with `IndexError` during source extraction, before compiling its fixture; its synthetic wrapper repeats the old increment. The review verified a fixture-only correction (compare the attempt count with zero in both predicates); it is not part of this commit.

Unblocks: the Vulkan compute patches that depend on bounded scheduler recovery.

Unchanged: no Vulkan catalog rows change.

Qualification: `../tmp/qualification-queue/goal3/F02-12b-scheduler-stall-recovery/`.

## Vulkan · graphics push constants and push layouts: 6 native passes on c03 trial miniports

Code commits: `e13ad282a6128a31904a272f946d8ac21bc1f238` · 2026-11-27T19:58:44+02:00 (F01-09b) and `57482dd7d99c61c47ab3537acbeabf116d3f74ce` · 2026-11-27T20:07:59+02:00 (F01-11b). Approved patch SHA-256: `2983b0d731183770670b4d1f513e928aace57eb3bbd77ccd6eb89a90472f9b43` and `beff883f9a7c9dae446a6cc6c7cbd94455845ddd66107eaf46630c46293f8a93`. Independent reviews approved both exact patches.

The ICD gains push constants on the graphics queue path (new `src/um/vulkan/spirv_push_constants.inc`, `spirv_push_upload.inc` and `spirv_push_layout.inc`, with hooks in `osvgpu_vulkan_icd.cpp`, `spirv_graphics.inc`, `spirv_resources.inc` and `spirv_uniform.inc`): per-stage push ranges in pipeline layouts (up to six disjoint stage ranges, zero-stage ranges refused), per-draw push snapshots uploaded with the draw, and invalidation of push data, descriptor and graphics state after secondary execution. Tests: new SPIR-V shaders, loader modes in `tests/test_vulkan_spirv_triangle.c` and `tests/test_vulkan_graphics_push_layout.cpp`. Two stacked handoffs were merged one at a time: F01-09b applied directly to `f22a557b` (merged tree `dade5518bec27df976c488dbb1a0c051c35ea990`), F01-11b applied with a three-way index application that Git resolved automatically (no manual resolution; both `f09eb624` query hooks retained; merged tree `06655293f45a4ff6121a572859a08390a6f90e88`). For each merged tree: the all-Vulkan-target build with `-Werror` had no warnings; 15 offline Wine runs (including the events and queries fixture and the unsupported sweep 242/242) exited zero; the default, mixed and all-switch builds had no new warning compared with the previous commit and their fixtures exited zero; the handoff fixtures and negative controls passed; host `make test` passed.

Native pass (6): `vkCmdExecuteCommands`, `vkCreatePipelineLayout`, `vkCmdBindDescriptorSets`, `vkCmdPushConstants`, `vkCreateGraphicsPipelines`, `vkCmdDraw`. Trial miniports 2026.11.27.9131 and 9132 with both internal switches on, round child `vgpu-round-c03` on host edi, adapter Code 0, loaded SYS hashes matching the signed media; ten and twelve loader modes exited 0 with checked interior and guard pixels. `vkCmdExecuteCommands` is credited for the secondary-execution boundary only and keeps its released-driver evidence as primary. This is the trial miniport with internal switches, not the released driver 2026.11.27.357.

Newly stronger: `vkCmdPushConstants`. Other rows keep their status.

Remaining: core 1.4 and maintenance6 push aliases; more than one constant resource per graphics stage; graphics queues in a released driver.

## Vulkan · events, query pools and render area granularity: 7 native passes, 1 offline pass, 23 verified absent on a c01 trial miniport; 5 host event commands blocked on the released driver, 3 blocked

Code commit: `f09eb624f0278f783f872e9c3ecf89bf6d6a5230` · 2026-11-27T19:29:39+02:00. Approved patch SHA-256: `ee2c85b989d8abc70b1a9a6705614a1fe46e64fbf0033d497d5a05d86bcef6bd`. Independent review `G01-03c review` approved the exact patch.

The ICD gains events recorded in command buffers, query pools with host result reads and render area granularity (new `src/um/vulkan/events_queries.inc` with small hooks in `osvgpu_vulkan_icd.cpp`, `spirv_graphics.inc` and `create_chain.inc`; query pool and event creation skip unsupported pNext structures and refuse loops; an empty query range is accepted), with the test `tests/test_vulkan_events_queries.cpp` and a WDDM fixture update. The patch applied cleanly to current source with a three-way index application (no conflicts); the merged tree is `6bd3bfd3d00df0c3a615aa4075d5122db69cef2f`. On the merged tree the handoff build of all Vulkan targets (with `-Werror`) had no warnings; all 15 offline Wine runs of the handoff (events and queries fixture with 7,120 matrix cases and 0 mismatches, core lifetime, core basics, WDDM, direct ICD, transfer negative, objects, SPIR-V draw, images, three dynamic-state, memory, copy compatibility, unsupported sweep 242/242) exited zero; the default, mixed and all-switch graphics builds had no new warning compared with the previous commit and their fixtures (including the events and queries fixture) exited zero; the unsupported-command table check matched; host `make test` passed.

Native pass (7): `vkCmdSetEvent`, `vkCmdResetEvent`, `vkCreateQueryPool`, `vkDestroyQueryPool`, `vkGetQueryPoolResults`, `vkCmdResetQueryPool`, `vkGetRenderAreaGranularity`. Signed trial miniport 2026.11.27.9151 with both internal switches on, round child `vgpu-round-c01` on host edi, adapter Code 0, bound SYS SHA-256 dc933ed6; device 10de:26b1 queue family 0 flags 0x5, timestamp bits 0; two runs of the events and queries test, 88 command rows and 0 failures each; the unchanged-base ICD and the rejected G01-03b ICD fail natively. This is the trial miniport with internal switches, not the released driver 2026.11.27.357.

Offline pass (1): `vkCmdWaitEvents` (event-state model; natively only the barrier layout effect can be told apart, no evidence of independently delayed execution).

Native pass, unsupported dispatch only (23): `vkGetSemaphoreCounterValueKHR`, `vkWaitSemaphoresKHR`, `vkSignalSemaphoreKHR`, `vkRegisterDeviceEventEXT`, `vkAcquireProfilingLockKHR`, `vkReleaseProfilingLockKHR`, `vkCreateGpaSessionAMD`, `vkDestroyGpaSessionAMD`, `vkSetGpaDeviceClockModeAMD`, `vkGetGpaDeviceClockInfoAMD`, `vkCmdBeginGpaSessionAMD`, `vkCmdEndGpaSessionAMD`, `vkGetGpaSessionStatusAMD`, `vkGetGpaSessionResultsAMD`, `vkResetGpaSessionAMD`, `vkCmdSetCheckpointNV`, `vkGetQueueCheckpointDataNV`, `vkGetQueueCheckpointData2NV`, `vkQueueNotifyOutOfBandNV`, `vkQueueNotifyOutOfBandLegacyNV`, `vkGetSleepStatusLegacyNV`, `vkGetDeviceFaultInfoEXT`, `vkGetDeviceFaultReportsKHR`. Every providing extension is not enumerated, enabling it returns `VK_ERROR_EXTENSION_NOT_PRESENT`, and the names are NULL from `vkGetDeviceProcAddr` on the ICD and through the loader and from the ICD instance and physical-device lookups. The three `VK_KHR_timeline_semaphore` rows describe this tree only; a later change advertising timeline semaphores (G01-05b) supersedes them.

Blocked on the released device (5): `vkCreateEvent`, `vkDestroyEvent`, `vkGetEventStatus`, `vkSetEvent`, `vkResetEvent`. The released miniport 357 has no graphics queue; these passed on the trial miniport as a regression check only.

Blocked (3): `vkCmdBeginQuery`, `vkCmdEndQuery` (no GPU sample count: occlusion scopes around draws, clears or layout transitions are refused at recording), `vkCmdWriteTimestamp` (zero timestamp bits; not implemented and not dispatched).

Newly stronger: `vkCmdSetEvent`, `vkCmdResetEvent`, `vkCreateQueryPool`, `vkDestroyQueryPool`, `vkGetQueryPoolResults`, `vkCmdResetQueryPool`, `vkGetRenderAreaGranularity`, `vkGetSemaphoreCounterValueKHR`, `vkWaitSemaphoresKHR`, `vkSignalSemaphoreKHR`, `vkRegisterDeviceEventEXT`, `vkAcquireProfilingLockKHR`, `vkReleaseProfilingLockKHR`, `vkCreateGpaSessionAMD`, `vkDestroyGpaSessionAMD`, `vkSetGpaDeviceClockModeAMD`, `vkGetGpaDeviceClockInfoAMD`, `vkCmdBeginGpaSessionAMD`, `vkCmdEndGpaSessionAMD`, `vkGetGpaSessionStatusAMD`, `vkGetGpaSessionResultsAMD`, `vkResetGpaSessionAMD`, `vkCmdSetCheckpointNV`, `vkGetQueueCheckpointDataNV`, `vkGetQueueCheckpointData2NV`, `vkQueueNotifyOutOfBandNV`, `vkQueueNotifyOutOfBandLegacyNV`, `vkGetSleepStatusLegacyNV`, `vkGetDeviceFaultInfoEXT`, `vkGetDeviceFaultReportsKHR`, `vkCmdWaitEvents`. Other rows keep their status.

Remaining: GPU sample counts and timestamps in the miniport; graphics queues in a released driver.

## Vulkan · vertex-stage uniform buffers and descriptor update templates: 11 native passes on a c03 trial miniport (1 newly native), off by default in the released driver

Code commit: `4b915f8984af5f424c9c4309a90d5851ca4f8a9f` · 2026-11-27T19:07:32+02:00. Approved patch SHA-256: `568fe26476cfe3391a03f0d75cfd93b9329bddb413b508d81f2b0de6887dab5e`. Independent review `F01-08b independent review` approved the exact patch.

Test-only change (four files under `windrivers2/tests`): two SPIR-V shaders (`uniform-vertex.spvasm`, `varying-color.spvasm`), the loader-test modes `vertex-uniform` and `template-uniform` in `test_vulkan_spirv_triangle.c`, and a C6 callback assertion that a vertex-stage uniform binds only the vertex constant-buffer group. The patch applied cleanly; the merged tree `8cdf22fd9523a261a7e5d2e71b7e687dbf2c287c` equals the reviewed application to this source. On the merged tree the ICD, SYS and fixtures rebuilt in the default, mixed and all-switch configurations with no new warning compared with the previous commit (the SYS keeps only the existing WDK-header warnings); the SPIR-V draw, C6 callback, objects, WDDM, both dynamic-state, core lifetime and unsupported-sweep fixtures exited zero under Wine in all three; the handoff replay, the vertex-selector fixture and its negative control (suppressing stage-zero binds fails at the new assertion) behaved as recorded; the loader probe rebuilt with `-Wall -Wextra -Werror` and all five shaders assembled for Vulkan 1.0; host `make test` passed.

Native pass (11): `vkCreateDescriptorUpdateTemplateKHR`, `vkUpdateDescriptorSetWithTemplateKHR`, `vkDestroyDescriptorUpdateTemplateKHR`, `vkCmdBindDescriptorSets`, `vkUpdateDescriptorSets`, `vkCreateGraphicsPipelines`, `vkCmdDraw`, `vkCreateDescriptorSetLayout`, `vkCreatePipelineLayout`, `vkGetInstanceProcAddr`, `vkGetDeviceProcAddr`. Newly native (were Offline pass): `vkUpdateDescriptorSetWithTemplateKHR`. Signed trial miniport 2026.11.27.9116 built from this change with both internal switches on, round child `vgpu-round-c03` on host edi, adapter Code 0, loaded SYS SHA-256 ed4e3d9a matching the signed manifest; device 10de:26b1 reported queue family 0 flags 0x5. Mode `vertex-uniform`: the vertex shader read the uniform at descriptor offset 256 (green; offset 0 holds red) and passed it as a varying. Mode `template-uniform`: the only descriptor write was `vkUpdateDescriptorSetWithTemplateKHR`, whose template payload offset selects the green entry. Both modes read back opaque green at two interior pixels and opaque magenta at two guards; uniform, dynamic, indexed16-first-instance and multipass also exited 0. This is the trial miniport with internal switches, not the released driver 2026.11.27.357.

`vkDestroyDescriptorUpdateTemplateKHR`: natively, only dispatch is proven (the template is destroyed through the KHR entry point before a successful draw with the updated set); a no-op destroy would look the same, so object release and allocator accounting rest on the offline descriptor-template lifetime fixture and the earlier host-side native loader test.

`osvgpu_encode_c997_spirv_submission` (Offline pass: vertex selector address and size, vertex bind present, fragment bind absent) has no catalog row. Core template aliases (`vkCreateDescriptorUpdateTemplate` and the others), maintenance6 forms, indexed uniform draws and rebinding between draws gain no evidence. Other rows keep their status.

Remaining: distinct-instance instancing, push constant execution, depth attachments, the core 1.1 and maintenance6 dispatch profiles; enabling the capabilities in a released driver.

## Vulkan · vendor and optional commands: 29 commands verified absent (unsupported dispatch) on c01

Code commit: `51adc4723ebb756889e95e67705b4effbbf89788` · 2026-11-27T17:15:40+02:00. Approved patch SHA-256: `c0627563bd682289d930557e99ae13a2b074f2dc0c03e4b244972ba792908fe2`. Independent review `G01-04 independent review` approved the exact patch.

The patch applied cleanly to current source with a three-way index application (no conflicts, no regeneration needed); all four changed files are byte-identical to the reviewed tree `b51ef23fbb6f67d2c2173c7425dce3bf889b0bd1` (merged tree `ec023f60502206c86d16c2d3997da2d952dee321`). Tests only, no driver change: 29 names are appended to `tests/vulkan_unsupported_commands.txt` under the lane G01 heading (the sweep grows from 213 to 242 commands); `VK_NV_internal_handle` is missing from the pinned system registry, so a verbatim upstream excerpt `tests/vulkan_registry_supplement.xml` (vk.xml header 369, its four commands and extension block) is added and `tools/gen_vulkan_unsupported.py` takes entries from it only where the registry lacks them; the table is regenerated. On the merged tree the table check matched, the -Werror build had no warnings, host `make test` passed, the unsupported fixture passed under Wine on the shared read-only base (242/242, checks=1817 failures=0, robustness 19/0), and all six mutant ICD fixtures (expose the names through vkGetDeviceProcAddr, vk_icdGetInstanceProcAddr with and without an instance, vk_icdGetPhysicalDeviceProcAddr; accept any device extension; advertise `VK_NV_internal_handle`) exited 1 with exactly the row failures recorded in the handoff (29, 29, 29, 29, 23 and 4 of the new rows).

Round child `vgpu-round-c01` on host edi, released miniport 2026.11.27.357, device 10de:26b1 (API 1.0, one transfer-only queue family), loader (`vulkan-1.dll` 1.3.300) and direct ICD paths, two runs: `test_vulkan_unsupported` 242/242 on both paths, checks=2908 failures=0, robustness 38/0, no GPU or bugcheck events, no host Xid. The vkGetDeviceProcAddr mutant ICD failed all 29 new rows natively.

Native pass, unsupported dispatch only (29): `vkGetRefreshCycleDurationGOOGLE`, `vkCmdBindResourceHeapEXT`, `vkCmdPushDataEXT`, `vkRegisterCustomBorderColorEXT`, `vkUnregisterCustomBorderColorEXT`, `vkGetPhysicalDeviceMultisamplePropertiesEXT`, `vkCmdTraceRaysKHR`, `vkCmdTraceRaysNV`, `vkCompileDeferredNV`, `vkSetLocalDimmingAMD`, `vkGetPhysicalDeviceCooperativeMatrixPropertiesNV`, `vkCmdPreprocessGeneratedCommandsNV`, `vkCmdExecuteGeneratedCommandsNV`, `vkCmdBindInvocationMaskHUAWEI`, `vkCmdSetPatchControlPointsEXT`, `vkCmdSetRepresentativeFragmentTestEnableNV`, `vkGetPhysicalDeviceCooperativeVectorPropertiesNV`, `vkConvertCooperativeVectorMatrixNV`, `vkCmdConvertCooperativeVectorMatrixNV`, `vkGetPhysicalDeviceCooperativeMatrixPropertiesKHR`, `vkCmdPreprocessGeneratedCommandsEXT`, `vkCmdExecuteGeneratedCommandsEXT`, `vkGetPhysicalDeviceCooperativeMatrixFlexibleDimensionsPropertiesNV`, `vkCmdSetComputeOccupancyPriorityNV`, `vkGetPhysicalDeviceCooperativeMatrixProperties2EXT`, `vkGetPhysicalDeviceInternalHandleNV`, `vkGetDeviceInternalHandleNV`, `vkGetQueueInternalHandleNV`, `vkGetCommandBufferInternalHandleNV`. Verified absence / unsupported dispatch on the released device with no implementation: every providing extension is not advertised, and the name is not dispatchable (NULL from `vkGetDeviceProcAddr` through the loader and on the ICD, and from the ICD's instance and physical-device lookups). Where a valid enable request exists it is refused with `VK_ERROR_EXTENSION_NOT_PRESENT` (attributable for isolated providers, not attributed for closure providers); 6 rows (`vkGetRefreshCycleDurationGOOGLE`, `vkCmdTraceRaysKHR`, `vkSetLocalDimmingAMD`, `vkCmdPreprocessGeneratedCommandsNV`, `vkCmdExecuteGeneratedCommandsNV`, `vkCmdBindInvocationMaskHUAWEI`) have no valid enable request on this 1.0 device and get no refusal credit. For the physical-device queries the ICD-side lookups carry the row. These commands are not implemented (ray tracing, cooperative matrix and vector, device generated commands, descriptor heaps, tessellation and representative fragment test, sample locations, display timing and local dimming, invocation mask, compute occupancy priority, internal handles); this gives no implementation, recording, execution or rendering credit. Before: 13 Blocked (stale "zero physical devices" text), 16 Unassessed; nothing stronger, so nothing kept.

`vkTrimCommandPoolKHR` (the last name of this lane) is not claimed and keeps its row.

Evidence: `./evidence.html#vulkan-unsupported-vendor-optional-51adc472`; qualification: `../tmp/qualification-queue/goal3/G01-04-unsupported-vendor-optional/`.

## Vulkan · images, format queries, image copies, samplers and image views: 22 native passes (15 newly native), 18 of them on the released driver 357, 8 blocked

Code commit: `7c3118ed2698d816fff3a7cb6313537533f84a37` · 2026-11-27T17:04:23+02:00. Approved patch SHA-256: `fb039a3c7e73e6ff7e242bf7844388bbcfa33ef319b907bb547b1775e4d779ce`. Independent review `G02-02c review` approved the exact patch.

The patch applied cleanly to current source with a three-way index application (no conflicts); the merged tree is `55c3de7246e4c1eba5ab45029773eab30c698dea`. The ICD makes `vkCreateSampler`/`vkDestroySampler` and `vkCreateBufferView`/`vkDestroyBufferView` dispatchable in every build, reports `maxSamplerAllocationCount` 4000 and `maxSamplerLodBias` 2.0, accepts a null sampler allocator, ignores a queue family list under exclusive sharing in `vkCreateImage`, no longer frees views in `vkDestroyImage`, and lets sampler and buffer-view creation skip legal input chains of structures it does not support while refusing loops. No miniport, wire or protocol change. On the merged tree the handoff build and a strict Clang `-Werror` build (external headers as system includes) had no warnings; all 17 offline Wine runs (images fixture in four profiles, objects, three dynamic-state, WDDM, direct ICD, transfer negative, SPIR-V draw, core lifetime, C6 callbacks, unsupported sweep 213/213, memory, copy compatibility) exited zero; the mixed and all-switch graphics builds had no new warning compared with the previous commit and their fixtures (including the images fixture in the graphics profile) exited zero; host `make test` passed.

Native pass (22): `vkGetPhysicalDeviceFormatProperties`, `vkGetPhysicalDeviceFormatProperties2KHR`, `vkGetPhysicalDeviceImageFormatProperties`, `vkGetPhysicalDeviceImageFormatProperties2KHR`, `vkGetPhysicalDeviceSparseImageFormatProperties`, `vkGetPhysicalDeviceSparseImageFormatProperties2KHR`, `vkCreateImage`, `vkDestroyImage`, `vkGetImageMemoryRequirements`, `vkGetImageMemoryRequirements2KHR`, `vkGetImageSparseMemoryRequirements`, `vkGetImageSparseMemoryRequirements2KHR`, `vkBindImageMemory`, `vkBindImageMemory2KHR`, `vkGetImageSubresourceLayout`, `vkCmdCopyBufferToImage`, `vkCmdCopyImageToBuffer`, `vkCmdCopyImage`, `vkCreateSampler`, `vkDestroySampler`, `vkCreateImageView`, `vkDestroyImageView`. Newly native: `vkGetPhysicalDeviceFormatProperties2KHR`, `vkGetPhysicalDeviceImageFormatProperties2KHR`, `vkGetPhysicalDeviceSparseImageFormatProperties`, `vkGetPhysicalDeviceSparseImageFormatProperties2KHR`, `vkDestroyImage`, `vkGetImageMemoryRequirements2KHR`, `vkGetImageSparseMemoryRequirements`, `vkGetImageSparseMemoryRequirements2KHR`, `vkBindImageMemory2KHR`, `vkGetImageSubresourceLayout`, `vkCmdCopyBufferToImage`, `vkCmdCopyImage`, `vkCreateSampler`, `vkDestroySampler`, `vkDestroyImageView`. Round child `vgpu-round-c02` (host edi), one locked session on 2026-11-27, candidate ICD loaded directly with `VK_LUNARG_direct_driver_loading`, test `windrivers2/tests/test_vulkan_images.cpp`. Released driver 2026.11.27.357 (queue flags 0x4): 3 runs, 4890 checks, 0 failures; signed trial miniport 2026.11.27.9073 with the internal switches (Code 0, bound SYS SHA-256 589de136 matching the signed payload, queue flags 0x5): 3 runs, 5297 checks, 0 failures. The unchanged-base ICD failed 8 and 9 checks. Copies are qualified natively for the released 128-byte packet shapes with R8 readback; other shapes offline. Queries cover the exercised formats; sparse queries cover zero results.

Trial miniport only: `vkCreateSampler`, `vkDestroySampler`, `vkCreateImageView`, `vkDestroyImageView` pass natively only on the trial miniport (host object creation; no GPU sampling exists). Sampler input-chain skipping is an offline pass.

Blocked (8): Buffer views: no texel-buffer support. Core 1.1 names: the device reports apiVersion 1.0 (the KHR aliases are Native pass): `vkCreateBufferView`, `vkDestroyBufferView`, `vkGetPhysicalDeviceFormatProperties2`, `vkGetPhysicalDeviceImageFormatProperties2`, `vkGetPhysicalDeviceSparseImageFormatProperties2`, `vkGetImageMemoryRequirements2`, `vkBindImageMemory2`, `vkGetImageSparseMemoryRequirements2`.

Other rows keep their status.

Remaining: texel buffers, Vulkan 1.1 core names, arbitrary-shape native copies on a released driver, samplers and views on a released graphics-capable miniport, maxResourceSize and mandatory format coverage.

## Vulkan · uniform buffers in graphics pipelines: 10 native passes on a c03 trial miniport (2 newly native), 1 offline pass, off by default in the released driver

Code commit: `d6898b6894dff40ea3e28b40e61c263da6aebd84` · 2026-11-27T16:53:59+02:00. Approved patch SHA-256: `a1286ae1d908a003e2d6a113555db04a32b386ba657ac728562ab80556c7b0cc`. Independent review `F01-07b review` approved the exact patch.

The patch applied cleanly to current source; the merged tree `372c9053a28c854c696fc80a92aacfb16cc55e90` equals the reviewed application to this source. Behind the internal switches `OSVGPU_INTERNAL_SPIRV_SUBMIT` and `OSVGPU_INTERNAL_VULKAN_BUFFER_COPY` (off by default) the miniport advertises a new adapter capability (capability word 2 bit 6, packet opcode 28) and the ICD accepts graphics pipelines with one descriptor set holding one nondynamic uniform buffer per shader stage. At submission each descriptor is resolved under the device lock, checked against a per-device buffer generation (so a destroyed buffer whose address is reused is refused), range-checked and pinned; the miniport builds validated constant-buffer selectors. Older and resource-free packet layouts are unchanged. On the merged tree the ICD, SYS and fixtures rebuilt in the default, mixed (SPIR-V submit only) and all-switch configurations with no new warning compared with the previous commit (ICD and fixtures clean under -Werror; the SYS keeps only the existing WDK-header and registry-string warnings); the SPIR-V draw, C6 callback, objects, WDDM transfer, both dynamic-state, core lifetime and unsupported-sweep fixtures exited zero under Wine in all three; the handoff replay, uniform submission fixture, its address-reuse control and the prerequisite-encoder control behaved as recorded, and host `make test` passed.

Native pass (10): `vkCmdBindDescriptorSets`, `vkUpdateDescriptorSets`, `vkCreateGraphicsPipelines`, `vkCmdDraw`, `vkCreateBuffer`, `vkBindBufferMemory`, `vkCreateDescriptorSetLayout`, `vkCreateDescriptorPool`, `vkAllocateDescriptorSets`, `vkCreatePipelineLayout`. Newly native (were Blocked): `vkCmdBindDescriptorSets`, `vkUpdateDescriptorSets`. Signed trial miniport 2026.11.27.9115 built from this change with both internal switches on, round child `vgpu-round-c03` on host edi, adapter Code 0, loaded SYS SHA-256 d168cd61 matching the signed manifest; the Windows Vulkan loader selected the DriverStore ICD; device 10de:26b1 reported queue family 0 flags 0x5. `test_vulkan_spirv_triangle.c` mode uniform: a fragment shader read a uniform buffer at descriptor offset 256 (green; offset 0 holds red) and both interior pixels read back opaque green, both guards opaque magenta; dynamic, indexed16-first-instance and multipass also exited 0. This is the trial miniport with internal switches, not the released driver 2026.11.27.357.

Offline pass (1): `vkUpdateDescriptorSetWithTemplateKHR`: template-written uniform descriptors go through the same write path; the offline fixture refuses a template-written descriptor and its copy after address reuse. Native template execution is not qualified.

Blocked (2): `vkCmdBindDescriptorSets2`, `vkCmdBindDescriptorSets2KHR` need the Vulkan 1.4 / `VK_KHR_maintenance6` dispatch profile, which the ICD does not expose.

`osvgpu_encode_c997_spirv_submission` and descriptor resolution/pin lifetime (accepted as Offline pass) have no catalog rows. Other rows keep their status.

Remaining: vertex-stage uniform scene, indexed uniform execution, dynamic uniform buffers, push constants, per-instance input, depth attachments, maintenance6 dispatch; enabling the capabilities in a released driver.

## Tooling · signed WDDM trial packages with a version guard; clean builder shutdown and failure recovery in `vgpu-rounds` (no Vulkan command status change)

Code commit: `0660b2e96b6be0404fc87a7ec473fe8bdca04b76` · 2026-11-27T16:34:34+02:00. Approved patch SHA-256: `70d62f5455752a8af926a1d9fe514b25471ffb64e6a5af83b4ba9cca6ac7c197`. Independent review `F05-01d review` approved the exact patch.

The patch applied cleanly to current source; the merged tree equals the reviewed tree `bf79e070122c4134e7bf1ccab380e23b1600e9a4`. Tooling only, no driver code changes. The new `make wddm-trial-package` target builds the shared signed WDDM package and checks, before catalog generation, that the staged INF `DriverVer` matches the signed SYS `FILEVERSION` in the selected package. It then writes the deferred selector, a `DRIVER-VER` receipt and `SHA256SUMS` at the media root derived from `OSVGPU_PACKAGE_DIR`. An explicit trial request rejects empty `BUILD` and package paths and paths with whitespace or quote characters. The WoW64 draft packager runs the same guard. In `vgpu_rounds.py`, the deferred install waits for a confirmed clean shutdown (active domain, successful shutdown command, verified shut-off within a bounded deadline). Trial users can request the same behavior with `child stop --require-clean`. Builder failures are retained through ledger compaction and block new builds until GC. Cleanup verifies destroy and shut-off, and GC reconciles interrupted defines. On the merged tree, 28 rounds, 16 delivery and 6 release unit tests and `make test` passed. The signed package replay built .9032 packages with the default `out/osvgpu-wddm` and a custom package beside a stale sibling. Both receipts matched the selected package exactly. Injecting the signed .357 SYS stopped the build before any catalog or receipt was written. The new `vgpu-rounds` is not yet installed on host edi.

Unchanged: no Vulkan catalog rows change.

Qualification: `../tmp/qualification-queue/goal3/F05-01d-trial-version-and-cold-install/`.

## Vulkan · render extents, indexed draws and ordered color attachments: 24 native passes on a c03 trial miniport (6 newly native), off by default in the released driver

Code commit: `b5fdcec496a9e5b9acf5d349dbc2b0c27c742dab` · 2026-11-27T16:06:04+02:00. Approved patch SHA-256: `d6afd2d0c739c829b97712eddb799128ab7eab1224f991633f6986338535d3f0`. Independent review `F01-06c review` approved the exact patch.

The patch applied cleanly to current source with a 3-way apply; all 13 changed files are byte-identical to the reviewed tree `968fe40c361cb26c65aee1fef1b743670acf2bf8`. Behind the internal switches `OSVGPU_INTERNAL_SPIRV_SUBMIT` and `OSVGPU_INTERNAL_VULKAN_BUFFER_COPY` (off by default) the ICD and miniport negotiate three new adapter capabilities (extended render extents up to 1024x1024, indexed draws, ordered color attachments) and accept dynamic viewport/scissor, indexed UINT16/UINT32 draws with a shared or separate index buffer, render pass load/store sequences and `vkCmdClearAttachments` in the resource-free graphics profile; the legacy 32x24 packet is unchanged. On the merged tree the ICD, SYS and fixtures rebuilt in the default, mixed (SPIR-V submit only) and all-switch configurations: ICD and fixtures clean under -Werror, the SYS with only the WDK-header and existing registry-string warnings that the previous commit already produces; the SPIR-V draw, C6 callback, objects, WDDM transfer, both dynamic-state, core lifetime and unsupported-sweep fixtures exited zero under Wine in all three; host `make test`, the firstInstance recorder fixture with its failing control, and the capability-bit audit passed.

Native pass (24): `vkGetPhysicalDeviceProperties`, `vkGetPhysicalDeviceFormatProperties`, `vkGetPhysicalDeviceImageFormatProperties`, `vkGetPhysicalDeviceQueueFamilyProperties`, `vkCreateImage`, `vkGetImageMemoryRequirements`, `vkBindImageMemory`, `vkCreateFramebuffer`, `vkCmdBeginRenderPass`, `vkCmdEndRenderPass`, `vkCreateGraphicsPipelines`, `vkCmdBindPipeline`, `vkCmdDraw`, `vkCmdSetViewport`, `vkCmdSetScissor`, `vkCreateBuffer`, `vkBindBufferMemory`, `vkCmdBindVertexBuffers`, `vkCmdBindIndexBuffer`, `vkCmdDrawIndexed`, `vkCmdClearAttachments`, `vkQueueSubmit`, `vkWaitForFences`, `vkCmdCopyImageToBuffer`. Newly native (were Blocked): `vkGetImageMemoryRequirements`, `vkCmdSetViewport`, `vkCmdSetScissor`, `vkCmdBindIndexBuffer`, `vkCmdDrawIndexed`, `vkCmdClearAttachments`. Signed trial miniport 2026.11.27.9064 built from this change with both internal switches on, round child `vgpu-round-c03` on host edi, adapter Code 0, loaded SYS SHA-256 9f3b69bd matching the signed media; the Windows Vulkan loader selected the DriverStore ICD; device 10de:26b1 reported queue family 0 flags 0x5. `test_vulkan_spirv_triangle.c` ran 15 modes, all exit 0: twelve checked pixel readback (static and dynamic viewport/scissor, odd 257x129 and full 1024x1024 targets, UINT16/UINT32 and shared-buffer indexed draws, firstInstance=1, multipass CLEAR/STORE then LOAD/STORE with two cleared rectangles) and three checked the intended recording failure (short vertex buffer, stale viewport, stale scissor). This is the trial miniport with internal switches, not the released driver 2026.11.27.357, which keeps the capabilities off. One resource-free profile, not conformance.

Unchanged: `vkCreateCommandPool`, `vkDestroyCommandPool`, `vkResetCommandPool`, `vkAllocateCommandBuffers`, `vkFreeCommandBuffers`, `vkBeginCommandBuffer`, `vkEndCommandBuffer`, `vkResetCommandBuffer`, `vkCmdExecuteCommands` were re-confirmed by the offline core lifetime fixture and keep their earlier `Native pass`. `DxgkDdiRender`, `DxgkDdiSubmitCommand`, `osvgpu_encode_c997_spirv_submission` (miniport callbacks and the packet encoder, accepted as Offline pass) have no catalog rows. Other rows keep their status.

Remaining: per-instance data, descriptors and shader resources in graphics pipelines, depth/stencil, indirect draws; enabling the capabilities in a released driver.

## Vulkan · unsupported vendor-extension commands: 52 NVX, AMD, NV, QCOM, HUAWEI, ARM and VALVE commands verified absent on c04

Code commit: `bc8fe8b48966fffa875c8efb6d51aee748de90ad` · 2026-11-27T15:54:57+02:00. Approved patch SHA-256: `d5e08d1354a8b9c961d7dfcf720e60675864663d2dacf95c77b2c389791621f3`. Independent review `G04-02 independent review` approved the exact patch.

The patch applied cleanly to current source with a 3-way apply; both changed files are byte-identical to the reviewed tree `704168555d45e0722a19fde44e22f09e15c0595e` (merged tree `69f032a5c6185bccbe3cc8453b7f9a96f4e7530d`, which also holds the later compiler commits). Tests only, no driver code changes: 52 names are appended to `tests/vulkan_unsupported_commands.txt` under the lane G04 heading and the table is regenerated with the unchanged generator (the sweep now holds 213 commands, 23 providers for the new rows). On the merged tree the table check passed, the build with -Werror was clean, the unsupported fixture passed under Wine on the shared read-only base (213/213, checks=1593 failures=0, robustness 15/0), and all eight mutant ICD fixtures (expose through each lookup, advertise or accept the providers, advertise either provider of the nine dual-provider rows) exited 1 with exactly the row failures recorded in the handoff.

Round child `vgpu-round-c04` on host edi, released miniport 2026.11.27.357, device 10de:26b1 (API 1.0, one transfer-only queue family), loader (`vulkan-1.dll` 1.3.300, exclusive direct driver loading) and direct ICD paths, three runs: `test_vulkan_unsupported` 213/213 on both paths, checks=2547 failures=0, robustness 30/0. The same eight mutant ICDs all failed natively.

Native pass, unsupported dispatch only (52): `vkGetDeviceCombinedImageSamplerIndexNVX`, `vkCmdDrawIndirectCountAMD`, `vkCmdDrawIndexedIndirectCountAMD`, `vkGetShaderInfoAMD`, `vkCmdSetViewportWScalingNV`, `vkCmdBeginGpaSampleAMD`, `vkCmdEndGpaSampleAMD`, `vkCmdBindShadingRateImageNV`, `vkCmdSetViewportShadingRatePaletteNV`, `vkCmdSetCoarseSampleOrderNV`, `vkCmdDrawMeshTasksNV`, `vkCmdDrawMeshTasksIndirectNV`, `vkCmdDrawMeshTasksIndirectCountNV`, `vkCmdSetExclusiveScissorEnableNV`, `vkCmdSetExclusiveScissorNV`, `vkGetPhysicalDeviceSupportedFramebufferMixedSamplesCombinationsNV`, `vkCmdBindPipelineShaderGroupNV`, `vkCreateIndirectCommandsLayoutNV`, `vkDestroyIndirectCommandsLayoutNV`, `vkCmdDispatchTileQCOM`, `vkCmdSetFragmentShadingRateEnumNV`, `vkGetDeviceSubpassShadingMaxWorkgroupSizeHUAWEI`, `vkCmdSubpassShadingHUAWEI`, `vkCmdDrawClusterHUAWEI`, `vkCmdDrawClusterIndirectHUAWEI`, `vkCmdSetDispatchParametersARM`, `vkGetDescriptorSetLayoutHostMappingInfoVALVE`, `vkGetDescriptorSetHostMappingVALVE`, `vkCmdCopyMemoryIndirectNV`, `vkCmdCopyMemoryToImageIndirectNV`, `vkCmdDecompressMemoryIndirectCountNV`, `vkGetPipelineIndirectMemoryRequirementsNV`, `vkCmdUpdatePipelineIndirectBufferNV`, `vkGetPipelineIndirectDeviceAddressNV`, `vkCmdSetViewportWScalingEnableNV`, `vkCmdSetViewportSwizzleNV`, `vkCmdSetCoverageToColorEnableNV`, `vkCmdSetCoverageToColorLocationNV`, `vkCmdSetCoverageModulationModeNV`, `vkCmdSetCoverageModulationTableEnableNV`, `vkCmdSetCoverageModulationTableNV`, `vkCmdSetShadingRateImageEnableNV`, `vkCmdSetCoverageReductionModeNV`, `vkGetFramebufferTilePropertiesQCOM`, `vkGetDynamicRenderingTilePropertiesQCOM`, `vkEnumeratePhysicalDeviceShaderInstrumentationMetricsARM`, `vkCreateShaderInstrumentationARM`, `vkDestroyShaderInstrumentationARM`, `vkCmdBeginShaderInstrumentationARM`, `vkCmdEndShaderInstrumentationARM`, `vkGetShaderInstrumentationValuesARM`, `vkClearShaderInstrumentationMetricsARM`. Verified absence on the released device: every providing extension is not advertised, and the name is not dispatchable (NULL from `vkGetDeviceProcAddr` through the loader and on the ICD, and from the ICD's instance and physical-device lookups). Where a valid enable request exists it is refused with `VK_ERROR_EXTENSION_NOT_PRESENT` (28 rows attributable, 9 dual-provider rows attributable for `VK_EXT_extended_dynamic_state3`, 9 closure rows not attributed); 6 rows (`VK_NV_device_generated_commands` and `..._compute`) have no valid request on a 1.0 device and get no refusal credit. These commands are not implemented; this gives no implementation, recording, execution or rendering credit. `vkCmdDrawIndirectCountAMD` and `vkCmdDrawIndexedIndirectCountAMD` alias core 1.2 indirect-count draws, which are not implemented; their rows say nothing about that functionality. The ICD source names the `VK_EXT_extended_dynamic_state3` name macro only in code built for the dynamic-state fixtures, not the released ICD.

Evidence: `./evidence.html#vulkan-unsupported-vendor-extensions-bc8fe8b4`; qualification: `../tmp/qualification-queue/goal3/G04-02-unsupported-vendor-extensions/`.

## Compiler · SPIR-V front end: graphics resources, fragment sampling and compute resource profile (enabling work, no Vulkan command status change)

Code commit: `258e1e908d0236cb1f318815dddee310370e14b0` · 2026-11-27T15:41:33+02:00. Approved patch SHA-256: `a2d770da0eff3c977ea9b3a8c6164dc672262de1c86671d2e368b8c5eebb56ff`. Independent review `F06-03b review` approved the exact patch; it is one cumulative patch that supersedes F06-01, F06-02 and F06-03.

The patch applied cleanly to current source; the merged tree equals the reviewed tree `5d2df27e892b8db8f547a29f68bde7c0e1f97e3b`. Compiler only, no ICD or miniport changes. Three new compiler exports: `osvgpu_compiler_compile_spirv_graphics_resources` (export 9: stage descriptor coordinates, UBO and push-constant ranges, CBUF usage, matrix and generic vertex inputs, draw IDs), `osvgpu_compiler_compile_spirv_graphics_sampled` (export 10: combined and separate image/sampler descriptors with image and sampler usage masks for TIC entries 128 + slot and TSC entries 16 + slot, encoded texture instructions) and `osvgpu_compiler_compile_spirv_compute_profile` (export 11: compute CB0 layout, UBO and push slots, storage-buffer access directions, fixed ranges and dynamic strides, for StorageBuffer and Uniform/BufferBlock storage). Duplicate type declarations of the admitted image, sampler, sampled-image, matrix, integer and vector shapes are rejected. The compute ABI and kernel admission contract are documented in `windrivers2/notes/spirv-compute-profile.md`. On the merged tree the offline replay passed with zero compiler warnings (-Werror): all fixtures passed spirv-val; `check`, `pipeline` (including the C997 packet replay), `graphics-resources`, `graphics-sampled`, `compute` and `compute-resources` (both storage fixtures, 15 rejection mutations each) passed under Wine on the shared read-only base; the legacy compute image is unchanged (80 bytes, 24 GPRs, SHA-256 `17105169d3dc1383e9a4261f43ededc230fa3f75b8c6120e5dceb739649fa4c3`); the ICD cross-built and `test_shader` and `test_draw` passed. The review also found `make win` warning-free with an unchanged handshake executable.

Unblocks: the compiler side of graphics pipelines with uniform buffers, push constants, vertex inputs and sampled textures, and of compute pipelines with storage buffers (`vkCreateGraphicsPipelines`, `vkCreateComputePipelines`, descriptor-set binding and `vkCmdDispatch`/draw work with resources). Still open: miniport structural admission of the emitted code, ICD integration and hardware execution; multiple fragment colour outputs, FragCoord and OpKill. No Vulkan catalog command is claimed and no `vk*` row status changes.

Qualification: `../tmp/qualification-queue/goal3/F06-03b-spirv-compute-resources/`.

## Vulkan · unsupported memory, buffer and image commands: 45 extension commands verified absent on c02, 14 core 1.1-1.4 names blocked

Code commit: `015a1e347b7e0d01bd8aad52665074ffa650a2b3` · 2026-11-27T15:22:34+02:00. Approved patch SHA-256: `444fdad397fbffab8397cabffe189fccb922ed48879f9d90ddeb5dfd515a675c`. Independent review `G02-03 independent review` approved the exact patch.

The patch applied cleanly to current source with a 3-way apply; the merged tree equals the reviewed tree `0a9562bce3fc919e851071861ec00fd8277e6722`. Tests only, no driver code changes: 59 names are appended to `tests/vulkan_unsupported_commands.txt` and the table is regenerated with the unchanged generator (the sweep now holds 161 commands). `tests/test_vulkan_unsupported.cpp` now lets instance-extension providers decide their rows, enables only advertised instance dependencies, and counts enable requests that cannot be valid on a 1.0 device as robustness checks without refusal credit. On the merged tree the table check passed, the build with -Werror was clean, the unsupported fixture passed under Wine on the shared read-only base (161/161, checks=1203 failures=0, robustness 14/0), and all eight mutant ICD fixtures (expose through each lookup, advertise or accept the providers) exited 1 with the expected row failures.

Round child `vgpu-round-c02` on host edi, released miniport 2026.11.27.357, device 10de:26b1 (API 1.0, one transfer-only queue family), loader (`vulkan-1.dll` 1.3.300, exclusive direct driver loading) and direct ICD paths, three runs: `test_vulkan_unsupported` 161/161 on both paths, checks=1923 failures=0, robustness 28/0. The same eight mutant ICDs all failed natively.

Native pass, unsupported dispatch only (45): `vkGetImageViewHandleNVX`, `vkGetImageViewHandle64NVX`, `vkGetImageViewAddressNVX`, `vkGetPhysicalDeviceExternalImageFormatPropertiesNV`, `vkGetDeviceGroupPeerMemoryFeaturesKHR`, `vkGetPhysicalDeviceExternalBufferPropertiesKHR`, `vkGetMemoryFdKHR`, `vkGetMemoryFdPropertiesKHR`, `vkCmdCopyGpaSessionResultsAMD`, `vkCmdInitializeGraphScratchMemoryAMDX`, `vkGetImageOpaqueCaptureDataEXT`, `vkGetMemoryHostPointerPropertiesEXT`, `vkCmdWriteBufferMarkerAMD`, `vkCmdWriteBufferMarker2AMD`, `vkGetBufferDeviceAddressEXT`, `vkGetBufferDeviceAddressKHR`, `vkGetBufferOpaqueCaptureAddressKHR`, `vkGetDeviceMemoryOpaqueCaptureAddressKHR`, `vkCopyMemoryToImageEXT`, `vkCopyImageToMemoryEXT`, `vkCopyImageToImageEXT`, `vkTransitionImageLayoutEXT`, `vkGetImageSubresourceLayout2EXT`, `vkGetGeneratedCommandsMemoryRequirementsNV`, `vkCmdBeginPerTileExecutionQCOM`, `vkCmdEndPerTileExecutionQCOM`, `vkCmdCopyMemoryKHR`, `vkCmdCopyMemoryToImageKHR`, `vkCmdCopyImageToMemoryKHR`, `vkCmdUpdateMemoryKHR`, `vkCmdFillMemoryKHR`, `vkCmdCopyQueryPoolResultsToMemoryKHR`, `vkCmdWriteMarkerToMemoryAMD`, `vkGetMemoryRemoteAddressNV`, `vkSetDeviceMemoryPriorityEXT`, `vkGetDeviceBufferMemoryRequirementsKHR`, `vkGetDeviceImageMemoryRequirementsKHR`, `vkGetDeviceImageSparseMemoryRequirementsKHR`, `vkCmdDecompressMemoryNV`, `vkGetDeviceImageSubresourceLayoutKHR`, `vkGetImageSubresourceLayout2KHR`, `vkCmdBindTileMemoryQCOM`, `vkCmdDecompressMemoryEXT`, `vkGetGeneratedCommandsMemoryRequirementsEXT`, `vkCmdBeginCustomResolveEXT`. Verified absence on the released device: every providing extension is not advertised, and the name is not dispatchable (NULL from `vkGetDeviceProcAddr` through the loader and on the ICD, and from the ICD's instance and physical-device lookups). Where a valid enable request exists it is refused with `VK_ERROR_EXTENSION_NOT_PRESENT`; 11 rows have no valid request on a 1.0 device and get no refusal credit. These commands are not implemented; this gives no implementation, recording, execution or rendering credit.

Blocked (14): `vkGetDeviceGroupPeerMemoryFeatures`, `vkGetPhysicalDeviceExternalBufferProperties`, `vkGetBufferDeviceAddress`, `vkGetBufferOpaqueCaptureAddress`, `vkGetDeviceMemoryOpaqueCaptureAddress`, `vkGetDeviceBufferMemoryRequirements`, `vkGetDeviceImageMemoryRequirements`, `vkGetDeviceImageSparseMemoryRequirements`, `vkGetDeviceImageSubresourceLayout`, `vkGetImageSubresourceLayout2`, `vkCopyMemoryToImage`, `vkCopyImageToMemory`, `vkCopyImageToImage`, `vkTransitionImageLayout`. Core 1.1-1.4 commands; blocker: device API version is 1.0. Natively, `vkGetDeviceProcAddr` and the ICD's instance and physical-device lookups return NULL for each, as required for a 1.0 device; no implementation is claimed.

Evidence: `./evidence.html#vulkan-unsupported-memory-image-015a1e34`; qualification: `../tmp/qualification-queue/goal3/G02-03-unsupported-memory-image/`.

## Vulkan · unsupported-command sweep: 95 extension commands verified absent on c03, vkCmdPipelineBarrier and vkCmdExecuteCommands native on the transfer queue, 7 core 1.1-1.4 names blocked

Code commit: `2d4dde9b80ca20f28a93a4ccb481ea4330a3c134` · 2026-11-27T14:56:38+02:00. Approved patch SHA-256: `910502173bf587752d183d788980538216b464ba1521c69b85d8e40e83ec65ef`. Independent review `G03-04b independent re-review` approved the exact patch; it supersedes the rejected G03-04.

The patch applied cleanly to current source with a 3-way apply; the merged change equals the reviewed tree `e084127bcafc9d62841fbe7bb49d3e47901bfd40` (same patch-id). No driver code changes. It adds `tools/gen_vulkan_unsupported.py` (reads `vk.xml` and a list of 102 names and writes the command table with every providing extension, its dependency set and core version; `make vulkan-unsupported-table-check` compares the committed table), `tests/test_vulkan_unsupported.cpp` and `tests/test_vulkan_transfer_commands.cpp`, and Makefile targets. On the merged tree the table check passed and the unsupported fixture (102/102, checks=796 failures=0), both dynamic-state fixtures and the stock one, the objects fixture, `test_vulkan_wddm.exe`, the SPIR-V draw fixture, the direct ICD replay and the transfer negative control rebuilt with -Werror and exited zero under Wine on the shared read-only base.

Round child `vgpu-round-c03` on host edi, released miniport 2026.11.27.357, device 10de:26b1 (API 1.0, one transfer-only queue family), loader (`vulkan-1.dll` 1.3.300, exclusive direct driver loading) and direct ICD paths: `test_vulkan_unsupported` 102/102 on both paths, checks=1286 failures=0.

Native pass, unsupported dispatch only (95): `vkCmdBindTransformFeedbackBuffersEXT`, `vkCmdBeginTransformFeedbackEXT`, `vkCmdEndTransformFeedbackEXT`, `vkCmdDrawIndirectByteCountEXT`, `vkCmdDispatchBaseKHR`, `vkCmdBeginConditionalRenderingEXT`, `vkCmdEndConditionalRenderingEXT`, `vkCmdSetDiscardRectangleEXT`, `vkCmdSetDiscardRectangleEnableEXT`, `vkCmdSetDiscardRectangleModeEXT`, `vkCreateExecutionGraphPipelinesAMDX`, `vkGetExecutionGraphPipelineScratchSizeAMDX`, `vkGetExecutionGraphPipelineNodeIndexAMDX`, `vkCmdDispatchGraphAMDX`, `vkCmdDispatchGraphIndirectAMDX`, `vkCmdDispatchGraphIndirectCountAMDX`, `vkWriteSamplerDescriptorsEXT`, `vkWriteResourceDescriptorsEXT`, `vkCmdBindSamplerHeapEXT`, `vkGetPhysicalDeviceDescriptorSizeEXT`, `vkCmdSetSampleLocationsEXT`, `vkCmdTraceRaysIndirectKHR`, `vkCreateSamplerYcbcrConversionKHR`, `vkDestroySamplerYcbcrConversionKHR`, `vkCmdDrawIndirectCountKHR`, `vkCmdDrawIndexedIndirectCountKHR`, `vkGetPhysicalDeviceFragmentShadingRatesKHR`, `vkCmdSetFragmentShadingRateKHR`, `vkCmdSetRenderingAttachmentLocationsKHR`, `vkCmdSetRenderingInputAttachmentIndicesKHR`, `vkCmdSetLineStippleEXT`, `vkGetPipelineExecutablePropertiesKHR`, `vkGetPipelineExecutableStatisticsKHR`, `vkGetPipelineExecutableInternalRepresentationsKHR`, `vkCmdSetDepthBias2EXT`, `vkCmdPipelineBarrier2KHR`, `vkGetDescriptorSetLayoutSizeEXT`, `vkGetDescriptorSetLayoutBindingOffsetEXT`, `vkGetDescriptorEXT`, `vkCmdBindDescriptorBuffersEXT`, `vkCmdSetDescriptorBufferOffsetsEXT`, `vkCmdBindDescriptorBufferEmbeddedSamplersEXT`, `vkGetBufferOpaqueCaptureDescriptorDataEXT`, `vkGetImageOpaqueCaptureDescriptorDataEXT`, `vkGetImageViewOpaqueCaptureDescriptorDataEXT`, `vkGetSamplerOpaqueCaptureDescriptorDataEXT`, `vkCmdBindIndexBuffer3KHR`, `vkCmdBindVertexBuffers3KHR`, `vkCmdDrawIndirect2KHR`, `vkCmdDrawIndexedIndirect2KHR`, `vkCmdDispatchIndirect2KHR`, `vkCmdDrawIndirectCount2KHR`, `vkCmdDrawIndexedIndirectCount2KHR`, `vkCmdBeginConditionalRendering2EXT`, `vkCmdBindTransformFeedbackBuffers2EXT`, `vkCmdBeginTransformFeedback2EXT`, `vkCmdEndTransformFeedback2EXT`, `vkCmdDrawIndirectByteCount2EXT`, `vkCmdDrawMeshTasksIndirect2EXT`, `vkCmdDrawMeshTasksIndirectCount2EXT`, `vkCmdDrawMeshTasksEXT`, `vkCmdDrawMeshTasksIndirectEXT`, `vkCmdDrawMeshTasksIndirectCountEXT`, `vkCmdSetVertexInputEXT`, `vkGetPipelinePropertiesEXT`, `vkCmdSetColorWriteEnableEXT`, `vkCmdTraceRaysIndirect2KHR`, `vkCmdDrawMultiEXT`, `vkCmdDrawMultiIndexedEXT`, `vkGetShaderModuleIdentifierEXT`, `vkGetShaderModuleCreateInfoIdentifierEXT`, `vkGetRenderingAreaGranularityKHR`, `vkCreateShadersEXT`, `vkDestroyShaderEXT`, `vkGetShaderBinaryDataEXT`, `vkCmdBindShadersEXT`, `vkCmdSetDepthClampRangeEXT`, `vkGetPipelineKeyKHR`, `vkReleaseCapturedPipelineDataKHR`, `vkCmdSetAttachmentFeedbackLoopEnableEXT`, `vkCmdSetLineStippleKHR`, `vkCmdSetDescriptorBufferOffsets2EXT`, `vkCmdBindDescriptorBufferEmbeddedSamplers2EXT`, `vkCmdCopyMemoryIndirectKHR`, `vkCmdCopyMemoryToImageIndirectKHR`, `vkCmdDecompressMemoryIndirectCountEXT`, `vkCreateIndirectCommandsLayoutEXT`, `vkDestroyIndirectCommandsLayoutEXT`, `vkCreateIndirectExecutionSetEXT`, `vkDestroyIndirectExecutionSetEXT`, `vkUpdateIndirectExecutionSetPipelineEXT`, `vkUpdateIndirectExecutionSetShaderEXT`, `vkCmdEndRendering2EXT`, `vkCmdEndRendering2KHR`, `vkCmdSetPrimitiveRestartIndexEXT`. Verified absence on the released device: every providing extension is not advertised, enabling it is refused (`VK_ERROR_EXTENSION_NOT_PRESENT`, with a created dependency-only control device), and the name is not dispatchable (NULL from `vkGetDeviceProcAddr` through the loader and on the ICD, and from the ICD's instance and physical-device lookups). These commands are not implemented; this gives no implementation, recording, execution or rendering credit.

Native pass (2): `vkCmdPipelineBarrier`, `vkCmdExecuteCommands`. `test_vulkan_transfer_commands`, 8 sections on each path: `vkCmdExecuteCommands` with secondaries doing real 4 KiB copies (order, resubmission, reversed array, two calls, re-recorded secondary, byte-exact); `vkCmdPipelineBarrier` with image layout transitions across commands and submissions and in a secondary, plus buffer and global barriers (accepted; ordering is not falsifiable because transfers run serially). Mutant ICDs fail each section.

Blocked (7): `vkCreateSamplerYcbcrConversion`, `vkDestroySamplerYcbcrConversion`, `vkCmdPipelineBarrier2`, `vkCmdSetLineStipple`, `vkGetRenderingAreaGranularity`, `vkCmdSetRenderingAttachmentLocations`, `vkCmdSetRenderingInputAttachmentIndices`. Core 1.1-1.4 commands; the device reports Vulkan 1.0. Natively, `vkGetDeviceProcAddr` and the ICD's instance and physical-device lookups return NULL for each, as required for a 1.0 device; no implementation is claimed.

Evidence: `./evidence.html#vulkan-unsupported-sweep-2d4dde9b`; qualification: `../tmp/qualification-queue/goal3/G03-04b-unsupported-sweep/`.

## Vulkan · device memory, buffers and buffer transfers: 19 native passes on a c02 trial miniport, plus a fix for the 2D byte-copy hang

Code commit: `5a58ec0eba596519caf1b66cebab309dfa844ba0` · 2026-11-27T14:46:29+02:00. Approved patch SHA-256: `3ec21acc217802e104848e9929b3bc7476758fb19decc9b4007aa76516f0c84e`. Independent review `G02-01b review` approved the exact patch; it supersedes the rejected G02-01.

The patch applied cleanly to current source with a 3-way apply and the merged tree equals the reviewed tree `7c3c9d61eccc64b0dc68b3fa54c15d56bd516da3`. Miniport and wire-encoder fix: 2D-engine byte copies now keep both surface bases and pitches on a 128-byte grid inside their views; a request above 65280 bytes is split into two rectangles (the 65472-byte protocol limit is kept), and the miniport accepts 49- or 98-dword copy records. The miniport advertises the fix with `OSVGPU_UMD_ADAPTER_BUFFER_COPY_PITCH128`; without it the ICD sends only packets whose geometry is the same on the released miniport and fails the others with `VK_ERROR_DEVICE_LOST`. ICD: `DEVICE_LOCAL` on the single heap and type, `VK_KHR_map_memory2`, `vkGetDeviceMemoryCommitment`, `VK_WHOLE_SIZE` flush and invalidate to the end of the mapping, unknown `pNext` skipped in allocation and buffer creation. On the merged tree `make test` (including the encoder boundary test, 504,332 cases), the memory, copy-compatibility (new ICD on the 357 model), objects, both dynamic-state, core-lifetime, core-basics, WDDM, ICD, transfer-qualification, SPIR-V draw, C6 callback and stop fixtures passed under Wine; the C6 callback test also passed with `OSVGPU_INTERNAL_SPIRV_SUBMIT=1`; the older ICD from the base commit passed its transfer sections on the new miniport model.

**The released driver 2026.11.27.357 still has the copy defect** (2D byte copies with a 64-byte surface pitch hang the engine and stop the guest) until a new driver version is released from this commit; until then this ICD on 357 refuses unsafe copies and all 4-byte fills and updates with `VK_ERROR_DEVICE_LOST`. The round base must be rebuilt with that release before other lanes can run small transfers natively.

Native pass (19): `vkGetPhysicalDeviceMemoryProperties`, `vkGetPhysicalDeviceMemoryProperties2KHR`, `vkAllocateMemory`, `vkFreeMemory`, `vkMapMemory`, `vkUnmapMemory`, `vkFlushMappedMemoryRanges`, `vkInvalidateMappedMemoryRanges`, `vkMapMemory2KHR`, `vkUnmapMemory2KHR`, `vkCreateBuffer`, `vkDestroyBuffer`, `vkGetBufferMemoryRequirements`, `vkGetBufferMemoryRequirements2KHR`, `vkBindBufferMemory`, `vkBindBufferMemory2KHR`, `vkCmdCopyBuffer`, `vkCmdFillBuffer`, `vkCmdUpdateBuffer`. Trial miniport 2026.11.27.9052 built from this change (default flags, transfer-only), round child `vgpu-round-c02` on host edi, Code 0, bound SYS matching the signed package; Khronos Windows loader with direct driver loading (registry-manifest enumeration also passed); device 10de:26b1. `test_vulkan_memory.cpp` ran three times with 2571 valid-usage checks and 0 failures, byte-exact readback after a TRANSFER->HOST barrier, including 269 boundary submissions per run and 24 single-copy probes covering the shapes that hung the released driver. The base ICD also passed its transfer probes on the trial miniport. On stock 357 this ICD passed 10 admitted probes and refused 5 off-grid shapes with device lost, guest healthy. No TDR, bugcheck or host Xid. The native results qualify the transfer-only trial; graphics-enabled miniport and Direct3D regression results are offline.

Blocked (1): `vkGetDeviceMemoryCommitment`: implemented and dispatched, but no valid call exists because no memory type is lazily allocated (VUID-00690).

Remaining: release a driver with the copy fix and rebuild the round base; TDR recovery after a faulted 2D channel; core 1.1+ names (API 1.0); blit, resolve and colour clear need a graphics or compute queue in the shipped build.

## Vulkan · graphics queue and static SPIR-V triangle: 21 native passes on a c03 trial miniport, off by default in the released driver

Code commit: `e8c0090dff33087f9cc918e4c8f062c5e979ce88` · 2026-11-27T13:59:14+02:00. Approved patch SHA-256: `2abed0703de9fd90a80ed0fd4da4a1291758c3676838546e498b3fd00092d0cc`. Independent review `F01-03d review` approved the exact patch.

The patch applied cleanly to current source with a 3-way apply and the merged tree equals the reviewed tree `8f3f40ffbd0161c59a1b05ea0369a4465d39c878`. When the miniport reports the private SPIR-V submit capability, the ICD exposes queue family 0 as GRAPHICS|TRANSFER and accepts one fixed graphics profile (32x24 linear RGBA8 attachment, one float4 vertex attribute, paired SPIR-V shaders, static viewport and scissor, one non-indexed draw, image-to-buffer readback); the physical-device limits describe that subset. The miniport decodes and dispatches the SPIR-V draw packet behind `OSVGPU_INTERNAL_SPIRV_SUBMIT` (off by default). On the merged tree the SPIR-V draw, C6 callback, objects, WDDM transfer, both dynamic-state and core lifetime fixtures exited zero under Wine in the default build and with both internal switches on, the SPIR-V-only C6 build passed, and host `make test` passed.

Native pass (21): `vkGetPhysicalDeviceProperties`, `vkGetPhysicalDeviceFormatProperties`, `vkGetPhysicalDeviceImageFormatProperties`, `vkGetPhysicalDeviceQueueFamilyProperties`, `vkCreateImage`, `vkBindImageMemory`, `vkCreateImageView`, `vkBindBufferMemory`, `vkCreateRenderPass`, `vkDestroyRenderPass`, `vkCreateFramebuffer`, `vkCreateGraphicsPipelines`, `vkDestroyPipeline`, `vkCmdBindPipeline`, `vkCmdBeginRenderPass`, `vkCmdEndRenderPass`, `vkCmdBindVertexBuffers`, `vkCmdDraw`, `vkQueueSubmit`, `vkWaitForFences`, `vkCmdCopyImageToBuffer`. Trial miniport 2026.11.27.9048 built from this change with `OSVGPU_INTERNAL_SPIRV_SUBMIT=1` and `OSVGPU_INTERNAL_VULKAN_BUFFER_COPY=1`, round child `vgpu-round-c03` on host edi, adapter Code 0, bound SYS matching the signed payload; the Windows Vulkan loader selected the DriverStore ICD; device 10de:26b1 reported queue family 0 flags 0x5. `test_vulkan_spirv_triangle.c` drew a static 32x24 RGBA8 triangle and read it back: inside (18,7) = 48,0,64,255; clear and clipped samples = 255,0,255,255; exit 0. This is one fixed profile, not conformance. The released driver 2026.11.27.357 does not expose the graphics queue (the capability is off by default). Many reported limits are deliberately below the Vulkan core minimums for this subset. The combined host-journal claim was struck by review.

Offline pass (2): `vkDestroyFramebuffer`: objects fixture; `vkCmdExecuteCommands`: core lifetime fixture (8 threads x 400 rounds, 0 errors). Both under Wine with mocked WDDM callbacks.

Unchanged: `vkCreateCommandPool`, `vkDestroyCommandPool`, `vkResetCommandPool`, `vkAllocateCommandBuffers`, `vkFreeCommandBuffers`, `vkBeginCommandBuffer`, `vkEndCommandBuffer`, `vkResetCommandBuffer` were re-confirmed offline by the core lifetime fixture and keep their earlier `Native pass` (released driver, c01). `DxgkDdiRender`, `DxgkDdiSubmitCommand`, `osvgpu_submit_wddm_spirv_draw`, `osvgpu_create_wddm_shader_image`, `osvgpu_create_wddm_rgba8_attachment` (miniport callbacks and private ICD helpers, accepted as Offline pass by the review) have no catalog rows. Rows blocked on the missing graphics queue that the review did not list keep their status.

Checkpoint rows "Loader and instance negotiation", "Public logical device" and "Private SPIR-V draw and copy" now describe the enumerated device and the off-by-default graphics queue; their statuses are unchanged.

Remaining: generalized extents, dynamic viewport/scissor, wider and indexed draws, graphics descriptor sets and push constants, depth/stencil and more load/store operations; enabling the capability in a released driver; the compute queue.

## Vulkan · core lifecycle basics: 35 native passes on c01, idle waits offline, features and events blocked

Code commit: `8f51f3197060fe51885bd4483c7d327048adee0b` · 2026-11-27T13:37:46+02:00. Approved patch SHA-256: `dc0ba04b8233297d1718f512dac3e2191a2ec524e3ea44b7450cfdfa12d9c167`. Independent review `G01-01c independent re-review` approved the exact patch.

The patch applied cleanly to current source with a 3-way apply and the merged tree equals the reviewed tree `84a69d101359a6e020fff5c9d70eccbb97aa71be` (the handoff is G01-01b rebased onto the dynamic-state commit with one resolved hunk in `free_recorded_commands`). It adds a per-device command pool registry lock covering the pool list, buffer lists, debug-utils ownership lookups and the cross-pool invalidation scan; per-primary execute records withdrawn under the lock before recorded commands are freed; atomic command buffer state with compare-exchange transitions; and the loader test `test_vulkan_core_basics.cpp` and the fixture stress test `test_vulkan_core_lifetime.cpp`. On the merged tree the three lifetime runs (203 checks each, 0 failures), basics offline, `test_vulkan_wddm.exe`, the direct ICD replay, the transfer negative control, the objects fixture, the SPIR-V draw fixture and the dyn-stock (9/39), dyn-ext10 (45/121) and dyn-ext13 (59/147) dynamic-state fixtures rebuilt with `-Werror` and exited zero under Wine. The rebuilt guest test executable equals the one run natively (`5dda33e5`).

Native pass (35): `vkCreateInstance`, `vkDestroyInstance`, `vkEnumeratePhysicalDevices`, `vkGetPhysicalDeviceProperties`, `vkGetPhysicalDeviceQueueFamilyProperties`, `vkGetInstanceProcAddr`, `vkGetDeviceProcAddr`, `vkCreateDevice`, `vkDestroyDevice`, `vkEnumerateInstanceExtensionProperties`, `vkEnumerateDeviceExtensionProperties`, `vkEnumerateInstanceLayerProperties`, `vkEnumerateDeviceLayerProperties`, `vkEnumerateInstanceVersion`, `vkGetDeviceQueue`, `vkQueueSubmit`, `vkCreateFence`, `vkDestroyFence`, `vkResetFences`, `vkGetFenceStatus`, `vkWaitForFences`, `vkCreateSemaphore`, `vkDestroySemaphore`, `vkCreateCommandPool`, `vkDestroyCommandPool`, `vkResetCommandPool`, `vkAllocateCommandBuffers`, `vkFreeCommandBuffers`, `vkBeginCommandBuffer`, `vkEndCommandBuffer`, `vkResetCommandBuffer`, `vkGetPhysicalDeviceProperties2KHR`, `vkGetPhysicalDeviceQueueFamilyProperties2KHR`, `vkEnumeratePhysicalDeviceGroupsKHR`, `vkGetPhysicalDeviceToolPropertiesEXT`. On round child `vgpu-round-c01` (host edi), Windows 11 with the released 2026.11.27.357 miniport, device 10de:26b1 (API 1.0, one transfer-only queue family), the ICD from this commit's tree (`f53f2ecd`) loaded through the guest's Vulkan loader (`vulkan-1.dll` 1.3.300.0, direct driver loading, SYSTEM): 40 command rows, 0 failures, exit 0; 3,200 unrelated and 3,200 dependent primaries, 24 reset handoffs, 0 freed-memory reads, 128 of 128 submit rounds, 24 of 24 device cycles; 0 GPU or bugcheck events, adapter Code 0 afterwards, no host Xid line. The passes cover the individual behaviours listed in each row, not conformance; property queries cover selected fields only; copies stay at 4 KiB from offset 0 (larger or offset copies hang the GPU, F04); vkGetDeviceQueue2 is returned on the 1.0 device. Byte reproduction of the guest ICD was not independently verified.

Offline pass (2): `vkQueueWaitIdle`, `vkDeviceWaitIdle`. Pending-work blocking is verified by the WDDM lifetime fixture under Wine; the native calls only exercised an already-idle queue.

Blocked (7): `vkGetPhysicalDeviceFeatures`, `vkGetPhysicalDeviceFeatures2KHR`: mandatory robustBufferAccess is still reported FALSE (no shader execution path with bounds-checked buffer access). `vkCreateEvent`, `vkDestroyEvent`, `vkGetEventStatus`, `vkSetEvent`, `vkResetEvent`: no graphics or compute queue family: the native queue family reports flags 0x4, so event creation was skipped and none of the five event functions ran natively.

Not claimed: `vkTrimCommandPoolKHR` is not claimed (a no-op would pass the test) and keeps its status.

## Vulkan · dynamic state setters: native non-dispatch of 36 extension commands, recording blocked

Code commit: `e2708b1bb2643b319785164dec22a2b0703c88fd` · 2026-11-27T13:16:06+02:00. Approved patch SHA-256: `de0c05bb805b277c5ff63cbfdffc8d94e4df87a5d852725fef866f61be7538c4`. Independent review `G03-02b independent review` approved the exact patch.

The patch applied cleanly to current source with a 3-way apply and the merged tree equals the reviewed tree `e7b752cde3ed905e7cfad235009bac6bf45cdc9a`. It adds the 59 dynamic state setters (`dynamic_state.inc`, `dynamic_state.hpp`) with one lookup rule for device and instance dispatch (core 1.0 always, core 1.3 only on a 1.3+ device, suffixed names only with their extension enabled), argument checks including ordered depth bounds, OBJECT-scope state allocation, and the loader/fixture test `test_vulkan_dynamic_state.cpp`. On the merged tree the dyn-stock (commands=9 rejected_inputs=39), dyn-ext10 (45/121) and dyn-ext13 (59/147) fixtures, the objects fixture, `test_vulkan_wddm.exe`, the SPIR-V draw fixture, the direct ICD replay and the transfer negative control rebuilt and exited zero under Wine.

Native pass, unsupported dispatch only (36): `vkCmdSetCullModeEXT`, `vkCmdSetFrontFaceEXT`, `vkCmdSetPrimitiveTopologyEXT`, `vkCmdSetViewportWithCountEXT`, `vkCmdSetScissorWithCountEXT`, `vkCmdSetDepthTestEnableEXT`, `vkCmdSetDepthWriteEnableEXT`, `vkCmdSetDepthCompareOpEXT`, `vkCmdSetDepthBoundsTestEnableEXT`, `vkCmdSetStencilTestEnableEXT`, `vkCmdSetStencilOpEXT`, `vkCmdSetRasterizerDiscardEnableEXT`, `vkCmdSetDepthBiasEnableEXT`, `vkCmdSetPrimitiveRestartEnableEXT`, `vkCmdSetLogicOpEXT`, `vkCmdSetDepthClampEnableEXT`, `vkCmdSetPolygonModeEXT`, `vkCmdSetRasterizationSamplesEXT`, `vkCmdSetSampleMaskEXT`, `vkCmdSetAlphaToCoverageEnableEXT`, `vkCmdSetAlphaToOneEnableEXT`, `vkCmdSetLogicOpEnableEXT`, `vkCmdSetColorBlendEnableEXT`, `vkCmdSetColorBlendEquationEXT`, `vkCmdSetColorWriteMaskEXT`, `vkCmdSetTessellationDomainOriginEXT`, `vkCmdSetRasterizationStreamEXT`, `vkCmdSetConservativeRasterizationModeEXT`, `vkCmdSetExtraPrimitiveOverestimationSizeEXT`, `vkCmdSetDepthClipEnableEXT`, `vkCmdSetSampleLocationsEnableEXT`, `vkCmdSetColorBlendAdvancedEXT`, `vkCmdSetProvokingVertexModeEXT`, `vkCmdSetLineRasterizationModeEXT`, `vkCmdSetLineStippleEnableEXT`, `vkCmdSetDepthClipNegativeOneToOneEXT`. On round child `vgpu-round-c03` (host edi), Windows 11 with the 2026.11.27.357 miniport, device 10de:26b1 (API 1.0, transfer-only queue family), with the ICD from this commit's tree loaded through the Khronos loader (exclusive direct driver loading): `RESULT PASS`, exit 0. None of VK_EXT_extended_dynamic_state, 2 or 3 is advertised, enabling each returns `VK_ERROR_EXTENSION_NOT_PRESENT`, and device and instance lookup return NULL for every one of these names. This gives no recording or rendering credit; their recording is Blocked (extension not advertised; no graphics queue family).

Blocked (23): `vkCmdSetViewport`, `vkCmdSetScissor`, `vkCmdSetLineWidth`, `vkCmdSetDepthBias`, `vkCmdSetBlendConstants`, `vkCmdSetDepthBounds`, `vkCmdSetStencilCompareMask`, `vkCmdSetStencilWriteMask`, `vkCmdSetStencilReference`, `vkCmdSetCullMode`, `vkCmdSetFrontFace`, `vkCmdSetPrimitiveTopology`, `vkCmdSetViewportWithCount`, `vkCmdSetScissorWithCount`, `vkCmdSetDepthTestEnable`, `vkCmdSetDepthWriteEnable`, `vkCmdSetDepthCompareOp`, `vkCmdSetDepthBoundsTestEnable`, `vkCmdSetStencilTestEnable`, `vkCmdSetStencilOp`, `vkCmdSetRasterizerDiscardEnable`, `vkCmdSetDepthBiasEnable`, `vkCmdSetPrimitiveRestartEnable`. No graphics queue family (queue family 0 reports transfer only), so no valid recording exists and no draw consumes the state. The 9 core 1.0 commands resolve natively and recorded on the transfer queue; the 14 core 1.3 commands return NULL on the 1.0 device. Recording is implemented and fixture-tested in this commit (stock, 1.0-plus-extensions and 1.3 mocked-WDDM fixtures); that is supporting evidence only and is not counted as a pass.

Evidence: `./evidence.html#vulkan-dynamic-state-e2708b1b`; qualification: `../tmp/qualification-queue/goal3/G03-02b-dynamic-state/`.

## Vulkan · native pipeline object lifetimes on c03, render pass and framebuffer objects

Code commit: `ba7198b791b66f05007cfc23d1b3fb86617e94d1` · 2026-11-27T12:42:57+02:00. Approved patch SHA-256: `5fcaf4a6f1734e0176aa6d2efe5d29f127d010843a2118118190124fbe695bb3`. Independent review `G03-01b independent review` approved the exact patch.

The patch applied cleanly to current source with a 3-way apply and the merged tree equals the reviewed tree `87a1ba96bea0629cfcb55b94b799bd7176b1800b`. It adds host-side render pass and framebuffer objects (`render_pass.inc`) and the loader/fixture test `test_vulkan_objects.cpp`. On the merged tree the objects fixture, `test_vulkan_wddm.exe`, the direct ICD replay, the transfer negative control and the SPIR-V draw fixture rebuilt and exited zero under Wine.

Native pass (16): `vkCreateShaderModule`, `vkDestroyShaderModule`, `vkCreatePipelineCache`, `vkDestroyPipelineCache`, `vkGetPipelineCacheData`, `vkCreateDescriptorSetLayout`, `vkDestroyDescriptorSetLayout`, `vkCreatePipelineLayout`, `vkDestroyPipelineLayout`, `vkCreateDescriptorPool`, `vkDestroyDescriptorPool`, `vkResetDescriptorPool`, `vkAllocateDescriptorSets`, `vkFreeDescriptorSets`, `vkCreateDescriptorUpdateTemplateKHR`, `vkDestroyDescriptorUpdateTemplateKHR`. The test ran on round child `vgpu-round-c03` (host edi), Windows 11 with the 2026.11.27.357 miniport, device 10de:26b1, with the ICD from this commit's tree loaded through the Khronos loader (exclusive direct driver loading): `RESULT PASS`, exit 0. The unchanged base ICD failed the same test. Covered: creation, destruction, allocator balance and allocation-failure sweeps, pipeline cache header data and `VK_INCOMPLETE`, descriptor pool quotas and rollback, and update-template extension gating. Limits: host object lifetime only on a transfer-only device; no shader runs, no descriptor is consumed, caches hold only the header, push templates are not covered.

Blocked (7): `vkMergePipelineCaches`, `vkUpdateDescriptorSets`, `vkUpdateDescriptorSetWithTemplateKHR`, `vkCreateRenderPass`, `vkDestroyRenderPass`, `vkCreateFramebuffer`, `vkDestroyFramebuffer`. No graphics queue family (the queue family reports transfer only; fixer F01 is working on it). Render pass and framebuffer creation on this device is invalid usage, the driver never fills a pipeline cache, and no valid descriptor write can be made or observed. Their internal mocked-WDDM fixture checks passed and are recorded as supporting evidence only.

Evidence: `./evidence.html#vulkan-pipeline-objects-native-ba7198b7`; qualification: `../tmp/qualification-queue/goal3/G03-01b-pipeline-object-lifetimes/`.

## Vulkan · private WDDM draw-allocation helpers fixture

Code commit: `7338848a91cb1d8fbd4f107ebe7d34d19ba9317f` · 2026-11-27T12:26:24+02:00. Approved patch SHA-256: `267c1fbdca5b711fa80c5b132f6fa358046889a3008e7ef8112ab269b62fae74`. Independent review `F01-02 independent review` approved the exact patch.

The patch is cumulative over F01-01 (merged as `2b8bba16`), so only the reviewed increment between trees `3819e8cb` and `1a0c8c02` was applied; it applied cleanly to current source with a 3-way apply and its stable patch ID `5a122fc23f7beaa26ae61426e6c248c463780039` matches the reviewed increment. The production ICD, test_vulkan_wddm_spirv_draw.exe, test_wddm_c6_callbacks.exe and test_vulkan_wddm.exe rebuilt on the merged tree with the internal SPIR-V submit switch, and all three Wine replays exited zero. `osvgpu_create_wddm_rgba8_attachment` (offline pass): the callback received a 32×24 RGBA8 descriptor with zero flags, pitch 256 and 8192 backing bytes; short backing was rejected before the callback. `osvgpu_create_wddm_shader_image` (offline pass): 192 logical bytes against a 4096-byte extent, invalid code length and short backing rejected, and a returned handle and ownership preserved on callback failure for a 4224-byte image. `osvgpu_create_wddm_buffer`, `osvgpu_submit_wddm_spirv_draw` and the miniport SPIR-V Render and Submit (offline pass): regressions passed, including 2,864 DMA bytes and fence 2.

Private fixture evidence only, through mocked WDDM callbacks. The public queue still reports transfer only. Shader contents, real residency, execution, RGBA8 readback and pixel output are not qualified, and no native GPU or guest result is claimed. Catalog statuses are unchanged.

Evidence: `./evidence.html#vulkan-wddm-draw-allocations-7338848a`; qualification: `../tmp/qualification-queue/goal3/F01-02-wddm-draw-allocations/`.

## Vulkan · private WDDM compute launch-image fixture

Code commit: `174be04cb34ec047a54ac9721e306fa6337f2275` · 2026-11-27T12:21:30+02:00. Approved patch SHA-256: `6e832cfbf16fe56facd7530d204b7b44f527537656309ee95fafbd4ee09dd5ec`. Independent review `F02-02 independent review` approved the exact patch.

The patch applied cleanly to current source with a 3-way apply and matched the reviewed change. test-compute-dispatch-encoding, wddm-check and test_wddm_c6_callbacks.exe rebuilt on the merged tree; the encoding test passed and the C6 Wine replay exited zero. Private WDDM launch-image builder (offline pass): the host encoding fixture checks the typed view base in CB0, QMD addresses, release payload, initial completion and PCAS pointer, and its negative cases check output preservation for overlap, undersized storage and control, misalignment, an out-of-range control address and zero payload. Private WDDM compute preparation (offline pass): the C6 fixture checks scheduler allocation overlap, invalid packets and access flags, mocked channel setup, and STATUS_NOT_SUPPORTED with DMA preserved on valid input. Clear, ordinary draw (2,424 DMA bytes), geometry gate and Vulkan copy (196 DMA bytes, fence 57) regressions passed.

Private fixture evidence only. The image is built in the offline fixture and is not published to a compute GPFIFO. No native compute execution, completion, guest, public compute queue or vkCmdDispatch qualification is claimed. Catalog statuses are unchanged.

Evidence: `./evidence.html#wddm-compute-launch-image-174be04c`; qualification: `../tmp/qualification-queue/goal3/F02-02-compute-launch-image/`.

## Vulkan · private WDDM SPIR-V draw submission fixture

Code commit: `2b8bba163c968fc457b0a58487f3184563356150` · 2026-11-27T12:16:10+02:00. Approved patch SHA-256: `b4a8e4f1bcabb5fd530657bcf3bd0fe84abf379b3c1f33a052dfa065a7657f1d`. Independent review `F01-01 independent review` approved the exact patch.

The patch applied cleanly to current source with a 3-way apply and matched the reviewed change. The production ICD, test_vulkan_wddm_spirv_draw.exe, test_wddm_c6_callbacks.exe and test_vulkan_wddm.exe rebuilt on the merged tree with the internal SPIR-V submit switch, and all three Wine replays exited zero. The private ICD helper records the miniport SPIR-V feature at context open and submits the D3D SPIR-V packet with allocations in D3D order (target, VS, FS, optional vertices), the target as the sole write reference; it shares Render and ordered CPU-event completion with the buffer-copy path. The fixture checks both allocation layouts, capability and short-list rejection, replacement views, ordered event flags, Render and signal errors. The miniport Render callback now advances the DMA private-data cursor past the draw record; the callback replay submitted the cursor-derived extent with 2,864 DMA bytes and retired fence 2. Buffer-copy regression coverage passed.

Private fixture evidence only, through mocked WDDM callbacks. The public queue still reports transfer only and the helper has no public Vulkan caller. No native GPU, guest, public draw or pixel-output qualification is claimed. Catalog statuses are unchanged.

Evidence: `./evidence.html#vulkan-wddm-spirv-draw-2b8bba16`; qualification: `../tmp/qualification-queue/goal3/F01-01-wddm-spirv-draw/`.

## Vulkan · private storage-buffer backing fixture

Code commit: `d464ef907edfedd610cf22facb1c497ebf3298ff` · 2026-11-27T12:12:13+02:00. Approved patch SHA-256: `e3c3c543df528fb35ad7a3095554ca5e748500508fecf809e8bf0aa6fc32959f`. Independent review `F02-01 independent review` approved the exact patch.

The production ICD and test_vulkan_wddm.exe rebuilt on the merged tree and the WDDM Wine replay exited zero. Under the private WDDM fixture the buffer usage validator admits storage buffers. A 64-byte storage buffer is created, its requirements checked, bound at one page into a two-page allocation, mapped, destroyed and freed; mock KMT sees the expected backing slice, span and a nonzero GPU address. The private pre-creation requirements query matches, and indirect-buffer usage is still rejected.

Fixture evidence only. GPU addresses and backing come from mock KMT. No native GPU, guest, public compute or pre-creation KHR qualification is claimed. Catalog statuses are unchanged.

Evidence: `./evidence.html#vulkan-storage-buffer-backing-d464ef90`; qualification: `../tmp/qualification-queue/goal3/F02-01-storage-buffer-backing/`.

## Vulkan · private compute pipeline bind and dispatch fixture

Code commit: `61fc2090f9682ea8387acf946b12d595cb2627b1` · 2026-11-26T21:19:56+02:00. Approved patch SHA-256: `422326939b4bcd490f295ecdf26ba0762cf0d56046327f32ab0abf6e980ba4fe`. Independent review `vulkan-review-compute-dispatch-42232693` approved the exact patch.

Fresh strict production ICD, WDDM fixture, direct fixture and compiler-backed pipeline builds passed with `-Wall -Wextra -Werror`; direct, WDDM and compiler-backed private Wine replays exited zero. Production DLL exact-name checks excluded vkCreateComputePipelines, vkDestroyPipeline, vkCmdBindPipeline and vkCmdDispatch; the private fixture exposed those names. The fixture covers command-buffer/pool ownership, pipeline retention, allocation rollback, reset cleanup and dispatch-dimension validation. Submission rejects both new command types.

Fixture evidence only. Production compute entry points remain gated and device discovery stays zero. No public compute dispatch, DispatchBase, GPU execution or native qualification is claimed. Catalog statuses are unchanged.

Evidence: `./evidence.html#vulkan-compute-bind-dispatch-61fc2090`; qualification: `../tmp/runs/merger/sprint-compute-bind-dispatch-publish-01/`.

## Vulkan · private host-copy capability fixture

Code commit: `619ada93dcdce4de5f269f265176b6d2e7281995` · 2026-11-26T21:05:32+02:00. Approved patch SHA-256: `6e9b80bdcfc6debf293c53434ce6a932a9ab48c8dbd314dba2b61f36bc59a377`. Independent review `vulkan-review-host-copy-capability-6e9b80bd` approved the exact patch.

Strict production ICD, WDDM fixture, direct fixture and compiler-backed pipeline builds passed with `-Wall -Wextra -Werror`; direct, WDDM and compiler-backed private Wine fixture replays exited zero. The verified tests exercise host-image-copy property chains, GENERAL and transfer-specific layouts, HOST_TRANSFER usage validation, and typed/image-to-image copied data. Compiler DLL, dependencies and SPIR-V specimen matched their sealed hashes.

Private fixture evidence only. Host-transfer feature exposure remains gated, host-copy entry points and extension remain unadvertised, and production device discovery stays zero. The three capability-query catalog rows remain Unassessed. No native WDDM, GPU or guest qualification is claimed.

Evidence: `./evidence.html#vulkan-host-copy-capability-619ada93`; qualification: `../tmp/runs/merger/sprint-host-copy-capability-publish-02/`.

## Vulkan · private compute pipeline lifetime fixture

Code commit: `80a3039f32b7b4ce03201b192c444fb73f2a4843` · 2026-11-26T20:29:09+02:00. Approved patch SHA-256: `771a6cdd53a68938d88187ab1b37bf650d9c77319d8b3ba13f1f31120687b764`. Independent review `vulkan-review-compute-lifetime-771a6cdd` approved the exact replacement.

Strict WDDM fixture, direct ICD fixture, production ICD and compiler-backed pipeline builds passed with `-Wall -Wextra -Werror`; controlled WDDM, direct-loader and compiler-backed Wine replays exited zero using hash-verified compiler inputs and a real SPIR-V specimen. The test checks partial batch success, unsupported specialization/base-pipeline inputs, allocation-failure cleanup, and compiled-program lifetime after destruction of the source shader module.

Fixture evidence only. Production compute pipeline and dispatch entry points remain gated; the ICD exposes zero physical devices. No compute queue, GPU execution, public compute capability or native completion is claimed. The `vkCreateComputePipelines` catalog status remains Blocked.

Evidence: `./evidence.html#vulkan-compute-pipeline-lifetime-80a3039f`; qualification: `../tmp/runs/merger/sprint-compute-pipeline-lifetime-publish-01/`.

## Vulkan · private Ada QMD completion encoder

Code commit: `e77dd4f9f551d29ba0bc0e5a1cad08513568ff92` · 2026-11-26T16:59:23+02:00. Approved patch SHA-256: `f1d799241357aa7a20464b5f9b70f0507809b99758d70383a2e457a08d2947db`. Independent review `vulkan-review-qmd-completion-f1d79924` approved the encoder and native C tests. The strict native C11 target passed with `-O2 -Wall -Wextra -Werror`.

The offline test checks QMDV03_00 completion release-field encoding, zero-address behavior, address alignment and 40-bit bounds, overlap with QMD/program/CB0 ranges, rejection without output mutation, the last aligned address, and adjacent ranges.

Offline encoder evidence only. No public visibility, compute execution, ordering or hardware behavior is claimed; the FE_SYSMEMBAR field name does not establish native visibility.

Evidence: `./evidence.html#vulkan-qmd-completion-e77dd4f9`; logs: `../tmp/runs/merger/sprint-qmd-completion-merge-01/`.

## Vulkan · typed host-copy corrected padding guards

Code commit: `2d57156d72d5dc96713b6938ab88763fae924097` · 2026-11-26T16:41:02+02:00. Approved patch SHA-256: `49b740abab0e9762942b9a26938df403d92bfb1b8c9bb59eeaf9d3bb4dd96a8e`. Independent review `vulkan-review-host-copy-padding-49b740ab` approved the exact patch and reviewed tree. Strict production ICD, WDDM fixture and direct-loader builds passed with `-Wall -Wextra -Werror`; both private Wine replays exited zero.

The private typed fixture now covers genuinely interleaved row padding: two four-row regions have width 8, pitch 20 and starts 4 and 12. Their enclosing padded ranges overlap, but copied row bytes are disjoint. Whole-buffer comparison checks copied bytes and all guards across 120 bytes.

Fixture evidence only. Public host-copy capability and dispatch remain gated; catalog statuses are unchanged, with no native guest or GPU qualification.

Evidence: `./evidence.html#vulkan-host-copy-padding-guards-2d57156d`; logs: `../tmp/runs/merger/sprint-host-copy-padding-merge-01/`.

## Vulkan · private mixed-scope Pipeline Barrier 2 fixture

Code commit: `3aa098fb031074872a0094c35b3a92561ca3ee21` · 2026-11-26T16:31:32+02:00. Approved patch SHA-256: `da122a9c9f4c24257ae91c4850e5fd22919fcd7b6244ca49cb5141d1f7c94a53`. Independent review `vulkan-review-barrier2-mixed-da122a9c` approved the exact target tree.

Strict production ICD, WDDM fixture and direct-loader builds passed with `-Wall -Wextra -Werror`; both private Wine replays exited zero. The WDDM fixture checks distinct 64-bit mixed buffer/image scopes, generic access at `NONE`, incompatible scope rejection and rollback, equal-layout barriers, and deferred barrier-only image retention through fence retirement.

Private fixture coverage only. No native barrier packet or GPU execution is established. Public core/KHR Pipeline Barrier 2 dispatch and synchronization2 capability remain gated; command rows stay Blocked and extension status remains Unassessed.

Evidence: `./evidence.html#vulkan-barrier2-mixed-scopes-3aa098fb`; logs: `../tmp/runs/merger/sprint-barrier2-mixed-scopes-merge-01/`.

## Vulkan · offline SM89 physical-store compiler lowering fixture

Code commit: `808a83870afb241e0d2dba94569247bf5da3a373` · 2026-11-26T16:24:31+02:00. Approved patch SHA-256: `590922d6c52f7d8a23d7c7743767fecc6a9477055041c30fa452747324f1aad7`. Independent review `vulkan-review-physical-lowering-590922d6` found no blocking source findings.

Fresh Windows bridge rebuild used the read-only Mesa seed and `rebuild-bridge.py`. Strict logical and physical MinGW tests passed with `-Wall -Wextra -Werror`; both fixtures passed SPIR-V validation for Vulkan 1.1 and both private Wine tests exited zero. Three logical SM89 machine-code outputs match the reviewed baseline byte-for-byte. The fresh NAK trace matches the reviewed 80-byte physical code and shows CB0 loads at offsets 0/4 followed by one aligned 32-bit strong global store; 24 GPRs, no spills.

Offline SM89 compiler evidence only. The isolated compiler export does not add Vulkan BDA/native dispatch; no GPU or guest execution, public feature/extension availability, or capture/replay is qualified. Public BDA catalog statuses remain Unassessed.

Evidence: `./evidence.html#vulkan-bda-physical-lowering-808a8387`; logs: `../tmp/runs/merger/sprint-bda-physical-lowering-merge-01/`.

## Vulkan · private sampler descriptor encoding fixture

Code commit: `a6394510b5b260d8d4b14e25f0cce361cc15b515` · 2026-11-26T16:10:02+02:00. Approved patch SHA-256: `7ad5596672f8b8b0b7185c82819093b85405530934e6302d5dd91dc5e384e709`. Independent review `vulkan-review-sampler-after-binding-7ad55966` approved the exact target tree.

Strict production ICD, WDDM fixture and direct ICD builds passed with `-Wall -Wextra -Werror`; both private Wine replays exited zero. The fixture validates a private 28-byte sampler-only representation, default and active encoded state, two-element layout stride, invalid input rejection, and destination preservation.

Private fixture representation only. Public descriptor-buffer extension exposure, descriptor property/size reporting, public descriptor-writing APIs, shader consumption and hardware execution remain unqualified. Catalog statuses are unchanged.

Evidence: `./evidence.html#vulkan-sampler-descriptor-private-a6394510`; logs: `../tmp/runs/merger/sprint-sampler-after-binding-merge-01/`.

## Vulkan · zero-batch fence and FIFO follower fixture

Commit timestamp: 2026-11-26T13:02:44+02:00 · code commit `9e5889d7f0ae0a31f16727d0f7f00c719a0e8bc3`

The private WDDM fixture queues binary-only and semaphore-free followers behind a pending timeline head. Zero-batch fences retire in FIFO order; duplicate in-flight fence use and unavailable projected binary waits are rejected. The fixture checks no early destination mutation, rollback, exact eventual copy, ordered completion, and that the no-fence empty-submit shortcut does not bypass the ordinary cleanup path when no timeline head is pending. Strict WDDM, direct ICD and production ICD builds passed; both private Wine replays exited zero.

An independent review-only device-loss test also verified that a zero-batch follower fence gets no early render callback and retires with device loss; this test is not in the approved patch. Production gates are unchanged. `vkQueueSubmit` remains **Blocked**; no public or native/GPU qualification is claimed.

Approved patch SHA-256 `d064ae8943708baca7d739bc313a2ffcb7fb4866f4a4406add91eef0b92d2527`; independent review `vulkan-review-zero-batch-d064ae89`. Evidence: [zero-batch fence and FIFO follower fixture](./evidence.html#vulkan-zero-batch-timeline-fence-9e5889d7). Run: `/root/.t3/worktrees/vgpu-drivers/tmp/runs/merger/sprint-zero-batch-fence-merge-01`.

## Vulkan · external resource capability query fixture coverage

Commit timestamp: 2026-11-26T12:51:19+02:00 · code commit `2518b291c8424cc579cc95e3f91720e60894d08a`

The private WDDM fixture strengthens existing KHR external buffer, fence and semaphore capability query coverage. It probes opaque Win32/KMT memory, D3D11/D3D12 memory and D3D12 fence handles; verifies conservative unsupported masks, the required memory self-compatibility bit, input sType/pNext preservation, and foreign-instance ownership rejection. Strict WDDM, direct ICD and production ICD builds passed; both private Wine replays exited zero.

This does not add capability implementation or public availability. The Vulkan 1.0 profile and extension gates remain unchanged; promoted core aliases were not changed, catalog statuses remain Unassessed, and native handle interoperability is unqualified. The invalid pNext canary checks write bounds only.

Approved patch SHA-256 `206c805a04f0d130c513f0ec9266a55bbf6949f9ca1a7ebda37000bd59f18142`; independent review `vulkan-review-external-capabilities-206c805a` (approved for fixture-only scope). Evidence: [external resource capability query fixture](./evidence.html#vulkan-external-resource-capabilities-2518b291). Run: `/root/.t3/worktrees/vgpu-drivers/tmp/runs/merger/sprint-external-resource-capabilities-merge-01`.

## Vulkan · mixed binary/timeline FIFO submit fixture

Commit timestamp: 2026-11-26T12:44:33+02:00 · code commit `48425739a9f9c3101e2b19901929477cdbf157b6`

The controlled WDDM fixture combines a binary signal with a command-bearing wait on that binary semaphore and a future timeline value. It verifies no early copy, projected-state rejection, timeline release, exact copy and fence retirement, and binary wait consumption. Strict WDDM, direct ICD and production ICD builds passed; both private Wine replays exited zero.

Known limitation: binary-only submits are still rejected while a timeline FIFO head is pending; that case remains open. Mixed-specific destruction during pending work, device loss after mixed wait consumption, and native guest/GPU qualification are also open. `vkQueueSubmit` remains **Blocked**; production exposure is unchanged.

Approved patch SHA-256 `de84481cace35816e0acd4d4af2387b7b90b78efef9c1755e6291d71938047ec`; independent review `vulkan-review-mixed-timeline-de84481c` (approved within stated fixture scope). Evidence: [mixed binary/timeline FIFO fixture](./evidence.html#vulkan-mixed-timeline-binary-48425739). Run: `/root/.t3/worktrees/vgpu-drivers/tmp/runs/merger/sprint-mixed-timeline-binary-merge-01`.

## Vulkan · private device image subresource layout query fixture

Commit timestamp: 2026-11-26T12:35:06+02:00 · code commit `133b3770937245be7bbc4a51f495dea595d1417b`

The private WDDM fixture implements core `vkGetDeviceImageSubresourceLayout` and the KHR maintenance5 alias for the supported linear `R8_UNORM` profile. Tests compare layout values against created 1D and 2D images, check core/KHR parity, invalid inputs and output-chain behavior. Strict WDDM, direct ICD and production ICD builds passed; both private Wine replays exited zero.

Production dispatch remains withheld, Vulkan 1.4 and `VK_KHR_maintenance5` remain unadvertised, and both catalog rows remain Unassessed. Fixture evidence only; no public support or native GPU qualification is claimed.

Approved patch SHA-256 `2120fbcc265f1843ba7cfa69e34445a2580f34b8e8cec8fe2c22a74f668e561e`; independent review `vulkan-review-device-image-layout-2120fbcc` (approved for fixture-only scope). Evidence: [device image subresource layout fixture](./evidence.html#vulkan-device-image-layout-private-133b3770). Run: `/root/.t3/worktrees/vgpu-drivers/tmp/runs/merger/sprint-device-image-layout-merge-01`.

## Vulkan · private Push Constants 2 recorder ownership fixture

Commit timestamp: 2026-11-26T12:23:42+02:00 · code commit `dc43bbd7b21bf10e822dc9bd2e951c6ce9faaefb`

The private WDDM fixture exercises separate internal adapters for the core and KHR Push Constants 2 command forms. For each adapter, it records an 8-byte payload with overlapping compute and vertex stage flags, mutates the caller's buffer, and checks the retained values independently for both stages. Failure injection covers each of the two command-pool callback allocations and checks out-of-host-memory reporting, partial-allocation release, payload rollback, reset behavior and final allocator pairing.

Both public command names remain unavailable through instance and device dispatch. The fixture adapters reuse the legacy recorder and the transfer-only fixture queue does not qualify public graphics or compute command execution. `vkCmdPushConstants2` and `vkCmdPushConstants2KHR` remain **Blocked** because production exposes zero physical devices. No public exposure, native guest or GPU qualification is claimed.

Strict current-source `-Wall -Wextra -Werror` builds passed for the WDDM fixture, direct ICD fixture and production ICD DLL; both private Wine replays exited zero.

Approved patch SHA-256 `fbad3b2c65a81513554a2db0dd4df2b4cc86b4c5017d3c943fb225bdd664a2d8`; review `vulkan-review-push-constants2-fbad3b2c` (approved). Evidence: [private Push Constants 2 ownership fixture](./evidence.html#vulkan-push-constants2-private-dc43bbd). Run: `/root/.t3/worktrees/vgpu-drivers/tmp/runs/merger/sprint-push-constants2-merge-01`.

## Vulkan · private linear-image subresource layout 2 chain fixture

Commit timestamp: 2026-11-26T12:15:04+02:00 · code commit `33c1ec2365f9d8b9c26848b63f6420bf7598acb2`

A private synthetic WDDM fixture checks only output-chain size and offset for a linear `R8_UNORM` image of size 8×4. The output chain reports `VkSubresourceHostMemcpySize.size` as 32 bytes, the existing subresource size. The image is bound at its nonzero 4096-byte requirement alignment, while the reported `VkSubresourceLayout.offset` remains zero relative to the image, not the allocation.

The Vulkan 1.0 fixture does not enable `VK_EXT_host_image_copy`, so this is not a legal public host-copy query. Core, KHR and EXT layout-2 production aliases remain withheld; the catalog status is unchanged. No public support or native GPU behavior is claimed.

Strict current-source `-Wall -Wextra -Werror` builds passed for the WDDM fixture, direct ICD fixture and production ICD DLL; both private Wine replays exited zero.

Approved rebased patch SHA-256 `ca34f9f3939178c3eb8a88ac7f8813cbb65c559940228e73e0f0ee190ddd3186`; independent review `vulkan-review-image-layout2-ca34f9f3` (approved for private fixture scope). Evidence: [private layout-2 size and offset fixture](./evidence.html#vulkan-image-layout2-private-33c1ec2). Run: `/root/.t3/worktrees/vgpu-drivers/tmp/runs/merger/sprint-image-layout2-merge-01`.

## Vulkan · deferred timeline command streams after clear-color

Commit timestamp: 2026-11-26T12:04:26+02:00 · code commit `b8bc40b86977907109df6099c6ef526fa03446b8`

The controlled WDDM fixture queues command-bearing `vkQueueSubmit` work behind an unsatisfied timeline wait. It verifies that the submit returns without executing the copy or signaling its fence, then host signaling releases the queue, performs the exact copy, signals the completion semaphore and retires the fence. Additional cases exercise one queue drainer under concurrent signals, event/resource lifetime through deferred retirement, cleanup ownership when a ready signal races cleanup, device-loss cleanup, and deferred image-blit retention with exact readback. The inherited clear-color conversion guard also passes.

The tested deferred path accepts executable primary command streams and recursively validates secondary streams; descriptor-set bind and push-descriptor commands are excluded. Evidence covers the controlled WDDM fixture and direct loader fixture only. `VK_KHR_timeline_semaphore` remains unadvertised, this is not `vkQueueSubmit2` coverage, and public `vkQueueSubmit` remains **Blocked** because physical-device enumeration is zero. No native guest or GPU qualification is claimed.

Strict current-source `-Wall -Wextra -Werror` builds passed for the WDDM fixture, direct ICD fixture and production ICD DLL; both private Wine replays exited zero.

Approved patch SHA-256 `fff8350381b21b1670557047c5e6e6d2a21eed8af9ae335e5291fbe5cf86858c`; independent recheck `vulkan-review-timeline-after-clear-fff83503` (approved). Evidence: [deferred timeline command fixture](./evidence.html#vulkan-timeline-command-after-clear-b8bc40b). Run: `/root/.t3/worktrees/vgpu-drivers/tmp/runs/merger/sprint-timeline-after-clear-merge-01`.

## Vulkan · fixture R8 clear-color conversion and rollback

Commit timestamp: 2026-11-26T11:50:42+02:00 · code commit `1d1ba6b44e50593b2f56ec7307c426358d422425`

The controlled WDDM fixture records R8_UNORM clears for 1D and 2D images. It checks clamping, nearest-even conversion around a half step, rejection of non-finite values, clear-specific layout validation, and allocation-failure rollback: an earlier staged clear does not modify image bytes, retire copies, signal the fence, or commit layout transitions. It also verifies that the original uploaded 1D image is copied and retired before any clear is recorded, including all eight source bytes, neighboring destination offsets 27 and 36, and tail guards. The later 1D and 2D clear readbacks are checked separately.

Strict current-source `-Wall -Wextra -Werror` builds passed for the WDDM fixture, direct ICD fixture and production ICD DLL; both private read-only-base Wine replays exited zero. This is fixture evidence only. `vkCmdClearColorImage` remains **Blocked** because production exposes zero physical devices. The clear entry point is not publicly dispatched; no native guest or GPU qualification is claimed.

Approved patch SHA-256 `172b884fbcc4effa899a4d9fb2645c5b68900bf92a9fec8d1a757fc18d53f310`; independent review `vulkan-review-clear-color-172b884f` (approved). Evidence: [clear-color fixture](./evidence.html#vulkan-clear-color-fixture-1d1ba6b). Run: `/root/.t3/worktrees/vgpu-drivers/tmp/runs/merger/sprint-clear-color-merge-01`. Producer build and replay artifacts: `/root/.t3/worktrees/vgpu-drivers/tmp/runs/G03/sprint-clear-color-readback-final-01`.

## Vulkan · fixture R8 image blit scaling and overlap guards

Commit timestamp: 2026-11-26T11:02:01+02:00 · code commit `498cab5471fee0d69045b9f145118c0e4856e01c`

The controlled WDDM fixture exercises CPU-backed R8_UNORM nearest blits through the legacy, core2 and KHR2 fixture entry points. It verifies scaling and flips, non-integral downscale, disjoint same-image regions, shared-backing overlap rejection and byte guards. Strict current-source production ICD, WDDM fixture and direct ICD builds passed; both private Wine replays exited zero. Fixture-only evidence: production dispatch and native GPU blit qualification remain open.

`vkCmdBlitImage`, `vkCmdBlitImage2` and `vkCmdBlitImage2KHR` remain Blocked because the ICD exposes zero physical devices. Native GPU behavior is not qualified.

Approved rebased patch SHA-256 `8e6fa3c9866bf0068f540412fc83e66091a2c9fceaa6519c1aae2ca20e00acf0`; independent review `vulkan-review-blit-rebase-8e6fa3c9` (approved). Evidence: [fixture R8 image blit](./evidence.html#vulkan-image-blit-fixture-498cab5). Run: `/root/.t3/worktrees/vgpu-drivers/tmp/runs/merger/sprint-blit-merge-01`.

## Vulkan · push descriptor template pipeline-layout lifetime fixture

Commit timestamp: 2026-11-26T10:45:57+02:00 · code commit `7393a0c24bf5aaea14b7c03c1905b89f475e13a8`

The WDDM synthetic fixture creates a push-descriptor update template, destroys its pipeline layout, forces an incompatible replacement at the same address, then records the template with a compatible layout. It also checks five injected allocation failures and releases, strided payload ownership, invalid template/offset rejection, and rollback. Strict current-source production ICD, WDDM fixture and direct ICD builds passed; both private Wine replays exited zero on binaries hash-verified against those builds. This is fixture evidence only: the public Vulkan device count remains zero, shader consumption is unimplemented, and native execution is unqualified.

The `vkCmdPushDescriptorSetWithTemplateKHR` row remains Blocked because the ICD exposes zero physical devices; the supporting `vkCreateDescriptorUpdateTemplateKHR` and `vkDestroyDescriptorUpdateTemplateKHR` rows remain Unassessed. No shader consumption, native guest execution or GPU behavior is claimed.

Approved patch SHA-256 `650773f15b4018c42bcadd67471ba71c38726b19baf8966aefcff2cbddace193`; independent review `vulkan-review-push-template-lifetime-650773f1` (approved). Evidence: [push descriptor template lifetime fixture](./evidence.html#vulkan-push-template-lifetime-7393a0c). Run: `/root/.t3/worktrees/vgpu-drivers/tmp/runs/merger/sprint-push-template-merge-01`.

## Vulkan · fixture timeline FIFO predecessor waits

Commit timestamp: 2026-11-26T10:15:00+02:00 · code commit `e481be2207c1b64b4fa8b9584a5c54c4a9e7a080`

The WDDM fixture rejects a later lower signal when an earlier pending wait exists, both across pending submissions and within earlier candidate batches. It checks fence and allocation rollback, then demonstrates host unblocking and FIFO retirement. Strict current-source production ICD, WDDM fixture and direct ICD builds passed; both private Wine replays exited zero.

Scope is timeline-only fixture submissions without command buffers. Production timeline scheduling and exposure are unchanged; public `vkQueueSubmit` remains Blocked because physical-device enumeration is zero. No native guest or GPU qualification is claimed.

Approved patch SHA-256 `3ddcdf19ab38932e6a16be0d8cfedb03dcf566c8116db9123d1e5e0b866ee528`; independent review `vulkan-review-timeline-fifo-3ddcdf19` (approved). Evidence: [fixture timeline FIFO](./evidence.html#vulkan-timeline-fifo-3ddcdf19). Run: `/root/.t3/worktrees/vgpu-drivers/tmp/runs/merger/sprint-timeline-fifo-05-merge-01`.

## Vulkan · push descriptor layout compatibility fixture

Commit timestamp: 2026-11-26T10:01:35+02:00 · evidence-only update for code commit `9c1884c5`

The current-source WDDM synthetic fixture passed an ordinary `vkCmdBindDescriptorSets` compatibility check against an otherwise matching push-enabled pipeline layout after recording a `vkCmdPushDescriptorSetKHR` write. The independently reviewed negative control removed the compatibility guard and failed at the expected end-command-buffer assertion.

The `vkCmdBindDescriptorSets` catalog row remains Blocked because the ICD exposes zero physical devices. Evidence is limited to fixture recording and ordinary bind rejection. Shader consumption, native qualification, production feature exposure, and GPU behavior are not established.

Approved patch SHA-256 `092a344bcde7ebd87e681393abd6b0ac1230cea8b7f20f14cea6c6023045802a`; code commit `9c1884c5`. Independent review: `vulkan-review-push-descriptor-092a344b` (approved). Strict production ICD, WDDM fixture, and direct ICD builds passed. Both private Wine fixture replays exited zero. Run: `/root/.t3/worktrees/vgpu-drivers/tmp/runs/merger/sprint-push-descriptor-merge-01`.

## Vulkan · push descriptor layout compatibility fixture

Commit timestamp: 2026-11-26T10:00:00+02:00 · evidence-only documentation update

The current-source WDDM synthetic fixture passed an ordinary `vkCmdBindDescriptorSets` compatibility check against an otherwise matching push-enabled pipeline layout after recording a `vkCmdPushDescriptorSetKHR` write. The independently reviewed negative control removed the compatibility guard and failed at the expected end-command-buffer assertion.

The `vkCmdBindDescriptorSets` catalog row remains Blocked because the ICD exposes zero physical devices. Evidence is limited to fixture recording and ordinary bind rejection. Shader consumption, native qualification, production feature exposure, and GPU behavior are not established.

Approved patch SHA-256 `092a344bcde7ebd87e681393abd6b0ac1230cea8b7f20f14cea6c6023045802a`; code commit `9c1884c5`. Independent review: `vulkan-review-push-descriptor-092a344b` (approved). Strict production ICD, WDDM fixture, and direct ICD builds passed. Both private Wine fixture replays exited zero. Run: `/root/.t3/worktrees/vgpu-drivers/tmp/runs/merger/sprint-push-descriptor-merge-01`.

## Vulkan · secondary descriptor dependency validation

Normalized UTC code commit timestamp: 2026-11-26T07:43:02Z · `8b42d379` · fixture-only evidence update

Strict current-source C++17 `-Wall -Wextra -Werror` builds passed for the WDDM fixture, direct ICD fixture and production ICD. Both private Wine replays exited zero. The WDDM fixture recorded a descriptor bind in a secondary, then verified that ending the executing primary returns `VK_ERROR_INITIALIZATION_FAILED` after the descriptor set is freed. A separate allocator callback case destroyed the referenced pipeline layout, forced a replacement at the exact same address, and verified that ending the primary still fails. These are defensive invalid-usage checks; graphics and compute descriptor execution remain outside the evidence.

Exact approved patch SHA-256 `c4ce5f0df0b708f8af23a3b6c69a15a08bad09f52bcc73f0e138c9a8e99d45d2`; code commit `8b42d379f64349b2c421f2e8f5aaeb501a8efa51`; independent review `vulkan-review-descriptor-secondary-c4ce5f0d` (approved). The review's recorded negative controls independently removed secondary-execution traversal; the set-free and same-address layout-reuse cases each failed at the expected primary-end assertion. Current-source build log SHA-256 `5dae9a508c38b4512c6a5b158588b06004b6cc2592655669e2ec55ceb9e04f29`; WDDM executable `3a7a187b8252220bb57beb4cc710b5b14b1d6e6acb4a4486faf2c58fe22974a2`; direct ICD executable `6e01dff661657fbf53359091a334ac4d936daad9d8d6c3c88488c0445a806c54`; production ICD DLL `c8ddfd60f50e82afdcc17f28763acda17d36936132a3461985282a353cb1764d`; private Wine WDDM replay `a2f73db2eb1e912fef2e94b9e4671dfabe425b62f4545e9618188e4a4c146a75`; direct ICD replay `273d99cdb84d766301af2ca42a48e3685cea830060bac840e9948b4f9291c214`.

`vkCmdBindDescriptorSets` and `vkCmdExecuteCommands` catalog rows remain Blocked; `vkEndCommandBuffer` remains Unassessed. No status promotion, native qualification, production descriptor execution, or GPU claim. Run: `/root/.t3/worktrees/vgpu-drivers/tmp/runs/merger/sprint-descriptor-secondary-correction-merge-01`.

## Vulkan · synchronous vkQueueSubmit input lifetime prerequisite

Normalized UTC commit timestamp: 2026-11-26T07:33:19Z · `40b4787` · current-source fixture evidence update

Strict C++17 -Wall -Wextra -Werror builds passed for the production ICD, WDDM fixture and direct ICD fixture; both private Wine replays exited zero. The submission synchronously owns copied submit batches, command-buffer arrays and semaphore arrays through validation, staging, execution and return. The owner releases each initialized copy once across success and rollback paths. This is a lifetime prerequisite only and retains synchronous behavior. Deferred timeline execution remains open: pNext/value ownership, queued FIFO scheduling, reservations and retirement semantics are not implemented. Public vkQueueSubmit remains Blocked because no physical Vulkan devices are exposed; no native guest or GPU qualification is claimed.

Exact approved patch SHA-256 `aafc3b10bc374f832f45c37d9d65d50287c5a472293659e39fa6bfc73c6b3fe8`; code commit `40b4787f9c904f277c57c7cb7e666c60d2ab079e`; independent review `vulkan-review-submit-input-lifetime-aafc3b10` (approved). Build log `567d7c1f4c5c7b07dd3d4818c63f1eb5a16881b56e469d593ef1e1c31fa57afe`; WDDM executable `912bc6707d8f4066b0b19b57ac0744e82f3613429ce6e6669ff367593bbaf746`; direct ICD executable `6e01dff661657fbf53359091a334ac4d936daad9d8d6c3c88488c0445a806c54`; production ICD DLL `fa464bc266f97f6219049974f3019060ea6575b7ac2ac985e5a206db9b4308a6`; private Wine WDDM replay `4349fc41d47bb540c69c0aa50034277a0563bb173fd354bd577e9281151da4be`; direct replay `273d99cdb84d766301af2ca42a48e3685cea830060bac840e9948b4f9291c214`.

Run: `/root/.t3/worktrees/vgpu-drivers/tmp/runs/merger/sprint-submit-input-lifetime-merge-01`.

## Vulkan · buffer/image Copy Commands 2 padded-region fixtures

Normalized UTC commit timestamp: 2026-11-26T07:24:26Z · `1dea984` · current-source fixture evidence update

Current-source strict -Wall -Wextra -Werror builds passed for the production ICD, WDDM fixture and direct ICD fixture; both private Wine replays exited zero. The WDDM fixture exercised the demonstrated core and KHR fixture aliases in both transfer directions. Multi-row padded regions whose bytes overlap only across different regions are rejected before any expected-copy callback and leave all shared backing bytes unchanged. Disjoint image rows placed in buffer row padding are accepted; exact callback offsets, all 32 backing bytes and surrounding guards are checked. This is controlled fixture evidence only. The four API rows remain Blocked because production exposes zero physical devices; no production support, native guest or GPU qualification is claimed.

Exact approved patch SHA-256 `7d8faa00c108efe32eb2caaf70b622a258e9c90db9eabe7a28d1f8a1bcab8da8`; code commit `1dea98482d5d1b39d7a72d94e545bf313055b51f`; independent review `vulkan-review-copy2-padded-7d8faa00` (approved). Build log `01fb20f21b49d0359b774f814b769798c5a470ac5f54edd5c362f111c3142730`; WDDM executable `da14c75da6cb2ddc5c62abc49785e6ddadaac111a840f72b51dff72937b5fcda`; direct ICD executable `6e01dff661657fbf53359091a334ac4d936daad9d8d6c3c88488c0445a806c54`; production ICD DLL `13a8db131a1351f2b61f7ac9b422923438d2653b809835d15ae95cfdb815d089`; private Wine WDDM replay `85b1823cff1045b381dea2508b366ac052ce1acf86936fda0b08893026bcf7fa`; direct replay `86bed59c39fab2f92898af5c1c395b9c2a1f9f3e20812a25660d31e90f234fb5`.

Run: `/root/.t3/worktrees/vgpu-drivers/tmp/runs/merger/sprint-padded-copy2-merge-01`.

## Vulkan · descriptor binding inspection lifetime lock

Commit timestamp: 2026-11-26T09:18:18+02:00

`601feeff` · fixture-only current-source evidence update

Strict C++17 `-Wall -Wextra -Werror` builds passed for the production ICD, WDDM fixture and direct ICD fixture. Both private Wine replays exited zero. The WDDM fixture emitted `PASS descriptor binding lifetime: stale submit rejected and concurrent recording survives unrelated set teardown`. Fixture inspection takes the shared device lock and uses generation-aware pipeline-layout and descriptor-set checks; end-of-recording and submission validation use the same dependency check. `vkCmdBindDescriptorSets` remains fixture-only: no native graphics or compute execution is demonstrated. Same-address reuse and stale secondary submission remain untested. Production Vulkan availability/status remains unchanged; public device enumeration is zero.

Approved source patch SHA-256 `32513c2642f1af4e4d32667ad7ab1b67edf45170c0b8760dff1e5cc0f63790cb`; independent review `vulkan-review-bind-inspection-lock-32513c26` (approved). WDDM executable SHA-256 `040c4c9113de8eab8314089fa70949ef989ea5329b3d2a68bc9529e846718851`; direct ICD executable `6e01dff661657fbf53359091a334ac4d936daad9d8d6c3c88488c0445a806c54`; production ICD DLL `2b5401714f6757d6618479b61caab6ffeb70581c9b2c327f1eb5165bb3119d40`; WDDM replay log `158ba789518cada3f8f24c1e21fb629cf4c2b5f1b8e5ec243e6548f9a879fa0b`; direct replay log `273d99cdb84d766301af2ca42a48e3685cea830060bac840e9948b4f9291c214`.

Run: `/root/.t3/worktrees/vgpu-drivers/tmp/runs/merger/sprint-descriptor-inspection-lock-merge-01`.

## Vulkan · vkQueueSubmit timeline value snapshot preflight

Commit timestamp: 2026-11-26T09:09:00+02:00

`954e852a` · fixture-only current-source evidence update

Strict C++17 -Wall -Wextra -Werror builds passed for the production ICD, WDDM fixture and direct ICD fixture; both private Wine replays exited zero. Public vkQueueSubmit fixture preflight snapshots distinct timeline wait and signal values, ignores inaccessible binary slots, checks caller-array mutation isolation and allocation rollback/teardown. Timeline queue execution remains gated. Public vkQueueSubmit remains Blocked because public physical-device enumeration is zero. This is not vkQueueSubmit2 evidence and establishes no production timeline, native, guest or GPU support.

Approved source patch SHA-256 `fdd3d20516dda43413c190ddeead4d821dad90597b4e72b5a0600da833b28150`; independent review `vulkan-review-timeline-observable-fdd3d205` (approved). Build log SHA-256 `8999677ae0b9a35c546a250e1ddbba95c422e40b72a7eb6c2a0c2a6a1f89b0d6`; WDDM replay log SHA-256 `58cdf23a56fa482744bf5bdd0c9b874add27fb12bf3a952d120c23afe47a2c2a`; direct ICD replay log SHA-256 `273d99cdb84d766301af2ca42a48e3685cea830060bac840e9948b4f9291c214`. Exact new regression marker is present as a CRLF-terminated line.

Run: `/root/.t3/worktrees/vgpu-drivers/tmp/runs/merger/sprint-timeline-observable-values-merge-01`.

## Vulkan · descriptor layout optional count regression

Normalized UTC commit timestamp: 2026-11-26T07:00:41Z · `6b32e47` · current-source test/evidence update

Strict current-source -Wall -Wextra -Werror builds passed for the production ICD, WDDM fixture and direct ICD fixture; both private Wine replays exited zero. The WDDM fixture retains the 1024-descriptor guarantee check. For 1025 descriptors it queries layout support and creates the layout only when support is true, matching the creation valid-usage requirement beyond the reported limit. The test also retains KHR instance/device dispatch checks, core alias gates, null-bindings query and malformed-input checks. This patch changes tests only; production source, production exposure and catalog statuses are unchanged.

Exact approved patch SHA-256 `f64d22b18e0731e2c828918739cd36e123cd8cebed076f901245d9da2b3579b9`; test code commit `6b32e47d8eba361601330e54fdb271185313acbd`; independent review `vulkan-review-descriptor-layout-optional-f64d22b1` (approved). Build log `8a83508e76e232f9c3c69f9a5fd4c59718c6f63c2262cedb41abb27b8a488ca7`; WDDM executable `abe4c2647fd2404b94b76b069a15e104858190e01485b2c9757624243c684315`; direct ICD executable `6e01dff661657fbf53359091a334ac4d936daad9d8d6c3c88488c0445a806c54`; production ICD DLL `67c6a7dbacef9023e2f36374639a633d7a291332e50357d3d980b2bde1dc74d7`; private Wine WDDM replay `2233527c31439616cd6cd920aad3de1717405b04e6c6e802c3e8becaad5da704`; direct replay `86bed59c39fab2f92898af5c1c395b9c2a1f9f3e20812a25660d31e90f234fb5`.

Run: `/root/.t3/worktrees/vgpu-drivers/tmp/runs/merger/sprint-snapshots-layout-series-01/candidate-03`.

## Vulkan · descriptor layout support fixture

Normalized UTC commit timestamp: 2026-11-26T06:57:14Z · `e6194c4` · current-source checklist/evidence update

Strict current-source -Wall -Wextra -Werror builds passed for the production ICD, WDDM fixture and direct ICD fixture; both private Wine replays exited zero. The WDDM fixture checks descriptor-layout support for enabled VK_KHR_maintenance3 through the properties2 chain, shared query and creation validation, duplicate bindings, and KHR device dispatch gating. Fixture maintenance3 enablement is test-only: production does not advertise maintenance3, and the promoted core alias remains unavailable. This does not establish public runtime support or native GPU qualification.

Exact approved patch SHA-256 `b22cde70f638e61887589617ae8611a6e0c7546b205c45803650c7d5f3f395f2`; code commit `e6194c4993075b2b8e3fdb8cb48b84a96cfb3008`; independent review `vulkan-review-descriptor-layout-b22cde70` (approved). Build log `32a18862d4f978321cfb3904a59c2d9d2deda190326dc8d5790def5671ac69a0`; WDDM executable `865f53b7f66aea37590af63b3a846d05d043eb8ce86d06a2cda7634c925a999a`; direct ICD executable `6e01dff661657fbf53359091a334ac4d936daad9d8d6c3c88488c0445a806c54`; production ICD DLL `05cfba5321841f56fc230c4f9c5fe2fd05accda4e9122962c02fef29f6beadc5`; private Wine WDDM replay `c6782bf81190de6b0d55009dab3d43d34a8f2724dfc3a2a839bd67b138493b16`; direct replay `86bed59c39fab2f92898af5c1c395b9c2a1f9f3e20812a25660d31e90f234fb5`.

Run: `/root/.t3/worktrees/vgpu-drivers/tmp/runs/merger/sprint-snapshots-layout-series-01/candidate-02`.

## Vulkan · submission input ownership

Normalized UTC commit timestamp: 2026-11-26T06:50:59Z · `c67d66f` · current-source checklist/evidence update

Strict current-source -Wall -Wextra -Werror builds passed for the production ICD, WDDM fixture and direct ICD fixture; both private Wine replays exited zero. The synchronous vkQueueSubmit path snapshots caller-owned batch, command-buffer and semaphore arrays before validation, staging and execution. The fixture clears the caller command array during staging and observes the reserved copy sequence. Allocation-failure injection covers the batch array and all four nested allocations and checks submission state rollback. Timeline extensions and deferred queue execution remain unsupported. Public vkQueueSubmit remains Blocked because no physical Vulkan devices are exposed.

Exact approved patch SHA-256 `cbe241636304b1af572f9af875c01c052e03ecf5579abd6832f5f799804f9dbe`; code commit `c67d66f99bb6a2748d1a3854956d95c6606a2bc9`; independent review `vulkan-review-submit-input-ownership-cbe24163` (approved). Build log `d0ae7ea2cf44dda5a912df9a73e35ac22547261fc421dc35923ede3894ec350a`; WDDM executable `294500803870e6f2f80e3ade4a5e578e6082fd3b9eeaf67caf49a5a3f853cf59`; direct ICD executable `6e01dff661657fbf53359091a334ac4d936daad9d8d6c3c88488c0445a806c54`; production ICD DLL `5d8d7f223d1f820a1be3884fb55ef5fab2e27804795ad1bb7af05e663469d77e`; private Wine WDDM replay `abe22ca62e1f5948afcac36240a746addc93bfeec932c633bedc4fe8ec56816d`; direct replay `86bed59c39fab2f92898af5c1c395b9c2a1f9f3e20812a25660d31e90f234fb5`.

Run: `/root/.t3/worktrees/vgpu-drivers/tmp/runs/merger/sprint-snapshots-layout-series-01/candidate-01`.

## Vulkan · submission ownership after push constants

Normalized UTC commit timestamp: 2026-11-26T06:32:09Z · `f8fb610` · current-source checklist/evidence update

Strict -Wall -Wextra -Werror builds passed for the production ICD, WDDM fixture and direct ICD fixture; both private Wine replays exited zero. Submission ownership reserves each primary and secondary command buffer under the device sync lock, rejects duplicate use without simultaneous-use, unwinds validation/staging failures, reserves/releases fences, signals successful retirement and invalidates one-time recordings. The WDDM fixture observes ownership during staging and tests allocator/staging rollback. Production API rows remain Blocked because no physical Vulkan devices are exposed. Coverage limitations: competing concurrent submission and post-work transport-failure occurrence/fence state are not directly exercised; invalid simultaneous reuse of one-time secondary recordings is outside valid Vulkan use.

Exact approved patch SHA-256 `aee43bf80a0f856f31a0fc888a75b3b0e2b9fa1ee027c84ef56b1fa63ef4a1ea`; code commit `f8fb610576b5321ee4f2e23ca70a5e4362766171`; independent review `vulkan-review-submission-ownership-aee43bf8` (approved). Build log `f32385f133a7ad0874d8bfecf9edfdb989ecb379fa2c5ff8f84432d563df6c6d`; WDDM executable `d9f4968815b9fca1cf874a2356e34e3a46a0860efb4d9b290683d6f466f341b0`; direct ICD executable `6e01dff661657fbf53359091a334ac4d936daad9d8d6c3c88488c0445a806c54`; production ICD DLL `acf6af08365175d7e400511ab9694898feb4f4d40cc96009d1981cde68a23f45`; private Wine WDDM replay `6c86c2f269951dfe422ac4455ba5ab5c2fb0323cf88e3b2e5905dde18b08b7cf`; direct replay `86bed59c39fab2f92898af5c1c395b9c2a1f9f3e20812a25660d31e90f234fb5`.

Run: `/root/.t3/worktrees/vgpu-drivers/tmp/runs/merger/sprint-submission-ownership-merge-02`.

## Vulkan · buffer/image Copy Commands 2 overlap validation

Normalized UTC commit timestamp: 2026-11-26T06:18:48Z · `5492265` · current-source checklist/evidence update

Strict -Wall -Wextra -Werror builds passed for the production ICD, WDDM fixture and direct ICD fixture; both private Wine replays exited zero. Submission validation checks buffer and image regions against each other before transfer callbacks for both copy directions and core/KHR aliases. The WDDM fixture checks overlap rejection and disjoint transfer on shared backing for core and KHR aliases, including that rejected submissions issue no transfer callbacks. Shared-backing fixture cases use height one; multi-row padded overlap and padding-only disjoint cases were reviewed from code but not separately replay-tested. Production API rows remain Blocked because the ICD exposes zero physical devices.

Exact approved patch SHA-256 `d686c200056f86e152b13a2fc31487411d64fac323752587a06976ad91dd32df`; code commit `54922656c42bc00dc2dc5bd65dd8202c9ee11b1b`; independent review `vulkan-review-buffer-image-copy2-overlap-d686c200` (approved). Build log `e00cb16775353698c5de2241d726cf40c0bb51e69eeccee0ebfe4df036bce555`; WDDM executable `57f2e8c6f5b1ea76b5c7cbe58557b08e875666faeddbf75e92256f9fc6f9b1ba`; direct ICD executable `6e01dff661657fbf53359091a334ac4d936daad9d8d6c3c88488c0445a806c54`; production ICD DLL `62abad6b786023d0124f827b51a7b277cda0b39a75cddd44bf7965115a691d6f`; private Wine WDDM replay `9a80af83650bc55052d480c01737645db512a425cc5f1982c55cb2b66d31d9bf`; direct replay `86bed59c39fab2f92898af5c1c395b9c2a1f9f3e20812a25660d31e90f234fb5`.

Run: `/root/.t3/worktrees/vgpu-drivers/tmp/runs/merger/sprint-buffer-image-copy2-overlap-merge-01`.

## Vulkan · push constant stage coverage fixture

Normalized UTC commit timestamp: 2026-11-26T06:11:46Z · `7897115`

Strict Werror production ICD, WDDM fixture and direct ICD builds passed; both private Wine replays passed. The WDDM fixture validates push-constant stage coverage across overlapping layout ranges, owned command data, compatible layouts, execution state and reset. The production command lookup remains fixture-guarded; public vkCmdPushConstants remains Blocked, and shader consumption is unqualified. Code commit 789711588b5658152a29d3694e03de32f6e080a1 at 2026-11-26T06:11:46Z; approved patch SHA-256 df14ba02fd7b8d51e32a536700fa9eae3e6afe4e9171daba652e41d6108b96b7. Build log SHA-256 eb7622770187e494c5a12bc282908734e1d10ecf814e1dacc11e36baf7364b2b; private Wine WDDM replay log SHA-256 89460c0e591b2b32338d9195afa9d71a9c5280f4e6fa03262c8106af59785ea7; private direct ICD replay log SHA-256 86bed59c39fab2f92898af5c1c395b9c2a1f9f3e20812a25660d31e90f234fb5. Independent review: vulkan-review-push-stage-df14ba02. Evidence: ./evidence.html#vulkan-push-constants-stage-coverage-7897115.

## Vulkan · deterministic event wait and layout retirement fixture

Normalized UTC commit timestamp: 2026-11-26T05:52:47Z · `82b2261`

Strict Werror production ICD, WDDM fixture and direct ICD builds passed; both private Wine replays passed. The controlled fixture observes host-event wake after wait registration and checks wait-event image-layout retirement, old-layout rejection and subsequent readback. This is fixture evidence only; production queue-event commands and asynchronous GPU loss are not qualified. Code commit 82b226157e4c07a48d13dd07d3a49568b6b9219c at 2026-11-26T05:52:47Z; approved patch SHA-256 c61a74386efca75aa1db5044d0515af26ffba6a5d8b95e2db9f9c180ff852da4. Build log SHA-256 f62e2830485e0c52012e732b26c0129e76c96c67e4c3d8fdc6b5bb7a5f602c12; private Wine WDDM replay log SHA-256 abce8ad7b2b05a33e353d3828fac06c68f38ddce3fda93fd1f8c34a07c057180; private direct ICD replay log SHA-256 86bed59c39fab2f92898af5c1c395b9c2a1f9f3e20812a25660d31e90f234fb5. Independent review: vulkan-review-events-copy-semaphore-c61a7438. Evidence: ./evidence.html#vulkan-events-observed-wake-82b2261.

## Vulkan · submission semaphore ownership

Normalized UTC commit timestamp: 2026-11-26T05:49:39Z · `f93f547`

Synchronous Vulkan submissions own their binary semaphore reservations and planned state. The WDDM fixture checks rollback after an allocation failure and a later-batch rejection, followed by semaphore reuse. Strict builds and both private Wine replays passed. Deferred timeline scheduling and native GPU qualification remain open. Code commit f93f5479b4df0007c47a20ecebf23825ebc0a0b0 at 2026-11-26T05:49:39Z. Approved patch SHA-256 926f56567dd572c7f93a92da41849ae43afbfb0bb6cc4468e092655cc77c8a12. Independent review vulkan-review-semaphore-after-image-copy-926f5656. Evidence at ./evidence.html#vulkan-semaphore-ownership-f93f547.

## Vulkan · legacy image copy union and Copy Image 2 fixture aliases

Code commit `b0f1592`; approved patch SHA-256 `3cfc7617fe16888062558d60585314394cd196e3ad03176ef100e07896633418`. Independent review `vulkan-review-copy-image2-shared-backing-3cfc7617` approved.

Strict production ICD, WDDM fixture and direct ICD builds passed with `-Wall -Wextra -Werror`; both isolated Wine replays passed. The WDDM fixture verified legacy union validation and shared-allocation copies across differing pitches, disjoint acceptance, cross-region overlap rejection, no backend copy on rejection, and full allocation bytes/guards. Copy Image 2 core/KHR aliases remain fixture-only and unadvertised. Public copy rows remain Blocked because physical-device discovery is zero; no native GPU qualification is claimed.

Evidence: `./evidence.html#vulkan-copy-image2-shared-backing-b0f1592`. Run: `/root/.t3/worktrees/vgpu-drivers/tmp/runs/merger/sprint-copy-image2-shared-backing-merge-01`.

## Vulkan · full staging rollback regression

Normalized UTC commit timestamp: 2026-11-26T05:35:57Z · `86f4027`

The synchronous WDDM fixture fails the third staging allocation after two successful preparations, verifies that all three resources are released and the fence remains unsignaled, compares every destination byte including padding, and retries successfully. Strict builds and both private Wine replays passed. Deferred timeline scheduling and native GPU qualification remain open. Test commit 86f4027444d8d8f71958c7496d8eec1eef382357 at 2026-11-26T05:35:57Z. Approved patch SHA-256 96ef4520531e71a67c5876f863dc5cea7611d0e23abf69c01e0b47c051f13845. Independent review vulkan-review-staging-rollback-payload-96ef4520. Evidence at ./evidence.html#vulkan-staging-rollback-86f4027.

## Vulkan · submission image layout ownership

Normalized UTC commit timestamp: 2026-11-26T05:31:33Z · `7472c08`

Synchronous submissions retain their own image layout plans. The WDDM fixture injects allocation failure while validating a secondary command buffer, checks host-memory error reporting, and retries with the same fence and semaphore without retiring the rejected transition. Strict production ICD, WDDM and direct ICD builds and both private Wine replays passed. Deferred timeline scheduling and native GPU qualification remain open. Code commit 7472c08145b039f9fbc161ad079cf0bb013fb36a at 2026-11-26T05:31:33Z. Approved patch SHA-256 b4e476b0a5f64d63abb168d3d867edd53ac76ce5b50b59251acff4ed6931b77c. Independent review vulkan-review-layout-allocation-fix-01. Evidence: ./evidence.html#vulkan-submission-layout-7472c08. Build and replay checksums: /root/.t3/worktrees/vgpu-drivers/tmp/runs/merger/sprint-submission-layout-merge-01/SHA256SUMS.

## Vulkan · descriptor set update templates

Normalized UTC commit timestamp: 2026-11-26T05:18:36Z · `887f710`

The WDDM fixture verified KHR extension gating, template lifetime, strided writes across compatible bindings, and allocator failure rollback. Current-source strict production ICD, WDDM and direct ICD builds passed; both private Wine replays exited zero. This is synchronous submission-owned staging; semaphore reservations, signal state, queue busy state, image layout planning, and fence and command-buffer lifetimes remain shared, so deferred timeline execution is not implemented. Core aliases, push-descriptor templates and native GPU descriptor consumption remain open. Code commit 887f7103524f8cf901220a364080888e86b524dc at 2026-11-26T05:18:36Z. Approved patch SHA-256 28c88897ad2f305f6facb4111422e26693eb394a05e160b09e47f7f3612fee56. Independent review vulkan-review-template-equivalence-28c88897. Evidence: ./evidence.html#vulkan-descriptor-templates-887f710. Build and replay checksums: /root/.t3/worktrees/vgpu-drivers/tmp/runs/merger/sprint-submission-staging-merge-01/SHA256SUMS.

## Vulkan · fixture device memory requirements

Normalized UTC commit timestamp: 2026-11-26T05:13:12Z · `2141ba5`

The WDDM fixture compared pre-creation buffer and image requirements with created-object requirements. Both buffer aliases matched the size, alignment, and memory type bits of a created uniform texel buffer. Strict production ICD, WDDM and direct ICD builds passed, and both isolated Wine replays exited zero. The query paths remain fixture-only. Production maintenance4 and native GPU qualification remain open. Code commit 2141ba5148277075a104be0a63cec12b7e3f1cf6 at 2026-11-26T05:13:12Z. Approved patch SHA-256 4beac211a99101a19becd2c9d6703734a3164553ae004c4eabe74b0f78ae57ff. Independent review vulkan-review-device-req-texel-4beac211. Evidence: ./evidence.html#vulkan-device-memory-requirements-2141ba5. Build and replay checksums: /root/.t3/worktrees/vgpu-drivers/tmp/runs/orchestrator/texel-current-source-verify-01/SHA256SUMS.

## Vulkan · fixture-only timeline semaphore host behavior

Normalized UTC commit timestamp: 2026-11-26T04:56:57Z · `5072073` · current-source checklist/evidence update

Strict current-source -Wall -Wextra -Werror builds passed for the production ICD, WDDM fixture and direct ICD fixture; both private Wine replays exited zero. The controlled WDDM fixture exercised VK_KHR_timeline_semaphore host state: initial values, monotonic host signals, counter reads, wait-all/wait-any, zero and finite timeouts, blocking wake, cross-device ownership rejection, and feature/extension gating. A queue submission that signals a timeline semaphore was rejected before backend work. Queue timeline ordering and completion semantics remain deliberately unsupported. This does not establish production/public extension exposure, queue execution, native behavior or GPU support.

Exact approved patch SHA-256 `378ce7b97440d22ea90982fa01b813ce17ea095263ce9c2a8f3d4cb36716eefc`; code commit `50720737a220f58cd0fb9df47a483869271a94cc`; independent review `vulkan-review-timeline-host-post-sampler-378ce7b9` (approved). Build log `2bed96cfec1f57bbc3e8bfd9a13c005bc46a84019a0f0de41ea822146a1b94d4`; WDDM executable `3c01fad30603899506e1c90ca8120280d89b25f19615f6a18b73e4f63d787678`; direct ICD executable `6e01dff661657fbf53359091a334ac4d936daad9d8d6c3c88488c0445a806c54`; production ICD DLL `a0942b7926322e78d5c80d683a926bf1014f48794efd071e821f06053f1d846d`; private Wine WDDM replay `c299198b1a9851b7be81ea4e8567ea23aaca93408aa42d0b8804292845aca765`; direct replay `86bed59c39fab2f92898af5c1c395b9c2a1f9f3e20812a25660d31e90f234fb5`.

Run: `/root/.t3/worktrees/vgpu-drivers/tmp/runs/merger/sprint-timeline-host-merge-01`.

## Vulkan · fixture-only buffer view range and teardown evidence

Normalized UTC commit timestamp: 2026-11-26T04:50:18Z · `9adddec` · current-source checklist/evidence update

Current-source strict -Wall -Wextra -Werror builds passed for the production ICD, WDDM fixture and direct ICD fixture; both private Wine replays exited zero. The WDDM fixture-only buffer-view entrypoints accepted an odd three-byte R8_UNORM range and a VK_WHOLE_SIZE range, rejected invalid ranges and incomplete callbacks, checked exact allocator pairing and callbacks outside the device lock, and verified device teardown released the view and backing resource. Public GIPA/GDPA still omit vkCreateBufferView and vkDestroyBufferView; R8_UNORM uniform texel buffer features remain unadvertised. This evidence does not establish shader consumption, native behavior or GPU support.

Exact approved patch SHA-256 `c067a23d873b4e1b2bcf976f4390ce345c5784765c90c70ee501e9cb6d2284dd`; code commit `9adddec87f0773add4f68773fc3dd1930e796420`; independent review `vulkan-review-buffer-view-teardown-c067a23d` (no blocking findings). Build log `e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855`; WDDM executable `d6962f0cb60cb3ef95729d4154de890cf0611dd12a7983d0b86c5d93f2a14f27`; direct executable `6e01dff661657fbf53359091a334ac4d936daad9d8d6c3c88488c0445a806c54`; production ICD DLL `e8de06b7f8086e0d319f795d43be1f09c831ba12f58a4192e212795a144ef5d3`; private Wine WDDM replay `3d18696c8149b5bea24e2c59df306ab9774d3ccaeb2587daddb05010ac068af2`; direct replay `662d87ad8f4a00a341348c3c0ef96da6a7c7cc7142f2b6a2dabe66c899231a40`.

Run: `/root/.t3/worktrees/vgpu-drivers/tmp/runs/merger/sprint-buffer-view-merge-01`.

## Vulkan · Copy Buffer 2 fixture late binding and overlap validation

Commit timestamp: 2026-11-26T06:40:46+02:00 · `4b142ef` · current checklist/evidence update

Current-source strict -Wall -Wextra -Werror builds passed for the production ICD, WDDM fixture and direct ICD fixture; both private Wine replays exited zero. The controlled WDDM fixture exercised internal core and KHR Copy Buffer 2 adapters that are not exposed through public ICD proc-address dispatch. It checked exact bytes for non-overlapping multi-region copies, zero-region no-op behavior, cross-region overlap rejection, and submission-time rejection after late destination binding creates overlapping backing ranges. The legacy vkCmdCopyBuffer recorder and submit validator share the backing-range overlap check. This is synthetic fixture evidence only; public vkCmdCopyBuffer, vkCmdCopyBuffer2 and vkCmdCopyBuffer2KHR remain Blocked because physical-device discovery is zero. No native KMD or GPU qualification is claimed.

Exact approved patch SHA-256 `e149b0bbcf4d9e4941c991e1454864436e8bb4945511f024e06f5592fc7670cd`; code commit `4b142ef4b205954ba11a37b6d80a9a9602b36626`; independent review `vulkan-review-copy-buffer2-late-bind-e149b0bb` (PASS). Current-source Werror build log `5a06ede6360592c10ff53e68561de8b9af70a8aed4c445a454ddb40fdc8d89b9`; WDDM executable `6b4409d483fb8f38d562138c9d61f4ce977af6bc13473bff97bf3968e08e7590`; direct ICD executable `6e01dff661657fbf53359091a334ac4d936daad9d8d6c3c88488c0445a806c54`; production ICD DLL `e2cfa2af001b5b374012ebb1c36a89f9964ebd4ef3303442e4ddf726532141a4`; private Wine WDDM replay `e7966d717f109eecb2be299d8b3b3e0a46854622b31d448ce4836f45fc293f70`; private Wine direct ICD replay `1ab523602244626aab22b8f048c3e18089d1694db60009be111a521662e57fa2`.

Run: `/root/.t3/worktrees/vgpu-drivers/tmp/runs/merger/sprint-copy-buffer2-merge-01`.

## Vulkan · image-view lifecycle synchronization

Commit timestamp: 2026-11-26T06:30:27+02:00 · `0da97bc` · code evidence record

Strict current-source -Wall -Wextra -Werror builds passed for the WDDM fixture, direct ICD fixture and production ICD. Both private Wine replays exited zero. The controlled WDDM fixture passed validation, dispatch, allocator pairing and an eight-worker 8,000-view creation/mixed-destruction/parent-teardown stress. The per-device exclusive lock protects view-list insertion, unlink and parent detach; allocation callbacks run outside that lock. This is synthetic fixture evidence only. Production sampled-image usage remains gated, public image-view rows remain Unassessed, and native GPU coverage remains open. Public `vkCreateImageView` and `vkDestroyImageView` rows remain Unassessed.

Strict Werror build log SHA-256 `8422700fd5167a2516c30e53907e05221f24f829703b4221d06844036131464d`; WDDM executable `0da42fe4dbf0adb22478658a1775541dd581bf5f206e0c2945deb45c43bd10f7`, direct ICD executable `6e01dff661657fbf53359091a334ac4d936daad9d8d6c3c88488c0445a806c54`, production ICD DLL `8e52023101aaaa08f2a76c71b7f015fa5cc5c234c02bdcb77b5a75573eb5920d`. Private Wine WDDM replay SHA-256 `ad761cb9f98fb6bb5ffab320d8eaeee8c3f70f34310a37867214f64b12c6f0a7`; direct ICD replay SHA-256 `86bed59c39fab2f92898af5c1c395b9c2a1f9f3e20812a25660d31e90f234fb5`. Exact approved patch SHA-256 `5664db16e0a954af90bbb0115722c4a3cfd5da25bfb7811f3c5526fff061df15`; code commit `0da97bcdddb86a86d9be0eed6ca920fa00875703`; independent review `vulkan-review-image-view-rebase-5664db16` (approved).

Run: `/root/.t3/worktrees/vgpu-drivers/tmp/runs/merger/sprint-image-view-merge-02`.

## Vulkan · sampler fixture dispatch and quota

Commit timestamp: 2026-11-26T06:17:42+02:00 · `bd8330a` · code evidence record

Strict Werror current-source builds passed for the WDDM fixture, direct ICD fixture, production ICD and public-discovery production DLL; private Wine WDDM and direct ICD replays passed. The controlled WDDM fixture reports maxSamplerAllocationCount=4000, creates all 4000 samplers concurrently across eight workers, rejects the next create with VK_ERROR_OUT_OF_DEVICE_MEMORY, and reuses a freed slot. Fixture checks cover sampler dispatch, validation, unsupported anisotropy, allocator rollback and pairing, owner checks and device teardown. Both production DLLs contain no vkCreateSampler or vkDestroySampler dispatch strings. This is fixture-only allocation and dispatch evidence: public sampler rows remain Unassessed, GPU sampling remains unadvertised, and native GPU coverage remains open. The public `vkCreateSampler` and `vkDestroySampler` rows stay Unassessed.

Strict Werror build log SHA-256 `4dbcce83e09b5395c65a024194164039e20fa959a4d4ab12d28627cf03364fb2`; WDDM executable `643513d0ed0968925a4ac64ec310e2ea926d92d84627c93fb1968ec4fba4cc68`, direct ICD fixture executable `6e01dff661657fbf53359091a334ac4d936daad9d8d6c3c88488c0445a806c54`, production ICD DLL `a827c9ac80b57df90cd7b16bd1c7b5cc4dedb1b5b94a433afa5f1d2192aa50ff`, and public-discovery DLL `9227ff402f361bb5966e387fc23b97e68e4f1b1f1616c6135f458b4f47e84e44`. Private Wine WDDM replay SHA-256 `6f4d4983c42e8fae93752b29f8073c650a239720d88b080a7aa7e2c249e3d79e`; direct ICD replay SHA-256 `86bed59c39fab2f92898af5c1c395b9c2a1f9f3e20812a25660d31e90f234fb5`. Exact approved code patch SHA-256 `bfc4a293e67113335413d576b4ab57d96d36dd368f7d4fcdf46df773afcd6d0b`; code commit `bd8330ac688cb1fd7e5e93e65be8ee42751580b8`.

Run: `/root/.t3/worktrees/vgpu-drivers/tmp/runs/merger/sprint-sampler-merge-01`.

## Vulkan · fence waiter wakeup fixture

Commit timestamp: 2026-11-26T06:04:10+02:00 · `75c096f` · incremental checklist/evidence update

Added the current-source wakeup regression result to the existing `vkWaitForFences` checklist row. The controlled WDDM fixture confirms a waiter is blocked before successful completion and returns `VK_ERROR_DEVICE_LOST` for the existing render, signal and completion-timeout failure injections. The public status stays Unassessed because physical-device discovery is zero.

Strict Werror fixture build passed (build log SHA-256 `6a77d8714fd6d8d6157659aa9202c5b6d4b36cd7c248e2b1f468180ef14c061b`; executable SHA-256 `539c01c7ffc29ab067bf42b19669885e41b91a3a62b308a9e59b830e6696d84f`). Private Wine WDDM replay exited zero (log SHA-256 `779ffd11c0ac2c06c72b004e51d0c0b2722caa7697200bf450e8a58096651a0d`); Wine printed a missing syswow64 rundll32 startup diagnostic before successful completion. Exact code patch SHA-256 `3b524025618c553a284f9c98b605c523930a58f9e55c0a0c2127692732f04ff0`; code commit `75c096f38e601504ffc130ad1171fee9e5485918`. Synthetic callback evidence only: no native KMD, application-device or GPU qualification.

Run: `/root/.t3/worktrees/vgpu-drivers/tmp/runs/merger/sprint-fence-wakeup-merge-02`.

## Vulkan · descriptor write/copy payload updates

Commit timestamp: 2026-11-26T05:55:16+02:00 · `99a1d72` · code evidence record

Code commit `99a1d72` at 2026-11-26T05:55:16+02:00; exact approved patch SHA-256 `b76ed486860e1a96af9daa791c6e593efefe43f6fcf4d405f7413502d0667643`. Current-source Werror production ICD and WDDM builds passed; private Wine WDDM replay passed (build log SHA-256 `ac213caf52f524e731673def9c151306c38e2e032680ad3af2d6434086d9e739`, replay log SHA-256 `748b59b45e9eca3164a6e345629f6e814715b4dbd0d82305029cf3a40be70157`). Independent review `vulkan-review-descriptor-allocator-b76ed486` (PASS). The controlled fixture verifies uniform-buffer writes and copies across compatible bindings, including zero-count and omitted binding numbers, ordered write/copy behavior, stored payload bytes, command-scope allocator pairing, and out-of-memory atomicity without partial mutation. Descriptor payload preparation initializes its full temporary object before copying member bytes. This is offline synthetic callback evidence; public vkUpdateDescriptorSets remains Unassessed because physical-device discovery is zero. No native KMD or GPU qualification. Run: `/root/.t3/worktrees/vgpu-drivers/tmp/runs/merger/sprint-resume-approved-fixtures-02/candidate-06-descriptor-allocator-fix`.

## Vulkan · binary semaphore ownership and timeline-extension rejection

Commit timestamp: 2026-11-26T05:49:36+02:00 · `330ef09` · code evidence record

Code commit `330ef09` at 2026-11-26T05:49:36+02:00; exact approved patch SHA-256 `1f442afe3181cb1ff35d1b288406514fa6bc0b363b1f4c06200eac026036f0d3`. Current-source Werror WDDM build and private Wine replay passed (build log SHA-256 `5ee17efc1de2789371dfc940563f77edb1dc51db1b180042b5e2890e5288c922`, replay log SHA-256 `519c23b2473f3d3948f2409edb04589dfbc3989bb00064331e489d2a7a910686`). Independent review `vulkan-review-semaphore-lifecycle-1f442afe` (PASS). The fixture created a peer device and binary semaphore, verified foreign-queue signal and wait rejection without backend work or owner-state mutation, then verified matching owner-queue signal/wait succeeds. It also confirmed VK_KHR_timeline_semaphore remains unadvertised and device creation rejects that extension. Offline synthetic callback evidence only; vkQueueSubmit and vkCreateDevice remain Blocked, with no timeline semaphore support or native/GPU qualification. Run: `/root/.t3/worktrees/vgpu-drivers/tmp/runs/merger/sprint-resume-approved-fixtures-02/candidate-04-semaphore-lifecycle`.

## Vulkan · sampled-image fixture prerequisite

Commit timestamp: 2026-11-26T05:45:36+02:00 · `1da46c0` · code evidence record

Code commit `1da46c0` at 2026-11-26T05:45:36+02:00; exact approved patch SHA-256 `7a775f9be0d389c7274006db37154203a5d56d5592f601ebd96f00d3a1754603`. Current-source Werror production ICD, WDDM fixture and direct ICD fixture builds passed. Private Wine WDDM and direct ICD replays passed (build log SHA-256 `361bede35778f766ea98e782a07fb21d80e6ebf0b351c8ea5d712031d1dc1eca`; replay logs `58aa7a372957b73c835280dfb3ba470790861216a7093b29beff41f1c64fd5db` and `86bed59c39fab2f92898af5c1c395b9c2a1f9f3e20812a25660d31e90f234fb5`). Independent review `vulkan-review-fixture-image-usage-7a775f9b-final` (PASS). The controlled fixture advertises sampled usage only for its test profile, queries it, and creates/destroys a sampled-usage image as a prerequisite for later view lifecycle coverage. Production keeps sampled usage disabled by compile-time assertion. This adds no image-view or sampling implementation; public image API rows remain Blocked where applicable. Offline synthetic callback evidence only; no native KMD or GPU qualification. Run: `/root/.t3/worktrees/vgpu-drivers/tmp/runs/merger/sprint-resume-approved-fixtures-02/candidate-03-sampled-image-fixture`.

## Vulkan · rejected submit fence preflight

Commit timestamp: 2026-11-26T05:40:59+02:00 · `055671e` · code evidence record

Code commit `055671e` at 2026-11-26T05:40:59+02:00; exact approved patch SHA-256 `e7cd06f1d0ac21b487584a3866112001486093537a7b2505720f07b6b537308a`. Current-source Werror WDDM build and private Wine replay passed (build log SHA-256 `af352134f3cfc98a5a957adddd8cec223b161af5a8b03197351eb4c9ebf4c925`, replay log SHA-256 `f7b616fed0af297470e253aef59584b9bed53e9df7149a304ea3bbd33459b0ae`). Independent review `vulkan-review-fence-preflight-e7cd06f1` (PASS). The fixture rejected an invalid HOST wait stage while a fence was supplied, verified the fence remained unsignaled and resettable, then signaled it with a successful empty submission without backend work. Offline synthetic callback evidence only; public vkQueueSubmit remains Blocked because physical-device discovery is closed. No native KMD or GPU qualification. Run: `/root/.t3/worktrees/vgpu-drivers/tmp/runs/merger/sprint-resume-approved-fixtures-02/candidate-02-fence-preflight`.

## Vulkan · image binding negative coverage

Commit timestamp: 2026-11-26T05:35:46+02:00 · `a354a8c` · code evidence record

Code commit `a354a8c` at 2026-11-26T05:35:46+02:00; exact approved patch SHA-256 `d7caf9a761638759c5d5a1cd139a1132ff170fb5d78bd04975450881c4980d30`. Current-source Werror WDDM fixture build and private Wine replay passed. Replay log SHA-256 `f7b616fed0af297470e253aef59584b9bed53e9df7149a304ea3bbd33459b0ae`. Independent review `vulkan-review-image-binding-d7caf9a7` (PASS). The fixture rejects a page-misaligned image-memory offset and an allocation one byte below the rounded requirement. These are offline synthetic callback checks only; `vkBindImageMemory` remains Blocked because physical-device discovery is closed. No native KMD, application-device or GPU qualification. Run: `/root/.t3/worktrees/vgpu-drivers/tmp/runs/merger/sprint-resume-approved-fixtures-02/candidate-01-image-binding`.

## Vulkan · C6 compute mapping retry boundary

Commit timestamp: 2026-11-26T05:25:16+02:00 · `1f34d85` · code evidence record

Code commit `1f34d85` at 2026-11-26T05:25:16+02:00; exact approved patch SHA-256 `5d19be95160b7632baa9493baf3421f7e18dfa9300cc9d9f8076796c56b73fd8`. Current-source QMD encoding test passed (log SHA-256 `ebec8f1152ec3cdabc460091d364c6182573ad8c6a2d462baeb5a69720774865`). Clang `-Werror` C6 KMD fixture built successfully (build log SHA-256 `41de5306bac5fd34a3336b243a9b50c25d7708c38fe5e754f6a2630087df9cbc`; executable SHA-256 `174a6f6d2dc771f845470e2cb1e222fa3f0322d84b7a8037f28ffd090ad63fd9`), and the private Wine KMD fixture exited zero (log SHA-256 `abb2efe8c7f809c1a3a35db42bdcddd39229cba49b026a23c9268dc7bec06124`). Independent review `vulkan-review-compute-5d19be95` (PASS).

After an acknowledged virtual allocation, the shared mapping helper poisons the adapter if the returned VA is invalid, map encoding fails, or mapping fails. The controlled fixture injected invalid VA and definitive map rejection at both compute mappings; retries issued no duplicate RPC. It also covered an ambiguous final RPC failure. Map-encoding failure was inspected but not separately injected. Existing reset/teardown is required for recovery.

This is a KMD mapping prerequisite only: a valid typed compute-prepare packet remains `NOT_SUPPORTED` without DMA mutation. It does not implement `vkCmdDispatch`, compute execution or a public capability. The `vkCmdDispatch` catalog row remains Blocked because physical-device discovery is zero. No guest, native KMD, application or GPU qualification. Run: `/root/.t3/worktrees/vgpu-drivers/tmp/runs/merger/sprint-resume-approved-series-01/candidate-04-compute-retry`.

## Vulkan · memory backing synchronization and lifetime

Commit timestamp: 2026-11-26T05:17:09+02:00 · `f4d54cc` · code evidence record

Code commit `f4d54cc` at 2026-11-26T05:17:09+02:00; exact approved patch SHA-256 `999461fa0c07735e780fe04017ace563a7fd76d3ab7431943576f8a148cfb806`. The accepted source tree was `11824650763d645f3eb67b570976dd2900374d3e`, matching the approved patch on parent `01017c5`. Current-source Werror builds passed for the ICD DLL, ICD fixture and WDDM fixture. Binary SHA-256: ICD DLL `51b3253fd4aab4734d677740a3223f64e2896c0b5897ff72f656618ab65e0edb`, ICD fixture `6e01dff661657fbf53359091a334ac4d936daad9d8d6c3c88488c0445a806c54`, WDDM fixture `223fc8f91e435840d39c25300122bcef6fe0a4114ea27bcb8fc2b8f54bf4cb8f`. Checksummed private Wine WDDM and direct ICD replays both exited zero (log SHA-256 `d395111e5e9fe97700401301f52a80feef1681ba232d1be9ee7606795041fe5e` and `86bed59c39fab2f92898af5c1c395b9c2a1f9f3e20812a25660d31e90f234fb5`). Build log SHA-256 `5c0d76dec2e43176b23efd274a52bca95a045d707af0f4bf2ac2d105de75c154`. Independent review `vulkan-review-memory-sync-999461fa` (PASS).

The controlled WDDM fixture passed eight concurrent workers holding 512 distinct allocations and freeing them concurrently, a 1 GiB final-byte mapping, full-heap small-page rejection, rounded exhaustion/reuse, 4096th-slot reuse, callback rollback/unlocked callbacks, guarded copies, backing lifetime and retry. These are host fixture observations with a synthetic backend. They do not establish device memory visibility, cache coherency, native KMD behavior, a public physical device or GPU qualification. Existing catalog statuses remain unchanged: `vkAllocateMemory`, `vkBindBufferMemory`, `vkBindImageMemory` and `vkDestroyImage` remain Blocked; other affected rows retain their existing status.

Source run: `/root/.t3/worktrees/vgpu-drivers/tmp/runs/merger/sprint-resume-approved-series-01/candidate-03-memory-sync`. Sealed replay evidence: `/root/.t3/worktrees/vgpu-drivers/tmp/qualification-queue/vulkan-sprint-g01-memory-sync/current-source-replay`.

## Vulkan · descriptor payload backing allocation

Commit timestamp: 2026-11-26T05:10:30+02:00 · `72eb0c8` · code evidence record

Code commit `72eb0c8` at 2026-11-26T05:10:30+02:00; exact approved patch SHA-256 `09503c001a94c6b6315c356a7d31a077838218b86d4bfbeb861b3fea88eacc62`. Current-source MinGW WDDM fixture build passed with `-Wall -Wextra -Werror`. The built test executable SHA-256 is `3391081609cd85f8214e299f5afde451b52b5956320002b1c3a4244fddfb61fb`; checksummed current-source Wine replay exited zero (log SHA-256 `dc9d298708c32e22b6646b2888e5f4c63df690005817d60b4c040a164e4c4ebd`). Build log SHA-256 `ecbdcdec3f10bdf406cb506ed7c75c22c0b5d912367877755740818fda2a8b87`. Independent review: `vulkan-review-descriptor-storage-09503c00` (APPROVE).

Descriptor sets now reserve zero-initialized per-descriptor payload backing. The fixture fails the second payload allocation after the first set is complete, checks batch rollback, null outputs, allocator allocation/free pairing and quota reuse, then retries successfully. Individual free, pool reset and pool/device destruction release the backing through the shared release path. `vkUpdateDescriptorSets` and publicly observable payload contents remain unimplemented. `vkAllocateDescriptorSets` remains Blocked because production physical-device discovery is zero; other affected public rows retain their existing status. This is synthetic offline Wine evidence, not native, KMD, application-device or GPU qualification.

Source run: `/root/.t3/worktrees/vgpu-drivers/tmp/runs/merger/sprint-resume-approved-series-01/candidate-02-descriptor-storage`. Sealed replay fixture: `/root/.t3/worktrees/vgpu-drivers/tmp/qualification-queue/sprint-resume-G02-descriptor-storage-01/current-source-replay`.

## Vulkan · debug-report callback fixture evidence

Commit timestamp: 2026-11-26T04:58:12+02:00 · `26e9e4e` · code evidence record

Code commit: `26e9e4e` at 2026-11-26T04:58:12+02:00; exact approved patch SHA-256 `c085aa324df90ecc492e093ca5873860471293d6e26d45ec19939b36e43257c5`. Current-source Werror gate-off/gate-on ICD builds, WDDM fixture, direct ICD fixture, host fixture and pinned-loader checks passed. The independent review `vulkan-review-debug-report-c085aa32` approved the exact patch.

The controlled WDDM fixture covered two concurrent Windows submit threads, callback-thread attribution and a bounded rendezvous. Vulkan loader 1.4.363 delivered one ICD-origin create and destroy event each. For an application message, the loader produced two matching application deliveries while the ICD recorded one message entry and one callback invocation; the complete payload was preserved. Muted-control and direct ICD fixtures passed. These are offline Wine/synthetic-backend observations. The three catalog rows remain Unassessed because production physical-device discovery is zero; no native guest, KMD, application-device or GPU qualification is claimed.

Run: `/root/.t3/worktrees/vgpu-drivers/tmp/runs/merger/sprint-resume-approved-series-01/candidate-01-debug-report`. WDDM log SHA-256 `9ac59ae837b6c9bf07072432cf77ddc40718f51217480d7a4dc4da70a14aba68`; direct log SHA-256 `86bed59c39fab2f92898af5c1c395b9c2a1f9f3e20812a25660d31e90f234fb5`; loader-origin log SHA-256 `30ed2040ca5831028784e6db08d35cf28a985a4a77b069c347e903c3c8e40de3`; loader-submit log SHA-256 `d047188d25d3f179a4a75c7ba165042737580e117b0e5581d47ddc91273590ca`.

## Vulkan · external image-format capability fixture evidence

Commit timestamp: 2026-11-26T04:46:50+02:00 · `5908ee2` · evidence-only checklist update

Added row-scoped evidence for `vkGetPhysicalDeviceImageFormatProperties2KHR` from the exact independently reviewed patch (SHA-256 `c06707f0591df5d086000f63e23d2dbf5cbbbf4c8efba9ef6d773d38e85726ce`). Current-source Werror builds passed for gate-off and discovery-gated ICDs, the direct ICD test, the WDDM fixture, and host ICD/test with the documented compatibility shim. Host direct and loader-direct replay passed; the loader's no-physical-device control returned the expected `VK_ERROR_INITIALIZATION_FAILED`. Private Wine WDDM and gate-off direct replays passed.

The fixture covers ordinary R8 linear queries, zero external handle behavior with untouched external output, nonzero Win32, Win32 KMT, D3D11 texture and D3D12 resource handle cases, `VK_ERROR_FORMAT_NOT_SUPPORTED`, zero feature/export masks, compatible-handle output, zeroed image properties, invalid format and pNext preservation. It uses a synthetic backend and does not establish production adapter identity or physical-device results. The row remains Unassessed; external-capability extensions and Vulkan 1.1 entry points remain gated. No native guest, KMD, external import/export, application or GPU qualification is claimed.

Build log SHA-256: `268d233eb935709c9d81a8d7801b40c18b4e384daceda96e0861acadb8aff005`. Host direct: `2417fc46ab04ba1c053382cd3d3d99443834c9ba9bcfdcf153cf9face5a082c8`. Host loader-direct: `d82e3e3a157280d6c58f1eb8fe949ec337df55c8ada0bd08771321c5b4a2dce8`. Wine WDDM: `7b96b2c3f388764a05a854f5f7dcc79745761682068c74c90f6c68511d6f8287`. Wine direct: `2be1970ecb2909f64aae7424dd52f84cbc13d6f9dd5d1271390e652650bc0871`.

Independent review: `vulkan-sprint-merge-external-image-c06707f0` (PASS).

## Vulkan · C6 compute-prepare validation prerequisite

Commit timestamp: 2026-11-26T03:56:05+02:00 · `cfe6eb2` · prerequisite evidence only

Integrated the exact reviewed WDDM C6 patch `c4f782c7b6826595d0cebff9d4fbf502887c1faea3e79a06e7993008a18acfd8`. Current-source replay on `0ab54d2ce7f0887131113e7e0e777b2071f37472` produced tree `9d49a339fe3250a58c49a2e5b73a24602f88deec`, matching the approved prediction. The initial build omitted `-Werror`; it is retained separately and is not counted as Werror evidence. A fresh output directory was built with four Clang compile invocations each carrying `-Werror` and the warning suppressions from the reviewed build, then the resulting executable passed the private Wine C6 fixture with a separate prefix.

The controlled fixture confirms a valid typed compute-prepare packet returns `STATUS_NOT_SUPPORTED` without DMA mutation; malformed dispatch, ranges and allocation roles reject. Existing clear and ordinary draw callbacks pass, while geometry, SPIR-V and Vulkan-copy packets remain rejected by their default gates. The Wine setup emitted a syswow64 rundll32 diagnostic before successful exit.

This establishes a KMD validation boundary only. It does not implement compute execution, texel buffers, image views, shader consumption or readback, and makes no public Vulkan capability claim. No Vulkan API function row received credit. The patch does not change execution or public feature gates. The offline tests do not exhaust malformed packets or enabled feature configurations. No native device, KMD hardware, application or GPU behavior is qualified.

Independent review: `vulkan-review-c6-prepare-c4f782c7` (APPROVE, validator boundary only).

## Vulkan · command and transfer evidence additions

Commit timestamp: 2026-11-26T03:40:47+02:00 · evidence-only checklist update

Added six individually scoped, independently approved observations to the existing Vulkan row descriptions. The exact approved wording is also recorded in `accepted-row-evidence.json`; statuses and existing Blocked explanations were preserved. The four command-pool/buffer observations share one controlled Wine WDDM fixture replay, and the two transfer observations share one replay. They are not six independent runs.

Evidence is tied to test source commit `84ec77a1438c0bbe45084e2880558b734d8b7169` and tree `95cc63ce0ddbda83b4c4e53e10aa7dcd2f73e187`; the archived WDDM log SHA-256 is `21808b18e827b538f74b05e16f773e8854a86140a043447e1c23510e797ede7f`. The reviewed source fixture ran under Wine with a synthetic backend, not native hardware. Current source adds the separate debug-utils label fixture as a pure insertion; the reviewed command/transfer fixture text remains unchanged. The pool and transfer observations do not independently prove resource reclamation. For `vkCmdUpdateBuffer`, the intervening fill overwrites most of the maximum update, so the final byte check verifies only the surviving first maximum-update byte and the small-update regions, not the full maximum-update payload.

`vkAllocateCommandBuffers`, `vkCmdFillBuffer` and `vkCmdUpdateBuffer` remain Blocked with their existing zero-physical-device explanation. The other three rows remain Unassessed. No native device, native KMD, public-device or GPU qualification is claimed.

Independent review: `vulkan-review-command-transfer-six-84ec77a` (all six additions approved).

## Vulkan · gated debug-utils label fixture evidence

Commit timestamp: 2026-11-26T03:28:07+02:00 · `e5a1355` · evidence-only checklist update

Added individual evidence for the six queue/command debug-utils label functions from the exact approved patch `aaa5d9801fbb1652ce5a56947f3cd9592b7814d96ac3b3eef2badc23f982c1df`. The controlled WDDM test invokes each implementation through its `OSVGPU_WDDM_FIXTURE` wrapper; these calls are fixture-wrapper calls, not public Vulkan dispatch. The fixture checks copied labels, active-region/event behavior, bounds, allocation failures, reset/teardown and 10,000 queue cycles. The test asserts null GIPA/GDPA only for queue-begin and command-begin; it does not assert null lookup for all six, and it does not exercise public debug-label dispatch.

Current-source Werror ICD/WDDM/direct builds passed. Private Wine WDDM and direct ICD replay passed. WDDM log SHA-256: `bc8a66b4f9cf037cff4fd4b7960826e87f0644e196adfe4cc0b97a48ad5a0fdb`; direct log SHA-256: `f6079e2a4a2482118713fcefdbeb3edb25b34d3cee6e8869cf5fb45f6b17b162`. All six public rows remain Blocked because the ICD exposes zero physical devices. No public debug-label availability/use, native device, native KMD, application or GPU qualification is claimed.

Independent review: `vulkan-review-labels-aaa5d980` (PASS). Current-source code commit: `e5a1355`.

## Vulkan · 24-command offline checklist evidence update

Commit timestamp: 2026-11-26T03:22:32+02:00 · evidence-only documentation batch

Updated 24 existing Vulkan catalog rows using independently reviewed, row-specific descriptions. Seven entries were approved as written and 17 revised descriptions were accepted within the reviewer’s stated scope. The evidence is tied to historical code commit `4572daec564d06f5ca51c0251c31bc6574a8b95d` and tree `b02c6696106cdb54a76ac30e9c646ee3822f5c96`, with exact source and fixture-log hashes retained in the qualification queue. Existing public statuses were preserved, including four Blocked rows and their physical-device-discovery explanations.

The source evidence consists of archived controlled WDDM Wine fixtures and direct-ICD Wine tests. Negative robustness observations are not Vulkan validity guarantees. Native Windows behavior, standalone public-loader behavior where stated, full specification coverage, native KMD, application, GPU, and full API conformance are not established. This is an offline checklist evidence update, not a full API pass.

Independent review: `vulkan-review-checklist-24-97b7ed1` (24 row descriptions scoped; 7 Approve, 17 Revise). Historical source/log integrity and all statuses were checked against the current catalog before updating.

## Vulkan · gated WDDM discovery refresh

Commit timestamp: 2026-11-26T03:12:21+02:00 · `84ec77a`

Integrated exact independently approved patch `1c824c581a84e5e4e38c565298c86e82212bec4aed22d2740ffe347518b71d93` on current source `97b7ed144135c2d054eb14d239a1bb59f219ad1f`; private replay produced tree `95cc63ce0ddbda83b4c4e53e10aa7dcd2f73e187`. Windows C++17 Werror builds passed for the default gate-off production ICD, a separate gate-on macro build, WDDM fixture and direct ICD test. Host shimmed direct and loader-direct tests passed; private Wine WDDM and direct ICD tests passed for both gate-off and gate-on DLL variants.

The fixture uses an injected synthetic backend for generic/group/LUID enumeration, failed-probe omission, count and bounds handling, tooling gates, transaction rollback, repeated and concurrent queries, and allocator-failure rollback. The host runner uses the packet’s Windows compatibility shim. Wine and host fixture passes do not demonstrate real adapter discovery. The production default WDDM discovery gate remains disabled.

Evidence was added to the individual physical-device enumeration, group enumeration and tooling rows. Their public statuses remain unchanged and Unassessed. No native device, native KMD, public-loader device, application or GPU qualification is claimed.

Independent review: `vulkan-review-discovery-1c824c58` (APPROVE). Current-source integration: `vulkan-sprint-merge-discovery-1c824c58`.

## Vulkan · descriptor pool and set lifecycle

Commit timestamp: 2026-11-26T03:02:45+02:00 · `a2274d4`

Integrated exact independently approved patch `bb54244e8c8122eb9dd1a697fe13148d195302680912f8779a55d4e0600c3655` on current source `6b13799179c24ba23cc50193a1b16c1fd962ad44`; private replay produced tree `824e38c075d1bf0bfab2fd2d469a99b40661deb2`. MinGW C++17 Werror production ICD, WDDM fixture and direct ICD fixture builds passed. Private Wine WDDM fixture and production direct ICD replays exited zero.

The controlled fixture covers maintenance1 pool/set quotas, duplicate pool-size aggregation, partial-batch allocation OOM rollback and retry, reset/reuse, FREE-bit and null-handle frees, borrowed layout ownership, allocator inheritance, compatible callbacks and callbacks outside the device lock. Independent evidence was added to each of the five individual command rows. The fixture did not exercise simultaneous operations on distinct pools; that case is based on lock/ownership inspection only.

`vkAllocateDescriptorSets` remains Blocked because production physical-device discovery is zero. The other four public rows remain Unassessed. No native KMD, application, public-device or GPU qualification is claimed.

Independent review: `vulkan-review-pools-bb54244e` (no blocking defect; distinct-pool concurrency not replayed). Current-source integration: `vulkan-sprint-merge-pools-bb54244e`.

## Vulkan · core sparse image requirements query

Commit timestamp: 2026-11-26T02:57:33+02:00 · `61b4e66`

Integrated exact independently approved patch `df363784e039ea7309061e2d495b9457dff79b687db96a72eb35447404f8d383` on current source `6cec667ea819fd520c7ea3794b375981e3f429e3`; private replay produced tree `cacb379dfa601c025415e4929ce790173398bc21`. MinGW C++17 Werror production ICD, WDDM fixture and direct ICD fixture builds passed. Private Wine WDDM and production direct ICD replays exited zero.

The controlled fixture exercises core `vkGetImageSparseMemoryRequirements` through GIPA and GDPA, including an extension-disabled device. Count-only and non-null canary queries on valid non-sparse images report zero requirements and preserve caller output. Sparse-binding plus sparse-residency image creation remains rejected by the current profile. Existing `vkGetImageSparseMemoryRequirements2KHR` coverage remains separate.

The individual core row remains Unassessed because production physical-device discovery is zero. This does not implement sparse-resident image creation, backing memory or nonzero sparse requirements, and makes no native KMD, application or GPU qualification claim.

Independent review: `vulkan-review-core-sparse-df363784` (PASS, with stated positive-capacity test limitation). Current-source integration: `vulkan-sprint-merge-sparse-df363784`.

## Vulkan · overlapping debug-utils callback fixture

Commit timestamp: 2026-11-26T02:43:41+02:00 · `a734caa`

Integrated exact independently approved fixture-only patch `66a900b1e4db5194df95a0972672ec3b064106cce6e0f8218a5dd563356d33cb` on current source. Current-source MinGW C++17 Werror WDDM fixture build passed and isolated private Wine replay exited zero. The fixture ran two worker threads with 1,000 submissions each and observed 2,000 callbacks, a peak of two active callbacks, and zero rendezvous failures. Worker threads joined before messenger and event teardown.

This demonstrates overlap within callback invocations only. It does not claim deterministic scheduling, concurrent object mutation, or production extension exposure. `vkSubmitDebugUtilsMessageEXT` remains Unassessed; physical-device discovery is closed and the extension gate remains closed. No native, public-loader, application or GPU qualification is claimed.

Independent review: `vulkan-review-overlap-66a900b1-private` (PASS). Current-source integration: `vulkan-sprint-merge-overlap-66a900b1`.

## Vulkan · descriptor and pipeline layout locking stress

Commit timestamp: 2026-11-26T02:30:36+02:00 · `1c0b72a`

Integrated exact independently approved patch `4c1129d6b66b67b34a924f908875872a2aef1b208fed6feb0993562bdf2c1624` on current source. Applying it after metadata release commit `66c8eba` produced tree `ac4266896f4b10878098012b0c65ddaea939a977`, matching the independently predicted current tree. MinGW C++17 Werror production ICD, WDDM fixture and direct ICD fixture builds passed; private Wine WDDM stress and direct ICD replay exited zero.

The WDDM fixture runs three workers on distinct handles: one creates/destroys descriptor-set layouts and two create/destroy pipeline layouts while snapshotting a stable input. A common event releases them together and waits are bounded. Layout registry insertion, lookup, unlink and teardown detachment use the device SRW lock; allocator callbacks run after unlocking.

This is stress coverage, not proof of a deterministic interleaving or a negative-control failure. It does not test destruction of the input while in use, concurrent device teardown, or system-malloc failure injection. Vulkan device-destruction external synchronization still applies. The four individual layout rows remain Unassessed because physical-device discovery is closed. No native, public-device, application or GPU qualification is claimed.

Independent review: `vulkan-review-layout-locking-4c1129d6` (no blocking findings). Current-source integration: `vulkan-sprint-merge-locking-4c1129d6`.

## Vulkan · gated debug-utils object metadata

Commit timestamp: 2026-11-26T02:22:52+02:00 · `61a1051`

Integrated the exact approved patch `e8969d5826713976adbafb2d3bd1f14c3a4a39edc3d2b27c02eef46cd3578750` on current source. Its private-index replay on `6e47570` produced the independently predicted tree `65f0706e67c9e42fddd1e36abeee8b95c4d9f087`; the resulting current-base diff matched the independently regenerated `9fd3f640` comparison exactly. MinGW C++17 Werror production ICD, WDDM fixture and direct ICD fixture builds passed. Private Wine WDDM metadata fixture and production direct ICD replay exited zero.

The WDDM fixture covers copied/replaced/removed names and binary tags, live-object ownership, replacement OOM rollback preserving prior metadata, allocator cleanup, object destruction and device teardown. It exercises device, queue and event, not every supported handle type or all allocation failure sites. Several object list mutations do not use the metadata sync lock, so concurrent object creation/destruction safety is not established. Deferred memory and failed backend buffer destruction may retain metadata until physical release/device teardown.

Individual rows `vkSetDebugUtilsObjectNameEXT` and `vkSetDebugUtilsObjectTagEXT` now carry this offline evidence and remain Unassessed. Production GIPA/GDPA remain closed and `VK_EXT_debug_utils` is not advertised. No public loader, guest, real WDDM driver, native KMD, application or GPU qualification is claimed.

Original approved patch SHA-256: `e8969d5826713976adbafb2d3bd1f14c3a4a39edc3d2b27c02eef46cd3578750`. Independent review: `vulkan-review-metadata-e8969d58` (PASS WITH SCOPE LIMITS). Current-source integration: `vulkan-sprint-merge-metadata-e8969d58`.

## Vulkan · command-pool trim regression coverage

Commit timestamp: 2026-11-26T02:12:22+02:00 · `985e3fb`

Integrated the exact independently approved test-only patch `3d9074870dec93f07c9186e88582bdcc050471f6ee530fd3c3a3448d239df414` on current source. MinGW C++17 `-Wall -Wextra -Werror` WDDM fixture build passed, and the isolated private Wine WDDM replay exited zero with the `vkTrimCommandPoolKHR` pass marker. No production ICD implementation was changed.

The controlled maintenance1 fixture enables `VK_KHR_maintenance1`, uses a command pool created with `RESET_COMMAND_BUFFER_BIT`, resets a completed recorded primary and verifies this implementation’s allocator free counter increases, then records another executable primary and trims with flags zero. It checks allocator counters, ordered transport copies, resulting bytes and adjacent canaries after submission. The counter assertions capture this implementation’s immediate release behavior, not a Vulkan requirement that reset with flags zero must release allocations.

Individual evidence was added for `vkResetCommandBuffer` (public status remains Blocked) and `vkTrimCommandPoolKHR` (public status remains Unassessed). Physical-device discovery remains closed. This is offline CPU/Wine evidence only; no native driver, public device, Vulkan 1.1 core alias, application or GPU qualification is claimed.

Independent review: `vulkan-review-trim-3d907487` (PASS for this test-only patch). Current-source integration: `vulkan-sprint-merge-trim-3d907487`.

## Vulkan · descriptor and pipeline layouts

Commit timestamp: 2026-11-26T01:56:26+02:00 · `4572dae`

Integrated exact approved patch `ddf32d96e9b71042601a4aa45b93e1275035c79c86b9042175a3ab0565dacc34` on current source commit `219dd3986ccf3bd22d0538cbb8851cdfeeb815e4`; current replay tree matched the independently predicted `b02c6696106cdb54a76ac30e9c646ee3822f5c96`. MinGW Werror production ICD and WDDM/direct fixture builds passed. Private Wine WDDM passed with the debug-utils and descriptor/pipeline-layout fixtures active; the direct ICD fixture exited zero.

The four individual create/destroy rows cover descriptor-set and pipeline layouts, including copied bindings and push ranges, validation/limits, allocator rollback and ownership. Their public status remains Unassessed because physical-device discovery remains closed. This is offline fixture evidence only; no public device, native KMD, application or GPU qualification is claimed.

Exact approved patch SHA-256: `ddf32d96e9b71042601a4aa45b93e1275035c79c86b9042175a3ab0565dacc34`. Independent review: `vulkan-review-layout-ddf32d96`. Current-source integration: `vulkan-sprint-merge-layout-ddf32d96`.

# Changelog

## Vulkan · gated debug-utils messenger callbacks

Commit timestamp: 2026-11-26T01:41:06+02:00 · 2026-11-26 01:41:06 EET (UTC+02:00) · `3e46bdc`

Integrated the exact independently approved patch `cf8b54912b26665d73da6d5a7985aaca1a3cd17e59d2cee13d406295b61e0bed` on current source. It reconstructs the review’s original tree `bb3ff79b10c40fed9ba9ff8063bb821ce38992c6` from base `f67169ae9b5dad40361e095a3c0dc2c7ece2dc55`; current replay from `7ec9e37` included the prior accepted event/shader changes and applied the exact patch unchanged. MinGW Werror production ICD and WDDM/direct fixture builds passed; private Wine WDDM and direct ICD fixture replays exited zero.

The controlled WDDM fixture covers messenger create/destroy pNext callback order, severity/type selection, callback data preservation, owner checks, OOM, allocator compatibility and cleanup. `VK_EXT_debug_utils` remains gated: no public advertisement or qualification is established. The review notes the direct ICD replay lacks explicit gate-specific assertions and allocation-scope distinctions were established by source inspection, not runtime discrimination. Physical-device discovery remains zero; no native KMD, guest, application or GPU behavior is claimed.

Independent review: `vulkan-review-debug-utils-cf8b5491` (PASS for the gated internal change). Current-source integration: `vulkan-sprint-merge-debug-utils-cf8b5491`.

Checklist correction: `vkSubmitDebugUtilsMessageEXT` now has an individual row entry. The controlled WDDM fixture verifies severity/type filtering and unchanged callback payload pointer forwarding, including nested labels and objects. This does not claim concurrent submission; public status remains Unassessed and the extension gate stays closed. A separate supplemental private-Wine direct-ICD check on production DLL SHA-256 b3d6330082372e884f986e1191fe8a91804889ade95c9a19beacac61cffcc48d verified absent enumeration, rejected enablement, and null GIPA for all three messenger commands; the original review lacked those gate-specific assertions, and no public-loader/native test is claimed.

## Vulkan · host event allocator compatibility

Commit timestamp: 2026-11-26T01:28:07+02:00 · 2026-11-26 01:28:07 EET (UTC+02:00) · `849a3df`

Integrated independently approved patch `e37d8e99a856b5cdf4c4fe782477d618c2a775645c4f1d4c06504746110a3d10` unchanged on current source. It applies to reviewed base `77fd617ffc058b9e5c6c58499983745f7907b205` and reconstructs tree `de2ad5605ae4fb433de050129b08f9666220c8a1`; current replay changed only the reviewed ICD and WDDM test paths. MinGW Werror production ICD, WDDM fixture and direct ICD fixture builds passed. Private Wine WDDM and direct-loader fixtures exited zero.

The event fixture covers explicit compatible destroy callbacks with distinct addresses and user data; saved callback lifetime; null allocator fallback from device to instance; null-destroy semantics; owner validation and teardown. Its private test allocator exercises 256-byte alignment, reallocation growth, zero-size release and OOM retention. Event objects themselves require natural alignment and do not reallocate. Both `vkCreateEvent` and `vkDestroyEvent` have individual offline evidence; public status remains `Blocked` because physical-device discovery is zero. No native KMD, guest, application or GPU qualification is claimed.

Independent review: `vulkan-review-event-e37d8e99` (PASS). Current-source integration: `vulkan-sprint-merge-event-e37d8e99`.

## Vulkan · shader module lifecycle

Commit timestamp: 2026-11-26T01:14:41+02:00 · 2026-11-26 01:14:41 EET (UTC+02:00) · `77fd617`

Integrated independently approved patch `1e59a71eb34fe971b3bac513a65a136283f430a491d05e99ec82c708b3c9b7bc` unchanged on the exact reviewed base; private reconstruction reproduced tree `b006b0181f331a35a13a561f83fe89627a6fe1f4`. MinGW Werror production ICD, WDDM fixture and direct ICD fixture builds passed. Private Wine WDDM and production direct ICD replays exited zero. The fixture covers module dispatch, byte-copy ownership, create contract, OOM/rollback, all five allocation scopes, compatible destroy callbacks, ownership and teardown.

A separate validated fixture artifact contains 92 little-endian words and passed `spirv-val --target-env vulkan1.0` with exit 0. This does not mean the production ICD validates SPIR-V semantics. Both public shader-module rows remain `Unassessed`: physical-device enumeration is zero. The patch stores module bytes/lifetime only; no shader or pipeline compilation, native execution, KMD, guest or GPU qualification is claimed.

Independent review: `vulkan-review-shader-1e59a71e` (APPROVE). Current-source integration: `vulkan-sprint-merge-shader-1e59a71e`.

## Vulkan · opaque pipeline cache lifecycle

Commit timestamp: 2026-11-26T00:55:21+02:00 · 2026-11-26 00:55:21 EET (UTC+02:00) · `ca16ed1`

Integrated independently approved patch `78003c082bba4bd123dca8654533735dcef987a8a59736812255f678ce04e3e9` unchanged on current source. The private replay from the original reviewed base reproduced tree `4f492b152d2dc2febc118708587bde281ba90a97`; replay on current docs-only HEAD `662de77` produced tree `dfd49d60f8f164ada04b8edc0843ec69d9bc5e33`. Werror production ICD, WDDM fixture and direct ICD fixture built; private Wine WDDM cache and direct ICD replays exited zero.

The four core pipeline-cache rows have separate offline evidence for creation, destruction, data retrieval and merge. Coverage includes CACHE-scope allocator precedence and failure, compatible header/UUID and opaque-byte round-trip, partial retrieval, owner/lifecycle behavior, compatible callback wrappers, OOM atomicity, and the `a`, `b`, `ab` overlap/canary case. All four public API rows remain `Unassessed`: production physical-device enumeration is zero. This implements cache lifecycle and opaque storage only; it does not compile graphics or compute pipelines, create native cache entries, or qualify native KMD, guest or GPU behavior.

Independent review: `vulkan-review-cache-v2-78003c08` (approved for stated cache scope). Current-source integration: `vulkan-sprint-merge-cache-78003c08`.

## Vulkan · controlled physical-query and tooling discovery gates

Commit timestamp: 2026-11-26T00:30:33+02:00 · 2026-11-26 00:30:33 EET (UTC+02:00) · `df58662`

Integrated independently approved patch `d84c7f0d1487f6a6cbfcdd5a786150b78a07a13e40eda3187d881ad9edd5b2a1` on the exact reviewed base and tree. Current-source Werror builds passed for the production Windows ICD, generic ICD fixture and WDDM fixture. Host direct ICD and loader-direct replays passed. Private Wine WDDM physical-query and ICD direct fixtures passed. The WDDM fixture checked failed-probe omission, count-only and bounded physical-device/group enumeration, generic/per-LUID handle identity, tooling extension enumeration/truncation, and enabling tooling on the controlled device. The direct zero-device fixture checked all seven properties2 KHR lookup routes and output-chain behavior; the five existing requirements/bind2 KHR aliases remain present and gated by their enabled extensions.

Wine's instance-extension enumeration did not list `VK_LUNARG_direct_driver_loading`; the supplemental Wine loader-direct fixture consequently exited 3 at its instance-creation assertion. Host loader-direct passed. This is a Wine loader environment limitation, not a code qualification result.

All nine affected public function rows remain `Unassessed`. The production ICD still enumerates zero physical devices. The controlled WDDM device is fixture-only; no public physical discovery, native KMD/guest/application/GPU execution, tool availability, or Vulkan conformance is qualified.

Independent review: `vulkan-sprint-review-physical-d84c7f0d` (APPROVE, offline scope). Current-source integration: `vulkan-sprint-merge-physical-d84c7f0d`.

## Vulkan · KHR requirements and binding dispatch

Commit timestamp: 2026-11-26T00:11:56+02:00 · 2026-11-26 00:11:56 EET (UTC+02:00) · `fd7421a`

Integrated the independently accepted patch `d75978867e1f1d8d24b945a1e12c6c1e5973e5d6a6afd4eb8e6c98742519de49` on the exact reviewed base. Werror production ICD, controlled WDDM fixture, direct loader, and both typed reviewer controls built; the four current-source Wine runs exited zero. GIPA resolves all five available KHR names; GDPA gates each family by its separately enabled extension. The sparse requirements query returns zero for legal non-sparse images without modifying output entries. Requirements2 delegates to existing legacy queries; bind2 validates and processes entries in order.

Coverage limits: no single-extension-enabled runtime cases; requirements2 output `pNext` was null, and non-null supported structures were not tested. No dedicated-allocation provider is advertised. Bind2 failure-in-the-middle was not independently probed. Public physical-device enumeration remains zero, and native device/KMD/application/GPU qualification remains open.

Independent review: `vulkan-sprint-review-requirements-v3` (ACCEPT with coverage limitations). Current-source integration: `vulkan-sprint-merge-requirements-v3`.

## Vulkan · bounded linear image transfers

Commit timestamp: 2026-11-25T23:47:27+02:00 · 2026-11-25 23:47:27 EET (UTC+02:00) · `c2c156b`

Integrated the independently approved image-transfer patch `ceed9341428ab7a4cf332f5b51a8b0c0fe2a6a71e91bee9358768f4bbadbdbdb` on current source. Werror production ICD, public/WDDM/C6 fixtures, direct-loader fixture, wire and byte tests built; the private Wine public, direct and C6 replays passed. The expected-negative image-offset mutant failed at the intended source-offset assertion. The offline profile adds bounded R8_UNORM linear 1D/2D image creation/binding/layout, buffer-image and image-image transfers, and selected image barriers with maintenance1 enabled. Affected public API rows remain Blocked while physical-device discovery is closed. No native KMD, public physical device or physical GPU qualification is claimed.

Independent review: `vulkan-sprint-review-370`. Current-source integration: `vulkan-sprint-merge-370`.

## Vulkan · host event lifecycle

Commit timestamp: 2026-11-25T23:43:00+02:00 · 2026-11-25 23:43:00 EET (UTC+02:00) · `97bdc98`

Integrated the independently approved host-event patch `97957e3561226c5f7d1b3b8b3cadd17374fa81202ccc46ee6190b797e78d029e` on current source. Werror production ICD, C6/WDDM objects, public fixture, wire and byte fixtures built. Private Wine public/C6/direct-loader tests passed; old-351 dispatch and event initial/reset-state mutants failed at expected assertions. The controlled offline profile covers `vkCreateEvent`, `vkDestroyEvent`, `vkGetEventStatus`, `vkSetEvent` and `vkResetEvent`, allocator callbacks, ownership, state and teardown. Each public function remains Blocked because physical-device discovery is closed. No native KMD, public device or physical GPU qualification is claimed.

Independent approval: `vulkan-sprint-review-365`. Current-source integration: `vulkan-sprint-merge-365`.

## Vulkan · secondary command-buffer replay

Commit timestamp: 2026-11-25T23:37:28+02:00 · 2026-11-25 23:37:28 EET (UTC+02:00) · `1cba862`

Integrated the independently approved secondary-command increment (patch SHA-256 `809b65915a1c8d754b77e7d00193ce6710ba59ad852c5e5978eca34f7c9b6e99`, review368) on current source after transfer326 was already present. Current-source replay tree `23604eb29c792624da7c7fb09f45df8017fa8c40`. Werror production ICD, C6 and WDDM objects, public fixture, wire and byte fixtures built; private Wine public/C6/direct-loader fixtures passed, including expected-negative old-326 assertion. The transfer-only profile covers secondary allocation/inheritance, usage flags, copied execute arrays, ordered secondary replay, nesting/direct-submit rejection, dependent-primary invalidation and one-time completion. Offline callback/CPU evidence only: public physical-device discovery remains closed; native KMD, coherency and physical GPU behavior remain unqualified.

Independent review: `plan5-vulkan-secondary-review-368`. Code commit `1cba862`; current-source integration and evidence: `vulkan-sprint-merge-351`.

## Direct3D 10 · format-support query error contract

Commit timestamp: 2026-11-25T21:33:13+02:00 · 2026-11-25 21:33:13 EET (UTC+02:00) · `8a627b9`

Integrated the reviewed CheckFormatSupport error-contract increment. Current-source Werror SDK/WDK DLL and full UMD draw regression built; Wine replay passed 8,795 focused format-query checks and the dependent 43,643 multisample checks across typed D3D10/10.1/11 callback tables. Null output reports `E_INVALIDARG`; nonexistent, UNKNOWN and reserved format IDs report `E_FAIL`. Invalid-device and absent-callback paths remain safe, output guards and existing profile bits are preserved, and both expected-failure controls reached their intended assertions. This does not close the broader mandatory-format capability gaps. CPU/Wine callback evidence only; no native guest, runtime-created D3D device or physical GPU behavior is qualified.

Exact patch `8fe1e11f636904e792ee1c5d80f39d49e79688492bc0ddb6c96edade1900e030`; independent review `plan5-format-query-review-362`; current-source integration `plan5-format-query-merge-363`.

## Direct3D 10 · multisample quality query contract

Commit timestamp: 2026-11-25T21:22:37+02:00 · 2026-11-25 21:22:37 EET (UTC+02:00) · `96d0f50`

Integrated the reviewed CheckMultisampleQualityLevels query-contract increment. Current-source Werror SDK/WDK UMD DLL, focused query fixture and full draw regression built; private Wine replay passed 43,643 checks across 121 SDK format identities, ten sample-count values, retained 4x gates, prior-loss states and typed D3D10/10.1/11 callback tables. A known format at sample count one returns one quality level independently of resource support; unsupported counts return zero, and invalid formats or null output report `E_INVALIDARG`. Existing 4x D24 and gated RGBA8/sRGB results remain. The original-base and format-validation-bypass negatives failed at their intended caller-visible assertions. This adds no MSAA resource support or D3D11 admission. CPU/Wine callback evidence only; native guest, runtime-created D3D device and physical GPU behavior are unqualified.

Exact patch `ca70e745e45709102c59ef274b66c9ecfe8f91bc461a3029ba631b67bf31d820`; independent review `plan5-multisample-review-358`; current-source integration `plan5-multisample-merge-361`.

## Vulkan · bounded transfer command recording

Commit timestamp: 2026-11-25T21:17:18+02:00 · 2026-11-25 21:17:18 EET (UTC+02:00) · `01b0503`

Integrated the reviewed transfer-command increment on the accepted buffer-memory, byte-encoder and synchronization chain. Current-source Werror production ICD, public/direct fixtures, C6 callback fixture, KMD object and wire tests built. The guarded host byte oracle passed 28,680 cases; private Wine public, C6 and direct-loader replays exited zero. The single synchronous transfer queue records update payload bytes at command-record time, orders copy/update/fill/barrier work, enforces bounded updates and supported transfer/host barrier ranges, and exposes maintenance1 trim for eagerly freed pool storage. Staging is completed before destination writes; post-start transport failure latches device loss. This is callback-model evidence only: public physical-device discovery remains closed, and native KMD, GPU cache coherency, installed ICD, native application and physical GPU behavior are unqualified.

Exact patch `247ccf145c9c495e6dccc8fc0f108a5f8095d7aa00481fc4ca091c19f1132a66`; independent review `plan5-vulkan-transfer-review-355`; current-source integration `plan5-vulkan-transfer-merge-357`.

## Direct3D 10 · CheckCounter error contract

Commit timestamp: 2026-11-25T21:09:48+02:00 · 2026-11-25 21:09:48 EET (UTC+02:00) · `31905a6`

Integrated the independently reviewed no-counter capability-query patch. Current-source Werror SDK/WDK production UMD DLL and fixture builds passed; private Wine replay passed 376 checks across typed D3D10/10.1/11 callback tables and the full UMD draw/lifetime regression. The 18 optional runtime counter identifiers return `DXGI_DDI_ERR_UNSUPPORTED`; identifiers outside that range, including unadvertised device-dependent IDs, return `E_INVALIDARG`. Outputs and canaries remain untouched on failure, callback core identity is preserved, device-loss and missing-callback cases are safe, and `CheckCounterInfo` still advertises zero counters. The original-base and invalid-ID classification negatives exited 3 at their intended assertions. No counter measurement or D3D11 admission is added; CPU/Wine callback evidence only, with no native guest, installed ICD or physical GPU qualification.

Exact patch `84d56df1b97dd4e5877d03e363754766e388cfef7af5f9b0f550cf8ef95641e5`; independent review `plan5-counter-review-349`; current-source integration `plan5-counter-merge-354`.

## OpenGL · evaluator attribute state

Commit timestamp: 2026-11-25T20:49:04+02:00 · 2026-11-25 20:49:04 EET (UTC+02:00) · `6312930`

Integrated the independently reviewed evaluator attribute-state patch in the unique `tests/gl_rules/evaluator_attrib.mk` fragment. Current-source Werror production ICD and nine fixtures built; seven positive private Wine replays passed, including 1,119 checks across 18 evaluator targets. `GL_EVAL_BIT` restores Map1/Map2 enable flags, grids and `AUTO_NORMAL`; map definitions are outside attribute groups and persist across push/pop. The fixture covers EVAL/ALL/ENABLE/CURRENT masks, nested state, queries, lists and current evaluator consumers. The original-base and enable-clear mutation negatives exited 3 at their intended assertions with `GL_NO_ERROR`. The decoded shader contract matches accepted logic code, so the earlier shader matrix was reused; no new matrix ran. This is bounded CPU/Wine state evidence, not evaluator pixel output, full evaluator API, public installed ICD, native guest or physical GPU qualification.

Exact patch `5252beb2ece2c599819a5c2dd8e3335844952c49a152c650f77fc1a0ec8398e8`; independent review `plan5-evaluator-review-341`; current-source integration `plan5-evaluator-merge-343`.

## OpenGL · viewport and attribute group state

Commit timestamp: 2026-11-25T20:31:52+02:00 · 2026-11-25 20:31:52 EET (UTC+02:00) · 6c069c2

Integrated the reviewed current-base viewport/attribute increment in a dedicated tests/gl_rules/attribute_groups.mk fragment. The current-source Werror ICD and nine fixtures built; private Wine replay passed 71 attribute/viewport checks plus hint, TexGen, color-attrib, feedback-edge and selection regressions. Seven positive fixtures passed and two expected-negative viewport assertions exited 3. The tested state covers viewport arguments and display-list execution timing; GL_VIEWPORT_BIT restores viewport/depth range; GL_TRANSFORM_BIT restores matrix mode, normalize and clip state while matrix contents remain changed; GL_POLYGON_BIT restores cull enable, face and winding. Group masks and GL_ALL_ATTRIB_BITS are checked. A pre-existing cull_face display-list behavior remains outside this increment, so full polygon list behavior is not claimed. The decoded production shader contract matches the accepted logic source and permits reuse of the earlier matrix only; no new shader matrix was run. No native guest, public installed ICD, rendered pixels or physical GPU result is claimed.

Exact patch 8d9eb782f2de906087be0bae6e2db463790843fbd57b36d3430d6148a60e7956; independent review plan5-attributes-review-336; current-source integration plan5-attributes-merge-338.

## Vulkan · controlled fence and binary semaphore synchronization

Commit timestamp: 2026-11-25T20:20:30+02:00 · 2026-11-25 20:20:30 EET (UTC+02:00) · aeca087

Integrated the reviewed sync302 increment after approved buffer-memory and bounded Y8 byte-encoder work. Vulkan 1.0 fence and binary-semaphore entrypoints are routed through instance/device dispatch. The controlled single synchronous transfer queue tracks fence state, initial signaling, reset arrays, wait-any/all and finite/infinite timeouts; binary semaphore batches reserve before work and preserve ordered signal/wait consumption. Queue submission reports success only after the CPU completion event is observed; render, signal or completion-timeout failure latches device loss and wakes blocked waits. Current-source Werror production ICD, public WDDM fixture, direct ICD fixture and C6 callback fixture built; all three controlled Wine replays exited zero. Existing memory/copy, reset/free and empty-submit regression cases also passed. The fixtures do not separately exercise a simultaneous host waiter/backend-loss race; that wakeup path was source-reviewed only. This is a single synchronous queue and offline callback profile. Public physical-device discovery remains zero; generic public Vulkan operation, native KMD, coherency, installed ICD, native application and physical GPU behavior remain unqualified.

Exact patch 800fdf9ca483d8e07227bc13f2d59d3c4b70def877bcd553efa38643ffa5174c; independent review plan5-vulkan-sync-review-331; current-source integration plan5-vulkan-sync-merge-335.

## OpenGL · typed query conversion profile

Commit timestamp: 2026-11-25T19:57:38+02:00 · 2026-11-25 19:57:38 EET (UTC+02:00) · `2ba8a08`

Integrated the reviewed current-base typed query conversion patch. The bounded store covers signed integer saturation, NaN-to-zero and nearest rounding for floating state; boolean output retains zero/nonzero semantics and integer/enum output uses direct casts. Three legal matrix-query cases cover all 16 components, with normalized color, normal and depth paths preserving their explicit conversions. Current-source Werror production ICD and eight fixtures built; six positive Wine fixtures passed, including 1,295 typed-query checks, 1,535 hint checks, 343 TexGen state checks, ten TexGen resource frames, color-attrib and pixel-store/transfer regressions. The legal-query and rounding-to-truncation negatives both exited 3 at their intended assertions. Decoded HLSL and macro/cache/layout/mode contract matches the accepted logic source; this only supports prior shader-matrix reuse, not a new matrix run. Full Get pname coverage remains incomplete. This is CPU/Wine internal evidence only; no native guest, public installed ICD or physical GPU behavior is qualified. Defensive nonfinite/out-of-range policy is not a portable conformance claim. The fixture target is isolated in `tests/gl_rules/query_conversion.mk`; the main Makefile is unchanged and its existing default goal remains `FORCE`.

Exact patch `{patch}`; independent review `plan5-query-current-review-327`; current-source integration `plan5-query-current-merge-330`.

## OpenGL · atomic DrawPixels and CopyPixels resource pixels

Commit timestamp: 2026-11-25T19:44:18+02:00 · 2026-11-25 19:44:18 EET (UTC+02:00) · `2b64963`

Added the reviewed atomic DrawPixels/CopyPixels current-base integration in a unique `tests/gl_rules/pixels.mk` fragment. Current-source Werror production ICD and seven focused fixtures passed internal Wine/resource checks for DrawPixels, CopyPixels, feedback raster preservation/loop closure, selection, pixel-transfer readback, ClearAccum and logic pixels. DrawPixels covered RGBA/index/depth/stencil inputs, transfer, zoom, display lists, depth/stencil tests and writes, masks, scissor and attachment guards. CopyPixels covered color/depth/stencil across D16/D24S8/D32, transfer-once, overlap snapshots, zoom, fragment operations and display-list live source/state; retained front reads are included, while visible front presentation is separate. The original261 and current-tree negative float-index checks failed at their intended GL_FLOAT -1 I_TO_RGBA assertion. V2 comparison confirmed the decoded production HLSL and source contract equal the accepted logic integration; this supports prior matrix reuse, not a new shader-matrix run. Wine requested WARP but reported NVIDIA GTX 470; this is internal resource evidence only. Public `glDrawPixels` and `glCopyPixels` remain Partial; no public WGL/installed ICD, native guest, visible-front-presentation or physical GPU qualification is claimed. Fractional float-index precision remains implementation bounded. The optional GL rule-fragment include preserves the existing Make default goal `FORCE`; `test-gl-pixels` resolves in a dry-run.

Exact patch `5f230cc7ac8bebe63bb43ad136788c7c9983b0a93fe549380e74d89c39732e86`; independent review `plan5-pixels-current-review-324`; current-source integration `plan5-pixels-current-merge-328`.

## OpenGL · advisory hint state and queries

Commit timestamp: 2026-11-25T19:30:56+02:00 · 2026-11-25 19:30:56 EET (UTC+02:00) · `be5f25c`

Added GL 1.1 advisory hint state for all five legal targets and FASTEST, NICEST and DONT_CARE modes, with typed queries, GL_HINT_BIT and ALL_ATTRIB_BITS restoration, unrelated attribute groups, display-list compile/compile-and-execute timing, invalid target/mode checks, Begin/End behavior and stack bounds. Current-source production ICD and hint/TexGen state and resource-pixel fixtures built with Werror. Wine replay passed 1,535 hint checks, 343 TexGen state checks and ten TexGen resource frames. The current-base typed-query negative and snapshot-restore mutation negative exited 3 at their intended assertions. Hints are advisory; smoothing and other rasterization effects are not qualified. The optional end-of-file GL rule-fragment include preserves the existing Make default goal `FORCE`; `test-gl-hint` resolves in a dry-run. Later-version mipmap, compression and derivative targets remain invalid. This is internal Wine/resource evidence only. `glHint` remains Partial; no native guest, public installed ICD or physical GPU behavior is claimed.

Exact patch `ccbbea571913ce9ed64fccb5eb2e5d567590a0babb6831c3c45789840b7fb2e2`; independent review `plan5-hints-current-review-321`; current-source integration `plan5-hints-current-merge-323`.

## Vulkan · bounded buffer and memory transfer profile

Commit timestamp: 2026-11-25T19:09:57+02:00 · 2026-11-25 19:09:57 EET (UTC+02:00) · `11b8f7f`

Added a bounded, transfer-only buffer and memory lifecycle for exclusive buffers up to 16 MiB, 4 KiB requirements, one host-visible/coherent memory type, a 64 MiB heap and a 64-allocation cap. The callback-backed profile covers create/destroy, requirements, allocate/free, bind/map/unmap, flush/invalidate ranges, guarded byte-copy ranges and chunk boundaries, disjoint same-buffer copies, bounds, allocator callbacks and failed-destroy retention/retry. Current-source Werror production ICD and public/direct fixtures, production KMD object and extracted C6 CPU fixture passed. `test_wire` and 28,680 guarded Y8 encoder cases passed; the current controlled Vulkan, C6 callback and direct ICD Wine replays each exited 0. This is offline callback/CPU evidence only. Production physical-device discovery remains closed; no public-device, installed ICD, native KMD, coherency, native application or physical GPU claim is made. Public buffer/memory behavior remains unqualified and `vkCmdCopyBuffer` remains Blocked.

Exact incremental patch `ccb87d19e1299cbd1adee2033c7faca88963290de35a9752484d304e41f4281a`; prerequisite 289 patch `49f67b371f128fe26e101f5673f952e9aea6d1c0aa8c8379249d96853722d945`; independent review `plan5-vulkan-memory-review-312`; current-source integration `plan5-vulkan-memory-merge-315`.

## OpenGL · TexGen planes and generated coordinates

Commit timestamp: 2026-11-25T18:45:54+02:00 · 2026-11-25 18:45:54 EET (UTC+02:00) · `f17828a`

Implemented GL 1.1 texture-generation S/T/R/Q state, object/eye planes, execution-time inverse-transpose handling, display-list plane ownership, attribute restoration and current/raster texture-coordinate queries. Current-source production ICD and five positive fixtures built with Werror. Private Wine replays passed 343 state checks, ten resource frames, Texture1D regressions and 714 texture-level queries; both negative controls exited 3 at their intended assertions. The V2 portability fix changed only two absolute includes in run-local negative copies. Wine requested WARP but reported NVIDIA GeForce GTX 470; this remains internal Wine/resource evidence, not native WARP, public installed ICD or physical GPU qualification. Public TexGen functions remain Partial.

Exact patch `104a0fa662ac0582aa55b10e0bead7ff8646489ff7d1de596fdf25d7bfbe9609`; independent review `plan5-texgen-review-301`; current-source integration `plan5-texgen-merge-305`.

## OpenGL · typed client arrays and interleaved layouts

Commit timestamp: 2026-11-25T18:32:22+02:00 · 2026-11-25 18:32:22 EET (UTC+02:00) · `7a673fa`

Implemented GL 1.1 typed vertex and texture-coordinate pointers (SHORT/INT/FLOAT/DOUBLE), all eight legal color pointer scalar types with normalization, multi-component DOUBLE decoding, unaligned/strided reads and all 14 interleaved layouts. Current-source production and four fixture builds passed with Werror; private Wine replays passed 944 typed/API checks and 83 real target/readback draws, plus edge-array and index-pointer regressions. Both negative controls exited 3 at their expected assertions. Wine requested WARP but reported NVIDIA GeForce GTX 470; this remains internal Wine/resource evidence, not native Windows WARP, a public installed ICD or physical GPU qualification. The public pointer/interleaved APIs remain Partial.

Exact patch `451088450a2bf65b2b823a9e8a2c5d632b1fe0f55f416f997eb47bcc63650a61`; independent review `plan5-client-array-review-298`; current-source integration `plan5-client-array-merge-300`.

## OpenGL · typed 1D/2D texture upload paths

Commit timestamp: 2026-11-25T18:15:29+02:00 · 2026-11-25 18:15:29 EET (UTC+02:00) · `4b11763`

Added tested typed source conversion to supported 1D/2D image and subimage resource paths, including signed/unsigned scalar and color-index mapping, float source-kind retention, bitmap bit order, byte swap, overlapping unpack rows/skips, checked address arithmetic, 1D ignored row state, logical storage/query integration and deferred display-list input ownership. Current-source Werror builds and private Wine replays passed for eleven fixtures. Fractional float-index samples are regression checks only because GL 1.1 leaves fractional precision unspecified; exact -1.0 with zero shift/offset and a four-entry map selecting entry 3 is the portable correction case. The producer275 Basic Render Driver WARP receipt applies only to its exact EXE and was not rerun. Public texture upload APIs remain Partial; explicit border=1, client arrays, public ICD and physical GPU behavior remain open.

Exact patch ccd334d33f766a925aaa8b07455943e90a485a0b42d6174f26336d93b72252ba; independent review `plan5-upload-corrected-review-293`; current-source integration `plan5-upload-merge-297`.

## Vulkan · bounded Y8 byte-copy command encoder

Commit timestamp: 2026-11-25T17:28:38+02:00 · 2026-11-25 17:28:38 EET (UTC+02:00) · `5a9b515`

Added internal NV902D Y8 command encoding for arbitrary byte offsets using 64-byte-aligned/padded allocation views and chunks of 1..65472 bytes. Inclusive 40-bit address endpoints through the final byte at 2^40-1, allocation bounds, geometry, output capacity and overlap are checked; disjoint same-allocation ranges are allowed. Existing RGBA rectangle API signature and format selection are unchanged, and the legacy RGBA endpoint is covered. The independent CPU method decoder/guarded-byte oracle passed 28,680 cases; test_wire, ASan/UBSan and MinGW x64 wire.c Werror object build passed. The original287 endpoint and wrong-format negative controls failed at their expected assertions. This is command encoding evidence only: vkCmdCopyBuffer/full buffer APIs remain Blocked, public physical-device enumeration stays zero, and allocation validity, Vulkan/KMD integration, scheduling, completion, native Y8 and GPU behavior remain open.

Exact final full patch 49f67b371f128fe26e101f5673f952e9aea6d1c0aa8c8379249d96853722d945; independent review `plan5-twod-boundary-review-290`; current-source qualification `plan5-twod-bytes-merge-292`.

## Vulkan · internal empty-recording and no-work submission profile

Commit timestamp: 2026-11-25T16:50:32+02:00 · 2026-11-25 16:50:32 EET (UTC+02:00) · `162b5ea`

The controlled one-pool/primary-buffer profile now accepts valid no-command recordings and zero-batch, empty-batch, and empty-executable-buffer submissions. All batch metadata is checked before backend work; empty records do not replay stale copy state; ordered byte-verified transfer remains intact; no-work cases make no backend calls or allocations; sticky device loss precedes no-work success. Current combined reset+free production ICD and both Vulkan fixtures built with Werror, and controlled callback-byte plus direct DLL-loader Wine replays passed. Three negative controls failed at their intended assertions. The profile also retains reset state/flag and loader-prefix checks, positive-count mixed-null free-array cases, and device-loss/idle tests. This is internal offline evidence only. Public device enumeration remains zero, so public Vulkan calls remain blocked/unqualified; public logical-device admission, fences/semaphores, generic allocation, installed ICD routing, native applications and physical GPU behavior remain open.

Exact patch 62b35968a2668454b2e19ceae3fa03d8e953710418883bec0619b43ee79f6f8b; independent review `plan5-vulkan-empty-review-274`; current-source qualification `plan5-vulkan-empty-merge-278`.

## Vulkan · controlled command-buffer free arrays

Commit timestamp: 2026-11-25T16:34:13+02:00 · 2026-11-25 16:34:13 EET (UTC+02:00) · `ae45ea8`

Fixed the controlled single-primary-buffer `vkFreeCommandBuffers` path to scan the complete positive-count array and ignore null entries, so the live handle is freed wherever it appears. All-null arrays preserve active recording; freeing clears stale recording/dispatch data and permits fresh allocation, loader validation and byte-verified rerecording. Host frees produce no backend callbacks and do not alter source/destination bytes. Current combined reset+free production DLL and both fixtures built with Werror; combined controlled callback-byte and direct DLL-loader Wine replays passed. The independent review approved the exact patch and standalone BASE replay plus two negative controls. Its original verdict sentence saying BASE already contained reset263 was inaccurate; the clarification and archived tree/logs establish standalone review, while current combined reset+free behavior was independently replayed here before commit. VUID 00048 permits null elements but requires a positive array count; no count-zero claim is made. Public physical-device enumeration remains zero, so public `vkFreeCommandBuffers` is Blocked. Secondary buffers, broader allocation, public device admission, installed public ICD, native Windows and physical GPU behavior remain open. Caller ownership, host synchronization and no-pending-buffer preconditions remain.

Exact patch 044c12a051404679fd7560f356ff7a1ba97dd6446a15242db5d2ef89351910c5; independent review `plan5-vulkan-free-review-271` with base clarification; combined current-source qualification `plan5-vulkan-free-merge-272`.

## Vulkan · controlled primary command-buffer reset profile

Commit timestamp: 2026-11-25T16:07:39+02:00 · 2026-11-25 16:07:39 EET (UTC+02:00) · `3a19018`

Added pool and individual primary-command-buffer reset routing for the controlled single-pool profile. Reset preserves the full loader-owned dispatch prefix, handle and owner while clearing inline recording/copy/error state. Individual reset requires the pool RESET_COMMAND_BUFFER creation flag; pool reset does not. Zero and release-resources flags, reset from initial/recording/executable/invalid states, stale-record discard, unchanged callback trace and byte-verified rerecording passed. The current production ICD and both fixtures built with Werror; controlled callback-byte and direct DLL-loader Wine replays passed. Independent BASE, no-op and loader-prefix-overwrite negative controls failed on their intended assertions. Invalid flags/usage return defensive VK_ERROR_UNKNOWN in this fixture, not a claimed Vulkan conformance behavior. Public physical-device enumeration remains zero, so public reset APIs remain blocked. Secondary buffers, broader allocation/free, public device admission, native/public ICD and physical GPU behavior remain open. Callers must externally synchronize and avoid pending command buffers.

Exact patch b41c64df051b8dab206408f76136d8e3d6d8bf1101941371b790db257294e829; independent review `plan5-vulkan-reset-review-264`; current-source qualification `plan5-vulkan-reset-merge-265`.

## OpenGL · logic operations through the fragment fallback

Commit timestamp: 2026-11-25T15:59:28+02:00 · 2026-11-25 15:59:28 EET (UTC+02:00) · `6f2f787`

Implemented dispatch 242 for all 16 Boolean logic operations, color/index enable state, display-list capture and tested attribute save/restore. When native D3D11.1 output-merger logic support is unavailable, the CPU/Wine fixture exercises ordered per-raster-unit destination snapshots and integer shader logic. Pixel cases cover overlapping points, lines and triangles, masks and fragment tests, blend precedence, framebuffer-sRGB, copied logical formats, 1D texture XOR and polygon stipple. Production ICD, fragment compiler and fourteen resource/state fixture Werror builds passed; all fourteen current-source Wine/D3D11 replays passed. The independent review passed 27,648 shader variants, the exhaustive 1,048,576-case byte oracle and a disabled-logic negative control. Its shader range [1,2) first ended with interrupted exit 143, then passed on retry; the log contains a Wine teardown page-fault diagnostic after the PASS line. Native output-merger logic was disabled in the fixture. Public glLogicOp and associated state APIs remain Partial; no current native guest, installed public ICD, or physical GPU result is claimed. Historical WARP receipt 249 applies only to its exact older source patch and EXE.

Exact patch f34c766f578bbeee6251c62b81d34944679e4a6178672e3c5bbd842280b60725; independent review `plan5-logicop-review-259`; current-source composition `plan5-logicop-merge-268`.

## Vulkan · internal queue/device idle completion profile

Commit timestamp: 2026-11-25T15:13:12+02:00 · 2026-11-25 15:13:12 EET (UTC+02:00) · `13ce29f`

Added queue and device idle completion for the existing synchronous one-queue transfer path. QueueSubmit waits for ordered CPU completion before returning success. Render, signal, or completion-wait failure latches device loss; both idle functions return `VK_ERROR_DEVICE_LOST`, and later valid submissions are rejected without another backend call. Separate device fixtures inject each failure. Current-source production ICD and both Vulkan fixtures built with Werror; controlled KMT callback-byte and production direct DLL-loader Wine replays passed. Independent review passed both negative controls. The public ICD still enumerates zero physical devices, so public Vulkan idle/submit calls remain blocked. This Offline pass applies only to the internal controlled callback profile; generic buffer/memory, semaphore/fence, native application, public ICD, and physical GPU behavior remain open. The idle equivalence relies on synchronous single-queue submission; asynchronous or additional queues require a broader completion implementation.

Exact patch 593fce4218f53651de437dd22dde14a315081147f5950d6bca7ff938a49d9ef8; independent review `plan5-vulkan-idle-review-257`; current-source qualification `plan5-vulkan-idle-merge-260`.

## OpenGL · partial CopyTexImage1D and CopyTexSubImage1D

Commit timestamp: 2026-11-25T15:00:49+02:00 · 2026-11-25 15:00:49 EET (UTC+02:00) · `531bff0`

Added partial 1D framebuffer-to-texture copy image/subimage paths alongside the existing 2D subset, with target-specific storage and logical-format query behavior. The shared 1D/2D fixture passed 8,512 logical queries (4,256 per target) and 526 rendered copy cases (263 per target); 1D pack semantics treat the image as a single row, ignoring row length, row skips, and alignment while honoring pixel skips and byte swaps. Nine focused private Wine fixtures passed, including once-only copy transfer and retained 2D/query regressions. This qualifies an internal CPU/Wine subset only. glCopyTexImage1D/glCopyTexSubImage1D remain Partial; explicit border=1 images and front-buffer reads remain unsupported/unqualified. Ordinary upload formats, native/public ICD routing, and physical GPU behavior remain open.

Exact patch dcf2ae901de0c5eebb2f98fb37b6a6e7a245afbd91503705bb60e8a6130c4e8d; independent review `plan5-copytex1d-query-review-252`; current-source qualification `plan5-copytex1d-merge-256`. The current CopyTex 1D/2D format fixture includes the accepted GetTexImage query matrix and preserves the 247 texture-level component metadata helper.

## OpenGL · logical texture-level component metadata

Commit timestamp: 2026-11-25T14:51:00+02:00 · 2026-11-25 14:51:00 EET (UTC+02:00) · `28b39c9`

Corrected logical component-size metadata for currently allocated, supported 8-bit copied textures. The standalone CPU/Wine resource fixture passed 714 dispatch-level iv/fv component, dimension, internal-format, and proxy-default queries. ALPHA, LUMINANCE, LUMINANCE_ALPHA, INTENSITY, RGB, and RGBA report their GL 1.1 logical components rather than the shared RGBA storage layout; unallocated proxy components remain zero. The current production ICD built with Werror; six focused fixtures passed, including 4,256 CopyTex logical-format queries and 263 rendered-copy cases, retained readback/GetTexImage, pixel-transfer, line-width, and color-attribute regressions. This qualifies internal metadata behavior only. glGetTexLevelParameteriv/fv remain Partial; ordinary uploads, border=1 images, front-buffer reads, native/public ICD routing, and physical GPU behavior remain open.

Exact patch f092198258b8ca114e77011240dd32698885b8cca1625e85b2114fd705ea28be; independent review `plan5-texlevel-components-review-250`; current-source qualification `plan5-texlevel-merge-253`. The standalone fixture avoids modifying the shared CopyTex format fixture.

## OpenGL · logical texture readback component mapping

Commit timestamp: 2026-11-25T14:36:22+02:00 · 2026-11-25 14:36:22 EET (UTC+02:00) · `2626c75`

Corrected GL 1.1 logical component expansion for GetTexImage and the tested framebuffer-copy query path: ALPHA maps to (0,0,0,A); LUMINANCE and INTENSITY to (R,0,0,1); LUMINANCE_ALPHA to (R,0,0,A); RGB to (R,G,B,1); and RGBA remains unchanged. Pixel-transfer bypass is preserved. The current production ICD built with Werror; GetTexImage ordinal 281 and the copy/query fixture passed, including 4,256 logical-format query cases and 263 retained rendered copy cases. The copy fixture also covers eight output formats, seven scalar types, swaps, row alignment/skips, padding guards, and transfer bypass. This is offline CPU/Wine evidence only. GetTexImage remains Partial; explicit image border=1 remains unsupported, and native/public ICD/physical GPU behavior is unqualified.

Exact patch d3fb439d28ca8e692c18536c2178a99fa56461282bd8ddb63600d794ea886763; independent review `plan5-getteximage-runtime-review-243`; current-source qualification `plan5-getteximage-merge-245`. The 13,824 shader variant review for the prior CopyTex patch was not repeated because its shader program is unchanged.

## OpenGL · partial CopyTexImage2D and CopyTexSubImage2D

Commit timestamp: 2026-11-25T14:17:29+02:00 · 2026-11-25 14:17:29 EET (UTC+02:00) · `5e03c91`

Added partial 2D CopyTexImage and CopyTexSubImage support for tested legal GL 1.1 base and sized COLOR formats, including ALPHA, LUMINANCE, LUMINANCE_ALPHA, and INTENSITY, with normalized logical formats, resource-backed source readback, and exactly-once pixel transfer. Invalid target/level/format/range errors are distinguished and rejected calls preserve texture state. The current production ICD built with Werror; four focused private Wine fixtures passed, including 263 rendered copy-format cases, readback guards and transfer behavior, plus line-width and color-attribute regressions. The fragment constant-buffer TextureFormat layout is an internal implementation detail (offset 204, size 208). Explicit border=1 images are unsupported. Copy source reads are limited to BACK/BACK_LEFT layers; front-buffer source support is pending G03 work239. glCopyTexImage2D and glCopyTexSubImage2D remain Partial; GetTexImage query changes are separate. No current native, public ICD, or physical GPU behavior is claimed.

Exact patch 6fe394feb99ba0a5b78ff2058f628a21161b03f3bee8a06c672f371f7c235d93; independent review `plan5-copytex-error-review-238`; current-source qualification `plan5-copytex-merge-240`. The original native receipt 196 applies only to an older source tree.

## OpenGL · color-buffer attribute restoration

Commit timestamp: 2026-11-25T13:54:51+02:00 · 2026-11-25 13:54:51 EET (UTC+02:00) · `873bcba`

Restored the implemented GL_COLOR_BUFFER_BIT attribute subset: RGBA clear color, blend enable, and blend source/destination factors. Blend cache invalidation is preserved. GL_CURRENT_BIT vertex color and GL_ACCUM_BUFFER_BIT accumulation clear remain isolated. Display-list commands update the state when executed; invalid Begin, underflow and overflow preserve state. Current-source production Werror build and focused color-attribute, ClearAccum, and feedback CPU/Wine fixture builds/replays passed. This qualifies implemented attribute state only. Dither and logic-op gaps remain open. Public glPushAttrib/glPopAttrib remain Partial; no current native, public ICD, or GPU behavior is claimed.

Exact patch ef72d5e46f4b3a628eafa196462e33e31aa228651a25fad929dc6bf6f5a0866d; independent review `plan5-color-attrib-review-230`; current-source integration `plan5-color-attrib-merge-232`.

## OpenGL · GL_CLAMP mixed-filter crossover

Commit timestamp: 2026-11-25T13:42:58+02:00 · 2026-11-25 13:42:58 EET (UTC+02:00) · `21cc0ec`

Corrected the offline GL_CLAMP mixed-filter crossover for 1D and 2D sampling: with linear magnification and nearest-mipmap minification, preserve the original gradients, use the magnification filter through the sqrt(2) crossover, and select minification above it. The nearest GL_CLAMP upper-endpoint correction uses the same crossover. Actual 1D/2D CLAMP and REPEAT pixels passed at rho 0.8, 1.2, and 1.6 for both nearest-mipmap modes. The updated fragment fixture compiled 10,752 production variants; the archived old-shader negative control still detects the rho 1.2 error. This is offline Wine/WARP evidence only. The fixture requested WARP and reported an NVIDIA GTX 470 adapter; this does not establish current native Windows/public ICD routing or physical GPU behavior. Explicit border=1 images remain unsupported and are tracked in G04 work218. Original native receipt 200 applies only to its older tree.

Exact patch 4c44c4c8b94268fad0fa8ecdc88c5a49295638d48547cfce03d00f18e9f51bc1; independent review `plan5-clamp-crossover-review-225`; current-source focused qualification `plan5-clamp-merge-229`. Public Texture1D API support remains Partial; only the internal shader-filter crossover is Offline pass.

## OpenGL · bounded feedback tokens and global loop closure

Commit timestamp: 2026-11-25T13:24:41+02:00 · 2026-11-25 13:24:41 EET (UTC+02:00) · `6ac8a4d`

Added bounded CPU feedback modes and token streams for all five feedback types (GL_2D, GL_3D, GL_3D_COLOR, GL_3D_COLOR_TEXTURE, and GL_4D_COLOR_TEXTURE), including clipping/culling, polygon modes, overflow, queries, and display-list timing. DrawPixels and CopyPixels feedback preserve raster position; Bitmap alone applies its move. Long GL_LINE_LOOP edges close only at the global end in both selection and feedback. Independent production plus 15-fixture Werror builds/replays passed; current-source production and focused feedback, selection, and Texture1D Werror builds/replays passed. GL_RENDER DrawPixels/CopyPixels remain unsupported. No current native, public ICD, or GPU result is claimed.

Exact patch e1cbae336f088f9e9fca7590532ba1eb77d12e3e4127187554e96ac73ebc91e6; independent review plan5-feedback-review-214; current-source integration plan5-feedback-merge-221. This remains CPU/Wine evidence only. Ordinary GL_RENDER DrawPixels/CopyPixels, native Windows/public ICD routing, physical GPU behavior, and broader pixel semantics remain open.

## OpenGL · partial Texture1D storage and sampling

Commit timestamp: 2026-11-25T13:10:04+02:00 · 2026-11-25 13:10:04 EET (UTC+02:00) · `4d1025f`

Added partial OpenGL 1D texture image/subimage paths, separate target binding and storage, mip/proxy queries, unpack/list snapshots, readback and scalar-coordinate shader sampling. Current focused production and 1D state/pixel Werror builds and Wine replays passed. The pixel fixture requested WARP and reported an NVIDIA GTX 470 adapter; this is offline backend evidence only. GL_CLAMP border interpolation, explicit border=1, legacy formats and current native/public ICD or physical GPU qualification remain open.

Exact patch 54f3ddc5a997c36cb6b48095d673f1f6102825d31c5232f8bfea1b013fc17777; independent review plan5-texture1d-review-210; current-source focused qualification plan5-texture1d-merge-213. Original native receipt 183 applies only to its older source tree and is not evidence for this current change.

## Vulkan · controlled two-owned-buffer recording and transfer profile

Commit timestamp: 2026-11-25T12:42:43+02:00 · 2026-11-25 12:42:43 EET (UTC+02:00) · `e3403f8`

Fixed controlled two-owned-buffer command recording and copy behavior: double Begin is rejected while retaining the in-progress command and recorded copy; executable/invalid command buffers still require pool reset. Bounded owned-slot queue copies verify invalid ranges and guards, while Render replacement backing views are recorded before signaling. Current-source production, controlled and direct Werror builds plus controlled/direct positive replays passed. Public physical-device enumeration remains zero; generic resource/synchronization capabilities, public logical device, native application and GPU behavior remain unqualified.

Exact patch 2a756129c40cd7a2174969e11bf2e77817a4089a68881c8d6da73bb7d4029738; independent review plan5-vulkan-recording-review-206; current-source checks in plan5-vulkan-merge-209. Historical GDPA self-lookup rejection is unchanged.

## OpenGL · selection state and clipped-polygon culling

Commit timestamp: 2026-11-25T12:26:10+02:00 · 2026-11-25 12:26:10 EET (UTC+02:00) · `762b27e`

Implemented GL_SELECT hit-record processing and the selection name stack with bounded records, depth conversion, overflow, zero/null buffer registration, display-list timing, clipped-polygon facing and culling. The selection path remains CPU-only and avoids the backend. Production Werror and fourteen fixture Werror builds/replays passed; the culling matrix covered twelve crossing-eye cases plus an uncull control, and the preserved pre-fix negative control detected the defect. Six public entry points remain Partial. GL_FEEDBACK is unfinished; native/public ICD routing and GPU behavior are unqualified.

Exact patch 2257a4531e47b3e933b8671cdf6a64c40dbc339bcf187ab2362ada9e13295185; independent review plan5-selection-cull-review-202. The prior native CPU receipt from patch 177 applies only to its older source tree and is not evidence for this change.

## OpenGL · ClearAccum state and display-list behavior

Commit timestamp: 2026-11-25T11:58:09+02:00 · 2026-11-25 11:58:09 EET (UTC+02:00) · `79805e0`

Implemented glClearAccum at ICD ordinal 204 with context-local four-component accumulation clear state, signed clamping to [-1,1], zero defaults, bounded typed queries, display-list capture/replay and GL_ACCUM_BUFFER_BIT save/restore. Begin errors preserve state, null-context dispatch is guarded, and glClear remains legal when no accumulation buffer is advertised. Current-source production Werror and ClearAccum, line-width, point-size and line-stipple CPU state fixtures passed. Advertised formats report zero accumulation bits. This qualifies state behavior only; glAccum arithmetic, accumulation attachments, native Windows/public ICD behavior and GPU rendering remain unverified. Function status remains Partial.

Exact patch 29280b5f42f01a57d45381a8fa083b66f3fbbe26daeeae55c4fca6478b86b48e; independent review plan5-clearaccum-review-190; current-source qualification plan5-clearaccum-current-193.

## OpenGL · aliased line width and stipple phase

Commit timestamp: 2026-11-25T11:47:47+02:00 · 2026-11-25 11:47:47 EET (UTC+02:00) · `80ee357`

Implemented glLineWidth at ICD ordinal 168 with raw requested-width query, display-list replay and GL_LINE_BIT state. Aliased raster width rounds and clamps to 1..4, clips the full line center before expansion, then replicates the minor axis. Stipple is evaluated before widening so every replica shares the correct phase, including assembled polygon boundaries; floor(along) keeps integer-endpoint phase at zero. Current-source Werror build and twelve private Wine fixtures passed, including retained point-size regressions. Scope is aliased lines and internal D3D11 replay; smooth lines, native public ICD pixels, and physical GPU behavior remain unverified. Function status remains Partial.

Exact patch 097a83af05aab195f7f79a2c23b4657283f248a1768be9cf5f993ee2c2553e5c; independent review plan5-wide-stipple-review-187; current-source qualification plan5-wide-stipple-point-186.

## OpenGL · aliased point size and internal pixel qualification

Commit timestamp: 2026-11-25T11:32:27+02:00 · 2026-11-25 11:32:27 EET (UTC+02:00) · `4e74318`

Implemented aliased glPointSize with finite-positive validation, raw requested-size query, display-list replay and GL_POINT_BIT restoration. Raster expansion rounds and clamps width to 1..64, preserves odd/even and fractional centers, original center depth/varyings and user-plane clipping, and isolates line/polygon state. Current-source Werror build and nine private Wine fixtures passed, including exact point pixels, clipping, culling, polygon isolation and zero line/polygon masks. Scope is aliased points and internal D3D11 replay only; smooth points, native public ICD pixels, and physical GPU behavior remain unverified. Direct-ICD adapter setup failure 0x887a0002 is preserved; Wine adapter identity does not prove physical GPU qualification. Function status remains Partial.

Exact patch c8c4aecd703cd5c19eed7f84038a2a8ce3c1c2aff492299a837fe6f5bb13b1bb; independent review plan5-pointsize-review-182; current-source qualification plan5-pointsize-current-181.

## OpenGL · line stipple state and resource-backed pixel patterns

Commit timestamp: 2026-11-25T11:08:59+02:00 · 2026-11-25 11:08:59 EET (UTC+02:00) · `2a35180`

Implemented glLineStipple at ICD ordinal 167 with factor clamp, pattern/query state, display-list replay and attribute restoration. Separate polygon/line shader variants preserve mixed draw order; points and bitmaps remain unaffected. Real D3D11 target/staging tests cover horizontal, vertical, reversed, diagonal and sampled fractional lines, polygon outlines with edge flags/front-back/culling, and guarded loop closure including 4100-vertex batches. Werror builds, 224 shader variants and texture/mesh regressions passed independently. Prior cache and stale-loop negative controls fail as expected. WARP was requested; Wine adapter identity does not prove physical GPU. Broader fractional/diamond-exit behavior, native public ICD routing and GPU qualification remain open; function status is Partial.

Exact patch b17a1760e6d6f36379ab1984a24cd4c2bb584e91d68fe42bfbb80fc2e1a5258a; independent review plan5-line-stipple-review-179; current-source qualification plan5-line-stipple-loop-fix-178.

## Direct3D 11 · R8G8B8A8_UINT created-view UAV clears

Commit timestamp: 2026-11-25T10:28:05+02:00 · 2026-11-25 10:28:05 EET (UTC+02:00) · `89b8e2e`

Added four-byte R8G8B8A8_UINT buffer UAV creation and Uint clears repeating the low eight bits of each of the four Values channels. Actual created-view lifetime, full-range guard bytes, final element, bounds rejection and Float rejection before Lock passed. Independent and current-source Werror builds plus creation, focused clear, DXGI flip-table and full 106-callback private Wine regressions passed. Existing R16G16_UINT ownership controls and earlier typed formats are retained. Offline DDI qualification only; native public runtime and GPU execution remain open.

Exact patch 29eca3a977a20f318ca55acec2554eabfcabdbcb23287c80a970da317bdd0929; independent review plan5-rgba8uint-review-168; current-source merger plan5-rgba8uint-merge-167.

## Direct3D 11 · R16G16_UINT created-view UAV clears

Commit timestamp: 2026-11-25T10:20:05+02:00 · 2026-11-25 10:20:05 EET (UTC+02:00) · `b3344e3`

Added four-byte R16G16_UINT buffer UAV creation and Uint clears repeating the low 16 bits of Values[0] and Values[1]. Actual created-view byte guards, last element, logical and allocation bounds, Float rejection before Lock, registered-view/resource ownership and destruction passed. Independent and current-source Werror builds plus targeted creation, focused clear, DXGI flip-table and full 106-callback private Wine regressions passed. Existing R16_UINT and RG32 paths remain intact. This is offline DDI qualification; native public runtime and GPU execution remain open.

Exact patch 1352d82ecfbeb62733e0c82e4cad5f6ee5c83a1aa23c0a3ad84dd8190f972af3; review plan5-uav-review-163/A-verdict.md; current-source merger plan5-rg16uint-merge-166.

## OpenGL · native EvalCoord2 internal-context CPU qualification

Commit timestamp: 2026-11-25T10:16:13+02:00 · 2026-11-25 10:16:13 EET (UTC+02:00) · `7133379`

Fresh G04 Windows internal-context EvalCoord2 CPU fixture passed tensor orders, extrapolation, rational analytic normals, state, dispatch and display-list capture. Guest PID 900 exited 0; exact task-directory cleanup PID 7336 exited 0. Executable/source hashes, matched live/persistent VM identity, rollback and storage preflight are retained. Build and runner cgroup records establish required vgpuwork.slice resource limits. This newly indexed receipt supersedes run 143 resource qualification while preserving its wrong-slice history. Installed public ICD routing, GPU execution and backend pixels remain open; public function status remains Partial.

Receipt native-evalcoord2-g04-158-20261125.json; exact patch ef2dce5c5a0d41b781155154d69356b1dec358b80b9106fce0a576a710255b99; independent review plan5-native-evalcoord2-review-160; qualification evidence plan5-native-evalcoord2-158.

## OpenGL · glGetTexImage for supported 2D CPU storage

Commit timestamp: 2026-11-25T09:57:26+02:00 · 2026-11-25 09:57:26 EET (UTC+02:00) · `0902110`

Implemented the partial GL 1.1 glGetTexImage path for supported GL_TEXTURE_2D CPU RGBA8 storage. The direct ICD query supports eight output formats and seven scalar types, component byte swapping, and GL_PACK_ROW_LENGTH, GL_PACK_ALIGNMENT, GL_PACK_SKIP_PIXELS and GL_PACK_SKIP_ROWS placement. Pixel transfer scale, bias and maps are bypassed. Current-source production and four fixture builds passed with -Werror; four private Wine fixture replays passed, including format/type bytes, packing, swaps, transfer bypass, object/mip selection and error guards. TEXTURE_1D, native public ICD routing, GPU and hardware qualification remain open; function support is partial.

Exact accepted patch `ba27134a7b99fd57aba0549d4776541ad511f3f0cdacc75c79d83733ac00d8e9`; independent review `plan5-getteximage-review-152`; current-source merger `plan5-getteximage-merge-153`. Build and replay logs: `tmp/runs/G02/plan5-getteximage-merge-153/production.log`, `test_gl_getteximage.build.log`, `test_gl_getteximage.exe.log`, `test_gl_texparam_vectors.exe.log`, `test_gl_tex_parameter_iv.exe.log`, and `test_gl_texparam_list.exe.log`.

## Direct3D 11 · R16_UINT created-view UAV clears

Commit timestamp: 2026-11-25T09:24:45+02:00 · 2026-11-25 09:24:45 EET (UTC+02:00) · `8bed793`

Added R16_UINT two-byte buffer UAV creation and Uint clears repeating only the low 16 bits of Values[0]. Actual created-view lifetime, byte guards, final element, independent logical/allocation bounds, Float rejection before Lock and callback failure ordering passed. Independent and current-source Werror production/fixture builds, targeted creation and clear, existing DXGI flip-table creation and full 106-callback private Wine regressions passed. Prior typed-format behavior is retained; native/public runtime and GPU qualification remain open.

Exact accepted patch d1bf5bdd06415385cc7515da4229e4273c9177ee1530d5b263e584333cdd6963; independent review plan5-r16uint-review-147; current-source merger plan5-r16uint-merge-151. Producer134 baseline failure is retained. The current-source replay preserves integrated RG32_FLOAT support and leaves the sampled-format helper unchanged. This is a new typed-format case, not a new callback-count or public runtime pass.

## OpenGL · EvalPoint2 and EvalMesh2 grid traversal

Commit timestamp: 2026-11-25T09:06:51+02:00 · 2026-11-25 09:06:51 EET (UTC+02:00) · `bf6c4a3`

Implemented EvalPoint2 ordinal239 and EvalMesh2 ordinal238 with inclusive grid indices, extrapolation, exact endpoints, POINTS, row/column LINE_STRIPs and QUAD_STRIP fill, semantic display lists and full GLuint compile/execute identity. Independent and current-source production/four-fixture Werror builds and private Wine replays passed. Fixture-only compiler instrumentation compares every nonempty CPU primitive and vertex against explicit expansion, including reversed ranges, INT_MAX, live-grid replay and errors. Native/public ICD, GPU and backend pixels remain unqualified.

Exact accepted patch 52564722ea7bbbf1f207215111117570308de524784665903d45f6203f2966db; independent review plan5-evalmesh2-review-144; current-source merger plan5-evalmesh2-merge-145. Producer136 source was retained, and its invalid fixture assumptions were corrected before qualification. Instrumentation is confined to the test executable; production has no trace hook. The invalid-window Drawable deliberately leaves backend pixel qualification open.

## Direct3D 11 · R32G32_FLOAT created-view UAV clears

Commit timestamp: 2026-11-25T08:51:29+02:00 · 2026-11-25 08:51:29 EET (UTC+02:00) · `c88b4de`

Added R32G32_FLOAT eight-byte buffer UAV creation and first-two-component Float/Uint clears through the same actually created view. Raw signed-zero, NaN payload, infinity and finite bit pairs, ignored remaining components, byte guards, final valid element, independent logical/allocation limits and destruction ownership passed. Independent and current-source Werror production/fixture builds, focused clear, separate creation and full 106-callback private Wine regressions passed. Native/public runtime and GPU/backend pixel qualification remain open.

Exact accepted patch 00c247e43a1aa87d9ff9368d84128e26562ea2b47e3949c5564d98b4d8d00842; independent review plan5-rg32float-review-138; current-source merger plan5-rg32float-merge-141. Baseline fixture failed actual-view sizing before the fix. UAV-specific format handling leaves the sampled SRV/TIC helper unchanged.

## OpenGL · EvalCoord2 and analytic AUTO_NORMAL

Commit timestamp: 2026-11-25T08:49:24+02:00 · 2026-11-25 08:49:24 EET (UTC+02:00) · `c3ad84b`

Implemented four EvalCoord2 dispatch entries and tensor Map2 evaluation with analytic normalized AUTO_NORMAL, rational vertex4 quotient normals, orientation and degenerate controls. CPU fixtures cover all 64 order pairs, extrapolation, attribute and color-material preservation, map precedence, semantic lists/live-map replay and enable/query/attribute-stack state. Independent and current-source Werror production plus six private Wine fixtures passed; independent lighting confirms AUTO_NORMAL overrides an opposing explicit normal map. Public/native ICD routing and GPU/backend pixels remain open; MAP2_INDEX is RGBA-only and EvalPoint2/EvalMesh2 remain absent.

Exact accepted patch 868885db8713e6944ccc8ad4339f87fb94420187c2b1b74d4ff113bd246aa175; independent review plan5-evalcoord2-review-137; current-source merger plan5-evalcoord2-merge-140. The enum conflict with texture vectors was resolved before fresh testing and exact-digest review. The earlier EvalPoint1/EvalMesh1 Windows CPU receipt is now independently accepted by plan5-native-evalmesh-review-117; its rendering limitations remain unchanged.

## OpenGL · Texture vectors and object border color

Commit timestamp: 2026-11-25T08:31:37+02:00 · 2026-11-25 08:31:37 EET (UTC+02:00) · `420935e`

Implemented texture parameter vector ordinals 179/181 and per-object four-component border color for the supported GL_TEXTURE_2D path, including float and signed-normalized integer inputs/queries, captured display lists, compile/execute, default/object isolation and output guards. Independent and current-source Werror production and three-fixture Wine replays passed; independent fixed-value integer query controls passed. Full TEXTURE_1D, wrap/border sampling, complete GL_TEXTURE_BIT object restoration, installed native ICD and GPU behavior remain open.

Exact accepted patch 790aa4f84960b0ec3b663b6452261a4f1ed4a92d64d5f343255310ee7cea8dd8; independent review plan5-texparam-review-123; current-source merger plan5-texparam-merge-125. Native C query fixture builds but was not run against an installed ICD. Old negative query fixtures now use unsupported TEXTURE_BORDER instead of a four-component BORDER_COLOR query into a scalar buffer.

## Direct3D 11 · R32G32_UINT created-view UAV clears

Commit timestamp: 2026-11-25T08:21:44+02:00 · 2026-11-25 08:21:44 EET (UTC+02:00) · `c1b7e81`

Added R32G32_UINT eight-byte buffer UAV creation and Uint clears through the same actually created view. Two distinct channel words repeat, remaining Values components are ignored, surrounding bytes and final valid element are checked; Float rejects before Lock, out-of-range and logical-width truncation reject, destruction restores ownership. Independent and current-source Werror builds, focused clear, separate creation and full 106-callback regressions passed. Fixture/private Wine evidence only; native public runtime and GPU behavior remain unqualified.

Exact accepted patch 772429a34dbfa22b3baad3c0453d4b2c4230a66004fdb80375e263405ff8b643; independent review plan5-rg32uint-review-119; current-source merger plan5-rg32uint-merge-121. Fixture-only baseline failed view-size calculation before the fix. UAV-specific sizing leaves sampled SRV/TIC format handling unchanged.

## OpenGL · EvalPoint1 and EvalMesh1

Commit timestamp: 2026-11-25T08:08:40+02:00 · 2026-11-25 08:08:40 EET (UTC+02:00) · `41ee274`

Implemented grid-index evaluator dispatch, exact endpoints, extrapolation, POINT/LINE_STRIP mesh assembly, inclusive ranges and semantic display-list replay with full GLuint list identity. Independent Werror builds and four private Wine fixtures passed. Native Windows G03 internal-context CPU fixture also exited 0 with matched executable hash and guest cleanup; that additional receipt is independently accepted for Windows CPU/internal-context scope (review117). Installed ICD routing and backend pixels remain unqualified.

Exact accepted patch 5275bd7c0fd313440d5dec6d76817b471a07383ffea46c3924af42df3ecb7f8d; independent review plan5-evalmesh-review-114; current-source merger plan5-evalmesh-merge-116. CPU vertex assembly and state coverage are distinct from backend rendering. Additional Windows receipt: plan5-evalmesh-native-115.

## Direct3D 11 · R32_FLOAT created-view UAV clears

Commit timestamp: 2026-11-25T07:49:41+02:00 · 2026-11-25 07:49:41 EET (UTC+02:00) · `0afdea9`

Current-source Werror production UMD and fixture builds and creation-mode, focused-clear and complete Wine regressions passed four-byte R32_FLOAT UAV sizing and an actual created view cleared through both Float and Uint callbacks. Tests verify only Values[0], signed zero, NaN/infinity and finite bits, ignored remaining components, byte guards, ownership, bounds, failed Render before Lock and destruction. Independent final-word and logical/allocation edge controls passed. The callback count remains 106. Public runtime routing, native Windows execution and GPU behavior remain unqualified.

Exact accepted patch `813eb928e365fa3389e62369aa05833c3dfbd1a38fb465ffaf6d1715264aa841`; independent review `plan5-r32float-review-110`, current-source merger `plan5-r32float-merge-112`. UAV-specific sizing leaves the sampled SRV/TIC format helper unchanged. Creation mode is required separately because the default full suite does not exercise the resource-slot assertions.

## OpenGL · Native Windows ReadPixels core

Commit timestamp: 2026-11-25T07:29:05+02:00 · 2026-11-25 07:29:05 EET (UTC+02:00) · `07ed1e8`

Reviewed VM03 interactive-session 1 execution of the exact hashed fixture exited 0 with empty stderr. WARP was requested and Microsoft Basic Render Driver (1414:008c) observed; real D3D11 swapchain and staging reads passed RGB/RGBA transfer and alpha, row orientation, packing guards, bounds rejection and identity reset. The same executable in the service-session control created the device but failed swapchain creation with 0x887a0022. This is source-included core execution with an internal Context; public WGL, installed ICD routing and custom GPU-driver qualification remain open. Temporary task, staging directory and host run were removed.

Exact accepted receipt patch `65b844b881ad75e9a80acd9d96e1a1ef767b34b7c20e36ac66e4dafa9634a392`; independent review `plan5-native-receipt-review-104`, integration `plan5-native-receipt-merge-109`. Fixture source commit `1d6faaa`; executable SHA-256 `8a78bf85036275d3b23c3e72898bd07593629c6229333a80afc635fdd7ea1723`. Lost collector handles were resolved by reading existing output files, without relaunching the fixture. This adds a reviewed native core receipt, not a newly implemented API or a hardware rendering pass.

## Direct3D 11 · RGBA32_UINT buffer UAVs

Commit timestamp: 2026-11-25T07:18:44+02:00 · 2026-11-25 07:18:44 EET (UTC+02:00) · `2d48f39`

Current-source Werror production UMD and fixture builds and independent creation-mode, focused-clear and full Wine replays passed RGBA32_UINT buffer UAV sizing, creation/destruction ownership, range guards and raw four-word Uint clears. Float clears reject the UINT view without locking or changing bytes. The complete callback regression retains 106 slots. Creation and clear paths were exercised separately, not as one created-view clear. Public runtime routing, native guest execution and GPU behavior remain unqualified.

Exact accepted patch `500db55d89c0e204de99a6826d7f51d15add6be798cf022591b5b9c71c02e8d1`; independent review `plan5-uav-format-review-099`, current-source merger `plan5-uav-format-merge-102`. The earlier producer failed the new creation assertion in the separate creation-mode test; explicit UAV sizing and lifetime controls corrected it before acceptance. SRV/TIC format support and advertised capabilities remain separate.

## OpenGL · PixelZoom state and display lists

Commit timestamp: 2026-11-25T06:51:49+02:00 · 2026-11-25 06:51:49 EET (UTC+02:00) · `0724d30`

Current-source Werror production and three fixture builds and private Wine replays passed PixelZoom slot 246, default factors, negative and zero factors, typed queries, pixel-mode attribute restore and copied display-list state. Independent controls passed scalar query arity, both list modes, context isolation and persistence across PixelTransfer and PixelMap changes. Coverage is partial: DrawPixels and CopyPixels zoom raster effects and native Windows qualification remain unimplemented or unverified.

Exact accepted patch `ebfdcab50d692f61facddc72a6300829e45c3d21ba5f258ab89559dbdfe17e78`; independent review `plan5-pixelzoom-review-094`, fresh current-source merger `plan5-pixelzoom-merge-098`. Accepts state/query/list scope only, not complete function or native coverage.

## OpenGL · Resource-backed ReadPixels core replay

Commit timestamp: 2026-11-25T06:43:25+02:00 · 2026-11-25 06:43:25 EET (UTC+02:00) · `48dd376`

Current-source Werror production and fixture builds and fresh private Wine replay passed the production ReadPixels core using a real window/DC, D3D11 swapchain, back buffer and staging texture with an internally constructed context. Independent byte oracles verified RGB/RGBA nonidentity scale/bias and alpha, row orientation, pack alignment/row length/skips, sentinel guards, rectangle rejection and reset identity. WARP was requested but DXGI reported GTX 470, so software-backend execution is unproven. Public WGL routing, native Windows GPU execution and complete transfer-format coverage remain open.

Exact accepted test-only patch `0d68b1746a3e4d53b7ee30f245a5deec494fd14f1b74e545da014c1a247b4de7`; independent review `plan5-readback-review-089`, fresh current-source merger `plan5-readback-merge-093`. Review replayed both recorded base and landed PixelMap source. Null-pointer and invalid pack-span cases are outside this new fixture.

## OpenGL · Pixel-map tables and transfer lookup

Commit timestamp: 2026-11-25T06:35:10+02:00 · 2026-11-25 06:35:10 EET (UTC+02:00) · `ed943de`

Current-source Werror production and four fixture builds and private Wine replays passed all six PixelMap/GetPixelMap entry points, ten table defaults and sizes, integer conversions, validation, copied display lists, context isolation and pixel-mode attribute restore. Independent lookup endpoint, rounding, scale/bias clamp and stencil controls passed. Lookup is wired into supported color texture upload/readback and stencil-readback paths. Producer Windows PID 5728 passed its static CPU fixture. DrawPixels, depth transfer, indexed output and native rendering remain open.

Exact accepted patch `66d44d43108ad28f2d4349e086eb19574752dab92816262c4a7c9459d8f99dfb`; independent review `plan5-pixelmaps-review-086`, fresh current-source merger `plan5-pixelmaps-merge-088`. The reviewed current-base patch preserves landed Map2 and index-array changes.

## Direct3D 11 · Typed float buffer UAV clears

Commit timestamp: 2026-11-25T06:29:31+02:00 · 2026-11-25 06:29:31 EET (UTC+02:00) · `3e7d2f0`

Current-source Werror production UMD and fixture builds, independent review and fresh merger focused and complete Wine replays passed RGBA32_FLOAT buffer clears, signed-zero and NaN bit preservation, partial-range guards, ownership and bounds, UINT-format rejection, failed Render before Lock/write, and Lock/Unlock failures. The complete regression passed with 106 installed callbacks. Producer Windows PID 3800 passed the static CPU fixture with matching staged hashes. Public runtime dispatch and GPU execution remain unqualified.

Exact accepted patch `00aca39e483a0ad3df4d3315f2a12e44a044b8c730053530e217bc99ada952c3`; independent review `plan5-float-review-084`, fresh current-source merger `plan5-float-merge-087`. Corrected Uint prerequisite is integrated. Additional float/normalized UAV formats require creation support and separate qualification.

## OpenGL · Color-index client arrays

Commit timestamp: 2026-11-25T06:23:15+02:00 · 2026-11-25 06:23:15 EET (UTC+02:00) · `545f367`

Current-source Werror production and five fixture builds and private Wine replays passed IndexPointer ordinal 314, all five legal scalar types, packed and strided unaligned reads, pointer guards, typed queries, client attribute restore, ArrayElement list capture and draw index snapshots. Independent controls and adjacent array, index-state, vertex-value and call-list regressions passed. Exposed formats remain RGBA; public indexed-framebuffer rendering and native qualification remain open.

Exact accepted patch `d4ba6252e05771ef0d451743a82968e8d931abcdf9bb6b17c53b3ee64f1906f5`; independent review `plan5-index-pointer-review-080`, fresh current-source merger `plan5-index-merge-083`. Client state executes immediately during list compilation; ArrayElement records copied index values.

## OpenGL · Two-dimensional evaluator maps and server enable lists

Commit timestamp: 2026-11-25T06:16:25+02:00 · 2026-11-25 06:16:25 EET (UTC+02:00) · `fe7b527`

Current-source Werror production and six fixture builds and private Wine replays passed Map2d/f, all nine evaluator targets, orders 1–8, strided copied coefficients, typed GetMap2 queries, non-square display-list replay and evaluator attribute restoration. Valid server enable/disable commands now record and replay in both list modes. Map1, grid, index-mask, pixel-store and call-list regressions passed. EvalCoord2 execution and native Windows qualification remain open.

Exact accepted patch `dc3626cfa00c4c34349184ea2fd667df8233490a5d0282a183906fd8b6754945`; independent review `plan5-map2-review-077`, fresh current-source merger `plan5-map2-merge-079`. Earlier canonical list-stride and server-capability recording failures were corrected before acceptance.

## Direct3D 11 · Bit-precise typed buffer UAV clears

Commit timestamp: 2026-11-25T05:55:11+02:00 · 2026-11-25 05:55:11 EET (UTC+02:00) · `42f1b66`

Current-source Werror production UMD and full callback fixture builds passed. Independent and fresh merger Wine replays passed R8_UINT low-byte clears, R32_UINT full-word clears and RGBA32_FLOAT raw channel-bit clears, partial-range guards, ownership and callback failures, and failed Render before Lock/write. The complete callback regression passed with 105 installed slots. This is private typed-buffer DDI CPU evidence; public COM routing and GPU execution remain unqualified. Earlier producer Windows PID 1896 covers its original focused CPU binary, not the corrected full-suite binary.

Exact accepted patch `42d3cf7d3c56b872db4c6c6eb1439fcf4187376bc1d1339b009abe15d05b9a0c`; independent review `plan5-uav-review-074`. Rejected 133415df callback-count regression was corrected with count 105 and an explicit slot assertion. Fresh merger run076 passed focused and complete suites. No native corrected-binary or GPU pass is claimed.

## OpenGL · Pixel-transfer state and byte color paths

Commit timestamp: 2026-11-25T05:31:36+02:00 · 2026-11-25 05:31:36 EET (UTC+02:00) · `7c59b32`

Current-source Werror production and five fixtures and private Wine replays passed PixelTransfer ordinals 247/248, legal state and conversions, false initial map flags, pixel-mode attribute restore, display lists and unsigned-byte texture scale/bias. RGB storage keeps implicit alpha one; RGBA retains transformed alpha. Corrected padded bitmap and related state/list/grid regressions passed. Real drawable ReadPixels and native qualification were not established; maps, indexed/depth/stencil application and DrawPixels remain incomplete.

Exact accepted patch `5ae8f1d2dd2b1490df80de4d2dcb9fffa9117a2fde87e6445fcae669d90e0c6f`; independent review `plan5-transfer-review-064`. Rejected wrong-default digest ca8971e2 remains superseded. Initial-state and RGB-alpha negative controls failed before correction and passed afterward. Earlier undersized bitmap-source fixture evidence is replaced by a bounded padded-row oracle.

## OpenCL · Legacy compiler-resource hint

Commit timestamp: 2026-11-25T05:17:15+02:00 · 2026-11-25 05:17:15 EET (UTC+02:00) · `f70c0de`

Current-source Linux and Windows Werror builds passed. Direct Linux export and ICD-dispatch calls and Windows direct DLL Wine replay passed repeated clUnloadCompiler success, preserving platform compiler hints and no-device context behavior. Linux public-loader and empty/vendor discovery controls passed; the loader-owned legacy result is not attributed to the vendor. The unchanged vendor failed the missing-export control. No compute device, native Windows registration or GPU qualification is claimed.

Exact accepted patch `802c2434b13bb0bf40d2ab4d89259bfb34e8653a458d29c368257a621c25c938`; independent review `plan5-opencl-review-058`, current-source replay `plan5-opencl-merge-060`. This discovery vendor allocates no compiler resources; the legacy hint follows its success contract.

## OpenGL · Color-index write-mask state

Commit timestamp: 2026-11-25T05:11:41+02:00 · 2026-11-25 05:11:41 EET (UTC+02:00) · `6762668`

Current-source Werror production and six fixture builds and private Wine replays passed IndexMask ordinal 212, full 32-bit state, typed queries, copied display lists, color-buffer attribute restore, context isolation and Begin/End rejection. Independent high-bit integer, float, double and boolean query controls passed. Index setters, texture lists, evaluator, grid and call-list regressions passed. Exposed formats remain RGBA, so no actual color-index buffer writes or native rendering are claimed.

Exact accepted patch `f8b7082ef6ccae5525cdad06c77ba686914f42aeb9cbd7a705994b86e55dd4cc`; independent review `plan5-mask-review-056`. The mask leaves RGBA channel writes unchanged. Native qualification remains open.

## OpenGL · Ten color-index setter entry points

Commit timestamp: 2026-11-25T05:04:28+02:00 · 2026-11-25 05:04:28 EET (UTC+02:00) · `40481ce`

Current-source Werror production and fixture builds and independent private Wine replay passed all ten scalar/vector index ordinals, direct numeric conversion, typed queries, legal Begin/End updates, copied list inputs, attribute restore and context isolation. Reviewer rounding, boolean, nested state and invalid-list controls and evaluator/grid/texture/list regressions passed. Exposed pixel formats remain RGBA; color-index framebuffer rendering, IndexPointer and native qualification remain open.

Exact accepted patch `64c05fe7bbe3b0906f9dbd6cdb00970f2c8ffd52022ccd199f449287dcb699d8`; independent review `plan5-index-review-053`. Current raster index stays at its initial value for RGBA formats; no indexed-color pixel pass is claimed.

## OpenGL · Scalar texture parameter display lists

Commit timestamp: 2026-11-25T04:57:50+02:00 · 2026-11-25 04:57:50 EET (UTC+02:00) · `2532cb6`

Current-source Werror production and fixture builds and independent private Wine replay passed deferred scalar texture parameter commands, compile-and-execute, copied priority precision and invalid controls. Reviewer replay confirmed execution changes the texture bound at call time, preserving the compile-time texture. MapGrid, evaluator, integer texture query, list and residency regressions passed. Vector setters, border color, legal 1D targets and native pixels remain open.

Exact accepted patch `47b2bc978cabcd4e8b7cbfe747a7204fdf1055f936be7c369d5b7b36ac5b1955`; independent review `plan5-texparam-review-050`. Original current-source regression failed with GL_INVALID_OPERATION during valid GL_COMPILE; corrected replay passed. Full-function coverage remains partial.

## OpenGL · One-dimensional evaluator maps and coordinates

Commit timestamp: 2026-11-25T04:49:03+02:00 · 2026-11-25 04:49:03 EET (UTC+02:00) · `63796ef`

Current-source Werror production and five fixture builds and private Wine replays passed nine 1D map targets, float/double definitions, orders 1–8, independent Bernstein vertex and attribute checks, typed queries, copied display-list definitions, replay-time lookup and context state. Independent combined-grid replay passed EVAL restore and preserved map evaluation. Map2, remaining evaluator commands and native Windows pixels remain unqualified.

Exact accepted patch `40c7b44b292d6fd790f05cd4d35bd0be6cbe6d164e12dc7e59e0ceb34b8a0296`; independent review `plan5-eval-review-046`. GetMap coverage remains partial because legal 2D targets are open.

## OpenGL · Evaluator grid definitions

Commit timestamp: 2026-11-25T04:40:05+02:00 · 2026-11-25 04:40:05 EET (UTC+02:00) · `68587d8`

Current-source Werror production and fixture builds and independent private Wine replay passed all four MapGrid ordinals, typed queries, positive-count validation, reversed and equal domains, copied display-list commands and evaluator attribute state. Native Windows routing and raster output remain unqualified.

Independent acceptance: `plan5-mapgrid-rebased-041/VERDICT.md`; current-source replay and sealed patch: `plan5-grid-merge-044`.

## OpenGL · Float pixel-store state and addressing

Commit timestamp: 2026-11-25T04:32:49+02:00 · 2026-11-25 04:32:49 EET (UTC+02:00) · `4b9c1fd`

Current-source Werror builds and independent private Wine replay passed ordinal 249 conversion for all 12 pack/unpack pnames, guarded RGB unpack and bitmap bit-order dataflow, overflow rejection, client-stack restore and immediate display-list behavior. Residency and texture-level regressions and default/override DLL paths passed. A producer Windows CPU-state harness passed. Exact positive framebuffer pack destination was skipped because backend readback returned DXGI_ERROR_NOT_FOUND. Native WGL context setup remains blocked before handler dispatch; no native pixel pass is claimed.

Accepted current-source patch SHA-256 `c08118c53b4f841f5bfea10f7fb5715293318baf3c3a41a00dc9a2e218c78812`; independent review and probe adaptation `plan5-pixelstore-review-043`. Original producer patch `50b8464d51ca29f60b31c81357582a412ec4ca5f849e65bc15349b93cd9664a5` was adapted to current options. Normal probe DLL loading is restored; optional OSVGPU_GL_ICD_PATH allows uniquely named native candidates.

## OpenGL · Bounded integer texture parameter query

Commit timestamp: 2026-11-25T04:17:16+02:00 · 2026-11-25 04:17:16 EET (UTC+02:00) · `d5d31e5`

Current-source Werror ICD and fixture builds and independent private Wine replay passed ordinal 283 queries for 2D min/mag filter, S/T wrap, rounded priority and virtual residency, plus validation and unchanged-output controls. The float-query regression passed. A producer fresh Windows source-included CPU-state fixture passed; this is separate from public WGL. Legal 1D and border-color queries remain unsupported. Native ICD context setup remains blocked before query dispatch because GetPixelFormat returns zero; native pixels remain unqualified.

Reviewed patch SHA-256 `2eac5e1ac7e2f7e9e31a04b94a135e8e02d04fd55cba02d4a63f214e5da314ef`; independent review `plan5-query-merge-042`. Native CPU fixture PID 6336 exited zero; no public WGL query or GPU pixel pass is claimed.

## OpenGL · Virtual texture residency and priorities

Commit timestamp: 2026-11-25T03:55:57+02:00 · 2026-11-25 03:55:57 EET (UTC+02:00) · `452fa65`

Current-source Werror ICD and probe builds and independent private Wine replay passed virtual-memory residency, invalid-name errors with untouched output sentinels, priority clamping, default-texture priority, copied display-list inputs and compile modes. Residency queries do not mutate state. Public WGL routing and native pixels remain unqualified.

Reviewed patch SHA-256 `2a8768e329ba7d01780c64684155253cb8e34e1817205ebd6066000ca07fb85c`; independent review `plan5-residency-review-040`. Legal 1D texture targets, border color and complete vector parameter support remain open.

## Direct3D 11 · Preserve UAV bindings for empty updates

Commit timestamp: 2026-11-25T03:36:12+02:00 · 2026-11-25 03:36:12 EET (UTC+02:00) · `264d20f`

The private opt-in typed compute callback now preserves existing bindings for zero-view updates. A one-view null handle still unbinds. A new regression failed before the correction; current-source Werror production UMD and callback builds and the full private Wine callback/lifetime suite passed after it. Public COM binding and native GPU execution remain unassessed.

Patch SHA-256 `224d48d4a5bf2af447de63b53110d984cc60e5112b99cee557cc11422ecb31c7`. Parent-authored small review correction, replayed against current source; no separately delegated review claimed.

## OpenGL · GL_BLEND texture environment shaders

Commit timestamp: 2026-11-25T03:24:33+02:00 · 2026-11-25 03:24:33 EET (UTC+02:00) · `f53f92c`

Current-source Werror builds and private Wine replay passed 112 production pixel-shader compilations, vertex-shader compilation, constant-buffer reflection and blend-mode state controls for formats 1 and 4. RGB and RGBA equations are implemented. Raster replay stops at the earlier mip-chain control with GL_INVALID_OPERATION and DXGI_ERROR_NOT_FOUND before blend assertions; blend pixels and native qualification remain open. Luminance upload into RGB storage does not qualify luminance internal formats.

Reviewed patch SHA-256 `e0957825ad96c7e862ff01e68655e1428c48bc4f1d41dcfd279fee650c2f8434`; independent review `plan5-review-036`. Code commit `f53f92c0ab5d993b54033006baaed93a4d11f6e2`.

## OpenGL · Edge-flag client arrays

Commit timestamp: 2026-11-25T03:17:58+02:00 · 2026-11-25 03:17:58 EET (UTC+02:00) · `04e4c0e`

Current-source production ICD and source-included fixture built with warnings as errors. Private Wine replay passed edge-array descriptors, stride and pointer guards, element and draw propagation, copied display-list inputs and production polygon-boundary assembly. Public WGL routing and native raster pixels remain unqualified.

Reviewed patch SHA-256 `9f4727e0f1725e84e6def9cb7c7653f557709960ec2a1ed3c97bf00a094b7b51`; independent review `plan5-review-035`. Code commit `04e4c0ec9906320fb9575506978e86fcd10ba447`.

## OpenGL · Integer material setters and bounded color-index queries

Commit timestamp: 2026-11-25T02:58:13+02:00 · 2026-11-25 02:58:13 EET (UTC+02:00) · d882d09

Reviewed patch SHA-256 58449e5911fc36856a08520554f0b9bbfed99422c0d590e3c9b386f3ead983db. The current-source production ICD and inline fixture built with Werror settings. Private Wine replay passed integer material scalar/vector entry points, signed color conversion, shininess and color-index arity, both faces, display-list copying, LIGHTING_BIT restore and invalid-call guards; the existing loaded-ICD material query regression also passed. Color-index framebuffer rendering, public WGL routing and native pixels remain unqualified.

Affected catalog rows: [glMateriali](https://nowlive.ro/nvos/#row=OpenGL/glMateriali), [glMaterialiv](https://nowlive.ro/nvos/#row=OpenGL/glMaterialiv), [glGetMaterialfv](https://nowlive.ro/nvos/#row=OpenGL/glGetMaterialfv), [glGetMaterialiv](https://nowlive.ro/nvos/#row=OpenGL/glGetMaterialiv).

## OpenGL · Bounded texture environment setters and queries

Commit timestamp: 2026-11-25T02:50:27+02:00 · 2026-11-25 02:50:27 EET (UTC+02:00) · `8ee60ef`

Reviewed patch SHA-256 `53c1b82edbcf86298691d1df5adff71657e6af7537c71055a31d578c127acb87`. The current-source production ICD and focused fixture builds passed with `-Wall -Wextra -Werror` (fixture cast warning suppression as reviewed). Private Wine replay passed scalar and vector environment mode/color setters and queries, invalid finite/range controls with state preservation, texture-parameter query regression, and texture-level/state regression. The Syswow64 `rundll32.exe` startup warning was nonfatal. Public WGL routing and native pixels remain unqualified.

Affected catalog rows: [glTexEnvf](https://nowlive.ro/nvos/#row=OpenGL/glTexEnvf), [glTexEnvfv](https://nowlive.ro/nvos/#row=OpenGL/glTexEnvfv), [glTexEnvi](https://nowlive.ro/nvos/#row=OpenGL/glTexEnvi), [glTexEnviv](https://nowlive.ro/nvos/#row=OpenGL/glTexEnviv), [glGetTexEnvfv](https://nowlive.ro/nvos/#row=OpenGL/glGetTexEnvfv), [glGetTexEnviv](https://nowlive.ro/nvos/#row=OpenGL/glGetTexEnviv).

## OpenGL · Display-list base and list calls

Commit timestamp: 2026-11-25T02:32:44+02:00 · 2026-11-25 02:32:44 EET (UTC+02:00) · `819f750`

Reviewed patch SHA-256 `88ab617525027d3ef25beb25830ccce3ad12121a458a5b4af3870ecd0860a424`. The production ICD and focused fixture built with `-Werror`; current-source private Wine replay passed signed and unsigned byte/short/int list indices, float truncation toward zero, packed byte encodings, copied list input, dynamic base during replay, nested lists, invalid arguments, base query, and Begin/End rejection. `GL_LIST_BIT` save/restore is implemented. Public WGL routing and native pixels remain unqualified.

Affected catalog rows: [OpenGL · glCallLists](https://nowlive.ro/nvos/#row=OpenGL/glCallLists), [OpenGL · glListBase](https://nowlive.ro/nvos/#row=OpenGL/glListBase).

## OpenGL · Bounded 2D texture parameter float query

Commit timestamp: 2026-11-25T02:11:25+02:00 · `6520ee9`

Reviewed patch `528d9cf2fcec110bfc6dc277a9496d48418762bd5da0ef9ed2edd3b2ccf2c4d5`.

Current-source Werror ICD and fixture builds passed. Private Wine direct ICD replay passed 2D scalar MIN/MAG filter and S/T wrap defaults, changed values, and rejected-call output guards; texture-level regression passed. Legal 1D, border color, priority and resident queries remain unsupported. Public WGL routing and native pixels remain open.

Affected catalog row: [OpenGL · glGetTexParameterfv](https://nowlive.ro/nvos/#row=OpenGL/glGetTexParameterfv).

## Direct3D 10/11 · Bounded stream-output declaration validation

Commit timestamp: 2026-11-25T02:08:23+02:00 · `715d9dd`

Reviewed SO02 patch `bf6538ee9863daff34d392838bdc758afc4249489fec3a46fd043b872770fc4b`, after the SO01 binding prerequisite `a7c36c5`.

Current-source Werror UMD and fixture builds passed. Private Wine typed callback suite verified D3D10 and D3D11 declaration guards alongside compute regression controls. The real VS/GS/PS DXBC fixture passed shader allocation, driver-copy lifetime, failed Render and unbind. Active capture, public COM calls and native GPU writes remain open.

Affected catalog rows: [D3D10 creation](https://nowlive.ro/nvos/#row=Direct3D%2010/ID3D10Device%3A%3ACreateGeometryShaderWithStreamOutput), [D3D11 creation](https://nowlive.ro/nvos/#row=Direct3D%2011/ID3D11Device%3A%3ACreateGeometryShaderWithStreamOutput).

## OpenGL · Signed integer color state queries

Commit timestamp: 2026-11-25T02:04:45+02:00 · `000d1e7`

Reviewed patch `dca316ab7189fe063556a2554eed7bc757c2555d47c29604bfe08a1f989106ba`.

Current-source MinGW Werror ICD and fixture build passed. Private Wine direct ICD replay passed color integer vectors and endpoints, lighting, ordinary state, and six clip planes. This verifies offline conversion and query behavior; public WGL routing and native pixels remain unqualified.

Affected catalog row: [OpenGL · glGetIntegerv](https://nowlive.ro/nvos/#row=OpenGL/glGetIntegerv).

## OpenCL · No-device compiler unload and Direct3D 11 · Stream-output admission

Commit timestamp: 2026-11-25T00:59:10+02:00 · 2026-11-25 00:59:10 EET (UTC+02:00) · `349a19d`; 2026-11-25T01:01:13+02:00 · 2026-11-25 01:01:13 EET (UTC+02:00) · `a7c36c5`

Reviewed OpenCL patch `38f11d497d74880e5a34391728e367c3985750f687390c1f64f433159064dbe1` passed current-head Werror Linux and MinGW builds, direct and real Linux loader unload, discovery controls, and a private Wine Windows fixture that printed the repeated valid unload, invalid-platform and no-device context result. Device/compiler resources and GPU execution remain unqualified.

Reviewed SO01 patch `5bd4aa847857dd021f70f8c22ea8bf3c2c1468e9e0086d0b90a31fd77e7a073c` passed a current-head Werror MinGW build and loaded WDK 11.0 UMD fixture. The fixture printed resource and UAV rejection guards and emitted four VB|SO admission markers. This covers binding admission only; active stream capture, GPU writes and public COM behavior remain unqualified.

Affected catalog rows:

- [OpenCL · clUnloadPlatformCompiler](https://nowlive.ro/nvos/#row=OpenCL/clUnloadPlatformCompiler)
- [Direct3D 10 · Stream output binding](https://nowlive.ro/nvos/#row=Direct3D%2010/Stream%20output%20binding)
- [Direct3D 11 · ID3D11Device::CreateBuffer](https://nowlive.ro/nvos/#row=Direct3D%2011/ID3D11Device%3A%3ACreateBuffer)

## OpenGL · Directional spotlight cone correction

Commit timestamp: 2026-11-24T23:49:08+02:00 · `3631ac4`

Integrated GL ICD and private Wine lighting replay passed directional spotlight cutoff and transformed direction at two raster positions, with positional spotlight, signed getter, display-list, clip-plane and material regressions passing. This is local ICD raster and state evidence; public native Windows pixels remain unqualified.

Affected catalog rows:

- [OpenGL · glLightf](https://nowlive.ro/nvos/#row=OpenGL/glLightf)
- [OpenGL · glLightfv](https://nowlive.ro/nvos/#row=OpenGL/glLightfv)
- [OpenGL · glLighti](https://nowlive.ro/nvos/#row=OpenGL/glLighti)
- [OpenGL · glLightiv](https://nowlive.ro/nvos/#row=OpenGL/glLightiv)
- [OpenGL · glGetLightfv](https://nowlive.ro/nvos/#row=OpenGL/glGetLightfv)
- [OpenGL · glGetLightiv](https://nowlive.ro/nvos/#row=OpenGL/glGetLightiv)

## Direct3D 11 · Bounded private compute packet preparation

Commit timestamp: 2026-11-24T23:39:37+02:00 · `963618e`

Pinned WDK-typed UMD and private Wine callback replays passed opt-in CS UAV/shader binding, bounded one-store metadata, packet opcode 20, RenderCb buffer rotation and rejection guards. The native CB0 mapping fixture passed previously. This prepares offline command submission only; the scheduler has no compute selector, and public COM Dispatch, GPU writes and hardware execution remain unqualified.

Affected catalog rows:

- [Direct3D 11 · ID3D11DeviceContext::CSSetUnorderedAccessViews](https://nowlive.ro/nvos/#row=Direct3D%2011/ID3D11DeviceContext%3A%3ACSSetUnorderedAccessViews)
- [Direct3D 11 · ID3D11DeviceContext::CSSetShader](https://nowlive.ro/nvos/#row=Direct3D%2011/ID3D11DeviceContext%3A%3ACSSetShader)
- [Direct3D 11 · ID3D11DeviceContext::Dispatch](https://nowlive.ro/nvos/#row=Direct3D%2011/ID3D11DeviceContext%3A%3ADispatch)
- [DirectCompute · Typed UAV](https://nowlive.ro/nvos/#row=DirectCompute/Typed%20UAV)
- [DirectCompute · Native dispatch](https://nowlive.ro/nvos/#row=DirectCompute/Native%20dispatch)

## DirectCompute · Bounded UAV CB0 mapping

Commit timestamp: 2026-11-24T23:24:53+02:00 · `3cf8d7c`

Offline fixture passed typed UAV view base, original allocation extent, 40-bit address, 64-bit width, offset, short-view, mapped-byte and unchanged-output guards. Private UMD replays passed. This prepares compute mapping only; public D3D11 UAV creation and native Dispatch/GPU writes remain unqualified.

Affected catalog rows:

- [DirectCompute · Typed UAV](https://nowlive.ro/nvos/#row=DirectCompute/Typed%20UAV)
- [DirectCompute · Native dispatch](https://nowlive.ro/nvos/#row=DirectCompute/Native%20dispatch)
- [Direct3D 11 · ID3D11Device::CreateUnorderedAccessView](https://nowlive.ro/nvos/#row=Direct3D%2011/ID3D11Device%3A%3ACreateUnorderedAccessView)

## Direct3D 11 · Bounded private UAV resource and view creation

Commit timestamp: 2026-11-24T23:22:04+02:00 · `10b1a2b`

Loaded WDK-typed DDI replay admitted legal UAV-bound buffers and bounded views, preserving ownership and rejection behavior. D3D10 UAV-only and D3D11 constant-buffer plus UAV combinations were rejected. This is private DDI evidence; public COM CreateBuffer/CreateUnorderedAccessView, CSSetUnorderedAccessViews, Dispatch and native GPU writes remain unqualified.

Affected catalog rows:

- [Direct3D 11 · ID3D11Device::CreateBuffer](https://nowlive.ro/nvos/#row=Direct3D%2011/ID3D11Device%3A%3ACreateBuffer)
- [Direct3D 11 · ID3D11Device::CreateUnorderedAccessView](https://nowlive.ro/nvos/#row=Direct3D%2011/ID3D11Device%3A%3ACreateUnorderedAccessView)
- [Direct3D 11 · ID3D11DeviceContext::CSSetUnorderedAccessViews](https://nowlive.ro/nvos/#row=Direct3D%2011/ID3D11DeviceContext%3A%3ACSSetUnorderedAccessViews)
- [Direct3D 11 · ID3D11DeviceContext::Dispatch](https://nowlive.ro/nvos/#row=Direct3D%2011/ID3D11DeviceContext%3A%3ADispatch)

## OpenCL · Corrected context-from-type validation

Commit timestamp: 2026-11-24T23:19:17+02:00 · `c40fb8d`

Direct Linux vendor, pinned public loader, and direct Windows vendor fixtures passed property ordering, duplicate sync/platform rejection, invalid type, callback data, invalid platform and no-device controls. Each valid request returned CL_DEVICE_NOT_FOUND; no context, compute device, queue or kernel was created.

Affected catalog rows:

- [OpenCL · clCreateContextFromType](https://nowlive.ro/nvos/#row=OpenCL/clCreateContextFromType)
- [OpenCL · Platform discovery and zero-device contract](https://nowlive.ro/nvos/#row=OpenCL/Platform%20discovery%20and%20zero-device%20contract)

## Vulkan · Controlled typed device and queue ownership

Commit timestamp: 2026-11-24T23:09:46+02:00 · `1a42fca`

Private Windows WDDM fixture passed controlled device creation, one stable transfer queue, distinct simultaneous devices, caller allocator lifetime, failed teardown retry and partial-create cleanup. Direct ICD replay passed and ordinary physical-device enumeration remains zero. vkGetDeviceProcAddr exposes destroy and queue getters, not vkQueueSubmit; module-pin failure and native GPU execution remain unverified.

Affected catalog rows:

- [Vulkan · Guarded WDDM transfer queue opener](https://nowlive.ro/nvos/#row=Vulkan/Guarded%20WDDM%20transfer%20queue%20opener)
- [Vulkan · vkEnumeratePhysicalDevices](https://nowlive.ro/nvos/#row=Vulkan/vkEnumeratePhysicalDevices)
- [Vulkan · vkCreateDevice](https://nowlive.ro/nvos/#row=Vulkan/vkCreateDevice)
- [Vulkan · vkDestroyDevice](https://nowlive.ro/nvos/#row=Vulkan/vkDestroyDevice)
- [Vulkan · vkGetDeviceQueue](https://nowlive.ro/nvos/#row=Vulkan/vkGetDeviceQueue)
- [Vulkan · vkGetDeviceQueue2](https://nowlive.ro/nvos/#row=Vulkan/vkGetDeviceQueue2)
- [Vulkan · vkGetDeviceProcAddr](https://nowlive.ro/nvos/#row=Vulkan/vkGetDeviceProcAddr)
- [Vulkan · vkQueueSubmit](https://nowlive.ro/nvos/#row=Vulkan/vkQueueSubmit)

## Vulkan · Private transfer queue lifetime

Commit timestamp: 2026-11-24T23:01:34+02:00 · `756fab1`

Private WDDM replay passed retained command-buffer and allocation-list views while the KMT context lived, preserved them after failed teardown, and cleared them after terminal teardown. Direct ICD replay passed; public physical-device enumeration remains zero and vkCreateDevice remains blocked. No native GPU execution is claimed.

Affected catalog rows:

- [Vulkan · Guarded WDDM transfer queue opener](https://nowlive.ro/nvos/#row=Vulkan/Guarded%20WDDM%20transfer%20queue%20opener)
- [Vulkan · vkCreateDevice](https://nowlive.ro/nvos/#row=Vulkan/vkCreateDevice)

## Vulkan · Allocation-list boundary fixture

Commit timestamp: 2026-11-24T22:58:48+02:00 · `8a596fa`

Private Wine WDDM fixture passed invalid allocation-list counts zero and one, valid count two recovery, ordered CPU readback and teardown. This tests a guarded private queue prerequisite; public vkCreateDevice remains blocked, and no physical device or native GPU execution was shown.

Affected catalog rows:

- [Vulkan · Guarded WDDM transfer queue opener](https://nowlive.ro/nvos/#row=Vulkan/Guarded%20WDDM%20transfer%20queue%20opener)
- [Vulkan · vkCreateDevice](https://nowlive.ro/nvos/#row=Vulkan/vkCreateDevice)

## OpenGL · Six user clip planes

Commit timestamp: 2026-11-24T22:56:24+02:00 · `0774434`

Direct ICD Wine replay passed six independent eye-space clip planes, transformed equations, enable and attribute restores, display-list equation copy, and CPU clipping of an exact triangle to area 0.5. Invalid seventh plane and a rejected line segment were checked. This is CPU boundary and direct ICD evidence; guest raster pixels remain unverified.

Affected catalog rows:

- [OpenGL · glClipPlane](https://nowlive.ro/nvos/#row=OpenGL/glClipPlane)
- [OpenGL · glGetClipPlane](https://nowlive.ro/nvos/#row=OpenGL/glGetClipPlane)
- [OpenGL · glEnable](https://nowlive.ro/nvos/#row=OpenGL/glEnable)
- [OpenGL · glDisable](https://nowlive.ro/nvos/#row=OpenGL/glDisable)
- [OpenGL · glIsEnabled](https://nowlive.ro/nvos/#row=OpenGL/glIsEnabled)
- [OpenGL · GL_MAX_CLIP_PLANES](https://nowlive.ro/nvos/#row=OpenGL/GL_MAX_CLIP_PLANES)

## OpenCL · Windows vendor discovery fixture

Commit timestamp: 2026-11-24T22:41:02+02:00 · `ed9e212`

A direct Windows vendor DLL replay passed platform discovery and name, GPU device enumeration returning CL_DEVICE_NOT_FOUND with zero count, and invalid device type rejection. This is direct vendor DLL scope; Windows public-loader registration, a hardware GPU, and compute execution remain unverified.

Affected catalog rows:

- [OpenCL · Platform discovery and zero-device contract](https://nowlive.ro/nvos/#row=OpenCL/Platform%20discovery%20and%20zero-device%20contract)
- [OpenCL · clGetPlatformIDs](https://nowlive.ro/nvos/#row=OpenCL/clGetPlatformIDs)
- [OpenCL · clGetPlatformInfo](https://nowlive.ro/nvos/#row=OpenCL/clGetPlatformInfo)
- [OpenCL · clGetDeviceIDs](https://nowlive.ro/nvos/#row=OpenCL/clGetDeviceIDs)

## OpenCL · Portable discovery qualification tests

Commit timestamp: 2026-11-24T22:36:20+02:00 · `2928c94`

Relocated private Linux and Windows builds passed with -Werror. Direct ICD replay checked platform metadata, invalid platform and device arguments, unknown extensions and ICD pointer equality; the public Linux loader returned -1001 with no vendor and found one platform with zero devices with the vendor file. The returned extension pointer was compared, not invoked; no compute device or kernel execution is qualified.

Affected catalog rows:

- [OpenCL · Platform discovery and zero-device contract](https://nowlive.ro/nvos/#row=OpenCL/Platform%20discovery%20and%20zero-device%20contract)
- [OpenCL · clGetPlatformIDs](https://nowlive.ro/nvos/#row=OpenCL/clGetPlatformIDs)
- [OpenCL · clGetPlatformInfo](https://nowlive.ro/nvos/#row=OpenCL/clGetPlatformInfo)
- [OpenCL · clGetDeviceIDs](https://nowlive.ro/nvos/#row=OpenCL/clGetDeviceIDs)
- [OpenCL · clGetDeviceInfo](https://nowlive.ro/nvos/#row=OpenCL/clGetDeviceInfo)
- [OpenCL · clGetExtensionFunctionAddressForPlatform](https://nowlive.ro/nvos/#row=OpenCL/clGetExtensionFunctionAddressForPlatform)
- [OpenCL · clGetExtensionFunctionAddress](https://nowlive.ro/nvos/#row=OpenCL/clGetExtensionFunctionAddress)
- [OpenCL · clIcdGetPlatformIDsKHR](https://nowlive.ro/nvos/#row=OpenCL/clIcdGetPlatformIDsKHR)

## OpenGL · Bounded material integer query

Commit timestamp: 2026-11-24T22:33:05+02:00 · `948e6ae`

Private loaded-ICD replay passed glGetMaterialiv ordinal 270, signed endpoints and interior color values, shared validation with glGetMaterialfv, and a valid query while an earlier error remained pending. This is direct ICD dispatch evidence; public guest pixels remain unverified.

Affected catalog rows:

- [OpenGL · glGetMaterialiv](https://nowlive.ro/nvos/#row=OpenGL/glGetMaterialiv)
- [OpenGL · glGetMaterialfv](https://nowlive.ro/nvos/#row=OpenGL/glGetMaterialfv)
- [OpenGL · glMaterialfv](https://nowlive.ro/nvos/#row=OpenGL/glMaterialfv)

## Vulkan · Guarded WDDM transfer queue opener

Commit timestamp: 2026-11-24T22:14:56+02:00 · `705bb31`

Private WDDM and direct ICD replay passed queue admission gates, ordered CPU readback, teardown and retry. The production ICD still enumerates zero physical devices and public vkCreateDevice remains unsupported; no guest or hardware result is claimed.

Affected catalog rows:

- [Vulkan · Guarded WDDM transfer queue opener](https://nowlive.ro/nvos/#row=Vulkan/Guarded%20WDDM%20transfer%20queue%20opener)
- [Vulkan · vkEnumeratePhysicalDevices](https://nowlive.ro/nvos/#row=Vulkan/vkEnumeratePhysicalDevices)
- [Vulkan · vkCreateDevice](https://nowlive.ro/nvos/#row=Vulkan/vkCreateDevice)

## OpenCL · Platform discovery with zero devices

Commit timestamp: 2026-11-24T22:09:47+02:00 · `7ddd48f`

Public Linux loader replay discovered the OSVGPU platform, read its metadata and returned CL_DEVICE_NOT_FOUND with zero devices; the empty-vendor control returned no platform. Direct vendor lookup returned the expected clIcdGetPlatformIDsKHR address without invoking that pointer. Context, queue and kernel execution remain unavailable.

Affected catalog rows:

- [OpenCL · Platform discovery and zero-device contract](https://nowlive.ro/nvos/#row=OpenCL/Platform%20discovery%20and%20zero-device%20contract)
- [OpenCL · clGetPlatformIDs](https://nowlive.ro/nvos/#row=OpenCL/clGetPlatformIDs)
- [OpenCL · clGetPlatformInfo](https://nowlive.ro/nvos/#row=OpenCL/clGetPlatformInfo)
- [OpenCL · clGetDeviceIDs](https://nowlive.ro/nvos/#row=OpenCL/clGetDeviceIDs)
- [OpenCL · clGetExtensionFunctionAddress](https://nowlive.ro/nvos/#row=OpenCL/clGetExtensionFunctionAddress)
- [OpenCL · clIcdGetPlatformIDsKHR](https://nowlive.ro/nvos/#row=OpenCL/clIcdGetPlatformIDsKHR)

## OpenGL · 24 stored vertex dispatch values

Commit timestamp: 2026-11-24T19:58:03+02:00 · `f1971fd`

A source-included production ICD fixture passed stored coordinates and default components for literal vertex ordinals 126–149; all 12 vector forms passed display-list source-copy replay. Public loaded-ICD dispatch pixels remain unverified.

Affected catalog rows:

- [OpenGL · 24 vertex slots stored-coordinate replay](https://nowlive.ro/nvos/#row=OpenGL/24%20vertex%20slots%20stored-coordinate%20replay)
- [OpenGL · glVertex2d](https://nowlive.ro/nvos/#row=OpenGL/glVertex2d)
- [OpenGL · glVertex2dv](https://nowlive.ro/nvos/#row=OpenGL/glVertex2dv)
- [OpenGL · glVertex2f](https://nowlive.ro/nvos/#row=OpenGL/glVertex2f)
- [OpenGL · glVertex2fv](https://nowlive.ro/nvos/#row=OpenGL/glVertex2fv)
- [OpenGL · glVertex2i](https://nowlive.ro/nvos/#row=OpenGL/glVertex2i)
- [OpenGL · glVertex2iv](https://nowlive.ro/nvos/#row=OpenGL/glVertex2iv)
- [OpenGL · glVertex2s](https://nowlive.ro/nvos/#row=OpenGL/glVertex2s)
- [OpenGL · glVertex2sv](https://nowlive.ro/nvos/#row=OpenGL/glVertex2sv)
- [OpenGL · glVertex3d](https://nowlive.ro/nvos/#row=OpenGL/glVertex3d)
- [OpenGL · glVertex3dv](https://nowlive.ro/nvos/#row=OpenGL/glVertex3dv)
- [OpenGL · glVertex3f](https://nowlive.ro/nvos/#row=OpenGL/glVertex3f)
- [OpenGL · glVertex3fv](https://nowlive.ro/nvos/#row=OpenGL/glVertex3fv)
- [OpenGL · glVertex3i](https://nowlive.ro/nvos/#row=OpenGL/glVertex3i)
- [OpenGL · glVertex3iv](https://nowlive.ro/nvos/#row=OpenGL/glVertex3iv)
- [OpenGL · glVertex3s](https://nowlive.ro/nvos/#row=OpenGL/glVertex3s)
- [OpenGL · glVertex3sv](https://nowlive.ro/nvos/#row=OpenGL/glVertex3sv)
- [OpenGL · glVertex4d](https://nowlive.ro/nvos/#row=OpenGL/glVertex4d)
- [OpenGL · glVertex4dv](https://nowlive.ro/nvos/#row=OpenGL/glVertex4dv)
- [OpenGL · glVertex4f](https://nowlive.ro/nvos/#row=OpenGL/glVertex4f)
- [OpenGL · glVertex4fv](https://nowlive.ro/nvos/#row=OpenGL/glVertex4fv)
- [OpenGL · glVertex4i](https://nowlive.ro/nvos/#row=OpenGL/glVertex4i)
- [OpenGL · glVertex4iv](https://nowlive.ro/nvos/#row=OpenGL/glVertex4iv)
- [OpenGL · glVertex4s](https://nowlive.ro/nvos/#row=OpenGL/glVertex4s)
- [OpenGL · glVertex4sv](https://nowlive.ro/nvos/#row=OpenGL/glVertex4sv)

## OpenGL · 32 TexCoord dispatch slots

Commit timestamp: 2026-11-24T19:35:43+02:00 · `bee4c6c`

The integrated ICD and distinct-value private Wine fixture passed scalar and vector TexCoord slots 94–125. An omitted slot 107 dispatch failed the expected negative control. This establishes direct ICD state, not public WGL routing or native projective pixels.

Affected catalog rows:

- [OpenGL · 32 TexCoord slots direct ICD state replay](https://nowlive.ro/nvos/#row=OpenGL/32%20TexCoord%20slots%20direct%20ICD%20state%20replay)
- [OpenGL · glTexCoord1d](https://nowlive.ro/nvos/#row=OpenGL/glTexCoord1d)
- [OpenGL · glTexCoord1dv](https://nowlive.ro/nvos/#row=OpenGL/glTexCoord1dv)
- [OpenGL · glTexCoord1f](https://nowlive.ro/nvos/#row=OpenGL/glTexCoord1f)
- [OpenGL · glTexCoord1fv](https://nowlive.ro/nvos/#row=OpenGL/glTexCoord1fv)
- [OpenGL · glTexCoord1i](https://nowlive.ro/nvos/#row=OpenGL/glTexCoord1i)
- [OpenGL · glTexCoord1iv](https://nowlive.ro/nvos/#row=OpenGL/glTexCoord1iv)
- [OpenGL · glTexCoord1s](https://nowlive.ro/nvos/#row=OpenGL/glTexCoord1s)
- [OpenGL · glTexCoord1sv](https://nowlive.ro/nvos/#row=OpenGL/glTexCoord1sv)
- [OpenGL · glTexCoord2d](https://nowlive.ro/nvos/#row=OpenGL/glTexCoord2d)
- [OpenGL · glTexCoord2dv](https://nowlive.ro/nvos/#row=OpenGL/glTexCoord2dv)
- [OpenGL · glTexCoord2f](https://nowlive.ro/nvos/#row=OpenGL/glTexCoord2f)
- [OpenGL · glTexCoord2fv](https://nowlive.ro/nvos/#row=OpenGL/glTexCoord2fv)
- [OpenGL · glTexCoord2i](https://nowlive.ro/nvos/#row=OpenGL/glTexCoord2i)
- [OpenGL · glTexCoord2iv](https://nowlive.ro/nvos/#row=OpenGL/glTexCoord2iv)
- [OpenGL · glTexCoord2s](https://nowlive.ro/nvos/#row=OpenGL/glTexCoord2s)
- [OpenGL · glTexCoord2sv](https://nowlive.ro/nvos/#row=OpenGL/glTexCoord2sv)
- [OpenGL · glTexCoord3d](https://nowlive.ro/nvos/#row=OpenGL/glTexCoord3d)
- [OpenGL · glTexCoord3dv](https://nowlive.ro/nvos/#row=OpenGL/glTexCoord3dv)
- [OpenGL · glTexCoord3f](https://nowlive.ro/nvos/#row=OpenGL/glTexCoord3f)
- [OpenGL · glTexCoord3fv](https://nowlive.ro/nvos/#row=OpenGL/glTexCoord3fv)
- [OpenGL · glTexCoord3i](https://nowlive.ro/nvos/#row=OpenGL/glTexCoord3i)
- [OpenGL · glTexCoord3iv](https://nowlive.ro/nvos/#row=OpenGL/glTexCoord3iv)
- [OpenGL · glTexCoord3s](https://nowlive.ro/nvos/#row=OpenGL/glTexCoord3s)
- [OpenGL · glTexCoord3sv](https://nowlive.ro/nvos/#row=OpenGL/glTexCoord3sv)
- [OpenGL · glTexCoord4d](https://nowlive.ro/nvos/#row=OpenGL/glTexCoord4d)
- [OpenGL · glTexCoord4dv](https://nowlive.ro/nvos/#row=OpenGL/glTexCoord4dv)
- [OpenGL · glTexCoord4f](https://nowlive.ro/nvos/#row=OpenGL/glTexCoord4f)
- [OpenGL · glTexCoord4fv](https://nowlive.ro/nvos/#row=OpenGL/glTexCoord4fv)
- [OpenGL · glTexCoord4i](https://nowlive.ro/nvos/#row=OpenGL/glTexCoord4i)
- [OpenGL · glTexCoord4iv](https://nowlive.ro/nvos/#row=OpenGL/glTexCoord4iv)
- [OpenGL · glTexCoord4s](https://nowlive.ro/nvos/#row=OpenGL/glTexCoord4s)
- [OpenGL · glTexCoord4sv](https://nowlive.ro/nvos/#row=OpenGL/glTexCoord4sv)

## OpenGL · Texture level and proxy queries

Commit timestamp: 2026-11-24T19:10:07+02:00 · `1116bc7`

Direct ICD Wine replay passed defined and undefined texture levels, proxy success and failure, integer and float level queries, and error cases. Public WGL routing and native texture pixels remain unqualified.

Affected catalog rows:

- [OpenGL · Texture level and proxy query direct ICD replay](https://nowlive.ro/nvos/#row=OpenGL/Texture%20level%20and%20proxy%20query%20direct%20ICD%20replay)
- [OpenGL · glTexImage2D](https://nowlive.ro/nvos/#row=OpenGL/glTexImage2D)
- [OpenGL · glGetTexLevelParameteriv](https://nowlive.ro/nvos/#row=OpenGL/glGetTexLevelParameteriv)
- [OpenGL · glGetTexLevelParameterfv](https://nowlive.ro/nvos/#row=OpenGL/glGetTexLevelParameterfv)

## OpenGL · Current raster color state queries

Commit timestamp: 2026-11-24T19:06:47+02:00 · `625102d`

Direct ICD DrvSetContext replay passed current raster color retrieval through float, double, boolean and normalized integer getters under local-viewer controls. The result is current raster-position state; public WGL routing and native pixels remain unqualified.

Affected catalog rows:

- [OpenGL · GL_CURRENT_RASTER_COLOR direct ICD state query](https://nowlive.ro/nvos/#row=OpenGL/GL_CURRENT_RASTER_COLOR%20direct%20ICD%20state%20query)
- [OpenGL · glGetFloatv](https://nowlive.ro/nvos/#row=OpenGL/glGetFloatv)
- [OpenGL · glGetDoublev](https://nowlive.ro/nvos/#row=OpenGL/glGetDoublev)
- [OpenGL · glGetBooleanv](https://nowlive.ro/nvos/#row=OpenGL/glGetBooleanv)
- [OpenGL · glGetIntegerv](https://nowlive.ro/nvos/#row=OpenGL/glGetIntegerv)

## Direct3D 9 · A8 render target fill and readback

Commit timestamp: 2026-11-24T19:01:55+02:00 · `0feda87`

Production UMD and private Wine DDI/caps fixtures passed alpha-bearing full clear, partial ColorFill, matched readback and padding. Independent C6 fixture confirmed the alpha color word. Native GPU pixels and public guest execution remain unqualified.

Affected catalog rows:

- [Direct3D 9 · D3D9 DDI A8R8G8B8 render target fill and readback](https://nowlive.ro/nvos/#row=Direct3D%209/D3D9%20DDI%20A8R8G8B8%20render%20target%20fill%20and%20readback)
- [Direct3D 9 · IDirect3DDevice9::Clear](https://nowlive.ro/nvos/#row=Direct3D%209/IDirect3DDevice9%3A%3AClear)
- [Direct3D 9 · IDirect3DDevice9::ColorFill](https://nowlive.ro/nvos/#row=Direct3D%209/IDirect3DDevice9%3A%3AColorFill)
- [Direct3D 9 · IDirect3DDevice9::GetRenderTargetData](https://nowlive.ro/nvos/#row=Direct3D%209/IDirect3DDevice9%3A%3AGetRenderTargetData)

## Direct3D 11 · CPU indirect instanced draws

Commit timestamp: 2026-11-24T18:56:52+02:00 · `1788a92`

Production UMD replay matched complete direct and indirect draw packets after synchronized CPU lock and decode of unbound default-buffer argument records. Invalid records and zero counts were checked. Public D3D11 is still gated; native GPU execute-indirect and guest pixels are unqualified.

Affected catalog rows:

- [Direct3D 11 · ID3D11DeviceContext::DrawIndexedInstancedIndirect](https://nowlive.ro/nvos/#row=Direct3D%2011/ID3D11DeviceContext%3A%3ADrawIndexedInstancedIndirect)
- [Direct3D 11 · ID3D11DeviceContext::DrawInstancedIndirect](https://nowlive.ro/nvos/#row=Direct3D%2011/ID3D11DeviceContext%3A%3ADrawInstancedIndirect)

## Vulkan · Physical-device properties2 ICD dispatch

Commit timestamp: 2026-11-24T18:48:13+02:00 · `3690646`

The ICD exposes VK_KHR_get_physical_device_properties2 and seven gated KHR physical-device commands. Direct ICD replay exercised all seven commands with VK_NULL_HANDLE through zero-device helper dispatch. Public loader replay verified instance creation and extension discovery, then returned the expected zero-device initialization failure. The Windows x64 ICD and test built, and private Wine direct replay passed. No physical-device result or guest behavior is claimed.

Affected catalog rows:

- [Vulkan · VK_KHR_get_physical_device_properties2](https://nowlive.ro/nvos/#row=Vulkan/VK_KHR_get_physical_device_properties2)
- [Vulkan · vkGetPhysicalDeviceFeatures2KHR](https://nowlive.ro/nvos/#row=Vulkan/vkGetPhysicalDeviceFeatures2KHR)
- [Vulkan · vkGetPhysicalDeviceProperties2KHR](https://nowlive.ro/nvos/#row=Vulkan/vkGetPhysicalDeviceProperties2KHR)
- [Vulkan · vkGetPhysicalDeviceFormatProperties2KHR](https://nowlive.ro/nvos/#row=Vulkan/vkGetPhysicalDeviceFormatProperties2KHR)
- [Vulkan · vkGetPhysicalDeviceImageFormatProperties2KHR](https://nowlive.ro/nvos/#row=Vulkan/vkGetPhysicalDeviceImageFormatProperties2KHR)
- [Vulkan · vkGetPhysicalDeviceQueueFamilyProperties2KHR](https://nowlive.ro/nvos/#row=Vulkan/vkGetPhysicalDeviceQueueFamilyProperties2KHR)
- [Vulkan · vkGetPhysicalDeviceMemoryProperties2KHR](https://nowlive.ro/nvos/#row=Vulkan/vkGetPhysicalDeviceMemoryProperties2KHR)
- [Vulkan · vkGetPhysicalDeviceSparseImageFormatProperties2KHR](https://nowlive.ro/nvos/#row=Vulkan/vkGetPhysicalDeviceSparseImageFormatProperties2KHR)

## Direct3D 11 · Callback table prerequisite

Commit timestamp: 2026-11-24T18:15:33+02:00 · `ac16880`

- Integrated D3D11 callback table construction in `ac16880` (`4a1138bbe84139f20bb1f69270335048b5ff632b398b1c6aa0a054c5bf396de8`). Enabled shipping UMD and private Wine fixture passed slot, guard, relocation, and device-create checks. Public FL11 admission remains unavailable.

Affected catalog rows:

- [Direct3D 11 · D3D11 callback table construction prerequisite](https://nowlive.ro/nvos/#row=Direct3D%2011/D3D11%20callback%20table%20construction%20prerequisite)

## OpenGL · Local viewer lighting state

Commit timestamp: 2026-11-24T18:14:13+02:00 · `844f5ff`

- Integrated OpenGL local viewer lighting state in `844f5ff` (`58d79a7b4b1ffa91a20be35792322c403ccdb4c10270c7287326cadffe0e3cbd`). Integrated ICD, fixture, and private Wine state replay passed. Review approved the source math within the implemented range; numeric pixel output remains unqualified.

Affected catalog rows:

- [OpenGL · glLightModelf](https://nowlive.ro/nvos/#row=OpenGL/glLightModelf)
- [OpenGL · glLightModelfv](https://nowlive.ro/nvos/#row=OpenGL/glLightModelfv)
- [OpenGL · glLightModeli](https://nowlive.ro/nvos/#row=OpenGL/glLightModeli)
- [OpenGL · glLightModeliv](https://nowlive.ro/nvos/#row=OpenGL/glLightModeliv)

## Direct3D 9 · A8 ColorFill host oracle

Commit timestamp: 2026-11-24T18:13:04+02:00 · `0501a68`

- Integrated A8 ColorFill host oracle in `0501a68` (`53572c8ebed23739161c4beb7b2f9eb96bf46987e12be91a2688433b39f48dc3`). Native host build and 32-bit alpha corruption checks passed. This is tooling evidence; driver A8 and guest pixels remain unqualified.

Affected catalog rows:

- [Direct3D 9 · ColorFill A8 host pixel oracle](https://nowlive.ro/nvos/#row=Direct3D%209/ColorFill%20A8%20host%20pixel%20oracle)

## OpenGL · Integer light dispatch

Commit timestamp: 2026-11-24T18:12:07+02:00 · `ed28038`

- Integrated OpenGL integer lighting dispatch in `ed28038` (`abf5d732013caf0b906bc49ed4249d19aec47c38e0a80f27d599e619716580be`). Production ICD and private Wine `--lighting` state replay passed for implemented pnames and error controls. Local viewer and native pixels remain unverified.

Affected catalog rows:

- [OpenGL · glLighti](https://nowlive.ro/nvos/#row=OpenGL/glLighti)
- [OpenGL · glLightiv](https://nowlive.ro/nvos/#row=OpenGL/glLightiv)

## OpenGL · Raster position slots 62–85

Commit timestamp: 2026-11-24T18:07:04+02:00 · `91ac70f`

- Integrated approved OpenGL raster position slots 62–85 in `91ac70f` (`a19bb8d83086fd321cf6c0a5cb10946a09f380dbcb24744b1866c991e8b07430`). Production ICD built on the combined source; approved private Wine state replay covered scalar/vector conversion and display-list capture. Native rendered pixels remain unverified.

Affected catalog rows:

- [OpenGL · glRasterPos2d](https://nowlive.ro/nvos/#row=OpenGL/glRasterPos2d)
- [OpenGL · glRasterPos2dv](https://nowlive.ro/nvos/#row=OpenGL/glRasterPos2dv)
- [OpenGL · glRasterPos2f](https://nowlive.ro/nvos/#row=OpenGL/glRasterPos2f)
- [OpenGL · glRasterPos2fv](https://nowlive.ro/nvos/#row=OpenGL/glRasterPos2fv)
- [OpenGL · glRasterPos2i](https://nowlive.ro/nvos/#row=OpenGL/glRasterPos2i)
- [OpenGL · glRasterPos2iv](https://nowlive.ro/nvos/#row=OpenGL/glRasterPos2iv)
- [OpenGL · glRasterPos2s](https://nowlive.ro/nvos/#row=OpenGL/glRasterPos2s)
- [OpenGL · glRasterPos2sv](https://nowlive.ro/nvos/#row=OpenGL/glRasterPos2sv)
- [OpenGL · glRasterPos3d](https://nowlive.ro/nvos/#row=OpenGL/glRasterPos3d)
- [OpenGL · glRasterPos3dv](https://nowlive.ro/nvos/#row=OpenGL/glRasterPos3dv)
- [OpenGL · glRasterPos3f](https://nowlive.ro/nvos/#row=OpenGL/glRasterPos3f)
- [OpenGL · glRasterPos3fv](https://nowlive.ro/nvos/#row=OpenGL/glRasterPos3fv)
- [OpenGL · glRasterPos3i](https://nowlive.ro/nvos/#row=OpenGL/glRasterPos3i)
- [OpenGL · glRasterPos3iv](https://nowlive.ro/nvos/#row=OpenGL/glRasterPos3iv)
- [OpenGL · glRasterPos3s](https://nowlive.ro/nvos/#row=OpenGL/glRasterPos3s)
- [OpenGL · glRasterPos3sv](https://nowlive.ro/nvos/#row=OpenGL/glRasterPos3sv)
- [OpenGL · glRasterPos4d](https://nowlive.ro/nvos/#row=OpenGL/glRasterPos4d)
- [OpenGL · glRasterPos4dv](https://nowlive.ro/nvos/#row=OpenGL/glRasterPos4dv)
- [OpenGL · glRasterPos4f](https://nowlive.ro/nvos/#row=OpenGL/glRasterPos4f)
- [OpenGL · glRasterPos4fv](https://nowlive.ro/nvos/#row=OpenGL/glRasterPos4fv)
- [OpenGL · glRasterPos4i](https://nowlive.ro/nvos/#row=OpenGL/glRasterPos4i)
- [OpenGL · glRasterPos4iv](https://nowlive.ro/nvos/#row=OpenGL/glRasterPos4iv)
- [OpenGL · glRasterPos4s](https://nowlive.ro/nvos/#row=OpenGL/glRasterPos4s)
- [OpenGL · glRasterPos4sv](https://nowlive.ro/nvos/#row=OpenGL/glRasterPos4sv)

## Direct3D 9 · C6 BGRX rectangle fill

Commit timestamp: 2026-11-24T18:00:55+02:00 · `343a9cd`

- Integrated C6 BGRX rectangle fill format correction in `343a9cd` (`130b341aa425d722d8aaa5f19390334d5de3429f55aa4fd579199b48b399f6d5`). Current-head KMD/UMD build, packet, C6 callback, exported D3D9 DDI, and UMD draw/readback fixtures passed offline. Native pixels remain unverified.

Affected catalog rows:

- [Direct3D 9 · IDirect3DDevice9::ColorFill](https://nowlive.ro/nvos/#row=Direct3D%209/IDirect3DDevice9%3A%3AColorFill)
- [Direct3D 9 · D3D9 DDI pfnColorFill (partial X8R8G8B8 rectangle)](https://nowlive.ro/nvos/#row=Direct3D%209/D3D9%20DDI%20pfnColorFill%20%28partial%20X8R8G8B8%20rectangle%29)

## Direct3D 9 · ColorFill public pixel probe tooling

Commit timestamp: 2026-11-24T17:46:14+02:00 · `78ffd20`

The host pixel oracle passed and the amd64 public probe compiled. No matched Windows guest execution or native ColorFill pixels are claimed.

Affected catalog rows:

- [Direct3D 9 · ColorFill public pixel probe tooling](https://nowlive.ro/nvos/#row=Direct3D%209/ColorFill%20public%20pixel%20probe%20tooling)

## Direct3D 9 · Synchronized render target readback

Commit timestamp: 2026-11-24T17:44:09+02:00 · `f9e1936`

The production DDI replay passed X8R8G8B8 full and offset readback, pitch, lock and unlock error cases. Public API calls and native pixels remain unverified.

Affected catalog rows:

- [Direct3D 9 · IDirect3DDevice9::GetRenderTargetData](https://nowlive.ro/nvos/#row=Direct3D%209/IDirect3DDevice9%3A%3AGetRenderTargetData)
- [Direct3D 9 · X8R8G8B8 render target DDI readback](https://nowlive.ro/nvos/#row=Direct3D%209/X8R8G8B8%20render%20target%20DDI%20readback)

## OpenGL · 32 core color dispatch slots

Commit timestamp: 2026-11-24T17:40:31+02:00 · `24731c4`

The integrated production ICD passed direct Wine state replay for Color3 and Color4 scalar and vector conversion, including display-list vector copy. Native rendered pixels remain unverified.

Affected catalog rows:

- [OpenGL · glColor3b](https://nowlive.ro/nvos/#row=OpenGL/glColor3b)
- [OpenGL · glColor3bv](https://nowlive.ro/nvos/#row=OpenGL/glColor3bv)
- [OpenGL · glColor3d](https://nowlive.ro/nvos/#row=OpenGL/glColor3d)
- [OpenGL · glColor3dv](https://nowlive.ro/nvos/#row=OpenGL/glColor3dv)
- [OpenGL · glColor3f](https://nowlive.ro/nvos/#row=OpenGL/glColor3f)
- [OpenGL · glColor3fv](https://nowlive.ro/nvos/#row=OpenGL/glColor3fv)
- [OpenGL · glColor3i](https://nowlive.ro/nvos/#row=OpenGL/glColor3i)
- [OpenGL · glColor3iv](https://nowlive.ro/nvos/#row=OpenGL/glColor3iv)
- [OpenGL · glColor3s](https://nowlive.ro/nvos/#row=OpenGL/glColor3s)
- [OpenGL · glColor3sv](https://nowlive.ro/nvos/#row=OpenGL/glColor3sv)
- [OpenGL · glColor3ub](https://nowlive.ro/nvos/#row=OpenGL/glColor3ub)
- [OpenGL · glColor3ubv](https://nowlive.ro/nvos/#row=OpenGL/glColor3ubv)
- [OpenGL · glColor3ui](https://nowlive.ro/nvos/#row=OpenGL/glColor3ui)
- [OpenGL · glColor3uiv](https://nowlive.ro/nvos/#row=OpenGL/glColor3uiv)
- [OpenGL · glColor3us](https://nowlive.ro/nvos/#row=OpenGL/glColor3us)
- [OpenGL · glColor3usv](https://nowlive.ro/nvos/#row=OpenGL/glColor3usv)
- [OpenGL · glColor4b](https://nowlive.ro/nvos/#row=OpenGL/glColor4b)
- [OpenGL · glColor4bv](https://nowlive.ro/nvos/#row=OpenGL/glColor4bv)
- [OpenGL · glColor4d](https://nowlive.ro/nvos/#row=OpenGL/glColor4d)
- [OpenGL · glColor4dv](https://nowlive.ro/nvos/#row=OpenGL/glColor4dv)
- [OpenGL · glColor4f](https://nowlive.ro/nvos/#row=OpenGL/glColor4f)
- [OpenGL · glColor4fv](https://nowlive.ro/nvos/#row=OpenGL/glColor4fv)
- [OpenGL · glColor4i](https://nowlive.ro/nvos/#row=OpenGL/glColor4i)
- [OpenGL · glColor4iv](https://nowlive.ro/nvos/#row=OpenGL/glColor4iv)
- [OpenGL · glColor4s](https://nowlive.ro/nvos/#row=OpenGL/glColor4s)
- [OpenGL · glColor4sv](https://nowlive.ro/nvos/#row=OpenGL/glColor4sv)
- [OpenGL · glColor4ub](https://nowlive.ro/nvos/#row=OpenGL/glColor4ub)
- [OpenGL · glColor4ubv](https://nowlive.ro/nvos/#row=OpenGL/glColor4ubv)
- [OpenGL · glColor4ui](https://nowlive.ro/nvos/#row=OpenGL/glColor4ui)
- [OpenGL · glColor4uiv](https://nowlive.ro/nvos/#row=OpenGL/glColor4uiv)
- [OpenGL · glColor4us](https://nowlive.ro/nvos/#row=OpenGL/glColor4us)
- [OpenGL · glColor4usv](https://nowlive.ro/nvos/#row=OpenGL/glColor4usv)

## Direct3D 10 · MSAA quality query correction

Commit timestamp: 2026-11-24T17:39:05+02:00 · `efa49d3`

Production UMD replay passed D24 4x quality and guarded SRGB color query checks against WDK 10.0.26100. Rendered MSAA pixels remain unverified.

Affected catalog rows:

- [Direct3D 10 · D24 4x MSAA quality query](https://nowlive.ro/nvos/#row=Direct3D%2010/D24%204x%20MSAA%20quality%20query)
- [Direct3D 10 · ID3D10Device::CheckMultisampleQualityLevels](https://nowlive.ro/nvos/#row=Direct3D%2010/ID3D10Device%3A%3ACheckMultisampleQualityLevels)
- [Direct3D 10 · ID3D10Device::CheckFormatSupport](https://nowlive.ro/nvos/#row=Direct3D%2010/ID3D10Device%3A%3ACheckFormatSupport)

## Direct3D 10 · Typed copy compatibility replay

Commit timestamp: 2026-11-24T17:36:39+02:00 · `1079879`

A production UMD fixture passed 24 typed full and boxed copy calls and rejected 24 cross-family calls. This adds test coverage; it does not admit new production formats or establish native pixels.

Affected catalog rows:

- [Direct3D 10 · Typed copy compatibility replay](https://nowlive.ro/nvos/#row=Direct3D%2010/Typed%20copy%20compatibility%20replay)
- [Direct3D 10 · ID3D10Device::CopyResource](https://nowlive.ro/nvos/#row=Direct3D%2010/ID3D10Device%3A%3ACopyResource)
- [Direct3D 10 · ID3D10Device::CopySubresourceRegion](https://nowlive.ro/nvos/#row=Direct3D%2010/ID3D10Device%3A%3ACopySubresourceRegion)

## WGL · Window-owned swap interval state

Commit timestamp: 2026-11-24T17:33:43+02:00 · `d3aa107`

The integrated ICD passed direct Wine replay for interval setting, querying, cross-window defaults, rebinding, and clamping. Native presentation timing remains unmeasured.

Affected catalog rows:

- [WGL · WGL_EXT_swap_control](https://nowlive.ro/nvos/#row=WGL/WGL_EXT_swap_control)
- [WGL · wglSwapIntervalEXT](https://nowlive.ro/nvos/#row=WGL/wglSwapIntervalEXT)
- [WGL · wglGetSwapIntervalEXT](https://nowlive.ro/nvos/#row=WGL/wglGetSwapIntervalEXT)

## OpenGL · Six signed normal dispatch slots

Commit timestamp: 2026-11-24T17:24:57+02:00 · `2fc9baf`

- Integrated signed OpenGL normal dispatch and affine conversion in `2fc9baf`. Direct `DrvSetContext` Wine replay passed exact rounded-float state and display-list checks for `glNormal3b/bv/i/iv/s/sv`. Updated six OpenGL catalog rows to Offline pass. Public WGL and native rendered pixels remain unqualified.

Affected catalog rows:

- [OpenGL · glNormal3b](https://nowlive.ro/nvos/#row=OpenGL/glNormal3b)
- [OpenGL · glNormal3bv](https://nowlive.ro/nvos/#row=OpenGL/glNormal3bv)
- [OpenGL · glNormal3i](https://nowlive.ro/nvos/#row=OpenGL/glNormal3i)
- [OpenGL · glNormal3iv](https://nowlive.ro/nvos/#row=OpenGL/glNormal3iv)
- [OpenGL · glNormal3s](https://nowlive.ro/nvos/#row=OpenGL/glNormal3s)
- [OpenGL · glNormal3sv](https://nowlive.ro/nvos/#row=OpenGL/glNormal3sv)

## Direct3D 9 · Full-target ColorFill DDI

Commit timestamp: 2026-11-24T17:13:09+02:00 · `c460cbe`

The production DLL passed a Wine DDI replay for a full X8R8G8B8 target and clear submission. Partial rectangle coverage and native pixels remain unverified.

Affected catalog rows:

- [Direct3D 9 · D3D9 DDI pfnColorFill (full X8R8G8B8 target)](https://nowlive.ro/nvos/#row=Direct3D%209/D3D9%20DDI%20pfnColorFill%20%28full%20X8R8G8B8%20target%29)
- [Direct3D 9 · IDirect3DDevice9::ColorFill](https://nowlive.ro/nvos/#row=Direct3D%209/IDirect3DDevice9%3A%3AColorFill)

## OpenGL · Six rectangle dispatch slots

Commit timestamp: 2026-11-24T17:09:08+02:00 · `4963e08`

The production ICD passed the Wine rectangle-state replay through DrvSetContext, including list capture and invalid primitive errors. Native rectangle pixels remain unverified.

Affected catalog rows:

- [OpenGL · glRectd](https://nowlive.ro/nvos/#row=OpenGL/glRectd)
- [OpenGL · glRectdv](https://nowlive.ro/nvos/#row=OpenGL/glRectdv)
- [OpenGL · glRectfv](https://nowlive.ro/nvos/#row=OpenGL/glRectfv)
- [OpenGL · glRectiv](https://nowlive.ro/nvos/#row=OpenGL/glRectiv)
- [OpenGL · glRects](https://nowlive.ro/nvos/#row=OpenGL/glRects)
- [OpenGL · glRectsv](https://nowlive.ro/nvos/#row=OpenGL/glRectsv)

## Direct3D 9 · Scaled system-memory blits

Commit timestamp: 2026-11-24T16:33:33+02:00 · `0215e02`

pfnBlt gained nearest-neighbor scaling, including overlapping rectangles. The production DLL passed the Wine replay with mocked runtime callbacks. Native Windows pixel verification is pending.

Affected catalog rows:

- [Direct3D 9 · D3D9 DDI pfnBlt scaled system-memory surfaces](https://nowlive.ro/nvos/#row=Direct3D%209/D3D9%20DDI%20pfnBlt%20scaled%20system-memory%20surfaces)


## Vulkan · submission owned descriptor staging

Current-source strict production ICD, WDDM and direct ICD builds passed, and both private Wine replays passed. The repeated simultaneous-use primary buffer fixture verified ordered copies with one staging entry per occurrence, plus failed destruction and retry. This remains synchronous submission-owned staging. Semaphore reservations and signal state, queue busy state, image layout planning, and fence and command-buffer lifetimes remain shared; deferred timeline execution is not implemented. The review noted that partial create failure after earlier entries and multi-entry execution failure still need targeted coverage. Native GPU qualification remains open.

Code commit: 0d63b3debeb7076664acdb00c7e830b578433b6c. Approved patch SHA-256: 09a60958b1bd98316886b5407aaa37b3dbfa30c0d2f716b1d44ad27b819abec6. Independent review: vulkan-review-submission-ownership-09a60958. Evidence: ./evidence.html#vulkan-descriptor-templates-887f710. Run records: /root/.t3/worktrees/vgpu-drivers/tmp/runs/merger/sprint-submission-staging-merge-01/.

## Vulkan · push descriptor 2 recorder metadata and atomic rollback fixture

Commit timestamp: 2026-11-26T12:00:00+02:00 · code commit pending

The strict WDDM fixture records exact requested stage masks as recorder metadata, preserves graphics and compute bind-point records, and verifies that an allocation failure after graphics preparation removes every record added by that call, reports `VK_ERROR_OUT_OF_HOST_MEMORY`, and frees temporary storage. Failure injection covers each of the three compute allocations following graphics preparation. Existing commands are outside the rollback tail by inspection. Strict production ICD, WDDM fixture and direct ICD builds passed; both private Wine replays exited zero.

These records do not demonstrate narrowed execution: `VkPushDescriptorSetInfo` graphics subsets still affect the entire graphics bind point at execution. This fixture has no shader consumption. The four core/KHR push2 rows remain Blocked; production dispatch, public exposure, shader consumption and native GPU qualification are not established.

Approved patch SHA-256 `d4732a18872ee658a213b3bc86fba7b63be8751c7621681b757cc667f42c52b9`; independent review `vulkan-review-push-descriptors2-d4732a18` (approved). Evidence: [push descriptor 2 atomic rollback fixture](./evidence.html#vulkan-push-descriptors2-atomic-EDC884C). Run: `/root/.t3/worktrees/vgpu-drivers/tmp/runs/merger/sprint-push-descriptors2-merge-01`.


## Vulkan · private QPC calibration prerequisite

Code commit: `ef10cc6cf2178429e5598566ff016b5223532cbc` · 2026-11-26T13:12:00+02:00. Approved patch SHA-256: `67e82d01754e7d2b001f790cb2fca2c24e3ac49f5a14d926798e27469389a090`. Independent review `vulkan-review-qpc-boundaries-67e82d01` approved with a discovery limitation.

Strict Windows production and discovery-enabled DLL builds, Windows direct and WDDM fixture builds, host ICD/test builds, host direct and loader-direct checks, and both private Wine replays passed. The fixture covers QPC bracketing, deviation rounding, overflow boundaries, changing frequencies, ordered samples and failure without output mutation. The private helper is not connected to Vulkan dispatch. Calibrated timestamp extensions and aliases remain unavailable pending a native device-domain source and cross-queue guarantee; the host QPC sample does not establish device correlation. Public `vkQueueSubmit` remains Blocked and physical-device enumeration remains zero.

Evidence: `./evidence.html#vulkan-qpc-boundaries-ef10cc6c`; logs: `../tmp/runs/merger/sprint-qpc-boundaries-merge-01/`.


## Vulkan · private descriptor-buffer layout arithmetic prerequisite

Code commit: `b2a945374f63ba9b811f790a78110d8117fdac76` · 2026-11-26T13:24:41+02:00. Approved patch SHA-256: `04bb9e3bf9d345e1b26153fc8b20a4f94b7834cf7fa26ec1b040103f275e8bd9`. Independent review `vulkan-review-descriptor-buffer-layout-04bb9e3b` approved the exact patch.

Strict production ICD, WDDM fixture and direct ICD builds passed with `-Wall -Wextra -Werror`; both private Wine replays passed. The WDDM-only checked calculator covers sparse bindings 1/7/42, a zero-count binding, total size 80, offsets 0/32/32 and multiplication overflow. It retains no public descriptor byte ABI. `VK_EXT_descriptor_buffer`, layout size/offset commands, descriptor encoding and descriptor-size property reporting remain gated; the encoded sizes and encoder representation remain outstanding. Catalog statuses are unchanged.

Evidence: `./evidence.html#vulkan-descriptor-buffer-layout-b2a94537`; logs: `../tmp/runs/merger/sprint-descriptor-buffer-layout-merge-01/`.


## Vulkan · deterministic BindDescriptorSets2 recorder fixture

Code commit: `29a8c48da730ec49fe8a9963a6f7d19471a833aa` · 2026-11-26T13:34:09+02:00. Approved patch SHA-256: `c36840af912829d0b9e70d38186527e4ce1ae79fa2a08dff3dc7f01165dc90e9`. Independent review `vulkan-review-bind2-c36840af` approved the exact patch.

Strict production ICD, WDDM fixture and direct ICD builds passed with `-Wall -Wextra -Werror`; both private Wine replays passed. The corrected fixture snapshots the reallocated live set, checks exactly graphics-then-compute records, and verifies each injected allocation failure preserves earlier bind points and offsets with exact out-of-host-memory reporting. This covers private recorder metadata only; shader consumption is absent. Maintenance6 stays unadvertised, public core/KHR command dispatch remains absent, and both catalog rows remain Blocked.

Evidence: `./evidence.html#vulkan-bind2-deterministic-29a8c48d`; logs: `../tmp/runs/merger/sprint-bind2-deterministic-merge-01/`.


## Vulkan · fixture host-copy Z-offset and transition validation

Code commit: `3158fb7332934055b55defeecf548ed428a0ec32` · 2026-11-26T13:41:09+02:00. Approved rebased patch SHA-256: `bf87c6bbc2b8217fc9840578caacc2bca6e9f2a3931f334eee9fb7787fe7db0d`. Independent verdict `vulkan-review-host-copy-stack-bf87c6bb` approved the exact stack patch; original semantics and coverage limitations remain in `vulkan-review-host-copy-z-f595be40`.

Strict production ICD, WDDM fixture and direct ICD builds passed with `-Wall -Wextra -Werror`; both private Wine replays passed. The fixture rejects nonzero Z image offsets and validates complete batches before writing. Transition usage checks validate both old and new layouts before commit. Host-copy helpers remain fixture-gated, the production DLL contains no fixture copy/transition symbols, and public host-image-copy capability and dispatch remain gated. Catalog statuses remain unchanged; no native guest or GPU behavior is claimed.

Evidence: `./evidence.html#vulkan-host-copy-z-fix-3158fb73`; logs: `../tmp/runs/merger/sprint-host-copy-z-fix-merge-01/`.


## Vulkan · fixture buffer device address provenance

Code commit: `fd38d8574ee7bab2c8543ed2a0896b31c8923f4c` · 2026-11-26T13:49:00+02:00. Approved patch SHA-256: `49656a1c481c1688f484702bf8384edc1f3bec8839ab86b54e0d87271d130bfb`. Independent review `vulkan-review-bda-stack-49656a1c` approved the combined fixture scope.

Strict production ICD, WDDM fixture and direct ICD builds passed with `-Wall -Wextra -Werror`; both private Wine replays passed. The fixture simulates WDDM allocation descriptor VA provenance for a bound buffer. A highest-page-aligned address case verifies overflow rejection when buffer size exceeds the remaining address range. This is not native WDDM descriptor copy-back. Public buffer-device-address and capture/replay remain gated; no native KMD, shader or public dispatch behavior is claimed. Catalog statuses are unchanged.

Evidence: `./evidence.html#vulkan-bda-fixture-fd38d857`; logs: `../tmp/runs/merger/sprint-bda-stack-merge-01/`.


## Vulkan · fixture host image-to-image destination overlap

Code commit: `cf52e1e4411cff0c54f4f3452c89420230ccf049` · 2026-11-26T14:01:57+02:00. Approved patch SHA-256: `f07575044ce78503a6dc26f7f302ddcefd23bfcdf2b6ec5f0410eee75821d392`. Independent review `vulkan-review-host-image-dst-overlap-f0757504` approved the exact patch.

Strict production ICD, WDDM fixture and direct ICD builds passed with `-Wall -Wextra -Werror`; both private Wine replays passed. The WDDM fixture covers both core and EXT aliases and verifies atomic rejection of destination-overlapping regions by checking the destination snapshot after each alias rejects.

Fixture coverage only; public host image copy capability and dispatch remain gated. The related catalog rows remain Unassessed. No native guest or GPU qualification is claimed.

Evidence: `./evidence.html#vulkan-host-image-dst-overlap-cf52e1e4`; logs: `../tmp/runs/merger/sprint-host-image-dst-overlap-merge-01/`.


## Vulkan · private Queue Submit 2 adapters

Code commit: `59f10a7c21dd67217b43ea7aa6c976996eccff7e` · 2026-11-26T15:40:22+02:00. Approved patch SHA-256: `e0e67cad0466a0ff1a080b08e66a1e6ce53203aa200f2eed71fe2bff7892c4da`. Independent review `vulkan-review-submit2-private-e0e67cad` approved the exact patch.

Strict production ICD, WDDM fixture and direct ICD builds passed with `-Wall -Wextra -Werror`; both private Wine replays passed. Private core/KHR adapters translate the supported fixture subset into owned legacy/timeline arrays and call the unchanged `queue_submit` ownership path. Eight injected translation-allocation failures left fence, semaphore and destination state unchanged before retry.

Public Submit2 proc lookup remains absent, synchronization2 reports false, and the extension remains unadvertised. Public command rows remain Blocked; extension and feature rows remain Unassessed. No public sync2 capability or conformance is claimed. The review did not include a deterministic parked-translation concurrency test.

Evidence: `./evidence.html#vulkan-submit2-private-59f10a7c`; logs: `../tmp/runs/merger/sprint-submit2-private-merge-01/`.


## Vulkan · private descriptor-buffer binding lock fixture

Code commit: `906074d83cb6fc371bdf02649a8d3ce6ce450cab` · 2026-11-26T15:51:48+02:00. Approved patch SHA-256: `0776ceece876eda3198c121ef718ce2fe752b5df5279775a74654de3adc770e4`. Independent review `vulkan-review-descriptor-binding-0776ceec` approved the exact patch.

Strict production ICD, WDDM fixture and direct ICD builds passed with `-Wall -Wextra -Werror`; both private Wine replays passed. The fixture checks owned buffer identity, layout identity/generation, bind/offset recording under shared locks, and the end dependency walk. Both bind allocations and all three offset allocations have injected-failure coverage with partial-record cleanup, preservation of prior records and host OOM reporting. The stale-layout regression reaches the intended lifetime check after recording a live buffer bind and offsets.

Private recorder functionality only. Public descriptor-buffer commands and extension remain gated; shader consumption and native execution are not established. Same-address generation reuse, buffer-handle reuse and a specific concurrent interleaving are not forced by this test. Catalog statuses are unchanged.

Evidence: `./evidence.html#vulkan-descriptor-binding-lock-906074d8`; logs: `../tmp/runs/merger/sprint-descriptor-binding-lock-merge-01/`.


## Vulkan · simulated KMD BDA descriptor copy-back fixture

Code commit: `87d0f4f725b0f6e91dc4187ae7709dc4e8ac69e2` · 2026-11-26T16:00:38+02:00. Approved patch SHA-256: `66053e2f91b8f0e61976a55a073108548e393e2b5c05d3a0a557ed81411175b0`. Independent runtime verdict `vulkan-review-bda-kmd-runtime-66053e2f` passed within limited scope.

Current-source WDK `wddm-check` passed with 20 warnings; the extracted callback fixture compiled with `-Werror=incompatible-function-pointer-types` and 16 other warnings; private Wine callback replay passed. The test executes extracted current KMD callback bodies and checks simulated VA copy-back for create/create-open descriptors, handle acquire/release accounting, external backing flags, and invalid-parameter rejection without address/handle publication.

VA publication, MDL operations and handle lookup are mocked. No real DxgKrnl marshalling, GPU mapping, UMD-to-KMD integration, shader address use, hardware/guest behavior or failed GPU publication is established. Public BDA exposure remains outside this verdict; catalog statuses are unchanged.

Evidence: `./evidence.html#vulkan-bda-kmd-copyback-87d0f4f7`; logs: `../tmp/runs/merger/sprint-bda-kmd-copyback-merge-01/`.

## Historical board dispositions · cards #35, #30, #49, #50, #126, #23, #134 and #200

These are administrative, ownership or investigation outcomes. They are not driver capabilities, implementation results, or accepted patches. The feature catalog and its five-card accepted-row evidence payload are unchanged.

- #35 — Outage recovery: the owner confirmed that the host power outage was unrelated to development, restored the vGPU host stack, and resumed native testing.
- #30 — Split: root signatures, pipeline state, DXBC SM5.0/5.1 shaders and draws moved to #130; DXIL shader model 6 moved to #131. #30 delivered no implementation.
- #49 — Owner decision: Edge's sandboxed GPU process refuses `osvgpu-shader-compiler.dll` with Code Integrity event 3033 because the package is test-signed. The owner closed the work for now; reopen when production signing is available.
- #50 — Known limitation accepted by the owner: after disabling the vGPU adapter, re-enabling it in the same running guest fails in StartDevice phase 5 with `0xC0000182` and Code 43 because the new instance rejects stale host ring descriptors. Re-enable requires a VM power cycle that starts a new QEMU process. No host reset or guest protocol experiment was authorized.
- #126 — External handoff: the guest-stream display integration was handed to the VM Watcher project, which owns that code. This vGPU board's related stream work ends at #125 and #127; #126 delivered no driver capability.
- #23 — Withdrawn by owner decision: no 32-bit WoW64 user-mode driver is planned; the package remains 64-bit only.
- #134 — Superseded and withdrawn without hand-in: #99 owns the planner and mapping work; the remaining #28 blocker, including virtual submission, belongs to #100. No work or accepted patch is attributed to #134.
- #200 — Premise withdrawn: the #162 test used a DXGI 1.0 factory, causing the reported keyed-mutex and NT-handle refusal premise. With DXGI 1.1, the tested keyed and NT-handle creation and lock paths passed. No driver change was needed.

The browser Changelog and the checklist's separate historical-dispositions section render these entries from `historical-dispositions.json`. Card #50 is also called out under checklist **Known limitations**. None of these entries changes a catalog status or claims a merged patch.
