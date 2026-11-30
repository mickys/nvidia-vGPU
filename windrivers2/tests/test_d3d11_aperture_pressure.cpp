// SPDX-License-Identifier: MIT
// Aperture over-commit probe (card #81): hold more than the aperture segment
// (256 MiB) in use, in one process or across two, and record how long each
// allocation and first GPU touch takes. The aperture is the only segment with
// a nonzero commit limit, so this forces VidMm to make room.
//
// WARNING: do not run a case that uses the GPU on more than the aperture holds
// (about 192 MiB per process is known to pass) on the current driver. On
// 2026-11-30 such a run removed the device and, once, also faulted the host
// GPU (Xid 31). The host is shared. See notes/aperture-overcommit-20261130.md.
// A GPU-using case above 96 MiB (two of those at once stay at 192 MiB) is
// refused unless --allow-overcommit is given.
//
// Usage: test_d3d11_aperture_pressure [--mb N] [--chunk-mb N] [--hold S]
//        [--warp] [--slow-ms N] [--no-clear] [--allow-overcommit]
//
// One texture per chunk (BIND_RENDER_TARGET | BIND_SHADER_RESOURCE), cleared
// once so it is resident and GPU-referenced, then kept alive until the end.
// --no-clear is the control: the textures are only created, never used by the
// GPU, so the user-mode driver takes no residency reference on them.
// Exit 0: every texture created and cleared, no call slower than --slow-ms
// (default 5000). Exit 1: a call failed with a clear error (the HRESULT is
// printed). Exit 4: finished, but at least one call took longer than
// --slow-ms. Exit 2: setup failure.
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "../src/um/osvgpu_test_adapter.hpp"

// What a GPU-using run may hold without --allow-overcommit.
static const UINT safe_mb = 96;

static ID3D11Device *device;
static ID3D11DeviceContext *context;

static double now_ms(void)
{
    LARGE_INTEGER t, f;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return 1000.0 * (double)t.QuadPart / (double)f.QuadPart;
}

int main(int argc, char **argv)
{
    UINT target_mb = safe_mb, chunk_mb = 16, hold_seconds = 0, slow_ms = 5000;
    bool warp = false, use_gpu = true, allow_overcommit = false;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--warp")) warp = true;
        else if (!std::strcmp(argv[i], "--mb") && i + 1 < argc) target_mb = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--chunk-mb") && i + 1 < argc) chunk_mb = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--no-clear")) use_gpu = false;
        else if (!std::strcmp(argv[i], "--allow-overcommit")) allow_overcommit = true;
        else if (!std::strcmp(argv[i], "--hold") && i + 1 < argc) hold_seconds = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--slow-ms") && i + 1 < argc) slow_ms = std::atoi(argv[++i]);
        else return 2;
    }
    if (!target_mb || !chunk_mb || chunk_mb > 256) return 2;
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    /* Side of a square RGBA8 texture holding chunk_mb, rounded up to a
     * multiple of 64 so the size is exact. */
    UINT side = 64;
    while ((double)side * side * 4 < (double)chunk_mb * 1024 * 1024) side += 64;
    const UINT count = (UINT)((target_mb * 1048576.0) / ((double)side * side * 4) + 0.5);
    const double held_mb = count * ((double)side * side * 4) / 1048576.0;
    if (use_gpu && !warp && !allow_overcommit && held_mb > safe_mb) {
        std::printf("refused: this run would use %.1f MiB on the GPU; the limit is %u MiB. "
            "On this driver over-committing the aperture removed the device and once "
            "faulted the host GPU (notes/aperture-overcommit-20261130.md). "
            "--allow-overcommit runs it anyway.\n", held_mb, safe_mb);
        return 2;
    }

    IDXGIAdapter *adapter = nullptr;
    if (!warp) {
        IDXGIFactory *factory = nullptr;
        HRESULT status = CreateDXGIFactory(__uuidof(IDXGIFactory),
            reinterpret_cast<void **>(&factory));
        if (FAILED(status)) { std::printf("CreateDXGIFactory 0x%08lx\n", (unsigned long)status); return 2; }
        for (UINT i = 0; factory->EnumAdapters(i, &adapter) == S_OK; ++i) {
            DXGI_ADAPTER_DESC info = {};
            adapter->GetDesc(&info);
            if (info.VendorId == 0x10de && wcsstr(info.Description, L"Open Source vGPU")) break;
            adapter->Release();
            adapter = nullptr;
        }
        if (!adapter) { std::puts("Open Source vGPU adapter not found"); return 2; }
    }
    const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_10_0;
    D3D_FEATURE_LEVEL selected;
    double t0 = now_ms();
    HRESULT status = D3D11CreateDevice(adapter,
        warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_UNKNOWN, nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT, &level, 1, D3D11_SDK_VERSION, &device,
        &selected, &context);
    std::printf("D3D11CreateDevice %.1f ms hr=0x%08lx\n", now_ms() - t0, (unsigned long)status);
    if (FAILED(status)) return 2;
    if (!warp && !osvgpu_test_adapter_identity(device, adapter)) return 2;

    std::printf("texture %ux%u RGBA8 = %.1f MiB, target %u MiB\n", side, side,
        (double)side * side * 4 / 1048576.0, target_mb);

    std::vector<ID3D11Texture2D *> textures;
    std::vector<ID3D11RenderTargetView *> views;
    UINT stalls = 0;
    double worst = 0;
    const char *worst_step = "";
    for (UINT i = 0; i < count; ++i) {
        D3D11_TEXTURE2D_DESC desc = {};
        desc.Width = side;
        desc.Height = side;
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        double start = now_ms();
        ID3D11Texture2D *texture = nullptr;
        status = device->CreateTexture2D(&desc, nullptr, &texture);
        double created = now_ms();
        if (FAILED(status)) {
            std::printf("CreateTexture2D[%u] FAILED hr=0x%08lx after %.1f ms (clear error)\n",
                i, (unsigned long)status, created - start);
            return 1;
        }
        ID3D11RenderTargetView *view = nullptr;
        status = device->CreateRenderTargetView(texture, nullptr, &view);
        if (FAILED(status)) {
            std::printf("CreateRenderTargetView[%u] FAILED hr=0x%08lx\n", i, (unsigned long)status);
            return 1;
        }
        const float colour[4] = {0.25f, 0.5f, 0.75f, 1.0f};
        if (use_gpu) {
            context->ClearRenderTargetView(view, colour);
            context->Flush();
        }
        double cleared = now_ms();
        double step = cleared - start;
        if (step > worst) { worst = step; worst_step = "create+clear"; }
        if (step > slow_ms) ++stalls;
        std::printf("tex[%3u] %5.0f MiB  create %.1f ms  clear %.1f ms%s\n", i,
            (i + 1) * ((double)side * side * 4) / 1048576.0, created - start,
            cleared - created, step > slow_ms ? "  STALL" : "");
        textures.push_back(texture);
        views.push_back(view);
        if (FAILED(device->GetDeviceRemovedReason())) {
            std::printf("device removed during tex[%u]: 0x%08lx\n", i,
                (unsigned long)device->GetDeviceRemovedReason());
            return 1;
        }
    }
    if (hold_seconds) {
        std::printf("holding %u s with %u textures live\n", hold_seconds, (UINT)textures.size());
        double end = now_ms() + 1000.0 * hold_seconds;
        while (now_ms() < end) {
            const float colour[4] = {0.75f, 0.5f, 0.25f, 1.0f};
            /* Touch every texture so none can stay evicted while held. */
            for (UINT i = 0; use_gpu && i < views.size(); ++i) {
                double start = now_ms();
                context->ClearRenderTargetView(views[i], colour);
                context->Flush();
                double step = now_ms() - start;
                if (step > worst) { worst = step; worst_step = "hold-clear"; }
                if (step > slow_ms) { ++stalls; std::printf("hold-clear tex[%u] %.1f ms STALL\n", i, step); }
            }
            if (!use_gpu) Sleep(100);
            if (FAILED(device->GetDeviceRemovedReason())) {
                std::printf("device removed during hold: 0x%08lx\n",
                    (unsigned long)device->GetDeviceRemovedReason());
                return 1;
            }
        }
    }
    std::printf("summary: %u textures, %.0f MiB held, worst %s %.1f ms, stalls %u\n",
        (UINT)textures.size(), textures.size() * ((double)side * side * 4) / 1048576.0,
        worst_step, worst, stalls);
    std::printf("%s\n", stalls ? "STALLS OBSERVED" : "NO STALL");
    return stalls ? 4 : 0;
}
