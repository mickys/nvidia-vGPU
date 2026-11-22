#include <windows.h>
#include <d3d10.h>
#include <dxgi.h>
#include <stdio.h>
#include <string.h>

#ifndef OSVGPU_CLEAR_TEST_FRAMES
#define OSVGPU_CLEAR_TEST_FRAMES 1
#endif

static int fail(const char *operation, HRESULT status)
{
    fprintf(stderr, "%s failed: 0x%08lx\n", operation,
            static_cast<unsigned long>(status));
    return 1;
}

static bool quiet_marks;

static void mark(const char *step)
{
    if (quiet_marks)
        return;
    HANDLE file = CreateFileA("C:\\ProgramData\\osvgpu\\d3d10-probe.log",
        FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
        OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(file, step, static_cast<DWORD>(strlen(step)), &written,
                  nullptr);
        WriteFile(file, "\r\n", 2, &written, nullptr);
        CloseHandle(file);
    }
}

int wmain(int argc, wchar_t **argv)
{
    /* Optional load mode: <width> <height> <frames>. Every frame clears
     * twice and copies to staging; the first and last are read back. */
    const UINT load_width = argc == 4 ? static_cast<UINT>(_wtoi(argv[1])) : 0;
    const UINT load_height = argc == 4 ? static_cast<UINT>(_wtoi(argv[2])) : 0;
    const UINT load_frames = argc == 4 ? static_cast<UINT>(_wtoi(argv[3])) : 0;
    const bool load = load_width != 0 && load_height != 0 && load_frames != 0;
    const UINT frames = load ? load_frames : OSVGPU_CLEAR_TEST_FRAMES;
    LARGE_INTEGER frequency = {}, begin = {}, end = {};
    quiet_marks = load;
    if (argc != 1 && !load) {
        fprintf(stderr, "Usage: d3d10-clear-test [<width> <height> <frames>]\n");
        return 2;
    }
    setvbuf(stdout, nullptr, _IONBF, 0);
    setvbuf(stderr, nullptr, _IONBF, 0);
    IDXGIFactory *factory = nullptr;
    IDXGIAdapter *adapter = nullptr;
    ID3D10Device *device = nullptr;
    ID3D10Texture2D *render_target = nullptr;
    ID3D10Texture2D *staging = nullptr;
    ID3D10RenderTargetView *view = nullptr;
    DXGI_ADAPTER_DESC adapter_desc = {};
    D3D10_TEXTURE2D_DESC desc = {};
    D3D10_TEXTURE2D_DESC staging_desc = {};
    D3D10_MAPPED_TEXTURE2D mapped = {};
    FLOAT clear_color[4] = {1.0f, 0.0f, 0.0f, 1.0f};
    DXGI_FORMAT target_format = DXGI_FORMAT_B8G8R8A8_UNORM;
    UINT expected = 0xffff0000u;
    UINT bad_pixels = 0;
    UINT format_support = 0;
    UINT rgba_support = 0;
    UINT single_sample_quality = 0;
    UINT multi_sample_quality = 0;
    HRESULT status;
    HRESULT rgba_status;
    bool found = false;
    int result = 1;

    DeleteFileA("C:\\ProgramData\\osvgpu\\d3d10-probe.log");
    mark("start");

    status = CreateDXGIFactory(__uuidof(IDXGIFactory),
                               reinterpret_cast<void **>(&factory));
    mark("factory-created");
    if (FAILED(status))
        return fail("CreateDXGIFactory", status);

    for (UINT index = 0; ; ++index) {
        IDXGIAdapter *candidate = nullptr;
        status = factory->EnumAdapters(index, &candidate);
        if (status == DXGI_ERROR_NOT_FOUND)
            break;
        if (FAILED(status)) {
            fail("IDXGIFactory::EnumAdapters", status);
            goto cleanup;
        }
        DXGI_ADAPTER_DESC desc = {};
        status = candidate->GetDesc(&desc);
        if (SUCCEEDED(status) && desc.VendorId == 0x10de &&
            desc.DeviceId == 0x26b1) {
            adapter = candidate;
            adapter_desc = desc;
            found = true;
            break;
        }
        candidate->Release();
    }
    if (!found) {
        fprintf(stderr, "NVIDIA 10de:26b1 adapter not found\n");
        goto cleanup;
    }
    mark("adapter-found");
    wprintf(L"Adapter: %ls (LUID %08lx:%08lx)\n", adapter_desc.Description,
            adapter_desc.AdapterLuid.HighPart,
            adapter_desc.AdapterLuid.LowPart);

    status = D3D10CreateDevice(adapter, D3D10_DRIVER_TYPE_HARDWARE, nullptr,
        D3D10_CREATE_DEVICE_SINGLETHREADED |
            D3D10_CREATE_DEVICE_BGRA_SUPPORT,
        D3D10_SDK_VERSION, &device);
    mark("device-created");
    if (FAILED(status)) {
        fail("D3D10CreateDevice", status);
        goto cleanup;
    }

    status = device->CheckFormatSupport(DXGI_FORMAT_B8G8R8A8_UNORM,
                                        &format_support);
    printf("BGRA8 CheckFormatSupport: hr=0x%08lx flags=0x%08x\n",
           static_cast<unsigned long>(status), format_support);
    rgba_status = device->CheckFormatSupport(DXGI_FORMAT_R8G8B8A8_UNORM,
                                              &rgba_support);
    printf("RGBA8 CheckFormatSupport: hr=0x%08lx flags=0x%08x\n",
           static_cast<unsigned long>(rgba_status), rgba_support);
    if (FAILED(status) ||
        (format_support & D3D10_FORMAT_SUPPORT_RENDER_TARGET) == 0) {
        if (FAILED(rgba_status) ||
            (rgba_support & D3D10_FORMAT_SUPPORT_RENDER_TARGET) == 0) {
            fprintf(stderr, "neither RGBA8 format supports render targets\n");
            goto cleanup;
        }
        target_format = DXGI_FORMAT_R8G8B8A8_UNORM;
        expected = 0xff0000ffu;
    }

    status = device->CheckMultisampleQualityLevels(target_format, 1, &single_sample_quality);
    printf("SingleSampleQuality: hr=0x%08lx count=%u\n", (unsigned long)status, single_sample_quality);
    if (FAILED(status) || single_sample_quality != 1) {
        fail("CheckMultisampleQualityLevels(single sample)", status);
        goto cleanup;
    }
    status = device->CheckMultisampleQualityLevels(target_format, 2, &multi_sample_quality);
    printf("TwoSampleQuality: hr=0x%08lx count=%u\n", (unsigned long)status, multi_sample_quality);
    if (SUCCEEDED(status) && multi_sample_quality != 0) {
        fprintf(stderr, "unsupported 2x MSAA was advertised\n");
        goto cleanup;
    }

    desc.Width = load ? load_width : 64;
    desc.Height = load ? load_height : 32;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = target_format;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D10_USAGE_DEFAULT;
    desc.BindFlags = D3D10_BIND_RENDER_TARGET;
    status = device->CreateTexture2D(&desc, nullptr, &render_target);
    mark("render-target-created");
    if (FAILED(status)) {
        fail("CreateTexture2D(render target)", status);
        goto cleanup;
    }
    status = device->CreateRenderTargetView(render_target, nullptr, &view);
    mark("rtv-created");
    if (FAILED(status)) {
        fail("CreateRenderTargetView", status);
        goto cleanup;
    }
    device->OMSetRenderTargets(1, &view, nullptr);
    mark("render-target-bound");

    staging_desc = desc;
    staging_desc.Usage = D3D10_USAGE_STAGING;
    staging_desc.BindFlags = 0;
    staging_desc.CPUAccessFlags = D3D10_CPU_ACCESS_READ;
    status = device->CreateTexture2D(&staging_desc, nullptr, &staging);
    mark("staging-created");
    if (FAILED(status)) {
        fail("CreateTexture2D(staging)", status);
        goto cleanup;
    }

    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&begin);
    for (UINT frame = 0; frame < frames; ++frame) {
        bad_pixels = 0;
        clear_color[0] = (frame & 1) ? 0.0f : 1.0f;
        clear_color[1] = (frame & 1) ? 1.0f : 0.0f;
        expected = (frame & 1) ? 0xff00ff00u :
            (target_format == DXGI_FORMAT_R8G8B8A8_UNORM ? 0xff0000ffu : 0xffff0000u);
        if (frames > 1) {
            const FLOAT overwritten[4] = {0,0,1,1};
            device->ClearRenderTargetView(view, overwritten);
        }
        if (!load)
            printf("Frame=%u Clears=%u\n", frame, frames > 1 ? 2u : 1u);
        device->ClearRenderTargetView(view, clear_color);
        mark("clear-returned");
        device->CopyResource(staging, render_target);
        mark("copy-returned");
        device->Flush();
        mark("flush-returned");
        if (load && frame != 0 && frame + 1 != frames)
            continue;

        status = staging->Map(0, D3D10_MAP_READ, 0, &mapped);
        mark("map-returned");
        if (FAILED(status)) {
            fail("Map(staging)", status);
            goto cleanup;
        }
        {
            const UINT *first_row = reinterpret_cast<const UINT *>(mapped.pData);
            printf("Readback first pixels:");
            for (UINT x = 0; x < desc.Width && x < 8; ++x)
                printf(" %08x", first_row[x]);
            printf(" expected=%08x rowPitch=%u\n", expected, mapped.RowPitch);
        }
        for (UINT y = 0; y < desc.Height; ++y) {
            const UINT *row = reinterpret_cast<const UINT *>(
                static_cast<const BYTE *>(mapped.pData) +
                static_cast<SIZE_T>(y) * mapped.RowPitch);
            for (UINT x = 0; x < desc.Width; ++x) {
                if (row[x] != expected)
                    ++bad_pixels;
            }
        }
        mark("pixels-checked");
        staging->Unmap(0);
        mark("unmap-returned");
        if (bad_pixels != 0) {
            fprintf(stderr, "readback mismatch: %u/%u pixels differ\n",
                    bad_pixels, desc.Width * desc.Height);
            goto cleanup;
        }
        printf("PASS: D3D10 ClearRenderTargetView -> vGPU clear -> "
               "CopyResource -> Map; %u pixels equal 0x%08x in format %u\n",
               desc.Width * desc.Height, expected, (UINT)target_format);
    }
    QueryPerformanceCounter(&end);
    if (load && frequency.QuadPart > 0) {
        const double seconds = static_cast<double>(end.QuadPart - begin.QuadPart) /
            static_cast<double>(frequency.QuadPart);
        printf("LOAD: %ux%u frames=%u seconds=%.3f fps=%.1f megapixels_per_second=%.1f\n",
               desc.Width, desc.Height, frames, seconds, frames / seconds,
               2.0 * desc.Width * desc.Height * frames / seconds / 1e6);
    }
    result = 0;

cleanup:
    mark("cleanup-begin");
    if (staging != nullptr)
        staging->Release();
    if (view != nullptr)
        view->Release();
    if (render_target != nullptr)
        render_target->Release();
    if (device != nullptr)
        device->Release();
    if (adapter != nullptr)
        adapter->Release();
    if (factory != nullptr)
        factory->Release();
    mark("cleanup-end");
    return result;
}
