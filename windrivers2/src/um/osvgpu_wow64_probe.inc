// Included by the x86 build of osvgpu_api_probe.cpp.
static_assert(sizeof(void *) == 4, "The WoW64 probe must be built for x86");

bool pin_module(const wchar_t *path, const wchar_t *hash, osvgpu_module_identity &identity)
{
    BYTE digest[32]{};
    if (wcslen(hash) != 2 * sizeof(digest))
        return false;
    for (size_t i = 0; i < 2 * sizeof(digest); ++i) {
        const wchar_t c = hash[i];
        unsigned nibble;
        if (c >= L'0' && c <= L'9') nibble = c - L'0';
        else if (c >= L'a' && c <= L'f') nibble = c - L'a' + 10;
        else if (c >= L'A' && c <= L'F') nibble = c - L'A' + 10;
        else return false;
        digest[i / 2] = static_cast<BYTE>((digest[i / 2] << 4) | nibble);
    }
    if (!identity.verify(path, digest) || !identity.is_x86()) {
        fprintf(stderr, "Cannot verify x86 image %ls SHA256=%ls\n", path, hash);
        return false;
    }
    printf("Pinned=%ls Machine=I386 SHA256=%ls\n", identity.path, hash);
    return true;
}

struct shader_code {
    BYTE data[4096];
    size_t size;
};

bool read_shader(const wchar_t *path, shader_code &code)
{
    FILE *file = _wfopen(path, L"rb");
    if (!file) return false;
    code.size = fread(code.data, 1, sizeof(code.data), file);
    const bool valid = code.size >= 32 && !memcmp(code.data, "DXBC", 4) &&
        feof(file) && !ferror(file);
    return fclose(file) == 0 && valid;
}

// Same POSITION/COLOR layout and oversized red triangle as the D3D10 draw test.
#define DRAW_TRY(call) do { \
    const HRESULT hr = (call); \
    if (FAILED(hr)) { \
        printf("%s failed: 0x%08lx\n", #call, static_cast<unsigned long>(hr)); \
        return false; \
    } \
} while (0)

template<class T> struct com_object {
    T *ptr = nullptr;
    ~com_object() { if (ptr) ptr->Release(); }
};

bool draw_and_read(ID3D10Device *device, const shader_code &vs_code, const shader_code &ps_code)
{
    constexpr UINT width = 64, height = 32;
    com_object<ID3D10VertexShader> vs;
    com_object<ID3D10PixelShader> ps;
    com_object<ID3D10InputLayout> layout;
    com_object<ID3D10Buffer> vertices;
    com_object<ID3D10Texture2D> target, staging;
    com_object<ID3D10RenderTargetView> view;
    com_object<ID3D10RasterizerState> raster;

    DRAW_TRY(device->CreateVertexShader(vs_code.data, vs_code.size, &vs.ptr));
    DRAW_TRY(device->CreatePixelShader(ps_code.data, ps_code.size, &ps.ptr));
    const D3D10_INPUT_ELEMENT_DESC elements[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D10_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16, D3D10_INPUT_PER_VERTEX_DATA, 0},
    };
    DRAW_TRY(device->CreateInputLayout(elements, ARRAYSIZE(elements), vs_code.data,
                                       vs_code.size, &layout.ptr));
    const FLOAT triangle[][8] = {
        {-1, -1, 0, 1, 1, 0, 0, 1}, {-1, 3, 0, 1, 1, 0, 0, 1}, {3, -1, 0, 1, 1, 0, 0, 1},
    };
    D3D10_BUFFER_DESC buffer{};
    buffer.ByteWidth = sizeof(triangle);
    buffer.Usage = D3D10_USAGE_IMMUTABLE;
    buffer.BindFlags = D3D10_BIND_VERTEX_BUFFER;
    const D3D10_SUBRESOURCE_DATA initial{triangle, 0, 0};
    DRAW_TRY(device->CreateBuffer(&buffer, &initial, &vertices.ptr));
    D3D10_TEXTURE2D_DESC texture{};
    texture.Width = width;
    texture.Height = height;
    texture.MipLevels = texture.ArraySize = 1;
    texture.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    texture.SampleDesc.Count = 1;
    texture.BindFlags = D3D10_BIND_RENDER_TARGET;
    DRAW_TRY(device->CreateTexture2D(&texture, nullptr, &target.ptr));
    DRAW_TRY(device->CreateRenderTargetView(target.ptr, nullptr, &view.ptr));
    texture.Usage = D3D10_USAGE_STAGING;
    texture.BindFlags = 0;
    texture.CPUAccessFlags = D3D10_CPU_ACCESS_READ;
    DRAW_TRY(device->CreateTexture2D(&texture, nullptr, &staging.ptr));
    D3D10_RASTERIZER_DESC raster_desc{};
    raster_desc.FillMode = D3D10_FILL_SOLID;
    raster_desc.CullMode = D3D10_CULL_NONE;
    raster_desc.DepthClipEnable = TRUE;
    DRAW_TRY(device->CreateRasterizerState(&raster_desc, &raster.ptr));

    const D3D10_VIEWPORT viewport{0, 0, width, height, 0, 1};
    const UINT stride = sizeof(triangle[0]), offset = 0;
    device->OMSetRenderTargets(1, &view.ptr, nullptr);
    device->RSSetState(raster.ptr);
    device->RSSetViewports(1, &viewport);
    device->IASetInputLayout(layout.ptr);
    device->IASetVertexBuffers(0, 1, &vertices.ptr, &stride, &offset);
    device->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    device->VSSetShader(vs.ptr);
    device->PSSetShader(ps.ptr);
    const FLOAT blue[4] = {0, 0, 1, 1};
    device->ClearRenderTargetView(view.ptr, blue);
    device->Draw(3, 0);
    DRAW_TRY(device->GetDeviceRemovedReason());
    device->CopyResource(staging.ptr, target.ptr);
    device->Flush();
    D3D10_MAPPED_TEXTURE2D map{};
    DRAW_TRY(staging.ptr->Map(0, D3D10_MAP_READ, 0, &map));
    const BYTE red[] = {255, 0, 0, 255};
    const bool valid_pitch = map.pData && map.RowPitch >= width * sizeof(red) &&
        map.RowPitch <= (SIZE_MAX - width * sizeof(red)) / (height - 1);
    UINT bad = 0;
    if (valid_pitch) {
        for (UINT y = 0; y < height; ++y) {
            const BYTE *row = static_cast<const BYTE *>(map.pData) + y * map.RowPitch;
            for (UINT x = 0; x < width; ++x)
                bad += memcmp(row + x * sizeof(red), red, sizeof(red)) != 0;
        }
    }
    staging.ptr->Unmap(0);
    printf("ShaderReadback Pixels=%u Pitch=%u Bad=%u ValidPitch=%u\n",
           width * height, map.RowPitch, bad, static_cast<unsigned>(valid_pitch));
    DRAW_TRY(device->GetDeviceRemovedReason());
    return valid_pitch && bad == 0;
}
#undef DRAW_TRY

bool read_wow64_receipt(const osvgpu_module_identity &umd, osvgpu_wow64_draw_receipt &receipt)
{
    const HMODULE module = GetModuleHandleW(umd_name);
    if (!umd.is_mapped_as(module))
        return false;
    const auto read = reinterpret_cast<osvgpu_wow64_draw_receipt_fn>(
        reinterpret_cast<void *>(GetProcAddress(module, "OsvgpuWow64DrawReceipt")));
    return read && read(&receipt) && receipt.created;
}

int probe_d3d10_wow64(IDXGIAdapter *adapter, const osvgpu_module_identity &umd,
                     const osvgpu_module_identity &compiler,
                     const wchar_t *vs_path, const wchar_t *ps_path)
{
    shader_code vs{}, ps{};
    if (!read_shader(vs_path, vs) || !read_shader(ps_path, ps))
        return verdict("d3d10-draw", false, "expected colour.hlsl VS and PS DXBC");
    if (!SetEnvironmentVariableW(L"OSVGPU_WOW64_DRAW_RECEIPTS", L"1"))
        return verdict("d3d10-draw", false, "cannot enable draw receipts");
    com_object<ID3D10Device> device;
    const HRESULT hr = create_d3d10_hardware_device(adapter, &device.ptr);
    printf("D3D10CreateDevice=0x%08lx\n", static_cast<unsigned long>(hr));
    if (FAILED(hr) || !device.ptr || fallback_loaded() ||
        !osvgpu_test_adapter_identity(device.ptr, adapter, false))
        return verdict("d3d10-draw", false, "native device creation");
    osvgpu_wow64_draw_receipt before{}, after{};
    if (!read_wow64_receipt(umd, before) || before.drawn || before.draws || before.compiler)
        return verdict("d3d10-draw", false, "missing unique native device receipt");
    const bool pixels = draw_and_read(device.ptr, vs, ps);
    const bool receipt = read_wow64_receipt(umd, after) &&
        after.created == before.created && after.drawn == before.created && after.draws == 1;
    const bool compiled = receipt && compiler.is_mapped_as(after.compiler);
    printf("DrawReceipt=%s BoundShaderCompiler=%s\n", receipt ? "PASS" : "FAIL",
           compiled ? "PASS" : "FAIL");
    const bool fallback = fallback_loaded();
    return verdict("d3d10-draw", pixels && receipt && compiled && !fallback,
                   "native shader draw and readback");
}

int wow64_main(int argc, wchar_t **argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    const bool d3d9 = argc == 5 && wcscmp(argv[1], L"d3d9-hal") == 0;
    const bool d3d10 = argc == 9 && wcscmp(argv[1], L"d3d10-draw") == 0;
    if (!d3d9 && !d3d10) {
        fputs("Usage: osvgpu-wow64-probe d3d9-hal LUID UMD SHA256\n"
              "       osvgpu-wow64-probe d3d10-draw LUID UMD SHA256 COMPILER SHA256 VS PS\n"
              "LUID format is hhhhhhhh:llllllll. Shader inputs are colour.hlsl SM4 DXBC.\n",
              stderr);
        return 2;
    }
    const char *api = d3d9 ? "d3d9-hal" : "d3d10-draw";
    BOOL wow64 = FALSE;
    if (!IsWow64Process(GetCurrentProcess(), &wow64) || !wow64)
        return verdict(api, false, "requires an x86 process under WoW64");
    if (GetModuleHandleW(umd_name) || GetModuleHandleW(compiler_name) || fallback_loaded())
        return verdict(api, false, "unexpected module before adapter discovery");

    osvgpu_module_identity umd, compiler;
    if (!pin_module(argv[3], argv[4], umd) ||
        (d3d10 && !pin_module(argv[5], argv[6], compiler)))
        return verdict(api, false, "package identity");
    com_object<IDXGIAdapter> adapter;
    RECT desktop{};
    wchar_t output[32]{};
    if (!find_adapter(&adapter.ptr, &desktop, output, argv[2]))
        return verdict(api, false, "exact OSVGPU adapter not found");
    DXGI_ADAPTER_DESC desc{};
    if (FAILED(adapter.ptr->GetDesc(&desc)))
        return verdict(api, false, "cannot read the selected adapter");
    return d3d9 ? probe_d3d9(desktop, output, desc.AdapterLuid, umd) :
        probe_d3d10_wow64(adapter.ptr, umd, compiler, argv[7], argv[8]);
}
