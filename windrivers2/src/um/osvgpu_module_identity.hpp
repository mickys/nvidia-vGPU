#pragma once
#include <windows.h>
#include <bcrypt.h>
#include <stdio.h>
#include <string.h>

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

struct osvgpu_module_identity {
    HANDLE file = INVALID_HANDLE_VALUE;
    WCHAR path[32768]{};
    BY_HANDLE_FILE_INFORMATION identity{};

    ~osvgpu_module_identity() { if (file != INVALID_HANDLE_VALUE) CloseHandle(file); }

    bool is_x86() const
    {
        IMAGE_DOS_HEADER dos{};
        DWORD bytes = 0;
        LARGE_INTEGER offset{};
        if (!SetFilePointerEx(file, offset, nullptr, FILE_BEGIN) ||
            !ReadFile(file, &dos, sizeof(dos), &bytes, nullptr) || bytes != sizeof(dos) ||
            dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < static_cast<LONG>(sizeof(dos)))
            return false;
        offset.QuadPart = dos.e_lfanew;
        DWORD signature = 0;
        IMAGE_FILE_HEADER header{};
        WORD magic = 0;
        return SetFilePointerEx(file, offset, nullptr, FILE_BEGIN) &&
            ReadFile(file, &signature, sizeof(signature), &bytes, nullptr) &&
            bytes == sizeof(signature) && signature == IMAGE_NT_SIGNATURE &&
            ReadFile(file, &header, sizeof(header), &bytes, nullptr) &&
            bytes == sizeof(header) && header.Machine == IMAGE_FILE_MACHINE_I386 &&
            (header.Characteristics & IMAGE_FILE_DLL) && header.SizeOfOptionalHeader >= sizeof(magic) &&
            ReadFile(file, &magic, sizeof(magic), &bytes, nullptr) &&
            bytes == sizeof(magic) && magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC;
    }

    bool verify(const WCHAR *expected_path, const BYTE (&digest)[32])
    {
        // Hold the verified file without write/delete sharing through device
        // creation and the pixel checks.
        file = CreateFileW(expected_path, GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) {
            fprintf(stderr, "Cannot open expected module %ls: %lu\n", expected_path, GetLastError());
            return false;
        }
        const DWORD size = GetFinalPathNameByHandleW(file, path, ARRAYSIZE(path), VOLUME_NAME_DOS);
        if (!size || size >= ARRAYSIZE(path) || !GetFileInformationByHandle(file, &identity)) {
            fprintf(stderr, "Cannot resolve expected module identity: %lu\n", GetLastError());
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
            fprintf(stderr, "Loaded module %ls differs from verified file %ls\n", mapped, path);
        CloseHandle(loaded);
        return same;
    }
};
