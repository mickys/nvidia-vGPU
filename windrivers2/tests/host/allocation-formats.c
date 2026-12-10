/* SPDX-License-Identifier: MIT */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "allocation-miniport.inc"
#pragma GCC diagnostic pop

#include "fakewdk.h"
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "ctest.h"
#pragma GCC diagnostic pop
#include "osvgpu/shader.h"
#include "allocation-upload.inc"

static int creating_resource = 1;

static enum backing classify(void *data, size_t bytes)
{
    static osvgpu_wddm_adapter adapter;
    DXGK_ALLOCATIONINFO info = {.pPrivateDriverData = data, .PrivateDriverDataSize = bytes};
    DXGKARG_CREATEALLOCATION args = {.NumAllocations = 1, .pAllocationInfo = &info};
    args.Flags.Resource = creating_resource;
    checking_admission = TRUE;
    const NTSTATUS status = osvgpu_wddm_create_allocation_impl(&adapter, &args);
    checking_admission = FALSE;
    CHECK(status == rejected || status == user_pages || status == driver_pages);
    return status;
}

NTSTATUS classify_program(void *data, size_t bytes)
{
    return classify(data, bytes);
}

struct backing_test_allocation {
    osvgpu_umd_resource_desc desc;
};

static fake_rm_device device;

static fake_rm_action host_rpc(void *context, const fake_rm_request *request, ULONG *result)
{
    (void)context;
    *result = 0;
    CHECK(request->function == 4 || request->function == 10 ||
          request->function == 14 || request->function == 52);
    if (request->function == 52) {
        const ULONGLONG address = UINT64_C(0x100000000);
        /* Function 52 returns its reserved base at payload offset 0x40. */
        memcpy(request->message + OSVGPU_RPC_HEADER_BYTES + 0x40, &address, sizeof(address));
    }
    return FAKE_RM_REPLY;
}

static void init_adapter(osvgpu_wddm_adapter *adapter)
{
    fake_reset();
    fake_rm_attach(&device, host_rpc, NULL);
    memset(adapter, 0, sizeof(*adapter));
    adapter->bar0 = device.bar0;
    adapter->bar0_length = device.bar0_bytes;
    adapter->send_page = device.send_page;
    adapter->recv_page = device.recv_page;
    adapter->message_page = device.message_page;
    ExInitializeFastMutex(&adapter->rpc_mutex);
    ExInitializeFastMutex(&adapter->escape_mutex);
    KeInitializeSpinLock(&adapter->graphics_submit_lock);
    InitializeListHead(&adapter->allocations);
}

static void release_backing(osvgpu_wddm_adapter *adapter, osvgpu_wddm_allocation *allocation)
{
    CHECK(NT_SUCCESS(osvgpu_wddm_free_gpu_backing(adapter, allocation)));
    osvgpu_wddm_release_allocation_backing(allocation);
}

static int backing_kind(const struct backing_test_allocation *input, ULONG *kind,
                        ULONG *alignment)
{
    static osvgpu_wddm_adapter adapter;
    init_adapter(&adapter);
    PHYSICAL_ADDRESS zero = {0}, high = {.QuadPart = MAXLONGLONG};
    osvgpu_wddm_allocation allocation = {
        .desc = input->desc, .page_count = input->desc.allocation_bytes / PAGE_SIZE,
        .owns_backing_pages = TRUE,
        .backing_mdl = MmAllocatePagesForMdl(zero, high, zero, input->desc.allocation_bytes)
    };
    CHECK(allocation.backing_mdl);
    allocation.backing_system_address = MmGetSystemAddressForMdlSafe(
        allocation.backing_mdl, NormalPagePriority);
    CHECK(allocation.backing_system_address);
    observed_kind = observed_alignment = 0;
    const NTSTATUS status = osvgpu_wddm_allocate_gpu_backing(&adapter, &allocation);
    *kind = observed_kind;
    *alignment = observed_alignment;
    release_backing(&adapter, &allocation);
    fake_rm_detach(&device);
    CHECK(!fake_mdl_live() && !fake_pool_live() && !fake_contiguous_live());
    fake_reset();
    return status;
}

void allocation_backing_case(void)
{
    static osvgpu_wddm_adapter adapter;
    static _Alignas(PAGE_SIZE) unsigned char caller[PAGE_SIZE];
    memset(caller, 0x5a, sizeof(caller));
    for (unsigned section = 0; section <= 1; ++section) {
        init_adapter(&adapter);
        osvgpu_umd_resource_desc desc = {
            .magic = OSVGPU_UMD_RESOURCE_MAGIC, .version = OSVGPU_UMD_RESOURCE_VERSION,
            .size = sizeof(desc), .width = 8, .height = 8, .pitch = 32,
            .format = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM, .allocation_bytes = PAGE_SIZE,
            .user_address = section ? 0 : (uintptr_t)caller
        };
        DXGK_ALLOCATIONINFO info = {
            .pPrivateDriverData = &desc, .PrivateDriverDataSize = sizeof(desc)
        };
        info.FlagsWddm2.Value = UINT32_MAX;
        DXGKARG_CREATEALLOCATION args = {.NumAllocations = 1, .pAllocationInfo = &info};
        args.Flags.Resource = 1;
        observed_user_probes = 0;
        CHECK(NT_SUCCESS(osvgpu_wddm_create_allocation_impl(&adapter, &args)));
        CHECK(observed_user_probes == !section);
        osvgpu_wddm_allocation *allocation = info.hAllocation;
        CHECK(allocation && args.hResource);
        CHECK(allocation->section_backed == section && allocation->owns_backing_pages == section);
        CHECK(fake_calls(FAKE_FAULT_MDL_PAGES) == section && fake_mdl_live() == section);
        CHECK(info.FlagsWddm2.CpuVisible);
        CHECK(info.FlagsWddm2.ExistingSysMem == !section && info.FlagsWddm2.Cached == !section);
        CHECK(info.FlagsWddm2.AccessedPhysically == OSVGPU_INTERNAL_GPUMMU);
        const unsigned char *backing = allocation->backing_system_address;
        CHECK((backing == caller) == !section);
        for (size_t i = 0; i < PAGE_SIZE; ++i)
            CHECK(backing[i] == (section ? 0 : 0x5a) && caller[i] == 0x5a);
        RemoveEntryList(&allocation->adapter_link);
        release_backing(&adapter, allocation);
        ExFreePoolWithTag(allocation, OSVGPU_WDDM_ALLOCATION_TAG);
        ExFreePoolWithTag(args.hResource, OSVGPU_WDDM_RESOURCE_TAG);
        fake_rm_detach(&device);
        CHECK(!fake_mdl_live() && !fake_pool_live() && !fake_contiguous_live() && !fake_locks_held());
        fake_reset();
    }
}

void allocation_formats_case(void)
{
    const UINT rgba = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM;
    osvgpu_wddm_primary_desc surface = {
        .magic = OSVGPU_WDDM_PRIMARY_MAGIC, .version = OSVGPU_WDDM_PRIMARY_VERSION,
        .size = sizeof(surface), .width = 8, .height = 8, .pitch = 32, .format = rgba
    };
    CHECK(classify(&surface, sizeof(surface)) == driver_pages);
    surface.magic = OSVGPU_WDDM_STANDARD_MAGIC;
    CHECK(classify(&surface, sizeof(surface)) == driver_pages);
    CHECK(classify(&surface, sizeof(surface) - 1) == rejected);
    surface.format = 0;
    CHECK(classify(&surface, sizeof(surface)) == rejected);

    osvgpu_umd_resource_desc resource = {
        .magic = OSVGPU_UMD_RESOURCE_MAGIC, .version = OSVGPU_UMD_RESOURCE_VERSION,
        .size = sizeof(resource), .width = 8, .height = 8, .pitch = 32,
        .format = rgba, .allocation_bytes = PAGE_SIZE, .user_address = PAGE_SIZE
    };
    CHECK(classify(&resource, sizeof(resource)) == user_pages);
    /* A shared surface names no creator page, so that other processes can open
     * it: the miniport supplies the backing. Only linear RGBA8 qualifies. */
    {
        osvgpu_umd_resource_desc section = resource;
        section.user_address = 0;
        CHECK(classify(&section, sizeof(section)) == driver_pages);
        /* Every shared surface is a resource. Outside one, the same
         * description is an ordinary allocation without an address: refused. */
        creating_resource = 0;
        CHECK(classify(&section, sizeof(section)) == rejected);
        CHECK(classify(&resource, sizeof(resource)) == user_pages);
        creating_resource = 1;
        section.format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM;
        CHECK(classify(&section, sizeof(section)) == driver_pages);
        section.gpu_virtual_address = PAGE_SIZE;
        CHECK(classify(&section, sizeof(section)) == rejected);
        section.gpu_virtual_address = 0;
        section.flags = OSVGPU_UMD_RESOURCE_RGBA8_4X;
        CHECK(classify(&section, sizeof(section)) == rejected);
        section.flags = 0;
        section.format = OSVGPU_DXGI_FORMAT_RGBA32_FLOAT;
        section.pitch = 128;
        CHECK(classify(&section, sizeof(section)) == rejected);
    }
    resource.shared_format = OSVGPU_DXGI_FORMAT_RGBA8_SRGB;
    CHECK(classify(&resource, sizeof(resource)) == rejected);
    resource.version = OSVGPU_UMD_RESOURCE_SHARED_FORMAT_VERSION;
    CHECK(classify(&resource, sizeof(resource)) == user_pages);
    CHECK(classify(&resource, sizeof(resource) - 1) == rejected);
    CHECK(classify(&resource, sizeof(resource) + 1) == rejected);
    resource.size--;
    CHECK(classify(&resource, sizeof(resource)) == rejected);
    resource.size++;
    resource.version++;
    CHECK(classify(&resource, sizeof(resource)) == rejected);
    resource.version = OSVGPU_UMD_RESOURCE_SHARED_FORMAT_VERSION;
    resource.shared_format = OSVGPU_DXGI_FORMAT_BGRA8_SRGB;
    CHECK(classify(&resource, sizeof(resource)) == rejected);
    resource.shared_format = 0;
    CHECK(classify(&resource, sizeof(resource)) == rejected);
    resource.version = OSVGPU_UMD_RESOURCE_VERSION;
    resource.pitch = 64;
    resource.flags = OSVGPU_UMD_RESOURCE_TILED_MIPS | (2u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    CHECK(classify(&resource, sizeof(resource)) == user_pages);
    resource.flags |= 0x10000u;
    CHECK(classify(&resource, sizeof(resource)) == rejected);
    resource.flags = OSVGPU_UMD_RESOURCE_TILED_ARRAY | OSVGPU_UMD_RESOURCE_TILED_MIPS |
        (2u << OSVGPU_UMD_RESOURCE_MIP_SHIFT) | (3u << OSVGPU_UMD_RESOURCE_LAYER_SHIFT);
    CHECK(classify(&resource, sizeof(resource)) == rejected);
    resource.version = OSVGPU_UMD_RESOURCE_TILED_ARRAY_VERSION;
    CHECK(classify(&resource, sizeof(resource)) == user_pages);
    osvgpu_umd_resource_desc bgra = resource;
    bgra.format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM;
    CHECK(classify(&bgra, sizeof(bgra)) ==
        (OSVGPU_INTERNAL_BGRA_SRGB_ARRAY ? user_pages : rejected));
    bgra.pitch += 64;
    CHECK(classify(&bgra, sizeof(bgra)) == rejected);
    bgra.pitch -= 64;
    bgra.allocation_bytes += PAGE_SIZE;
    CHECK(classify(&bgra, sizeof(bgra)) == rejected);
    bgra.allocation_bytes -= PAGE_SIZE;
    bgra.shared_format = OSVGPU_DXGI_FORMAT_BGRA8_SRGB;
    CHECK(classify(&bgra, sizeof(bgra)) == rejected);
    resource.allocation_bytes = 2 * PAGE_SIZE;
    CHECK(classify(&resource, sizeof(resource)) == rejected);
    resource.allocation_bytes = PAGE_SIZE;
    resource.user_address = UINT64_MAX - PAGE_SIZE + 1;
    CHECK(classify(&resource, sizeof(resource)) == rejected);
    resource.user_address = PAGE_SIZE;
    resource.version = OSVGPU_UMD_RESOURCE_VERSION;
    resource.flags = OSVGPU_UMD_RESOURCE_RGBA8_4X;
    CHECK(classify(&resource, sizeof(resource)) == user_pages);
    /* BGRA8 4x needs the 4x qualification switch (card #140); no other
     * format has 4x colour storage. */
    resource.format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM;
    CHECK(classify(&resource, sizeof(resource)) ==
        (OSVGPU_INTERNAL_RGBA8_4X ? user_pages : rejected));
    resource.format = OSVGPU_DXGI_FORMAT_BGRX8_UNORM;
    CHECK(classify(&resource, sizeof(resource)) == rejected);
    resource.format = rgba;
    resource.flags = OSVGPU_UMD_RESOURCE_DEPTH;
    resource.format = OSVGPU_DXGI_FORMAT_D32_FLOAT;
    CHECK(classify(&resource, sizeof(resource)) == user_pages);

    struct osvgpu_mip_level depth_layout;
    CHECK(!osvgpu_d24s8_4x_layout_make(800, 600, &depth_layout));
    resource.width = 800;
    resource.height = 600;
    resource.pitch = depth_layout.row_bytes;
    resource.allocation_bytes = depth_layout.bytes;
    resource.format = OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT;
    resource.flags = OSVGPU_UMD_RESOURCE_D24S8_4X;
    CHECK(classify(&resource, sizeof(resource)) == user_pages);
    struct backing_test_allocation backing = {resource};
    uint32_t kind;
    ULONG alignment;
    CHECK(!backing_kind(&backing, &kind, &alignment));
    CHECK(kind == OSVGPU_PTE_KIND_S8Z24 && alignment == PAGE_SIZE);
    resource.flags |= OSVGPU_UMD_RESOURCE_TILED_BC1_SRGB;
    CHECK(classify(&resource, sizeof(resource)) == rejected);

    resource.format = OSVGPU_DXGI_FORMAT_BC1_UNORM_SRGB;
    resource.width = resource.height = 824;
    resource.pitch = 1792;
    resource.allocation_bytes = 372736;
    resource.flags = OSVGPU_UMD_RESOURCE_LINEAR_BC1_SRGB | (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    CHECK(classify(&resource, sizeof(resource)) == user_pages);
    resource.pitch = 3328;
    CHECK(classify(&resource, sizeof(resource)) == rejected);
    resource.pitch = 1792;
    resource.allocation_bytes -= PAGE_SIZE;
    CHECK(classify(&resource, sizeof(resource)) == rejected);
    resource.allocation_bytes += PAGE_SIZE;
    resource.flags ^= OSVGPU_UMD_RESOURCE_LINEAR_BC1_SRGB | OSVGPU_UMD_RESOURCE_LINEAR_BC3;
    CHECK(classify(&resource, sizeof(resource)) == rejected);
    resource.width = resource.height = 1024;
    resource.pitch = 2048;
    resource.allocation_bytes = 704512;
    resource.flags = OSVGPU_UMD_RESOURCE_TILED_BC1_SRGB | (11u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    CHECK(classify(&resource, sizeof(resource)) ==
        (OSVGPU_BC1_MIP_SAMPLE_BUILD ? user_pages : rejected));
    backing.desc = resource;
    if (OSVGPU_BC1_MIP_SAMPLE_BUILD) {
        CHECK(!backing_kind(&backing, &kind, &alignment));
        CHECK(kind == OSVGPU_PTE_KIND_GENERIC_MEMORY && alignment == 8192);
    } else {
        CHECK(backing_kind(&backing, &kind, &alignment) == STATUS_INVALID_PARAMETER);
    }
    resource.allocation_bytes += PAGE_SIZE;
    CHECK(classify(&resource, sizeof(resource)) == rejected);
    resource.allocation_bytes -= PAGE_SIZE;
    resource.pitch += 64;
    CHECK(classify(&resource, sizeof(resource)) == rejected);
    resource.pitch -= 64;
    resource.flags |= OSVGPU_UMD_RESOURCE_LINEAR_BC1_SRGB;
    CHECK(classify(&resource, sizeof(resource)) == rejected);
    resource.flags ^= OSVGPU_UMD_RESOURCE_LINEAR_BC1_SRGB | OSVGPU_UMD_RESOURCE_D24S8_4X;
    CHECK(classify(&resource, sizeof(resource)) == rejected);
    resource.flags = OSVGPU_UMD_RESOURCE_TILED_BC1_SRGB | (11u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    resource.format = OSVGPU_DXGI_FORMAT_BC3_UNORM;
    CHECK(classify(&resource, sizeof(resource)) == rejected);
    resource.flags = OSVGPU_UMD_RESOURCE_LINEAR_BC3 | (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    resource.format = OSVGPU_DXGI_FORMAT_BC3_UNORM_SRGB;
    resource.width = resource.height = 256;
    resource.pitch = 1024;
    resource.allocation_bytes = 65536;
    CHECK(classify(&resource, sizeof(resource)) == user_pages);
    resource.pitch = 256;
    CHECK(classify(&resource, sizeof(resource)) == rejected);
    resource.pitch = 1024;
    resource.allocation_bytes -= PAGE_SIZE;
    CHECK(classify(&resource, sizeof(resource)) == rejected);
    resource.allocation_bytes += PAGE_SIZE;
    resource.flags += 1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT;
    CHECK(classify(&resource, sizeof(resource)) == rejected);
    resource.flags = OSVGPU_UMD_RESOURCE_TILED_BC3 | (2u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    CHECK(classify(&resource, sizeof(resource)) == rejected);

    resource.version = OSVGPU_UMD_RESOURCE_TILED_ARRAY_VERSION;
    resource.format = OSVGPU_DXGI_FORMAT_RG32_FLOAT;
    resource.width = resource.height = 1024;
    resource.pitch = 8192;
    resource.allocation_bytes = OSVGPU_RG32_ARRAY_MAX_BYTES;
    resource.flags = OSVGPU_UMD_RESOURCE_TILED_ARRAY | OSVGPU_UMD_RESOURCE_TILED_MIPS |
        (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT) | (3u << OSVGPU_UMD_RESOURCE_LAYER_SHIFT);
    CHECK(classify(&resource, sizeof(resource)) ==
        (OSVGPU_INTERNAL_RG32_ARRAY_STORAGE ? user_pages : rejected));
    resource.allocation_bytes -= PAGE_SIZE;
    CHECK(classify(&resource, sizeof(resource)) == rejected);
    resource.allocation_bytes += 2 * PAGE_SIZE;
    CHECK(classify(&resource, sizeof(resource)) == rejected);
    resource.allocation_bytes = OSVGPU_RG32_ARRAY_MAX_BYTES;
    resource.pitch = 4096;
    CHECK(classify(&resource, sizeof(resource)) == rejected);
    resource.pitch = 8192;
    resource.user_address = 0;
    CHECK(classify(&resource, sizeof(resource)) == rejected);
    resource.user_address = PAGE_SIZE;
    resource.version = OSVGPU_UMD_RESOURCE_VERSION;
    CHECK(classify(&resource, sizeof(resource)) == rejected);
    resource.allocation_bytes = PAGE_SIZE;

    resource.flags = OSVGPU_UMD_RESOURCE_BUFFER;
    resource.format = 0;
    resource.height = 1;
    resource.width = resource.pitch = 144;
    CHECK(classify(&resource, sizeof(resource)) == user_pages);
    resource.user_address = 0;
    CHECK(classify(&resource, sizeof(resource)) == rejected);
    resource.user_address = PAGE_SIZE + 1;
    CHECK(classify(&resource, sizeof(resource)) == rejected);
    CHECK(classify(NULL, sizeof(resource)) == rejected);

    const UINT stages[] = {OSVGPU_SHADER_VERTEX, OSVGPU_SHADER_GEOMETRY, OSVGPU_SHADER_PIXEL};
    struct osvgpu_qualify_program_upload program = {
        .magic = OSVGPU_QUALIFY_PROGRAM_MAGIC, .gprs = 16
    };
    uint32_t sph[32] = {0}, code[4] = {0};
    size_t used;
    CHECK(osvgpu_shader_image_pack(sph, code, sizeof(code),
        program.image, sizeof(program.image), &used) == 0);
    program.image_bytes = (UINT)used;
    for (size_t i = 0; i < sizeof(stages) / sizeof(stages[0]); ++i) {
        program.stage = stages[i];
        CHECK(classify(&program, offsetof(struct osvgpu_qualify_program_upload, image) +
                                  program.image_bytes) == rejected);
        /* The current tag overlaps PRIMARY. At that exact length the
         * program stage and GPR count occupy the version and size fields. */
        osvgpu_wddm_primary_desc truncated;
        memcpy(&truncated, &program, sizeof(truncated));
        CHECK(classify(&truncated, sizeof(truncated)) == rejected);
    }
}

void render_target_case(void)
{
    const int large_buffer = OSVGPU_INTERNAL_LARGE_IMAGE_BACKING;
    const int large_render = OSVGPU_LARGE_RENDER_TARGET_ENABLED;
#ifdef OSVGPU_SURFACE_MAX_BYTES
    const int chunked = OSVGPU_INTERNAL_BIG_SURFACE;
    const UINT chunked_limit = OSVGPU_SURFACE_MAX_BYTES;
#else
    const int chunked = 0;
    const UINT chunked_limit = 64u * 1024u * 1024u;
#endif
    const enum backing chunked_target = chunked ? user_pages : rejected;
    const enum backing large_target = large_render ? user_pages : chunked_target;
    const UINT MiB = 1024u * 1024u;
    osvgpu_umd_resource_desc target = {
        .magic = OSVGPU_UMD_RESOURCE_MAGIC, .version = OSVGPU_UMD_RESOURCE_VERSION,
        .size = sizeof(target), .width = 4096, .height = 1024, .pitch = 16384,
        .format = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM,
        .allocation_bytes = 16 * MiB, .user_address = PAGE_SIZE
    };
    CHECK(OSVGPU_RESOURCE_MAX_BYTES == 16 * MiB);
    CHECK(classify(&target, sizeof(target)) == user_pages);
    /* One row past the ordinary limit. */
    target.height = 1025;
    target.allocation_bytes = 16 * MiB + 4 * PAGE_SIZE;
    CHECK(classify(&target, sizeof(target)) == large_target);
    /* The whole 4096x4096 target. */
    target.height = 4096;
    target.allocation_bytes = 64 * MiB;
    CHECK(classify(&target, sizeof(target)) == large_target);
    target.allocation_bytes = (chunked ? chunked_limit : 64 * MiB) + PAGE_SIZE;
    CHECK(classify(&target, sizeof(target)) == rejected);
    /* Only the chunked path accepts these shapes beyond the legacy axis limit. */
    target.width = 4097;
    target.height = 1025;
    target.pitch = 16448;
    target.allocation_bytes = 4117 * PAGE_SIZE;
    CHECK(classify(&target, sizeof(target)) == chunked_target);
    target.width = 1025;
    target.height = 4097;
    target.pitch = 4160;
    target.allocation_bytes = 4162 * PAGE_SIZE;
    CHECK(classify(&target, sizeof(target)) == chunked_target);
    /* BGRA uses the chunked path for this size. */
    target.width = 4096;
    target.height = 1024;
    target.pitch = 16384;
    target.allocation_bytes = 16 * MiB;
    target.format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM;
    CHECK(classify(&target, sizeof(target)) == user_pages);
    target.height = 4096;
    target.allocation_bytes = 64 * MiB;
    CHECK(classify(&target, sizeof(target)) == chunked_target);
    /* Chunked primaries use driver-owned pages. */
    osvgpu_wddm_primary_desc surface = {
        .magic = OSVGPU_WDDM_STANDARD_MAGIC, .version = OSVGPU_WDDM_PRIMARY_VERSION,
        .size = sizeof(surface), .width = 4096, .height = 4096, .pitch = 16384,
        .format = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM
    };
    CHECK(classify(&surface, sizeof(surface)) == (chunked ? driver_pages : rejected));
    /* D3D12 texture heaps are represented as flat buffers. */
    osvgpu_umd_resource_desc buffer = {
        .magic = OSVGPU_UMD_RESOURCE_MAGIC, .version = OSVGPU_UMD_RESOURCE_VERSION,
        .size = sizeof(buffer), .width = 64 * MiB, .height = 1, .pitch = 64 * MiB,
        .flags = OSVGPU_UMD_RESOURCE_BUFFER, .allocation_bytes = 64 * MiB,
        .user_address = PAGE_SIZE
    };
    CHECK(classify(&buffer, sizeof(buffer)) == ((large_buffer || (chunked && OSVGPU_INTERNAL_D3D12)) ? user_pages : rejected));
    /* What the memory registration step after admission can carry. */
    CHECK(!large_render || (OSVGPU_TRANSPORT_MAX_BYTES >= 64 * MiB &&
        OSVGPU_RESOURCE_PFN_TABLES * OSVGPU_PFN_TABLE_ENTRIES >= 64 * MiB / PAGE_SIZE));
}
