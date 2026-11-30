/* SPDX-License-Identifier: MIT */
/*
 * Direct3D 11 answers of an adapter: feature level, the CheckFeatureSupport
 * structures, and per DXGI format 1..115 the CheckFormatSupport bits and the
 * quality levels at 1, 2, 4 and 8 samples. Run it for "hardware" and for
 * "warp" capped to the same feature level and compare the outputs line by line.
 * This is what a layer such as ANGLE derives its own capabilities from
 * (notes/edge-skia-msaa-20261130.md).
 *
 * usage: d3d11_caps_dump hardware|warp [major minor]
 */
#define COBJMACROS
#define INITGUID
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void d3d_answers(ID3D11Device *device)
{
    for (UINT format = 1; format <= 115; format++) {
        UINT support = 0, q1 = 0, q2 = 0, q4 = 0, q8 = 0;
        HRESULT hr = ID3D11Device_CheckFormatSupport(device, (DXGI_FORMAT)format, &support);
        ID3D11Device_CheckMultisampleQualityLevels(device, (DXGI_FORMAT)format, 1, &q1);
        ID3D11Device_CheckMultisampleQualityLevels(device, (DXGI_FORMAT)format, 2, &q2);
        ID3D11Device_CheckMultisampleQualityLevels(device, (DXGI_FORMAT)format, 4, &q4);
        ID3D11Device_CheckMultisampleQualityLevels(device, (DXGI_FORMAT)format, 8, &q8);
        printf("d3d format=%u hr=0x%08lx support=0x%08x msaa=%u,%u,%u,%u\n",
            format, (unsigned long)hr, SUCCEEDED(hr) ? support : 0, q1, q2, q4, q8);
    }
}

static void d3d_features(ID3D11Device *device)
{
    static const struct { D3D11_FEATURE feature; const char *name; UINT size; } features[] = {
        {D3D11_FEATURE_THREADING, "THREADING", sizeof(D3D11_FEATURE_DATA_THREADING)},
        {D3D11_FEATURE_DOUBLES, "DOUBLES", sizeof(D3D11_FEATURE_DATA_DOUBLES)},
        {D3D11_FEATURE_D3D10_X_HARDWARE_OPTIONS, "D3D10_X_HARDWARE_OPTIONS",
            sizeof(D3D11_FEATURE_DATA_D3D10_X_HARDWARE_OPTIONS)},
        /* D3D11.1 and later feature structures, read as raw DWORDs. */
        {(D3D11_FEATURE)5, "D3D11_OPTIONS", 14 * 4},
        {(D3D11_FEATURE)6, "ARCHITECTURE_INFO", 4},
        {(D3D11_FEATURE)7, "D3D9_OPTIONS", 4},
        {(D3D11_FEATURE)8, "SHADER_MIN_PRECISION", 8},
    };
    for (size_t i = 0; i < sizeof(features) / sizeof(features[0]); i++) {
        DWORD data[16] = {0};
        HRESULT hr = ID3D11Device_CheckFeatureSupport(device, features[i].feature, data,
            features[i].size);
        printf("d3d feature %s hr=0x%08lx data=", features[i].name, (unsigned long)hr);
        for (UINT d = 0; d < features[i].size / 4; d++)
            printf("%s%lu", d ? "," : "", (unsigned long)data[d]);
        puts("");
    }
}

static void d3d_describe(ID3D11Device *device)
{
    IDXGIDevice *dxgi = NULL;
    IDXGIAdapter *adapter = NULL;
    DXGI_ADAPTER_DESC desc;
    memset(&desc, 0, sizeof(desc));
    if (SUCCEEDED(ID3D11Device_QueryInterface(device, &IID_IDXGIDevice, (void **)&dxgi)) &&
        SUCCEEDED(IDXGIDevice_GetAdapter(dxgi, &adapter)))
        IDXGIAdapter_GetDesc(adapter, &desc);
    if (adapter)
        IDXGIAdapter_Release(adapter);
    if (dxgi)
        IDXGIDevice_Release(dxgi);
    printf("adapter=%04x:%04x feature_level=0x%x\n", desc.VendorId, desc.DeviceId,
        (unsigned)ID3D11Device_GetFeatureLevel(device));
    d3d_features(device);
    d3d_answers(device);
}

static int dump(int warp, int major, int minor)
{
    D3D_FEATURE_LEVEL wanted = (D3D_FEATURE_LEVEL)((major << 12) | (minor << 8));
    D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
    ID3D11Device *device = NULL;
    UINT first = 0;
    while (major && first < 4 && levels[first] > wanted)
        first++;
    if (first == 4)
        return 3;
    HRESULT hr = D3D11CreateDevice(NULL, warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE,
        NULL, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels + first, 4 - first, D3D11_SDK_VERSION,
        &device, NULL, NULL);
    if (FAILED(hr)) {
        printf("D3D11CreateDevice failed hr=0x%08lx\n", (unsigned long)hr);
        return 3;
    }
    d3d_describe(device);
    ID3D11Device_Release(device);
    printf("done\n");
    return 0;
}

int main(int argc, char **argv)
{
    if ((argc != 2 && argc != 4) ||
        (strcmp(argv[1], "hardware") && strcmp(argv[1], "warp"))) {
        fprintf(stderr, "usage: %s hardware|warp [major minor]\n", argv[0]);
        return 1;
    }
    setvbuf(stdout, NULL, _IONBF, 0);
    return dump(!strcmp(argv[1], "warp"), argc == 4 ? atoi(argv[2]) : 0,
        argc == 4 ? atoi(argv[3]) : 0);
}
