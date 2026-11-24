// Offscreen qualification for tests/shaders/geometry-passthrough.hlsl.
#include <windows.h>
#include <d3d10.h>
#include <bcrypt.h>
#include <stdio.h>
#include <string.h>
#include "osvgpu_test_adapter.hpp"

#define CHECK(call) do { \
    const HRESULT status = (call); \
    if (FAILED(status)) { \
        printf("%s failed: 0x%08lx\n", #call, static_cast<unsigned long>(status)); \
        return 1; \
    } \
} while (0)

static constexpr UINT width = 64, height = 32;
static constexpr float clip_x(int x) { return 2.0f * x / width - 1.0f; }
static constexpr float clip_y(int y) { return 1.0f - 2.0f * y / height; }
static constexpr float vertices[][4] = {
    {clip_x(6), clip_y(24), 0.5f, 1.0f},
    {clip_x(13), clip_y(8), 0.5f, 1.0f},
    {clip_x(24), clip_y(24), 0.5f, 1.0f},
    {clip_x(30), clip_y(24), 0.5f, 1.0f},
    {clip_x(48), clip_y(24), 0.5f, 1.0f},
    {clip_x(37), clip_y(8), 0.5f, 1.0f},
};

enum class footprint { ordinary, reversed, clear };
static constexpr BYTE foreground[] = {255, 64, 0, 255};

struct shader_bytecode {
    BYTE data[4096];
    size_t size;
};

static bool read_shader(const wchar_t *path, shader_bytecode &shader)
{
    FILE *file = _wfopen(path, L"rb");
    if (!file) return false;
    shader.size = fread(shader.data, 1, sizeof(shader.data), file);
    const bool valid = shader.size >= 32 && !memcmp(shader.data, "DXBC", 4) &&
        feof(file) && !ferror(file);
    return fclose(file) == 0 && valid;
}

static bool check_pixels(const char *name, const D3D10_MAPPED_TEXTURE2D &map,
    const BYTE (&background)[4], footprint expected_footprint, bool report = true)
{
    if (!map.pData || map.RowPitch < width * 4) return false;
    UINT mismatches = 0, covered = 0;
    for (int y = 0; y < static_cast<int>(height); ++y) {
        const BYTE *row = static_cast<const BYTE *>(map.pData) + y * map.RowPitch;
        for (int x = 0; x < static_cast<int>(width); ++x) {
            // Screen vertices are (6,24), (13,8), (24,24).
            // Doubled coordinates put pixel centers at odd coordinates.
            const int shift = expected_footprint == footprint::reversed ? 24 : 0;
            const int dx = 2 * (x - shift) + 1 - 26;
            const int dy = 2 * y + 1 - 16;
            const bool inside = expected_footprint != footprint::clear && y >= 8 && y < 24 &&
                -7 * dy < 16 * dx && 16 * dx < 11 * dy;
            covered += inside;
            const BYTE *expected = inside ? foreground : background;
            const BYTE *pixel = row + 4 * x;
            if (!memcmp(pixel, expected, 4)) continue;
            if (mismatches++ < 4 && report)
                printf("%s (%d,%d) got %u,%u,%u,%u expected %u,%u,%u,%u\n",
                    name, x, y, pixel[0], pixel[1], pixel[2], pixel[3],
                    expected[0], expected[1], expected[2], expected[3]);
        }
    }
    if (report)
        printf("%s pixels=%u expected_covered=%u mismatches=%u\n",
            name, width * height, covered, mismatches);
    return covered == (expected_footprint == footprint::clear ? 0u : 144u) && mismatches == 0;
}

// The same enumeration and ownership logic is exercised without starting DXGI.
template<typename Factory, typename Adapter>
static HRESULT select_adapter(Factory &factory, Adapter *&selected)
{
    selected = nullptr;
    for (UINT i = 0;; ++i) {
        Adapter *candidate = nullptr;
        HRESULT status = factory.EnumAdapters(i, &candidate);
        if (status == DXGI_ERROR_NOT_FOUND && selected) return S_OK;
        if (SUCCEEDED(status)) {
            DXGI_ADAPTER_DESC desc{};
            status = candidate->GetDesc(&desc);
            if (SUCCEEDED(status) && desc.VendorId == 0x10de && desc.DeviceId == 0x26b1) {
                if (!selected) {
                    selected = candidate;
                    continue;
                }
                status = HRESULT_FROM_WIN32(ERROR_DUP_NAME);
            }
            candidate->Release();
        }
        if (FAILED(status)) {
            if (selected) selected->Release();
            selected = nullptr;
            return status;
        }
    }
}

// Native x64 D3DKMT ABI, as in osvgpu_api_probe.cpp.
struct kmt_open_adapter { LUID luid; ULONG adapter; };
struct kmt_close_adapter { ULONG adapter; };
struct kmt_query_adapter { ULONG adapter; ULONG type; void *data; ULONG size; };
struct kmt_umd_filename { ULONG version; WCHAR path[MAX_PATH]; };

template<typename Fn>
static Fn system_export(HMODULE module, const char *name)
{
    return reinterpret_cast<Fn>(reinterpret_cast<void *>(GetProcAddress(module, name)));
}

static bool dx10_registration(const LUID &luid, kmt_umd_filename &name)
{
    HMODULE gdi = GetModuleHandleW(L"gdi32.dll");
    if (!gdi) return false;
    const auto open = system_export<LONG (WINAPI *)(kmt_open_adapter *)>(gdi, "D3DKMTOpenAdapterFromLuid");
    const auto query = system_export<LONG (WINAPI *)(const kmt_query_adapter *)>(gdi, "D3DKMTQueryAdapterInfo");
    const auto close = system_export<LONG (WINAPI *)(const kmt_close_adapter *)>(gdi, "D3DKMTCloseAdapter");
    if (!open || !query || !close) return false;
    kmt_open_adapter opened{luid, 0};
    if (open(&opened) != 0) return false;
    name = {1, {}}; // KMTUMDVERSION_DX10
    const kmt_query_adapter args{opened.adapter, 1, &name, sizeof(name)}; // KMTQAITYPE_UMDRIVERNAME
    const LONG status = query(&args);
    const kmt_close_adapter closing{opened.adapter};
    const LONG closed = close(&closing);
    bool terminated = false;
    for (WCHAR ch : name.path) terminated |= ch == L'\0';
    return status == 0 && closed == 0 && terminated &&
        ((name.path[0] && name.path[1] == L':' && name.path[2] == L'\\') ||
         (name.path[0] == L'\\' && name.path[1] == L'\\'));
}

static bool read_digest(const wchar_t *hex, BYTE (&digest)[32])
{
    if (wcslen(hex) != 64) return false;
    for (unsigned i = 0; i < 64; ++i) {
        wchar_t digit = hex[i];
        if (digit >= L'A' && digit <= L'F') digit += L'a' - L'A';
        if (digit >= L'0' && digit <= L'9') digit -= L'0';
        else if (digit >= L'a' && digit <= L'f') digit = digit - L'a' + 10;
        else return false;
        digest[i / 2] = static_cast<BYTE>(digest[i / 2] * 16 + digit);
    }
    return true;
}

static bool matches_digest(HANDLE file, const BYTE (&expected)[32])
{
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    BYTE digest[sizeof(expected)]{}, buffer[16384];
    DWORD bytes = 0;
    bool ok = BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0 &&
        BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0) == 0;
    while (ok) {
        ok = ReadFile(file, buffer, sizeof(buffer), &bytes, nullptr) != 0;
        if (!ok || !bytes) break;
        ok = BCryptHashData(hash, buffer, bytes, 0) == 0;
    }
    ok = ok && BCryptFinishHash(hash, digest, sizeof(digest), 0) == 0 &&
        !memcmp(digest, expected, sizeof(digest));
    if (hash) BCryptDestroyHash(hash);
    if (algorithm) BCryptCloseAlgorithmProvider(algorithm, 0);
    return ok;
}

struct registered_umd {
    HANDLE file = INVALID_HANDLE_VALUE;
    WCHAR path[32768]{};
    BY_HANDLE_FILE_INFORMATION identity{};

    ~registered_umd() { if (file != INVALID_HANDLE_VALUE) CloseHandle(file); }

    bool verify(const WCHAR *registered_path, const BYTE (&digest)[32])
    {
        // Hold the verified file without write/delete sharing through device
        // creation and the pixel checks.
        file = CreateFileW(registered_path, GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) {
            fprintf(stderr, "Cannot open registered DX10 UMD %ls: %lu\n", registered_path, GetLastError());
            return false;
        }
        const DWORD size = GetFinalPathNameByHandleW(file, path, ARRAYSIZE(path), VOLUME_NAME_DOS);
        if (!size || size >= ARRAYSIZE(path) || !GetFileInformationByHandle(file, &identity)) {
            fprintf(stderr, "Cannot resolve registered DX10 UMD identity: %lu\n", GetLastError());
            return false;
        }
        return matches_digest(file, digest);
    }

    bool is_mapped_as(HMODULE module) const
    {
        if (!module || !path[0]) return false;
        WCHAR mapped[32768]{};
        const DWORD length = GetModuleFileNameW(module, mapped, ARRAYSIZE(mapped));
        if (!length || length >= ARRAYSIZE(mapped)) return false;
        HANDLE loaded = CreateFileW(mapped, GENERIC_READ, FILE_SHARE_READ, nullptr,
                                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (loaded == INVALID_HANDLE_VALUE) return false;
        BY_HANDLE_FILE_INFORMATION actual{};
        const DWORD size = GetFinalPathNameByHandleW(loaded, mapped, ARRAYSIZE(mapped), VOLUME_NAME_DOS);
        const bool same = size > 0 && size < ARRAYSIZE(mapped) &&
            CompareStringOrdinal(path, -1, mapped, -1, TRUE) == CSTR_EQUAL &&
            GetFileInformationByHandle(loaded, &actual) &&
            actual.dwVolumeSerialNumber == identity.dwVolumeSerialNumber &&
            actual.nFileIndexHigh == identity.nFileIndexHigh &&
            actual.nFileIndexLow == identity.nFileIndexLow;
        if (!same)
            fprintf(stderr, "Loaded DX10 UMD %ls differs from verified file %ls\n", mapped, path);
        CloseHandle(loaded);
        return same;
    }
};

using receipt_fn = BOOL (WINAPI *)(ULONG_PTR *, ULONG_PTR *, UINT *, BOOL *);

static bool check_receipt(receipt_fn read, ULONG_PTR &device, bool expect_draw, bool expect_gs)
{
    ULONG_PTR created = 0, drawn = 0;
    UINT draws = 0;
    BOOL used_gs = FALSE;
    if (!read || !read(&created, &drawn, &draws, &used_gs) || !created)
        return false;
    if (!expect_draw && !device && !drawn && !draws) {
        device = created;
        return true;
    }
    return device == created && drawn == device && draws == 1 &&
        (used_gs != FALSE) == expect_gs && expect_draw;
}

static int identity_test(const wchar_t *registered_path, const wchar_t *wrong_path,
                         const wchar_t *digest_hex)
{
    BYTE digest[32]{};
    registered_umd expected;
    if (!read_digest(digest_hex, digest) || !expected.verify(registered_path, digest)) {
        fputs("Could not verify expected fixture SHA-256 and file identity\n", stderr);
        return 1;
    }
    HMODULE wrong = LoadLibraryW(wrong_path);
    if (!wrong || expected.is_mapped_as(wrong) ||
        GetProcAddress(wrong, "OsvgpuGeometryQualificationReceipt")) {
        fputs("Wrong same-name DLL fixture was unavailable or accepted\n", stderr);
        return 1;
    }
    FreeLibrary(wrong);
    HMODULE right = LoadLibraryW(registered_path);
    if (!expected.is_mapped_as(right)) {
        fputs("Correct fixture DLL did not match the verified registration\n", stderr);
        return 1;
    }
    ULONG_PTR device = 0;
    const auto receipt = system_export<receipt_fn>(right, "OsvgpuGeometryQualificationReceipt");
    if (!receipt || check_receipt(receipt, device, false, false)) return 1;
    puts("PASS: verified DLL without a qualified device cannot qualify");
    FreeLibrary(right);
    digest[0] ^= 1;
    registered_umd stale;
    if (stale.verify(registered_path, digest)) return 1;
    puts("PASS: exact mapped DLL accepted, wrong same-name DLL and stale SHA-256 rejected");
    return 0;
}

struct test_adapter {
    UINT vendor, device;
    HRESULT status = S_OK;
    unsigned refs = 0;
    HRESULT GetDesc(DXGI_ADAPTER_DESC *desc) const
    {
        desc->VendorId = vendor;
        desc->DeviceId = device;
        return status;
    }
    void Release() { --refs; }
};

struct test_factory {
    test_adapter adapters[3];
    HRESULT end;
    HRESULT EnumAdapters(UINT i, test_adapter **adapter)
    {
        if (i == 3) return end;
        *adapter = &adapters[i];
        ++(*adapter)->refs;
        return S_OK;
    }
};

static int self_test()
{
    const struct {
        test_factory factory;
        HRESULT expected;
        int selected;
    } cases[] = {
        {{{{0x10de, 1}, {0x10de, 0x26b1}, {1, 0x26b1}}, DXGI_ERROR_NOT_FOUND}, S_OK, 1},
        {{{{0x10de, 1}, {1, 0x26b1}, {1, 1}}, DXGI_ERROR_NOT_FOUND}, DXGI_ERROR_NOT_FOUND, -1},
        {{{{0x10de, 0x26b1}, {0x10de, 0x26b1}, {1, 1}}, DXGI_ERROR_NOT_FOUND},
            HRESULT_FROM_WIN32(ERROR_DUP_NAME), -1},
        {{{{0x10de, 0x26b1}, {1, 1, E_FAIL}, {1, 1}}, DXGI_ERROR_NOT_FOUND}, E_FAIL, -1},
        {{{{0x10de, 0x26b1}, {1, 1}, {1, 1}}, E_FAIL}, E_FAIL, -1},
    };
    for (const auto &test : cases) {
        auto factory = test.factory;
        test_adapter *selected = nullptr;
        if (select_adapter(factory, selected) != test.expected ||
            selected != (test.selected < 0 ? nullptr : &factory.adapters[test.selected]))
            return 1;
        if (selected) selected->Release();
        for (const auto &adapter : factory.adapters)
            if (adapter.refs) return 1;
    }
    puts("PASS: deterministic adapter selection, duplicates and errors");

    // Independent edge-function rasterization of the two input triangles.
    // Use the VS positions, GS vertex order, cull rule and padded staging rows.
    const BYTE background[] = {0, 255, 0, 255};
    BYTE image[height][width * 4 + 16]{};
    D3D10_MAPPED_TEXTURE2D map{image, sizeof(image[0])};
    const char *names[] = {"expected raster", "bypassed raster", "dropped raster"};
    const footprint expected[] = {footprint::reversed, footprint::ordinary, footprint::clear};
    for (unsigned mode = 0; mode < 3; ++mode) {
        for (UINT y = 0; y < height; ++y)
            for (UINT x = 0; x < width; ++x)
                memcpy(image[y] + 4 * x, background, 4);
        for (unsigned triangle = 0; triangle < 2 && mode != 2; ++triangle) {
            float sx[3], sy[3];
            for (unsigned j = 0; j < 3; ++j) {
                const auto &v = vertices[3 * triangle + (mode == 0 && j ? 3 - j : j)];
                sx[j] = (v[0] + 1.0f) * width / 2;
                sy[j] = (1.0f - v[1]) * height / 2;
            }
            for (UINT y = 0; y < height; ++y) {
                for (UINT x = 0; x < width; ++x) {
                    bool covered = true;
                    for (unsigned a = 0; a < 3; ++a) {
                        const unsigned b = (a + 1) % 3;
                        covered &= (sx[b] - sx[a]) * (y + 0.5f - sy[a]) >
                            (sy[b] - sy[a]) * (x + 0.5f - sx[a]);
                    }
                    if (covered) memcpy(image[y] + 4 * x, foreground, 4);
                }
            }
        }
        if (!check_pixels(names[mode], map, background, expected[mode]) ||
            check_pixels(names[mode], map, background, footprint::reversed, false) != (mode == 0))
            return 1;
    }
    puts("PASS: oracle accepts reversed geometry and rejects bypassed and dropped frames");
    return 0;
}

#include "osvgpu_d3d10_spirv_probe.inc"

int wmain(int argc, wchar_t **argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc > 1 && !wcscmp(argv[1], L"--spirv")) return spirv_probe(argc, argv);
    if (argc == 2 && !wcscmp(argv[1], L"--self-test")) return self_test();
    if (argc == 5 && !wcscmp(argv[1], L"--identity-test")) return identity_test(argv[2], argv[3], argv[4]);
    const bool warp = argc == 6 && !wcscmp(argv[1], L"--warp");
    const bool hardware = argc == 7 && !wcscmp(argv[1], L"--hardware");
    if (!warp && !hardware) {
        fputs("Usage: osvgpu-d3d10-geometry-probe --hardware VS.dxbc GS-reversed.dxbc GS-degenerate.dxbc PS.dxbc UMD-SHA256\n"
              "       osvgpu-d3d10-geometry-probe --warp VS.dxbc GS-reversed.dxbc GS-degenerate.dxbc PS.dxbc\n", stderr);
        return 2;
    }
    BYTE expected_digest[32]{};
    if (hardware && !read_digest(argv[6], expected_digest)) {
        fputs("Expected the SHA-256 of the matched candidate's deployed UMD\n", stderr);
        return 2;
    }
    registered_umd verified_umd;
    constexpr WCHAR umd_name[] = L"osvgpu-wddm-umd.dll";
    shader_bytecode vs_code{}, gs_code{}, degenerate_code{}, ps_code{};
    if (!read_shader(argv[2], vs_code) || !read_shader(argv[3], gs_code) ||
        !read_shader(argv[4], degenerate_code) || !read_shader(argv[5], ps_code)) {
        fputs("Could not read fixture DXBC files\n", stderr);
        return 2;
    }

    IDXGIAdapter *adapter = nullptr;
    if (!warp) {
        IDXGIFactory *factory = nullptr;
        CHECK(CreateDXGIFactory(__uuidof(IDXGIFactory), reinterpret_cast<void **>(&factory)));
        const HRESULT selection_status = select_adapter(*factory, adapter);
        factory->Release();
        if (selection_status == DXGI_ERROR_NOT_FOUND) {
            fputs("OSVGPU adapter 10de:26b1 not found\n", stderr);
            return 1;
        }
        CHECK(selection_status);
        DXGI_ADAPTER_DESC desc{};
        CHECK(adapter->GetDesc(&desc));
        kmt_umd_filename registration{};
        if (!dx10_registration(desc.AdapterLuid, registration) ||
            !verified_umd.verify(registration.path, expected_digest) ||
            GetModuleHandleW(umd_name)) {
            fputs("Selected adapter DX10 UMD registration or candidate identity check failed\n", stderr);
            return 1;
        }
        printf("Selected LUID=%08lx:%08lx DX10 UMD=%ls SHA-256=%ls\n",
               static_cast<unsigned long>(desc.AdapterLuid.HighPart), desc.AdapterLuid.LowPart,
               registration.path, argv[6]);
    }
    if (hardware && (!SetEnvironmentVariableW(L"OSVGPU_GEOMETRY_DRAW_QUALIFY", L"1") ||
        !SetEnvironmentVariableW(L"OSVGPU_GEOMETRY_DRAW_RECEIPTS", L"1"))) {
        fprintf(stderr, "Unable to opt in to geometry qualification: %lu\n", GetLastError());
        return 1;
    }
    ID3D10Device *device = nullptr;
    CHECK(D3D10CreateDevice(adapter, warp ? D3D10_DRIVER_TYPE_WARP : D3D10_DRIVER_TYPE_HARDWARE,
        nullptr, D3D10_CREATE_DEVICE_SINGLETHREADED, D3D10_SDK_VERSION, &device));
    receipt_fn read_receipt = nullptr;
    ULONG_PTR receipt_device = 0;
    if (adapter) {
        const bool matches = osvgpu_test_adapter_identity(device, adapter, false);
        adapter->Release();
        HMODULE module = GetModuleHandleW(umd_name);
        if (!matches || !verified_umd.is_mapped_as(module)) {
            fputs("Created device did not use the selected adapter and verified DX10 UMD\n", stderr);
            return 1;
        }
        read_receipt = system_export<receipt_fn>(module, "OsvgpuGeometryQualificationReceipt");
        if (!check_receipt(read_receipt, receipt_device, false, false)) {
            fputs("Missing qualified production CreateDevice receipt\n", stderr);
            return 1;
        }
        puts("Verified qualified production CreateDevice receipt");
    }

    ID3D10VertexShader *vs = nullptr;
    ID3D10GeometryShader *gs = nullptr, *degenerate = nullptr;
    ID3D10PixelShader *ps = nullptr;
    ID3D10InputLayout *layout = nullptr;
    CHECK(device->CreateVertexShader(vs_code.data, vs_code.size, &vs));
    CHECK(device->CreateGeometryShader(gs_code.data, gs_code.size, &gs));
    CHECK(device->CreateGeometryShader(degenerate_code.data, degenerate_code.size, &degenerate));
    CHECK(device->CreatePixelShader(ps_code.data, ps_code.size, &ps));
    const D3D10_INPUT_ELEMENT_DESC position = {
        "POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D10_INPUT_PER_VERTEX_DATA, 0,
    };
    CHECK(device->CreateInputLayout(&position, 1, vs_code.data, vs_code.size, &layout));

    D3D10_BUFFER_DESC buffer_desc{};
    buffer_desc.ByteWidth = sizeof(vertices[0]) * 3;
    buffer_desc.Usage = D3D10_USAGE_IMMUTABLE;
    buffer_desc.BindFlags = D3D10_BIND_VERTEX_BUFFER;
    ID3D10Buffer *buffers[2]{};
    for (unsigned i = 0; i < 2; ++i) {
        D3D10_SUBRESOURCE_DATA data{vertices + 3 * i, 0, 0};
        CHECK(device->CreateBuffer(&buffer_desc, &data, &buffers[i]));
    }
    D3D10_TEXTURE2D_DESC texture{};
    texture.Width = width;
    texture.Height = height;
    texture.MipLevels = texture.ArraySize = texture.SampleDesc.Count = 1;
    texture.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    texture.BindFlags = D3D10_BIND_RENDER_TARGET;
    ID3D10Texture2D *target = nullptr, *staging = nullptr;
    ID3D10RenderTargetView *view = nullptr;
    CHECK(device->CreateTexture2D(&texture, nullptr, &target));
    CHECK(device->CreateRenderTargetView(target, nullptr, &view));
    texture.BindFlags = 0;
    texture.Usage = D3D10_USAGE_STAGING;
    texture.CPUAccessFlags = D3D10_CPU_ACCESS_READ;
    CHECK(device->CreateTexture2D(&texture, nullptr, &staging));

    D3D10_RASTERIZER_DESC raster_desc{};
    raster_desc.FillMode = D3D10_FILL_SOLID;
    raster_desc.CullMode = D3D10_CULL_BACK;
    raster_desc.DepthClipEnable = TRUE;
    ID3D10RasterizerState *raster = nullptr;
    CHECK(device->CreateRasterizerState(&raster_desc, &raster));
    const UINT stride = sizeof(vertices[0]), offset = 0;
    const D3D10_VIEWPORT viewport{0, 0, width, height, 0.0f, 1.0f};
    device->RSSetState(raster);
    device->RSSetViewports(1, &viewport);
    device->IASetInputLayout(layout);
    device->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    device->VSSetShader(vs);
    device->PSSetShader(ps);

    const struct {
        const char *name;
        ID3D10GeometryShader *shader;
        BYTE background[4];
        footprint expected;
        bool draw;
        bool reject_as_geometry;
    } passes[] = {
        {"control", nullptr, {0, 0, 255, 255}, footprint::ordinary, true, false},
        {"geometry", gs, {0, 255, 0, 255}, footprint::reversed, true, false},
        {"bypassed geometry", nullptr, {0, 255, 0, 255}, footprint::ordinary, true, true},
        {"dropped geometry", gs, {0, 255, 0, 255}, footprint::clear, false, true},
        {"degenerate geometry", degenerate, {0, 255, 255, 255}, footprint::clear, true, false},
        {"after-unbind", nullptr, {255, 0, 255, 255}, footprint::ordinary, true, false},
    };
    bool passed = true;
    for (const auto &pass : passes) {
        float clear[4];
        for (UINT c = 0; c < 4; ++c) clear[c] = pass.background[c] / 255.0f;
        device->OMSetRenderTargets(1, &view, nullptr);
        device->GSSetShader(pass.shader);
        device->ClearRenderTargetView(view, clear);
        if (pass.draw) {
            // The bounded production path takes exactly one triangle per draw.
            for (auto &buffer : buffers) {
                device->IASetVertexBuffers(0, 1, &buffer, &stride, &offset);
                device->Draw(3, 0);
                if (hardware && !check_receipt(read_receipt, receipt_device, true, pass.shader != nullptr)) {
                    fprintf(stderr, "%s: missing or mismatched production draw receipt\n", pass.name);
                    return 1;
                }
            }
        }
        CHECK(device->GetDeviceRemovedReason());
        device->OMSetRenderTargets(0, nullptr, nullptr);
        device->CopyResource(staging, target);
        D3D10_MAPPED_TEXTURE2D map{};
        CHECK(staging->Map(0, D3D10_MAP_READ, 0, &map));
        passed = check_pixels(pass.name, map, pass.background, pass.expected) && passed;
        if (hardware && pass.draw)
            printf("%s: two production draw submissions verified for the created device\n", pass.name);
        if (pass.reject_as_geometry) {
            const bool accepted = check_pixels(pass.name, map, pass.background, footprint::reversed, false);
            printf("%s accepted as positive geometry=%u\n", pass.name, accepted);
            passed = !accepted && passed;
        }
        staging->Unmap(0);
        CHECK(device->GetDeviceRemovedReason());
    }
    device->ClearState();
    raster->Release();
    staging->Release();
    view->Release();
    target->Release();
    for (auto *buffer : buffers) buffer->Release();
    layout->Release();
    ps->Release();
    degenerate->Release();
    gs->Release();
    vs->Release();
    device->Release();
    return passed ? 0 : 3;
}
