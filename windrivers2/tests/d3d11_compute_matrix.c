/* API readback probe. --compile-only is useful on a host without a D3D device. */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "d3d11_compute_cases.h"

#define RELEASE(type, obj) do { if (obj) type##_Release(obj); } while (0)
#define CHECK(operation) do { hr = (operation); if (FAILED(hr)) goto done; } while (0)

static int compare_uint(const void *p, const void *q)
{
    const UINT a = *(const UINT *)p, b = *(const UINT *)q;
    return (a > b) - (a < b);
}

static HRESULT execute(ID3D11Device *dev, ID3D11DeviceContext *ctx,
    const struct compute_case *test, ID3DBlob *blob)
{
    static const UINT zeros[4] = {0};
    const BOOL raw = test->kind == COMPUTE_RAW;
    const BOOL structured = test->kind == COMPUTE_STRUCTURED || test->kind == COMPUTE_APPEND;
    ID3D11ComputeShader *shader = NULL;
    ID3D11Buffer *output = NULL, *staging = NULL, *input = NULL, *arguments = NULL, *counter = NULL;
    ID3D11Texture2D *texture = NULL, *texture_staging = NULL;
    ID3D11UnorderedAccessView *uav = NULL, *src_uav = NULL;
    ID3D11Resource *result = NULL, *readback = NULL;
    HRESULT hr;
    UINT values[4], hidden_count;
    D3D11_MAPPED_SUBRESOURCE mapped;
    CHECK(ID3D11Device_CreateComputeShader(dev, ID3D10Blob_GetBufferPointer(blob),
        ID3D10Blob_GetBufferSize(blob), NULL, &shader));
    if (test->kind == COMPUTE_TEXTURE) {
        D3D11_TEXTURE2D_DESC desc = {2,2,1,1,DXGI_FORMAT_R32_UINT,{1,0},
            D3D11_USAGE_DEFAULT,D3D11_BIND_UNORDERED_ACCESS,0,0};
        CHECK(ID3D11Device_CreateTexture2D(dev, &desc, NULL, &texture));
        CHECK(ID3D11Device_CreateUnorderedAccessView(dev, (ID3D11Resource *)texture, NULL, &uav));
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        CHECK(ID3D11Device_CreateTexture2D(dev, &desc, NULL, &texture_staging));
        result = (ID3D11Resource *)texture;
        readback = (ID3D11Resource *)texture_staging;
    } else {
        const D3D11_BUFFER_DESC desc = {sizeof(zeros), D3D11_USAGE_DEFAULT,
            D3D11_BIND_UNORDERED_ACCESS, 0,
            raw ? D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS :
                structured ? D3D11_RESOURCE_MISC_BUFFER_STRUCTURED : 0,
            structured ? sizeof(UINT) : 0};
        const D3D11_SUBRESOURCE_DATA init = {zeros,0,0};
        D3D11_UNORDERED_ACCESS_VIEW_DESC view = {
            .Format = raw ? DXGI_FORMAT_R32_TYPELESS :
                structured ? DXGI_FORMAT_UNKNOWN : DXGI_FORMAT_R32_UINT,
            .ViewDimension = D3D11_UAV_DIMENSION_BUFFER,
            .Buffer = {0, 4, raw ? D3D11_BUFFER_UAV_FLAG_RAW :
                test->kind == COMPUTE_APPEND ? D3D11_BUFFER_UAV_FLAG_APPEND : 0},
        };
        CHECK(ID3D11Device_CreateBuffer(dev, &desc, &init, &output));
        CHECK(ID3D11Device_CreateUnorderedAccessView(dev, (ID3D11Resource *)output, &view, &uav));
        const D3D11_BUFFER_DESC stage_desc = {sizeof(zeros), D3D11_USAGE_STAGING,
            0, D3D11_CPU_ACCESS_READ, 0, 0};
        CHECK(ID3D11Device_CreateBuffer(dev, &stage_desc, NULL, &staging));
        result = (ID3D11Resource *)output;
        readback = (ID3D11Resource *)staging;
        if (test->kind == COMPUTE_CONSUME) {
            D3D11_BUFFER_DESC src_desc = desc;
            src_desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
            src_desc.StructureByteStride = sizeof(UINT);
            const D3D11_SUBRESOURCE_DATA src_init = {test->expected,0,0};
            view.Format = DXGI_FORMAT_UNKNOWN;
            view.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_APPEND;
            CHECK(ID3D11Device_CreateBuffer(dev, &src_desc, &src_init, &input));
            CHECK(ID3D11Device_CreateUnorderedAccessView(dev, (ID3D11Resource *)input, &view, &src_uav));
        }
    }

    ID3D11DeviceContext_CSSetShader(ctx, shader, NULL, 0);
    ID3D11UnorderedAccessView *views[2] = {src_uav ? src_uav : uav, src_uav ? uav : NULL};
    const UINT counts[2] = {src_uav ? 4 : test->kind == COMPUTE_APPEND ? 0 : UINT_MAX, UINT_MAX};
    ID3D11DeviceContext_CSSetUnorderedAccessViews(ctx, 0, src_uav ? 2 : 1, views, counts);
    if (test->kind == COMPUTE_INDIRECT) {
        const UINT words[] = {99,4,1,1};
        const D3D11_SUBRESOURCE_DATA init = {words,0,0};
        const D3D11_BUFFER_DESC desc = {sizeof(words), D3D11_USAGE_DEFAULT, 0, 0,
            D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS, 0};
        CHECK(ID3D11Device_CreateBuffer(dev, &desc, &init, &arguments));
        ID3D11DeviceContext_DispatchIndirect(ctx, arguments, sizeof(UINT));
    } else {
        const UINT groups = test->kind == COMPUTE_SHARED || test->kind == COMPUTE_BARRIER ? 1 : 4;
        ID3D11DeviceContext_Dispatch(ctx, groups, 1, 1);
    }
    views[0] = views[1] = NULL;
    ID3D11DeviceContext_CSSetUnorderedAccessViews(ctx, 0, src_uav ? 2 : 1, views, NULL);
    ID3D11DeviceContext_CopyResource(ctx, readback, result);
    CHECK(ID3D11DeviceContext_Map(ctx, readback, 0, D3D11_MAP_READ, 0, &mapped));
    if (texture) {
        for (UINT y = 0; y < 2; ++y)
            memcpy(values + 2*y, (const BYTE *)mapped.pData + y*mapped.RowPitch, 2*sizeof(UINT));
    } else {
        memcpy(values, mapped.pData, sizeof(values));
    }
    ID3D11DeviceContext_Unmap(ctx, readback, 0);
    if (test->kind == COMPUTE_APPEND || test->kind == COMPUTE_CONSUME) {
        qsort(values, 4, sizeof(values[0]), compare_uint);
        const D3D11_BUFFER_DESC desc = {sizeof(UINT), D3D11_USAGE_STAGING, 0,
            D3D11_CPU_ACCESS_READ, 0, 0};
        CHECK(ID3D11Device_CreateBuffer(dev, &desc, NULL, &counter));
        ID3D11DeviceContext_CopyStructureCount(ctx, counter, 0, src_uav ? src_uav : uav);
        CHECK(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)counter, 0, D3D11_MAP_READ, 0, &mapped));
        memcpy(&hidden_count, mapped.pData, sizeof(hidden_count));
        ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)counter, 0);
        if (hidden_count != (src_uav ? 0u : 4u)) { hr = E_FAIL; goto done; }
    }
    hr = memcmp(values, test->expected, sizeof(values)) ? E_FAIL : S_OK;
    printf(" observed=%u,%u,%u,%u", values[0],values[1],values[2],values[3]);
done:
    ID3D11DeviceContext_ClearState(ctx);
    RELEASE(ID3D11ComputeShader,shader);
    RELEASE(ID3D11UnorderedAccessView,src_uav);
    RELEASE(ID3D11UnorderedAccessView,uav);
    RELEASE(ID3D11Buffer,counter);
    RELEASE(ID3D11Buffer,arguments);
    RELEASE(ID3D11Buffer,input);
    RELEASE(ID3D11Buffer,staging);
    RELEASE(ID3D11Buffer,output);
    RELEASE(ID3D11Texture2D,texture_staging);
    RELEASE(ID3D11Texture2D,texture);
    return hr;
}

int main(int argc, char **argv)
{
    const BOOL compile_only = argc == 2 && !strcmp(argv[1], "--compile-only");
    const BOOL warp = argc == 2 && !strcmp(argv[1], "--warp");
    if (argc != 1 && !compile_only && !warp) return 2;
    unsigned passed = 0, failed = 0, skipped = 0;
    for (unsigned i = 0; i < sizeof(compute_cases)/sizeof(compute_cases[0]); ++i) {
        const struct compute_case *test = &compute_cases[i];
        ID3DBlob *blob = NULL, *messages = NULL;
        ID3D11Device *dev = NULL;
        ID3D11DeviceContext *ctx = NULL;
        const D3D_FEATURE_LEVEL level = test->profile[3] == '5' ? D3D_FEATURE_LEVEL_11_0 :
            test->profile[5] == '1' ? D3D_FEATURE_LEVEL_10_1 : D3D_FEATURE_LEVEL_10_0;
        printf("CASE %s profile=%s", test->name, test->profile);
        HRESULT hr = D3DCompile(test->source, strlen(test->source), test->name,
            NULL, NULL, "main", test->profile, D3DCOMPILE_SKIP_OPTIMIZATION, 0, &blob, &messages);
        if (FAILED(hr)) {
            printf(" COMPILE_FAIL hr=%08lx\n", (unsigned long)hr);
            if (messages) fputs(ID3D10Blob_GetBufferPointer(messages), stdout);
            ++failed;
        } else if (compile_only) {
            puts(" COMPILE_PASS");
            ++passed;
        } else {
            hr = D3D11CreateDevice(NULL, warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE,
                NULL, 0, &level, 1, D3D11_SDK_VERSION, &dev, NULL, &ctx);
            if (FAILED(hr)) {
                printf(" DEVICE_UNAVAILABLE hr=%08lx\n", (unsigned long)hr);
                ++skipped;
            } else {
                D3D11_FEATURE_DATA_D3D10_X_HARDWARE_OPTIONS caps = {0};
                if (level != D3D_FEATURE_LEVEL_11_0)
                    ID3D11Device_CheckFeatureSupport(dev, D3D11_FEATURE_D3D10_X_HARDWARE_OPTIONS,
                        &caps, sizeof(caps));
                if (level != D3D_FEATURE_LEVEL_11_0 &&
                        !caps.ComputeShaders_Plus_RawAndStructuredBuffers_Via_Shader_4_x) {
                    puts(" COMPUTE_4X_UNADVERTISED");
                    ++skipped;
                } else {
                    hr = execute(dev, ctx, test, blob);
                    printf(" %s hr=%08lx\n", SUCCEEDED(hr) ? "READBACK_PASS" : "READBACK_FAIL",
                        (unsigned long)hr);
                    if (SUCCEEDED(hr)) ++passed;
                    else ++failed;
                }
            }
        }
        RELEASE(ID3D11DeviceContext,ctx);
        RELEASE(ID3D11Device,dev);
        RELEASE(ID3D10Blob,messages);
        RELEASE(ID3D10Blob,blob);
    }
    printf("RESULT compute cases pass=%u fail=%u unavailable=%u\n", passed, failed, skipped);
    return failed || skipped ? 1 : 0;
}
