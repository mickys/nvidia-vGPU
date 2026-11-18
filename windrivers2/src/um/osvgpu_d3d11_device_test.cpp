#include <windows.h>
#include <d3d10_1.h>
#include <d3d11.h>
#include <dxgi.h>
#if defined(OSVGPU_DEVICE_TEST_D2D)
#include <d2d1_1.h>
#endif
#include <stdio.h>
#include <wchar.h>
#include "osvgpu_test_adapter.hpp"
#if defined(OSVGPU_DEVICE_TEST_BUFFERS)
#include <string.h>
#include "osvgpu_test_buffers.hpp"
#endif

#if defined(OSVGPU_DEVICE_TEST_D2D)
static HRESULT probe_d2d_pixels(ID2D1Device *d2d, ID3D11Device *device,
    ID3D11DeviceContext *context)
{
    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = 64;
    desc.Height = 32;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    ID3D11Texture2D *target = nullptr, *staging = nullptr;
    IDXGISurface *surface = nullptr;
    ID2D1DeviceContext *drawing = nullptr;
    ID2D1Bitmap1 *bitmap = nullptr;
    ID2D1SolidColorBrush *brush = nullptr;
    ID2D1GradientStopCollection *stops = nullptr;
    ID2D1LinearGradientBrush *gradient = nullptr;
    D2D1_BITMAP_PROPERTIES1 properties = {};
    properties.pixelFormat = {desc.Format,D2D1_ALPHA_MODE_PREMULTIPLIED};
    properties.dpiX = properties.dpiY = 96;
    properties.bitmapOptions = D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW;
    const D2D1_COLOR_F blue = {0,0,1,1}, red = {1,0,0,1};
    const D2D1_RECT_F left = {0,0,32,32}, middle = {32,0,48,32};
    const D2D1_GRADIENT_STOP colors[] = {{0,red}, {1,blue}};
    const D2D1_LINEAR_GRADIENT_BRUSH_PROPERTIES axis = {{48,0}, {64,0}};
    const D2D1_RECT_F right = {48,0,64,32};
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    UINT mismatches = 0;
    HRESULT result = device->CreateTexture2D(&desc,nullptr,&target);
    if (FAILED(result)) goto cleanup;
    result = target->QueryInterface(__uuidof(IDXGISurface),reinterpret_cast<void **>(&surface));
    if (FAILED(result)) goto cleanup;
    result = d2d->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE,&drawing);
    if (FAILED(result)) goto cleanup;
    result = drawing->CreateBitmapFromDxgiSurface(surface,&properties,&bitmap);
    if (FAILED(result)) goto cleanup;
    result = drawing->CreateSolidColorBrush(&red,nullptr,&brush);
    if (FAILED(result)) goto cleanup;
    result = drawing->CreateGradientStopCollection(colors,ARRAYSIZE(colors),&stops);
    if (FAILED(result)) goto cleanup;
    result = drawing->CreateLinearGradientBrush(&axis,nullptr,stops,&gradient);
    if (FAILED(result)) goto cleanup;
    drawing->SetTarget(bitmap);
    drawing->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
    drawing->BeginDraw();
    drawing->Clear(&blue);
    drawing->FillRectangle(&left,brush);
    brush->SetOpacity(0.5f);
    drawing->FillRectangle(&middle,brush);
    drawing->FillRectangle(&right,gradient);
    result = drawing->EndDraw();
    printf("D2DEndDraw=0x%08lx\n",static_cast<unsigned long>(result));
    drawing->SetTarget(nullptr);
    if (FAILED(result)) goto cleanup;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    result = device->CreateTexture2D(&desc,nullptr,&staging);
    if (FAILED(result)) goto cleanup;
    context->CopyResource(staging,target);
    result = context->Map(staging,0,D3D11_MAP_READ,0,&mapped);
    if (FAILED(result)) goto cleanup;
    if (!mapped.pData || mapped.RowPitch < desc.Width * sizeof(UINT)) {
        context->Unmap(staging,0);
        result = E_FAIL;
        goto cleanup;
    }
    for (UINT y = 0; y < desc.Height; y++) {
        const auto *row = reinterpret_cast<const UINT *>(
            static_cast<const BYTE *>(mapped.pData) + y * mapped.RowPitch);
        for (UINT x = 0; x < desc.Width; x++) {
            const UINT pixel = row[x];
            if (x >= 32 && x < 48) {
                const UINT r = (pixel >> 16) & 255, b = pixel & 255;
                // UNORM blending may round either half-intensity channel by one.
                if ((pixel & 0xff00ff00u) != 0xff000000u ||
                    r < 127 || r > 128 || b < 127 || b > 128) mismatches++;
            } else if (x >= 48) {
                const int expected_blue = ((2 * static_cast<int>(x - 48) + 1) * 255 + 16) / 32;
                const int expected_red = 255 - expected_blue;
                const int r = (pixel >> 16) & 255, b = pixel & 255;
                if ((pixel & 0xff00ff00u) != 0xff000000u ||
                    r < expected_red - 2 || r > expected_red + 2 ||
                    b < expected_blue - 2 || b > expected_blue + 2) mismatches++;
            } else if (pixel != 0xffff0000u) {
                mismatches++;
            }
        }
    }
    context->Unmap(staging,0);
    printf("D2DPixelMismatches=%u/2048\n",mismatches);
    if (mismatches) result = E_FAIL;
cleanup:
    if (gradient) gradient->Release();
    if (stops) stops->Release();
    if (brush) brush->Release();
    if (bitmap) bitmap->Release();
    if (drawing) drawing->Release();
    if (surface) surface->Release();
    if (staging) staging->Release();
    if (target) target->Release();
    return result;
}
#endif

static HRESULT probe_formats(ID3D11Device *device)
{
    const UINT color = D3D11_FORMAT_SUPPORT_RENDER_TARGET |
        D3D11_FORMAT_SUPPORT_BLENDABLE | D3D11_FORMAT_SUPPORT_SHADER_SAMPLE;
    const UINT depth = D3D11_FORMAT_SUPPORT_DEPTH_STENCIL;
    const struct { DXGI_FORMAT format; UINT required; } cases[] = {
        {DXGI_FORMAT_R8G8B8A8_UNORM, color},
        {DXGI_FORMAT_B8G8R8A8_UNORM, color},
        {DXGI_FORMAT_D16_UNORM, depth},
        {DXGI_FORMAT_D32_FLOAT, depth},
        {DXGI_FORMAT_D24_UNORM_S8_UINT, depth},
        {DXGI_FORMAT_D32_FLOAT_S8X24_UINT, depth},
    };
    bool passed = true;
    for (const auto &test : cases) {
        UINT support = 0, single = 0, multiple = 0;
        const HRESULT format = device->CheckFormatSupport(test.format, &support);
        const HRESULT one = device->CheckMultisampleQualityLevels(test.format, 1, &single);
        const HRESULT four = device->CheckMultisampleQualityLevels(test.format, 4, &multiple);
        const bool match = SUCCEEDED(format) && (support & test.required) == test.required &&
            SUCCEEDED(one) && single == 1 && SUCCEEDED(four) && multiple == 0;
        printf("Format=%u Support=0x%08x Required=0x%08x Single=%u Four=%u Match=%u\n",
            static_cast<UINT>(test.format), support, test.required, single, multiple, match ? 1u : 0u);
        passed &= match;
    }
    return passed ? S_OK : E_FAIL;
}

static HRESULT probe_mip_generation(ID3D11Device *device, ID3D11DeviceContext *context, DXGI_FORMAT format, bool render_top, bool odd = false, bool narrow = false, bool copy = false)
{
    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = odd ? 5 : 4;
    desc.Height = odd ? 3 : 4;
    desc.MipLevels = 3;
    desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = format;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    desc.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
    const UINT top[16] = {
        0xff0000ff,0xff0000ff,0xff00ff00,0xff00ff00,
        0xff0000ff,0xff0000ff,0xff00ff00,0xff00ff00,
        0xffff0000,0xffff0000,0xffffffff,0xffffffff,
        0xffff0000,0xffff0000,0xffffffff,0xffffffff,
    };
    UINT odd_top[15];
    for (UINT y = 0; y < 3; y++)
        for (UINT x = 0; x < 5; x++)
            odd_top[y*5+x] = 0xff000000u | ((y*10u+x*40u)*0x00010101u);
    const UINT odd_expected[] = {0xff282828u,0xff8c8c8cu,0xff5a5a5au};
    const UINT expected[] = {0xff0000ff,0xff00ff00,0xffff0000,0xffffffff};
    const UINT sentinel[4] = {0xff000000,0xff000000,0xff000000,0xff000000};
    ID3D11Texture2D *texture = nullptr, *staging = nullptr;
    ID3D11ShaderResourceView *view = nullptr;
    ID3D11RenderTargetView *render_view = nullptr;
    D3D11_SHADER_RESOURCE_VIEW_DESC subview = {};
    subview.Format = format;
    subview.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    subview.Texture2D.MostDetailedMip = 1;
    subview.Texture2D.MipLevels = 2;
    const UINT narrow_source[] = {0xff101010,0xff303030,0xff505050,0xff707070};
    D3D11_RENDER_TARGET_VIEW_DESC rtv = {};
    rtv.Format = desc.Format;
    rtv.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    const FLOAT red[4] = {1,0,0,1}, green[4] = {0,1,0,1};
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    HRESULT result = device->CreateTexture2D(&desc,nullptr,&texture);
    printf("AutogenFormat=%u OddExtent=%u NarrowView=%u AutogenTexture=0x%08lx\n",static_cast<UINT>(format), odd ? 1u : 0u, narrow ? 1u : 0u,
        static_cast<unsigned long>(result));
    if (FAILED(result)) goto cleanup;
    result = device->CreateShaderResourceView(texture,narrow ? &subview : nullptr,&view);
    if (FAILED(result)) goto cleanup;
    if (render_top) {
        rtv.Texture2D.MipSlice = 1;
        result = device->CreateRenderTargetView(texture,&rtv,&render_view);
        printf("AutogenRTVMip1=0x%08lx\n",static_cast<unsigned long>(result));
        if (FAILED(result)) goto cleanup;
        context->ClearRenderTargetView(render_view,green);
        render_view->Release();
        render_view = nullptr;
        rtv.Texture2D.MipSlice = 0;
        result = device->CreateRenderTargetView(texture,&rtv,&render_view);
        printf("AutogenRTVMip0=0x%08lx\n",static_cast<unsigned long>(result));
        if (FAILED(result)) goto cleanup;
        context->ClearRenderTargetView(render_view,red);
    } else {
        context->UpdateSubresource(texture,0,nullptr,odd ? odd_top : top,desc.Width*4,0);
        context->UpdateSubresource(texture,1,nullptr,narrow ? narrow_source : sentinel,8,0);
    }
    context->UpdateSubresource(texture,2,nullptr,sentinel,4,0);
    if (copy) {
        const D3D11_BOX source = {0,0,0,1,2,1};
        context->CopySubresourceRegion(texture,1,1,0,0,texture,0,&source);
    } else {
        context->GenerateMips(view);
    }
    result = device->GetDeviceRemovedReason();
    printf("%s=0x%08lx\n",copy ? "AfterMipCopy" : "AfterGenerateMips",
        static_cast<unsigned long>(result));
    if (FAILED(result)) goto cleanup;
    desc.MipLevels = 1;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = desc.MiscFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    for (UINT sub = 0; sub < 2; sub++) {
        const UINT extent = 2 >> sub;
        desc.Width = extent;
        desc.Height = odd ? 1 : extent;
        result = device->CreateTexture2D(&desc,nullptr,&staging);
        if (FAILED(result)) goto cleanup;
        context->CopySubresourceRegion(staging,0,0,0,0,texture,sub+1,nullptr);
        result = context->Map(staging,0,D3D11_MAP_READ,0,&mapped);
        if (FAILED(result)) goto cleanup;
        bool match = mapped.pData && mapped.RowPitch >= extent * sizeof(UINT);
        if (match) for (UINT y = 0; y < desc.Height; y++) {
            const auto *row = reinterpret_cast<const UINT *>(
                static_cast<const BYTE *>(mapped.pData) + y * mapped.RowPitch);
            for (UINT x = 0; x < extent; x++) {
                const UINT red_pixel = format == DXGI_FORMAT_B8G8R8A8_UNORM ?
                    0xffff0000u : 0xff0000ffu;
                const UINT wanted = copy ? (!sub && x == 1 ? top[0] : sentinel[0]) :
                    render_top ? red_pixel :
                    narrow ? (sub ? 0xff404040u : narrow_source[y*2+x]) :
                    odd ? odd_expected[sub ? 2 : x] : sub ? 0xff808080u : expected[y*2+x];
                printf("GeneratedMip=%u X=%u Y=%u Pixel=%08x Expected=%08x\n",
                    sub+1,x,y,row[x],wanted);
                match &= row[x] == wanted;
            }
        }
        context->Unmap(staging,0);
        staging->Release();
        staging = nullptr;
        if (!match) { result = E_FAIL; goto cleanup; }
    }
cleanup:
    if (render_view) render_view->Release();
    if (staging) staging->Release();
    if (view) view->Release();
    if (texture) texture->Release();
    return result;
}

static HRESULT probe(IDXGIAdapter *adapter, const char *name,
    const D3D_FEATURE_LEVEL *levels, UINT count, UINT flags, bool autogen = false, bool render_top = false, bool copy = false)
{
    ID3D11Device *device = nullptr;
    ID3D11DeviceContext *context = nullptr;
    D3D_FEATURE_LEVEL selected = static_cast<D3D_FEATURE_LEVEL>(0);
    printf("BeforeCreate name=%s flags=0x%x\n", name, flags);
    HRESULT result = D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN,
        nullptr, flags, levels, count, D3D11_SDK_VERSION, &device,
        &selected, &context);
    printf("Create name=%s result=0x%08lx selected=0x%x\n", name,
        static_cast<unsigned long>(result), static_cast<UINT>(selected));
    if (SUCCEEDED(result) && !osvgpu_test_adapter_identity(device, adapter))
        result = E_FAIL;
#if defined(OSVGPU_DEVICE_TEST_D2D)
    if (SUCCEEDED(result)) {
        IDXGIDevice *dxgi = nullptr;
        ID2D1Factory1 *factory = nullptr;
        ID2D1Device *d2d = nullptr;
        HRESULT d2d_result = device->QueryInterface(__uuidof(IDXGIDevice),
            reinterpret_cast<void **>(&dxgi));
        if (SUCCEEDED(d2d_result))
            d2d_result = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED,
                __uuidof(ID2D1Factory1), nullptr,
                reinterpret_cast<void **>(&factory));
        printf("D2DFactory name=%s result=0x%08lx\n", name,
            static_cast<unsigned long>(d2d_result));
        if (SUCCEEDED(d2d_result)) {
            printf("BeforeD2DDevice name=%s\n", name);
            d2d_result = factory->CreateDevice(dxgi, &d2d);
            printf("D2DDevice name=%s result=0x%08lx\n", name,
                static_cast<unsigned long>(d2d_result));
        }
        if (SUCCEEDED(d2d_result) && flags == D3D11_CREATE_DEVICE_BGRA_SUPPORT) {
            d2d_result = probe_d2d_pixels(d2d,device,context);
            printf("D2DDrawResult=0x%08lx\n",static_cast<unsigned long>(d2d_result));
        }
        if (d2d) d2d->Release();
        if (factory) factory->Release();
        if (dxgi) dxgi->Release();
        if (FAILED(d2d_result)) result = d2d_result;
    }
#endif
#if defined(OSVGPU_DEVICE_TEST_BUFFERS)
    if (SUCCEEDED(result)) result = osvgpu_test_buffers(device, context);
#endif
    if (SUCCEEDED(result) && flags == D3D11_CREATE_DEVICE_BGRA_SUPPORT)
        result = probe_formats(device);
    if (SUCCEEDED(result) && autogen) {
        result = probe_mip_generation(device,context,DXGI_FORMAT_R8G8B8A8_UNORM,render_top);
        const HRESULT bgra = probe_mip_generation(device,context,DXGI_FORMAT_B8G8R8A8_UNORM,render_top);
        if (SUCCEEDED(result)) result = bgra;
        if (SUCCEEDED(result) && !render_top) {
            result = probe_mip_generation(device,context,DXGI_FORMAT_R8G8B8A8_UNORM,false,true);
            if (SUCCEEDED(result))
                result = probe_mip_generation(device,context,DXGI_FORMAT_B8G8R8A8_UNORM,false,true);
            if (SUCCEEDED(result))
                result = probe_mip_generation(device,context,DXGI_FORMAT_R8G8B8A8_UNORM,false,false,true);
        }
    }
    if (SUCCEEDED(result) && copy)
        result = probe_mip_generation(device,context,DXGI_FORMAT_R8G8B8A8_UNORM,
            false,false,false,true);
    if (context) context->Release();
    if (device) device->Release();
    return result;
}

int wmain(int argc, wchar_t **argv)
{
    const bool render_top = argc == 2 && wcscmp(argv[1], L"--generate-rendered-mips") == 0;
    const bool autogen = render_top || (argc == 2 && wcscmp(argv[1], L"--generate-mips") == 0);
    const bool copy = argc == 2 && wcscmp(argv[1], L"--copy-mips") == 0;
    const bool feature_10_1 = argc == 2 && wcscmp(argv[1], L"--feature-10-1") == 0;
    if (argc != 1 && !autogen && !copy && !feature_10_1) return 2;
    setvbuf(stdout, nullptr, _IONBF, 0);
    IDXGIFactory *factory = nullptr;
    IDXGIAdapter *adapter = nullptr;
    HRESULT status = CreateDXGIFactory(__uuidof(IDXGIFactory),
        reinterpret_cast<void **>(&factory));
    if (FAILED(status)) return 1;
    for (UINT index = 0; factory->EnumAdapters(index, &adapter) == S_OK; ++index) {
        DXGI_ADAPTER_DESC desc = {};
        adapter->GetDesc(&desc);
        if (wcsstr(desc.Description, L"Open Source vGPU")) {
            printf("Adapter=%ls Vendor=0x%x\n", desc.Description, desc.VendorId);
            break;
        }
        adapter->Release();
        adapter = nullptr;
    }
    if (!adapter) { factory->Release(); return 1; }
    LARGE_INTEGER version = {};
    status = adapter->CheckInterfaceSupport(__uuidof(ID3D10Device), &version);
    printf("CheckInterface D3D10=0x%08lx UmdVersion=0x%016llx\n",
        static_cast<unsigned long>(status), static_cast<unsigned long long>(version.QuadPart));
    version.QuadPart = 0;
    status = adapter->CheckInterfaceSupport(__uuidof(ID3D10Device1), &version);
    printf("CheckInterface D3D10.1=0x%08lx UmdVersion=0x%016llx\n",
        static_cast<unsigned long>(status), static_cast<unsigned long long>(version.QuadPart));
    if (feature_10_1) {
        const D3D_FEATURE_LEVEL required[] = {D3D_FEATURE_LEVEL_10_1};
        const HRESULT result = probe(adapter,"require-10.1",required,ARRAYSIZE(required),
            D3D11_CREATE_DEVICE_BGRA_SUPPORT);
        adapter->Release();
        factory->Release();
        return FAILED(result) ? 1 : 0;
    }
    const D3D_FEATURE_LEVEL full[] = {D3D_FEATURE_LEVEL_10_0};
    const D3D_FEATURE_LEVEL downlevel[] = {D3D_FEATURE_LEVEL_9_3,
        D3D_FEATURE_LEVEL_9_2, D3D_FEATURE_LEVEL_9_1};
#if defined(OSVGPU_DEVICE_TEST_EXTENDED_FLAGS)
    HRESULT full_result = probe(adapter, "DWM-10.0-extra1000", full, 1, 0x10a9);
    probe(adapter, "DWM-9.x-extra1000", downlevel, 3, 0x10a9);
#else
    HRESULT full_result = probe(adapter, "10.0-BGRA", full, 1, D3D11_CREATE_DEVICE_BGRA_SUPPORT, autogen, render_top, copy);
    probe(adapter, "DWM-10.0", full, 1, 0xa9);
    probe(adapter, "DWM-9.x", downlevel, 3, 0xa9);
#endif
    adapter->Release();
    factory->Release();
    return FAILED(full_result) ? 1 : 0;
}
