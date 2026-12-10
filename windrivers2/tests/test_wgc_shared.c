/* SPDX-License-Identifier: MIT */
#include <assert.h>
#include <stdio.h>
#include "../src/um/osvgpu_umd_stub.c"

enum { width = 3, height = 2, hdr_row = width * 8 };
static BYTE shared_page[4096], blt_page[4096];
static osvgpu_umd_resource_desc exported;
static UINT allocations, locks, unlocks;

static HRESULT APIENTRY allocate_shared(HANDLE device, D3DDDICB_ALLOCATE *args)
{
    (void)device;
    assert(args->NumAllocations == 1 && args->hResource);
    D3DDDI_ALLOCATIONINFO2 *info = args->pAllocationInfo2;
    assert(!info->pSystemMem && info->PrivateDriverDataSize == sizeof(exported));
    memcpy(&exported, info->pPrivateDriverData, sizeof(exported));
    assert(!exported.user_address && !exported.flags);
    assert(exported.allocation_bytes == sizeof(shared_page));
    args->hKMResource = 10;
    info->hAllocation = 1;
    ++allocations;
    return S_OK;
}

static HRESULT APIENTRY lock_shared(HANDLE device, D3DDDICB_LOCK *lock)
{
    (void)device;
    assert(lock->Flags.LockEntire && (lock->hAllocation == 1 || lock->hAllocation == 2));
    lock->pData = lock->hAllocation == 1 ? shared_page : blt_page;
    ++locks;
    return S_OK;
}

static HRESULT APIENTRY unlock_shared(HANDLE device, const D3DDDICB_UNLOCK *unlock)
{
    (void)device;
    assert(unlock->NumAllocations == 1);
    ++unlocks;
    return S_OK;
}

int main(void)
{
    static const D3DDDI_DEVICECALLBACKS callbacks = {
        .pfnAllocateCb = allocate_shared, .pfnLockCb = lock_shared, .pfnUnlockCb = unlock_shared,
    };
    osvgpu_umd_adapter adapter = {0};
    osvgpu_umd_device producer = {.magic = OSVGPU_UMD_DEVICE_HANDLE_MAGIC,
        .adapter = &adapter, .callbacks = &callbacks};
    osvgpu_umd_device consumer = producer;
    const D3D10DDI_HDEVICE create_device = {&producer}, open_device = {&consumer};
    osvgpu_umd_resource source = {0}, opened = {0};
    const D3D10DDI_HRESOURCE create_handle = {&source}, open_handle = {&opened};
    const D3D10DDI_HRTRESOURCE runtime = {(HANDLE)1};
    const SIZE_T refused = (SIZE_T)-1;
    const D3D10DDI_MIPINFO mip = {width, height, 1, width, height, 1};
    BYTE pixels[height][hdr_row];
    for (UINT y = 0; y < height; ++y)
        for (UINT x = 0; x < hdr_row; ++x)
            pixels[y][x] = (BYTE)(1 + 31 * y + x);
    const D3D10_DDIARG_SUBRESOURCE_UP initial = {.pSysMem = pixels, .SysMemPitch = hdr_row};
    D3D10DDIARG_CREATERESOURCE create = {
        .pMipInfoList = &mip, .pInitialDataUP = &initial,
        .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D, .Usage = D3D10_DDI_USAGE_DEFAULT,
        .MiscFlags = D3D10_DDI_RESOURCE_MISC_SHARED, .MipLevels = 1, .ArraySize = 1,
        .SampleDesc.Count = 1, .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
    };
    assert(osvgpu_calc_private_resource_size(create_device, &create) == refused);
    adapter.features4 = OSVGPU_UMD_FEATURE4_SHARED_RGBA16F;
    const BOOL enabled = OSVGPU_INTERNAL_WGC_SHARED_RGBA16F;
    if (enabled) {
        memset(shared_page, 0xcd, sizeof(shared_page));
        assert(osvgpu_calc_private_resource_size(create_device, &create) == sizeof(source));
        osvgpu_create_resource(create_device, &create, create_handle, runtime);
        assert(allocations == 1 && source.allocated && !source.pixels);
        assert(exported.format == DXGI_FORMAT_R16G16B16A16_FLOAT &&
            exported.pitch == source.desc.pitch && exported.pitch >= hdr_row);
        assert(locks == 1 && unlocks == 1);
        for (UINT y = 0; y < height; ++y) {
            assert(!memcmp(shared_page + y * exported.pitch, pixels[y], hdr_row));
            assert(shared_page[y * exported.pitch + hdr_row] == 0xcd);
        }

        osvgpu_umd_resource_desc received = exported;
        D3DDDI_OPENALLOCATIONINFO info = {.hAllocation = 1,
            .pPrivateDriverData = &received, .PrivateDriverDataSize = sizeof(received)};
        D3D10DDIARG_OPENRESOURCE open = {
            .NumAllocations = 1, .pOpenAllocationInfo = &info, .hKMResource = {10},
        };
        received.pitch = width * 4; /* Would have passed the old four-byte size check. */
        osvgpu_open_resource(open_device, &open, open_handle, runtime);
        assert(!opened.allocated && consumer.last_error == D3DDDIERR_DEVICEREMOVED);
        received = exported;
        consumer.last_error = S_OK;
        osvgpu_open_resource(open_device, &open, open_handle, runtime);
        assert(opened.allocated && opened.device == &consumer && !opened.pixels);
        assert(opened.format == DXGI_FORMAT_R16G16B16A16_FLOAT);

        osvgpu_umd_resource destination = opened;
        destination.allocation = 2;
        destination.desc.width = width + 1;
        memset(blt_page, 0xcd, sizeof(blt_page));
        DXGI_DDI_ARG_BLT blt = {
            .hDevice = (DXGI_DDI_HDEVICE)(ULONG_PTR)&consumer,
            .hSrcResource = (DXGI_DDI_HRESOURCE)(ULONG_PTR)&opened,
            .hDstResource = (DXGI_DDI_HRESOURCE)(ULONG_PTR)&destination,
            .DstLeft = 1, .DstRight = width + 1, .DstBottom = height,
            .Rotate = DXGI_DDI_MODE_ROTATION_IDENTITY,
        };
        assert(osvgpu_dxgi_blt_impl(&blt) == S_OK && locks == 3 && unlocks == 3);
        for (UINT y = 0; y < height; ++y) {
            assert(blt_page[y * destination.desc.pitch] == 0xcd);
            assert(!memcmp(blt_page + y * destination.desc.pitch + 8, pixels[y], hdr_row));
        }
        DXGI_DDI_ARG_RESOLVESHAREDRESOURCE resolve = {.hDevice = blt.hDevice,
            .hResource = blt.hSrcResource};
        assert(osvgpu_dxgi_resolve(&resolve) == S_OK);
        destination.desc.format = DXGI_FORMAT_B8G8R8A8_UNORM;
        assert(osvgpu_dxgi_blt_impl(&blt) == DXGI_ERROR_UNSUPPORTED && locks == 3);
    } else {
        assert(osvgpu_calc_private_resource_size(create_device, &create) == refused);
    }

    create.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    create.pInitialDataUP = NULL;
    assert(osvgpu_calc_private_resource_size(create_device, &create) ==
        (enabled ? sizeof(source) : refused));
    if (enabled) {
        osvgpu_create_resource(create_device, &create, create_handle, runtime);
        assert(allocations == 2 && exported.format == DXGI_FORMAT_B8G8R8A8_UNORM &&
            source.allocated && !source.pixels);
    }
    printf("PASS WGC shared-surface gate=%d, BGRA copy-only and RGBA16F shared pixels\n", enabled);
    return 0;
}
