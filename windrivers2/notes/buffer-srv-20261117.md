# Typed buffer SRV work after .263

Live263/oem261/Code0 remains unchanged. Fresh18000-line trace has successful
native shader compilation and continuing512KiB DEFAULT bind8 buffer requests.
Current UMD buffer resource validation rejects bind8. Interleaved trace prevents
claiming this alone explains DWM E_OUTOFMEMORY; need subsequent fresh evidence.

Implemented preparatory C997 float4 typed-buffer descriptor helper in texture.h.
Bounds use logical width, not padded allocation; range/address overflow and
nonbuffer/unsupported format rejection leave output unchanged. CPU coverage
includes nonzero first element, count crossing16bits, final element, padding
exclusion and overflow. Full make test passes. Header encoding cross-checked
against local open-gpu-doc clc997tex.h and Mesa nil descriptor.rs buffer path.

No live packet/UMD admission changed. Next implement view metadata/lifetime,
versioned packet ranges and kernel descriptor construction, compiler buffer
load lowering, then Windows CPU and GPU Buffer<float4>.Load readback before
claiming typed buffer support. Do not merely accept bind8 without real SRV
lowering and bounded runtime transport. Presentation remains incomplete.

Compiler preparation now implemented: flag8 BUFFER_LOADS adds typed-buffer
resource mapping and admits float txf buffer operations in the fixed t-register
pool lowering. Flag2 textures is also needed. Existing UMD still requests7, so
no buffer shaders are admitted live. Authored Buffer<float4>.Load fixture at t3
compiles with flag11, srv_mask8, sampler_mask0, local_bytes0; without opt-in it
rejects. Full compiler regressions pass, including rejecting vertex-ID without
its own flag. Host and Windows compiler builds pass. CPU descriptor/draw tests
pass. No guest changes this turn. Next extend versioned program metadata with
buffer-vs-texture usage, transport view format/first/count, validate shader/view
kind and kernel ranges. Current full packet3472bytes fits4KiB; naive256-view
metadata expansion exceeds that, so account for runtime command-buffer sizing
(ContextInfo.DmaBufferSize currentlyPAGE_SIZE). Do not turn on flag8 in UMD
until this contract and GPU Buffer.Load validation exist.

ABI/transport source integration checkpoint: compilerABI3/program208bytes adds
buffer_mask[4] subset metadata. Host tests cover texture maskempty/buffer t3mask8,
and reject ABI1/2. Both host and Windows compiler builds pass. UMD stillflags7
and rejects any unexpected buffer_mask; buffer resource admission unchanged.

Textured packet nowopcode4,size6544 with per-stage/slot format,first,count.
Format0 selects existingTexture2D (first/count mustzero); format2 selectsfloat4
buffer. Kernel validates logical bounds/aliasing before descriptor construction;
inactive view metadata mustzero. Context DmaBufferSize increased to8192 so
runtime command buffer can hold expanded packet; GPU encoder stays768dwords
and existing semaphore/page constraints. CPU transport tests passed, including
subranges, padding exclusion, failed-build output preservation, aliases.
KMD/UMD/test/probe cross-build passed. Wine UMDCPU rerun session64276 passed exit0; corrected stale mock flag
expectation to include the existing vertex-ID opt-in.
No deployment; live263 unchanged. Next implement actual UMD buffer resource/view
admission, per-view first/count retention, shader/view kind checks and flag8
only after packet metadata populated. Then Windows tests and Buffer.LoadGPU
probe. Previously signed out/stage-wddm-263 remains originalABI2 package; build/
artifacts nowABI3, so do not reuse them under263 manifest. Use nextversion.

UMD integration nowimplemented in source: buffer resource bind8 admission,
float4 SRV format/range validation, retainedfirst/count, lifecycle invalidation,
shaderbuffer_mask vs resourcekind check, per-slot viewpacket metadata. Compiler
request nowflags15; unexpected buffer bits outside srv_mask reject. Dedicated
CPU tests exercise actualcallbacks, nonzero first/lastvalidrange, overflow,
zero/unsupportedformat, padding exclusion, packetmetadata, kindmismatch and
resource-destruction invalidation. WineCPU exit0, allhost/compiler tests pass;
UMD DLL build/export check pass. No deployment; live263 unchanged. Next build
GPU Buffer<float4>.Load probe with subrange/sourceupdate/rebind coverage and
exactpixels, then signed264 coherentABI3 package and target-only validation.
D3D10 CheckFormatSupport has no bufferloadflag; keep unsupported float4texture
sampling unadvertised. Runtime acceptance must be tested by the real probe.

Authored osvgpu-d3d10-buffer-test.cpp: runtimecompiled SM4 proceduralVS and
Buffer<float4>.Load t3PS; explicitNVIDIAadapter with identitycheck, exactRGBA8
readback. Viewfirst5/10,rebindoriginal5,sourceUpdateSubresource;4cases32pixels.
WARP reference PID4780 exit0 allpass. Signed264 coherentABI3 build/export/signature
checks passed. Stage session95554 active; originaldisk inode9831773,size46687780864
verified. No264 install yet; observe originalstage before anyretry. Next stage
hashes, KeepDisabled install/freshworker perPLAN, WindowsCPU, clear/vertex/
texture then bufferprobe. All helpers prepared; upload session uses toolrecord.

264 GPU proof: stagehash4160; install1896/oem262; targetfreshworker; enable5648
Code0. Disk inode9831773,size46884519936. Cleanprobes4948; WindowsCPU1496pass.
Clear32frames/vertex-ID pass. Texturewrapper7628/child7272 all9casespass; long
wait inspected queue0 and partialstdout, original process eventually exit0.
Noninvasive CDB observation attempted, no reset/relaunch. Bufferwrapper5748/
child6824 exit0:4cases32pixels exact, explicitadapter10de:26b1 identitymatch
and DriverStoreUMD path verified. No hostGPUfault observed. Float4 typed buffer
load/subrange/viewrebind/update nowGPUvalidated. Presentation stillunfinished.
