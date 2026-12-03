// SPDX-License-Identifier: MIT
#pragma once

#include <windows.h>
#include <d3d9.h>
#include <bcrypt.h>
#include <array>
#include <cstdio>
#include <cstring>
#include <vector>

namespace d3d9_reference {

struct Identity {
    char driver[512];
    char description[512];
    char module[MAX_PATH];
    DWORD vendor;
    DWORD device;
    DWORD version_ms;
    DWORD version_ls;
};

inline const char *basename(const char *path)
{
    const char *name = path;
    for (; *path; ++path)
        if (*path == '\\' || *path == '/') name = path + 1;
    return name;
}

inline bool project_driver(const char *name)
{
    return !strnicmp(basename(name), "osvgpu-", 7);
}

inline bool basic_adapter(const D3DADAPTER_IDENTIFIER9 &adapter)
{
    return !project_driver(adapter.Driver) &&
        (!stricmp(adapter.Description, "Microsoft Basic Display Adapter") ||
         !stricmp(adapter.Description, "Microsoft Basic Render Driver"));
}

inline bool system_warp(const char *path)
{
    char system[MAX_PATH] = {};
    const UINT length = GetSystemDirectoryA(system, MAX_PATH);
    return length && length < MAX_PATH &&
        strlen(path) == length + sizeof("\\d3d10warp.dll") - 1 &&
        !strnicmp(path, system, length) && path[length] == '\\' &&
        !stricmp(path + length + 1, "d3d10warp.dll");
}

inline bool valid_identity(const Identity &id)
{
    if (!memchr(id.driver, 0, sizeof(id.driver)) ||
        !memchr(id.description, 0, sizeof(id.description)) ||
        !memchr(id.module, 0, sizeof(id.module)))
        return false;
    return id.driver[0] && !project_driver(id.driver) && system_warp(id.module) &&
        (!stricmp(id.description, "Microsoft Basic Display Adapter") ||
         !stricmp(id.description, "Microsoft Basic Render Driver")) &&
        (id.version_ms || id.version_ls);
}

inline bool module_path(const char *name, char (&path)[MAX_PATH])
{
    const HMODULE module = GetModuleHandleA(name);
    if (!module) return false;
    const DWORD size = GetModuleFileNameA(module, path, MAX_PATH);
    if (size && size < MAX_PATH) return true;
    path[0] = 0;
    return false;
}

inline bool runtime_version(Identity &id)
{
    char path[MAX_PATH] = {};
    if (!module_path("d3d9.dll", path)) return false;
    DWORD unused = 0;
    const DWORD size = GetFileVersionInfoSizeA(path, &unused);
    if (!size) return false;
    std::vector<BYTE> buffer(size);
    VS_FIXEDFILEINFO *info = nullptr;
    UINT length = 0;
    if (!GetFileVersionInfoA(path, 0, size, buffer.data()) ||
        !VerQueryValueA(buffer.data(), "\\", reinterpret_cast<void **>(&info), &length) ||
        length < sizeof(*info) || info->dwSignature != 0xfeef04bd)
        return false;
    id.version_ms = info->dwFileVersionMS;
    id.version_ls = info->dwFileVersionLS;
    return true;
}

inline void print_identity(const Identity &id)
{
    printf("driver=\"%s\" description=\"%s\" PCI=%04lx:%04lx module=\"%s\" "
           "d3d9.dll=%u.%u.%u.%u\n", id.driver, id.description, id.vendor, id.device,
           id.module[0] ? id.module : "(unidentified)", HIWORD(id.version_ms),
           LOWORD(id.version_ms), HIWORD(id.version_ls), LOWORD(id.version_ls));
}

inline bool select(IDirect3D9 *d3d, bool capture, UINT &ordinal, Identity &id)
{
    for (UINT i = 0; i < d3d->GetAdapterCount(); ++i) {
        D3DADAPTER_IDENTIFIER9 adapter = {};
        if (FAILED(d3d->GetAdapterIdentifier(i, 0, &adapter))) continue;
        printf("adapter %u driver=\"%s\" description=\"%s\" PCI=%04lx:%04lx\n",
               i, adapter.Driver, adapter.Description, adapter.VendorId, adapter.DeviceId);
        if (capture ? !basic_adapter(adapter) : adapter.VendorId != 0x10de) continue;
        ordinal = i;
        memcpy(id.driver, adapter.Driver, sizeof(id.driver));
        memcpy(id.description, adapter.Description, sizeof(id.description));
        id.driver[sizeof(id.driver) - 1] = 0;
        id.description[sizeof(id.description) - 1] = 0;
        id.vendor = adapter.VendorId;
        id.device = adapter.DeviceId;
        runtime_version(id);
        printf("selected adapter %u device type HAL\n", ordinal);
        return true;
    }
    puts(capture ? "NO REFERENCE: Microsoft Basic Display/Render adapter absent; disable the project device"
                 : "no NVIDIA Direct3D 9 adapter");
    return false;
}

inline bool check_device(Identity &id, bool capture)
{
    const bool ours = GetModuleHandleA("osvgpu-wddm-umd.dll") != nullptr ||
        GetModuleHandleA("osvgpu-wddm-umd32.dll") != nullptr;
    if (ours) {
        if (!module_path("osvgpu-wddm-umd.dll", id.module))
            module_path("osvgpu-wddm-umd32.dll", id.module);
    } else if (!module_path("d3d10warp.dll", id.module)) {
        module_path(basename(id.driver), id.module);
    }
    print_identity(id);
    printf("osvgpu-wddm-umd.dll loaded=%u\n", ours);
    if (!capture) return ours;
    if (ours) {
        puts("NO REFERENCE: project UMD is loaded");
        return false;
    }
    if (valid_identity(id)) return true;
    puts("NO REFERENCE: cannot verify Microsoft system WARP module and D3D9 version");
    return false;
}

inline void print_caps(IDirect3D9 *d3d, UINT ordinal)
{
    D3DCAPS9 caps = {};
    const HRESULT status = d3d->GetDeviceCaps(ordinal, D3DDEVTYPE_HAL, &caps);
    printf("HAL caps hr=0x%08lx TextureCaps=0x%08lx TextureFilterCaps=0x%08lx "
           "PresentationIntervals=0x%08lx MaxTexture=%lux%lu VS=0x%08lx PS=0x%08lx\n",
           static_cast<unsigned long>(status), caps.TextureCaps, caps.TextureFilterCaps,
           caps.PresentationIntervals, caps.MaxTextureWidth, caps.MaxTextureHeight,
           caps.VertexShaderVersion, caps.PixelShaderVersion);
    D3DDISPLAYMODE mode = {};
    if (FAILED(d3d->GetAdapterDisplayMode(ordinal, &mode))) return;
    for (const D3DFORMAT format : {D3DFMT_DXT1, D3DFMT_DXT3, D3DFMT_DXT5})
        for (const DWORD usage : {0ul, static_cast<DWORD>(D3DUSAGE_DYNAMIC)})
            printf("CheckDeviceFormat texture fourcc=0x%08x usage=0x%lx hr=0x%08lx\n",
                   format, usage, static_cast<unsigned long>(d3d->CheckDeviceFormat(
                       ordinal, D3DDEVTYPE_HAL, mode.Format, usage, D3DRTYPE_TEXTURE, format)));
}

using Values = std::vector<DWORD>;
using Digest = std::array<BYTE, 32>;

struct Header {
    char magic[8];
    DWORD schema;
    DWORD count;
    Identity identity;
    Digest digest;
};
static_assert(sizeof(Identity) == 1300 && sizeof(Header) == 1348);

inline bool digest(const Values &values, Digest &out)
{
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0)) return false;
    const bool ok = !BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0) &&
        !BCryptHashData(hash, reinterpret_cast<PUCHAR>(const_cast<DWORD *>(values.data())),
                        static_cast<ULONG>(values.size() * sizeof(DWORD)), 0) &&
        !BCryptFinishHash(hash, out.data(), static_cast<ULONG>(out.size()), 0);
    if (hash) BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(algorithm, 0);
    return ok;
}

inline bool write(FILE *file, DWORD schema, const Identity &identity, const Values &values)
{
    Header header = {"D3D9RF1", schema, static_cast<DWORD>(values.size()), identity, {}};
    return valid_identity(identity) && digest(values, header.digest) &&
        fwrite(&header, sizeof(header), 1, file) == 1 &&
        fwrite(values.data(), sizeof(DWORD), values.size(), file) == values.size();
}

inline bool read(FILE *file, DWORD schema, DWORD count, Values &values)
{
    Header header = {};
    if (fread(&header, sizeof(header), 1, file) != 1 ||
        memcmp(header.magic, "D3D9RF1", sizeof(header.magic)) ||
        header.schema != schema || header.count != count) {
        puts("invalid reference header or unexpected test/value count");
        return false;
    }
    if (!valid_identity(header.identity)) {
        puts("invalid reference identity");
        return false;
    }
    Values loaded(count);
    if (fread(loaded.data(), sizeof(DWORD), loaded.size(), file) != loaded.size() ||
        fgetc(file) != EOF || ferror(file)) {
        puts("invalid reference payload length");
        return false;
    }
    Digest actual;
    if (!digest(loaded, actual) || actual != header.digest) {
        puts("reference SHA-256 mismatch");
        return false;
    }
    printf("reference ");
    print_identity(header.identity);
    values.swap(loaded);
    return true;
}

struct Session {
    const char *capture = nullptr;
    const char *compare = nullptr;
    Identity identity = {};
    Values observed;
    Values expected;

    bool load(DWORD schema, DWORD count)
    {
        if (!compare) return true;
        FILE *file = fopen(compare, "rb");
        if (!file) {
            perror(compare);
            return false;
        }
        const bool ok = read(file, schema, count, expected);
        fclose(file);
        return ok;
    }

    bool save(DWORD schema, DWORD count)
    {
        if (!capture) return true;
        if (observed.size() != count) {
            puts("incomplete reference observations");
            return false;
        }
        FILE *file = fopen(capture, "wb");
        if (!file) {
            perror(capture);
            return false;
        }
        const bool wrote = write(file, schema, identity, observed);
        const bool closed = fclose(file) == 0;
        if (!wrote || !closed) {
            puts("could not write complete reference file");
            remove(capture);
            return false;
        }
        printf("reference saved: %s (%lu values)\n", capture, count);
        return true;
    }
};

inline int exit_line(int code)
{
    printf("EXIT %d\n", code);
    return code;
}

} // namespace d3d9_reference
