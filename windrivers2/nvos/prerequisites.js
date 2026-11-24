// Each row describes one operation or implementation route, scoped to its evidence.
const evidence = id => './evidence.html#' + id
const plan = evidence('roadmap')
const vendor = 'https://docs.nvidia.com/vgpu/19.0/grid-vgpu-user-guide/grid-vgpu-introduction.html#api-support-vgpu'
export const prerequisites = {
  'WDDM': [
    [null,'Windows miniport and host channel','Observed','The G03 cold boot reached the desktop with the miniport started and PnP Code 0. This is the driver foundation for hardware paths on this guest.',evidence('WDDM')]],
  'Direct3D 1–7': [
    [null,'Windows legacy compatibility path','Planned','PLAN4 calls for running legacy clients and identifying the translation layer Windows selects. The backend for this guest is still unknown.',plan]],
  'DirectDraw': [
    [null,'Windows legacy display runtime','Planned','Surface creation, blits and presentation need a legacy client trial to identify the actual Windows translation path.',plan]],
  'Direct3D 9': [
    ['WDDM','HAL creation and target backing','Offline replay','The D3D9 runtime opens the UMD and supplies context and allocation callbacks. Replay covered X8R8G8B8 binding and clear. The earlier native HAL trial failed at creation.',evidence('Direct3D-9')]],
  'Direct3D 10': [
    ['WDDM','Hardware context and allocations','Observed','G03 cleared a target and read it back at FL10_1. The hardware path used the integrated driver.',evidence('Direct3D-10')],
    ['Shaders','Programmable draws','API contract','A programmable D3D10 draw needs a vertex shader and, for shaded color output, a pixel shader.','https://learn.microsoft.com/en-us/windows/win32/direct3d10/d3d10-graphics-programming-guide-pipeline-stages']],
  'Direct3D 11': [
    ['WDDM','Device negotiation and backing','Observed','The Windows runtime created an FL10_1 device on G03. FL11 admission still needs the required device tables, resource operations and pipeline stages.',evidence('Direct3D-11')],
    ['Shaders','Tessellated draws','Offline replay','Hull and domain programs must link with the vertex and pixel stages. The private packet replay passed. GPU submission also needs immutable shader allocations retained through retirement.',evidence('Direct3D-11')]],
  'Direct3D 12': [
    ['WDDM','GPU virtual addressing and device creation','Open gate','The adapter opens but returns zero device DDI versions. A usable device needs per-context VidMm mappings, ordered updates, residency and virtual submission.',evidence('Direct3D-12')],
    ['Shaders','Programmable pipeline execution','Planned','After device and queue bring-up, PLAN4 calls for a DXBC draw and a DXIL compute dispatch with verified results.',plan]],
  'DXGI': [
    ['WDDM','Adapter discovery and display ownership','Observed','The G03 D3D12 trial selected the OSVGPU DXGI adapter before device creation failed. Desktop output also depends on the driver display path.',evidence('Direct3D-12')],
    ['Direct3D 11','Desktop Duplication device','API contract','DuplicateOutput takes a Direct3D device created on the adapter that owns the output. The project recorded Sunshine desktop capture.', 'https://learn.microsoft.com/en-us/windows/win32/api/dxgi1_2/nf-dxgi1_2-idxgioutput1-duplicateoutput']],
  'Direct2D': [
    ['DXGI','Hardware device interoperation','API contract','The Direct2D device creation path accepts an IDXGIDevice. The selected device must support BGRA surfaces. Software render targets are a separate path.','https://learn.microsoft.com/en-us/windows/win32/api/d2d1_1/nf-d2d1_1-d2d1createdevice']],
  'DirectWrite': [
    ['Direct2D','Drawing laid-out text','Optional route','A Direct2D render target can draw a DirectWrite text layout. Font selection and layout can run independently of this renderer.','https://learn.microsoft.com/en-us/windows/win32/direct2d/direct2d-and-directwrite']],
  'DirectComposition': [
    ['DXGI','Swap-chain content on a visual','Observed','Native trials attached a DXGI swap chain. Present and DwmFlush succeeded even in cases where the expected pixels failed to appear on screen.',evidence('composition')],
    ['Direct3D 11','Rendered input to the tested visual','Observed','The native hardware probe verified exact D3D11 target pixels before Present. WARP separately displayed the attached frames.',evidence('composition')]],
  'DirectCompute': [
    ['Shaders','Compute program and dispatch state','Offline replay','The bounded compiler emitted SM89 code and set up CB0. Native dispatch still needs an accepted compute object on the host channel.',evidence('DirectCompute')],
    ['Direct3D 11','D3D11 dispatch route','API contract','A compute shader is bound on the device context, then Dispatch launches thread groups.','https://learn.microsoft.com/en-us/windows/win32/direct3d11/direct3d-11-advanced-stages-compute-shader'],
    ['Direct3D 12','D3D12 dispatch route','Alternative route','A D3D12 compute pipeline records dispatch on a command list. This route first needs a usable D3D12 device.',evidence('Direct3D-12')]],
  'DirectML': [
    ['Direct3D 12','Device and execution queue','API contract','DMLCreateDevice wraps an ID3D12Device. Operator execution needs D3D12 resources and command submission. The current UMD exposes zero device DDI versions.','https://learn.microsoft.com/en-us/windows/win32/api/directml/nf-directml-dmlcreatedevice']],
  'WGL': [
    ['WDDM','Display routing and ICD registration','Observed','The OSVGPU primary output reached its OpenGL ICD after cold boot. The secondary-display trial selected GDI Generic.',evidence('WGL')]],
  'OpenGL': [
    ['WGL','Native Windows window context','Observed','The verified fixed-function path used a WGL pixel format and ICD context on the OSVGPU primary display.',evidence('OpenGL')]],
  'EGL': [
    ['Direct3D 11','ANGLE hardware backend','Observed','The G03 window probe selected ANGLE’s D3D11 renderer and created an EGL window surface. Other EGL implementations may use a different backend.',evidence('angle')]],
  'OpenGL ES': [
    ['EGL','Window rendering through ANGLE','Observed','The probe created an EGL surface for a Win32 window, bound the GLES 3 default framebuffer, drew and swapped frames.',evidence('angle')]],
  'WebGL': [
    ['OpenGL ES','WebGL 1 rendering model','API contract','WebGL 1 follows OpenGL ES 2.0 semantics. A browser may translate these calls. The G03 Brave investigation identified ANGLE and a renderable-format failure.', 'https://registry.khronos.org/webgl/specs/latest/1.0/'],
    ['EGL','Chromium ANGLE surface path','Observed','The retained browser reported an invalid default renderable format. Standalone EGL and ANGLE trials isolate surface creation and presentation from browser behavior.',evidence('angle')]],
  'WebGL 2': [
    ['OpenGL ES','WebGL 2 rendering model','API contract','WebGL 2 follows OpenGL ES 3.0 semantics. Browser GPU-process attribution and canvas readback remain project qualification steps.','https://registry.khronos.org/webgl/specs/latest/2.0/']],
  'WebGPU': [
    ['Direct3D 12','Dawn D3D12 backend','Alternative route','A browser using Dawn’s D3D12 backend needs a usable D3D12 adapter and device. G03 backend selection remains unverified.','https://dawn.googlesource.com/dawn/'],
    ['Vulkan','Dawn Vulkan backend','Alternative route','A browser configured for Vulkan needs a physical device and a graphics or compute queue. The OSVGPU ICD currently enumerates zero devices.',evidence('Vulkan')]],
  'Vulkan': [
    ['WDDM','Windows adapter discovery and submission','Offline replay','The x64 loader finds the manifest and negotiates the ICD interface. Public device execution still needs an LUID-matched physical device, memory and queues.',evidence('Vulkan')],
    ['Shaders','SPIR-V pipeline execution','Offline replay','Private replay compiled and packed bounded SPIR-V graphics programs. Native submission and pixel readback are pending.',evidence('Vulkan')]],
  'Shaders': [
    [null,'Compiler inputs and target ISA','Offline replay','The compiler accepts bounded DXBC and SPIR-V inputs and emits Ada SM89 code. Execution additionally requires the consuming API to upload, bind and submit that program.',evidence('Direct3D-11')]],
  'OpenCL': [
    [null,'OpenCL ICD and kernel execution backend','Planned','The Q-series profile is listed for OpenCL. PLAN4 still needs a Windows ICD or translation backend, device memory, command queues and a kernel result checked against a CPU reference.',plan]],
  'CUDA': [
    [null,'Compatible NVIDIA driver ABI for the Q profile','Vendor contract','NVIDIA lists CUDA on RTX 6000 Ada Q-series. OSVGPU needs a compatible driver ABI and a qualified kernel execution path to run these applications.',vendor]],
  'CUDA Runtime': [
    ['CUDA','Compatible CUDA driver','API contract','The runtime library relies on the CUDA driver for contexts, allocations and kernel launches. A runtime DLL alone cannot qualify GPU execution.','https://docs.nvidia.com/cuda/cuda-runtime-api/driver-vs-runtime-api.html']],
  'NVENC': [
    ['WDDM','Direct encoder submission','Observed','The miniport submitted H.264 work to the encoder and read back the bitstream through 1080p. D3D shared-surface input is a separate pending integration.',evidence('NVENC')]],
  'NVDEC': [
    ['WDDM','Video engine channel and surfaces','Open gate','Native H.264 decode needs a qualified decoder object and channel, command completion and correctly backed output and reference surfaces.',evidence('NVDEC')]],
  'D3D11 Video': [
    ['Direct3D 11','Video device and context','API contract','Applications obtain ID3D11VideoDevice from a D3D11 device to query profiles and create decoders and output views.','https://learn.microsoft.com/en-us/windows/win32/api/d3d11/nn-d3d11-id3d11videodevice'],
    ['NVDEC','OSVGPU hardware decode backend','Open gate','Publishing H.264 decode requires resource-backed frames, reference pictures and completion on the decoder engine. The UMD currently publishes zero decoder profiles.',evidence('D3D11-Video')]],
  'D3D12 Video': [
    ['Direct3D 12','Video device and command queues','API contract','Video capabilities are queried from the D3D12 device. Video command lists and resources require a functioning D3D12 device first.','https://learn.microsoft.com/en-us/windows/win32/api/d3d12video/nn-d3d12video-id3d12videodevice']],
  'DXVA': [
    ['Direct3D 9','DXVA2 decoder service','API contract','The D3D9 path creates a video service using a D3D device. The service enumerates supported decoder configurations.','https://learn.microsoft.com/en-us/windows/win32/api/dxva2api/nf-dxva2api-dxva2createvideoservice'],
    ['D3D11 Video','D3D11 decoder interface','Alternative route','A D3D11 client queries video-device profiles and output formats. OSVGPU still needs a qualified decode backend.',evidence('D3D11-Video')]],
  'Media Foundation': [
    ['D3D11 Video','D3D11-aware hardware transform','Optional route','A hardware transform can share a D3D11 device through an MF DXGI device manager. A software decoder can verify an encoder bitstream independently.','https://learn.microsoft.com/en-us/windows/win32/medfound/supporting-direct3d-11-video-decoding-in-media-foundation']],
  'WoW64': [
    ['WDDM','32-bit driver discovery','Offline replay','The package registers the x86 UMD separately. Wine exercised its DDI callbacks. A matching installed package is needed for native Windows qualification.',evidence('WoW64')],
    ['Shaders','x86 shader compiler closure','Offline replay','The D3D10 x86 path loads a matching compiler and its PE32 dependencies. Replay compiled and uploaded real vertex and pixel shaders.',evidence('WoW64')]],
  'NVIDIA RTX': [
    ['Direct3D 12','DXR implementation path','Alternative route','Windows DXR requires a D3D12 device that reports a raytracing tier, acceleration structures and ray-dispatch support.','https://learn.microsoft.com/en-us/windows/win32/direct3d12/direct3d-12-raytracing'],
    ['Vulkan','Vulkan ray tracing path','Alternative route','A Vulkan backend must expose the relevant acceleration-structure and ray-tracing features on a physical device. OSVGPU device enumeration is still empty.',evidence('Vulkan')]],
  'OpenXR': [
    [null,'Installed OpenXR runtime','API contract','The runtime must expose a compatible graphics binding. The application supplies the selected graphics device or context at session creation.','https://registry.khronos.org/OpenXR/specs/1.1/html/xrspec.html'],
    ...['Direct3D 11','Direct3D 12','Vulkan','OpenGL'].map(api=>[api,'Graphics binding','Alternative route','An OpenXR runtime offering the '+api+' binding can use that graphics path for a session. The project has no native OpenXR session receipt.',plan])],
  'NVAPI': [
    [null,'Vendor NVAPI implementation','Vendor contract','Windows applications load the NVIDIA API library and initialize it before querying GPU or display interfaces. The project has no verified OSVGPU implementation for this ABI.','https://developer.nvidia.com/nvapi']],
  'vGPU SDK': [
    [null,'Vendor remote graphics provider','Vendor contract','The vGPU guide lists the SDK for remote graphics acceleration. The project has no qualified SDK session or evidence tying it to a specific rendering API.',vendor]]
}
