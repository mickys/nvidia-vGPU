"""Generate catalog.json in the Vite staging directory from SDK and registry snapshots."""
import html
import json
import re
import sys
import xml.etree.ElementTree as ET
from pathlib import Path

inputs, sdk, destination = map(Path, sys.argv[1:])
catalog = {}
vendor = 'https://docs.nvidia.com/vgpu/19.0/grid-vgpu-user-guide/grid-vgpu-introduction.html#api-support-vgpu'
ms = 'https://learn.microsoft.com/en-us/windows/win32/'
guide = {'Direct3D 11':'DirectX 11','Direct3D 12':'DirectX 12','OpenGL':'OpenGL 4.6','Vulkan':'Vulkan 1.3','OpenCL':'OpenCL 3.0','CUDA':'CUDA 13.0','DXVA':'DXVA','Direct2D':'Direct2D','NVIDIA RTX':'NVIDIA RTX','vGPU SDK':'Remote graphics acceleration SDK'}
def add(api,name,description,scope,layer,label,url,status='Unassessed'):
    entry = catalog.setdefault(api, {'scope':('NVIDIA vGPU 19 lists '+guide[api]+'. ' if api in guide else '')+'Optional capabilities depend on the installed runtime, profile and driver.', 'rows':{}})
    entry['rows'].setdefault(name,[name,description,status,scope,layer,label,url])
def words(name):
    return re.sub(r'(?<=[a-z0-9])(?=[A-Z])',' ',name.replace('_',' ')).strip()
def clean(text):
    return ' '.join(html.unescape(re.sub('<[^>]*>', ' ',text)).split())
def checkpoint(api,name,desc,status):
    add(api,name,desc,guide.get(api,'Profile query required'),'Windows qualification','Project evidence','./evidence.html#'+api.replace(' ','-'),status)
for api, name, description, status in [
('Direct3D 11','FL10_1 clear and readback','Native G03 cleared a target and verified the full readback at feature level 10_1.','Native pass'),
('Direct3D 11','FL11_0 device creation','Public negotiation stops at FL10_1. An FL11 request returns unsupported.','Missing'),
('Direct3D 11','Resource, SRV and DSV creation','Private 11.0 table fixtures verify bounded resource and view descriptors.','Offline pass'),
('Direct3D 11','Output-merger target binding','Private slot 30 binds validated RTV/DSV attachments. Active UAVs are rejected.','Offline pass'),
('Direct3D 11','Dynamic buffer discard','Live callback replay covered busy Map, failed Unmap and error reporting.','Offline pass'),
('Direct3D 11','Minimum resource LOD','Private shader and sampler replay covered the single SRV and sampler path.','Offline pass'),
('Direct3D 11','Triangle tessellation','Paired hull/domain programs produced a 660-dword draw in CPU replay. Production submission is pending.','Offline pass'),
('Direct3D 11','3840 × 2160 staging readback','Each target needs 8,100 backing pages. Full-span host mapping and readback remain open.','Blocked'),
('Direct3D 10','FL10_1 clear and readback','Native D3D10 clear and full readback on G03.','Native pass'),
('Direct3D 9','X8R8G8B8 target clear','Mocked Windows callbacks exercised allocation, binding and clear.','Offline pass'),
('Direct3D 9','Native HAL creation','Not implemented. x64 probe as the desktop user on 2026.11.27.357 (2026-11-29): the runtime loads the osvgpu UMD, GetDeviceCaps(HAL) returns 0x8876086a and CreateDevice(HAL) returns 0x8876086c. The UMD reports an empty D3DCAPS9 and has no draw or shader device functions; no native HAL pass is on record. x86 is untested (no WoW64 UMD is registered).','Blocked'),
('Direct3D 12','Adapter open and version query','Export and adapter lifetime verified under Wine. The adapter reports zero device DDI versions.','Offline pass'),
('Direct3D 12','Device creation','Per-context VidMm GPU virtual addressing and ordered mapping updates are prerequisites. Native (2026.11.27.357, 2026-11-29): D3D12CreateDevice(11_0) returns 0x887a0004. The runtime loads and unloads the osvgpu UMD during that call; the UMD reports zero device DDI versions, and the miniport reports WDDM 2.9 without GPU virtual addressing.','Missing'),
('OpenGL','Fixed-function GL 1.1 rendering','Native ICD rendering with OSVGPU primary after cold boot.','Native pass'),
('WGL','Secondary-display ICD selection','With OSVGPU secondary the observed window used GDI Generic.','Blocked'),
('Vulkan','Loader and instance negotiation','x64 Windows ICD discovery and negotiation passed offline. The ICD reports zero physical devices.','Offline pass'),
('Vulkan', 'Public logical device', 'Native Windows loader qualification created a Vulkan 1.0 logical device and retrieved its transfer queue on the released 2026.11.27.357 miniport (one transfer-only queue family, flags 0x4). This result covers the tested transfer profile. A separate signed trial exposed GRAPHICS|TRANSFER and rendered a static triangle. Graphics and compute qualification for the integrated driver, and full Vulkan 1.3 conformance, remain open.', 'Native pass'),
('Vulkan','Private SPIR-V draw and copy','Offline packet replay and reference pixels cover bounded draw and copy.','Offline pass'),
('DirectCompute','Single-store compute shader','Bounded SM89 compilation and constant-buffer setup passed offline.','Offline pass'),
('DirectCompute','Native dispatch','Host compute-object allocation and binding remain unqualified.','Blocked'),
('NVENC','H.264 encode through 1080p','Direct hardware encoder produced H.264 with decoded luma PSNR of 46–49 dB.','Native pass'),
('NVDEC','Resource-backed H.264 decode','Decoder channel, surface layout and completion contracts remain open.','Missing'),
('D3D11 Video','Decoder profile enumeration','OSVGPU currently advertises zero decoder profiles.','Missing'),
('DXGI','Desktop Duplication capture','Sunshine captured the desktop and streamed using the software libx264 encoder.','Native pass'),
('WDDM','Cold boot and desktop','Ordinary driver reached the G03 Windows desktop with PnP Code 0.','Native pass'),
('WoW64','x86 UMD and compiler','Wine loaded the PE32 closure and compiled real shaders through mocked WDDM callbacks.','Offline pass')]:
    checkpoint(api,name,description,status)

registry_sources={'gl':'OpenGL-Registry','wgl':'OpenGL-Registry','vk':'Vulkan-Docs','cl':'OpenCL-Docs','egl':'EGL-Registry','xr':'OpenXR-SDK-Source'}
for api,key,tag,limit in [('OpenGL','gl','gl',4.6),('OpenGL ES','gl','gles2',3.2),('OpenGL ES','gl','gles1',1.1),('WGL','wgl','wgl',1),('Vulkan','vk','vulkan',1.3),('OpenCL','cl','opencl',3),('EGL','egl','egl',1.5),('OpenXR','xr','openxr',1.1)]:
    root=ET.parse(inputs/(key+'.xml')).getroot()
    source='https://github.com/KhronosGroup/'+registry_sources[key]
    definitions={c.findtext('proto/name') or c.get('name'):c for c in root.findall('commands/command')}
    platforms={p.get('name'):p.get('protect','') for p in root.findall('platforms/platform')}
    for f in root.findall('feature')+root.findall('extensions/extension'):
        ext=f.tag=='extension'
        if tag not in re.split('[|,]',f.get('supported' if ext else 'api','')): continue
        platform=f.get('platform')
        if platform and platform not in ('win32','provisional'): continue
        name=f.get('name')
        if re.search(r'_(xlib|xcb|wayland|android|metal|macos|ios|fuchsia|directfb|screen_surface|ggp|vi_surface|drm|acquire_xlib|display_surface_counter_android)',name,re.I): continue
        base=not ext and float(f.get('number','0'))<=limit
        claim='Published API version' if base and api in guide else 'Profile query required'
        tier='Extension' if ext else 'Core '+f.get('number','')
        add(api,name,words(name)+' · '+tier,claim,'Installable runtime', 'Registry',source)
        for req in f.findall('require'):
            if req.get('api') and tag not in req.get('api').split(','):continue
            for cmd in req.findall('command'):
                symbol=cmd.get('name')
                definition=definitions.get(symbol)
                params=[] if definition is None else [p.findtext('name','') for p in definition.findall('param')]
                add(api,symbol,words(re.sub('^(gl|wgl|vk|cl|egl|xr)(?=[A-Z])','',symbol))+' · '+name+(' ('+', '.join(params)+')' if params else ''),claim,'Installable runtime','Registry',source)
    if key=='vk':
        for t in root.findall('types/type'):
            group=t.get('name','')
            if group.startswith('VkPhysicalDevice') and ('Features' in group or 'Properties' in group or group=='VkPhysicalDeviceLimits'):
                for m in t.findall('member'):
                    field=m.findtext('name','')
                    if field in ('pNext','sType') or not field:continue
                    add(api,group+'.'+field,words(field)+' · device capability query','Profile query required','Vulkan ICD','Vk reference','https://docs.vulkan.org/refpages/latest/refpages/source/'+group+'.html')
families={'Direct3D 9':'d3d9*.h','Direct3D 10':'d3d10.h d3d10_1.h d3d10*shader.h','Direct3D 11':'d3d11.h d3d11_[1-4].h d3d11shader.h','Direct3D 12':'d3d12.h d3d12shader.h','D3D12 Video':'d3d12video.h','DXGI':'dxgi.h dxgi1_*.h dxgiformat.h','DirectDraw':'ddraw.h','Direct3D 1–7':'d3d.h d3dcaps.h','Direct2D':'d2d1*.h','DirectWrite':'dwrite*.h','DirectComposition':'dcomp.h','DXVA':'dxva.h dxva2api.h dxvahd.h','DirectML':'DirectML.h','Media Foundation':'mfapi.h mfidl.h mftransform.h mfobjects.h','WDDM':'d3dkmthk.h','Shaders':'d3dcommon.h d3dcompiler.h'}
for family,patterns in families.items():
    for pattern in patterns.split():
        for path in sorted(sdk.glob('*/'+pattern)):
            text=path.read_text(errors='replace')
            source=ms+'api/'+path.stem.lower()+'/'
            def sdkrow(name,desc,api=family):
                add(api,name,desc,'API family listed' if api in guide else 'Profile query required','Windows SDK 26100',path.name,source)
            # Match C++ interface declarations in MIDL output and the older COM macros.
            interfaces=r'(?:\b(I[A-Za-z0-9_]+)\s*:\s*(?:public\s+)?I\w+|DECLARE_INTERFACE(?:_IID)?_?\(\s*(I\w+)[^)]*\))\s*\{([^{}]*)\}'
            for i in re.finditer(interfaces,text,re.S):
                owner=i[1] or i[2]
                api='D3D11 Video' if family=='Direct3D 11' and 'Video' in owner else family
                for method in re.finditer(r'(?:STDMETHOD(?:_\(\s*[^,]+,\s*|\(\s*)(\w+)\s*\)|STDMETHODCALLTYPE\s+(\w+))\s*\(',i[3]):
                    name=method[1] or method[2]
                    if name in ('QueryInterface','AddRef','Release'): continue
                    sdkrow(owner+'::'+name,words(name)+' on '+owner+'.',api)
            for group,body in re.findall(r'\bstruct\s+(\w*(?:FEATURE_DATA\w*|CAPS\d*))\s*\{([^{}]+)\}',text):
                for field in re.findall(r'\b(\w+)\s*(?:\[[^\]]*\])?\s*;',re.sub(r'//[^\n]*|/\*.*?\*/','',body,flags=re.S)):
                    sdkrow(group+'.'+field,words(field)+' · capability reported by '+group+'.')
            for name in sorted(set(re.findall(r'\b(?:D3D\d+_(?:FEATURE|FORMAT_SUPPORT|FORMAT_SUPPORT2|RESOURCE_BINDING_TIER|RAYTRACING_TIER|MESH_SHADER_TIER|VARIABLE_SHADING_RATE_TIER|TILED_RESOURCES_TIER)|D3D_FEATURE_LEVEL|DXGI_FORMAT|DML_OPERATOR|D3D(?:PTEXTURECAPS|PMISCCAPS|DEVCAPS|RASTERCAPS|PRASTERCAPS|PSHADECAPS|PTFILTERCAPS|TEXOPCAPS)|DXVA_Mode|DXVA2_Mode)[A-Za-z0-9_]+\b',text))):
                if 'FORCE_' not in name and 'FEATURE_DATA' not in name:sdkrow(name,words(name)+' · SDK capability, format or value.')
            if family=='WDDM':
                for name in sorted(set(re.findall(r'\bD3DKMT[A-Z][a-z]\w*\s*(?=\()',text))):sdkrow(name,words(name[6:])+' · graphics kernel interface.')
for path in sorted(inputs.glob('group__CUDA*.html')):
    text=path.read_text()
    url='https://docs.nvidia.com/cuda/archive/13.0.0/cuda-driver-api/'+path.name
    for match in re.finditer(r'class="member_name">\s*<a href="(#[^"]+)"[^>]*>(cu[A-Z]\w*)</a>(.*?)</dd>',text,re.S):
        name=match[2]
        brief=re.search(r'class="shortdesc"[^>]*>(.*?)</',match[3],re.S)
        desc=clean(brief[1]) if brief else words(name[2:])+' · CUDA driver operation.'
        add('CUDA',name,desc,'CUDA 13.0 family','Vendor runtime','CUDA 13.0',url+match[1])
for api,file,regex,url in [
 ('NVENC','nvenc.h',r'\b(?:NV_ENC_CAPS_\w+|NV_ENC_CODEC_\w+_GUID|NV_ENC_(?:H264|HEVC|AV1)_PROFILE_\w+_GUID|NvEnc[A-Z]\w+)\b','https://developer.nvidia.com/video-codec-sdk'),
 ('NVDEC','nvdec.h',r'\b(?:cudaVideoCodec_\w+|cudaVideoSurfaceFormat_\w+|cuvid[A-Z]\w+)\b','https://developer.nvidia.com/video-codec-sdk'),
 ('NVAPI','nvapi.h',r'\bNvAPI_[A-Za-z0-9_]+(?=\s*\()','https://docs.nvidia.com/gameworks/content/gameworkslibrary/coresdk/nvapi/')]:
    for name in sorted(set(re.findall(regex,(inputs/file).read_text(errors='replace')))):
        add(api,name,words(name)+' · '+api+' SDK declaration.','Profile query required','Vendor runtime',api+' SDK',url)
for api,file in [('WebGPU','webgpu.idl'),('WebGL','webgl.idl'),('WebGL 2','webgl2.idl')]:
    text=re.sub('//[^\n]*','',(inputs/file).read_text())
    url='https://gpuweb.github.io/gpuweb/' if api=='WebGPU' else 'https://registry.khronos.org/webgl/specs/latest/'+('2.0/' if api=='WebGL 2' else '1.0/')
    for interface,body in re.findall(r'interface\s+(?:mixin\s+)?(\w+)[^{;]*\{([^}]*)\}',text):
        for name in re.findall(r'\b(\w+)\s*\([^;{}]*?\)\s*;',body,re.S):
            add(api,interface+'.'+name,words(name)+' · '+interface,'Runtime dependent','Browser runtime','Specification',url)
    for group,body in re.findall(r'enum\s+(GPUFeatureName|GPUTextureFormat)\s*\{([^}]+)',text):
        for name in re.findall(r'"([^"]+)"',body):add(api,name,words(name)+' · '+group,'Runtime dependent','Browser runtime','Specification',url)
for api,features in {
'NVIDIA RTX':['Acceleration structures','Ray traversal','Ray generation shaders','Closest hit shaders','Any hit shaders','Miss shaders','Intersection shaders','Callable shaders','Inline ray queries'],
'vGPU SDK':['Remote graphics acceleration'],
'DirectCompute':['Thread group shared memory','Memory barriers','Atomic operations','Typed UAV','Raw UAV','Structured UAV','Indirect dispatch'],
'Shaders':['Shader Model 1','Shader Model 2','Shader Model 3','Shader Model 4','Shader Model 4.1','Shader Model 5','Shader Model 5.1','DXIL Shader Model 6','Geometry stage','Vertex stage','Pixel stage','Hull stage','Domain stage','Compute stage','Mesh stage','Amplification stage','Wave intrinsics'],
'WoW64':['Driver Store registration','x86 D3D9 device','x86 D3D10 device','Compiler module attribution'],
'DXGI':['Blit model presentation','Flip discard','Flip sequential','Tearing','Fullscreen transition','HDR metadata','Variable refresh','Multi-output scanout'],
'NVENC':['HEVC encode','AV1 encode','H.264 shared textures','Rate control','Drain and reset'],
'NVDEC':['H.264 decode','HEVC decode','AV1 decode','VP9 decode'],
'D3D11 Video':['Decoder output views','Video processor blit','Hardware color conversion'],
'OpenXR':['D3D11 graphics binding','D3D12 graphics binding','Vulkan graphics binding','OpenGL graphics binding']}.items():
    for name in features:add(api,name,name+' capability on the selected Windows adapter.',guide.get(api,'Profile query required'),'Provider dependent','Project scope','./evidence.html#scope')
# Optional query parameters and formats have their own rows even when the
# corresponding command takes the parameter as a generic enumeration.
for api,key,tag,prefix in [('OpenGL','gl','gl','GL_'),('OpenGL ES','gl','gles2','GL_'),('OpenCL','cl','opencl','CL_')]:
    root=ET.parse(inputs/(key+'.xml')).getroot()
    for version in root.findall('feature')+root.findall('extensions/extension'):
        if tag not in re.split('[|,]',version.get('api',version.get('supported',''))):continue
        for req in version.findall('require'):
            if req.get('api') and tag not in req.get('api').split(','):continue
            for item in req.findall('enum'):
                name=item.get('name','')
                if not name.startswith(prefix):continue
                if key=='cl' and not name.startswith(('CL_DEVICE_','CL_PLATFORM_','CL_MEM_','CL_QUEUE_','CL_IMAGE_','CL_KERNEL_','CL_COMMAND_')):continue
                if key=='gl' and not any(token in name for token in ('MAX_','COMPRESSED_','INTERNALFORMAT','TEXTURE_','_SAMPLES','_FLOAT','FRAMEBUFFER_','SHADER_','BUFFER_','DEPTH','STENCIL','RGBA','RGB','SAMPLER_')):continue
                add(api,name,words(name[len(prefix):]).lower()+' · '+version.get('name',''),'Profile query required','Installable runtime','Registry','https://github.com/KhronosGroup/'+registry_sources[key])
for fmt in ET.parse(inputs/'vk.xml').findall('formats/format'):
    name=fmt.get('name')
    add('Vulkan',name,'Image format with '+fmt.get('blockSize','?')+' bytes per block and '+fmt.get('texelsPerBlock','?')+' texels per block. Usage support is queried per format.','Profile query required','Vulkan ICD','VkFormat','https://docs.vulkan.org/refpages/latest/refpages/source/VkFormat.html')
types=(inputs/'group__CUDA__TYPES.html').read_text()
for match in re.finditer(r'class="enum-member-name-def">(CU_DEVICE_ATTRIBUTE_\w+).*?</dt>\s*<dd>(.*?)</dd>',types,re.S):
    add('CUDA',match[1],clean(match[2]),'Profile query required','Vendor runtime','CUDA 13.0','https://docs.nvidia.com/cuda/archive/13.0.0/cuda-driver-api/group__CUDA__TYPES.html')
for path in sorted(inputs.glob('group__CUDART*.html')):
    url='https://docs.nvidia.com/cuda/archive/13.0.0/cuda-runtime-api/'+path.name
    for match in re.finditer(r'class="member_name">\s*<a href="(#[^"]+)"[^>]*>(cuda[A-Z]\w*)</a>(.*?)</dd>',path.read_text(),re.S):
        add('CUDA Runtime',match[2],words(match[2][4:])+' · CUDA runtime operation.','CUDA 13.0 family','Vendor runtime','CUDA 13.0',url+match[1])
for name,desc in [('Rasterizer state','G04 driver .249 passed winding, cull, solid-fill and wireframe pixel checks.'),('Constant buffers','On G04 driver .250, six VS b3 and PS b1 bind, update and unbind cases produced the expected pixels.')]:
    checkpoint('Direct3D 11',name,desc,'Native pass')
for api, name,desc in [('Direct3D 10','Stream output binding','Four-slot state and reset covered by Wine. Active capture draws are rejected.'),('Direct3D 10','RGBA8 4× MSAA resolve','Private opt-in fixture covers storage, resolve and callback gating.')]:
    checkpoint(api,name,desc,'Offline pass')
for api in ('Direct3D 12','D3D12 Video','Vulkan','NVDEC','D3D11 Video','DirectCompute'):
    for row in catalog[api]['rows'].values():
        if row[2]!='Unassessed':continue
        name=row[0]
        device_only=(api=='D3D12 Video' or api=='Direct3D 12' and name.startswith(('ID3D12Device','ID3D12Command','ID3D12Graphics','ID3D12Resource','ID3D12Fence')) or api=='Vulkan' and name.startswith(('vkCmd','vkQueue','vkAllocate','vkBind','vkCreateDevice','vkCreateGraphics','vkCreateCompute')) or api=='NVDEC' and name.startswith('cuvid') or api=='D3D11 Video' and 'Decoder' in name or api=='DirectCompute')
        if device_only:
            row[2]='Blocked'
            if api=='Vulkan':continue
            row[1]+=' '+{'Direct3D 12':'Public D3D12 device creation is pending.','D3D12 Video':'Requires a working D3D12 device.','NVDEC':'Native decoder submission is pending.','D3D11 Video':'No decoder profiles are advertised.','DirectCompute':'Native compute dispatch is pending.'}[api]
# Historical G03 .344 hardware observations from the ANGLE window probe.
# Retain the registry row name so counting and searches refer to the same operation.
for api,name,detail in [
    ('EGL','eglCreateContext','G03 .344, 10de:26b1, DISPLAY2: the explicit ANGLE D3D11 hardware context reported EGL 1.5 and GLES 3.0.'),
    ('EGL','eglSwapBuffers','On G03 .344 the four changing window frames returned successful EGL swaps. The probe checked desktop visibility separately.'),
    ('OpenGL ES','glReadPixels','On G03 .344 the two readback frames matched all eight expected interior RGBA samples.')
]:
    row=catalog[api]['rows'][name]
    row[1:3]=[detail,'Native pass']
    row[5:]=['G03 window probe','./evidence.html#angle']
# GL rectangle dispatch is replayed through the production ICD; pixels remain unverified.
for name in ('glRectd','glRectdv','glRectfv','glRectiv','glRects','glRectsv'):
    row=catalog['OpenGL']['rows'][name]
    row[1:3]=['Production ICD dispatch and rectangle state passed under Wine; native rendered pixels remain unverified.','Offline pass']
    row[5:]=['Integrated Wine state replay','./evidence.html#accepted-patches']
for name in ('glRasterPos2d', 'glRasterPos2dv', 'glRasterPos2f', 'glRasterPos2fv', 'glRasterPos2i', 'glRasterPos2iv', 'glRasterPos2s', 'glRasterPos2sv', 'glRasterPos3d', 'glRasterPos3dv', 'glRasterPos3f', 'glRasterPos3fv', 'glRasterPos3i', 'glRasterPos3iv', 'glRasterPos3s', 'glRasterPos3sv', 'glRasterPos4d', 'glRasterPos4dv', 'glRasterPos4f', 'glRasterPos4fv', 'glRasterPos4i', 'glRasterPos4iv', 'glRasterPos4s', 'glRasterPos4sv'):
    row=catalog['OpenGL']['rows'][name]
    row[1:3]=['Production ICD raster position dispatch built on integrated source; approved direct Wine state replay covered slots 62–85 and display-list vector copy. Native rendered pixels remain unverified.','Offline pass']
    row[5:]=['Approved Wine state replay and integrated ICD build','./evidence.html#accepted-patches']
for name in ('glLighti','glLightiv'):
    row=catalog['OpenGL']['rows'][name]
    row[1:3]=['Integrated production ICD and private Wine state replay passed glLighti/glLightiv implemented parameter dispatch and error controls; local viewer and native pixels remain unverified.','Offline pass']
    row[5:]=['Integrated ICD Wine state replay','./evidence.html#accepted-patches']
for name in ('glLightModelf','glLightModelfv','glLightModeli','glLightModeliv'):
    row=catalog['OpenGL']['rows'][name]
    row[1:3]=['Integrated ICD and private Wine lighting state replay passed GL_LIGHT_MODEL_LOCAL_VIEWER controls and guards; numeric pixel output remains unqualified.','Offline pass']
    row[5:]=['Integrated Wine lighting state replay','./evidence.html#accepted-patches']
# Signed normal slots passed exact rounded-float state checks in the integrated ICD.
for name in ('glNormal3b','glNormal3bv','glNormal3i','glNormal3iv','glNormal3s','glNormal3sv'):
    row=catalog['OpenGL']['rows'][name]
    row[1:3]=['Integrated ICD DrvSetContext replay passed signed normalized state and display-list capture; native rendered pixels remain unverified.','Offline pass']
    row[5:]=['Integrated Wine state replay','./evidence.html#accepted-patches']
# Full-target DDI replay does not qualify the public ColorFill call or partial rectangles.
row=catalog['Direct3D 9']['rows']['IDirect3DDevice9::ColorFill']
row[1]='Partial X8R8G8B8 DDI and KMD rectangle fill passed offline at 343a9cd; public API native pixels remain unverified.'
row[5:]=['Integrated production DDI replay','./evidence.html#accepted-patches']
checkpoint('Direct3D 9','D3D9 DDI pfnColorFill (full X8R8G8B8 target)','Production DDI full-target fill and clear submission passed under Wine with mocked runtime callbacks; partial rectangles and native pixels remain unverified.','Offline pass')
row=catalog['Direct3D 9']['rows']['D3D9 DDI pfnColorFill (full X8R8G8B8 target)']
row[5:]=['Integrated production DLL replay','./evidence.html#accepted-patches']
checkpoint('Direct3D 9','D3D9 DDI pfnColorFill (partial X8R8G8B8 rectangle)','Integrated KMD, UMD, C6 callback, packet, and exported D3D9 DDI offline replay passed partial rectangle fill and readback coexistence; native pixels remain unverified.','Offline pass')
row=catalog['Direct3D 9']['rows']['D3D9 DDI pfnColorFill (partial X8R8G8B8 rectangle)']
row[5:]=['Integrated offline replay','./evidence.html#accepted-patches']
checkpoint('Direct3D 11','D3D11 callback table construction prerequisite','Enabled shipping UMD fixture passed D3D11 callback table slot, guard, relocation and device-create controls offline; public FL11 admission remains unavailable.','Offline pass')
row=catalog['Direct3D 11']['rows']['D3D11 callback table construction prerequisite']
row[5:]=['Integrated UMD fixture','./evidence.html#accepted-patches']
checkpoint('Direct3D 10','Typed copy compatibility replay','Published DDI fixture passed 24 typed full and boxed copies and rejected 24 cross-family copies; no new production format admission.','Offline pass')
row=catalog['Direct3D 10']['rows']['Typed copy compatibility replay']
row[5:]=['Integrated production UMD fixture','./evidence.html#accepted-patches']
checkpoint('Direct3D 10','D24 4x MSAA quality query','Production UMD and fixture passed D24 4x quality and guarded SRGB color query under Wine; rendered MSAA pixels remain unverified.','Offline pass')
row=catalog['Direct3D 10']['rows']['D24 4x MSAA quality query']
row[5:]=['Integrated WDK replay','./evidence.html#accepted-patches']
# Core Color3 and Color4 scalar/vector state passed direct production ICD replay.
for family in ('3','4'):
    for suffix in ('b','bv','d','dv','f','fv','i','iv','s','sv','ub','ubv','ui','uiv','us','usv'):
        row=catalog['OpenGL']['rows']['glColor'+family+suffix]
        row[1:3]=['Production ICD direct state replay passed scalar/vector conversion and display-list copy; native rendered pixels remain unverified.','Offline pass']
        row[5:]=['Integrated production ICD replay','./evidence.html#accepted-patches']
# Public API rows cite prerequisite DDI evidence without claiming public-call qualification.
for name in ('ID3D10Device::CopyResource','ID3D10Device::CopySubresourceRegion'):
    row=catalog['Direct3D 10']['rows'][name]
    row[1]='Typed copy callback fixture passed 24 accepted and 24 rejected cases at 1079879; public API call and native pixels remain unverified.'
    row[5:]=['Integrated production UMD fixture','./evidence.html#accepted-patches']
row=catalog['Direct3D 10']['rows']['ID3D10Device::CheckMultisampleQualityLevels']
row[1]='Actual D24 4x quality query gate passed production UMD replay at efa49d3; public API call and rendered MSAA pixels remain unverified.'
row[5:]=['Integrated WDK replay','./evidence.html#accepted-patches']
for name in ('ID3D11DeviceContext::CopyResource','ID3D11DeviceContext::CopySubresourceRegion','ID3D11Device::CheckMultisampleQualityLevels'):
    row=catalog['Direct3D 11']['rows'][name]
    row[1]='Shared lower-level callback evidence is a prerequisite only; shipping D3D11 DDI interface and public API call remain unverified.'
    row[5:]=['Project scope','./evidence.html#accepted-patches']
row=catalog['Direct3D 9']['rows']['IDirect3DDevice9::GetRenderTargetData']
row[1]='Synchronized X8R8G8B8 GPU-to-system-memory DDI replay passed at f9e1936; public call and native pixels remain unverified.'
row[5:]=['Integrated production DDI replay','./evidence.html#accepted-patches']
checkpoint('Direct3D 9','X8R8G8B8 render target DDI readback','Production DDI replay passed full and offset rectangles, pitch, lock and unlock errors; native pixels remain unverified.','Offline pass')
row=catalog['Direct3D 9']['rows']['X8R8G8B8 render target DDI readback']
row[5:]=['Integrated production DDI replay','./evidence.html#accepted-patches']
checkpoint('Direct3D 9','ColorFill A8 host pixel oracle','Native host A8 oracle passed full 32-bit alpha comparisons and corruption controls; no driver A8 or guest pixel qualification.','Offline pass')
row=catalog['Direct3D 9']['rows']['ColorFill A8 host pixel oracle']
row[5:]=['Native host oracle only','./evidence.html#accepted-patches']
checkpoint('Direct3D 9','D3D9 DDI pfnBlt scaled system-memory surfaces','Production DDI passed nearest-neighbor scaled and overlapping system-memory blits under Wine with mocked runtime callbacks; public API calls and native pixels remain unverified.','Offline pass')
row=catalog['Direct3D 9']['rows']['D3D9 DDI pfnBlt scaled system-memory surfaces']
row[5:]=['Integrated production DDI replay','./evidence.html#accepted-patches']
checkpoint('Direct3D 9','ColorFill public pixel probe tooling','Host pixel oracle passed and amd64 public probe compiled; no matched Windows guest result or native pixels.','Offline pass')
row=catalog['Direct3D 9']['rows']['ColorFill public pixel probe tooling']
row[5:]=['Approved host oracle and cross-build','./evidence.html#accepted-patches']
# WGL window-owned interval state passed a direct ICD replay; timing remains unmeasured.
for name in ('WGL_EXT_swap_control','wglSwapIntervalEXT','wglGetSwapIntervalEXT'):
    row=catalog['WGL']['rows'][name]
    row[1:3]=['Production ICD window-owned swap interval state passed direct Wine replay; native presentation timing remains unmeasured.','Offline pass']
    row[5:]=['Integrated production ICD replay','./evidence.html#accepted-patches']
add('EGL','Window-owned desktop pixels','After four swaps on G03 .344, all four sampled desktop colors matched on every frame. The two WARP controls each retained the previous colors on frame two.','Runtime dependent','Windows qualification','G03 window probe','./evidence.html#angle','Native pass')
add('WebGL 2','Brave .344 hardware context trial','Sandboxed Brave selected NVIDIA ANGLE D3D11 and failed context creation. The separate WARP run passed twelve framebuffer readback samples.','Runtime dependent','Browser runtime','G03 browser probe','./evidence.html#angle','Blocked')
# Vulkan properties2: direct null-handle ICD dispatch and public loader discovery only.
row=catalog['Vulkan']['rows']['VK_KHR_get_physical_device_properties2']
row[1]='Extension enumeration and instance opt-in passed direct ICD and public loader replay; the ICD advertises zero physical devices.'
row[5:]=['Public loader instance discovery','./evidence.html#accepted-patches']
for name in ('vkGetPhysicalDeviceFeatures2KHR','vkGetPhysicalDeviceProperties2KHR','vkGetPhysicalDeviceFormatProperties2KHR','vkGetPhysicalDeviceImageFormatProperties2KHR','vkGetPhysicalDeviceQueueFamilyProperties2KHR','vkGetPhysicalDeviceMemoryProperties2KHR','vkGetPhysicalDeviceSparseImageFormatProperties2KHR'):
    row=catalog['Vulkan']['rows'][name]
    row[1]='Direct ICD replay exercised this gated command with VK_NULL_HANDLE through the zero-device helper; no physical-device result or guest behavior is qualified.'
    row[5:]=['Direct ICD zero-device replay','./evidence.html#accepted-patches']
row=catalog['Direct3D 10']['rows']['ID3D10Device::CheckFormatSupport']
row[1]='Production DDI replay corrected D24S8 and gated sRGB format-support flags at efa49d3; public API call and rendered MSAA pixels remain unverified.'
row[5:]=['Integrated WDK replay','./evidence.html#accepted-patches']
# D3D11 indirect argument records are decoded through a synchronized CPU lock.
for name in ('ID3D11DeviceContext::DrawIndexedInstancedIndirect','ID3D11DeviceContext::DrawInstancedIndirect'):
    row=catalog['Direct3D 11']['rows'][name]
    row[1]='Production UMD fixture passed CPU indirect argument decode and packet-equivalent instanced draw callbacks using a synchronized runtime lock on an unbound default buffer; public D3D11 remains gated and native pixels are unverified.'
    row[5:]=['Integrated UMD offline replay','./evidence.html#accepted-patches']
# Alpha-bearing D3D9 render target fill and readback passed offline fixtures.
checkpoint('Direct3D 9','D3D9 DDI A8R8G8B8 render target fill and readback','Production DDI fixture passed alpha-bearing full clear, partial ColorFill, matched readback and row padding; KMD C6 color-word fixture passed in independent review. Native GPU or guest pixels remain unqualified.','Offline pass')
row=catalog['Direct3D 9']['rows']['D3D9 DDI A8R8G8B8 render target fill and readback']
row[5:]=['Integrated DDI and C6 offline replay','./evidence.html#accepted-patches']
for name in ('IDirect3DDevice9::Clear','IDirect3DDevice9::ColorFill','IDirect3DDevice9::GetRenderTargetData'):
    row=catalog['Direct3D 9']['rows'][name]
    row[1]='Production DDI fixture passed A8R8G8B8 full clear, partial ColorFill and matched readback with alpha preserved; public method and native GPU pixels remain unverified.'
    row[5:]=['Integrated DDI offline replay','./evidence.html#accepted-patches']
# Current raster color is read from raster-position state by direct ICD getters.
checkpoint('OpenGL','GL_CURRENT_RASTER_COLOR direct ICD state query','Direct DrvSetContext ICD replay returned current raster_position.color through float, double, boolean and integer getters for local-viewer state. No public WGL route or native pixels are qualified.','Offline pass')
row=catalog['OpenGL']['rows']['GL_CURRENT_RASTER_COLOR direct ICD state query']
row[5:]=['Direct ICD state replay','./evidence.html#accepted-patches']
for name in ('glGetFloatv','glGetDoublev','glGetBooleanv','glGetIntegerv'):
    row=catalog['OpenGL']['rows'][name]
    row[1]='Direct ICD replay returned GL_CURRENT_RASTER_COLOR from stored raster position color in float, double, boolean and normalized integer forms; public WGL routing and native pixels remain unverified.'
    row[5:]=['Direct ICD state replay','./evidence.html#accepted-patches']
row=catalog['OpenGL']['rows']['glGetIntegerv']
row[2]='Offline pass'
row[5:]=['Direct ICD bounded color-state replay','./evidence.html#accepted-patches']
row=catalog['OpenGL']['rows']['glGetTexParameterfv']
row[2]='Offline pass'
row[5:]=['Direct ICD bounded 2D scalar replay','./evidence.html#accepted-patches']
# CallLists and list-base state passed focused source-included ICD replay.
for name,description in (
    ('glCallLists','Direct source-included ICD fixture passed signed and unsigned byte/short/int indices, float truncation, packed encodings, copied list input, dynamic base replay, nesting, invalid arguments and Begin/End guards. This is offline ICD behavior; public WGL routing and native pixels remain unqualified.'),
    ('glListBase','Direct source-included ICD fixture passed base query/set, dynamic base use during list replay, nested list-base state and Begin/End rejection. GL_LIST_BIT save/restore is implemented. Public WGL routing and native pixels remain unqualified.')):
    row=catalog['OpenGL']['rows'][name]
    row[1:3]=[description,'Offline pass']
    row[5:]=['Direct ICD display-list replay','./evidence.html#accepted-patches']
# Texture-environment setters and queries passed current-source direct ICD replay.
for name in ('glTexEnvf','glTexEnvfv','glTexEnvi','glTexEnviv','glGetTexEnvfv','glGetTexEnviv'):
    row=catalog['OpenGL']['rows'][name]
    row[2]='Offline pass'
    row[5:]=['Integrated direct ICD Wine replay','./evidence.html#accepted-patches']
# Integer material setters and three-component color-index queries passed direct ICD replay.
for name in ('glMateriali','glMaterialiv','glGetMaterialfv','glGetMaterialiv'):
    row=catalog['OpenGL']['rows'][name]
    row[2]='Offline pass'
    row[5:]=['Integrated direct ICD Wine replay','./evidence.html#accepted-patches']
# Texture-level and proxy results were checked through direct ICD state replay.
checkpoint('OpenGL','Texture level and proxy query direct ICD replay','Direct ICD fixture passed defined and undefined texture levels, proxy success and failure, integer and float dimensions and component-size queries, and invalid input errors. Native texture pixels are unverified.','Offline pass')
row=catalog['OpenGL']['rows']['Texture level and proxy query direct ICD replay']
row[5:]=['Direct ICD state replay','./evidence.html#accepted-patches']
for name in ('glTexImage2D','glGetTexLevelParameteriv','glGetTexLevelParameterfv'):
    row=catalog['OpenGL']['rows'][name]
    row[1]='Direct ICD replay passed texture level and proxy dimension, format and component-size queries with error controls; public WGL routing and native texture pixels remain unverified.'
    row[5:]=['Direct ICD state replay','./evidence.html#accepted-patches']
# All 32 TexCoord dispatch slots were checked with distinct state values.
checkpoint('OpenGL','32 TexCoord slots direct ICD state replay','Direct ICD replay passed all 32 scalar and vector TexCoord slots 94–125 with distinct values; an omitted-dispatch control failed as expected. State only; no public WGL route or native projective pixels are qualified.','Offline pass')
row=catalog['OpenGL']['rows']['32 TexCoord slots direct ICD state replay']
row[5:]=['Direct ICD state replay','./evidence.html#accepted-patches']
for dimension in range(1,5):
    for suffix in ('d','dv','f','fv','i','iv','s','sv'):
        row=catalog['OpenGL']['rows'][f'glTexCoord{dimension}{suffix}']
        row[1]='Direct ICD replay passed this TexCoord scalar or vector state setter with distinct slot values and an omitted-dispatch control; public WGL routing and native pixels remain unverified.'
        row[5:]=['Direct ICD state replay','./evidence.html#accepted-patches']
# Source-included ICD fixture checked stored vertex values before backend use.
checkpoint('OpenGL','24 vertex slots stored-coordinate replay','Source-included production ICD fixture passed 24 literal vertex ordinals 126–149 and checked stored coordinates, defaults and 12 vector display-list replays. Public loaded-ICD dispatch pixels remain unverified.','Offline pass')
row=catalog['OpenGL']['rows']['24 vertex slots stored-coordinate replay']
row[5:]=['Source-included ICD state replay','./evidence.html#accepted-patches']
for dimension in range(2,5):
    for suffix in ('d','dv','f','fv','i','iv','s','sv'):
        row=catalog['OpenGL']['rows'][f'glVertex{dimension}{suffix}']
        row[1]='Source-included production ICD fixture passed stored coordinates and defaults for this literal vertex slot; vector forms also passed display-list source-copy replay. Loaded ICD public pixels remain unverified.'
        row[5:]=['Source-included ICD state replay','./evidence.html#accepted-patches']
# Linux OpenCL loader discovery advertises a platform and zero devices.
checkpoint('OpenCL','Platform discovery and zero-device contract','Public Linux loader replay discovered one OSVGPU platform, read its metadata and returned CL_DEVICE_NOT_FOUND with zero devices; direct vendor lookup returned the expected ICD extension address. No compute context, queue or kernel is qualified.','Offline pass')
row=catalog['OpenCL']['rows']['Platform discovery and zero-device contract']
row[5:]=['Public Linux loader discovery','./evidence.html#accepted-patches']
for name,description,status,label in (
    ('clGetPlatformIDs','Public Linux loader discovered one OSVGPU platform; an empty vendor directory returned CL_PLATFORM_NOT_FOUND_KHR and zero count. No compute device is advertised.','Offline pass','Public Linux loader discovery'),
    ('clGetPlatformInfo','Public Linux loader read OSVGPU platform name, ICD suffix and cl_khr_icd extension metadata. Compute execution remains unqualified.','Offline pass','Public Linux loader discovery'),
    ('clGetDeviceIDs','Public Linux loader returned CL_DEVICE_NOT_FOUND with count zero for the OSVGPU platform; no compute device is advertised.','Offline pass','Public Linux loader discovery'),
    ('clGetExtensionFunctionAddress','Direct vendor ICD call returned the expected clIcdGetPlatformIDsKHR address; the returned pointer was compared, not invoked.','Offline pass','Direct vendor ICD lookup'),
    ('clIcdGetPlatformIDsKHR','The ICD export was present and matched the address returned by direct vendor extension lookup; invocation through that pointer was not exercised.','Unassessed','Export and address check')):
    row=catalog['OpenCL']['rows'][name]
    row[1:3]=[description,status]
    row[5:]=[label,'./evidence.html#accepted-patches']
# Direct no-device OpenCL unload and loader dispatch passed on Linux and Windows.
row=catalog['OpenCL']['rows']['clUnloadPlatformCompiler']
row[2]='Offline pass'
row[5:]=['Direct vendor and Linux loader replay','./evidence.html#accepted-patches']
# Private WDDM transfer queue admission is a Vulkan prerequisite, not a public device.
checkpoint('Vulkan','Guarded WDDM transfer queue opener','Private WDDM fixture passed exact adapter identity and buffer-copy gates, command/allocation capacity, ordered CPU readback, teardown and retry. Public Vulkan physical-device enumeration remains zero.','Offline pass')
row=catalog['Vulkan']['rows']['Guarded WDDM transfer queue opener']
row[5:]=['Private WDDM queue replay','./evidence.html#accepted-patches']
row=catalog['Vulkan']['rows']['vkEnumeratePhysicalDevices']
row[1]='A guarded private transfer queue opener passed offline; the production ICD still enumerates zero physical devices, so no public physical-device result is qualified.'
row[5:]=['Private queue prerequisite only','./evidence.html#accepted-patches']
row=catalog['Vulkan']['rows']['vkCreateDevice']
row[1]='A guarded private transfer queue opener passed offline, but public vkCreateDevice remains unsupported without qualified device ownership, memory, command and synchronization contracts.'
row[5:]=['Private queue prerequisite only','./evidence.html#accepted-patches']
row=catalog['Vulkan']['rows']['Public logical device']
row[3]='Vulkan 1.0 transfer profile'
row[5:]=['Native Windows loader device lifecycle', './evidence.html#vulkan-core-basics-8f51f319']
for name, description in {'vkCmdDrawIndirect': 'Offline pass on f8828b4e in the graphics-capable mocked WDDM fixture. Non-indexed draws from a nonzero argument offset and from strided records matched packet and image expectations. The fixture also exercised empty records and late argument reads. Native GPU execution remains unverified.', 'vkCmdDrawIndexedIndirect': 'Offline pass on f8828b4e in the graphics-capable mocked WDDM fixture. Indexed draws with 16-bit and 32-bit indices, strided argument records, and positive and negative vertex offsets matched packet and image expectations. Native GPU execution remains unverified.'}.items():
    row = catalog['Vulkan']['rows'][name]
    row[1:3] = [description, 'Offline pass']
    row[5:] = ['Mocked WDDM indirect-draw replay', './evidence.html#vulkan-amd-indirect-count-f8828b4e']
# Accepted row evidence is kept separately from registry and SDK extraction.
# Match exact API and case-preserving row names; leave status and metadata intact.
overlay = json.loads((Path(__file__).with_name('accepted-row-evidence.json')).read_text())
seen = set()
for item in overlay['rows']:
    key = (item['api'], item['name'])
    if key in seen:
        raise ValueError(f'Duplicate accepted evidence row: {key}')
    seen.add(key)
    try:
        row = catalog[item['api']]['rows'][item['name']]
    except KeyError as exc:
        raise ValueError(f'Missing accepted evidence row: {key}') from exc
    row[1] = item['description']
for name in ('vkCreateDebugReportCallbackEXT', 'vkDestroyDebugReportCallbackEXT', 'vkDebugReportMessageEXT'):
    row = catalog['Vulkan']['rows'][name]
    row[5:] = ['Offline debug-report callback fixture', './evidence.html#vulkan-debug-report-26e9e4e']
for name in ('vkAllocateDescriptorSets', 'vkFreeDescriptorSets', 'vkResetDescriptorPool', 'vkDestroyDescriptorPool'):
    row = catalog['Vulkan']['rows'][name]
    row[5:] = ['Offline descriptor payload backing fixture', './evidence.html#vulkan-descriptor-storage-72eb0c8']
for name in ('vkAllocateMemory', 'vkFreeMemory', 'vkMapMemory', 'vkUnmapMemory', 'vkFlushMappedMemoryRanges', 'vkInvalidateMappedMemoryRanges', 'vkBindBufferMemory', 'vkBindImageMemory', 'vkDestroyBuffer', 'vkDestroyImage', 'vkDestroyDevice'):
    row = catalog['Vulkan']['rows'][name]
    row[5:] = ['Offline memory backing synchronization fixture', './evidence.html#vulkan-memory-sync-f4d54cc']
row = catalog['Vulkan']['rows']['vkBindImageMemory']
row[5:] = ['Offline image binding negative fixture', './evidence.html#vulkan-image-bind-negative-a354a8c']
row = catalog['Vulkan']['rows']['vkQueueSubmit']
row[5:] = ['Offline fence preflight rejection fixture', './evidence.html#vulkan-fence-preflight-055671e']
row = catalog['Vulkan']['rows']['Vulkan linear R8 image transfer offline profile']
row[5:] = ['Sampled-image fixture prerequisite', './evidence.html#vulkan-sampled-image-fixture-1da46c0']
for name in ('Vulkan controlled fence and binary semaphore synchronization profile', 'vkQueueSubmit'):
    row = catalog['Vulkan']['rows'][name]
    row[5:] = ['Binary semaphore owner/lifecycle fixture', './evidence.html#vulkan-semaphore-owner-330ef09']
row = catalog['Vulkan']['rows']['vkUpdateDescriptorSets']
row[5:] = ['Offline descriptor update/payload fixture', './evidence.html#vulkan-descriptor-updates-99a1d72']
row = catalog['Vulkan']['rows']['vkCmdDispatch']
row[5:] = ['Offline C6 mapping retry prerequisite', './evidence.html#vulkan-compute-retry-1f34d85']
for name in ('vkCmdDrawIndirectCountKHR', 'vkCmdDrawIndexedIndirectCountKHR'):
    row = catalog['Vulkan']['rows'][name]
    row[1:3] = ['Offline implementation pass on f8828b4e. The mocked WDDM graphics fixture exercised the KHR count recorders and compared submitted draw packets and images. Native GPU execution remains unverified. Earlier native evidence records dispatch absence on the transfer-only release. ' + row[1], 'Offline pass']
    row[5:] = ['Mocked WDDM indirect-count replay', './evidence.html#vulkan-amd-indirect-count-f8828b4e']
for data in catalog.values():data['rows']=list(data['rows'].values())
destination.write_text(json.dumps(dict(sorted(catalog.items())),ensure_ascii=False,separators=(',',':')))
print({api:len(data['rows']) for api,data in catalog.items()})
