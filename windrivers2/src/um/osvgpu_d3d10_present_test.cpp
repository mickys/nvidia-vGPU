#include <windows.h>
#include <d3d10.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <stdio.h>
#include <stdlib.h>
#include <dbghelp.h>

static LONG WINAPI capture_fault(EXCEPTION_POINTERS *exception)
{
    HMODULE module = nullptr;
    WCHAR name[MAX_PATH] = {};
    ULONG_PTR address = reinterpret_cast<ULONG_PTR>(exception->ExceptionRecord->ExceptionAddress);
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(address), &module))
        GetModuleFileNameW(module, name, MAX_PATH);
    fprintf(stderr, "UnhandledException=0x%08lx Address=0x%llx Module=%ls RVA=0x%llx\n",
        static_cast<unsigned long>(exception->ExceptionRecord->ExceptionCode),
        static_cast<unsigned long long>(address), name,
        static_cast<unsigned long long>(address - reinterpret_cast<ULONG_PTR>(module)));
#ifdef _WIN64
    unsigned long long stack[16] = {}; SIZE_T bytes = 0;
    ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void *>(exception->ContextRecord->Rsp),
        stack, sizeof(stack), &bytes);
    fprintf(stderr, "RIP=0x%llx RSP=0x%llx RCX=0x%llx RDX=0x%llx R8=0x%llx R9=0x%llx\n",
        exception->ContextRecord->Rip, exception->ContextRecord->Rsp,
        exception->ContextRecord->Rcx, exception->ContextRecord->Rdx,
        exception->ContextRecord->R8, exception->ContextRecord->R9);
    for (SIZE_T i = 0; i < bytes / sizeof(stack[0]); ++i)
        fprintf(stderr, "Stack[%llu]=0x%llx\n", static_cast<unsigned long long>(i), stack[i]);
#endif
    HANDLE file = CreateFileW(L"C:\\ProgramData\\osvgpu\\probe-dumps\\present-last.dmp",
        GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
        MINIDUMP_EXCEPTION_INFORMATION info = {GetCurrentThreadId(), exception, FALSE};
        BOOL saved = MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), file,
            static_cast<MINIDUMP_TYPE>(MiniDumpWithThreadInfo | MiniDumpWithIndirectlyReferencedMemory),
            &info, nullptr, nullptr);
        fprintf(stderr, "ExceptionDumpSaved=%u Error=%lu\n", saved, saved ? 0ul : GetLastError());
        CloseHandle(file);
    }
    return EXCEPTION_EXECUTE_HANDLER;
}

static bool check(const char *operation, HRESULT status)
{
    printf("%s=0x%08lx\n", operation, static_cast<unsigned long>(status));
    return SUCCEEDED(status);
}

/* Depth-tested rendering uses tiled color. CopyResource resolves the
 * layout into the linear swap-chain buffer before the runtime presents it. */
struct depth_present {
    ID3D10Texture2D *color = nullptr, *depth = nullptr;
    ID3D10RenderTargetView *rtv = nullptr;
    ID3D10DepthStencilView *dsv = nullptr;
    ID3D10VertexShader *vs = nullptr;
    ID3D10PixelShader *ps = nullptr;
    ID3D10InputLayout *layout = nullptr;
    ID3D10Buffer *vertices = nullptr, *indices = nullptr;
    ID3D10DepthStencilState *states[2] = {};
    ID3D10RasterizerState *raster = nullptr;
    ID3D10Texture2D *sample_texture = nullptr;
    ID3D10ShaderResourceView *sample_view = nullptr;
    ID3D10SamplerState *sampler = nullptr;

    ~depth_present() {
        for (auto *state : states) if (state) state->Release();
        if (sampler) sampler->Release();
        if (sample_view) sample_view->Release();
        if (sample_texture) sample_texture->Release();
        if (raster) raster->Release();
        if (indices) indices->Release();
        if (vertices) vertices->Release();
        if (layout) layout->Release();
        if (ps) ps->Release();
        if (vs) vs->Release();
        if (dsv) dsv->Release();
        if (rtv) rtv->Release();
        if (depth) depth->Release();
        if (color) color->Release();
    }

    bool initialize(ID3D10Device *device, ID3D10Texture2D *buffer, bool direct, bool scissored, bool indexed, bool textured) {
        D3D10_TEXTURE2D_DESC desc = {};
        buffer->GetDesc(&desc);
        desc.BindFlags = D3D10_BIND_RENDER_TARGET;
        desc.MiscFlags = 0;
        if (!direct && !check("DepthPresentColor", device->CreateTexture2D(&desc, nullptr, &color)))
            return false;
        if (!check("DepthPresentRTV", device->CreateRenderTargetView(direct ? buffer : color, nullptr, &rtv)))
            return false;
        desc.BindFlags = D3D10_BIND_DEPTH_STENCIL;
        desc.Format = DXGI_FORMAT_D32_FLOAT;
        if (!check("DepthPresentDepth", device->CreateTexture2D(&desc, nullptr, &depth)) ||
            !check("DepthPresentDSV", device->CreateDepthStencilView(depth, nullptr, &dsv)))
            return false;
        HMODULE compiler = LoadLibraryExW(L"d3dcompiler_47.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!compiler) return false;
        decltype(&D3DCompile) compile = nullptr;
        FARPROC entry = GetProcAddress(compiler, "D3DCompile");
        memcpy(&compile, &entry, sizeof(compile));
        const char plain_shader[] =
            "float4 vs(float4 p:POSITION):SV_Position{return p;}"
            "float4 ps(float4 p:SV_Position):SV_Target{return p.z<0.5?float4(1,0,0,1):float4(0,1,0,1);}";
        const char sampled_shader[] =
            "Texture2D tx:register(t0); SamplerState sm:register(s0);"
            "float4 vs(float4 p:POSITION):SV_Position{return p;}"
            "float4 ps(float4 p:SV_Position):SV_Target{return tx.SampleLevel(sm,float2(p.z,0.5),0);}";
        const char *shader = textured ? sampled_shader : plain_shader;
        const size_t shader_size = strlen(shader);
        const D3D10_INPUT_ELEMENT_DESC element = {
            "POSITION",0,DXGI_FORMAT_R32G32B32A32_FLOAT,0,0,D3D10_INPUT_PER_VERTEX_DATA,0};
        ID3DBlob *v = nullptr, *p = nullptr;
        const bool compiled = compile &&
            check("DepthPresentCompileVS", compile(shader,shader_size,nullptr,nullptr,nullptr,
                "vs","vs_4_0",0,0,&v,nullptr)) &&
            check("DepthPresentCompilePS", compile(shader,shader_size,nullptr,nullptr,nullptr,
                "ps","ps_4_0",0,0,&p,nullptr)) &&
            check("DepthPresentVS", device->CreateVertexShader(v->GetBufferPointer(),v->GetBufferSize(),&vs)) &&
            check("DepthPresentPS", device->CreatePixelShader(p->GetBufferPointer(),p->GetBufferSize(),&ps)) &&
            check("DepthPresentLayout", device->CreateInputLayout(&element,1,v->GetBufferPointer(),
                v->GetBufferSize(),&layout));
        if (v) v->Release();
        if (p) p->Release();
        FreeLibrary(compiler);
        if (!compiled) return false;
        const FLOAT positions[][4] = {
            {-1,-1,.25f,1},{-1,3,.25f,1},{3,-1,.25f,1},
            {-1,-1,.75f,1},{-1,3,.75f,1},{3,-1,.75f,1},
        };
        D3D10_BUFFER_DESC vertex_desc = {};
        vertex_desc.ByteWidth = sizeof(positions);
        vertex_desc.Usage = D3D10_USAGE_IMMUTABLE;
        vertex_desc.BindFlags = D3D10_BIND_VERTEX_BUFFER;
        const D3D10_SUBRESOURCE_DATA initial = {positions,0,0};
        if (!check("DepthPresentVertices", device->CreateBuffer(&vertex_desc,&initial,&vertices)))
            return false;
        for (UINT i = 0; i < 2; ++i) {
            D3D10_DEPTH_STENCIL_DESC state = {};
            state.DepthEnable = TRUE;
            state.DepthWriteMask = D3D10_DEPTH_WRITE_MASK_ALL;
            state.DepthFunc = i ? D3D10_COMPARISON_GREATER : D3D10_COMPARISON_LESS;
            if (!check("DepthPresentState", device->CreateDepthStencilState(&state,&states[i])))
                return false;
        }
        if (indexed) {
            const WORD order[] = {1,2,0,4,5,3};
            D3D10_BUFFER_DESC index_desc = {};
            index_desc.ByteWidth = sizeof(order);
            index_desc.Usage = D3D10_USAGE_IMMUTABLE;
            index_desc.BindFlags = D3D10_BIND_INDEX_BUFFER;
            const D3D10_SUBRESOURCE_DATA index_data = {order,0,0};
            if (!check("DepthPresentIndices",device->CreateBuffer(&index_desc,&index_data,&indices)))
                return false;
            device->IASetIndexBuffer(indices,DXGI_FORMAT_R16_UINT,0);
        }
        if (textured) {
            const UINT texels[] = {0xff0000ffu,0xff00ff00u};
            D3D10_TEXTURE2D_DESC texture_desc = {};
            texture_desc.Width = 2;
            texture_desc.Height = texture_desc.MipLevels = texture_desc.ArraySize = 1;
            texture_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            texture_desc.SampleDesc.Count = 1;
            texture_desc.Usage = D3D10_USAGE_IMMUTABLE;
            texture_desc.BindFlags = D3D10_BIND_SHADER_RESOURCE;
            const D3D10_SUBRESOURCE_DATA texel_data = {texels,sizeof(texels),0};
            D3D10_SAMPLER_DESC sampler_desc = {};
            sampler_desc.Filter = D3D10_FILTER_MIN_MAG_MIP_POINT;
            sampler_desc.AddressU = sampler_desc.AddressV = sampler_desc.AddressW = D3D10_TEXTURE_ADDRESS_CLAMP;
            sampler_desc.MaxAnisotropy = 1;
            sampler_desc.ComparisonFunc = D3D10_COMPARISON_NEVER;
            if (!check("DepthPresentTexture",device->CreateTexture2D(&texture_desc,&texel_data,&sample_texture)) ||
                !check("DepthPresentTextureView",device->CreateShaderResourceView(sample_texture,nullptr,&sample_view)) ||
                !check("DepthPresentSampler",device->CreateSamplerState(&sampler_desc,&sampler)))
                return false;
            device->PSSetShaderResources(0,1,&sample_view);
            device->PSSetSamplers(0,1,&sampler);
        }
        const D3D10_VIEWPORT viewport = {0,0,desc.Width,desc.Height,0.f,1.f};
        device->RSSetViewports(1,&viewport);
        if (scissored) {
            D3D10_RASTERIZER_DESC raster_desc = {};
            raster_desc.FillMode = D3D10_FILL_SOLID;
            raster_desc.CullMode = D3D10_CULL_BACK;
            raster_desc.DepthClipEnable = TRUE;
            raster_desc.ScissorEnable = TRUE;
            if (!check("DepthPresentScissorState", device->CreateRasterizerState(&raster_desc, &raster)))
                return false;
            const D3D10_RECT rect = {3, 7, 239, 181};
            device->RSSetState(raster);
            device->RSSetScissorRects(1, &rect);
        }
        UINT stride = sizeof(positions[0]), offset = 0;
        device->IASetVertexBuffers(0,1,&vertices,&stride,&offset);
        device->IASetInputLayout(layout);
        device->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        device->VSSetShader(vs);
        device->PSSetShader(ps);
        return true;
    }

    bool render(ID3D10Device *device, ID3D10Texture2D *buffer, UINT frame, LONGLONG *draw_ticks) {
        const FLOAT clear[] = {0.f,0.f,1.f,1.f};
        UINT parity = frame % 2;
        device->OMSetRenderTargets(1,&rtv,dsv);
        device->OMSetDepthStencilState(states[parity],0);
        device->ClearRenderTargetView(rtv,clear);
        device->ClearDepthStencilView(dsv,D3D10_CLEAR_DEPTH,parity ? 0.f : 1.f,0);
        LARGE_INTEGER start = {}, end = {};
        if (draw_ticks && !QueryPerformanceCounter(&start)) return false;
        if (indices) {
            device->DrawIndexed(3,0,0);
            device->DrawIndexed(3,3,0);
        } else {
            device->Draw(3,0);
            device->Draw(3,3);
        }
        if (draw_ticks) {
            if (!QueryPerformanceCounter(&end)) return false;
            *draw_ticks = end.QuadPart - start.QuadPart;
        }
        device->OMSetRenderTargets(0,nullptr,nullptr);
        if (color) device->CopyResource(buffer,color);
        return check("DepthPresentDeviceStatus", device->GetDeviceRemovedReason());
    }
};

static int compare_ticks(const void *left, const void *right)
{
    const LONGLONG a = *static_cast<const LONGLONG *>(left);
    const LONGLONG b = *static_cast<const LONGLONG *>(right);
    return (a > b) - (a < b);
}

static void report_timing(const char *label, LONGLONG *samples, UINT count,
    UINT warmup, LONGLONG frequency)
{
    qsort(samples, count, sizeof(samples[0]), compare_ticks);
    const double tick_us = 1000000.0 / frequency;
    const double median = (samples[(count-1)/2] + samples[count/2]) * 0.5 * tick_us;
    const double p95 = samples[(count*95+99)/100-1] * tick_us;
    printf("%s Samples=%u Warmup=%u MedianUs=%.2f P95Us=%.2f\n",
        label,count,warmup,median,p95);
}

int wmain(int argc, wchar_t **argv)
{
    const bool require_attached_output = argc > 1 &&
        wcscmp(argv[1], L"--require-attached-output") == 0;
    if (require_attached_output) {
        --argc;
        ++argv;
    }
    const bool creation_only = argc == 2 && wcscmp(argv[1], L"--dwm-create-only") == 0;
    const bool soak = argc == 2 && wcscmp(argv[1], L"--soak") == 0;
    const bool depth_scissor = argc == 2 && wcscmp(argv[1], L"--depth-scissor") == 0;
    const bool depth_benchmark = argc == 2 && wcscmp(argv[1], L"--depth-benchmark") == 0;
    const bool batched_readback = argc == 2 && wcscmp(argv[1], L"--depth-batched-readback") == 0;
    const bool gpu_readback = batched_readback || (argc == 2 && wcscmp(argv[1], L"--depth-gpu-readback") == 0);
    const bool gpu_copy = gpu_readback || (argc == 2 && wcscmp(argv[1], L"--depth-gpu-copy") == 0);
    const bool default_combined = argc == 2 && wcscmp(argv[1], L"--depth-default-combined") == 0;
    const bool batch_combined = argc == 2 && wcscmp(argv[1], L"--depth-batched-combined") == 0;
    const bool batch_indexed = batch_combined || (argc == 2 && wcscmp(argv[1], L"--depth-batched-indexed") == 0);
    const bool batch_textured = batch_combined || (argc == 2 && wcscmp(argv[1], L"--depth-batched-textured") == 0);
    const bool batch_observe = batch_indexed || batch_textured || (argc == 2 && wcscmp(argv[1], L"--depth-batched-observe") == 0);
    const bool observe = batch_observe || default_combined;
    const bool direct_depth = depth_scissor || depth_benchmark || gpu_copy || observe || (argc == 2 && wcscmp(argv[1], L"--depth-direct") == 0);
    const bool depth_render = direct_depth || (argc == 2 && wcscmp(argv[1], L"--depth") == 0);
    if (argc > 1 && !creation_only && !soak && !depth_render) {
        fprintf(stderr, "Usage: present-test [--require-attached-output] [--dwm-create-only | --soak | --depth | --depth-direct | --depth-scissor | --depth-benchmark | --depth-gpu-copy | --depth-gpu-readback | --depth-batched-readback | --depth-batched-observe | --depth-batched-indexed | --depth-batched-textured | --depth-batched-combined | --depth-default-combined]\n");
        return 2;
    }
    if ((gpu_copy || batch_observe) &&
        !SetEnvironmentVariableW(L"OSVGPU_GPU_COLOR_COPY", (batched_readback || batch_observe) ? L"2" : L"1"))
        return 1;
    IDXGIFactory *factory = nullptr;
    IDXGIAdapter *adapter = nullptr;
    IDXGISwapChain *swap = nullptr;
    ID3D10Device *device = nullptr;
    ID3D10Texture2D *buffer = nullptr, *readback = nullptr;
    ID3D10RenderTargetView *view = nullptr;
    DXGI_SWAP_CHAIN_DESC desc = {};
    WNDCLASSW window_class = {};
    HWND window = nullptr;
    int window_x = 64, window_y = 64;
    bool attached_output = false;
    HMONITOR selected_monitor = nullptr;
    int result = 1;
    setvbuf(stdout, nullptr, _IONBF, 0);
    setvbuf(stderr, nullptr, _IONBF, 0);

    if (!check("CreateDXGIFactory", CreateDXGIFactory(__uuidof(IDXGIFactory),
            reinterpret_cast<void **>(&factory))))
        goto cleanup;
    for (UINT index = 0; ; ++index) {
        IDXGIAdapter *candidate = nullptr;
        HRESULT status = factory->EnumAdapters(index, &candidate);
        if (status == DXGI_ERROR_NOT_FOUND) break;
        if (!check("EnumAdapters", status)) goto cleanup;
        DXGI_ADAPTER_DESC info = {};
        status = candidate->GetDesc(&info);
        if (SUCCEEDED(status) && info.VendorId == 0x10de && info.DeviceId == 0x26b1) {
            adapter = candidate;
            wprintf(L"SelectedAdapter=%ls\n", info.Description);
            wprintf(L"SelectedAdapterLuid=%08lx:%08lx\n",
                static_cast<unsigned long>(info.AdapterLuid.HighPart),
                static_cast<unsigned long>(info.AdapterLuid.LowPart));
            break;
        }
        candidate->Release();
    }
    if (adapter == nullptr) {
        fprintf(stderr, "OSVGPU adapter not found\n");
        goto cleanup;
    }
    for (UINT index = 0; ; ++index) {
        IDXGIOutput *output = nullptr;
        HRESULT status = adapter->EnumOutputs(index, &output);
        if (status == DXGI_ERROR_NOT_FOUND) break;
        if (!check("EnumOutputs", status)) goto cleanup;
        DXGI_OUTPUT_DESC info = {};
        status = output->GetDesc(&info);
        output->Release();
        if (!check("OutputGetDesc", status)) goto cleanup;
        wprintf(L"Output=%ls Attached=%u Rect=%ld,%ld,%ld,%ld\n",
            info.DeviceName, info.AttachedToDesktop,
            info.DesktopCoordinates.left, info.DesktopCoordinates.top,
            info.DesktopCoordinates.right, info.DesktopCoordinates.bottom);
        if (!attached_output && info.AttachedToDesktop &&
            info.DesktopCoordinates.right - info.DesktopCoordinates.left >= 320 &&
            info.DesktopCoordinates.bottom - info.DesktopCoordinates.top >= 240) {
            window_x = info.DesktopCoordinates.left + 16;
            window_y = info.DesktopCoordinates.top + 16;
            attached_output = true;
            selected_monitor = info.Monitor;
        }
    }
    printf("SelectedAttachedOutput=%u WindowPosition=%d,%d\n",
        attached_output, window_x, window_y);
    if (require_attached_output && !selected_monitor) {
        fprintf(stderr, "Selected adapter has no usable attached desktop output for the presentation window\n");
        goto cleanup;
    }
    if (!check("D3D10CreateDevice", D3D10CreateDevice(adapter,
            D3D10_DRIVER_TYPE_HARDWARE, nullptr,
            D3D10_CREATE_DEVICE_SINGLETHREADED | D3D10_CREATE_DEVICE_BGRA_SUPPORT,
            D3D10_SDK_VERSION, &device)))
        goto cleanup;
    window_class.lpfnWndProc = DefWindowProcW;
    window_class.hInstance = GetModuleHandleW(nullptr);
    window_class.lpszClassName = L"OSVGPU-Present-Probe";
    if (!RegisterClassW(&window_class)) goto cleanup;
    window = CreateWindowExW(WS_EX_TOPMOST, window_class.lpszClassName,
        L"OSVGPU presentation validation", WS_POPUP, window_x, window_y, 320, 240,
        nullptr, nullptr, window_class.hInstance, nullptr);
    if (window == nullptr) goto cleanup;
    if (require_attached_output &&
        MonitorFromWindow(window, MONITOR_DEFAULTTONULL) != selected_monitor) {
        fprintf(stderr, "Presentation window is outside the selected adapter's desktop output\n");
        goto cleanup;
    }
    ShowWindow(window, SW_SHOW);
    UpdateWindow(window);
    desc.BufferDesc.Width = 320;
    desc.BufferDesc.Height = 240;
    desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 1;
    desc.OutputWindow = window;
    desc.Windowed = TRUE;
    desc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    if (creation_only) {
        // Match the public descriptor fields recovered from DWM dump7132.
        // DWM uses an internal factory entry and a null HWND; this public-API
        // probe supplies its own HWND and does not claim exact equivalence.
        // NONPREROTATED is fullscreen-only in the public API; omit that flag.
        desc.BufferDesc.Width = 800;
        desc.BufferDesc.Height = 600;
        desc.BufferDesc.RefreshRate.Numerator = 60;
        desc.BufferDesc.RefreshRate.Denominator = 1;
        desc.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.BufferUsage = DXGI_USAGE_SHADER_INPUT | DXGI_USAGE_RENDER_TARGET_OUTPUT |
            DXGI_USAGE_BACK_BUFFER;
        desc.BufferCount = 3;
        desc.SwapEffect = DXGI_SWAP_EFFECT_SEQUENTIAL;
        desc.Flags = 0;
    }
    if (!check("CreateSwapChain", factory->CreateSwapChain(device, &desc, &swap)))
        goto cleanup;
    if (!check("GetBuffer", swap->GetBuffer(0, __uuidof(ID3D10Texture2D),
            reinterpret_cast<void **>(&buffer))))
        goto cleanup;
    if (!check("CreateRenderTargetView", device->CreateRenderTargetView(buffer, nullptr, &view)))
        goto cleanup;

    if (creation_only) {
        printf("PASS: three-buffer BGRA swap-chain creation and RTV; presentation untested\n");
        result = 0;
        goto cleanup;
    }

    if (gpu_readback) {
        D3D10_TEXTURE2D_DESC read_desc = {};
        buffer->GetDesc(&read_desc);
        read_desc.Usage = D3D10_USAGE_STAGING;
        read_desc.CPUAccessFlags = D3D10_CPU_ACCESS_READ;
        read_desc.BindFlags = 0;
        read_desc.MiscFlags = 0;
        if (!check("BackBufferReadbackCreate", device->CreateTexture2D(&read_desc,nullptr,&readback)))
            goto cleanup;
    }

    SetUnhandledExceptionFilter(capture_fault);
    {
        depth_present depth_path;
        if (depth_render && !depth_path.initialize(device,buffer,direct_depth,depth_scissor,batch_indexed || default_combined,batch_textured || default_combined)) goto cleanup;
        constexpr UINT warmup = 4, measured = 32;
        const UINT frames = depth_benchmark ? warmup + measured : soak ? 240u : observe ? 120u : 2u;
        UINT late_frames = 0;
        LARGE_INTEGER frequency = {};
        LONGLONG draw_samples[measured] = {}, present_samples[measured] = {};
        LONGLONG frame_samples[measured] = {};
        if (depth_benchmark && (!QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0))
            goto cleanup;
        for (UINT frame = 0; frame < frames; ++frame) {
            const FLOAT colors[2][4] = {{1,0,0,1}, {0,1,0,1}};
            const COLORREF expected[2] = {RGB(255,0,0), RGB(0,255,0)};
            MSG message = {};
            printf("Frame=%u BeforeClear\n", frame);
            const bool measure = depth_benchmark && frame >= warmup;
            LARGE_INTEGER frame_start = {}, present_start = {}, frame_end = {};
            if (measure && !QueryPerformanceCounter(&frame_start)) goto cleanup;
            if (depth_render) {
                LONGLONG *sample = measure ? &draw_samples[frame-warmup] : nullptr;
                if (!depth_path.render(device,buffer,frame,sample)) goto cleanup;
            } else {
                device->ClearRenderTargetView(view, colors[frame % 2]);
            }
            printf("AfterClear BeforeFlush\n");
            device->Flush();
            if (readback) {
                device->CopyResource(readback,buffer);
                D3D10_MAPPED_TEXTURE2D map = {};
                if (!check("BackBufferReadbackMap",readback->Map(0,D3D10_MAP_READ,0,&map)))
                    goto cleanup;
                const BYTE *pixel = static_cast<const BYTE *>(map.pData) + 120 * map.RowPitch + 160 * 4;
                printf("BeforePresentPixel Frame=%u RGBA=%02x,%02x,%02x,%02x\n",
                    frame,pixel[0],pixel[1],pixel[2],pixel[3]);
                readback->Unmap(0);
            }
            printf("AfterFlush BeforePresent\n");
            if (measure && !QueryPerformanceCounter(&present_start)) goto cleanup;
            HRESULT presented = swap->Present(1, 0);
            if (measure) {
                if (!QueryPerformanceCounter(&frame_end)) goto cleanup;
                present_samples[frame-warmup] = frame_end.QuadPart - present_start.QuadPart;
                frame_samples[frame-warmup] = frame_end.QuadPart - frame_start.QuadPart;
            }
            if (!check("Present", presented)) {
                check("GetDeviceRemovedReason", device->GetDeviceRemovedReason());
                goto cleanup;
            }
            if (presented == DXGI_STATUS_OCCLUDED) {
                fprintf(stderr, "Swap chain is occluded; no visible frame was presented\n");
                goto cleanup;
            }
            Sleep(250);
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
            POINT center = {160,120};
            if (!ClientToScreen(window, &center)) goto cleanup;
            HDC screen = GetDC(nullptr);
            if (screen == nullptr) goto cleanup;
            COLORREF pixel = GetPixel(screen, center.x, center.y);
            if (depth_scissor) {
                POINT outside = {280,120};
                const bool positioned = ClientToScreen(window, &outside);
                const COLORREF border = positioned ? GetPixel(screen, outside.x, outside.y) : CLR_INVALID;
                if (border != RGB(0,0,255)) {
                    ReleaseDC(nullptr, screen);
                    fprintf(stderr, "Pixel outside the depth scissor changed\n");
                    goto cleanup;
                }
            }
            ReleaseDC(nullptr, screen);
            printf("DisplayedFrame=%u Pixel=0x%08lx Expected=0x%08lx Position=%ld,%ld\n",
                frame, static_cast<unsigned long>(pixel),
                static_cast<unsigned long>(expected[frame % 2]), center.x, center.y);
            if (observe && pixel != expected[frame % 2]) {
                const ULONGLONG start = GetTickCount64();
                const ULONGLONG deadline = start + 1500;
                do {
                    Sleep(20);
                    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                        TranslateMessage(&message);
                        DispatchMessageW(&message);
                    }
                    screen = GetDC(nullptr);
                    if (!screen) goto cleanup;
                    pixel = GetPixel(screen, center.x, center.y);
                    ReleaseDC(nullptr, screen);
                } while (pixel != expected[frame % 2] && GetTickCount64() < deadline);
                if (pixel == expected[frame % 2]) {
                    ++late_frames;
                    printf("LateFrame=%u ExtraWaitMs=%llu\n", frame, GetTickCount64() - start);
                }
            }
            if (pixel != expected[frame % 2]) {
                fprintf(stderr, "Visible presentation pixel mismatch\n");
                goto cleanup;
            }
        }
        if (observe) printf("PresentationObservation Frames=%u Late=%u\n", frames,late_frames);
        if (depth_benchmark) {
            report_timing("DepthDrawPair",draw_samples,measured,warmup,frequency.QuadPart);
            report_timing("DepthPresent",present_samples,measured,warmup,frequency.QuadPart);
            report_timing("DepthFrameSubmit",frame_samples,measured,warmup,frequency.QuadPart);
        }
        printf("PASS: hardware D3D10 swap chain displayed %u alternating red and green frames\n", frames);
        if (depth_render) printf("PASS: visible depth-tested rendering (%s)\n",
            direct_depth ? "direct swap-chain RTV" : "offscreen copy");
    }
    result = 0;
    Sleep(3000);
cleanup:
    if (readback) readback->Release();
    if (view) view->Release();
    if (buffer) buffer->Release();
    if (swap) swap->Release();
    if (device) device->Release();
    if (window) DestroyWindow(window);
    if (window_class.hInstance) UnregisterClassW(window_class.lpszClassName, window_class.hInstance);
    if (adapter) adapter->Release();
    if (factory) factory->Release();
    return result;
}
