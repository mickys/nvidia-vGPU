// SPDX-License-Identifier: MIT
#include "d3d9_probe.hpp"
#include "d3d9_reference.h"

#include <cstddef>
#include <io.h>

static void require(bool passed, const char *expression)
{
    if (passed) return;
    fprintf(stderr, "reference self-test: %s\n", expression);
    ExitProcess(d3d9_verdict("reference format", false));
}
#define CHECK(expression) require((expression), #expression)

int main(int argc, char **argv)
{
    D3D9Options options;
    if (!options.parse(argc, argv, nullptr, nullptr) || options.common.adapter != PROBE_OURS)
        return d3d9_setup_failure("arguments");
    using namespace d3d9_reference;
    const wchar_t *basic = L"Microsoft Basic Render Driver";
    CHECK(probe_adapter_matches(PROBE_BASIC_RENDER, basic, 0x1414, 0x008c, true));
    CHECK(!probe_adapter_matches(PROBE_BASIC_RENDER, basic, 0x1414, 0x008c, false));
    CHECK(!probe_adapter_matches(PROBE_BASIC_RENDER, basic, 0x10de, 0x26b1, true));
    CHECK(!probe_adapter_matches(PROBE_BASIC_RENDER, L"NVIDIA display adapter", 0x1414, 0x008c, true));
    puts("PASS adapter selection");

    Identity identity = {};
    strcpy(identity.driver, "BasicDisplay.sys");
    strcpy(identity.description, "Microsoft Basic Display Adapter");
    CHECK(GetSystemDirectoryA(identity.module, MAX_PATH) < MAX_PATH - 15);
    strcat(identity.module, "\\d3d10warp.dll");
    identity.vendor = 0x1414;
    identity.device = 0x008c;
    identity.version_ms = 10u << 16;
    CHECK(valid_identity(identity));
    strcpy(identity.module, "C:\\fake\\d3d10warp.dll");
    CHECK(!valid_identity(identity));
    GetSystemDirectoryA(identity.module, MAX_PATH);
    strcat(identity.module, "\\d3d10warp.dll");

    const Values values = {0, 0x12345678, 42};
    for (const char *fault : {"none", "wrong identity", "truncated", "corrupt", "trailing"}) {
        FILE *file = tmpfile();
        if (!file) return d3d9_setup_failure("temporary file");
        CHECK(write(file, 1, identity, values));
        if (!strcmp(fault, "wrong identity")) {
            CHECK(!fseek(file, offsetof(Header, identity) + offsetof(Identity, driver), SEEK_SET));
            CHECK(fputs("osvgpu-wddm-umd.dll", file) >= 0);
        } else if (!strcmp(fault, "truncated")) {
            CHECK(!fflush(file));
            CHECK(!_chsize(_fileno(file), sizeof(Header) + 1));
        } else if (!strcmp(fault, "corrupt")) {
            CHECK(!fseek(file, sizeof(Header), SEEK_SET));
            CHECK(fputc(1, file) == 1);
        } else if (!strcmp(fault, "trailing")) {
            CHECK(!fseek(file, 0, SEEK_END));
            CHECK(fputc(0, file) == 0);
        }
        rewind(file);
        Values loaded = {55};
        const bool valid = !strcmp(fault, "none");
        CHECK(read(file, 1, static_cast<DWORD>(values.size()), loaded) == valid);
        CHECK(loaded == (valid ? values : Values{55}));
        fclose(file);
        printf("PASS %s\n", fault);
    }
    return d3d9_verdict("reference format", true);
}
