// SPDX-License-Identifier: MIT
#include "d3d9_reference.h"

#include <cassert>
#include <cstddef>
#include <io.h>

int main()
{
    using namespace d3d9_reference;
    D3DADAPTER_IDENTIFIER9 adapter = {};
    strcpy(adapter.Driver, "BasicDisplay.sys");
    strcpy(adapter.Description, "Microsoft Basic Display Adapter");
    assert(basic_adapter(adapter));
    strcpy(adapter.Driver, "C:\\Windows\\System32\\OSVGPU-WDDM-UMD.DLL");
    assert(!basic_adapter(adapter));
    strcpy(adapter.Driver, "BasicDisplay.sys");
    strcpy(adapter.Description, "NVIDIA display adapter");
    assert(!basic_adapter(adapter));
    puts("PASS adapter selection");

    Identity identity = {};
    strcpy(identity.driver, "BasicDisplay.sys");
    strcpy(identity.description, "Microsoft Basic Display Adapter");
    assert(GetSystemDirectoryA(identity.module, MAX_PATH) < MAX_PATH - 15);
    strcat(identity.module, "\\d3d10warp.dll");
    identity.vendor = 0x1414;
    identity.device = 0x008c;
    identity.version_ms = 10u << 16;
    assert(valid_identity(identity));
    strcpy(identity.module, "C:\\fake\\d3d10warp.dll");
    assert(!valid_identity(identity));
    GetSystemDirectoryA(identity.module, MAX_PATH);
    strcat(identity.module, "\\d3d10warp.dll");

    const Values values = {0, 0x12345678, 42};
    for (const char *fault : {"none", "wrong identity", "truncated", "corrupt", "trailing"}) {
        FILE *file = tmpfile();
        assert(file);
        assert(write(file, 1, identity, values));
        if (!strcmp(fault, "wrong identity")) {
            assert(!fseek(file, offsetof(Header, identity) + offsetof(Identity, driver), SEEK_SET));
            assert(fputs("osvgpu-wddm-umd.dll", file) >= 0);
        } else if (!strcmp(fault, "truncated")) {
            assert(!fflush(file));
            assert(!_chsize(_fileno(file), sizeof(Header) + 1));
        } else if (!strcmp(fault, "corrupt")) {
            assert(!fseek(file, sizeof(Header), SEEK_SET));
            assert(fputc(1, file) == 1);
        } else if (!strcmp(fault, "trailing")) {
            assert(!fseek(file, 0, SEEK_END));
            assert(fputc(0, file) == 0);
        }
        rewind(file);
        Values loaded = {55};
        const bool valid = !strcmp(fault, "none");
        assert(read(file, 1, static_cast<DWORD>(values.size()), loaded) == valid);
        assert(loaded == (valid ? values : Values{55}));
        fclose(file);
        printf("PASS %s\n", fault);
    }
    return exit_line(0);
}
