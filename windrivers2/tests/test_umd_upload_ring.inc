/* SPDX-License-Identifier: MIT */
/* Uploads into a texture the GPU has been given (osvgpu_umd_upload_ring.inc),
 * included by test_umd_draw.c after the discard model whose signals and GPU it
 * shares: the GPU is a count of submissions, and a retire event is set once the
 * submissions before it have completed. */
struct upload_copy {
    D3DKMT_HANDLE source, destination;
    osvgpu_wddm_color_copy packet;
    UINT level; /* of a level copy; UINT32_MAX for COPY_COLOR */
};
static struct upload_copy upload_copies[32];
static UINT upload_copy_count;
static osvgpu_umd_device *upload_device;
/* The format each ring surface was allocated with, by handle - 700. */
static UINT upload_surface_format[64];

static HRESULT APIENTRY allocate_upload(HANDLE device, D3DDDICB_ALLOCATE *allocate)
{
    D3DDDI_ALLOCATIONINFO2 *info = allocate->pAllocationInfo2;
    const osvgpu_umd_resource_desc *desc = info->pPrivateDriverData;
    const UINT texel_bytes = desc->format == OSVGPU_ESCAPE_FORMAT_R8_UNORM ||
        desc->format == OSVGPU_ESCAPE_FORMAT_A8_UNORM ? 1u : 4u;
    assert(device == (HANDLE)2 && !allocate->hResource && allocate->NumAllocations == 1);
    assert(info->PrivateDriverDataSize == sizeof(*desc) && !desc->flags &&
        desc->width == OSVGPU_UPLOAD_WIDTH && desc->height == OSVGPU_UPLOAD_HEIGHT &&
        desc->pitch == OSVGPU_UPLOAD_WIDTH * texel_bytes &&
        desc->allocation_bytes == desc->pitch * desc->height &&
        desc->user_address == (ULONG_PTR)info->pSystemMem);
    if (FAILED(discard_internal_result)) return discard_internal_result;
    info->hAllocation = 700 + discard_internal_allocs++;
    assert(info->hAllocation - 700 < ARRAYSIZE(upload_surface_format));
    upload_surface_format[info->hAllocation - 700] = desc->format;
    struct discard_backing *backing = discard_slot(info->hAllocation);
    assert(!backing->live);
    *backing = (struct discard_backing){.memory = (void *)info->pSystemMem, .live = TRUE};
    return S_OK;
}

static HRESULT APIENTRY render_upload(HANDLE device, D3DDDICB_RENDER *render)
{
    assert(device == (HANDLE)2 && render->hContext == (HANDLE)3);
    const BOOL leveled = render->CommandLength == sizeof(osvgpu_wddm_level_copy);
    assert((leveled || render->CommandLength == sizeof(osvgpu_wddm_color_copy)) &&
        render->NumAllocations == 2 && upload_copy_count < ARRAYSIZE(upload_copies));
    struct upload_copy *copy = &upload_copies[upload_copy_count++];
    memcpy(&copy->packet, upload_device->command_buffer, sizeof(copy->packet));
    copy->level = UINT32_MAX;
    if (leveled) {
        osvgpu_wddm_level_copy whole;
        memcpy(&whole, upload_device->command_buffer, sizeof(whole));
        copy->level = whole.destination_level;
    }
    assert(copy->packet.size == render->CommandLength);
    copy->source = upload_device->allocation_list[0].hAllocation;
    copy->destination = upload_device->allocation_list[1].hAllocation;
    assert(copy->packet.operation == (leveled ? OSVGPU_WDDM_COMMAND_COPY_COLOR_LEVEL :
                                                OSVGPU_WDDM_COMMAND_COPY_COLOR) &&
        !upload_device->allocation_list[0].WriteOperation &&
        upload_device->allocation_list[1].WriteOperation);
    ++discard_submitted;
    return S_OK;
}

/* The copy named by `copy` took these texels from the start of its surface. */
static void upload_expect(const struct upload_copy *copy, D3DKMT_HANDLE destination,
    UINT x, UINT y, UINT width, UINT height, UINT first)
{
    assert(copy->destination == destination && copy->source >= 700);
    assert(!copy->packet.source_x && !copy->packet.source_y &&
        copy->packet.destination_x == x && copy->packet.destination_y == y &&
        copy->packet.width == width && copy->packet.height == height);
    const BYTE *pages = discard_slot(copy->source)->memory;
    for (UINT row = 0; row < height; ++row)
        for (UINT column = 0; column < width; ++column) {
            UINT texel;
            memcpy(&texel, pages + row * OSVGPU_UPLOAD_WIDTH * 4u + column * 4u, 4);
            assert(texel == first + row * 1000u + column);
        }
}

static void upload_fill(UINT *texels, UINT width, UINT height, UINT first)
{
    for (UINT row = 0; row < height; ++row)
        for (UINT column = 0; column < width; ++column)
            texels[row * width + column] = first + row * 1000u + column;
}

/* The copy named by `copy` is the piece (x, y, width, height) of a texture whose
 * rows are `stride` texels apart: its texels are read from `texels` there. */
static void upload_expect_piece(const struct upload_copy *copy, D3DKMT_HANDLE destination,
    UINT x, UINT y, UINT width, UINT height, const UINT *texels, UINT stride)
{
    assert(copy->destination == destination && copy->source >= 700);
    assert(!copy->packet.source_x && !copy->packet.source_y &&
        copy->packet.destination_x == x && copy->packet.destination_y == y &&
        copy->packet.width == width && copy->packet.height == height);
    const BYTE *pages = discard_slot(copy->source)->memory;
    for (UINT row = 0; row < height; ++row)
        for (UINT column = 0; column < width; ++column) {
            UINT texel;
            memcpy(&texel, pages + row * OSVGPU_UPLOAD_WIDTH * 4u + column * 4u, 4);
            assert(texel == texels[(y + row) * stride + x + column]);
        }
}

static void test_upload_ring(D3D10DDI_HADAPTER adapter,
    PFND3D10DDI_CREATEDEVICE create_device, D3D10DDIARG_CREATEDEVICE create, BOOL use_10_1)
{
    D3DDDI_DEVICECALLBACKS callbacks = *create.pKTCallbacks;
    callbacks.pfnAllocateCb = allocate_upload;
    callbacks.pfnDeallocateCb = free_discard;
    callbacks.pfnMakeResidentCb = resident_discard;
    callbacks.pfnEvictCb = evict_discard;
    callbacks.pfnDeallocate2Cb = free2_discard;
    callbacks.pfnRenderCb = render_upload;
    callbacks.pfnSignalSynchronizationObject2Cb = signal_discard;
    callbacks.pfnLockCb = lock_discard;
    callbacks.pfnUnlockCb = unlock_discard;
    const D3D10DDI_CORELAYER_DEVICECALLBACKS core = {.pfnSetErrorCb = error_discard};
    create.pKTCallbacks = &callbacks;
    create.DXGIBaseDDI = (DXGI_DDI_BASE_ARGS){0};
    create.pUMCallbacks = &core;
    create.hRTCoreLayer.handle = &discard_buffer;
    discard_reset();
    upload_copy_count = 0;
    assert(create_device(adapter, &create) == S_OK);
    D3D10DDI_HDEVICE handle = create.hDrvDevice;
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    upload_device = device;
    PFND3D10DDI_RESOURCEUPDATESUBRESOURCEUP update = use_10_1 ?
        create.p10_1DeviceFuncs->pfnResourceUpdateSubresourceUP :
        create.pDeviceFuncs->pfnResourceUpdateSubresourceUP;
    PFND3D10DDI_RESOURCECOPYREGION copy_region = use_10_1 ?
        create.p10_1DeviceFuncs->pfnResourceCopyRegion :
        create.pDeviceFuncs->pfnResourceCopyRegion;
    PFND3D10DDI_OPENRESOURCE open_resource = use_10_1 ?
        create.p10_1DeviceFuncs->pfnOpenResource : create.pDeviceFuncs->pfnOpenResource;
    assert(device && device->direct_upload && device->gpu_color_copy && update && copy_region &&
        open_resource);
    resource11_errors = 0;

    /* A one-mip block-linear texture that a draw has already read. */
    struct osvgpu_mip_layout layout;
    assert(!osvgpu_color_mip_layout_make(OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM, 640, 320, 1,
                                         &layout));
    const UINT bytes = (layout.bytes + 4095u) & ~4095u;
    static BYTE texture_pages[2u * 1024u * 1024u];
    assert(bytes <= sizeof(texture_pages));
    osvgpu_umd_resource texture = {
        .magic = OSVGPU_UMD_RESOURCE_HANDLE_MAGIC, .device = device, .allocated = TRUE,
        .resident = TRUE, .allocation = 602, .gpu_referenced = TRUE,
        .usage = D3D10_DDI_USAGE_DEFAULT, .bind_flags = D3D10_DDI_BIND_SHADER_RESOURCE,
        .format = DXGI_FORMAT_R8G8B8A8_UNORM, .pixels = texture_pages,
        .desc = {.width = 640, .height = 320, .pitch = layout.levels[0].row_bytes,
                 .format = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM,
                 .flags = OSVGPU_UMD_RESOURCE_TILED_MIPS |
                     (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT),
                 .allocation_bytes = bytes},
    };
    discard_backings[0] = (struct discard_backing){
        .memory = texture_pages, .live = TRUE, .resident = TRUE};
    const D3D10DDI_HRESOURCE target = {&texture};
    static UINT texels[320 * 640];

    /* Eight uploads while the GPU completes nothing: no lock, no wait, one
     * surface and one retire event each. */
    for (UINT i = 0; i < OSVGPU_UPLOAD_SLOTS; ++i) {
        upload_fill(texels, 64, 32, i << 20);
        const D3D10_DDI_BOX box = {(LONG)i * 8, (LONG)i, 0,
                                   (LONG)i * 8 + 64, (LONG)i + 32, 1};
        update(handle, target, 0, &box, texels, 64 * 4, 0);
        assert(device->last_error == S_OK && !resource11_errors);
        assert(upload_copy_count == i + 1 && discard_internal_allocs == i + 1 &&
            discard_signals == i + 1 && !discard_locks);
        upload_expect(&upload_copies[i], 602, i * 8, i, 64, 32, i << 20);
    }
    /* The ninth needs the first surface again: it waits for that copy alone,
     * which another thread completes. */
    HANDLE later = CreateThread(NULL, 0, discard_complete_later, (void *)(UINT_PTR)1, 0, NULL);
    assert(later);
    upload_fill(texels, 512, 256, 0x900000u);
    const D3D10_DDI_BOX whole_surface = {128, 64, 0, 640, 320, 1};
    update(handle, target, 0, &whole_surface, texels, 512 * 4, 0);
    assert(device->last_error == S_OK && upload_copy_count == 9 && discard_completed == 1 &&
        discard_internal_allocs == OSVGPU_UPLOAD_SLOTS && !discard_locks);
    assert(upload_copies[8].source == upload_copies[0].source);
    upload_expect(&upload_copies[8], 602, 128, 64, 512, 256, 0x900000u);
    assert(WaitForSingleObject(later, 5000) == WAIT_OBJECT_0);
    CloseHandle(later);
    discard_gpu_run(discard_submitted);

    /* A staging texture the GPU never had: its texels go the same way. */
    static UINT staging_pages[64 * 16];
    upload_fill(staging_pages, 64, 16, 0xa00000u);
    osvgpu_umd_resource staging = {
        .magic = OSVGPU_UMD_RESOURCE_HANDLE_MAGIC, .device = device, .allocated = TRUE,
        .allocation = 603, .usage = D3D10_DDI_USAGE_STAGING,
        .format = DXGI_FORMAT_R8G8B8A8_UNORM, .pixels = staging_pages,
        .desc = {.width = 64, .height = 16, .pitch = 256,
                 .format = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM, .allocation_bytes = 4096},
    };
    const D3D10DDI_HRESOURCE source = {&staging};
    const D3D10_DDI_BOX part = {0, 0, 0, 64, 16, 1};
    copy_region(handle, target, 0, 100, 200, 0, source, 0, &part);
    assert(device->last_error == S_OK && !resource11_errors && upload_copy_count == 10 &&
        !discard_locks && !staging.gpu_referenced);
    upload_expect(&upload_copies[9], 602, 100, 200, 64, 16, 0xa00000u);

    /* Everything else locks as before. After each lock a draw is stood in for
     * by setting gpu_referenced again (card #300). */
    upload_fill(texels, 513, 4, 0);
    const D3D10_DDI_BOX small = {1, 1, 0, 9, 9, 1};
    device->direct_upload = FALSE;
    update(handle, target, 0, &small, texels, 513 * 4, 0);
    assert(upload_copy_count == 10 && discard_locks == 1);
    device->direct_upload = TRUE;
    texture.gpu_referenced = TRUE;
    device->gpu_color_copy = FALSE;
    update(handle, target, 0, &small, texels, 513 * 4, 0);
    assert(upload_copy_count == 10 && discard_locks == 2);
    device->gpu_color_copy = TRUE;
    texture.gpu_referenced = TRUE;
    texture.misc_flags = D3D10_DDI_RESOURCE_MISC_SHARED;
    update(handle, target, 0, &small, texels, 513 * 4, 0);
    assert(upload_copy_count == 10 && discard_locks == 3);
    texture.misc_flags = 0;
    /* A texture the GPU was never given takes neither a copy nor a lock. */
    texture.gpu_referenced = FALSE;
    update(handle, target, 0, &small, texels, 513 * 4, 0);
    assert(device->last_error == S_OK && upload_copy_count == 10 && discard_locks == 3);
    texture.gpu_referenced = TRUE;

    /* The other channel order has surfaces of its own. */
    texture.desc.format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM;
    texture.format = DXGI_FORMAT_B8G8R8A8_UNORM;
    upload_fill(texels, 8, 8, 0xb00000u);
    update(handle, target, 0, &small, texels, 8 * 4, 0);
    assert(device->last_error == S_OK && upload_copy_count == 11 &&
        discard_internal_allocs == OSVGPU_UPLOAD_SLOTS + 1 && discard_locks == 3);
    upload_expect(&upload_copies[10], 602, 1, 1, 8, 8, 0xb00000u);

    /* A pitch-linear texture, as a single-mip shader resource is: copied only
     * where the miniport takes two linear surfaces. */
    texture.desc.format = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM;
    texture.format = DXGI_FORMAT_R8G8B8A8_UNORM;
    texture.desc.flags = 0;
    texture.desc.pitch = 640 * 4;
    texture.desc.allocation_bytes = 640 * 4 * 320;
    const UINT saved_features3 = device->adapter->adapter_info.features3;
    device->adapter->adapter_info.features3 &= ~OSVGPU_UMD_FEATURE3_LINEAR_COLOR_COPY;
    update(handle, target, 0, &small, texels, 8 * 4, 0);
    assert(device->last_error == S_OK && upload_copy_count == 11 && discard_locks == 4 &&
        !texture.gpu_referenced);
    texture.gpu_referenced = TRUE;
    device->adapter->adapter_info.features3 |= OSVGPU_UMD_FEATURE3_LINEAR_COLOR_COPY;
    upload_fill(texels, 8, 8, 0xc00000u);
    update(handle, target, 0, &small, texels, 8 * 4, 0);
    assert(device->last_error == S_OK && upload_copy_count == 12 && discard_locks == 4);
    upload_expect(&upload_copies[11], 602, 1, 1, 8, 8, 0xc00000u);
    upload_fill(staging_pages, 64, 16, 0xd00000u);
    copy_region(handle, target, 0, 7, 9, 0, source, 0, &part);
    assert(device->last_error == S_OK && upload_copy_count == 13 && discard_locks == 4);
    upload_expect(&upload_copies[12], 602, 7, 9, 64, 16, 0xd00000u);
    device->adapter->adapter_info.features3 = saved_features3;

    /* A rectangle larger than one surface is queued in pieces, in row order,
     * on the tiled texture: the whole 640x320 texture is four copies of
     * 512x256, 128x256, 512x64 and 128x64. Waits: none, as the GPU has run
     * everything above. */
    discard_gpu_run(discard_submitted);
    texture.desc.flags = OSVGPU_UMD_RESOURCE_TILED_MIPS |
        (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    texture.desc.pitch = layout.levels[0].row_bytes;
    texture.desc.allocation_bytes = bytes;
    for (UINT i = 0; i < 640u * 320u; ++i) texels[i] = 0xe00000u + i;
    const UINT before_pieces = upload_copy_count;
    const D3D10_DDI_BOX whole_texture = {0, 0, 0, 640, 320, 1};
    update(handle, target, 0, &whole_texture, texels, 640 * 4, 0);
    assert(device->last_error == S_OK && !resource11_errors &&
        upload_copy_count == before_pieces + 4 && discard_locks == 4);
    upload_expect_piece(&upload_copies[13], 602, 0, 0, 512, 256, texels, 640);
    upload_expect_piece(&upload_copies[14], 602, 512, 0, 128, 256, texels, 640);
    upload_expect_piece(&upload_copies[15], 602, 0, 256, 512, 64, texels, 640);
    upload_expect_piece(&upload_copies[16], 602, 512, 256, 128, 64, texels, 640);
    discard_gpu_run(discard_submitted);

    /* A texture this device opened (another device's shared surface, a standard
     * surface or the primary) keeps the lock, also after the GPU has used it. */
    discard_gpu_run(discard_submitted);
    const osvgpu_umd_resource_desc shared = {
        .magic = OSVGPU_UMD_RESOURCE_MAGIC, .version = OSVGPU_UMD_RESOURCE_VERSION,
        .size = sizeof(shared), .width = 640, .height = 320, .pitch = 640 * 4,
        .format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM, .allocation_bytes = 640 * 4 * 320,
    };
    const osvgpu_umd_standard_desc standard = {
        .magic = OSVGPU_WDDM_STANDARD_MAGIC, .version = OSVGPU_WDDM_PRIMARY_VERSION,
        .size = sizeof(standard), .width = 640, .height = 320, .pitch = 640 * 4,
        .format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM, .allocation_bytes = 640 * 4 * 320,
    };
    osvgpu_umd_standard_desc primary = standard;
    primary.magic = OSVGPU_WDDM_PRIMARY_MAGIC;
    const struct {
        const void *data;
        UINT bytes;
        enum osvgpu_pitch_origin origin;
    } opens[] = {
        {&shared, sizeof(shared), OSVGPU_PITCH_OPEN_UMD},
        {&standard, sizeof(standard), OSVGPU_PITCH_OPEN_STANDARD},
        {&primary, sizeof(primary), OSVGPU_PITCH_OPEN_PRIMARY},
    };
    /* The opened textures are pitch-linear: a miniport that copies into those. */
    device->adapter->adapter_info.features3 |= OSVGPU_UMD_FEATURE3_LINEAR_COLOR_COPY;
    for (UINT i = 0; i < ARRAYSIZE(opens); ++i) {
        D3DDDI_OPENALLOCATIONINFO info = {
            .hAllocation = 602, .pPrivateDriverData = (void *)opens[i].data,
            .PrivateDriverDataSize = opens[i].bytes,
        };
        const D3D10DDIARG_OPENRESOURCE open = {
            .NumAllocations = 1, .pOpenAllocationInfo = &info,
        };
        static osvgpu_umd_resource opened;
        const D3D10DDI_HRESOURCE opened_handle = {&opened};
        open_resource(handle, &open, opened_handle, (D3D10DDI_HRTRESOURCE){0});
        assert(!resource11_errors && opened.allocated && opened.pitch_origin == opens[i].origin &&
            opened.usage == D3D10_DDI_USAGE_DEFAULT);
        /* As after a draw that named it. */
        opened.gpu_referenced = TRUE;
        opened.resident = TRUE;
        const UINT copies = upload_copy_count, locks = discard_locks;
        upload_fill(texels, 8, 8, 0xf00000u + (i << 12));
        update(handle, opened_handle, 0, &small, texels, 8 * 4, 0);
        assert(device->last_error == S_OK && !resource11_errors);
        assert(upload_copy_count == copies && discard_locks == locks + 1);
        UINT first_texel;
        memcpy(&first_texel, texture_pages + 640 * 4 + 4, sizeof(first_texel));
        assert(first_texel == 0xf00000u + (i << 12));
        /* Control: model a local, non-scanout texture with the same backing
         * shape, once a draw has named it again. */
        opened.gpu_referenced = TRUE;
        opened.pitch_origin = OSVGPU_PITCH_CREATE;
        opened.scanout_primary = FALSE;
        opened.misc_flags = 0;
        discard_gpu_run(discard_submitted);
        update(handle, opened_handle, 0, &small, texels, 8 * 4, 0);
        assert(device->last_error == S_OK && !resource11_errors &&
            upload_copy_count == copies + 1 && discard_locks == locks + 1);
        upload_expect(&upload_copies[copies], 602, 1, 1, 8, 8, 0xf00000u + (i << 12));
        discard_gpu_run(discard_submitted);
    }
    device->adapter->adapter_info.features3 = saved_features3;

    /* sRGB and typeless RGBA8 and BGRA8 textures (card #132). Creation stores
     * each as UNORM of the same channel order (osvgpu_rgba8_storage_format),
     * and the ring goes by that storage format: their texels go as they are,
     * through the surfaces of that order, with no lock. */
    static const struct { UINT format, storage; } same_bytes[] = {
        {OSVGPU_DXGI_FORMAT_RGBA8_SRGB, OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM},
        {OSVGPU_DXGI_FORMAT_RGBA8_TYPELESS, OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM},
        {OSVGPU_DXGI_FORMAT_BGRA8_SRGB, OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM},
        {OSVGPU_DXGI_FORMAT_BGRA8_TYPELESS, OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM},
    };
    const UINT locks_before_formats = discard_locks;
    for (UINT i = 0; i < ARRAYSIZE(same_bytes); ++i) {
        assert(osvgpu_rgba8_storage_format(same_bytes[i].format) ==
               same_bytes[i].storage);
        texture.format = (DXGI_FORMAT)same_bytes[i].format;
        texture.desc.format = same_bytes[i].storage;
        upload_copy_count = 0;
        const UINT first = 0xf00000u + (i << 16);
        upload_fill(texels, 8, 8, first);
        update(handle, target, 0, &small, texels, 8 * 4, 0);
        assert(device->last_error == S_OK && !resource11_errors &&
            upload_copy_count == 1 && discard_locks == locks_before_formats);
        upload_expect(&upload_copies[0], 602, 1, 1, 8, 8, first);
        assert(upload_surface_format[upload_copies[0].source - 700] ==
               same_bytes[i].storage);
        discard_gpu_run(discard_submitted);
    }
    /* BGRX8 keeps BGRX storage (card #179). A pitch-linear one takes the ring
     * where the miniport writes BGRX8 from a linear BGRA8 surface; its bytes
     * go through a surface of that format. */
    BOOL named_level;
    assert(osvgpu_upload_eligible(device, &texture, 0, 1, 1, 8, 8, &named_level));
    static const DXGI_FORMAT without_alpha[] = {
        DXGI_FORMAT_B8G8R8X8_UNORM, DXGI_FORMAT_B8G8R8X8_UNORM_SRGB};
    const UINT features3_before = device->adapter->adapter_info.features3;
    const osvgpu_umd_resource_desc block_linear = texture.desc;
    texture.desc.flags = 0;
    texture.desc.pitch = 640 * 4;
    texture.desc.allocation_bytes = 640 * 4 * 320;
    device->adapter->adapter_info.features3 |= OSVGPU_UMD_FEATURE3_LINEAR_COLOR_COPY;
    for (UINT i = 0; i < ARRAYSIZE(without_alpha); ++i) {
        texture.format = without_alpha[i];
        texture.desc.format = osvgpu_rgba8_storage_format(without_alpha[i]);
        assert(osvgpu_bgrx8_format(texture.desc.format));
        device->adapter->adapter_info.features3 &= ~OSVGPU_UMD_FEATURE3_BGRX_COLOR_COPY;
        assert(!osvgpu_upload_eligible(device, &texture, 0, 1, 1, 8, 8, &named_level));
        device->adapter->adapter_info.features3 |= OSVGPU_UMD_FEATURE3_BGRX_COLOR_COPY;
        assert(osvgpu_upload_eligible(device, &texture, 0, 1, 1, 8, 8, &named_level) &&
               !named_level);
        assert(!osvgpu_upload_eligible(device, &texture, 1, 1, 1, 8, 8, &named_level));
        /* It still needs the copy between two linear surfaces. */
        device->adapter->adapter_info.features3 &= ~OSVGPU_UMD_FEATURE3_LINEAR_COLOR_COPY;
        assert(!osvgpu_upload_eligible(device, &texture, 0, 1, 1, 8, 8, &named_level));
        device->adapter->adapter_info.features3 |= OSVGPU_UMD_FEATURE3_LINEAR_COLOR_COPY;
        upload_copy_count = 0;
        const UINT first = 0x1100000u + (i << 16);
        upload_fill(texels, 8, 8, first);
        update(handle, target, 0, &small, texels, 8 * 4, 0);
        assert(device->last_error == S_OK && !resource11_errors &&
            upload_copy_count == 1 && discard_locks == locks_before_formats);
        upload_expect(&upload_copies[0], 602, 1, 1, 8, 8, first);
        assert(upload_surface_format[upload_copies[0].source - 700] ==
               OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM);
        discard_gpu_run(discard_submitted);
    }
    /* A level of a BGRX8 UNORM chain goes through the ring where the miniport
     * writes into such a level (card #250), from a BGRA8 surface. Without that
     * bit, or without the level copy or the BGRX8 copy, it keeps the lock, and
     * so does an sRGB chain. The chain is laid out as creation does it. */
    texture.format = DXGI_FORMAT_B8G8R8X8_UNORM;
    texture.desc.format = OSVGPU_DXGI_FORMAT_BGRX8_UNORM;
    texture.desc.version = OSVGPU_UMD_RESOURCE_VERSION;
    struct osvgpu_mip_layout bgrx_chain;
    assert(!osvgpu_color_mip_layout_make(OSVGPU_DXGI_FORMAT_BGRX8_UNORM, 640, 320, 3,
                                         &bgrx_chain));
    texture.desc.flags = OSVGPU_UMD_RESOURCE_TILED_MIPS |
        (3u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    texture.desc.pitch = bgrx_chain.levels[0].row_bytes;
    texture.desc.allocation_bytes = (bgrx_chain.bytes + 4095u) & ~4095u;
    assert(texture.desc.allocation_bytes <= sizeof(texture_pages));
    static const UINT bgrx_level_bits[] = {OSVGPU_UMD_FEATURE3_BGRX_LEVEL_COPY,
        OSVGPU_UMD_FEATURE3_COLOR_LEVEL_COPY, OSVGPU_UMD_FEATURE3_BGRX_COLOR_COPY};
    UINT all_bits = features3_before;
    for (UINT i = 0; i < ARRAYSIZE(bgrx_level_bits); ++i)
        all_bits |= bgrx_level_bits[i];
    for (UINT i = 0; i < ARRAYSIZE(bgrx_level_bits); ++i) {
        device->adapter->adapter_info.features3 = all_bits & ~bgrx_level_bits[i];
        for (UINT level = 0; level < 3; ++level)
            assert(!osvgpu_upload_eligible(device, &texture, level, 1, 1, 8, 8,
                                           &named_level));
    }
    device->adapter->adapter_info.features3 = all_bits;
    assert(!osvgpu_upload_eligible(device, &texture, 3, 1, 1, 8, 8, &named_level));
    texture.desc.format = OSVGPU_DXGI_FORMAT_BGRX8_SRGB;
    for (UINT level = 0; level < 3; ++level)
        assert(!osvgpu_upload_eligible(device, &texture, level, 1, 1, 8, 8,
                                       &named_level));
    texture.desc.format = OSVGPU_DXGI_FORMAT_BGRX8_UNORM;
    for (UINT level = 0; level < 3; ++level) {
        upload_copy_count = 0;
        const UINT value = 0x1180000u + (level << 12);
        upload_fill(texels, 8, 8, value);
        update(handle, target, level, &small, texels, 8 * 4, 0);
        assert(device->last_error == S_OK && !resource11_errors &&
            upload_copy_count == 1 && discard_locks == locks_before_formats &&
            upload_copies[0].level == level);
        upload_expect(&upload_copies[0], 602, 1, 1, 8, 8, value);
        assert(upload_surface_format[upload_copies[0].source - 700] ==
               OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM);
        discard_gpu_run(discard_submitted);
    }
    texture.desc = block_linear;
    device->adapter->adapter_info.features3 = features3_before;
    texture.format = DXGI_FORMAT_R8G8B8A8_UNORM;
    texture.desc.format = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM;

    /* One row with pitch 0 goes through the ring like any other (card #165). */
    discard_gpu_run(discard_submitted);
    upload_fill(texels, 64, 1, 0x123400u);
    const D3D10_DDI_BOX one_row = {3, 5, 0, 67, 6, 1};
    const UINT row_copies = upload_copy_count, row_locks = discard_locks;
    update(handle, target, 0, &one_row, texels, 0, 0);
    assert(device->last_error == S_OK && !resource11_errors &&
        upload_copy_count == row_copies + 1 && discard_locks == row_locks);
    upload_expect(&upload_copies[row_copies], 602, 3, 5, 64, 1, 0x123400u);

    /* A level of a block-linear mip chain: the copy names the level, and the
     * rectangle is in that level's texels. 640x320 with five levels. */
    struct osvgpu_mip_layout chain;
    assert(!osvgpu_color_mip_layout_make(OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM, 640, 320, 5,
                                         &chain));
    const UINT chain_bytes = (chain.bytes + 4095u) & ~4095u;
    assert(chain_bytes <= sizeof(texture_pages) && chain.levels[2].width == 160 &&
        chain.levels[2].height == 80);
    texture.desc.version = OSVGPU_UMD_RESOURCE_VERSION;
    texture.desc.format = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM;
    texture.format = DXGI_FORMAT_R8G8B8A8_UNORM;
    texture.desc.flags = OSVGPU_UMD_RESOURCE_TILED_MIPS |
        (5u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    texture.desc.pitch = chain.levels[0].row_bytes;
    texture.desc.allocation_bytes = chain_bytes;
    device->adapter->adapter_info.features3 |= OSVGPU_UMD_FEATURE3_COLOR_LEVEL_COPY;
    for (UINT level = 0; level < 3; ++level) {
        const UINT copies = upload_copy_count, locks = discard_locks;
        upload_fill(texels, 8, 8, 0x1100000u + (level << 12));
        update(handle, target, level, &small, texels, 8 * 4, 0);
        assert(device->last_error == S_OK && !resource11_errors &&
            upload_copy_count == copies + 1 && discard_locks == locks);
        assert(upload_copies[copies].level == level);
        upload_expect(&upload_copies[copies], 602, 1, 1, 8, 8, 0x1100000u + (level << 12));
        discard_gpu_run(discard_submitted);
    }
    /* A whole level, without a box, and the last one, 40x20. */
    {
        const UINT copies = upload_copy_count, locks = discard_locks;
        upload_fill(texels, 40, 20, 0x1200000u);
        update(handle, target, 4, NULL, texels, 40 * 4, 0);
        assert(device->last_error == S_OK && upload_copy_count == copies + 1 &&
            discard_locks == locks && upload_copies[copies].level == 4);
        upload_expect(&upload_copies[copies], 602, 0, 0, 40, 20, 0x1200000u);
        discard_gpu_run(discard_submitted);
        /* From a staging texture into a level. */
        upload_fill(staging_pages, 64, 16, 0x1300000u);
        copy_region(handle, target, 2, 7, 9, 0, source, 0, &part);
        assert(device->last_error == S_OK && !resource11_errors &&
            upload_copy_count == copies + 2 && discard_locks == locks &&
            upload_copies[copies + 1].level == 2);
        upload_expect(&upload_copies[copies + 1], 602, 7, 9, 64, 16, 0x1300000u);
        discard_gpu_run(discard_submitted);
    }
    /* A miniport without the level copy: an update of a level takes the lock,
     * and the texels land in the level. The lock gives the chain back to the
     * CPU (card #300): the next level is written without one. */
    device->adapter->adapter_info.features3 &= ~OSVGPU_UMD_FEATURE3_COLOR_LEVEL_COPY;
    texture.gpu_referenced = TRUE;
    for (UINT level = 0; level < 3; level += 2) {
        const UINT copies = upload_copy_count, locks = discard_locks;
        upload_fill(texels, 8, 8, 0x1400000u + (level << 12));
        update(handle, target, level, &small, texels, 8 * 4, 0);
        assert(device->last_error == S_OK && !resource11_errors &&
            upload_copy_count == copies && discard_locks == locks + (level == 0) &&
            !texture.gpu_referenced);
        uint32_t offset;
        assert(!osvgpu_mip_texel_offset(&chain, level, 1, 1, &offset));
        UINT first_texel;
        memcpy(&first_texel, texture_pages + offset, sizeof(first_texel));
        assert(first_texel == 0x1400000u + (level << 12));
    }
    /* A lock that fails there has not waited either. */
    texture.gpu_referenced = TRUE;
    discard_lock_result = E_FAIL;
    update(handle, target, 1, &small, texels, 8 * 4, 0);
    assert(device->last_error == E_FAIL && resource11_errors == 1 && texture.gpu_referenced);
    discard_lock_result = S_OK;
    resource11_errors = 0;
    device->adapter->adapter_info.features3 = saved_features3;

    /* A tiled RGBA8 array: the level packet names the D3D subresource, not just
     * the mip, so each layer's own offset is copied into (card #367). */
    struct osvgpu_mip_layout array;
    UINT array_bytes;
    assert(!osvgpu_color_array_layout_make(OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM,
        64, 32, 2, 3, &array, &array_bytes) && array_bytes <= sizeof(texture_pages));
    texture.desc = (osvgpu_umd_resource_desc){
        .magic = OSVGPU_UMD_RESOURCE_MAGIC, .version = OSVGPU_UMD_RESOURCE_TILED_ARRAY_VERSION,
        .size = sizeof(texture.desc), .width = 64, .height = 32,
        .pitch = array.levels[0].row_bytes, .format = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM,
        .flags = OSVGPU_UMD_RESOURCE_TILED_MIPS | OSVGPU_UMD_RESOURCE_TILED_ARRAY |
            (2u << OSVGPU_UMD_RESOURCE_MIP_SHIFT) | (3u << OSVGPU_UMD_RESOURCE_LAYER_SHIFT),
        .allocation_bytes = array_bytes,
    };
    texture.format = DXGI_FORMAT_R8G8B8A8_UNORM;
    texture.gpu_referenced = TRUE;
    device->adapter->adapter_info.features3 |= OSVGPU_UMD_FEATURE3_COLOR_LEVEL_COPY;
    const UINT locks_before_array = discard_locks;
    upload_copy_count = 0;
    for (UINT sub = 0; sub < 6; ++sub) {
        upload_fill(texels, 8, 8, 0x1500000u + (sub << 12));
        update(handle, target, sub, &small, texels, 8 * 4, 0);
        assert(device->last_error == S_OK && !resource11_errors &&
            upload_copy_count == sub + 1 && discard_locks == locks_before_array &&
            upload_copies[sub].level == sub);
        upload_expect(&upload_copies[sub], 602, 1, 1, 8, 8, 0x1500000u + (sub << 12));
        discard_gpu_run(discard_submitted);
    }
    assert(!osvgpu_upload_eligible(device, &texture, 6, 1, 1, 8, 8, &named_level));
    assert(!osvgpu_upload_eligible(device, &texture, 1, 1, 1, 64, 32, &named_level));
    device->adapter->adapter_info.features3 &= ~OSVGPU_UMD_FEATURE3_COLOR_LEVEL_COPY;
    assert(!osvgpu_upload_eligible(device, &texture, 0, 1, 1, 8, 8, &named_level));
    device->adapter->adapter_info.features3 |= OSVGPU_UMD_FEATURE3_COLOR_LEVEL_COPY;
    /* One mip still needs the level packet to reach any layer after the first. */
    assert(!osvgpu_color_array_layout_make(OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM,
        64, 32, 1, 2, &array, &array_bytes) && array_bytes <= sizeof(texture_pages));
    texture.desc.flags = OSVGPU_UMD_RESOURCE_TILED_MIPS | OSVGPU_UMD_RESOURCE_TILED_ARRAY |
        (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT) | (2u << OSVGPU_UMD_RESOURCE_LAYER_SHIFT);
    texture.desc.allocation_bytes = array_bytes;
    upload_fill(texels, 8, 8, 0x156000u);
    update(handle, target, 1, &small, texels, 8 * 4, 0);
    assert(device->last_error == S_OK && !resource11_errors && upload_copy_count == 7 &&
        discard_locks == locks_before_array && upload_copies[6].level == 1);
    upload_expect(&upload_copies[6], 602, 1, 1, 8, 8, 0x156000u);
    discard_gpu_run(discard_submitted);
    device->adapter->adapter_info.features3 = saved_features3;

    /* Without the linear-copy feature R8 keeps its old lock path: locked while
     * the GPU may still use it, and no longer (card #300). */
    device->adapter->adapter_info.features3 &= ~OSVGPU_UMD_FEATURE3_LINEAR_COLOR_COPY;
    discard_gpu_run(discard_submitted);
    texture.desc = (osvgpu_umd_resource_desc){
        .magic = OSVGPU_UMD_RESOURCE_MAGIC, .version = OSVGPU_UMD_RESOURCE_VERSION,
        .size = sizeof(texture.desc), .width = 640, .height = 320, .pitch = 640,
        .format = DXGI_FORMAT_R8_UNORM, .allocation_bytes = 640 * 320,
    };
    texture.format = DXGI_FORMAT_R8_UNORM;
    static BYTE narrow[8 * 8];
    const D3D10_DDI_BOX elsewhere = {20, 30, 0, 28, 38, 1};
#define NARROW_UPDATE(box, value, locked)                                            \
    do {                                                                             \
        const UINT copies = upload_copy_count, locks = discard_locks;                \
        memset(narrow, (value), sizeof(narrow));                                     \
        update(handle, target, 0, &(box), narrow, 8, 0);                             \
        assert(device->last_error == S_OK && !resource11_errors &&                   \
            upload_copy_count == copies && discard_locks == locks + (locked) &&      \
            !texture.gpu_referenced);                                                \
        assert(texture_pages[(box).top * 640 + (box).left] == (value) &&             \
            texture_pages[((box).bottom - 1) * 640 + (box).right - 1] == (value));   \
    } while (0)
    texture.gpu_referenced = TRUE;
    NARROW_UPDATE(small, 0x11, 1);
    NARROW_UPDATE(elsewhere, 0x22, 0);
    NARROW_UPDATE(small, 0x33, 0);
    /* The GPU is given it again, as by a draw: the next update waits again. */
    assert(osvgpu_make_resource_resident(&texture) == S_OK && texture.gpu_referenced);
    NARROW_UPDATE(small, 0x44, 1);
    /* A lock that fails has not waited: the texture stays the GPU's. */
    texture.gpu_referenced = TRUE;
    discard_lock_result = E_FAIL;
    update(handle, target, 0, &small, narrow, 8, 0);
    assert(device->last_error == E_FAIL && resource11_errors == 1 && texture.gpu_referenced);
    discard_lock_result = S_OK;
    resource11_errors = 0;
    /* What can be reached from outside the device, and the switch that turns
     * direct access off, keep the lock every time. */
    for (UINT kept = 0; kept < 2; ++kept) {
        texture.misc_flags = kept ? 0 : D3D10_DDI_RESOURCE_MISC_SHARED;
        device->direct_upload = !kept;
        texture.gpu_referenced = TRUE;
        NARROW_UPDATE(small, 0x55, 1);
        NARROW_UPDATE(elsewhere, 0x66, 1);
    }
    texture.misc_flags = 0;
    device->direct_upload = TRUE;
#undef NARROW_UPDATE

    /* CPU copies from and into the texture ask the same question as an update
     * (card #334), here with a staging texture on the other side, which the GPU
     * never had. Where the GPU has been given the texture, one of its texels is
     * written by the stand-in GPU, and only once it is waited for: a copy that
     * took no lock would read the old byte, or lose its own to the GPU's. */
    static BYTE cpu_texels[640 * 320];
    /* It has the mock's last slot, so a copy that locked it would be counted. */
    const D3DKMT_HANDLE cpu_allocation = 699 + DISCARD_BACKINGS - 1;
    assert(!discard_slot(cpu_allocation)->live);
    *discard_slot(cpu_allocation) = (struct discard_backing){
        .memory = cpu_texels, .live = TRUE};
    osvgpu_umd_resource cpu_texture = {
        .magic = OSVGPU_UMD_RESOURCE_HANDLE_MAGIC, .device = device, .allocated = TRUE,
        .allocation = cpu_allocation, .usage = D3D10_DDI_USAGE_STAGING,
        .format = DXGI_FORMAT_R8_UNORM, .pixels = cpu_texels, .desc = texture.desc,
    };
    const D3D10DDI_HRESOURCE cpu_side = {&cpu_texture};
    discard_copy_locks = TRUE;
    const UINT copies_before = upload_copy_count;
#define AT(n) ((n) * 640u + (n))
#define GPU_WRITES(n, byte)                                                          \
    do {                                                                             \
        /* As a draw or a clear does before the GPU may write it. */                 \
        assert(osvgpu_make_resource_resident(&texture) == S_OK);                     \
        discard_gpu_write.at = texture_pages + AT(n);                                \
        discard_gpu_write.value = (byte);                                            \
        discard_gpu_write.sequence = ++discard_submitted;                            \
    } while (0)
#define CPU_COPY(to, from, locked)                                                   \
    do {                                                                             \
        const UINT locks = discard_locks;                                            \
        copy_region(handle, (to), 0, 0, 0, 0, (from), 0, NULL);                      \
        assert(device->last_error == S_OK && !resource11_errors &&                   \
            upload_copy_count == copies_before && discard_locks == locks + (locked)); \
    } while (0)
    /* Out of a texture the GPU has: a lock, every time, as the copy's own lock
     * leaves the texture marked. */
    GPU_WRITES(100, 0x77);
    memset(cpu_texels, 0, sizeof(cpu_texels));
    CPU_COPY(cpu_side, target, 1);
    assert(cpu_texels[AT(100)] == 0x77 && texture.gpu_referenced);
    CPU_COPY(cpu_side, target, 1);
    /* The GPU writes it, an update locks (and so waits), and the copy out then
     * takes no lock: it has the GPU's byte and the update's. */
    GPU_WRITES(101, 0x78);
    memset(narrow, 0x11, sizeof(narrow));
    const UINT locks_before_update = discard_locks;
    update(handle, target, 0, &small, narrow, 8, 0);
    assert(device->last_error == S_OK && discard_locks == locks_before_update + 1 &&
        !texture.gpu_referenced);
    memset(cpu_texels, 0, sizeof(cpu_texels));
    CPU_COPY(cpu_side, target, 0);
    assert(cpu_texels[AT(101)] == 0x78 && cpu_texels[AT(100)] == 0x77 &&
        cpu_texels[AT(1)] == 0x11);
    /* Into it, still the CPU's: no lock, through the driver's pointer. */
    memset(cpu_texels, 0x3c, sizeof(cpu_texels));
    CPU_COPY(target, cpu_side, 0);
    assert(texture_pages[0] == 0x3c && texture_pages[AT(101)] == 0x3c &&
        texture_pages[640 * 320 - 1] == 0x3c && !texture.gpu_referenced);
    /* Given to the GPU again, both ways lock. The copy in comes after the GPU's
     * write, which a later wait must not bring back over it. */
    GPU_WRITES(102, 0x79);
    CPU_COPY(cpu_side, target, 1);
    assert(cpu_texels[AT(102)] == 0x79);
    GPU_WRITES(103, 0x7a);
    memset(cpu_texels, 0x4d, sizeof(cpu_texels));
    CPU_COPY(target, cpu_side, 1);
    discard_gpu_run(discard_submitted);
    assert(texture_pages[AT(103)] == 0x4d);
    /* A shared texture keeps the lock even with nothing given to the GPU. */
    texture.gpu_referenced = FALSE;
    texture.misc_flags = D3D10_DDI_RESOURCE_MISC_SHARED;
    CPU_COPY(cpu_side, target, 1);
    CPU_COPY(target, cpu_side, 1);
    texture.misc_flags = 0;
#undef CPU_COPY
#undef GPU_WRITES
#undef AT
    discard_copy_locks = FALSE;
    discard_slot(cpu_allocation)->live = FALSE;

    /* With two pitch-linear surfaces the same R8 texture uses a one-byte Y8
     * ring. The source rows have four guard bytes, which must not be copied. */
    device->adapter->adapter_info.features3 |= OSVGPU_UMD_FEATURE3_LINEAR_COLOR_COPY |
        OSVGPU_UMD_FEATURE3_A8_COLOR_COPY;
    texture.gpu_referenced = TRUE;
    BOOL byte_chain;
    assert(osvgpu_upload_eligible(device, &texture, 0, 1, 1, 8, 8, &byte_chain) &&
        !byte_chain);
    assert(!osvgpu_upload_eligible(device, &texture, 1, 1, 1, 8, 8, &byte_chain));
    texture.linear_mip_count = 1;
    assert(!osvgpu_upload_eligible(device, &texture, 0, 1, 1, 8, 8, &byte_chain));
    texture.linear_mip_count = 0;
    texture.desc.flags = OSVGPU_UMD_RESOURCE_TILED_MIPS |
        (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    assert(!osvgpu_upload_eligible(device, &texture, 0, 1, 1, 8, 8, &byte_chain));
    texture.desc.flags = 0;
    texture.desc.format = OSVGPU_ESCAPE_FORMAT_A8_UNORM;
    assert(osvgpu_upload_eligible(device, &texture, 0, 1, 1, 8, 8, &byte_chain) &&
        !byte_chain);
    texture.desc.format = OSVGPU_ESCAPE_FORMAT_R8_UNORM;
    static BYTE byte_rows[8 * 12];
    for (UINT i = 0; i < ARRAYSIZE(byte_rows); ++i) byte_rows[i] = (BYTE)(0x80u + i);
    texture.gpu_referenced = TRUE;
    const UINT byte_copies = upload_copy_count, byte_locks = discard_locks;
    update(handle, target, 0, &small, byte_rows, 12, 0);
    assert(device->last_error == S_OK && !resource11_errors &&
        upload_copy_count == byte_copies + 1 && discard_locks == byte_locks &&
        texture.gpu_referenced);
    const struct upload_copy *byte_copy = &upload_copies[byte_copies];
    assert(byte_copy->destination == 602 && byte_copy->source >= 700 &&
        byte_copy->packet.destination_x == 1 && byte_copy->packet.destination_y == 1 &&
        byte_copy->packet.width == 8 && byte_copy->packet.height == 8 &&
        upload_surface_format[byte_copy->source - 700] == OSVGPU_ESCAPE_FORMAT_R8_UNORM);
    const BYTE *byte_pages = discard_slot(byte_copy->source)->memory;
    for (UINT row = 0; row < 8; ++row) {
        assert(!memcmp(byte_pages + row * OSVGPU_UPLOAD_WIDTH, byte_rows + row * 12, 8));
        for (UINT guard = 8; guard < 12; ++guard)
            assert(!byte_pages[row * OSVGPU_UPLOAD_WIDTH + guard]);
    }
    discard_gpu_run(discard_submitted);
    /* Two horizontal pieces: the second starts at source byte 512, not 2048. */
    static BYTE wide_bytes[640 * 2];
    for (UINT i = 0; i < ARRAYSIZE(wide_bytes); ++i) wide_bytes[i] = (BYTE)(i * 13u + 7u);
    const D3D10_DDI_BOX wide = {0, 0, 0, 640, 2, 1};
    update(handle, target, 0, &wide, wide_bytes, 640, 0);
    assert(device->last_error == S_OK && !resource11_errors &&
        upload_copy_count == byte_copies + 3 && discard_locks == byte_locks);
    for (UINT piece = 0; piece < 2; ++piece) {
        const UINT left = piece * OSVGPU_UPLOAD_WIDTH;
        const UINT width = 640 - left < OSVGPU_UPLOAD_WIDTH ?
            640 - left : OSVGPU_UPLOAD_WIDTH;
        const struct upload_copy *part = &upload_copies[byte_copies + 1 + piece];
        assert(part->destination == 602 && part->source >= 700 &&
            part->packet.destination_x == left && !part->packet.destination_y &&
            part->packet.width == width && part->packet.height == 2);
        const BYTE *pages = discard_slot(part->source)->memory;
        for (UINT row = 0; row < 2; ++row) {
            assert(!memcmp(pages + row * OSVGPU_UPLOAD_WIDTH,
                wide_bytes + row * 640 + left, width));
            if (width < OSVGPU_UPLOAD_WIDTH) assert(!pages[row * OSVGPU_UPLOAD_WIDTH + width]);
        }
    }
    discard_gpu_run(discard_submitted);
    /* A8 uses the same raw-byte ring, with its own format tag and the same
     * guarded source pitch. A tiled A8 destination keeps the lock path. */
    texture.desc.format = OSVGPU_ESCAPE_FORMAT_A8_UNORM;
    texture.format = DXGI_FORMAT_A8_UNORM;
    texture.desc.flags = OSVGPU_UMD_RESOURCE_TILED_MIPS |
        (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    assert(!osvgpu_upload_eligible(device, &texture, 0, 1, 1, 8, 8, &byte_chain));
    texture.desc.flags = 0;
    texture.gpu_referenced = TRUE;
    for (UINT i = 0; i < ARRAYSIZE(byte_rows); ++i) byte_rows[i] = (BYTE)(0x40u + i);
    const UINT a8_copies = upload_copy_count;
    update(handle, target, 0, &small, byte_rows, 12, 0);
    assert(device->last_error == S_OK && !resource11_errors &&
        upload_copy_count == a8_copies + 1 && discard_locks == byte_locks &&
        texture.gpu_referenced);
    const struct upload_copy *a8_copy = &upload_copies[a8_copies];
    assert(a8_copy->destination == 602 && a8_copy->source >= 700 &&
        a8_copy->packet.width == 8 && a8_copy->packet.height == 8 &&
        upload_surface_format[a8_copy->source - 700] == OSVGPU_ESCAPE_FORMAT_A8_UNORM);
    const BYTE *a8_pages = discard_slot(a8_copy->source)->memory;
    for (UINT row = 0; row < 8; ++row) {
        assert(!memcmp(a8_pages + row * OSVGPU_UPLOAD_WIDTH, byte_rows + row * 12, 8));
        for (UINT guard = 8; guard < 12; ++guard)
            assert(!a8_pages[row * OSVGPU_UPLOAD_WIDTH + guard]);
    }
    discard_gpu_run(discard_submitted);
    /* Alternate both formats through more than one whole ring. Every wrapped
     * slot has the new copy's allocation format and source bytes. */
    const UINT wrap_locks = discard_locks, wrap_allocs = discard_internal_allocs;
    upload_copy_count = 0;
    for (UINT i = 0; i < OSVGPU_UPLOAD_SLOTS + 2; ++i) {
        const UINT format = (i & 1u) ? OSVGPU_ESCAPE_FORMAT_A8_UNORM :
            OSVGPU_ESCAPE_FORMAT_R8_UNORM;
        texture.desc.format = format;
        texture.format = format == OSVGPU_ESCAPE_FORMAT_A8_UNORM ?
            DXGI_FORMAT_A8_UNORM : DXGI_FORMAT_R8_UNORM;
        texture.gpu_referenced = TRUE;
        for (UINT j = 0; j < ARRAYSIZE(byte_rows); ++j)
            byte_rows[j] = (BYTE)(0x60u + i * 17u + j);
        update(handle, target, 0, &small, byte_rows, 12, 0);
        assert(device->last_error == S_OK && !resource11_errors &&
            upload_copy_count == i + 1 && discard_locks == wrap_locks &&
            upload_surface_format[upload_copies[i].source - 700] == format);
        const BYTE *pages = discard_slot(upload_copies[i].source)->memory;
        for (UINT row = 0; row < 8; ++row)
            assert(!memcmp(pages + row * OSVGPU_UPLOAD_WIDTH, byte_rows + row * 12, 8));
        discard_gpu_run(discard_submitted);
    }
    assert(discard_internal_allocs >= wrap_allocs + 4);
    /* An old KMD has LINEAR_COLOR_COPY but not A8_COLOR_COPY. A8 takes the
     * lock, while R8 still uses the existing linear-copy route. */
    device->adapter->adapter_info.features3 &= ~OSVGPU_UMD_FEATURE3_A8_COLOR_COPY;
    texture.desc.format = OSVGPU_ESCAPE_FORMAT_A8_UNORM;
    texture.format = DXGI_FORMAT_A8_UNORM;
    texture.gpu_referenced = TRUE;
    const UINT old_copies = upload_copy_count, old_locks = discard_locks;
    update(handle, target, 0, &small, byte_rows, 12, 0);
    assert(device->last_error == S_OK && !resource11_errors &&
        upload_copy_count == old_copies && discard_locks == old_locks + 1 &&
        !texture.gpu_referenced && texture_pages[641] == byte_rows[0] &&
        texture_pages[8 * 640 + 8] == byte_rows[7 * 12 + 7]);
    texture.desc.format = OSVGPU_ESCAPE_FORMAT_R8_UNORM;
    texture.format = DXGI_FORMAT_R8_UNORM;
    texture.gpu_referenced = TRUE;
    update(handle, target, 0, &small, byte_rows, 12, 0);
    assert(device->last_error == S_OK && !resource11_errors &&
        upload_copy_count == old_copies + 1 && discard_locks == old_locks + 1 &&
        upload_surface_format[upload_copies[old_copies].source - 700] ==
            OSVGPU_ESCAPE_FORMAT_R8_UNORM);
    discard_gpu_run(discard_submitted);
    device->adapter->adapter_info.features3 = saved_features3;

    /* The upload ring's own branch of a copy asks it too (card #352): a copy
     * between four-byte textures is queued from the source's pages, without a
     * lock, only while the source is the CPU's. Both are pitch-linear here, so
     * the copy cannot go to the GPU's tiled/linear copy, and the GPU has the
     * destination. */
    static UINT linear_texels[64 * 16];
    const UINT features3_before_ring_copy = device->adapter->adapter_info.features3;
    device->adapter->adapter_info.features3 |= OSVGPU_UMD_FEATURE3_LINEAR_COLOR_COPY;
    texture.desc = (osvgpu_umd_resource_desc){
        .width = 640, .height = 320, .pitch = 640 * 4,
        .format = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM, .allocation_bytes = 640 * 4 * 320,
    };
    texture.format = DXGI_FORMAT_R8G8B8A8_UNORM;
    assert(!discard_slot(cpu_allocation)->live);
    *discard_slot(cpu_allocation) = (struct discard_backing){
        .memory = (BYTE *)linear_texels, .live = TRUE};
    osvgpu_umd_resource linear_source = {
        .magic = OSVGPU_UMD_RESOURCE_HANDLE_MAGIC, .device = device, .allocated = TRUE,
        .resident = TRUE, .allocation = cpu_allocation, .usage = D3D10_DDI_USAGE_DEFAULT,
        .bind_flags = D3D10_DDI_BIND_SHADER_RESOURCE, .format = DXGI_FORMAT_R8G8B8A8_UNORM,
        .pixels = linear_texels,
        .desc = {.width = 64, .height = 16, .pitch = 256,
                 .format = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM, .allocation_bytes = 4096},
    };
    const D3D10DDI_HRESOURCE linear_side = {&linear_source};
    upload_fill(linear_texels, 64, 16, 0x2100000u);
    discard_copy_locks = TRUE;
    /* The GPU has the source and has still to write one byte of texel (20, 12). */
    assert(osvgpu_make_resource_resident(&linear_source) == S_OK &&
        osvgpu_make_resource_resident(&texture) == S_OK &&
        linear_source.gpu_referenced && texture.gpu_referenced);
    discard_gpu_write.at = (BYTE *)&linear_texels[12 * 64 + 20];
    discard_gpu_write.value = 0xee;
    discard_gpu_write.sequence = ++discard_submitted;
    const UINT written_texel = ((0x2100000u + 12u * 1000u + 20u) & ~0xffu) | 0xeeu;
    {
        const UINT copies = upload_copy_count, locks = discard_locks;
        copy_region(handle, target, 0, 100, 40, 0, linear_side, 0, NULL);
        /* Both are locked, nothing is queued, and the GPU's byte arrives. The
         * copy's own lock leaves the source marked. */
        assert(device->last_error == S_OK && !resource11_errors &&
            upload_copy_count == copies && discard_locks == locks + 2 &&
            linear_source.gpu_referenced);
        UINT arrived;
        memcpy(&arrived, texture_pages + 52 * 640 * 4 + 120 * 4, sizeof(arrived));
        assert(arrived == written_texel);
    }
    /* An update of the source under its lock (without the linear copy the ring
     * does not take it) makes it the CPU's again. */
    device->adapter->adapter_info.features3 &= ~OSVGPU_UMD_FEATURE3_LINEAR_COLOR_COPY;
    upload_fill(texels, 8, 8, 0x2200000u);
    {
        const UINT copies = upload_copy_count, locks = discard_locks;
        update(handle, linear_side, 0, &small, texels, 8 * 4, 0);
        assert(device->last_error == S_OK && !resource11_errors &&
            upload_copy_count == copies && discard_locks == locks + 1 &&
            !linear_source.gpu_referenced);
    }
    device->adapter->adapter_info.features3 |= OSVGPU_UMD_FEATURE3_LINEAR_COLOR_COPY;
    /* The same copy is now queued from the source's pages, without a lock, and
     * carries both writes. */
    assert(osvgpu_make_resource_resident(&texture) == S_OK && texture.gpu_referenced);
    {
        const UINT copies = upload_copy_count, locks = discard_locks;
        copy_region(handle, target, 0, 100, 40, 0, linear_side, 0, NULL);
        assert(device->last_error == S_OK && !resource11_errors &&
            upload_copy_count == copies + 1 && discard_locks == locks &&
            !linear_source.gpu_referenced);
        assert(linear_texels[12 * 64 + 20] == written_texel && linear_texels[64 + 1] == 0x2200000u);
        const struct upload_copy *queued = &upload_copies[copies];
        assert(queued->destination == 602 && queued->source >= 700 &&
            queued->packet.destination_x == 100 && queued->packet.destination_y == 40 &&
            queued->packet.width == 64 && queued->packet.height == 16);
        const BYTE *pages = discard_slot(queued->source)->memory;
        for (UINT row = 0; row < 16; ++row)
            assert(!memcmp(pages + row * OSVGPU_UPLOAD_WIDTH * 4u, linear_texels + row * 64, 256));
    }
    discard_gpu_run(discard_submitted);
    device->adapter->adapter_info.features3 = features3_before_ring_copy;
    discard_copy_locks = FALSE;
    discard_slot(cpu_allocation)->live = FALSE;

    /* Teardown frees every surface. */
    discard_gpu_run(discard_submitted);
    (use_10_1 ? create.p10_1DeviceFuncs->pfnDestroyDevice :
                create.pDeviceFuncs->pfnDestroyDevice)(handle);
    assert(discard_internal_frees == discard_internal_allocs);
    puts("Upload ring: copies without a lock, waits only for its oldest copy, "
         "falls back as before PASS");
}
