#include "osvgpu/compiler.h"

template<typename T>
struct spirv_com {
    T *ptr = nullptr;
    ~spirv_com() { if (ptr) ptr->Release(); }
    T *operator->() const { return ptr; }
};

struct spirv_module {
    uint32_t words[4096];
    uint32_t dwords;

    bool read(const wchar_t *path)
    {
        FILE *file = _wfopen(path, L"rb");
        if (!file) return false;
        const size_t bytes = fread(words, 1, sizeof(words), file);
        const bool valid = bytes >= 20 && !(bytes % sizeof(words[0])) &&
            words[0] == 0x07230203 && feof(file) && !ferror(file);
        dwords = static_cast<uint32_t>(bytes / sizeof(words[0]));
        return fclose(file) == 0 && valid;
    }
};

static void WINAPI invoke_spirv_draw(void *object)
{
    static_cast<ID3D10Device *>(object)->Draw(3, 0);
}

static int spirv_probe(int argc, wchar_t **argv)
{
    if (argc != 9) {
        fputs("Usage: --spirv VS.spv FS.spv UMD-SHA256 COMPILER-SHA256 passthrough-VS.dxbc color-PS.dxbc staging.rgba\n", stderr);
        return 2;
    }
    BYTE umd_digest[32]{}, compiler_digest[32]{};
    spirv_module vs{}, fs{};
    shader_bytecode runtime_vs{}, runtime_ps{};
    if (!read_digest(argv[4], umd_digest) || !read_digest(argv[5], compiler_digest) ||
        !vs.read(argv[2]) || !fs.read(argv[3]) ||
        !read_shader(argv[6], runtime_vs) || !read_shader(argv[7], runtime_ps)) {
        fputs("Invalid candidate digest or SPIR-V fixture\n", stderr);
        return 2;
    }
    spirv_com<IDXGIFactory> factory;
    CHECK(CreateDXGIFactory(__uuidof(IDXGIFactory), reinterpret_cast<void **>(&factory.ptr)));
    spirv_com<IDXGIAdapter> adapter;
    CHECK(select_adapter(*factory.ptr, adapter.ptr));
    DXGI_ADAPTER_DESC desc{};
    CHECK(adapter->GetDesc(&desc));
    kmt_umd_filename registration{};
    osvgpu_module_identity umd, compiler;
    constexpr WCHAR umd_name[] = L"osvgpu-wddm-umd.dll";
    constexpr WCHAR compiler_name[] = L"osvgpu-shader-compiler.dll";
    if (!dx10_registration(desc.AdapterLuid, registration) ||
        !umd.verify(registration.path, umd_digest) ||
        GetModuleHandleW(umd_name) || GetModuleHandleW(compiler_name)) {
        fputs("Selected adapter DX10 UMD registration or candidate identity check failed\n", stderr);
        return 1;
    }
    WCHAR sibling[ARRAYSIZE(umd.path)];
    wcscpy(sibling, umd.path);
    WCHAR *end = wcsrchr(sibling, L'\\');
    if (!end || static_cast<size_t>(end + 1 - sibling) + ARRAYSIZE(compiler_name) > ARRAYSIZE(sibling))
        return 1;
    wcscpy(end + 1, compiler_name);
    if (!compiler.verify(sibling, compiler_digest)) {
        fputs("Sibling compiler identity check failed\n", stderr);
        return 1;
    }
    printf("Selected LUID=%08lx:%08lx DX10 UMD=%ls SHA-256=%ls compiler=%ls SHA-256=%ls\n",
        static_cast<unsigned long>(desc.AdapterLuid.HighPart), desc.AdapterLuid.LowPart,
        umd.path, argv[4], compiler.path, argv[5]);

    if (!SetEnvironmentVariableW(L"OSVGPU_SPIRV_DRAW_QUALIFY", L"1")) return 1;
    spirv_com<ID3D10Device> device;
    CHECK(D3D10CreateDevice(adapter.ptr, D3D10_DRIVER_TYPE_HARDWARE, nullptr,
        D3D10_CREATE_DEVICE_SINGLETHREADED, D3D10_SDK_VERSION, &device.ptr));
    if (!SetEnvironmentVariableW(L"OSVGPU_SPIRV_DRAW_QUALIFY", nullptr)) return 1;
    HMODULE module = GetModuleHandleW(umd_name);
    if (!osvgpu_test_adapter_identity(device.ptr, adapter.ptr, false) || !umd.is_mapped_as(module))
        return 1;
    using device_receipt_fn = UINT64 (WINAPI *)();
    using qualify_fn = HRESULT (WINAPI *)(UINT64, const osvgpu_spirv_request *,
        const osvgpu_spirv_request *, void (WINAPI *)(void *), void *, UINT64 *);
    const auto receipt = system_export<device_receipt_fn>(module, "OsvgpuSpirvDeviceReceipt");
    const UINT64 expected_device = receipt ? receipt() : 0;
    const auto qualify = system_export<qualify_fn>(module, "OsvgpuQualifySpirvDraw");
    if (!qualify || !expected_device) {
        fputs("Missing SPIR-V qualification export or unique CreateDevice receipt\n", stderr);
        return 1;
    }

    // Valid D3D state brings Draw through the runtime. The private UMD
    // callback selects the linked SPIR-V pair instead of these DXBC shaders.
    spirv_com<ID3D10VertexShader> vs_state;
    spirv_com<ID3D10PixelShader> ps_state;
    spirv_com<ID3D10InputLayout> layout;
    CHECK(device->CreateVertexShader(runtime_vs.data, runtime_vs.size, &vs_state.ptr));
    CHECK(device->CreatePixelShader(runtime_ps.data, runtime_ps.size, &ps_state.ptr));
    const D3D10_INPUT_ELEMENT_DESC position{
        "POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D10_INPUT_PER_VERTEX_DATA, 0,
    };
    CHECK(device->CreateInputLayout(&position, 1, runtime_vs.data, runtime_vs.size, &layout.ptr));

    constexpr UINT w = 32, h = 24;
    const float triangle[3][4] = {{-1,-1,0.5,1}, {1,-1,0.5,1}, {1,1,0.5,1}};
    const D3D10_BUFFER_DESC buffer_desc{sizeof(triangle), D3D10_USAGE_IMMUTABLE,
        D3D10_BIND_VERTEX_BUFFER, 0, 0};
    const D3D10_SUBRESOURCE_DATA data{triangle, 0, 0};
    spirv_com<ID3D10Buffer> vertices;
    CHECK(device->CreateBuffer(&buffer_desc, &data, &vertices.ptr));

    D3D10_TEXTURE2D_DESC texture{};
    texture.Width = w;
    texture.Height = h;
    texture.MipLevels = texture.ArraySize = texture.SampleDesc.Count = 1;
    texture.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    texture.BindFlags = D3D10_BIND_RENDER_TARGET;
    spirv_com<ID3D10Texture2D> target, staging;
    spirv_com<ID3D10RenderTargetView> view;
    CHECK(device->CreateTexture2D(&texture, nullptr, &target.ptr));
    CHECK(device->CreateRenderTargetView(target.ptr, nullptr, &view.ptr));
    texture.BindFlags = 0;
    texture.Usage = D3D10_USAGE_STAGING;
    texture.CPUAccessFlags = D3D10_CPU_ACCESS_READ;
    CHECK(device->CreateTexture2D(&texture, nullptr, &staging.ptr));

    const UINT stride = sizeof(triangle[0]), offset = 0;
    const D3D10_VIEWPORT viewport{2, 3, 24, 16, 0.0f, 1.0f};
    device->RSSetViewports(1, &viewport);
    device->IASetInputLayout(layout.ptr);
    device->VSSetShader(vs_state.ptr);
    device->PSSetShader(ps_state.ptr);
    device->OMSetRenderTargets(1, &view.ptr, nullptr);
    device->IASetVertexBuffers(0, 1, &vertices.ptr, &stride, &offset);
    device->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    const osvgpu_spirv_request vertex{sizeof(vertex), OSVGPU_SPIRV_ABI, OSVGPU_SPIRV_VERTEX,
        89, vs.dwords, 12, vs.words, "copyPosition"};
    const osvgpu_spirv_request fragment{sizeof(fragment), OSVGPU_SPIRV_ABI, OSVGPU_SPIRV_FRAGMENT,
        89, fs.dwords, 5, fs.words, "shade"};
    UINT64 drawn_device = 0;
    CHECK(qualify(expected_device, &vertex, &fragment, invoke_spirv_draw, device.ptr, &drawn_device));
    if (drawn_device != expected_device) {
        fputs("SPIR-V draw receipt does not match the qualified device\n", stderr);
        return 1;
    }
    if (!compiler.is_mapped_as(GetModuleHandleW(compiler_name))) return 1;
    puts("Verified production Draw DDI submission through the runtime context");
    CHECK(device->GetDeviceRemovedReason());
    device->OMSetRenderTargets(0, nullptr, nullptr);
    device->CopyResource(staging.ptr, target.ptr);
    D3D10_MAPPED_TEXTURE2D map{};
    CHECK(staging->Map(0, D3D10_MAP_READ, 0, &map));
    BYTE image[h][w * 4];
    const bool valid_map = map.pData && map.RowPitch >= sizeof(image[0]);
    if (valid_map)
        for (UINT y = 0; y < h; ++y)
            memcpy(image[y], static_cast<const BYTE *>(map.pData) + y * map.RowPitch, sizeof(image[y]));
    staging->Unmap(0);
    CHECK(device->GetDeviceRemovedReason());
    if (!valid_map) return 1;

    HANDLE file = CreateFileW(argv[8], GENERIC_WRITE, 0, nullptr, CREATE_NEW,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return 1;
    DWORD bytes = 0;
    const BOOL written = WriteFile(file, image, sizeof(image), &bytes, nullptr);
    if (!CloseHandle(file) || !written || bytes != sizeof(image)) return 1;
    printf("Synchronized staging readback: %ls (%zu RGBA8 bytes)\n", argv[8], sizeof(image));
    device->ClearState();
    return 0;
}
