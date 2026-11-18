#include <windows.h>
#include <GL/gl.h>
#include <d3d11.h>
#include <dxgi.h>
#include <new>
#include <string.h>
#include "osvgpu_gl_icd_abi.h"

// Experimental amd64 installable client driver for one offscreen clear fixture.
namespace {
constexpr UINT width = 32, height = 16;
struct Context {
    HDC dc;
    volatile LONG owner = 0;
    ID3D11Device *device = nullptr;
    ID3D11DeviceContext *immediate = nullptr;
    ID3D11Texture2D *target = nullptr, *readback = nullptr;
    ID3D11RenderTargetView *view = nullptr;
    GLfloat color[4] = {};
    GLenum error = GL_NO_ERROR;
    bool cleared = false;

    ~Context()
    {
        if (view) view->Release();
        if (readback) readback->Release();
        if (target) target->Release();
        if (immediate) immediate->Release();
        if (device) device->Release();
    }

    bool initialize()
    {
        IDXGIFactory1 *factory = nullptr;
        if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1),
                reinterpret_cast<void **>(&factory))))
            return false;
        HRESULT hr = DXGI_ERROR_NOT_FOUND;
        IDXGIAdapter1 *adapter = nullptr;
        for (UINT i = 0; factory->EnumAdapters1(i, &adapter) == S_OK; ++i) {
            DXGI_ADAPTER_DESC1 desc = {};
            if (SUCCEEDED(adapter->GetDesc1(&desc)) && desc.VendorId == 0x10de &&
                desc.DeviceId == 0x26b1 && desc.SubSysId == 0x170e10de &&
                !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) &&
                wcsstr(desc.Description, L"Open Source vGPU")) {
                const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_10_0;
                hr = D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                    D3D11_CREATE_DEVICE_BGRA_SUPPORT, &level, 1, D3D11_SDK_VERSION,
                    &device, nullptr, &immediate);
                adapter->Release();
                break;
            }
            adapter->Release();
        }
        factory->Release();
        if (FAILED(hr))
            return false;

        D3D11_TEXTURE2D_DESC desc = {};
        desc.Width = width;
        desc.Height = height;
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET;
        if (FAILED(device->CreateTexture2D(&desc, nullptr, &target)) ||
            FAILED(device->CreateRenderTargetView(target, nullptr, &view)))
            return false;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        return SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &readback));
    }
};

thread_local Context *current = nullptr;

void set_error(GLenum error)
{
    if (current && current->error == GL_NO_ERROR)
        current->error = error;
}

ULONG_PTR APIENTRY unsupported()
{
    set_error(GL_INVALID_OPERATION);
    return 0;
}

GLenum APIENTRY get_error()
{
    if (!current)
        return GL_NO_ERROR;
    const GLenum error = current->error;
    current->error = GL_NO_ERROR;
    return error;
}

const GLubyte *APIENTRY get_string(GLenum name)
{
    switch (name) {
    case GL_VENDOR: return reinterpret_cast<const GLubyte *>("Open Source vGPU Project");
    case GL_RENDERER: return reinterpret_cast<const GLubyte *>("OSVGPU hardware ICD (D3D11 clear-only)");
    case GL_VERSION: return reinterpret_cast<const GLubyte *>("1.1 OSVGPU clear-only prototype");
    case GL_EXTENSIONS: return reinterpret_cast<const GLubyte *>("");
    default:
        set_error(GL_INVALID_ENUM);
        return nullptr;
    }
}

void APIENTRY clear_color(GLclampf r, GLclampf g, GLclampf b, GLclampf a)
{
    const GLfloat values[] = {r, g, b, a};
    for (UINT i = 0; i < ARRAYSIZE(values); ++i) {
        const GLfloat value = values[i];
        current->color[i] = !(value > 0.0f) ? 0.0f : value > 1.0f ? 1.0f : value;
    }
}

void APIENTRY clear(GLbitfield mask)
{
    if (mask & ~(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT |
                 GL_ACCUM_BUFFER_BIT)) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    if (mask & GL_COLOR_BUFFER_BIT) {
        current->immediate->ClearRenderTargetView(current->view, current->color);
        current->cleared = true;
    }
}

void APIENTRY flush()
{
    current->immediate->Flush();
}

D3D11_MAPPED_SUBRESOURCE map_target()
{
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    current->immediate->CopyResource(current->readback, current->target);
    if (FAILED(current->immediate->Map(current->readback, 0, D3D11_MAP_READ, 0, &mapped)))
        set_error(GL_INVALID_OPERATION);
    return mapped;
}

void APIENTRY finish()
{
    if (current->cleared && map_target().pData)
        current->immediate->Unmap(current->readback, 0);
}

void APIENTRY read_pixels(GLint x, GLint y, GLsizei w, GLsizei h,
                          GLenum format, GLenum type, GLvoid *pixels)
{
    if (format != GL_RGBA || type != GL_UNSIGNED_BYTE) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    if (x < 0 || y < 0 || w < 0 || h < 0 || x > static_cast<GLint>(width) ||
        y > static_cast<GLint>(height) || w > static_cast<GLint>(width) - x ||
        h > static_cast<GLint>(height) - y) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    if (w == 0 || h == 0)
        return;
    if (!pixels || !current->cleared) {
        set_error(GL_INVALID_OPERATION);
        return;
    }
    const D3D11_MAPPED_SUBRESOURCE mapped = map_target();
    if (!mapped.pData)
        return;
    const auto *src = static_cast<const BYTE *>(mapped.pData);
    auto *dst = static_cast<BYTE *>(pixels);
    for (GLint row = 0; row < h; ++row) {
        memcpy(dst, src + (height - 1 - y - row) * mapped.RowPitch + x * 4, w * 4);
        dst += w * 4;
    }
    current->immediate->Unmap(current->readback, 0);
}

const osvgpu_gl_dispatch &dispatch()
{
    // Windows ICD OpenGL 1.1 client table uses fixed entry ordinals.
    static const osvgpu_gl_dispatch table = [] {
        osvgpu_gl_dispatch entries = {OSVGPU_GL_DISPATCH_COUNT, {}};
        for (PROC &slot : entries.slots)
            slot = reinterpret_cast<PROC>(unsupported);
        entries.slots[OSVGPU_GL_CLEAR] = reinterpret_cast<PROC>(clear);
        entries.slots[OSVGPU_GL_CLEAR_COLOR] = reinterpret_cast<PROC>(clear_color);
        entries.slots[OSVGPU_GL_FINISH] = reinterpret_cast<PROC>(finish);
        entries.slots[OSVGPU_GL_FLUSH] = reinterpret_cast<PROC>(flush);
        entries.slots[OSVGPU_GL_READ_PIXELS] = reinterpret_cast<PROC>(read_pixels);
        entries.slots[OSVGPU_GL_GET_ERROR] = reinterpret_cast<PROC>(get_error);
        entries.slots[OSVGPU_GL_GET_STRING] = reinterpret_cast<PROC>(get_string);
        return entries;
    }();
    return table;
}
}

#define ICD extern "C" __declspec(dllexport)

ICD LONG APIENTRY DrvDescribePixelFormat(HDC, LONG index, ULONG bytes,
                                         PIXELFORMATDESCRIPTOR *out)
{
    if (!out)
        return 1;
    if (index != 1 || bytes < sizeof(*out))
        return 0;
    PIXELFORMATDESCRIPTOR format = {};
    format.nSize = sizeof(format);
    format.nVersion = 1;
    format.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL;
    format.iPixelType = PFD_TYPE_RGBA;
    format.cColorBits = 32;
    format.cRedBits = format.cGreenBits = format.cBlueBits = format.cAlphaBits = 8;
    format.cGreenShift = 8;
    format.cBlueShift = 16;
    format.cAlphaShift = 24;
    *out = format;
    return 1;
}

ICD BOOL APIENTRY DrvSetPixelFormat(HDC dc, LONG index)
{
    return dc && index == 1;
}

ICD Context *APIENTRY DrvCreateContext(HDC dc)
{
    Context *context = new (std::nothrow) Context{dc};
    if (context && context->initialize())
        return context;
    delete context;
    return nullptr;
}

ICD Context *APIENTRY DrvCreateLayerContext(HDC dc, INT layer)
{
    return layer == 0 ? DrvCreateContext(dc) : nullptr;
}

ICD BOOL APIENTRY DrvDeleteContext(Context *context)
{
    if (!context || InterlockedCompareExchange(&context->owner, -1, 0) != 0)
        return FALSE;
    delete context;
    return TRUE;
}

ICD BOOL APIENTRY DrvReleaseContext(Context *context)
{
    if (!context || current != context)
        return FALSE;
    current = nullptr;
    InterlockedExchange(&context->owner, 0);
    return TRUE;
}

ICD const osvgpu_gl_dispatch *APIENTRY DrvSetContext(HDC dc, Context *context, osvgpu_gl_set_dispatch)
{
    if (!context || context->dc != dc)
        return nullptr;
    if (current == context)
        return &dispatch();
    if (InterlockedCompareExchange(&context->owner, 1, 0) != 0)
        return nullptr;
    if (current)
        DrvReleaseContext(current);
    current = context;
    return &dispatch();
}

ICD BOOL APIENTRY DrvValidateVersion(ULONG version) { return version == 1; }
ICD PROC APIENTRY DrvGetProcAddress(LPCSTR) { return nullptr; }
ICD void APIENTRY DrvSetCallbackProcs(INT, PROC *) {}
ICD BOOL APIENTRY DrvSwapBuffers(HDC) { return FALSE; }
ICD BOOL APIENTRY DrvCopyContext(Context *, Context *, UINT) { return FALSE; }
ICD BOOL APIENTRY DrvShareLists(Context *, Context *) { return FALSE; }
ICD BOOL APIENTRY DrvDescribeLayerPlane(HDC, INT, INT, UINT, LPLAYERPLANEDESCRIPTOR)
{
    return FALSE;
}
ICD int APIENTRY DrvGetLayerPaletteEntries(HDC, INT, INT, INT, COLORREF *) { return 0; }
ICD int APIENTRY DrvSetLayerPaletteEntries(HDC, INT, INT, INT, const COLORREF *) { return 0; }
ICD BOOL APIENTRY DrvRealizeLayerPalette(HDC, INT, BOOL) { return FALSE; }
ICD BOOL APIENTRY DrvSwapLayerBuffers(HDC, UINT) { return FALSE; }
