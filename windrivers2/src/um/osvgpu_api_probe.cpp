// One graphics API per invocation, bound to the OSVGPU adapter (10de:26b1).
// The primary mode makes that adapter's output the primary display.
// Each mode creates a device, clears a 64x64 target to a known colour, reads
// the pixels back and reports which user-mode driver modules were loaded.
#include <windows.h>
#include <d3d9.h>
#include <d3d10.h>
#ifndef OSVGPU_WOW64_PROBE
#include <d3d11.h>
#include <d3d12.h>
#include <GL/gl.h>
#endif
#include <dxgi.h>
#include <stdio.h>
#include <stdint.h>
#include <wchar.h>
#include <string.h>
#ifndef OSVGPU_WOW64_PROBE
#include "osvgpu_d3d9_colorfill_pixels.hpp"
#endif

#ifdef OSVGPU_WOW64_PROBE
#include "osvgpu_module_identity.hpp"
#include "osvgpu_test_adapter.hpp"
#include "osvgpu_wow64_draw_receipt.h"
#endif

namespace {
const UINT vendor_id = 0x10de, device_id = 0x26b1, extent = 64;

void modules()
{
    static const wchar_t *const names[] = {
        L"osvgpu-wddm-umd.dll", L"osvgpu-gl-icd.dll", L"d3d10warp.dll",
        L"d3d9on12.dll", L"d3d12core.dll", L"opengl32.dll", L"openglon12.dll",
    };
    printf("Modules:");
    for (const wchar_t *name : names)
        if (GetModuleHandleW(name) != nullptr)
            printf(" %ls", name);
    printf("\n");
}

int verdict(const char *api, bool pass, const char *detail)
{
    modules();
    printf("API=%s Result=%s %s\n", api, pass ? "PASS" : "FAIL", detail);
    return pass ? 0 : 1;
}

// The first output of the OSVGPU adapter, so windows land on its display.
bool find_adapter(IDXGIAdapter **adapter, RECT *desktop, wchar_t *device_name
#ifdef OSVGPU_WOW64_PROBE
                  , const wchar_t *expected_luid
#endif
)
{
    IDXGIFactory *factory = nullptr;
    if (FAILED(CreateDXGIFactory(__uuidof(IDXGIFactory), reinterpret_cast<void **>(&factory))))
        return false;
    bool found = false;
    for (UINT index = 0; !found; ++index) {
        IDXGIAdapter *candidate = nullptr;
        if (factory->EnumAdapters(index, &candidate) != S_OK)
            break;
        DXGI_ADAPTER_DESC desc = {};
        if (SUCCEEDED(candidate->GetDesc(&desc)) && desc.VendorId == vendor_id &&
            desc.DeviceId == device_id) {
#ifdef OSVGPU_WOW64_PROBE
            wchar_t luid[18]{};
            swprintf(luid, ARRAYSIZE(luid), L"%08lx:%08lx",
                     static_cast<unsigned long>(desc.AdapterLuid.HighPart), desc.AdapterLuid.LowPart);
            printf("DXGICandidate LUID=%ls\n", luid);
            if (_wcsicmp(luid, expected_luid) != 0) {
                candidate->Release();
                continue;
            }
#endif
            IDXGIOutput *output = nullptr;
            SetRect(desktop, 0, 0, 0, 0);
            device_name[0] = 0;
            if (candidate->EnumOutputs(0, &output) == S_OK) {
                DXGI_OUTPUT_DESC out = {};
                if (SUCCEEDED(output->GetDesc(&out))) {
                    *desktop = out.DesktopCoordinates;
                    wcsncpy(device_name, out.DeviceName, 31);
                    device_name[31] = 0;
                }
                output->Release();
            }
            printf("Adapter=\"%ls\" Output=\"%ls\" Rect=%ld,%ld,%ld,%ld\n", desc.Description,
                   device_name, desktop->left, desktop->top, desktop->right, desktop->bottom);
            *adapter = candidate;
            found = true;
        } else {
            candidate->Release();
        }
    }
    factory->Release();
    return found;
}

HWND make_window(const RECT &desktop)
{
    WNDCLASSW cls = {};
    cls.style = CS_OWNDC;
    cls.lpfnWndProc = DefWindowProcW;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpszClassName = L"OsvgpuApiProbe";
    RegisterClassW(&cls);
    HWND window = CreateWindowExW(WS_EX_TOPMOST, cls.lpszClassName, L"osvgpu api probe",
        WS_POPUP | WS_VISIBLE, desktop.left + 32, desktop.top + 32, extent, extent,
        nullptr, nullptr, cls.hInstance, nullptr);
    if (window != nullptr) {
        ShowWindow(window, SW_SHOW);
        UpdateWindow(window);
    }
    return window;
}

#ifdef OSVGPU_WOW64_PROBE
const wchar_t umd_name[] = L"osvgpu-wddm-umd32.dll";
const wchar_t compiler_name[] = L"osvgpu-shader-compil32.dll";

bool loaded_as(const wchar_t *name, const osvgpu_module_identity &identity)
{
    const bool matched = identity.is_mapped_as(GetModuleHandleW(name));
    printf("LoadedIdentity=%ls Result=%s\n", name, matched ? "PASS" : "FAIL");
    return matched;
}

bool fallback_loaded()
{
    const wchar_t *names[] = {L"d3d10warp.dll", L"d3d9on12.dll", L"d3d11on12.dll"};
    for (const wchar_t *name : names) {
        if (GetModuleHandleW(name)) {
            printf("Fallback=%ls\n", name);
            return true;
        }
    }
    return false;
}
#endif

#ifndef OSVGPU_WOW64_PROBE
/* Clears the back buffer to three colours and reads each one back, without
 * presenting. Every step is flushed, so a crash cannot hide an earlier one.
 * The X byte of the read pixels is undefined and is not compared. */
bool d3d9_readback(IDirect3DDevice9 *device, char (&detail)[256])
{
    const D3DCOLOR colors[] = {0xffff0000u, 0xff123456u, 0xff00c8ffu};
    const auto step = [](const char *name, HRESULT result) {
        printf("D3D9Step %s=0x%08lx\n", name, static_cast<unsigned long>(result));
        fflush(stdout);
        return result;
    };
    IDirect3DSurface9 *target = nullptr, *copy = nullptr;
    HRESULT status = step("GetRenderTarget", device->GetRenderTarget(0, &target));
    if (SUCCEEDED(status))
        status = step("CreateOffscreenPlainSurface",
            device->CreateOffscreenPlainSurface(extent, extent, D3DFMT_X8R8G8B8,
                D3DPOOL_SYSTEMMEM, &copy, nullptr));
    UINT exact = 0, bad_total = 0;
    for (const D3DCOLOR color : colors) {
        if (SUCCEEDED(status))
            status = step("Clear",
                device->Clear(0, nullptr, D3DCLEAR_TARGET, color, 1.0f, 0));
        if (SUCCEEDED(status))
            status = step("GetRenderTargetData", device->GetRenderTargetData(target, copy));
        D3DLOCKED_RECT lock = {};
        if (SUCCEEDED(status))
            status = step("LockRect", copy->LockRect(&lock, nullptr, D3DLOCK_READONLY));
        if (FAILED(status))
            break;
        UINT bad = 0;
        for (UINT y = 0; y < extent; ++y) {
            const DWORD *row = reinterpret_cast<const DWORD *>(
                static_cast<const BYTE *>(lock.pBits) + y * lock.Pitch);
            for (UINT x = 0; x < extent; ++x)
                bad += (row[x] & 0x00ffffffu) != (color & 0x00ffffffu);
        }
        printf("D3D9Readback color=0x%08lx first=0x%08lx bad=%u\n",
               static_cast<unsigned long>(color),
               static_cast<unsigned long>(*static_cast<const DWORD *>(lock.pBits)), bad);
        fflush(stdout);
        status = step("UnlockRect", copy->UnlockRect());
        bad_total += bad;
        exact += bad == 0;
    }
    snprintf(detail, sizeof(detail), "status=0x%08lx exact colours=%u/%u bad pixels=%u",
             static_cast<unsigned long>(status), exact,
             static_cast<UINT>(_countof(colors)), bad_total);
    if (copy != nullptr) copy->Release();
    if (target != nullptr) target->Release();
    return SUCCEEDED(status) && exact == _countof(colors);
}

/* Draws one red triangle of pre-transformed vertices on black and compares
 * every pixel with Direct3D 9's rule: a pixel is covered when its integer
 * coordinate is inside, with the top and left edges included. */
bool d3d9_draw(IDirect3DDevice9 *device, char (&detail)[256])
{
    struct vertex { float x, y, z, rhw; D3DCOLOR color; };
    const vertex triangle[] = {
        {8.0f, 8.0f, 0.5f, 1.0f, 0xffff0000u},
        {56.0f, 8.0f, 0.5f, 1.0f, 0xffff0000u},
        {8.0f, 56.0f, 0.5f, 1.0f, 0xffff0000u},
    };
    const auto step = [](const char *name, HRESULT result) {
        printf("D3D9Step %s=0x%08lx\n", name, static_cast<unsigned long>(result));
        fflush(stdout);
        return result;
    };
    IDirect3DSurface9 *target = nullptr, *copy = nullptr;
    HRESULT status = step("GetRenderTarget", device->GetRenderTarget(0, &target));
    if (SUCCEEDED(status))
        status = step("CreateOffscreenPlainSurface",
            device->CreateOffscreenPlainSurface(extent, extent, D3DFMT_X8R8G8B8,
                D3DPOOL_SYSTEMMEM, &copy, nullptr));
    if (SUCCEEDED(status))
        status = step("Clear",
            device->Clear(0, nullptr, D3DCLEAR_TARGET, 0xff000000u, 1.0f, 0));
    if (SUCCEEDED(status))
        status = step("SetRenderState lighting",
            device->SetRenderState(D3DRS_LIGHTING, FALSE));
    if (SUCCEEDED(status))
        status = step("SetRenderState cull",
            device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE));
    if (SUCCEEDED(status))
        status = step("SetRenderState z", device->SetRenderState(D3DRS_ZENABLE, FALSE));
    if (SUCCEEDED(status))
        status = step("SetFVF", device->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE));
    if (SUCCEEDED(status))
        status = step("BeginScene", device->BeginScene());
    if (SUCCEEDED(status))
        status = step("DrawPrimitiveUP",
            device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1, triangle, sizeof(vertex)));
    if (SUCCEEDED(status))
        status = step("EndScene", device->EndScene());
    if (SUCCEEDED(status))
        status = step("GetRenderTargetData", device->GetRenderTargetData(target, copy));
    D3DLOCKED_RECT lock = {};
    if (SUCCEEDED(status))
        status = step("LockRect", copy->LockRect(&lock, nullptr, D3DLOCK_READONLY));
    UINT red = 0, bad = extent * extent;
    if (SUCCEEDED(status)) {
        bad = 0;
        for (UINT y = 0; y < extent; ++y) {
            const DWORD *row = reinterpret_cast<const DWORD *>(
                static_cast<const BYTE *>(lock.pBits) + y * lock.Pitch);
            for (UINT x = 0; x < extent; ++x) {
                const DWORD want = x >= 8 && y >= 8 && x + y < 64 ? 0x00ff0000u : 0u;
                bad += (row[x] & 0x00ffffffu) != want;
                red += (row[x] & 0x00ffffffu) == 0x00ff0000u;
            }
        }
        copy->UnlockRect();
    }
    snprintf(detail, sizeof(detail), "status=0x%08lx red pixels=%u/1176 wrong pixels=%u",
             static_cast<unsigned long>(status), red, bad);
    if (copy != nullptr) copy->Release();
    if (target != nullptr) target->Release();
    return SUCCEEDED(status) && bad == 0;
}

/* Two indexed draws that together fill a square split along its diagonal: red
 * above it, green on and below it (Direct3D 9's top-left rule). The first uses
 * a vertex buffer and a 16-bit index buffer with a base vertex and a start
 * index; the second DrawIndexedPrimitiveUP with 32-bit indices. Unused
 * vertices and indices are wrong on purpose. */
bool d3d9_draw_indexed(IDirect3DDevice9 *device, char (&detail)[256])
{
    struct vertex { float x, y, z, rhw; D3DCOLOR color; };
    const D3DCOLOR red = 0xffff0000u, green = 0xff00ff00u, blue = 0xff0000ffu;
    const vertex stray = {0.0f, 0.0f, 0.5f, 1.0f, blue};
    /* Corners of the two triangles, behind two vertices the base skips. */
    const vertex corners[] = {
        stray, stray,
        {8.0f, 8.0f, 0.5f, 1.0f, red}, {56.0f, 8.0f, 0.5f, 1.0f, red},
        {8.0f, 56.0f, 0.5f, 1.0f, red}, stray,
        {56.0f, 8.0f, 0.5f, 1.0f, green}, {56.0f, 56.0f, 0.5f, 1.0f, green},
        {8.0f, 56.0f, 0.5f, 1.0f, green},
    };
    /* Relative to base vertex 2; the first three are skipped by StartIndex. */
    const WORD indices16[] = {3, 3, 3, 0, 1, 2, 4, 5, 6};
    const DWORD indices32[] = {2, 3, 4, 6, 7, 8};
    const auto step = [](const char *name, HRESULT result) {
        printf("D3D9Step %s=0x%08lx\n", name, static_cast<unsigned long>(result));
        fflush(stdout);
        return result;
    };
    IDirect3DSurface9 *target = nullptr, *copy = nullptr;
    IDirect3DVertexBuffer9 *vertices = nullptr;
    IDirect3DIndexBuffer9 *indices = nullptr;
    HRESULT status = step("GetRenderTarget", device->GetRenderTarget(0, &target));
    if (SUCCEEDED(status))
        status = step("CreateOffscreenPlainSurface",
            device->CreateOffscreenPlainSurface(extent, extent, D3DFMT_X8R8G8B8,
                D3DPOOL_SYSTEMMEM, &copy, nullptr));
    if (SUCCEEDED(status))
        status = step("CreateVertexBuffer", device->CreateVertexBuffer(sizeof(corners),
            D3DUSAGE_WRITEONLY, D3DFVF_XYZRHW | D3DFVF_DIFFUSE, D3DPOOL_DEFAULT, &vertices,
            nullptr));
    if (SUCCEEDED(status))
        status = step("CreateIndexBuffer", device->CreateIndexBuffer(sizeof(indices16),
            D3DUSAGE_WRITEONLY, D3DFMT_INDEX16, D3DPOOL_DEFAULT, &indices, nullptr));
    void *data = nullptr;
    if (SUCCEEDED(status) && SUCCEEDED(status = step("LockVertices",
            vertices->Lock(0, 0, &data, 0)))) {
        memcpy(data, corners, sizeof(corners));
        status = step("UnlockVertices", vertices->Unlock());
    }
    if (SUCCEEDED(status) && SUCCEEDED(status = step("LockIndices",
            indices->Lock(0, 0, &data, 0)))) {
        memcpy(data, indices16, sizeof(indices16));
        status = step("UnlockIndices", indices->Unlock());
    }
    if (SUCCEEDED(status))
        status = step("SetRenderState lighting",
            device->SetRenderState(D3DRS_LIGHTING, FALSE));
    if (SUCCEEDED(status))
        status = step("SetRenderState cull",
            device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE));
    if (SUCCEEDED(status))
        status = step("SetRenderState z", device->SetRenderState(D3DRS_ZENABLE, FALSE));
    if (SUCCEEDED(status))
        status = step("SetFVF", device->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE));
    UINT passed = 0;
    for (UINT pass = 0; pass < 2 && SUCCEEDED(status); ++pass) {
        status = step("Clear",
            device->Clear(0, nullptr, D3DCLEAR_TARGET, 0xff000000u, 1.0f, 0));
        if (SUCCEEDED(status))
            status = step("BeginScene", device->BeginScene());
        if (pass == 0) {
            if (SUCCEEDED(status))
                status = step("SetStreamSource",
                    device->SetStreamSource(0, vertices, 0, sizeof(vertex)));
            if (SUCCEEDED(status))
                status = step("SetIndices", device->SetIndices(indices));
            if (SUCCEEDED(status))
                status = step("DrawIndexedPrimitive", device->DrawIndexedPrimitive(
                    D3DPT_TRIANGLELIST, 2, 0, 7, 3, 2));
        } else if (SUCCEEDED(status)) {
            status = step("DrawIndexedPrimitiveUP", device->DrawIndexedPrimitiveUP(
                D3DPT_TRIANGLELIST, 2, 7, 2, indices32, D3DFMT_INDEX32, corners,
                sizeof(vertex)));
        }
        if (SUCCEEDED(status))
            status = step("EndScene", device->EndScene());
        if (SUCCEEDED(status))
            status = step("GetRenderTargetData", device->GetRenderTargetData(target, copy));
        D3DLOCKED_RECT lock = {};
        if (SUCCEEDED(status))
            status = step("LockRect", copy->LockRect(&lock, nullptr, D3DLOCK_READONLY));
        if (FAILED(status))
            break;
        UINT reds = 0, greens = 0, bad = 0;
        for (UINT y = 0; y < extent; ++y) {
            const DWORD *row = reinterpret_cast<const DWORD *>(
                static_cast<const BYTE *>(lock.pBits) + y * lock.Pitch);
            for (UINT x = 0; x < extent; ++x) {
                const bool inside = x >= 8 && y >= 8 && x < 56 && y < 56;
                const DWORD want = !inside ? 0u : x + y < 64 ? 0x00ff0000u : 0x0000ff00u;
                const DWORD got = row[x] & 0x00ffffffu;
                bad += got != want;
                reds += got == 0x00ff0000u;
                greens += got == 0x0000ff00u;
            }
        }
        printf("D3D9Indexed pass=%s red=%u/1176 green=%u/1128 wrong=%u\n",
               pass ? "UP32" : "buffers16", reds, greens, bad);
        fflush(stdout);
        passed += bad == 0;
        status = step("UnlockRect", copy->UnlockRect());
    }
    snprintf(detail, sizeof(detail), "status=0x%08lx exact indexed draws=%u/2",
             static_cast<unsigned long>(status), passed);
    if (indices != nullptr) indices->Release();
    if (vertices != nullptr) vertices->Release();
    if (copy != nullptr) copy->Release();
    if (target != nullptr) target->Release();
    return SUCCEEDED(status) && passed == 2;
}

/* Blended squares over a cleared target, one case per Direct3D 9 rule. Inside,
 * every channel must be within one step of the expected value; outside, the
 * clear colour. The alpha of an X8R8G8B8 target is not compared. */
bool d3d9_draw_blended(IDirect3DDevice9 *device, char (&detail)[256])
{
    struct vertex { float x, y, z, rhw; D3DCOLOR color; };
    struct blend_case {
        const char *name;
        D3DFORMAT format;
        D3DCOLOR clear, color;
        DWORD source, destination, operation;
        DWORD alpha_source, alpha_destination; /* 0: no separate alpha */
        D3DCOLOR factor;
        D3DCOLOR expected;
    };
    static const blend_case cases[] = {
        {"srcalpha", D3DFMT_X8R8G8B8, 0xff285078, 0x40c86400,
         D3DBLEND_SRCALPHA, D3DBLEND_INVSRCALPHA, D3DBLENDOP_ADD, 0, 0, 0, 0x0050555a},
        {"additive", D3DFMT_X8R8G8B8, 0xff285078, 0xfff064c8,
         D3DBLEND_ONE, D3DBLEND_ONE, D3DBLENDOP_ADD, 0, 0, 0, 0x00ffb4ff},
        {"revsubtract", D3DFMT_X8R8G8B8, 0xffc8b4a0, 0xff323c46,
         D3DBLEND_ONE, D3DBLEND_ONE, D3DBLENDOP_REVSUBTRACT, 0, 0, 0, 0x0096785a},
        {"factor", D3DFMT_X8R8G8B8, 0xff285078, 0xffffffff,
         D3DBLEND_BLENDFACTOR, D3DBLEND_ZERO, D3DBLENDOP_ADD, 0, 0, 0xff336699, 0x00336699},
        /* The X8 target is cleared with alpha 0 and must read as 1. */
        {"x8-destalpha", D3DFMT_X8R8G8B8, 0x00285078, 0xffc86432,
         D3DBLEND_DESTALPHA, D3DBLEND_ZERO, D3DBLENDOP_ADD, 0, 0, 0, 0x00c86432},
        {"a8-destalpha", D3DFMT_A8R8G8B8, 0x00285078, 0xffc86432,
         D3DBLEND_DESTALPHA, D3DBLEND_ONE, D3DBLENDOP_ADD, 0, 0, 0, 0x00285078},
        {"a8-separate", D3DFMT_A8R8G8B8, 0x20285078, 0x40c86400,
         D3DBLEND_SRCALPHA, D3DBLEND_INVSRCALPHA, D3DBLENDOP_ADD,
         D3DBLEND_ONE, D3DBLEND_ONE, 0, 0x6050555a},
    };
    const auto step = [](const char *name, HRESULT result) {
        if (FAILED(result)) {
            printf("D3D9Step %s=0x%08lx\n", name, static_cast<unsigned long>(result));
            fflush(stdout);
        }
        return result;
    };
    IDirect3DSurface9 *back = nullptr;
    HRESULT status = step("GetRenderTarget", device->GetRenderTarget(0, &back));
    if (SUCCEEDED(status)) {
        device->SetRenderState(D3DRS_LIGHTING, FALSE);
        device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
        device->SetRenderState(D3DRS_ZENABLE, FALSE);
        status = step("SetFVF", device->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE));
    }
    UINT passed = 0, ran = 0;
    for (const blend_case &test : cases) {
        if (FAILED(status))
            break;
        ++ran;
        IDirect3DSurface9 *target = nullptr, *copy = nullptr;
        if (test.format == D3DFMT_X8R8G8B8) {
            target = back;
            target->AddRef();
        } else {
            status = step("CreateRenderTarget", device->CreateRenderTarget(extent, extent,
                test.format, D3DMULTISAMPLE_NONE, 0, FALSE, &target, nullptr));
        }
        /* The back buffer is the render target a new device starts with. */
        if (SUCCEEDED(status) && target != back)
            status = step("SetRenderTarget", device->SetRenderTarget(0, target));
        if (SUCCEEDED(status))
            status = step("CreateOffscreenPlainSurface",
                device->CreateOffscreenPlainSurface(extent, extent, test.format,
                    D3DPOOL_SYSTEMMEM, &copy, nullptr));
        if (SUCCEEDED(status))
            status = step("Clear",
                device->Clear(0, nullptr, D3DCLEAR_TARGET, test.clear, 1.0f, 0));
        if (SUCCEEDED(status)) {
            device->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
            device->SetRenderState(D3DRS_SRCBLEND, test.source);
            device->SetRenderState(D3DRS_DESTBLEND, test.destination);
            device->SetRenderState(D3DRS_BLENDOP, test.operation);
            device->SetRenderState(D3DRS_BLENDFACTOR, test.factor);
            device->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, test.alpha_source != 0);
            if (test.alpha_source != 0) {
                device->SetRenderState(D3DRS_SRCBLENDALPHA, test.alpha_source);
                device->SetRenderState(D3DRS_DESTBLENDALPHA, test.alpha_destination);
                device->SetRenderState(D3DRS_BLENDOPALPHA, D3DBLENDOP_ADD);
            }
            status = step("BeginScene", device->BeginScene());
        }
        if (SUCCEEDED(status)) {
            const D3DCOLOR color = test.color;
            const vertex square[] = {
                {8.0f, 8.0f, 0.5f, 1.0f, color}, {56.0f, 8.0f, 0.5f, 1.0f, color},
                {8.0f, 56.0f, 0.5f, 1.0f, color}, {56.0f, 56.0f, 0.5f, 1.0f, color},
            };
            status = step("DrawPrimitiveUP", device->DrawPrimitiveUP(
                D3DPT_TRIANGLESTRIP, 2, square, sizeof(vertex)));
        }
        if (SUCCEEDED(status))
            status = step("EndScene", device->EndScene());
        if (SUCCEEDED(status))
            status = step("GetRenderTargetData", device->GetRenderTargetData(target, copy));
        D3DLOCKED_RECT lock = {};
        if (SUCCEEDED(status))
            status = step("LockRect", copy->LockRect(&lock, nullptr, D3DLOCK_READONLY));
        if (SUCCEEDED(status)) {
            const UINT channels = test.format == D3DFMT_A8R8G8B8 ? 4 : 3;
            UINT bad = 0;
            DWORD middle = 0;
            for (UINT y = 0; y < extent; ++y) {
                const DWORD *row = reinterpret_cast<const DWORD *>(
                    static_cast<const BYTE *>(lock.pBits) + y * lock.Pitch);
                for (UINT x = 0; x < extent; ++x) {
                    const bool inside = x >= 8 && y >= 8 && x < 56 && y < 56;
                    const DWORD want = inside ? test.expected : test.clear;
                    for (UINT c = 0; c < channels; ++c) {
                        const int delta = static_cast<int>((row[x] >> (8 * c)) & 0xff) -
                            static_cast<int>((want >> (8 * c)) & 0xff);
                        if (delta < (inside ? -1 : 0) || delta > (inside ? 1 : 0)) {
                            ++bad;
                            break;
                        }
                    }
                    if (x == 32 && y == 32) middle = row[x];
                }
            }
            printf("D3D9Blend case=%s expected=0x%08lx middle=0x%08lx wrong=%u\n",
                   test.name, static_cast<unsigned long>(test.expected),
                   static_cast<unsigned long>(middle), bad);
            fflush(stdout);
            passed += bad == 0;
            status = step("UnlockRect", copy->UnlockRect());
        }
        if (copy != nullptr) copy->Release();
        if (target != nullptr) {
            if (target != back)
                device->SetRenderTarget(0, back);
            target->Release();
        }
    }
    const UINT wanted = static_cast<UINT>(sizeof(cases) / sizeof(cases[0]));
    snprintf(detail, sizeof(detail), "status=0x%08lx blend cases passed=%u/%u (ran %u)",
             static_cast<unsigned long>(status), passed, wanted, ran);
    if (back != nullptr) back->Release();
    return SUCCEEDED(status) && passed == wanted;
}

/* Points and one-pixel lines. The expected pixels are what Windows' WARP
 * rasterizer draws for the same calls (run with OSVGPU_PROBE_WARP=1). Every
 * pixel is compared; a failing case prints the runs it drew. */
bool d3d9_draw_lines(IDirect3DDevice9 *device, char (&detail)[256])
{
    struct vertex { float x, y, z, rhw; D3DCOLOR color; };
    const auto at = [](float x, float y, float z = 0.5f) {
        return vertex{x, y, z, 1.0f, 0xffff0000u};
    };
    struct line_case {
        const char *name;
        D3DPRIMITIVETYPE type;
        UINT primitives;
        BOOL last_pixel;
        vertex corners[8];
        float depth_clear; /* 0: no depth buffer */
    };
    const line_case cases[] = {
        {"points", D3DPT_POINTLIST, 5, TRUE,
         {at(10, 10), at(20, 10), at(30, 17), at(11, 40), at(63, 63)}, 0.0f},
        {"axis-lines", D3DPT_LINELIST, 2, TRUE,
         {at(8, 12), at(40, 12), at(50, 8), at(50, 40)}, 0.0f},
        {"diagonals", D3DPT_LINELIST, 2, TRUE,
         {at(8, 8), at(40, 40), at(56, 20), at(24, 52)}, 0.0f},
        {"strip-outline", D3DPT_LINESTRIP, 4, TRUE,
         {at(8, 20), at(40, 20), at(40, 44), at(8, 44), at(8, 20)}, 0.0f},
        {"last-pixel-off", D3DPT_LINELIST, 2, FALSE,
         {at(8, 12), at(40, 12), at(50, 8), at(50, 40)}, 0.0f},
        /* Against a depth buffer cleared to 0.75, only the nearer line shows. */
        {"depth", D3DPT_LINELIST, 2, TRUE,
         {at(8, 12), at(40, 12), at(50, 8, 0.9f), at(50, 40, 0.9f)}, 0.75f},
    };
    const auto expected = [](UINT test, int x, int y) {
        switch (test) {
        case 0:
            return (x == 10 && y == 10) || (x == 20 && y == 10) || (x == 30 && y == 17) ||
                (x == 11 && y == 40) || (x == 63 && y == 63);
        case 1:
        case 4:
            return (y == 12 && x >= 8 && x < 40) || (x == 50 && y >= 8 && y < 40);
        case 2:
            return (x == y && x >= 8 && x < 40) ||
                (x + y == 76 && y >= 20 && y < 52);
        case 5:
            return y == 12 && x >= 8 && x < 40;
        default:
            return (x >= 8 && x <= 40 && (y == 20 || y == 44)) ||
                (y >= 20 && y <= 44 && (x == 8 || x == 40));
        }
    };
    const auto step = [](const char *name, HRESULT result) {
        if (FAILED(result)) {
            printf("D3D9Step %s=0x%08lx\n", name, static_cast<unsigned long>(result));
            fflush(stdout);
        }
        return result;
    };
    IDirect3DSurface9 *back = nullptr, *copy = nullptr, *depth = nullptr;
    HRESULT status = step("GetRenderTarget", device->GetRenderTarget(0, &back));
    if (SUCCEEDED(status))
        status = step("CreateOffscreenPlainSurface",
            device->CreateOffscreenPlainSurface(extent, extent, D3DFMT_X8R8G8B8,
                D3DPOOL_SYSTEMMEM, &copy, nullptr));
    if (SUCCEEDED(status))
        status = step("CreateDepthStencilSurface", device->CreateDepthStencilSurface(
            extent, extent, D3DFMT_D24S8, D3DMULTISAMPLE_NONE, 0, TRUE, &depth, nullptr));
    if (SUCCEEDED(status)) {
        device->SetRenderState(D3DRS_LIGHTING, FALSE);
        device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
        status = step("SetFVF", device->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE));
    }
    const UINT wanted = static_cast<UINT>(sizeof(cases) / sizeof(cases[0]));
    UINT passed = 0, ran = 0;
    for (UINT test = 0; test < wanted && SUCCEEDED(status); ++test) {
        const line_case &c = cases[test];
        ++ran;
        const bool tested = c.depth_clear != 0.0f;
        status = step("SetDepthStencilSurface",
            device->SetDepthStencilSurface(tested ? depth : nullptr));
        device->SetRenderState(D3DRS_ZENABLE, tested);
        device->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
        if (SUCCEEDED(status))
            status = step("Clear", device->Clear(0, nullptr,
                D3DCLEAR_TARGET | (tested ? D3DCLEAR_ZBUFFER : 0), 0xff000000u,
                c.depth_clear, 0));
        if (SUCCEEDED(status))
            status = step("SetRenderState lastpixel",
                device->SetRenderState(D3DRS_LASTPIXEL, c.last_pixel));
        if (SUCCEEDED(status))
            status = step("BeginScene", device->BeginScene());
        if (SUCCEEDED(status))
            status = step("DrawPrimitiveUP", device->DrawPrimitiveUP(
                c.type, c.primitives, c.corners, sizeof(vertex)));
        if (SUCCEEDED(status))
            status = step("EndScene", device->EndScene());
        if (SUCCEEDED(status))
            status = step("GetRenderTargetData", device->GetRenderTargetData(back, copy));
        D3DLOCKED_RECT lock = {};
        if (SUCCEEDED(status))
            status = step("LockRect", copy->LockRect(&lock, nullptr, D3DLOCK_READONLY));
        if (FAILED(status))
            break;
        UINT lit = 0, bad = 0;
        for (UINT y = 0; y < extent; ++y) {
            const DWORD *row = reinterpret_cast<const DWORD *>(
                static_cast<const BYTE *>(lock.pBits) + y * lock.Pitch);
            for (UINT x = 0; x < extent; ++x) {
                const bool drawn = (row[x] & 0x00ffffffu) != 0;
                lit += drawn;
                bad += (row[x] & 0x00ffffffu) !=
                    (expected(test, static_cast<int>(x), static_cast<int>(y)) ?
                        0x00ff0000u : 0u);
            }
        }
        printf("D3D9Lines case=%s lit=%u wrong=%u\n", c.name, lit, bad);
        if (bad != 0) {
            UINT runs = 0;
            for (UINT y = 0; y < extent && runs < 60; ++y) {
                const DWORD *row = reinterpret_cast<const DWORD *>(
                    static_cast<const BYTE *>(lock.pBits) + y * lock.Pitch);
                for (UINT x = 0; x < extent && runs < 60;) {
                    if ((row[x] & 0x00ffffffu) == 0) { ++x; continue; }
                    UINT end = x;
                    while (end < extent && (row[end] & 0x00ffffffu) != 0) ++end;
                    printf("  y=%u x=%u..%u\n", y, x, end - 1);
                    ++runs;
                    x = end;
                }
            }
        }
        fflush(stdout);
        passed += bad == 0;
        status = step("UnlockRect", copy->UnlockRect());
    }
    snprintf(detail, sizeof(detail), "status=0x%08lx line cases passed=%u/%u (ran %u)",
             static_cast<unsigned long>(status), passed, wanted, ran);
    device->SetDepthStencilSurface(nullptr);
    if (depth != nullptr) depth->Release();
    if (copy != nullptr) copy->Release();
    if (back != nullptr) back->Release();
    return SUCCEEDED(status) && passed == wanted;
}

/* Two overlapping squares, A (8..40) and B (24..56), write the stencil buffer;
 * full-target quads drawn through it, or B itself, show the result. Each case
 * clears colour to black, depth to 1 and the stencil to a value of its own.
 * Every pixel is compared. */
bool d3d9_draw_stencil(IDirect3DDevice9 *device, char (&detail)[256])
{
    struct vertex { float x, y, z, rhw; D3DCOLOR color; };
    const D3DCOLOR red = 0xffff0000u, green = 0xff00ff00u;
    const auto step = [](const char *name, HRESULT result) {
        if (FAILED(result)) {
            printf("D3D9Step %s=0x%08lx\n", name, static_cast<unsigned long>(result));
            fflush(stdout);
        }
        return result;
    };
    IDirect3DSurface9 *back = nullptr, *depth = nullptr, *copy = nullptr;
    HRESULT status = step("GetRenderTarget", device->GetRenderTarget(0, &back));
    if (SUCCEEDED(status))
        status = step("CreateDepthStencilSurface", device->CreateDepthStencilSurface(
            extent, extent, D3DFMT_D24S8, D3DMULTISAMPLE_NONE, 0, TRUE, &depth, nullptr));
    if (SUCCEEDED(status))
        status = step("SetDepthStencilSurface", device->SetDepthStencilSurface(depth));
    if (SUCCEEDED(status))
        status = step("CreateOffscreenPlainSurface",
            device->CreateOffscreenPlainSurface(extent, extent, D3DFMT_X8R8G8B8,
                D3DPOOL_SYSTEMMEM, &copy, nullptr));
    if (SUCCEEDED(status)) {
        device->SetRenderState(D3DRS_LIGHTING, FALSE);
        device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
        status = step("SetFVF", device->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE));
    }
    /* Clockwise on screen unless reversed. */
    const auto square = [&](float from, float to, float z, D3DCOLOR color, bool reversed) {
        if (FAILED(status)) return;
        const vertex corners[] = {
            {from, from, z, 1.0f, color},
            {reversed ? from : to, reversed ? to : from, z, 1.0f, color},
            {reversed ? to : from, reversed ? from : to, z, 1.0f, color},
            {to, to, z, 1.0f, color},
        };
        status = step("DrawPrimitiveUP", device->DrawPrimitiveUP(
            D3DPT_TRIANGLESTRIP, 2, corners, sizeof(vertex)));
    };
    /* compare against ref, keep everything else unless pass or zfail says so */
    const auto stencil = [device](D3DCMPFUNC compare, DWORD ref, D3DSTENCILOP pass,
                                  DWORD colour_mask) {
        device->SetRenderState(D3DRS_STENCILFUNC, compare);
        device->SetRenderState(D3DRS_STENCILREF, ref);
        device->SetRenderState(D3DRS_STENCILPASS, pass);
        device->SetRenderState(D3DRS_STENCILFAIL, D3DSTENCILOP_KEEP);
        device->SetRenderState(D3DRS_STENCILZFAIL, D3DSTENCILOP_KEEP);
        device->SetRenderState(D3DRS_STENCILMASK, 0xffffffffu);
        device->SetRenderState(D3DRS_STENCILWRITEMASK, 0xffffffffu);
        device->SetRenderState(D3DRS_COLORWRITEENABLE, colour_mask);
    };
    static const char *const names[] = {
        "equal", "notequal", "increment", "masks", "zfail", "two-sided",
    };
    const UINT wanted = static_cast<UINT>(sizeof(names) / sizeof(names[0]));
    UINT passed = 0, ran = 0;
    for (UINT test = 0; test < wanted && SUCCEEDED(status); ++test) {
        ++ran;
        const DWORD clear_to = test == 3 ? 0xf0u : test == 5 ? 5u : 0u;
        status = step("Clear", device->Clear(0, nullptr,
            D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL, 0xff000000u, 1.0f,
            clear_to));
        if (SUCCEEDED(status)) {
            device->SetRenderState(D3DRS_ZENABLE, test == 4);
            device->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
            device->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
            device->SetRenderState(D3DRS_STENCILENABLE, TRUE);
            device->SetRenderState(D3DRS_TWOSIDEDSTENCILMODE, FALSE);
            status = step("BeginScene", device->BeginScene());
        }
        switch (test) {
        case 0: /* mark A, then draw B only where marked */
        case 1: /* ... only where not marked */
            stencil(D3DCMP_ALWAYS, 1, D3DSTENCILOP_REPLACE, 0);
            square(8.0f, 40.0f, 0.5f, red, false);
            stencil(test ? D3DCMP_NOTEQUAL : D3DCMP_EQUAL, 1, D3DSTENCILOP_KEEP, 0xf);
            square(24.0f, 56.0f, 0.5f, green, false);
            break;
        case 2: /* count the squares over each pixel; show where there are two */
            stencil(D3DCMP_ALWAYS, 0, D3DSTENCILOP_INCR, 0);
            square(8.0f, 40.0f, 0.5f, red, false);
            square(24.0f, 56.0f, 0.5f, red, false);
            stencil(D3DCMP_EQUAL, 2, D3DSTENCILOP_KEEP, 0xf);
            square(0.0f, 64.0f, 0.5f, red, false);
            break;
        case 3: /* clear 0xF0, write 0x0F through A: only A reads 0xFF */
            stencil(D3DCMP_ALWAYS, 0xff, D3DSTENCILOP_REPLACE, 0);
            device->SetRenderState(D3DRS_STENCILWRITEMASK, 0x0f);
            square(8.0f, 40.0f, 0.5f, red, false);
            stencil(D3DCMP_EQUAL, 0xff, D3DSTENCILOP_KEEP, 0xf);
            square(0.0f, 64.0f, 0.5f, red, false);
            /* Under a read mask of 0xF0 every pixel matches 0xF0: B turns green. */
            stencil(D3DCMP_EQUAL, 0xf0, D3DSTENCILOP_KEEP, 0xf);
            device->SetRenderState(D3DRS_STENCILMASK, 0xf0);
            square(24.0f, 56.0f, 0.5f, green, false);
            break;
        case 4: /* A writes depth; B behind it marks the stencil only where Z fails */
            stencil(D3DCMP_ALWAYS, 1, D3DSTENCILOP_KEEP, 0xf);
            square(8.0f, 40.0f, 0.3f, red, false);
            stencil(D3DCMP_ALWAYS, 1, D3DSTENCILOP_KEEP, 0);
            device->SetRenderState(D3DRS_STENCILZFAIL, D3DSTENCILOP_REPLACE);
            square(24.0f, 56.0f, 0.6f, green, false);
            device->SetRenderState(D3DRS_ZENABLE, FALSE);
            stencil(D3DCMP_EQUAL, 1, D3DSTENCILOP_KEEP, 0xf);
            square(0.0f, 64.0f, 0.5f, green, false);
            break;
        default: /* clockwise A increments, counter-clockwise B decrements */
            stencil(D3DCMP_ALWAYS, 0, D3DSTENCILOP_INCR, 0);
            device->SetRenderState(D3DRS_TWOSIDEDSTENCILMODE, TRUE);
            device->SetRenderState(D3DRS_CCW_STENCILFUNC, D3DCMP_ALWAYS);
            device->SetRenderState(D3DRS_CCW_STENCILPASS, D3DSTENCILOP_DECR);
            device->SetRenderState(D3DRS_CCW_STENCILFAIL, D3DSTENCILOP_KEEP);
            device->SetRenderState(D3DRS_CCW_STENCILZFAIL, D3DSTENCILOP_KEEP);
            square(8.0f, 40.0f, 0.5f, red, false);
            square(24.0f, 56.0f, 0.5f, red, true);
            device->SetRenderState(D3DRS_TWOSIDEDSTENCILMODE, FALSE);
            stencil(D3DCMP_EQUAL, 6, D3DSTENCILOP_KEEP, 0xf);
            square(0.0f, 64.0f, 0.5f, red, false);
            stencil(D3DCMP_EQUAL, 4, D3DSTENCILOP_KEEP, 0xf);
            square(0.0f, 64.0f, 0.5f, green, false);
            break;
        }
        if (SUCCEEDED(status))
            status = step("EndScene", device->EndScene());
        if (SUCCEEDED(status))
            status = step("GetRenderTargetData", device->GetRenderTargetData(back, copy));
        D3DLOCKED_RECT lock = {};
        if (SUCCEEDED(status))
            status = step("LockRect", copy->LockRect(&lock, nullptr, D3DLOCK_READONLY));
        if (FAILED(status))
            break;
        UINT reds = 0, greens = 0, bad = 0;
        for (UINT y = 0; y < extent; ++y) {
            const DWORD *row = reinterpret_cast<const DWORD *>(
                static_cast<const BYTE *>(lock.pBits) + y * lock.Pitch);
            for (UINT x = 0; x < extent; ++x) {
                const bool a = x >= 8 && y >= 8 && x < 40 && y < 40;
                const bool b = x >= 24 && y >= 24 && x < 56 && y < 56;
                DWORD want = 0;
                switch (test) {
                case 0: want = a && b ? 0x00ff00u : 0; break;
                case 1: want = b && !a ? 0x00ff00u : 0; break;
                case 2: want = a && b ? 0xff0000u : 0; break;
                case 3: want = b ? 0x00ff00u : a ? 0xff0000u : 0; break;
                case 4: want = a && b ? 0x00ff00u : a ? 0xff0000u : 0; break;
                default: want = a && !b ? 0xff0000u : b && !a ? 0x00ff00u : 0; break;
                }
                const DWORD got = row[x] & 0x00ffffffu;
                bad += got != want;
                reds += got == 0x00ff0000u;
                greens += got == 0x0000ff00u;
            }
        }
        printf("D3D9Stencil case=%s red=%u green=%u wrong=%u\n", names[test], reds, greens,
               bad);
        fflush(stdout);
        passed += bad == 0;
        status = step("UnlockRect", copy->UnlockRect());
    }
    snprintf(detail, sizeof(detail), "status=0x%08lx stencil cases passed=%u/%u (ran %u)",
             static_cast<unsigned long>(status), passed, wanted, ran);
    device->SetDepthStencilSurface(nullptr);
    if (copy != nullptr) copy->Release();
    if (depth != nullptr) depth->Release();
    if (back != nullptr) back->Release();
    return SUCCEEDED(status) && passed == wanted;
}

/* A near red square and a far green one that overlap, drawn one after the other
 * with different depth states, into a cleared colour and D24S8 depth buffer.
 * Every pixel is compared. */
bool d3d9_draw_depth(IDirect3DDevice9 *device, char (&detail)[256])
{
    struct vertex { float x, y, z, rhw; D3DCOLOR color; };
    enum { nobody, red_wins, green_wins };
    struct depth_case {
        const char *name;
        BOOL test, near_writes, near_first;
        D3DCMPFUNC compare;
        float clear;
        int overlap; /* nobody: the depth clear rejects both squares */
    };
    static const depth_case cases[] = {
        {"lessequal-near-first", TRUE, TRUE, TRUE, D3DCMP_LESSEQUAL, 1.0f, red_wins},
        {"lessequal-far-first", TRUE, TRUE, FALSE, D3DCMP_LESSEQUAL, 1.0f, red_wins},
        {"test-off", FALSE, TRUE, TRUE, D3DCMP_LESSEQUAL, 1.0f, green_wins},
        {"near-writes-off", TRUE, FALSE, TRUE, D3DCMP_LESSEQUAL, 1.0f, green_wins},
        {"greater-far-first", TRUE, TRUE, FALSE, D3DCMP_GREATER, 0.0f, green_wins},
        {"clear-zero", TRUE, TRUE, TRUE, D3DCMP_LESSEQUAL, 0.0f, nobody},
    };
    const auto step = [](const char *name, HRESULT result) {
        if (FAILED(result)) {
            printf("D3D9Step %s=0x%08lx\n", name, static_cast<unsigned long>(result));
            fflush(stdout);
        }
        return result;
    };
    IDirect3DSurface9 *back = nullptr, *depth = nullptr, *copy = nullptr;
    HRESULT status = step("GetRenderTarget", device->GetRenderTarget(0, &back));
    if (SUCCEEDED(status))
        status = step("CreateDepthStencilSurface", device->CreateDepthStencilSurface(
            extent, extent, D3DFMT_D24S8, D3DMULTISAMPLE_NONE, 0, TRUE, &depth, nullptr));
    if (SUCCEEDED(status))
        status = step("SetDepthStencilSurface", device->SetDepthStencilSurface(depth));
    if (SUCCEEDED(status))
        status = step("CreateOffscreenPlainSurface",
            device->CreateOffscreenPlainSurface(extent, extent, D3DFMT_X8R8G8B8,
                D3DPOOL_SYSTEMMEM, &copy, nullptr));
    if (SUCCEEDED(status)) {
        device->SetRenderState(D3DRS_LIGHTING, FALSE);
        device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
        status = step("SetFVF", device->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE));
    }
    const auto square = [device](float from, float to, float z, D3DCOLOR color) {
        const vertex corners[] = {
            {from, from, z, 1.0f, color}, {to, from, z, 1.0f, color},
            {from, to, z, 1.0f, color}, {to, to, z, 1.0f, color},
        };
        return device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, corners, sizeof(vertex));
    };
    UINT passed = 0, ran = 0;
    for (const depth_case &test : cases) {
        if (FAILED(status))
            break;
        ++ran;
        status = step("Clear", device->Clear(0, nullptr,
            D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL, 0xff000000u,
            test.clear, 0));
        if (SUCCEEDED(status)) {
            device->SetRenderState(D3DRS_ZENABLE, test.test ? D3DZB_TRUE : D3DZB_FALSE);
            device->SetRenderState(D3DRS_ZFUNC, test.compare);
            status = step("BeginScene", device->BeginScene());
        }
        for (UINT draw = 0; draw < 2 && SUCCEEDED(status); ++draw) {
            const bool near_one = (draw == 0) == (test.near_first != FALSE);
            device->SetRenderState(D3DRS_ZWRITEENABLE, near_one ? test.near_writes : TRUE);
            status = step("DrawPrimitiveUP", near_one ?
                square(8.0f, 40.0f, 0.3f, 0xffff0000u) :
                square(24.0f, 56.0f, 0.6f, 0xff00ff00u));
        }
        if (SUCCEEDED(status))
            status = step("EndScene", device->EndScene());
        if (SUCCEEDED(status))
            status = step("GetRenderTargetData", device->GetRenderTargetData(back, copy));
        D3DLOCKED_RECT lock = {};
        if (SUCCEEDED(status))
            status = step("LockRect", copy->LockRect(&lock, nullptr, D3DLOCK_READONLY));
        if (FAILED(status))
            break;
        UINT reds = 0, greens = 0, bad = 0;
        for (UINT y = 0; y < extent; ++y) {
            const DWORD *row = reinterpret_cast<const DWORD *>(
                static_cast<const BYTE *>(lock.pBits) + y * lock.Pitch);
            for (UINT x = 0; x < extent; ++x) {
                const bool in_near = x >= 8 && y >= 8 && x < 40 && y < 40;
                const bool in_far = x >= 24 && y >= 24 && x < 56 && y < 56;
                DWORD want = 0;
                if (test.overlap != nobody) {
                    if (in_near && in_far)
                        want = test.overlap == red_wins ? 0x00ff0000u : 0x0000ff00u;
                    else if (in_near)
                        want = 0x00ff0000u;
                    else if (in_far)
                        want = 0x0000ff00u;
                }
                const DWORD got = row[x] & 0x00ffffffu;
                bad += got != want;
                reds += got == 0x00ff0000u;
                greens += got == 0x0000ff00u;
            }
        }
        printf("D3D9Depth case=%s red=%u green=%u wrong=%u\n", test.name, reds, greens, bad);
        fflush(stdout);
        passed += bad == 0;
        status = step("UnlockRect", copy->UnlockRect());
    }
    const UINT wanted = static_cast<UINT>(sizeof(cases) / sizeof(cases[0]));
    snprintf(detail, sizeof(detail), "status=0x%08lx depth cases passed=%u/%u (ran %u)",
             static_cast<unsigned long>(status), passed, wanted, ran);
    device->SetDepthStencilSurface(nullptr);
    if (copy != nullptr) copy->Release();
    if (depth != nullptr) depth->Release();
    if (back != nullptr) back->Release();
    return SUCCEEDED(status) && passed == wanted;
}
#endif

int probe_d3d9(const RECT &desktop, const wchar_t *output
#ifdef OSVGPU_WOW64_PROBE
               , const LUID &luid, const osvgpu_module_identity &umd
#else
               , int mode = 0 /* 0 present, 1 readback, 2 draw, 3 indexed draws,
                                  4 blended draws, 5 depth tests,
                                  6 stencil tests, 7 points and lines */
#endif
)
{
    static char detail[256];
#ifdef OSVGPU_WOW64_PROBE
    const char *api = "d3d9-hal";
    IDirect3D9Ex *d3d = nullptr;
    if (FAILED(Direct3DCreate9Ex(D3D_SDK_VERSION, &d3d)))
        return verdict(api, false, "Direct3DCreate9Ex failed");
#else
    const char *api = "d3d9";
    IDirect3D9 *d3d = Direct3DCreate9(D3D_SDK_VERSION);
#endif
    if (d3d == nullptr)
        return verdict(api, false, "Direct3DCreate9 returned null");
    MONITORINFOEXW monitor = {};
    monitor.cbSize = sizeof(monitor);
    UINT ordinal = UINT_MAX;
    bool ambiguous = false;
    for (UINT index = 0; index < d3d->GetAdapterCount(); ++index) {
        D3DADAPTER_IDENTIFIER9 id = {};
        if (SUCCEEDED(d3d->GetAdapterIdentifier(index, 0, &id))) {
            printf("D3D9Adapter[%u]=\"%s\" Driver=%s Vendor=0x%lx Device=0x%lx\n", index,
                   id.Description, id.Driver, id.VendorId, id.DeviceId);
            const HMONITOR handle = d3d->GetAdapterMonitor(index);
#ifdef OSVGPU_WOW64_PROBE
            LUID actual{};
            if (FAILED(d3d->GetAdapterLUID(index, &actual)) ||
                actual.HighPart != luid.HighPart || actual.LowPart != luid.LowPart)
                continue;
#endif
            if (id.VendorId == vendor_id && id.DeviceId == device_id &&
                output[0] != 0 && handle != nullptr && GetMonitorInfoW(handle, &monitor) &&
                _wcsicmp(monitor.szDevice, output) == 0) {
                ambiguous |= ordinal != UINT_MAX;
                ordinal = index;
            }
        }
    }
#ifndef OSVGPU_WOW64_PROBE
    /* A reference run of the same calls on adapter 0, Windows' WARP. */
    char reference[2] = {};
    if (GetEnvironmentVariableA("OSVGPU_PROBE_WARP", reference, sizeof(reference)) == 1 &&
        reference[0] == '1') {
        ordinal = 0;
        ambiguous = false;
        printf("D3D9ReferenceRun=adapter 0\n");
    }
#endif
    if (ordinal == UINT_MAX || ambiguous) {
        d3d->Release();
        return verdict(api, false, "no unique Direct3D 9 adapter for the OSVGPU display");
    }
    D3DCAPS9 caps = {};
    const HRESULT caps_status = d3d->GetDeviceCaps(ordinal, D3DDEVTYPE_HAL, &caps);
    printf("D3D9SelectedOrdinal=%u Output=%ls GetDeviceCaps(HAL)=0x%08lx DevCaps=0x%08lx\n",
           ordinal, output, static_cast<unsigned long>(caps_status), caps.DevCaps);
    HWND window = make_window(desktop);
    if (window == nullptr) {
        d3d->Release();
        return verdict(api, false, "no probe window");
    }
    D3DPRESENT_PARAMETERS pp = {};
    pp.Windowed = TRUE;
    pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    pp.BackBufferFormat = D3DFMT_X8R8G8B8;
    pp.BackBufferWidth = extent;
    pp.BackBufferHeight = extent;
    pp.hDeviceWindow = window;
    IDirect3DDevice9 *device = nullptr;
    /* The runtime refuses hardware vertex processing, before the driver, on an
     * adapter that claims no hardware transform and lighting. */
    const bool hardware_vertices = FAILED(caps_status) ||
        (caps.DevCaps & D3DDEVCAPS_HWTRANSFORMANDLIGHT) != 0;
    HRESULT status = d3d->CreateDevice(ordinal, D3DDEVTYPE_HAL, window,
        hardware_vertices ? D3DCREATE_HARDWARE_VERTEXPROCESSING :
            D3DCREATE_SOFTWARE_VERTEXPROCESSING, &pp, &device);
    printf("D3D9VertexProcessing=%s CreateDevice=0x%08lx\n",
        hardware_vertices ? "hardware" : "software", static_cast<unsigned long>(status));
#ifdef OSVGPU_WOW64_PROBE
    snprintf(detail, sizeof(detail), "CreateDevice(HAL, hardware VP)=0x%08lx",
             static_cast<unsigned long>(status));
    const bool umd_loaded = loaded_as(umd_name, umd);
    const bool fallback = fallback_loaded();
    const int result = verdict(api, SUCCEEDED(status) && device && umd_loaded && !fallback, detail);
    if (device) device->Release();
    DestroyWindow(window);
    d3d->Release();
    return result;
#else
    if (FAILED(status)) {
        snprintf(detail, sizeof(detail), "CreateDevice(HAL, %s VP)=0x%08lx",
                 hardware_vertices ? "hardware" : "software", static_cast<unsigned long>(status));
        const char *name = mode == 7 ? "d3d9-lines" : mode == 6 ? "d3d9-stencil" :
            mode == 5 ? "d3d9-depth" :
            mode == 4 ? "d3d9-blend" :
            mode == 3 ? "d3d9-indexed" :
            mode == 2 ? "d3d9-draw" :
            mode ? "d3d9-readback" : "d3d9";
        const int result = verdict(name, false, detail);
        DestroyWindow(window);
        d3d->Release();
        return result;
    }
    if (mode) {
        const bool exact = mode == 7 ? d3d9_draw_lines(device, detail) :
            mode == 6 ? d3d9_draw_stencil(device, detail) :
            mode == 5 ? d3d9_draw_depth(device, detail) :
            mode == 4 ? d3d9_draw_blended(device, detail) :
            mode == 3 ? d3d9_draw_indexed(device, detail) :
            mode == 2 ? d3d9_draw(device, detail) : d3d9_readback(device, detail);
        const ULONG left = device->Release();
        printf("D3D9DeviceRelease=%lu\n", left);
        const bool native = GetModuleHandleW(L"osvgpu-wddm-umd.dll") != nullptr &&
            GetModuleHandleW(L"d3d9on12.dll") == nullptr;
        const int result = verdict(mode == 7 ? "d3d9-lines" : mode == 6 ? "d3d9-stencil" :
                                   mode == 5 ? "d3d9-depth" :
                                   mode == 4 ? "d3d9-blend" :
                                   mode == 3 ? "d3d9-indexed" :
                                   mode == 2 ? "d3d9-draw" : "d3d9-readback",
                                   native && exact && left == 0, detail);
        DestroyWindow(window);
        d3d->Release();
        return result;
    }
    IDirect3DSurface9 *target = nullptr, *copy = nullptr;
    D3DLOCKED_RECT lock = {};
    UINT bad = extent * extent;
    status = device->Clear(0, nullptr, D3DCLEAR_TARGET, D3DCOLOR_XRGB(255, 0, 0), 1.0f, 0);
    if (SUCCEEDED(status))
        status = device->GetRenderTarget(0, &target);
    if (SUCCEEDED(status))
        status = device->CreateOffscreenPlainSurface(extent, extent, D3DFMT_X8R8G8B8,
            D3DPOOL_SYSTEMMEM, &copy, nullptr);
    if (SUCCEEDED(status))
        status = device->GetRenderTargetData(target, copy);
    if (SUCCEEDED(status))
        status = copy->LockRect(&lock, nullptr, D3DLOCK_READONLY);
    if (SUCCEEDED(status)) {
        bad = 0;
        for (UINT y = 0; y < extent; ++y) {
            const DWORD *row = reinterpret_cast<const DWORD *>(
                static_cast<const BYTE *>(lock.pBits) + y * lock.Pitch);
            for (UINT x = 0; x < extent; ++x)
                bad += (row[x] & 0x00ffffffu) != 0x00ff0000u;
        }
        copy->UnlockRect();
    }
    HRESULT presented = device->Present(nullptr, nullptr, nullptr, nullptr);
    snprintf(detail, sizeof(detail), "clear/readback=0x%08lx bad=%u present=0x%08lx",
             static_cast<unsigned long>(status), bad, static_cast<unsigned long>(presented));
    const bool native = GetModuleHandleW(L"osvgpu-wddm-umd.dll") != nullptr &&
        GetModuleHandleW(L"d3d9on12.dll") == nullptr;
    const int result = verdict("d3d9", native && SUCCEEDED(status) && bad == 0 &&
                               SUCCEEDED(presented), detail);
    if (copy != nullptr) copy->Release();
    if (target != nullptr) target->Release();
    device->Release();
    DestroyWindow(window);
    d3d->Release();
    return result;
#endif
}

#ifndef OSVGPU_WOW64_PROBE
int probe_d3d9_colorfill(const RECT &desktop, const wchar_t *output)
{
    const char *api = "d3d9-colorfill";
    IDirect3D9 *d3d = Direct3DCreate9(D3D_SDK_VERSION);
    if (!d3d) return verdict(api, false, "Direct3DCreate9 returned null");
    UINT ordinal = UINT_MAX;
    bool ambiguous = false;
    for (UINT index = 0; index < d3d->GetAdapterCount(); ++index) {
        D3DADAPTER_IDENTIFIER9 id = {};
        if (FAILED(d3d->GetAdapterIdentifier(index, 0, &id))) continue;
        MONITORINFOEXW monitor = {};
        monitor.cbSize = sizeof(monitor);
        HMONITOR handle = d3d->GetAdapterMonitor(index);
        if (id.VendorId == vendor_id && id.DeviceId == device_id && output[0] &&
            handle && GetMonitorInfoW(handle, &monitor) &&
            _wcsicmp(monitor.szDevice, output) == 0) {
            ambiguous |= ordinal != UINT_MAX;
            ordinal = index;
        }
    }
    if (ordinal == UINT_MAX || ambiguous) {
        d3d->Release();
        return verdict(api, false, "no unique Direct3D 9 adapter for the OSVGPU display");
    }
    HWND window = make_window(desktop);
    if (!window) { d3d->Release(); return verdict(api, false, "no probe window"); }
    D3DPRESENT_PARAMETERS pp = {};
    pp.Windowed = TRUE;
    pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    pp.BackBufferFormat = D3DFMT_X8R8G8B8;
    pp.BackBufferWidth = extent;
    pp.BackBufferHeight = extent;
    pp.hDeviceWindow = window;
    IDirect3DDevice9 *device = nullptr;
    IDirect3DSurface9 *target = nullptr, *copy = nullptr;
    HRESULT create = d3d->CreateDevice(ordinal, D3DDEVTYPE_HAL, window,
        D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &device);
    HRESULT surface = E_FAIL, fill_background = E_FAIL, fill_foreground = E_FAIL;
    HRESULT copy_create = E_FAIL, readback = E_FAIL, lock_status = E_FAIL, unlock_status = E_FAIL;
    osvgpu_colorfill::Result pixels = {};
    bool pitch_ok = false;
    if (SUCCEEDED(create) && device) {
        surface = device->CreateRenderTarget(extent, extent, D3DFMT_X8R8G8B8,
            D3DMULTISAMPLE_NONE, 0, FALSE, &target, nullptr);
        if (SUCCEEDED(surface) && target) {
            const RECT interior = {static_cast<LONG>(osvgpu_colorfill::left),
                static_cast<LONG>(osvgpu_colorfill::top),
                static_cast<LONG>(osvgpu_colorfill::right),
                static_cast<LONG>(osvgpu_colorfill::bottom)};
            fill_background = device->ColorFill(target, nullptr, osvgpu_colorfill::background);
            if (SUCCEEDED(fill_background))
                fill_foreground = device->ColorFill(target, &interior, osvgpu_colorfill::foreground);
            if (SUCCEEDED(fill_foreground))
                copy_create = device->CreateOffscreenPlainSurface(extent, extent,
                    D3DFMT_X8R8G8B8, D3DPOOL_SYSTEMMEM, &copy, nullptr);
            if (SUCCEEDED(copy_create) && copy)
                readback = device->GetRenderTargetData(target, copy);
            if (SUCCEEDED(readback)) {
                D3DLOCKED_RECT locked = {};
                lock_status = copy->LockRect(&locked, nullptr, D3DLOCK_READONLY);
                if (SUCCEEDED(lock_status)) {
                    pitch_ok = osvgpu_colorfill::check(locked.pBits, locked.Pitch, pixels);
                    unlock_status = copy->UnlockRect();
                }
            }
        }
    }
    const bool native = GetModuleHandleW(L"osvgpu-wddm-umd.dll") != nullptr &&
        GetModuleHandleW(L"d3d9on12.dll") == nullptr &&
        GetModuleHandleW(L"d3d10warp.dll") == nullptr;
    char detail[512];
    snprintf(detail, sizeof(detail),
        "ordinal=%u native=%u create=0x%08lx target=0x%08lx fill_bg=0x%08lx fill_fg=0x%08lx systemmem=0x%08lx readback=0x%08lx lock=0x%08lx unlock=0x%08lx pitch_ok=%u inside=%u outside=%u bad=%u",
        ordinal, native, static_cast<unsigned long>(create), static_cast<unsigned long>(surface),
        static_cast<unsigned long>(fill_background), static_cast<unsigned long>(fill_foreground),
        static_cast<unsigned long>(copy_create), static_cast<unsigned long>(readback),
        static_cast<unsigned long>(lock_status), static_cast<unsigned long>(unlock_status),
        pitch_ok, pixels.inside, pixels.outside, pixels.bad);
    const bool pass = native && SUCCEEDED(create) && device && SUCCEEDED(surface) && target &&
        SUCCEEDED(fill_background) && SUCCEEDED(fill_foreground) && SUCCEEDED(copy_create) && copy &&
        SUCCEEDED(readback) && SUCCEEDED(lock_status) && SUCCEEDED(unlock_status) && pitch_ok &&
        pixels.inside == (osvgpu_colorfill::right - osvgpu_colorfill::left) *
                         (osvgpu_colorfill::bottom - osvgpu_colorfill::top) &&
        pixels.inside + pixels.outside == extent * extent && pixels.bad == 0;
    const int result = verdict(api, pass, detail);
    if (copy) copy->Release();
    if (target) target->Release();
    if (device) device->Release();
    DestroyWindow(window);
    d3d->Release();
    return result;
}
#endif

HRESULT create_d3d10_hardware_device(IDXGIAdapter *adapter, ID3D10Device **device)
{
    return D3D10CreateDevice(adapter, D3D10_DRIVER_TYPE_HARDWARE, nullptr, 0,
                             D3D10_SDK_VERSION, device);
}

#ifdef OSVGPU_WOW64_PROBE
#include "osvgpu_wow64_probe.inc"
#else
int probe_d3d10(IDXGIAdapter *adapter)
{
    static char detail[256];
    ID3D10Device *device = nullptr;
    HRESULT status = create_d3d10_hardware_device(adapter, &device);
    if (FAILED(status)) {
        snprintf(detail, sizeof(detail), "D3D10CreateDevice=0x%08lx", static_cast<unsigned long>(status));
        return verdict("d3d10", false, detail);
    }
    D3D10_TEXTURE2D_DESC desc = {};
    desc.Width = desc.Height = extent;
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D10_BIND_RENDER_TARGET;
    ID3D10Texture2D *target = nullptr, *staging = nullptr;
    ID3D10RenderTargetView *view = nullptr;
    D3D10_MAPPED_TEXTURE2D map = {};
    UINT bad = extent * extent;
    const FLOAT red[4] = {1, 0, 0, 1};
    status = device->CreateTexture2D(&desc, nullptr, &target);
    if (SUCCEEDED(status))
        status = device->CreateRenderTargetView(target, nullptr, &view);
    desc.Usage = D3D10_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D10_CPU_ACCESS_READ;
    if (SUCCEEDED(status))
        status = device->CreateTexture2D(&desc, nullptr, &staging);
    if (SUCCEEDED(status)) {
        device->ClearRenderTargetView(view, red);
        device->CopyResource(staging, target);
        device->Flush();
        status = staging->Map(0, D3D10_MAP_READ, 0, &map);
    }
    if (SUCCEEDED(status)) {
        bad = 0;
        for (UINT y = 0; y < extent; ++y) {
            const UINT *row = reinterpret_cast<const UINT *>(
                static_cast<const BYTE *>(map.pData) + y * map.RowPitch);
            for (UINT x = 0; x < extent; ++x)
                bad += row[x] != 0xff0000ffu;
        }
        staging->Unmap(0);
    }
    snprintf(detail, sizeof(detail), "clear/readback=0x%08lx bad=%u", static_cast<unsigned long>(status), bad);
    return verdict("d3d10", SUCCEEDED(status) && bad == 0, detail);
}

int probe_d3d11(IDXGIAdapter *adapter, bool require_fl11)
{
    static char detail[256];
    const D3D_FEATURE_LEVEL levels[] = {
        D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0, D3D_FEATURE_LEVEL_9_3, D3D_FEATURE_LEVEL_9_1,
    };
    ID3D11Device *device = nullptr;
    ID3D11DeviceContext *context = nullptr;
    D3D_FEATURE_LEVEL level = static_cast<D3D_FEATURE_LEVEL>(0);
    HRESULT status = E_FAIL;
    if (require_fl11) {
        const D3D_FEATURE_LEVEL required = D3D_FEATURE_LEVEL_11_0;
        status = D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0,
            &required, 1, D3D11_SDK_VERSION, &device, &level, &context);
    } else {
        // Older runtimes reject a list that starts with 11_1; retry without it.
        for (UINT skip = 0; skip < 2 && FAILED(status); ++skip)
            status = D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, levels + skip,
                static_cast<UINT>(sizeof(levels) / sizeof(levels[0])) - skip, D3D11_SDK_VERSION,
                &device, &level, &context);
    }
    if (FAILED(status)) {
        snprintf(detail, sizeof(detail), "D3D11CreateDevice=0x%08lx", static_cast<unsigned long>(status));
        return verdict(require_fl11 ? "d3d11-fl11" : "d3d11", false, detail);
    }
    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = desc.Height = extent;
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    ID3D11Texture2D *target = nullptr, *staging = nullptr;
    ID3D11RenderTargetView *view = nullptr;
    D3D11_MAPPED_SUBRESOURCE map = {};
    UINT bad = extent * extent;
    const FLOAT green[4] = {0, 1, 0, 1};
    status = device->CreateTexture2D(&desc, nullptr, &target);
    if (SUCCEEDED(status))
        status = device->CreateRenderTargetView(target, nullptr, &view);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (SUCCEEDED(status))
        status = device->CreateTexture2D(&desc, nullptr, &staging);
    if (SUCCEEDED(status)) {
        context->ClearRenderTargetView(view, green);
        context->CopyResource(staging, target);
        context->Flush();
        status = context->Map(staging, 0, D3D11_MAP_READ, 0, &map);
    }
    if (SUCCEEDED(status)) {
        bad = 0;
        for (UINT y = 0; y < extent; ++y) {
            const UINT *row = reinterpret_cast<const UINT *>(
                static_cast<const BYTE *>(map.pData) + y * map.RowPitch);
            for (UINT x = 0; x < extent; ++x)
                bad += row[x] != 0xff00ff00u;
        }
        context->Unmap(staging, 0);
    }
    snprintf(detail, sizeof(detail), "feature_level=0x%04x clear/readback=0x%08lx bad=%u",
             static_cast<unsigned>(level), static_cast<unsigned long>(status), bad);
    return verdict(require_fl11 ? "d3d11-fl11" : "d3d11",
                   SUCCEEDED(status) && bad == 0 &&
                   (!require_fl11 || level == D3D_FEATURE_LEVEL_11_0), detail);
}


template<typename T>
struct staging_probe_com {
    T *ptr = nullptr;
    ~staging_probe_com() { if (ptr) ptr->Release(); }
};

bool staging_boundary(ID3D11Device *device, const char *stage, HRESULT status)
{
    const HRESULT removed = device->GetDeviceRemovedReason();
    printf("Stage=%s HRESULT=0x%08lx RemovedReason=0x%08lx\n", stage,
           static_cast<unsigned long>(status), static_cast<unsigned long>(removed));
    return status == S_OK && removed == S_OK;
}

bool staging_fence(ID3D11Device *device, ID3D11DeviceContext *context,
                   ID3D11Query *query, const char *submitted, const char *completed)
{
    context->End(query);
    context->Flush();
    if (!staging_boundary(device, submitted, S_OK))
        return false;
    const ULONGLONG start = GetTickCount64();
    BOOL done = FALSE;
    HRESULT status;
    while ((status = context->GetData(query, &done, sizeof(done),
                                      D3D11_ASYNC_GETDATA_DONOTFLUSH)) == S_FALSE) {
        if (FAILED(device->GetDeviceRemovedReason()))
            break;
        if (GetTickCount64() - start >= 10000) {
            status = HRESULT_FROM_WIN32(WAIT_TIMEOUT);
            break;
        }
        Sleep(1);
    }
    if (status == S_OK && !done)
        status = E_FAIL;
    return staging_boundary(device, completed, status);
}

int probe_d3d11_staging(IDXGIAdapter *adapter, UINT width, UINT height, bool map_only)
{
    printf("Width=%u Height=%u Mode=%s Format=RGBA8\n", width, height,
           map_only ? "map-only" : "clear-copy");
    staging_probe_com<ID3D11Device> device;
    staging_probe_com<ID3D11DeviceContext> context;
    const D3D_FEATURE_LEVEL required = D3D_FEATURE_LEVEL_10_1;
    D3D_FEATURE_LEVEL actual = {};
    HRESULT status = D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0,
        &required, 1, D3D11_SDK_VERSION, &device.ptr, &actual, &context.ptr);
    printf("Stage=CreateDevice HRESULT=0x%08lx FeatureLevel=0x%04x\n",
           static_cast<unsigned long>(status), static_cast<unsigned>(actual));
    if (FAILED(status))
        return 1;

    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    staging_probe_com<ID3D11Texture2D> target, staging;
    staging_probe_com<ID3D11RenderTargetView> view;
    staging_probe_com<ID3D11Query> query;
    if (!map_only) {
        desc.BindFlags = D3D11_BIND_RENDER_TARGET;
        status = device.ptr->CreateTexture2D(&desc, nullptr, &target.ptr);
        if (!staging_boundary(device.ptr, "CreateTarget", status))
            return 1;
        status = device.ptr->CreateRenderTargetView(target.ptr, nullptr, &view.ptr);
        if (!staging_boundary(device.ptr, "CreateView", status))
            return 1;
    }

    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    status = device.ptr->CreateTexture2D(&desc, nullptr, &staging.ptr);
    if (!staging_boundary(device.ptr, "CreateStaging", status))
        return 1;

    if (!map_only) {
        const D3D11_QUERY_DESC event = {D3D11_QUERY_EVENT, 0};
        status = device.ptr->CreateQuery(&event, &query.ptr);
        if (!staging_boundary(device.ptr, "CreateEventQuery", status))
            return 1;
        const FLOAT green[4] = {0, 1, 0, 1};
        context.ptr->ClearRenderTargetView(view.ptr, green);
        if (!staging_boundary(device.ptr, "ClearReturned", S_OK) ||
            !staging_fence(device.ptr, context.ptr, query.ptr, "ClearFlushed", "ClearFence"))
            return 1;
        context.ptr->CopyResource(staging.ptr, target.ptr);
        if (!staging_boundary(device.ptr, "CopyReturned", S_OK) ||
            !staging_fence(device.ptr, context.ptr, query.ptr, "CopyFlushed", "CopyFence"))
            return 1;
    }

    D3D11_MAPPED_SUBRESOURCE map = {};
    status = context.ptr->Map(staging.ptr, 0, D3D11_MAP_READ, 0, &map);
    const bool mapped = staging_boundary(device.ptr, "Map", status);
    if (FAILED(status))
        return 1;
    printf("RowPitch=%u DepthPitch=%u\n", map.RowPitch, map.DepthPitch);
    const bool valid = mapped && map.pData && map.RowPitch >= width * sizeof(UINT);
    UINT bad = 0;
    if (valid && !map_only) {
        for (UINT y = 0; y < height; ++y) {
            const BYTE *row = static_cast<const BYTE *>(map.pData) +
                static_cast<size_t>(y) * map.RowPitch;
            for (UINT x = 0; x < width; ++x) {
                UINT pixel;
                memcpy(&pixel, row + x * sizeof(pixel), sizeof(pixel));
                bad += pixel != 0xff00ff00u;
            }
        }
    }
    context.ptr->Unmap(staging.ptr, 0);
    const bool unmapped = staging_boundary(device.ptr, "UnmapReturned", S_OK);
    printf("BadPixels=%u\n", bad);
    return verdict("d3d11-staging", valid && unmapped && !bad,
                   map_only ? "staging allocation and map" : "clear, copy and full readback");
}

bool staging_extent(const wchar_t *text, UINT &value)
{
    value = 0;
    for (const wchar_t *digit = text; *digit; ++digit) {
        if (*digit < L'0' || *digit > L'9')
            return false;
        value = value * 10u + static_cast<UINT>(*digit - L'0');
        if (value > 8192)
            return false;
    }
    return value != 0;
}


#if !defined(_M_X64) && !defined(__x86_64__)
#error The API probe uses the native AMD64 UMD registration.
#endif

// Match the d3dkmthk.h user-mode ABI without requiring the SDK headers
// for this MinGW target.
constexpr ULONG KMTQAITYPE_UMDRIVERNAME = 1;
constexpr ULONG KMTUMDVERSION_DX12 = 3;
struct kmt_open_adapter { LUID luid; ULONG adapter; };
struct kmt_close_adapter { ULONG adapter; };
struct kmt_query_adapter { ULONG adapter; ULONG type; void *data; ULONG size; };
struct kmt_umd_filename { ULONG version; WCHAR path[MAX_PATH]; };

template<typename Fn>
Fn system_export(HMODULE module, const char *name)
{
    return reinterpret_cast<Fn>(reinterpret_cast<void *>(GetProcAddress(module, name)));
}

enum class export_result { present, absent, forwarded, wrong_machine, invalid_image };

struct pe_file {
    const BYTE *bytes;
    size_t size;

    template<typename T>
    bool read(size_t offset, T &value) const
    {
        if (offset > size || sizeof(value) > size - offset)
            return false;
        memcpy(&value, bytes + offset, sizeof(value));
        return true;
    }

    // Translate only ranges backed by actual file bytes.
    bool locate(size_t sections, WORD count, DWORD rva, size_t length, size_t &offset,
                size_t *available = nullptr) const
    {
        for (WORD i = 0; i < count; ++i) {
            IMAGE_SECTION_HEADER section = {};
            if (!read(sections + i * sizeof(section), section))
                return false;
            if (rva < section.VirtualAddress)
                continue;
            const DWORD delta = rva - section.VirtualAddress;
            if (delta >= section.SizeOfRawData)
                continue;
            if (length > section.SizeOfRawData - delta)
                return false;
            offset = static_cast<size_t>(section.PointerToRawData) + delta;
            if (offset > size || length > size - offset)
                return false;
            if (available)
                *available = (size - offset < section.SizeOfRawData - delta)
                    ? size - offset : section.SizeOfRawData - delta;
            return true;
        }
        return false;
    }
};

export_result find_open_adapter12(const pe_file &file)
{
    IMAGE_DOS_HEADER dos = {};
    DWORD signature = 0;
    IMAGE_FILE_HEADER header = {};
    if (!file.read(0, dos) || dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < 0)
        return export_result::invalid_image;
    const size_t nt = dos.e_lfanew;
    if (!file.read(nt, signature) || signature != IMAGE_NT_SIGNATURE ||
        !file.read(nt + sizeof(signature), header))
        return export_result::invalid_image;
    if (header.Machine != IMAGE_FILE_MACHINE_AMD64)
        return export_result::wrong_machine;
    IMAGE_OPTIONAL_HEADER64 optional = {};
    const size_t optional_offset = nt + sizeof(signature) + sizeof(header);
    if (!(header.Characteristics & IMAGE_FILE_DLL) ||
        header.SizeOfOptionalHeader < sizeof(optional) ||
        !file.read(optional_offset, optional) || optional.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC)
        return export_result::invalid_image;
    if (optional.NumberOfRvaAndSizes == 0)
        return export_result::absent;
    const auto directory = optional.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    if (directory.VirtualAddress == 0 && directory.Size == 0)
        return export_result::absent;
    const size_t sections = optional_offset + header.SizeOfOptionalHeader;
    const auto locate = [&](DWORD rva, size_t length, size_t &offset) {
        return file.locate(sections, header.NumberOfSections, rva, length, offset);
    };
    IMAGE_EXPORT_DIRECTORY exports = {};
    size_t table = 0, names = 0, ordinals = 0, functions = 0;
    if (directory.Size < sizeof(exports) || !locate(directory.VirtualAddress, directory.Size, table) ||
        !file.read(table, exports))
        return export_result::invalid_image;
    if (exports.NumberOfNames == 0)
        return export_result::absent;
    if (!locate(exports.AddressOfNames, sizeof(DWORD) * exports.NumberOfNames, names) ||
        !locate(exports.AddressOfNameOrdinals, sizeof(WORD) * exports.NumberOfNames, ordinals) ||
        !locate(exports.AddressOfFunctions, sizeof(DWORD) * exports.NumberOfFunctions, functions))
        return export_result::invalid_image;
    for (DWORD i = 0; i < exports.NumberOfNames; ++i) {
        DWORD name_rva = 0;
        size_t name = 0;
        constexpr char target[] = "OpenAdapter12";
        size_t available = 0;
        if (!file.read(names + sizeof(DWORD) * i, name_rva) ||
            !file.locate(sections, header.NumberOfSections, name_rva, 1, name, &available))
            return export_result::invalid_image;
        const BYTE *start = file.bytes + name;
        const auto *end = static_cast<const BYTE *>(memchr(start, 0, available));
        if (!end || end == start)
            return export_result::invalid_image;
        if (static_cast<size_t>(end - start) != sizeof(target) - 1 ||
            memcmp(start, target, sizeof(target) - 1) != 0)
            continue;
        WORD ordinal = 0;
        DWORD entry = 0;
        if (!file.read(ordinals + sizeof(WORD) * i, ordinal) ||
            ordinal >= exports.NumberOfFunctions ||
            !file.read(functions + sizeof(DWORD) * ordinal, entry) || !entry)
            return export_result::invalid_image;
        if (entry >= directory.VirtualAddress && entry - directory.VirtualAddress < directory.Size) {
            const DWORD delta = entry - directory.VirtualAddress;
            const BYTE *start = file.bytes + table + delta;
            if (!*start || !memchr(start, 0, directory.Size - delta))
                return export_result::invalid_image;
            return export_result::forwarded;
        }
        size_t entry_offset = 0;
        return locate(entry, 1, entry_offset) ? export_result::present : export_result::invalid_image;
    }
    return export_result::absent;
}

void inspect_dx12_umd(const wchar_t *path)
{
    // Accept a fully qualified local drive path only. Never search by leaf
    // name or load the driver, its dependencies, or any forwarded export.
    if (!((path[0] >= L'A' && path[0] <= L'Z') || (path[0] >= L'a' && path[0] <= L'z')) ||
        path[1] != L':' || path[2] != L'\\') {
        printf("D3D12Package OpenAdapter12=not-inspected reason=unsupported-path\n");
        return;
    }
    const wchar_t root[] = {path[0], L':', L'\\', 0};
    if (GetDriveTypeW(root) != DRIVE_FIXED) {
        printf("D3D12Package OpenAdapter12=not-inspected reason=non-fixed-drive\n");
        return;
    }
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        printf("D3D12Package OpenAdapter12=not-inspected CreateFileWError=%lu\n", GetLastError());
        return;
    }
    LARGE_INTEGER size = {};
    if (!GetFileSizeEx(file, &size) || size.QuadPart <= 0 || size.QuadPart > UINT32_MAX) {
        printf("D3D12Package OpenAdapter12=not-inspected reason=unusable-file-size\n");
        CloseHandle(file);
        return;
    }
    HANDLE mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
    const auto *bytes = mapping ? static_cast<const BYTE *>(
        MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0)) : nullptr;
    if (bytes) {
        static const char *const labels[] = {"present", "absent", "forwarded", "wrong-machine", "invalid-image"};
        const auto result = find_open_adapter12({bytes, static_cast<size_t>(size.QuadPart)});
        printf("D3D12Package OpenAdapter12=%s ExpectedMachine=AMD64\n", labels[static_cast<unsigned>(result)]);
        UnmapViewOfFile(bytes);
    } else {
        printf("D3D12Package OpenAdapter12=not-inspected MappingError=%lu\n", GetLastError());
    }
    if (mapping)
        CloseHandle(mapping);
    CloseHandle(file);
}

void discover_dx12_umd(const LUID &luid)
{
    printf("D3D12Package LUID=%08lx:%08lx\n",
           static_cast<unsigned long>(luid.HighPart), luid.LowPart);
    HMODULE gdi = GetModuleHandleW(L"gdi32.dll");
    const auto open = system_export<LONG (WINAPI *)(kmt_open_adapter *)>(gdi, "D3DKMTOpenAdapterFromLuid");
    const auto query = system_export<LONG (WINAPI *)(const kmt_query_adapter *)>(gdi, "D3DKMTQueryAdapterInfo");
    const auto close = system_export<LONG (WINAPI *)(const kmt_close_adapter *)>(gdi, "D3DKMTCloseAdapter");
    if (!open || !query || !close) {
        printf("D3D12Package reason=missing-D3DKMT-export\n");
        return;
    }
    kmt_open_adapter opened = {luid, 0};
    const LONG open_status = open(&opened);
    printf("D3D12Package D3DKMTOpenAdapterFromLuid=0x%08lx\n", static_cast<unsigned long>(open_status));
    if (open_status < 0)
        return;
    kmt_umd_filename name = {KMTUMDVERSION_DX12, {}};
    const kmt_query_adapter args = {opened.adapter, KMTQAITYPE_UMDRIVERNAME, &name, sizeof(name)};
    const LONG status = query(&args);
    const kmt_close_adapter closing = {opened.adapter};
    const LONG close_status = close(&closing);
    printf("D3D12Package D3DKMTQueryAdapterInfo(UMDRIVERNAME,DX12)=0x%08lx D3DKMTCloseAdapter=0x%08lx\n",
           static_cast<unsigned long>(status), static_cast<unsigned long>(close_status));
    if (status < 0)
        return;
    if (!wmemchr(name.path, L'\0', MAX_PATH)) {
        printf("D3D12Package reason=unterminated-path\n");
        return;
    }
    char utf8_path[MAX_PATH * 3] = {};
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, name.path, -1,
                             utf8_path, sizeof(utf8_path), nullptr, nullptr)) {
        printf("D3D12Package reason=invalid-UTF16-path error=%lu\n", GetLastError());
        return;
    }
    printf("D3D12Package Path=\"%s\"\n", utf8_path);
    if (!name.path[0]) {
        printf("D3D12Package OpenAdapter12=not-inspected reason=empty-path\n");
        return;
    }
    inspect_dx12_umd(name.path);
}

int probe_d3d12(IDXGIAdapter *adapter)
{
    static char detail[256];
    DXGI_ADAPTER_DESC desc = {};
    const HRESULT desc_status = adapter->GetDesc(&desc);
    if (SUCCEEDED(desc_status))
        discover_dx12_umd(desc.AdapterLuid);
    else
        printf("D3D12Package GetDesc=0x%08lx\n", static_cast<unsigned long>(desc_status));
    HMODULE library = LoadLibraryExW(L"d3d12.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (library == nullptr)
        return verdict("d3d12", false, "d3d12.dll unavailable");
    typedef HRESULT (WINAPI *create_fn)(IUnknown *, D3D_FEATURE_LEVEL, REFIID, void **);
    create_fn create = reinterpret_cast<create_fn>(
        reinterpret_cast<void *>(GetProcAddress(library, "D3D12CreateDevice")));
    if (create == nullptr) {
        FreeLibrary(library);
        return verdict("d3d12", false, "D3D12CreateDevice export missing");
    }
    ID3D12Device *device = nullptr;
    HRESULT status = create(adapter, D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device),
                            reinterpret_cast<void **>(&device));
    printf("D3D12Runtime OpenAdapter12Entry=unobserved\n");
    snprintf(detail, sizeof(detail), "D3D12CreateDevice(11_0)=0x%08lx", static_cast<unsigned long>(status));
    const int result = verdict("d3d12", SUCCEEDED(status), detail);
    if (device)
        device->Release();
    FreeLibrary(library);
    return result;
}

// opengl32 selects its installable client driver from the primary display.
// Make the OSVGPU output primary at the origin and keep the other displays
// at their relative positions.
int make_primary(const wchar_t *output)
{
    static char detail[256];
    DEVMODEW target = {};
    target.dmSize = sizeof(target);
    if (output[0] == 0 || !EnumDisplaySettingsExW(output, ENUM_CURRENT_SETTINGS, &target, 0))
        return verdict("primary", false, "OSVGPU output has no current mode");
    const POINTL origin = target.dmPosition;
    LONG worst = DISP_CHANGE_SUCCESSFUL;
    DISPLAY_DEVICEW device = {};
    device.cb = sizeof(device);
    // Stage the new primary first; Windows rejects a layout without one.
    for (DWORD pass = 0; pass < 2; ++pass)
    for (DWORD index = 0; EnumDisplayDevicesW(nullptr, index, &device, 0); ++index) {
        if (!(device.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP))
            continue;
        DEVMODEW mode = {};
        mode.dmSize = sizeof(mode);
        if (!EnumDisplaySettingsExW(device.DeviceName, ENUM_CURRENT_SETTINGS, &mode, 0))
            continue;
        const bool is_target = wcscmp(device.DeviceName, output) == 0;
        if (is_target != (pass == 0))
            continue;
        mode.dmFields = DM_POSITION;
        mode.dmPosition.x -= origin.x;
        mode.dmPosition.y -= origin.y;
        const LONG result = ChangeDisplaySettingsExW(device.DeviceName, &mode, nullptr,
            CDS_UPDATEREGISTRY | CDS_NORESET | (is_target ? CDS_SET_PRIMARY : 0), nullptr);
        printf("Display=%ls primary=%u position=%ld,%ld result=%ld\n", device.DeviceName,
               is_target, mode.dmPosition.x, mode.dmPosition.y, result);
        if (result != DISP_CHANGE_SUCCESSFUL)
            worst = result;
    }
    const LONG applied = ChangeDisplaySettingsExW(nullptr, nullptr, nullptr, 0, nullptr);
    snprintf(detail, sizeof(detail), "staged=%ld applied=%ld", worst, applied);
    return verdict("primary", worst == DISP_CHANGE_SUCCESSFUL && applied == DISP_CHANGE_SUCCESSFUL, detail);
}

int probe_gl(const RECT &desktop)
{
    static char detail[512];
    HWND window = make_window(desktop);
    HDC dc = window ? GetDC(window) : nullptr;
    if (dc == nullptr)
        return verdict("opengl", false, "no window device context");
    PIXELFORMATDESCRIPTOR pfd = {};
    pfd.nSize = sizeof(pfd);
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 32;
    pfd.cDepthBits = 24;
    int format = ChoosePixelFormat(dc, &pfd);
    PIXELFORMATDESCRIPTOR chosen = {};
    if (format != 0)
        DescribePixelFormat(dc, format, sizeof(chosen), &chosen);
    printf("PixelFormat=%d Flags=0x%08lx GenericFormat=%u GenericAccelerated=%u\n", format,
           chosen.dwFlags, (chosen.dwFlags & PFD_GENERIC_FORMAT) != 0,
           (chosen.dwFlags & PFD_GENERIC_ACCELERATED) != 0);
    if (format == 0 || !SetPixelFormat(dc, format, &pfd)) {
        snprintf(detail, sizeof(detail), "SetPixelFormat failed error=%lu", GetLastError());
        return verdict("opengl", false, detail);
    }
    HGLRC context = wglCreateContext(dc);
    if (context == nullptr || !wglMakeCurrent(dc, context)) {
        snprintf(detail, sizeof(detail), "wglCreateContext/MakeCurrent failed error=%lu", GetLastError());
        return verdict("opengl", false, detail);
    }
    const char *vendor = reinterpret_cast<const char *>(glGetString(GL_VENDOR));
    const char *renderer = reinterpret_cast<const char *>(glGetString(GL_RENDERER));
    const char *version = reinterpret_cast<const char *>(glGetString(GL_VERSION));
    printf("GL_VENDOR=%s\nGL_RENDERER=%s\nGL_VERSION=%s\n", vendor ? vendor : "(null)",
           renderer ? renderer : "(null)", version ? version : "(null)");
    static BYTE pixels[extent * extent * 4];
    glViewport(0, 0, extent, extent);
    glClearColor(0.0f, 0.0f, 1.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glFinish();
    glReadBuffer(GL_BACK);
    glReadPixels(0, 0, extent, extent, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    UINT bad = 0;
    for (UINT i = 0; i < extent * extent; ++i)
        bad += pixels[i * 4] != 0 || pixels[i * 4 + 1] != 0 || pixels[i * 4 + 2] != 255;
    const GLenum error = glGetError();
    const BOOL swapped = SwapBuffers(dc);
    // The Microsoft software renderer also passes the pixel check, so the
    // verdict requires a non-generic pixel format and a non-GDI renderer.
    const bool hardware = (chosen.dwFlags & PFD_GENERIC_FORMAT) == 0 && renderer != nullptr &&
        strstr(renderer, "GDI Generic") == nullptr;
    snprintf(detail, sizeof(detail), "hardware_icd=%u bad=%u glGetError=0x%04x swap=%d",
             hardware, bad, error, swapped);
    wglMakeCurrent(nullptr, nullptr);
    wglDeleteContext(context);
    return verdict("opengl", hardware && bad == 0 && error == GL_NO_ERROR && swapped, detail);
}
#endif
}

#ifndef OSVGPU_WOW64_PROBE
int wmain(int argc, wchar_t **argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    setvbuf(stderr, nullptr, _IONBF, 0);
    const bool staging_mode = argc >= 2 && wcscmp(argv[1], L"d3d11-staging") == 0;
    UINT width = 0, height = 0;
    if (staging_mode ? ((argc != 4 && argc != 5) ||
        !staging_extent(argv[2], width) || !staging_extent(argv[3], height) ||
        (argc == 5 && wcscmp(argv[4], L"map-only") != 0)) : argc != 2) {
        fprintf(stderr, "Usage: osvgpu-api-probe d3d11-staging WIDTH HEIGHT [map-only]\n");
        fprintf(stderr, "Usage: osvgpu-api-probe d3d9|d3d9-readback|d3d9-draw|d3d9-indexed|d3d9-blend|d3d9-depth|d3d9-stencil|d3d9-lines|d3d9-colorfill|d3d10|d3d11|d3d11-fl11|d3d12|opengl|primary\n");
        return 2;
    }
    IDXGIAdapter *adapter = nullptr;
    RECT desktop = {};
    wchar_t output[32] = {};
    if (!find_adapter(&adapter, &desktop, output)) {
        printf("API=%ls Result=FAIL OSVGPU adapter not found\n", argv[1]);
        return 1;
    }
    if (staging_mode) return probe_d3d11_staging(adapter, width, height, argc == 5);
    if (wcscmp(argv[1], L"d3d9") == 0) return probe_d3d9(desktop, output);
    if (wcscmp(argv[1], L"d3d9-readback") == 0) return probe_d3d9(desktop, output, 1);
    if (wcscmp(argv[1], L"d3d9-draw") == 0) return probe_d3d9(desktop, output, 2);
    if (wcscmp(argv[1], L"d3d9-indexed") == 0) return probe_d3d9(desktop, output, 3);
    if (wcscmp(argv[1], L"d3d9-blend") == 0) return probe_d3d9(desktop, output, 4);
    if (wcscmp(argv[1], L"d3d9-depth") == 0) return probe_d3d9(desktop, output, 5);
    if (wcscmp(argv[1], L"d3d9-stencil") == 0) return probe_d3d9(desktop, output, 6);
    if (wcscmp(argv[1], L"d3d9-lines") == 0) return probe_d3d9(desktop, output, 7);
    if (wcscmp(argv[1], L"d3d9-colorfill") == 0) return probe_d3d9_colorfill(desktop, output);
    if (wcscmp(argv[1], L"d3d10") == 0) return probe_d3d10(adapter);
    if (wcscmp(argv[1], L"d3d11") == 0) return probe_d3d11(adapter, false);
    if (wcscmp(argv[1], L"d3d11-fl11") == 0) return probe_d3d11(adapter, true);
    if (wcscmp(argv[1], L"d3d12") == 0) return probe_d3d12(adapter);
    if (wcscmp(argv[1], L"opengl") == 0) return probe_gl(desktop);
    if (wcscmp(argv[1], L"primary") == 0) return make_primary(output);
    fprintf(stderr, "unknown API\n");
    return 2;
}
#else
int wmain(int argc, wchar_t **argv)
{
    return wow64_main(argc, argv);
}
#endif
