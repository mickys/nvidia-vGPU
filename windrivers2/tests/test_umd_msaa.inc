#define COBJMACROS
#include <d3dcompiler.h>
#include "../src/um/osvgpu_rgba8_4x_shader.h"

static BOOL msaa_compiled, msaa_release, array_sampling;
/* The colour format of the fixture's targets. The callback fixture runs once as
 * RGBA8 and once as BGRA8 (card #140). The compiled route, with its paired
 * depth draws, runs as BGRA8 in a mode and process of its own (card #263):
 * after an RGBA8 pass in the same process it stops on leftover fixture state.
 * The typed sRGB targets inside it stay RGBA8. */
static DXGI_FORMAT msaa_format = DXGI_FORMAT_R8G8B8A8_UNORM;

static const char *msaa_format_name(void)
{
    return msaa_format == DXGI_FORMAT_B8G8R8A8_UNORM ? "BGRA8" : "RGBA8";
}
static struct osvgpu_wddm_textured_draw array_command;
static D3DDDI_ALLOCATIONLIST array_refs[OSVGPU_DRAW_MAX_ALLOCATIONS];
static unsigned msaa_expected_mask = 15;
static unsigned msaa_program_allocations, msaa_program_evictions, msaa_program_frees;
static const uint8_t *msaa_program_images[2];
static osvgpu_umd_resource_desc msaa_program_descs[2];

static osvgpu_umd_resource msaa_source, msaa_destination;
static unsigned msaa_allocations, msaa_deallocations, msaa_clears, msaa_draws;
static unsigned msaa_locks, msaa_unlocks;
static unsigned msaa_resident;
static unsigned stock_depth_allocations, stock_depth_deallocations;
static unsigned depth_clear_count, depth_render_calls, depth_waits;
static unsigned depth_residency_refs, depth_evictions;
static D3DKMT_HANDLE live_depth_allocation;
static BOOL unrelated_buffer_live, release_color_fail_render;
static unsigned release_color_render_calls;
static BOOL depth_fail_render, depth_retry_pending, depth_fail_wait;
static osvgpu_wddm_command depth_retry_command;
static osvgpu_umd_resource_desc depth_desc;
static uint32_t *depth_samples;
static BOOL depth_draw_fixture, srgb_target_fixture, srgb_target_live, srgb_target_resident;
static uint8_t srgb_target_samples[5][9][4][4];
#define SRGB_TARGET_ALLOCATION 524
static unsigned srgb_allocations, srgb_deallocations, srgb_lock_attempts, srgb_unlocks;
static unsigned srgb_locked;
static BOOL srgb_fail_read, srgb_composition_closed;
static BOOL srgb_fail_write, srgb_present_resident, srgb_fail_allocate, srgb_fail_present;
static unsigned srgb_presents;
static uint8_t srgb_maps[3][4096];
static unsigned depth_draws, depth_draw_hits;
static UINT64 msaa_fence;
static uint8_t msaa_mappings[7][4096];
static struct osvgpu_wddm_draw msaa_command;
static D3DDDI_ALLOCATIONLIST msaa_refs[5];
static D3DDDI_PATCHLOCATIONLIST msaa_patch;
static unsigned msaa_locked;
static HANDLE msaa_resources[7];
static osvgpu_umd_resource_desc msaa_descs[7];

static HRESULT APIENTRY query_msaa(HANDLE handle, const D3DDDICB_QUERYADAPTERINFO *args)
{
    assert(handle == (HANDLE)1);
    /* This fixture models an adapter that implements the basic query only. */
    if (args->PrivateDriverDataSize == sizeof(osvgpu_umd_adapter_info_extended))
        return E_INVALIDARG;
    assert(args->PrivateDriverDataSize == sizeof(osvgpu_umd_adapter_info));
    *(osvgpu_umd_adapter_info *)args->pPrivateDriverData = (osvgpu_umd_adapter_info){
        .magic = OSVGPU_UMD_ADAPTER_INFO_MAGIC, .version = OSVGPU_UMD_ADAPTER_INFO_VERSION,
        .size = sizeof(osvgpu_umd_adapter_info), .device_id = 0x26b1,
        .features = OSVGPU_UMD_FEATURE_GRAPHICS_CLEAR |
            (GetEnvironmentVariableA("OSVGPU_TEST_TILED_ARRAY", NULL, 0) ?
                OSVGPU_UMD_FEATURE_TILED_ARRAY : 0) |
            (GetEnvironmentVariableA("OSVGPU_TEST_ARRAY_SAMPLE", NULL, 0) ?
                OSVGPU_UMD_FEATURE_ARRAY_SAMPLE : 0),
    };
    return S_OK;
}

static HRESULT APIENTRY create_msaa_context(HANDLE handle, D3DDDICB_CREATECONTEXT *args)
{
    assert(handle == (HANDLE)2);
    args->hContext = (HANDLE)3;
    args->pCommandBuffer = &msaa_command;
    args->CommandBufferSize = sizeof(msaa_command);
    args->pAllocationList = msaa_refs;
    args->AllocationListSize = ARRAYSIZE(msaa_refs);
    if (array_sampling) {
        args->pCommandBuffer = &array_command;
        args->CommandBufferSize = sizeof(array_command);
        args->pAllocationList = array_refs;
        args->AllocationListSize = ARRAYSIZE(array_refs);
    }
    args->pPatchLocationList = &msaa_patch;
    args->PatchLocationListSize = 1;
    return S_OK;
}

static HRESULT APIENTRY destroy_msaa_context(HANDLE handle, const D3DDDICB_DESTROYCONTEXT *args)
{
    assert(handle == (HANDLE)2 && args->hContext == (HANDLE)3);
    return S_OK;
}

static HRESULT APIENTRY create_msaa_queue(HANDLE handle, D3DDDICB_CREATEPAGINGQUEUE *args)
{
    assert(handle == (HANDLE)2);
    args->hPagingQueue = 4;
    args->hSyncObject = 5;
    args->FenceValueCPUVirtualAddress = &msaa_fence;
    return S_OK;
}

static HRESULT APIENTRY destroy_msaa_queue(HANDLE handle, const D3DDDI_DESTROYPAGINGQUEUE *args)
{
    assert(handle == (HANDLE)2 && args->hPagingQueue == 4);
    return S_OK;
}

static HRESULT APIENTRY resident_msaa(HANDLE handle, D3DDDI_MAKERESIDENT *args)
{
    assert(handle == (HANDLE)2 && args->hPagingQueue == 4 && args->NumAllocations == 1);
    const D3DKMT_HANDLE allocation = *args->AllocationList;
    if (allocation == 523) {
        assert(!srgb_present_resident);
        srgb_present_resident = TRUE;
        return S_OK;
    }
    if (allocation == SRGB_TARGET_ALLOCATION) {
        assert(srgb_target_live && !srgb_target_resident);
        srgb_target_resident = TRUE;
        return S_OK;
    }
    if (allocation >= 510) {
        assert(allocation == live_depth_allocation && !depth_waits && depth_fail_wait &&
            depth_residency_refs == depth_evictions);
        ++depth_residency_refs;
        args->PagingFenceValue = 73;
        return E_PENDING;
    }
    if (msaa_compiled && (allocation == 503 || allocation == 504)) {
        assert(allocation == 502 + msaa_program_allocations);
        msaa_resident |= 1u << (allocation - 502);
    } else if (msaa_compiled && allocation == 505) {
        assert(msaa_resident == 7);
        msaa_resident |= 8;
    } else {
        assert(allocation == 501 && msaa_resident == 0);
        msaa_resident = 1;
    }
    return S_OK;
}

static HRESULT APIENTRY evict_msaa(HANDLE handle, D3DDDICB_EVICT *args)
{
    (void)handle;
    (void)args;
    assert(!"the UMD must not evict: submitted work may still use the allocation");
    return E_FAIL;
}

static HRESULT APIENTRY unexpected_msaa_escape(HANDLE handle, const D3DDDICB_ESCAPE *args)
{
    (void)handle;
    (void)args;
    assert(!"unexpected escape");
    return E_FAIL;
}

static HRESULT APIENTRY unexpected_msaa_wait(HANDLE handle,
    const D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU *args)
{
    (void)handle;
    (void)args;
    assert(!"unexpected paging fence");
    return E_FAIL;
}

static HRESULT APIENTRY wait_msaa(HANDLE handle,
    const D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU *args)
{
    assert(handle == (HANDLE)2 && args->ObjectCount == 1 &&
        *args->ObjectHandleArray == 5 && *args->FenceValueArray == 73);
    ++depth_waits;
    if (!depth_fail_wait) return S_OK;
    depth_fail_wait = FALSE;
    return E_FAIL;
}

/* Independent fixture writer for this fixed 128-byte sample pitch.
 * Each GOB has eight rows and four 16-byte runs per row. */
static unsigned fixture_msaa_offset(unsigned x, unsigned y, unsigned sample)
{
    unsigned sx = 2 * x + sample % 2;
    unsigned sy = 2 * y + sample / 2;
    unsigned gob = 2 * (sy / 8) + sx / 16;
    unsigned run = (sx / 4) % 4;
    unsigned row = sy % 8;
    return 512 * gob + 256 * (run / 2) + 128 * (row / 4) +
        64 * (run % 2) + 16 * (row % 4) + 4 * (sx % 4);
}

static void write_msaa_sample(unsigned x, unsigned y, unsigned sample, const uint8_t color[4])
{
    memcpy(msaa_mappings[0] + fixture_msaa_offset(x, y, sample), color, 4);
}
static BOOL msaa_fail_write;

/* A logical RGBA colour as the bytes of a texel of the fixture's format. */
static void msaa_texel(const uint8_t rgba[4], uint8_t texel[4])
{
    const BOOL bgra = msaa_format == DXGI_FORMAT_B8G8R8A8_UNORM;
    texel[0] = rgba[bgra ? 2 : 0];
    texel[1] = rgba[1];
    texel[2] = rgba[bgra ? 0 : 2];
    texel[3] = rgba[3];
}

static HRESULT APIENTRY allocate_msaa(HANDLE handle, D3DDDICB_ALLOCATE *args)
{
    assert(handle == (HANDLE)2 && args->NumAllocations == 1);
    D3DDDI_ALLOCATIONINFO2 *info = args->pAllocationInfo2;
    const osvgpu_umd_resource_desc *desc = info->pPrivateDriverData;
    assert(info->PrivateDriverDataSize == sizeof(*desc) && !info->Flags.Primary);
    const ULONG_PTR runtime = (ULONG_PTR)args->hResource;
    if (runtime == 15) {
        assert(!srgb_target_live && desc->flags == OSVGPU_UMD_RESOURCE_RGBA8_4X &&
            desc->format == DXGI_FORMAT_R8G8B8A8_UNORM && desc->width == 9 &&
            desc->height == 5 && desc->pitch == 128 && desc->allocation_bytes == 4096);
        srgb_target_live = TRUE;
        info->hAllocation = SRGB_TARGET_ALLOCATION;
        return S_OK;
    }
    if (runtime >= 11 && runtime <= 14) {
        const UINT expected_flags[] = {OSVGPU_UMD_RESOURCE_RGBA8_4X, OSVGPU_UMD_RESOURCE_RGBA8_4X,
            OSVGPU_UMD_RESOURCE_TILED_MIPS | (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT), 0};
        const UINT expected_pitch[] = {6400, 128, 64, 256};
        assert(runtime == 11 + srgb_allocations &&
            desc->format == DXGI_FORMAT_R8G8B8A8_UNORM &&
            desc->width == (runtime == 11 ? 800u : 9u) && desc->height == (runtime == 11 ? 600u : 5u));
        assert(desc->flags == expected_flags[srgb_allocations] &&
            desc->pitch == expected_pitch[srgb_allocations] &&
            desc->allocation_bytes == (runtime == 11 ? 7680000u : 4096u));
        assert(info->pSystemMem && desc->user_address == (uintptr_t)info->pSystemMem);
        if (srgb_fail_allocate) return E_FAIL;
        info->hAllocation = (D3DKMT_HANDLE)(520 + srgb_allocations++);
        return S_OK;
    }
    if (args->hResource == (HANDLE)8) {
        assert(desc->format == DXGI_FORMAT_D24_UNORM_S8_UINT &&
            desc->version == OSVGPU_UMD_RESOURCE_VERSION &&
            desc->user_address == (uintptr_t)info->pSystemMem &&
            desc->user_address && !(desc->user_address & 4095) &&
            !desc->gpu_virtual_address);
        assert(stock_depth_allocations < 3 && !live_depth_allocation);
        const BOOL msaa = stock_depth_allocations != 0 || depth_draw_fixture;
        const BOOL padded = stock_depth_allocations == 2 || depth_draw_fixture;
        assert(desc->width == (padded ? 9u : 800u) && desc->height == (padded ? 5u : 600u));
        assert(desc->flags == (msaa ? OSVGPU_UMD_RESOURCE_D24S8_4X : OSVGPU_UMD_RESOURCE_DEPTH));
        assert(desc->pitch == (padded ? 128u : msaa ? 6400u : 3200u));
        assert(desc->allocation_bytes == (padded ? 4096u : msaa ? 7680000u : 1921024u));
        depth_desc = *desc;
        live_depth_allocation = 510 + stock_depth_allocations++;
        info->hAllocation = live_depth_allocation;
        return S_OK;
    }
    if (args->hResource == (HANDLE)9) {
        assert(!unrelated_buffer_live && desc->flags == OSVGPU_UMD_RESOURCE_BUFFER &&
            desc->width == 32 && desc->allocation_bytes == 4096);
        unrelated_buffer_live = TRUE;
        info->hAllocation = 509;
        return S_OK;
    }
    if (!args->hResource) {
        assert(msaa_compiled && msaa_allocations == 2 && msaa_program_allocations < 2);
        assert(desc->flags == OSVGPU_UMD_RESOURCE_BUFFER && desc->format == 0 &&
            desc->height == 1 && desc->width == desc->pitch && desc->width > 128 &&
            desc->allocation_bytes >= desc->width);
        assert(desc->user_address == (ULONG_PTR)info->pSystemMem &&
            info->pSystemMem && !(desc->user_address & 4095));
        const unsigned index = msaa_program_allocations++;
        msaa_program_images[index] = info->pSystemMem;
        msaa_program_descs[index] = *desc;
        info->hAllocation = 503 + index;
        return S_OK;
    }
    assert(msaa_allocations < (msaa_compiled ? ARRAYSIZE(msaa_resources) : 2u));
    const unsigned slot = msaa_allocations;
    assert(desc->width == (slot >= 4 ? 8 : 9) && desc->height == (slot == 5 ? 4 : 5));
    if (slot == 3 || slot == 4) {
        assert(desc->pitch == 64 && desc->flags == OSVGPU_UMD_RESOURCE_DEPTH &&
            desc->format == DXGI_FORMAT_D32_FLOAT);
    } else if (slot == 5) {
        assert(desc->pitch == OSVGPU_UMD_ROW_ALIGNMENT && !desc->flags);
    } else if (slot == 6) {
        assert(desc->pitch == 64 && desc->flags == OSVGPU_UMD_RESOURCE_RGBA8_4X);
    } else if (msaa_release || slot == 2) {
        assert(desc->pitch == 64);
        assert(desc->flags == (OSVGPU_UMD_RESOURCE_TILED_MIPS | (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT)));
    } else {
        assert(desc->pitch == (msaa_allocations ? OSVGPU_UMD_ROW_ALIGNMENT : 128));
        assert(desc->flags == (msaa_allocations ? 0 : OSVGPU_UMD_RESOURCE_RGBA8_4X));
    }
    assert(desc->allocation_bytes == 4096);
    assert(desc->user_address == (ULONG_PTR)info->pSystemMem &&
           !(desc->user_address & 4095));
    msaa_resources[msaa_allocations] = args->hResource;
    msaa_descs[msaa_allocations] = *desc;
    memset(msaa_mappings[msaa_allocations], 0xcd, desc->allocation_bytes);
    info->hAllocation = slot < 2 ? 501 + slot : 503 + slot;
    ++msaa_allocations;
    return S_OK;
}

static HRESULT APIENTRY deallocate_msaa(HANDLE handle, const D3DDDICB_DEALLOCATE *args)
{
    assert(handle == (HANDLE)2);
    const ULONG_PTR runtime = (ULONG_PTR)args->hResource;
    if (runtime == 16) {
        assert(!srgb_composition_closed && !srgb_locked);
        srgb_composition_closed = TRUE;
        return S_OK;
    }
    if (runtime == 15) {
        assert(srgb_target_live);
        srgb_target_resident = FALSE;
        srgb_target_live = FALSE;
        return S_OK;
    }
    if (runtime >= 11 && runtime <= 14) {
        assert(runtime == 11 + srgb_deallocations && srgb_deallocations < srgb_allocations && !srgb_locked);
        if (runtime == 14) srgb_present_resident = FALSE; /* allocation 523 */
        ++srgb_deallocations;
        return S_OK;
    }
    if (args->hResource == (HANDLE)8) {
        if (depth_residency_refs == depth_evictions + 1)
            ++depth_evictions; /* residency ended by destruction */
        assert(live_depth_allocation && depth_residency_refs == depth_evictions);
        assert(!args->NumAllocations && !args->HandleList);
        live_depth_allocation = 0;
        ++stock_depth_deallocations;
        return S_OK;
    }
    if (args->hResource == (HANDLE)9) {
        assert(unrelated_buffer_live && !args->NumAllocations && !args->HandleList);
        unrelated_buffer_live = FALSE;
        return S_OK;
    }
    if (!args->hResource) {
        assert(msaa_compiled && args->NumAllocations == 1 && args->HandleList);
        assert(*args->HandleList == 503 + msaa_program_frees);
        if (msaa_resident & (1u << (1 + msaa_program_frees))) {
            msaa_resident &= ~(1u << (1 + msaa_program_frees));
            ++msaa_program_evictions;
        }
        ++msaa_program_frees;
        return S_OK;
    }
    assert(msaa_deallocations < msaa_allocations);
    assert(args->hResource == msaa_resources[msaa_deallocations] && !msaa_locked);
    {
        const unsigned allocation = msaa_deallocations < 2 ?
            501 + msaa_deallocations : 503 + msaa_deallocations;
        if (allocation == 501) msaa_resident &= ~1u;
        if (allocation == 505) msaa_resident &= ~8u;
    }
    ++msaa_deallocations;
    return S_OK;
}

/* Decode FIFO headers independently of the emitters. Return the last write
 * to a method on subchannel zero, including inline and one-increment writes. */
static uint32_t msaa_method(const uint32_t *push, size_t words, unsigned method)
{
    uint32_t result = 0;
    BOOL found = FALSE;
    for (size_t cursor = 0; cursor < words;) {
        const uint32_t header = push[cursor++];
        const unsigned opcode = header >> 29;
        const unsigned subchannel = (header >> 13) & 7;
        const unsigned address = (header & 0x1fff) * 4;
        const unsigned count = (header >> 16) & 0x1fff;
        if (opcode == 4) {
            if (!subchannel && address == method) {
                result = count;
                found = TRUE;
            }
            continue;
        }
        assert((opcode == 1 || opcode == 3 || opcode == 5) && count <= words - cursor);
        for (unsigned i = 0; i < count; ++i) {
            const unsigned offset = opcode == 1 ? i : opcode == 5 && i != 0;
            if (!subchannel && address + 4 * offset == method) {
                result = push[cursor + i];
                found = TRUE;
            }
        }
        cursor += count;
    }
    assert(found);
    return result;
}

static void check_msaa_target(const uint32_t *push, size_t words)
{
    assert(msaa_method(push, words, 0x0800) == 0);
    assert(msaa_method(push, words, 0x0804) == 0x100000);
    assert(msaa_method(push, words, 0x0808) == 32);
    assert(msaa_method(push, words, 0x080c) == 10);
    assert(msaa_method(push, words, 0x0810) ==
        (msaa_format == DXGI_FORMAT_B8G8R8A8_UNORM ? 0xcfu : 0xd5u));
    assert(msaa_method(push, words, 0x0814) == 0);
    assert(msaa_method(push, words, 0x081c) == 512);
    assert(msaa_method(push, words, 0x15d0) == 2);
}

static HRESULT APIENTRY clear_msaa(HANDLE handle, D3DDDICB_RENDER *args)
{
    const osvgpu_wddm_command *command = (const void *)&msaa_command;
    assert(handle == (HANDLE)2 && args->hContext == (HANDLE)3 && msaa_resident);
    assert(args->CommandLength == sizeof(*command) && args->NumAllocations == 1);
    assert(command->operation == OSVGPU_WDDM_COMMAND_CLEAR_TARGET &&
        command->allocation_index == 0 && command->width == 9 &&
        command->height == 5 && command->pitch == 128 && command->format == msaa_format);
    assert(msaa_refs[0].hAllocation == 501 &&
        msaa_refs[0].WriteOperation);
    uint32_t push[OSVGPU_NV9097_CLEAR_DWORDS];
    size_t words;
    assert(!osvgpu_encode_c997_4x_color_clear(0x100000, command->pitch,
        command->width, command->height, msaa_descs[0].allocation_bytes, command->format,
        command->rgba, push, ARRAYSIZE(push), &words) && words);
    check_msaa_target(push, words);
    /* Red, or blue on the compiled route: red and blue always differ. */
    const uint32_t expected[] = {msaa_compiled ? 0 : 0x3f800000,
        0, msaa_compiled ? 0x3f800000 : 0, 0x3f800000};
    assert(!memcmp(command->rgba, expected, sizeof(expected)));
    ++msaa_clears;
    if (msaa_compiled) return S_OK;
    uint8_t logical[4], color[4];
    for (unsigned channel = 0; channel < 4; ++channel)
        logical[channel] = command->rgba[channel] ? 255 : 0;
    msaa_texel(logical, color);
    for (unsigned y = 0; y < command->height; ++y)
        for (unsigned x = 0; x < command->width; ++x)
            for (unsigned sample = 0; sample < 4; ++sample)
                write_msaa_sample(x, y, sample, color);
    return S_OK;
}

static HRESULT APIENTRY draw_msaa(HANDLE handle, D3DDDICB_RENDER *args)
{
    const struct osvgpu_wddm_draw *draw = &msaa_command;
    assert(handle == (HANDLE)2 && args->hContext == (HANDLE)3 && msaa_resident);
    assert(args->CommandLength == sizeof(*draw) && args->NumAllocations == 3);
    const BOOL single_sample = msaa_release || msaa_refs[0].hAllocation == 505;
    assert(draw->operation == OSVGPU_WDDM_COMMAND_DRAW && draw->target == 0 &&
        draw->width == 9 && draw->height == 5 &&
        draw->pitch == (single_sample ? 64 : 128));
    assert(msaa_release || draw->format == msaa_format);
    assert(msaa_refs[0].hAllocation == (single_sample && msaa_compiled ? 505 : 501) &&
        msaa_refs[0].WriteOperation);
    const osvgpu_umd_resource_desc *target = &msaa_descs[single_sample && msaa_compiled ? 2 : 0];
    struct osvgpu_draw_allocation allocations[] = {
        {0x100000,target->allocation_bytes,target->flags,target->width,target->height,
         target->pitch,target->format},
        {0x110000,4096,OSVGPU_UMD_RESOURCE_BUFFER,240,1,240,0},
        {0x120000,4096,OSVGPU_UMD_RESOURCE_BUFFER,384,1,384,0},
    };
    if (msaa_compiled) {
        assert((msaa_resident & 7) == 7 && msaa_program_allocations == 2);
        for (unsigned i = 0; i < 2; ++i) {
            const osvgpu_umd_resource_desc *desc = &msaa_program_descs[i];
            allocations[i + 1] = (struct osvgpu_draw_allocation){
                UINT64_C(0x100110000) + i * 0x10000, desc->allocation_bytes,
                desc->flags, desc->width, desc->height, desc->pitch, desc->format};
        }
    }
    uint32_t push[OSVGPU_C997_DRAW_MAX_DWORDS];
    size_t words;
    assert(!osvgpu_encode_c997_draw(draw, allocations, 3, push,
        OSVGPU_C997_DRAW_MAX_DWORDS, &words));
    assert(words && draw->first == 0 && draw->count == 3 && draw->instances == 1);
    assert(draw->vs < args->NumAllocations && draw->ps < args->NumAllocations);
    assert(msaa_refs[draw->vs].hAllocation == 503 && !msaa_refs[draw->vs].WriteOperation);
    assert(msaa_refs[draw->ps].hAllocation == 504 && !msaa_refs[draw->ps].WriteOperation);
    assert(!draw->depth_control && !(draw->flags & OSVGPU_DRAW_DEPTH_ONLY));
    assert(msaa_method(push, words, 0x1538) == 0);
    ++msaa_draws;
    if (single_sample) {
        assert(!(draw->flags & OSVGPU_DRAW_SAMPLE_MASK));
        assert(msaa_method(push, words, 0x15d0) == 0);
        struct osvgpu_wddm_draw invalid = *draw;
        invalid.flags |= 1u << OSVGPU_DRAW_SAMPLE_MASK_SHIFT;
        assert(osvgpu_draw_validate(&invalid, allocations, 3, NULL) == OSVGPU_DRAW_INVALID);
        if (msaa_compiled) {
            struct osvgpu_draw_allocation with_depth[] = {
                allocations[0], allocations[1], allocations[2],
                {0x130000,4096,OSVGPU_UMD_RESOURCE_DEPTH,9,5,64,DXGI_FORMAT_D32_FLOAT},
            };
            struct osvgpu_wddm_draw paired = *draw;
            paired.depth_control = 4 | (8u << OSVGPU_DRAW_DEPTH_COMPARE_SHIFT);
            assert(osvgpu_draw_validate(&paired, with_depth, ARRAYSIZE(with_depth), NULL) == 0);
            with_depth[3].width = 8;
            assert(osvgpu_draw_validate(&paired, with_depth, ARRAYSIZE(with_depth), NULL) ==
                OSVGPU_DRAW_INVALID);
        }
        return S_OK;
    }
    if (msaa_compiled) {
        check_msaa_target(push, words);
        const struct osvgpu_draw_allocation with_depth[] = {
            allocations[0], allocations[1], allocations[2],
            {0x130000,4096,OSVGPU_UMD_RESOURCE_DEPTH,9,5,64,DXGI_FORMAT_D32_FLOAT},
        };
        struct osvgpu_wddm_draw invalid = *draw;
        invalid.depth_control = 4 | (8u << OSVGPU_DRAW_DEPTH_COMPARE_SHIFT);
        assert(osvgpu_draw_validate(&invalid, with_depth, ARRAYSIZE(with_depth), NULL) ==
            OSVGPU_DRAW_INVALID);
        assert(!(draw->flags & (OSVGPU_DRAW_CULL_FRONT | OSVGPU_DRAW_CULL_BACK)));
        assert(draw->vs == 1 && draw->ps == 2 && !draw->attribute_count);
        assert(!draw->cb_mask[0] && !draw->cb_mask[1]);
        const unsigned base[] = {0x2040, 0x2140};
        const unsigned bytes[] = {draw->vs_bytes, draw->ps_bytes};
        const unsigned gprs[] = {draw->vs_gprs, draw->ps_gprs};
        for (unsigned i = 0; i < 2; ++i) {
            assert(msaa_program_descs[i].width == 128 + bytes[i]);
            assert(msaa_method(push, words, base[i]) == (i ? 0x51 : 0x11));
            assert(msaa_method(push, words, base[i] + 0x14) == 1);
            assert(msaa_method(push, words, base[i] + 0x18) == (uint32_t)allocations[i + 1].gpu_va);
            assert(msaa_method(push, words, base[i] + 0x1c) == (128 + bytes[i] + 255) / 256);
            assert(msaa_method(push, words, base[i] + 0x0c) == gprs[i]);
            assert(msaa_method(push, words, base[i] + 0x10) == (i ? 4 : 0));
        }
        const BOOL partial = msaa_expected_mask != 15;
        const unsigned expected_field = partial ? msaa_expected_mask : 0;
        assert(((draw->flags & OSVGPU_DRAW_SAMPLE_MASK) >> OSVGPU_DRAW_SAMPLE_MASK_SHIFT) ==
            expected_field);
        /* Inspect the last writes before the draw and after the restores. */
        const size_t draw_offset = words - (partial ? 13 : 8);
        assert(push[draw_offset] == 0x2002009c &&
            push[draw_offset + 1] == 0 && push[draw_offset + 2] == 3);
        for (unsigned i = 0; i < 4; ++i) {
            assert(msaa_method(push, draw_offset, 0x11e0 + 4*i) == 0xeaa26e26);
            assert(msaa_method(push, words, 0x11e0 + 4*i) == 0x88888888);
            assert(msaa_method(push, draw_offset, 0x0fbc + 4*i) ==
                (partial ? msaa_expected_mask : 0xffff));
            assert(msaa_method(push, words, 0x0fbc + 4*i) == 0xffff);
        }
        printf("C997 draw: %zu DWORDs, target=0x100000, VS=0x100110000/%u bytes/%u GPRs, "
            "PS=0x100120000/%u bytes/%u GPRs\n", words, bytes[0], gprs[0], bytes[1], gprs[1]);
        return S_OK;
    }
    /* Model the fixture triangle's vertical edge at x=4.5. At x=4 the
     * programmed sample positions select samples 0 and 2. */
    uint8_t color[4];
    msaa_texel((const uint8_t[]){0, 255, 64, 255}, color);
    for (unsigned y = 0; y < draw->height; ++y)
        for (unsigned x = 0; x <= 4; ++x)
            for (unsigned sample = 0; sample < 4; ++sample)
                if (x < 4 || sample % 2 == 0)
                    write_msaa_sample(x, y, sample, color);
    return S_OK;
}

/* Interpret the emitted C997 methods over a logical sample plane. The
 * reference checks sample coverage and packed values without assuming a
 * CPU-visible byte swizzle inside an S8Z24 GOB. */
static HRESULT check_depth_clear_packet(HANDLE handle, const D3DDDICB_RENDER *args)
{
    const osvgpu_wddm_command *cmd = (const void *)&msaa_command;
    assert(handle == (HANDLE)2 && args->hContext == (HANDLE)3);
    assert(args->NumAllocations == 1 && args->CommandLength == sizeof(*cmd));
    assert(live_depth_allocation && msaa_refs[0].hAllocation == live_depth_allocation &&
        msaa_refs[0].WriteOperation);
    assert(depth_residency_refs == depth_evictions + 1);
    ++depth_render_calls;
    assert(!cmd->allocation_index && !cmd->reserved && !cmd->rgba[3]);
    assert(cmd->width == depth_desc.width && cmd->height == depth_desc.height &&
        cmd->pitch == depth_desc.pitch && cmd->format == depth_desc.format &&
        depth_samples && depth_waits == 2);
    if (depth_retry_pending) {
        assert(!memcmp(cmd, &depth_retry_command, sizeof(*cmd)));
        depth_retry_pending = FALSE;
    }
    if (depth_fail_render) {
        depth_retry_command = *cmd;
        depth_retry_pending = TRUE;
        depth_fail_render = FALSE;
        return E_FAIL;
    }

    const BOOL msaa = depth_desc.flags == OSVGPU_UMD_RESOURCE_D24S8_4X;
    uint32_t push[OSVGPU_C997_DEPTH_CLEAR_4X_DWORDS];
    size_t words = 0;
    const int status = msaa ?
        osvgpu_encode_c997_depth_clear_4x(0x100000, cmd->width, cmd->height, cmd->pitch,
            depth_desc.allocation_bytes, cmd->rgba[0], cmd->rgba[1], cmd->rgba[2],
            push, ARRAYSIZE(push), &words) :
        osvgpu_encode_c997_depth_clear(0x100000, cmd->width, cmd->height, cmd->pitch,
            depth_desc.allocation_bytes, cmd->format, cmd->rgba[0], cmd->rgba[1],
            cmd->rgba[2], push, ARRAYSIZE(push), &words);
    assert(!status && words);
    size_t clear_start = 0;
    for (size_t cursor = 0; cursor < words;) {
        const uint32_t header = push[cursor];
        assert(header >> 29 == 1);
        if ((header & 0x1fff) * 4 == 0x19d0) {
            clear_start = cursor;
            break;
        }
        cursor += 1 + ((header >> 16) & 0x1fff);
    }
    assert(clear_start && clear_start + 1 < words);
    assert(msaa_method(push, clear_start, 0x0fe4) == 0x100000);
    assert(msaa_method(push, clear_start, 0x0fe8) == 0x16);
    const UINT block = msaa_method(push, clear_start, 0x0fec);
    assert(block == 0);
    const UINT mode = msaa_method(push, clear_start, 0x15d0);
    assert(mode == (msaa ? 2u : 0u));
    const UINT scale = mode == 2 ? 2 : 1;
    const UINT stride = msaa_method(push, clear_start, 0x1228);
    const UINT sample_height = msaa_method(push, clear_start, 0x122c);
    const UINT layer_words = msaa_method(push, clear_start, 0x0ff0);
    const UINT block_rows = 8u << ((block >> 4) & 15);
    assert(stride == cmd->pitch / 4 && sample_height == cmd->height * scale);
    assert(msaa_method(push, clear_start, 0x1538) == 1 &&
        msaa_method(push, clear_start, 0x1230) == 1 &&
        msaa_method(push, clear_start, 0x179c) == 0);
    assert(layer_words == stride * ((sample_height + block_rows - 1) & ~(block_rows - 1)) &&
        layer_words <= depth_desc.allocation_bytes / 4);
    assert(msaa_method(push, clear_start, 0x19cc) == 0 &&
        msaa_method(push, clear_start, 0x10f8) == 0x10);
    if (msaa) {
        assert(msaa_method(push, clear_start, 0x1534) == 1 &&
            msaa_method(push, clear_start, 0x1944) == 1 &&
            msaa_method(push, clear_start, 0x194c) == 0 &&
            msaa_method(push, clear_start, 0x111c) == 0 &&
            msaa_method(push, words, 0x1944) == 0);
    }
    const UINT horizontal = msaa_method(push, clear_start, 0x0d6c);
    const UINT vertical = msaa_method(push, clear_start, 0x0d70);
    assert(!(horizontal & 0xffff) && !(vertical & 0xffff));
    const UINT width = min(horizontal >> 16, msaa_method(push, clear_start, 0x0ff4) >> 16);
    const UINT height = min(vertical >> 16, msaa_method(push, clear_start, 0x0ff8) >> 16);
    assert(width <= stride / scale && height <= sample_height / scale);
    const UINT aspects = push[clear_start + 1];
    assert(aspects && !(aspects & ~3u));
    UINT depth = 0, stencil = 0;
    if (aspects & 1) {
        const UINT bits = msaa_method(push, clear_start, 0x0d90);
        float value;
        memcpy(&value, &bits, sizeof(value));
        depth = (UINT)(value * 16777215.0 + 0.5);
    }
    if (aspects & 2) stencil = msaa_method(push, clear_start, 0x0da0);
    const UINT mask = ((aspects & 1) ? 0xffffffu : 0) |
                      ((aspects & 2) ? 0xff000000u : 0);
    for (UINT y = 0; y < height * scale; ++y)
        for (UINT x = 0; x < width * scale; ++x) {
            uint32_t *sample = &depth_samples[y * stride + x];
            *sample = (*sample & ~mask) | (depth | (stencil << 24));
        }
    ++depth_clear_count;
    return S_OK;
}

static HRESULT check_release_color_clear(HANDLE handle, const D3DDDICB_RENDER *args)
{
    const osvgpu_wddm_command *cmd = (const void *)&msaa_command;
    assert(handle == (HANDLE)2 && args->hContext == (HANDLE)3 &&
        args->NumAllocations == 1 && args->CommandLength == sizeof(*cmd));
    assert(msaa_allocations == 1 && !msaa_deallocations && msaa_resident == 1 &&
        msaa_refs[0].hAllocation == 501 && msaa_refs[0].WriteOperation);
    assert(cmd->width == 9 && cmd->height == 5 && cmd->pitch == 64 &&
        cmd->format == DXGI_FORMAT_R8G8B8A8_UNORM);
    ++release_color_render_calls;
    if (release_color_fail_render) return E_FAIL;
    uint32_t push[OSVGPU_NV9097_CLEAR_DWORDS];
    size_t words;
    assert(!osvgpu_encode_c997_tiled_color_clear(0x100000, cmd->pitch,
        cmd->width, cmd->height, msaa_descs[0].allocation_bytes, cmd->format,
        cmd->rgba, push, ARRAYSIZE(push), &words) && words);
    return S_OK;
}

static HRESULT draw_depth_msaa(HANDLE handle, const D3DDDICB_RENDER *args)
{
    const struct osvgpu_wddm_draw *draw = &msaa_command;
    assert(handle == (HANDLE)2 && args->hContext == (HANDLE)3);
    const BOOL with_depth = draw->depth_control != 0;
    const BOOL with_stencil = (draw->depth_control & OSVGPU_DRAW_STENCIL_ENABLE) != 0;
    assert(args->CommandLength == sizeof(*draw) && args->NumAllocations == (with_depth ? 4u : 3u));
    assert(draw->target == 0 && draw->vs == 1 && draw->ps == 2 && draw->count == 3 &&
        draw->width == 9 && draw->height == 5 && draw->format ==
        (srgb_target_fixture ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : msaa_format));
    assert(msaa_refs[0].WriteOperation &&
        msaa_refs[0].hAllocation == (srgb_target_fixture ? SRGB_TARGET_ALLOCATION : 501));
    if (with_depth) {
        assert(msaa_refs[3].hAllocation == live_depth_allocation &&
            (draw->depth_control & OSVGPU_DRAW_DEPTH_INDEX_MASK) == 4);
        assert(msaa_refs[3].WriteOperation == !!osvgpu_draw_writes_depth(draw));
    } else assert(srgb_target_fixture);
    const struct osvgpu_draw_allocation alloc[] = {
        {0x100000, 4096, OSVGPU_UMD_RESOURCE_RGBA8_4X, 9, 5, 128,
            srgb_target_fixture ? DXGI_FORMAT_R8G8B8A8_UNORM : msaa_format},
        {0x110000, 4096, OSVGPU_UMD_RESOURCE_BUFFER, 1024, 1, 1024, 0},
        {0x120000, 4096, OSVGPU_UMD_RESOURCE_BUFFER, 1024, 1, 1024, 0},
        {0x130000, depth_desc.allocation_bytes, depth_desc.flags, 9, 5,
            depth_desc.pitch, depth_desc.format},
    };
    uint32_t push[OSVGPU_C997_DRAW_MAX_DWORDS];
    size_t words = 0;
    assert(!osvgpu_encode_c997_draw(draw, alloc, args->NumAllocations, push, ARRAYSIZE(push), &words));
    size_t before_draw = 0;
    for (size_t i = 0; i < words;) {
        const uint32_t header = push[i];
        if (header >> 29 == 4) {
            ++i;
            continue;
        }
        assert(header >> 29 == 1);
        if ((header & 0x1fff) * 4 == 0x0270) {
            before_draw = i;
            break;
        }
        i += 1 + ((header >> 16) & 0x1fff);
    }
    assert(before_draw);
    if (srgb_target_fixture) {
        assert(msaa_method(push, before_draw, 0x0810) == 0xd6 &&
            msaa_method(push, before_draw, 0x0808) == 32 &&
            msaa_method(push, before_draw, 0x080c) == 10 &&
            msaa_method(push, before_draw, 0x0814) == 0 &&
            msaa_method(push, before_draw, 0x081c) == 512 &&
            msaa_method(push, before_draw, 0x15d0) == 2);
    } else {
        check_msaa_target(push, before_draw);
    }
    if (with_depth) assert(msaa_method(push, before_draw, 0x0fe4) == 0x130000 &&
        msaa_method(push, before_draw, 0x0fe8) == 0x16 &&
        msaa_method(push, before_draw, 0x0fec) == 0 &&
        msaa_method(push, before_draw, 0x0ff0) == 512 &&
        msaa_method(push, before_draw, 0x1228) == 32 &&
        msaa_method(push, before_draw, 0x122c) == 10 &&
        msaa_method(push, before_draw, 0x1230) == 1 &&
        msaa_method(push, before_draw, 0x1538) == 1 &&
        msaa_method(push, before_draw, 0x1380) == (UINT)with_stencil &&
        msaa_method(push, before_draw, 0x12cc) == !with_stencil &&
        msaa_method(push, before_draw, 0x130c) == (with_stencil ? 0x207u : 0x201u));
    if (with_stencil) {
        /* Front face operations and masks, and uncompressed stencil storage. */
        assert(msaa_method(push, before_draw, 0x111c) == 0 &&
            msaa_method(push, before_draw, 0x138c) == draw->stencil.front.pass &&
            msaa_method(push, before_draw, 0x1390) == draw->stencil.front.compare &&
            msaa_method(push, before_draw, 0x1394) == draw->stencil.reference &&
            msaa_method(push, before_draw, 0x1398) == draw->stencil.read_mask &&
            msaa_method(push, before_draw, 0x139c) == draw->stencil.write_mask);
    }
    const unsigned writes = msaa_method(push, before_draw, 0x12e8);
    assert(writes == (with_depth && !!(draw->depth_control & OSVGPU_DRAW_DEPTH_WRITE)));
    const unsigned mask = msaa_method(push, before_draw, 0x0fbc);
    for (unsigned parity = 0; parity < 4; ++parity) {
        assert(msaa_method(push, before_draw, 0x0fbc + 4 * parity) == mask);
        assert(msaa_method(push, before_draw, 0x11e0 + 4 * parity) == 0xeaa26e26u);
    }
    /* The compiled fixture triangle covers the left half at z=0. This
     * oracle counts logical samples and models packed writes, not GPU execution. */
    depth_draw_hits = 0;
    for (unsigned y = 0; y < 5; ++y)
        for (unsigned x = 0; x <= 4; ++x)
            for (unsigned sample = 0; sample < 4; ++sample) {
                if (!(mask & (1u << sample)) || (x == 4 && (sample & 1))) continue;
                uint32_t *depth = &depth_samples[(2 * y + sample / 2) * 32 + 2 * x + sample % 2];
                if (with_stencil) {
                    /* ALWAYS or EQUAL; KEEP or REPLACE; the depth test is off. */
                    const uint8_t stored = (uint8_t)(*depth >> 24);
                    const uint8_t read = draw->stencil.read_mask;
                    assert(draw->stencil.front.compare == 8 || draw->stencil.front.compare == 3);
                    assert(draw->stencil.front.pass == 1 || draw->stencil.front.pass == 3);
                    if (draw->stencil.front.compare == 3 &&
                        (draw->stencil.reference & read) != (stored & read)) continue;
                    if (draw->stencil.front.pass == 3) {
                        const uint8_t mask_bits = draw->stencil.write_mask;
                        const uint8_t value = (uint8_t)((stored & ~mask_bits) |
                            (draw->stencil.reference & mask_bits));
                        *depth = (*depth & 0xffffffu) | ((uint32_t)value << 24);
                    }
                } else if (with_depth && !(*depth & 0xffffffu)) continue;
                if (srgb_target_fixture) {
                    static const double shader_color[] = {0.25, 0.5, 0.75, 0.25};
                    for (unsigned channel = 0; channel < 4; ++channel) {
                        const double v = shader_color[channel];
                        const double encoded = channel == 3 ? v : 1.055 * pow(v, 1.0 / 2.4) - 0.055;
                        srgb_target_samples[y][x][sample][channel] = (uint8_t)(encoded * 255.0 + 0.5);
                    }
                }
                if (draw->format == DXGI_FORMAT_B8G8R8A8_UNORM) {
                    uint8_t texel[4];
                    msaa_texel((const uint8_t[]){64, 128, 191, 64}, texel);
                    write_msaa_sample(x, y, sample, texel);
                }
                ++depth_draw_hits;
                if (writes) *depth &= 0xff000000u;
            }
    ++depth_draws;
    return S_OK;
}

static HRESULT APIENTRY render_msaa(HANDLE handle, D3DDDICB_RENDER *args)
{
    assert(!args->CommandOffset && !args->NumPatchLocations && !msaa_locked);
    if (msaa_command.operation == OSVGPU_WDDM_COMMAND_CLEAR_DEPTH)
        return check_depth_clear_packet(handle, args);
    if (msaa_command.operation == OSVGPU_WDDM_COMMAND_DRAW &&
        ((depth_draw_fixture && msaa_command.depth_control) ||
         (srgb_target_fixture && msaa_refs[0].hAllocation == SRGB_TARGET_ALLOCATION)))
        return draw_depth_msaa(handle, args);
    if (msaa_release)
        return msaa_command.operation == OSVGPU_WDDM_COMMAND_CLEAR_TARGET ?
            check_release_color_clear(handle, args) : draw_msaa(handle, args);
    if (msaa_command.operation == OSVGPU_WDDM_COMMAND_CLEAR_TARGET) {
        assert(msaa_clears == 0 && msaa_draws == 0);
        return clear_msaa(handle, args);
    }
    assert(msaa_clears == 1 && msaa_unlocks == 1);
    return draw_msaa(handle, args);
}

static HRESULT APIENTRY lock_msaa(HANDLE handle, D3DDDICB_LOCK *args)
{
    assert(handle == (HANDLE)2);
    if ((args->hAllocation >= 521 && args->hAllocation <= 523) || args->hAllocation == 527) {
        ++srgb_lock_attempts;
        assert(args->Flags.LockEntire && !args->Flags.DonotWait);
        if (args->hAllocation == 521) {
            assert(!srgb_locked && args->Flags.ReadOnly && !args->Flags.WriteOnly);
            if (srgb_fail_read) return E_FAIL;
        } else {
            assert(srgb_locked == 1 && args->Flags.WriteOnly && !args->Flags.ReadOnly);
            if (srgb_fail_write) return E_FAIL;
        }
        ++srgb_locked;
        args->pData = srgb_maps[args->hAllocation == 527 ? 2 : args->hAllocation - 521];
        return S_OK;
    }
    ++msaa_locks;
    assert(msaa_clears == 1 &&
        args->Flags.LockEntire && !args->Flags.DonotWait);
    if (args->hAllocation == 501) {
        assert(args->Flags.ReadOnly && !args->Flags.WriteOnly);
        assert(!msaa_locked);
        msaa_locked = 1;
        args->pData = msaa_mappings[0];
    } else {
        assert(args->hAllocation == 502 && args->Flags.WriteOnly && !args->Flags.ReadOnly);
        if (msaa_fail_write) return E_FAIL;
        assert(msaa_locked == 1);
        msaa_locked = 2;
        args->pData = msaa_mappings[1];
    }
    return S_OK;
}

static HRESULT APIENTRY unlock_msaa(HANDLE handle, const D3DDDICB_UNLOCK *args)
{
    if (srgb_locked) {
        assert(handle == (HANDLE)2 && args->NumAllocations == srgb_locked &&
            args->phAllocations[0] == 521);
        if (srgb_locked == 2)
            assert(args->phAllocations[1] == 522 || args->phAllocations[1] == 523 || args->phAllocations[1] == 527);
        srgb_locked = 0;
        ++srgb_unlocks;
        return S_OK;
    }
    assert(handle == (HANDLE)2 && args->NumAllocations == msaa_locked);
    assert(args->phAllocations[0] == 501);
    if (!msaa_fail_write) assert(args->phAllocations[1] == 502);
    msaa_locked = 0;
    ++msaa_unlocks;
    return S_OK;
}

static void check_msaa_resolve(BOOL drawn)
{
    uint8_t clear[4], mixed[4], draw[4];
    msaa_texel((const uint8_t[]){255, 0, 0, 255}, clear);
    msaa_texel((const uint8_t[]){128, 128, 32, 255}, mixed);
    msaa_texel((const uint8_t[]){0, 255, 64, 255}, draw);
    for (unsigned i = 0; i < sizeof(msaa_mappings[1]); ++i) {
        unsigned y = i / OSVGPU_UMD_ROW_ALIGNMENT;
        unsigned x = (i % OSVGPU_UMD_ROW_ALIGNMENT) / 4;
        const uint8_t *color = drawn && x < 4 ? draw : drawn && x == 4 ? mixed : clear;
        assert(msaa_mappings[1][i] == (y < 5 && x < 9 ? color[i % 4] : 0xcd));
    }
}

static D3D10DDI_HSHADER create_compiled_test_shader_with_input(const D3D10DDI_DEVICEFUNCS *funcs,
    D3D10DDI_HDEVICE handle, BOOL vertex, const char *source, const char *entry,
    D3D10DDIARG_SIGNATURE_ENTRY *pixel_input, const char *dump_path)
{
    ID3DBlob *blob = NULL;
    const HRESULT hr = D3DCompile(source, strlen(source), NULL, NULL, NULL,
        entry, vertex ? "vs_4_0" : "ps_4_0", 0, 0, &blob, NULL);
    assert(hr == S_OK && blob);
    const UINT *dxbc = ID3D10Blob_GetBufferPointer(blob);
    const SIZE_T size = ID3D10Blob_GetBufferSize(blob);
    if (dump_path) {
        FILE *file = fopen(dump_path, "wb");
        assert(file && fwrite(dxbc, 1, size, file) == size && !fclose(file));
    }
    assert(size >= 32 && dxbc[0] == 0x43425844 && dxbc[6] == size &&
        dxbc[7] <= (size - 32) / 4);
    const UINT *tokens = NULL;
    for (unsigned i = 0; i < dxbc[7]; ++i) {
        const UINT offset = dxbc[8 + i];
        assert(!(offset % 4) && offset <= size - 8);
        const UINT *chunk = dxbc + offset / 4;
        if (chunk[0] == 0x52444853) { /* SHDR */
            assert(chunk[1] >= 12 && chunk[1] <= size - offset - 8 &&
                !(chunk[1] % 4) && chunk[3] == chunk[1] / 4);
            tokens = chunk + 2;
            break;
        }
    }
    assert(tokens && (tokens[0] >> 16) == (unsigned)vertex);
    D3D10DDIARG_SIGNATURE_ENTRY input = {D3D10_SB_NAME_VERTEX_ID, 0, 1};
    D3D10DDIARG_SIGNATURE_ENTRY output = {
        vertex ? D3D10_SB_NAME_POSITION : D3D10_SB_NAME_UNDEFINED, 0, 15};
    const D3D10DDIARG_STAGE_IO_SIGNATURES io = {
        .pInputSignature = vertex ? &input : pixel_input, .NumInputSignatureEntries = vertex || pixel_input,
        .pOutputSignature = &output, .NumOutputSignatureEntries = 1,
    };
    const SIZE_T private_bytes = funcs->pfnCalcPrivateShaderSize(handle, tokens, &io);
    assert(private_bytes && private_bytes != (SIZE_T)-1);
    const D3D10DDI_HSHADER shader_handle = {calloc(1, private_bytes)};
    assert(shader_handle.pDrvPrivate);
    if (vertex)
        funcs->pfnCreateVertexShader(handle, tokens, shader_handle, (D3D10DDI_HRTSHADER){0}, &io);
    else
        funcs->pfnCreatePixelShader(handle, tokens, shader_handle, (D3D10DDI_HRTSHADER){0}, &io);
    ID3D10Blob_Release(blob);
    return shader_handle;
}

static D3D10DDI_HSHADER create_compiled_test_shader(const D3D10DDI_DEVICEFUNCS *funcs,
    D3D10DDI_HDEVICE handle, BOOL vertex, const char *source, const char *entry)
{
    return create_compiled_test_shader_with_input(funcs, handle, vertex, source, entry, NULL, NULL);
}

static D3D10DDI_HSHADER create_compiled_msaa_shader(D3D10DDI_DEVICEFUNCS *funcs,
    D3D10DDI_HDEVICE handle, BOOL vertex)
{
    const D3D10DDI_HSHADER shader_handle = create_compiled_test_shader(funcs, handle,
        vertex, vertex ? osvgpu_rgba8_4x_shader :
            "float4 ps() : SV_Target { return float4(0.25,0.5,0.75,0.25); }", vertex ? "vs" : "ps");
    const osvgpu_umd_shader *shader = shader_handle.pDrvPrivate;
    const unsigned slot = vertex ? 0 : 1;
    printf("%s native status=0x%08lx\n", vertex ? "VS" : "PS", (unsigned long)shader->native_status);
    assert(shader->native_status == S_OK && shader->program.code && shader->program.code_bytes);
    assert(shader->program.sm == 89 && shader->program.stage == (unsigned)vertex);
    const uint8_t *image = msaa_program_images[slot];
    assert(image && !memcmp(image, shader->program.sph, sizeof(shader->program.sph)));
    assert(!memcmp(image + 128, shader->program.code, shader->program.code_bytes));
    return shader_handle;
}

static void check_depth_contents(UINT scale, UINT step)
{
    const UINT words = depth_desc.allocation_bytes / 4;
    const UINT stride = depth_desc.pitch / 4;
    for (UINT i = 0; i < words; ++i) {
        BOOL covered = i % stride < depth_desc.width * scale &&
                       i / stride < depth_desc.height * scale;
        UINT expected = 0x81434567u ^ i;
        if (covered) {
            if (step == 1) expected = (expected & 0xff000000u) | 0xbfffffu;
            if (step == 2) expected = 0x69bfffffu;
            if (step == 3) expected = 0x69ffffffu;
            if (step == 4) expected = 0x53000000u;
        }
        assert(depth_samples[i] == expected);
    }
}

static void run_depth_clears(D3D10DDI_DEVICEFUNCS *funcs, D3D10DDI_HDEVICE handle,
    D3D10DDI_HDEPTHSTENCILVIEW dsv, UINT scale, BOOL reject_before_destroy)
{
    osvgpu_umd_device *device = handle.pDrvPrivate;
    const UINT before = depth_clear_count;
    const UINT words = depth_desc.allocation_bytes / 4;
    depth_samples = malloc(depth_desc.allocation_bytes);
    assert(depth_samples);
    for (UINT i = 0; i < words; ++i) depth_samples[i] = 0x81434567u ^ i;
    depth_waits = 0;
    depth_fail_wait = TRUE;
    funcs->pfnClearDepthStencilView(handle, dsv, D3D10_DDI_CLEAR_DEPTH, 2.0f, 0);
    assert(FAILED(device->last_error) && !depth_waits && depth_clear_count == before);
    funcs->pfnClearDepthStencilView(handle, dsv, D3D10_DDI_CLEAR_DEPTH, 0.75f, 0x53);
    assert(FAILED(device->last_error) && depth_waits == 1 && !device->render_pending);
    check_depth_contents(scale, 0);
    depth_fail_render = TRUE;
    funcs->pfnClearDepthStencilView(handle, dsv, D3D10_DDI_CLEAR_DEPTH, 0.75f, 0x53);
    assert(FAILED(device->last_error) && depth_waits == 2 && device->render_pending &&
        depth_retry_pending && depth_clear_count == before);
    check_depth_contents(scale, 0);
    if (scale == 1) {
        osvgpu_umd_resource unrelated = {0};
        const D3D10DDI_HRESOURCE unrelated_handle = {&unrelated};
        const D3D10DDI_MIPINFO buffer_size = {.TexelWidth = 32};
        const D3D10DDIARG_CREATERESOURCE buffer = {
            .ResourceDimension = D3D10DDIRESOURCE_BUFFER, .pMipInfoList = &buffer_size,
            .Usage = D3D10_DDI_USAGE_DEFAULT, .BindFlags = D3D10_DDI_BIND_VERTEX_BUFFER,
            .MipLevels = 1, .ArraySize = 1, .SampleDesc = {1, 0},
        };
        funcs->pfnCreateResource(handle, &buffer, unrelated_handle, (D3D10DDI_HRTRESOURCE){(HANDLE)9});
        assert(unrelated.allocated && unrelated_buffer_live);
        funcs->pfnDestroyResource(handle, unrelated_handle);
        assert(!unrelated_buffer_live && device->render_pending);
    }
    /* Flush retries the same pending depth-only command. */
    funcs->pfnFlush(handle);
    assert(device->last_error == S_OK && !device->render_pending && !depth_retry_pending &&
        depth_clear_count == before + 1);
    check_depth_contents(scale, 1);
    funcs->pfnClearDepthStencilView(handle, dsv, D3D10_DDI_CLEAR_STENCIL, 0.25f, 0x69);
    assert(device->last_error == S_OK && depth_clear_count == before + 2);
    check_depth_contents(scale, 2);
    /* Exact first BasicHLSL11 depth clear, after seeding stencil. */
    funcs->pfnClearDepthStencilView(handle, dsv, D3D10_DDI_CLEAR_DEPTH, 1.0f, 0);
    assert(device->last_error == S_OK && depth_clear_count == before + 3);
    check_depth_contents(scale, 3);
    funcs->pfnClearDepthStencilView(handle, dsv, D3D10_DDI_CLEAR_DEPTH |
        D3D10_DDI_CLEAR_STENCIL, 0.0f, 0x53);
    assert(device->last_error == S_OK && depth_clear_count == before + 4);
    check_depth_contents(scale, 4);
    if (reject_before_destroy) {
        depth_fail_render = TRUE;
        funcs->pfnClearDepthStencilView(handle, dsv, D3D10_DDI_CLEAR_DEPTH, 1.0f, 0);
        assert(FAILED(device->last_error) && device->render_pending &&
            depth_retry_pending && depth_clear_count == before + 4);
        check_depth_contents(scale, 4);
    }
    free(depth_samples);
    depth_samples = NULL;
}

/* The public TEXTURE2DMS DSV is translated to the single-subresource
 * TEXTURE2D shape in the 10.x DDI. */
static void check_stock_depth(D3D10DDI_DEVICEFUNCS *funcs, D3D10DDI_HDEVICE handle,
    D3D10DDI_HRENDERTARGETVIEW existing_rtv)
{
    osvgpu_umd_device *device = handle.pDrvPrivate;
    D3D10DDI_MIPINFO mip = {800, 600, 1, 800, 600, 1};
    D3D10DDIARG_CREATERESOURCE args = {
        .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D, .pMipInfoList = &mip,
        .Usage = D3D10_DDI_USAGE_DEFAULT, .BindFlags = D3D10_DDI_BIND_DEPTH_STENCIL,
        .Format = DXGI_FORMAT_D24_UNORM_S8_UINT, .MipLevels = 1, .ArraySize = 1,
        .SampleDesc = {4, 0},
    };
    osvgpu_umd_resource resource = {0};
    osvgpu_umd_dsv view = {0};
    const D3D10DDI_HRESOURCE res = {&resource};
    const D3D10DDI_HRTRESOURCE runtime = {(HANDLE)8};
    const D3D10DDI_HDEPTHSTENCILVIEW dsv = {&view}, no_depth = {0};
    const D3D10DDIARG_CREATERESOURCE invalid[] = {
        {.SampleDesc = {0, 0}}, {.SampleDesc = {2, 0}}, {.SampleDesc = {8, 0}},
        {.SampleDesc = {4, 1}},
    };
    for (UINT i = 0; i <= 32; ++i) {
        UINT quality = UINT_MAX;
        funcs->pfnCheckMultisampleQualityLevels(handle, args.Format, i, &quality);
        assert(quality == (i == 1 ? 1u : 0u));
    }
    UINT support = UINT_MAX;
    funcs->pfnCheckFormatSupport(handle, args.Format, &support);
    assert(!(support & (D3D10_DDI_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET |
                        D3D10_DDI_FORMAT_SUPPORT_MULTISAMPLE_LOAD)));
    for (UINT i = 0; i < ARRAYSIZE(invalid) + 3; ++i) {
        D3D10DDIARG_CREATERESOURCE bad = args;
        if (i < ARRAYSIZE(invalid)) bad.SampleDesc = invalid[i].SampleDesc;
        else if (i == ARRAYSIZE(invalid)) bad.MipLevels = 2;
        else if (i == ARRAYSIZE(invalid) + 1) bad.ArraySize = 2;
        else bad.BindFlags |= D3D10_DDI_BIND_SHADER_RESOURCE;
        assert(funcs->pfnCalcPrivateResourceSize(handle, &bad) == (SIZE_T)-1);
        funcs->pfnCreateResource(handle, &bad, res, runtime);
        assert(!resource.allocated && !stock_depth_allocations);
    }

    for (UINT fixture = 0; fixture < 3; ++fixture) {
        const UINT samples = fixture ? 4 : 1;
        if (fixture == 2) mip = (D3D10DDI_MIPINFO){9, 5, 1, 9, 5, 1};
        args.SampleDesc.Count = samples;
        D3D10DDIARG_CREATEDEPTHSTENCILVIEW desc = {
            .hDrvResource = res, .Format = args.Format,
            .ResourceDimension = args.ResourceDimension, .Tex2D.ArraySize = 1,
        };
        assert(funcs->pfnCalcPrivateDepthStencilViewSize(handle, &desc) == (SIZE_T)-1);
        assert(funcs->pfnCalcPrivateResourceSize(handle, &args) == sizeof(resource));
        funcs->pfnCreateResource(handle, &args, res, runtime);
        assert(resource.allocated && stock_depth_allocations == fixture + 1);
        assert(funcs->pfnCalcPrivateDepthStencilViewSize(handle, &desc) == sizeof(view));
        for (UINT i = 0; i < 4; ++i) {
            D3D10DDIARG_CREATEDEPTHSTENCILVIEW bad = desc;
            if (i == 0) bad.Format = DXGI_FORMAT_D32_FLOAT;
            if (i == 1) bad.Tex2D.MipSlice = 1;
            if (i == 2) bad.Tex2D.FirstArraySlice = 1;
            if (i == 3) bad.Tex2D.ArraySize = 2;
            assert(funcs->pfnCalcPrivateDepthStencilViewSize(handle, &bad) == (SIZE_T)-1);
        }
        funcs->pfnCreateDepthStencilView(handle, &desc, dsv, (D3D10DDI_HRTDEPTHSTENCILVIEW){0});
        assert(view.resource == &resource);
        if (samples == 4) {
            const unsigned draws = msaa_draws;
            for (UINT count = 0; count <= 1; ++count) {
                funcs->pfnSetRenderTargets(handle, &existing_rtv, count, 1 - count, dsv);
                assert(FAILED(device->last_error) && !device->depth_view &&
                    device->render_target_count == 1 &&
                    device->render_targets[0] == existing_rtv.pDrvPrivate);
                device->last_error = S_OK;
                funcs->pfnDraw(handle, 3, 0);
                assert(FAILED(device->last_error) && msaa_draws == draws && !device->render_pending);
            }
            funcs->pfnSetRenderTargets(handle, &existing_rtv, 1, 0, no_depth);
            funcs->pfnDraw(handle, 3, 0);
            assert(msaa_draws == draws + 1 && device->last_error == S_OK);
        }
        const BOOL reject_before_destroy = fixture != 1;
        run_depth_clears(funcs, handle, dsv, samples == 4 ? 2 : 1, reject_before_destroy);
        const UINT render_calls = depth_render_calls;
        funcs->pfnDestroyDepthStencilView(handle, dsv);
        assert(device->render_pending == reject_before_destroy);
        funcs->pfnDestroyResource(handle, res);
        assert(!live_depth_allocation && stock_depth_deallocations == stock_depth_allocations &&
            depth_residency_refs == depth_evictions && depth_evictions == stock_depth_allocations);
        funcs->pfnFlush(handle);
        funcs->pfnFlush(handle);
        assert(!device->render_pending && depth_render_calls == render_calls);
        if (reject_before_destroy) {
            assert(!device->pending_command_bytes && !device->pending_allocations &&
                depth_retry_pending);
            depth_retry_pending = FALSE;
        }
    }
    puts("D24S8: stock and padded clear contents, live retry, destroy cancellation and balanced ownership passed");
}

/* Run against the stock DLL's negotiated device table. The render callback
 * inspects a real UMD submission with fixture program allocations. */
static void test_release_rgba8_samples(D3D10DDI_DEVICEFUNCS *funcs,
    D3D10DDI_HDEVICE handle, D3D10DDIARG_CREATERESOURCE args)
{
    const DXGI_FORMAT formats[] = {
        DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,
    };
    assert(!funcs->pfnResourceResolveSubresource);
    for (unsigned i = 0; i < ARRAYSIZE(formats); ++i) {
        args.Format = formats[i];
        for (UINT count = 0; count <= 32; ++count) {
            UINT levels = UINT_MAX;
            funcs->pfnCheckMultisampleQualityLevels(handle, args.Format, count, &levels);
            assert(levels == (count == 1 ? 1u : 0u));
            args.SampleDesc = (DXGI_SAMPLE_DESC){count, 0};
            assert(funcs->pfnCalcPrivateResourceSize(handle, &args) ==
                (count == 1 ? sizeof(msaa_source) : (SIZE_T)-1));
            if (count != 1)
                funcs->pfnCreateResource(handle, &args, (D3D10DDI_HRESOURCE){&msaa_source},
                    (D3D10DDI_HRTRESOURCE){(HANDLE)1});
        }
        args.SampleDesc = (DXGI_SAMPLE_DESC){1, 1};
        assert(funcs->pfnCalcPrivateResourceSize(handle, &args) == (SIZE_T)-1);
    }
    assert(!msaa_allocations && !msaa_source.allocated);
    args.Format = formats[0];
    args.SampleDesc = (DXGI_SAMPLE_DESC){1, 0};
    const D3D10DDI_HRESOURCE target = {&msaa_source};
    funcs->pfnCreateResource(handle, &args, target, (D3D10DDI_HRTRESOURCE){(HANDLE)1});
    assert(msaa_allocations == 1 && msaa_source.allocated);

    osvgpu_umd_rtv view;
    const D3D10DDI_HRENDERTARGETVIEW rtv = {&view};
    const D3D10DDIARG_CREATERENDERTARGETVIEW view_args = {
        .hDrvResource = target, .Format = args.Format,
        .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D, .Tex2D.ArraySize = 1,
    };
    funcs->pfnCreateRenderTargetView(handle, &view_args, rtv, (D3D10DDI_HRTRENDERTARGETVIEW){0});
    funcs->pfnSetRenderTargets(handle, &rtv, 1, 0, (D3D10DDI_HDEPTHSTENCILVIEW){0});

    osvgpu_umd_shader vs = {
        .magic = OSVGPU_SHADER_HANDLE_MAGIC, .device = handle.pDrvPrivate, .stage = OSVGPU_SHADER_VERTEX,
        .program_resource = {.allocated = TRUE, .resident = TRUE, .allocation = 503,
            .device = handle.pDrvPrivate},
        .program = {.code_bytes = 112, .gprs = 24},
    };
    osvgpu_umd_shader ps = vs;
    ps.stage = OSVGPU_SHADER_PIXEL;
    ps.program_resource.allocation = 504;
    ps.program.code_bytes = 256;
    funcs->pfnVsSetShader(handle, (D3D10DDI_HSHADER){&vs});
    funcs->pfnPsSetShader(handle, (D3D10DDI_HSHADER){&ps});
    funcs->pfnIaSetTopology(handle, D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    const D3D10_DDI_VIEWPORT viewport = {.Width = 9, .Height = 5, .MaxDepth = 1};
    funcs->pfnSetViewports(handle, 1, 0, &viewport);
    const D3D10DDI_HBLENDSTATE default_blend = {0};
    funcs->pfnSetBlendState(handle, default_blend, NULL, 2);
    funcs->pfnDraw(handle, 3, 0);
    assert(!msaa_draws);
    funcs->pfnSetBlendState(handle, default_blend, NULL, 1);
    funcs->pfnDraw(handle, 3, 0);
    assert(msaa_draws == 1 && ((osvgpu_umd_device *)handle.pDrvPrivate)->last_error == S_OK);
    check_stock_depth(funcs, handle, rtv);
    osvgpu_umd_device *device = handle.pDrvPrivate;
    FLOAT color[4] = {0.25f, 0.5f, 0.75f, 1.0f};
    funcs->pfnClearRenderTargetView(handle, rtv, color);
    assert(release_color_render_calls == 1 && device->last_error == S_OK && !device->render_pending);
    release_color_fail_render = TRUE;
    funcs->pfnClearRenderTargetView(handle, rtv, color);
    assert(release_color_render_calls == 2 && FAILED(device->last_error) && device->render_pending);
    funcs->pfnDestroyRenderTargetView(handle, rtv);
    funcs->pfnDestroyResource(handle, target);
    assert(msaa_deallocations == 1 && !msaa_resident);
    funcs->pfnFlush(handle);
    assert(release_color_render_calls == 2 && !device->render_pending &&
        !device->pending_command_bytes && !device->pending_allocations);
    puts("Ordinary RGBA8 clear: accepted after depth teardown, rejected clear canceled on destroy");
    puts("Stock RGBA8 DDI: 1x=1 quality level, counts 0 and 2..32=0, 1x draw and mask passed, no resolve");
}

static void check_msaa_attachments(D3D10DDI_DEVICEFUNCS *funcs,
    D3D10DDI_HDEVICE handle, D3D10DDIARG_CREATERESOURCE args,
    D3D10DDIARG_CREATERENDERTARGETVIEW rtv, D3D10DDI_HRENDERTARGETVIEW color,
    D3D10DDI_HRENDERTARGETVIEW single, osvgpu_umd_resource extra[4])
{
    osvgpu_umd_device *device = handle.pDrvPrivate;
    D3D10DDI_MIPINFO mip = *args.pMipInfoList;
    args.pMipInfoList = &mip;
    args.Format = DXGI_FORMAT_D32_FLOAT;
    args.BindFlags = D3D10_DDI_BIND_DEPTH_STENCIL;
    UINT quality = UINT_MAX;
    funcs->pfnCheckMultisampleQualityLevels(handle, args.Format, 4, &quality);
    assert(!quality);
    const D3D10DDI_HDEPTHSTENCILVIEW no_depth = {0};
    osvgpu_umd_dsv depth[2];
    for (UINT i = 0; i < ARRAYSIZE(depth); ++i) {
        const D3D10DDI_HRESOURCE resource = {&extra[i]};
        const D3D10DDI_HRTRESOURCE runtime = {(HANDLE)(ULONG_PTR)(4 + i)};
        args.SampleDesc.Count = 4;
        assert(funcs->pfnCalcPrivateResourceSize(handle, &args) == (SIZE_T)-1);
        funcs->pfnCreateResource(handle, &args, resource, runtime);
        assert(!extra[i].allocated && msaa_allocations == 3 + i);
        args.SampleDesc.Count = 1;
        assert(funcs->pfnCalcPrivateResourceSize(handle, &args) == sizeof(extra[i]));
        funcs->pfnCreateResource(handle, &args, resource, runtime);
        const D3D10DDIARG_CREATEDEPTHSTENCILVIEW dsv = {
            .hDrvResource = resource, .Format = args.Format,
            .ResourceDimension = args.ResourceDimension, .Tex2D.ArraySize = 1,
        };
        const D3D10DDI_HDEPTHSTENCILVIEW depth_handle = {&depth[i]};
        funcs->pfnCreateDepthStencilView(handle, &dsv, depth_handle,
            (D3D10DDI_HRTDEPTHSTENCILVIEW){0});
        assert(depth[i].resource == &extra[i]);
        funcs->pfnSetRenderTargets(handle, &color, 1, 0, depth_handle);
        assert(FAILED(device->last_error) && !device->depth_view &&
            device->render_target_count == 1 && device->render_targets[0] == color.pDrvPrivate);
        mip.TexelWidth = 8;
    }
    const D3D10DDI_HDEPTHSTENCILVIEW matching_depth = {&depth[0]};
    funcs->pfnSetRenderTargets(handle, &single, 1, 0, matching_depth);
    assert(device->depth_view == &depth[0] && device->render_targets[0] == single.pDrvPrivate);
    funcs->pfnSetRenderTargets(handle, &color, 1, 0, matching_depth);
    assert(FAILED(device->last_error) && device->depth_view == &depth[0] &&
        device->render_target_count == 1 && device->render_targets[0] == single.pDrvPrivate);

    args.Format = rtv.Format;
    args.BindFlags = D3D10_DDI_BIND_SHADER_RESOURCE;
    mip.TexelHeight = 4;
    const D3D10DDI_HRESOURCE wrong_dst = {&extra[2]};
    funcs->pfnCreateResource(handle, &args, wrong_dst, (D3D10DDI_HRTRESOURCE){(HANDLE)6});
    mip.TexelHeight = 5;
    args.BindFlags = D3D10_DDI_BIND_RENDER_TARGET;
    args.SampleDesc.Count = 4;
    const D3D10DDI_HRESOURCE wrong_color = {&extra[3]};
    funcs->pfnCreateResource(handle, &args, wrong_color, (D3D10DDI_HRTRESOURCE){(HANDLE)7});
    const D3D10DDI_HRESOURCE src = rtv.hDrvResource, dst = {&msaa_destination};
    const D3D10DDI_HRESOURCE pairs[][2] = {
        {wrong_dst, src}, {dst, wrong_color}, {dst, dst}, {wrong_color, src},
        {src, dst}, {dst, {&extra[0]}},
    };
    uint8_t saved[sizeof(msaa_mappings[1])];
    memcpy(saved, msaa_mappings[1], sizeof(saved));
    for (UINT i = 0; i < ARRAYSIZE(pairs); ++i) {
        funcs->pfnResourceResolveSubresource(handle, pairs[i][0], 0, pairs[i][1], 0, args.Format);
        assert(device->last_error == DXGI_ERROR_UNSUPPORTED && msaa_locks == 2 &&
            msaa_unlocks == 1 && !memcmp(saved, msaa_mappings[1], sizeof(saved)));
    }

    osvgpu_umd_rtv wrong_view;
    const D3D10DDI_HRENDERTARGETVIEW wrong_rtv = {&wrong_view};
    rtv.hDrvResource = wrong_color;
    funcs->pfnCreateRenderTargetView(handle, &rtv, wrong_rtv, (D3D10DDI_HRTRENDERTARGETVIEW){0});
    assert(wrong_view.resource == &extra[3]);
    const D3D10DDI_HRENDERTARGETVIEW trailing[] = {color, {0}, {0}};
    funcs->pfnSetRenderTargets(handle, trailing, ARRAYSIZE(trailing), 0, no_depth);
    assert(device->render_target_count == 1 && device->render_targets[0] == color.pDrvPrivate &&
        !device->render_targets[1] && !device->render_targets[2] && !device->depth_view);
    const D3D10DDI_HRENDERTARGETVIEW rejected[][3] = {
        {color, single, {0}}, {single, color, {0}}, {color, {0}, wrong_rtv},
        {{0}, color, {0}},
    };
    for (UINT i = 0; i < ARRAYSIZE(rejected); ++i) {
        funcs->pfnSetRenderTargets(handle, rejected[i], ARRAYSIZE(rejected[i]), 0, no_depth);
        assert(FAILED(device->last_error) && device->render_target_count == 1 &&
            device->render_targets[0] == color.pDrvPrivate &&
            !device->render_targets[1] && !device->render_targets[2] && !device->depth_view);
    }
    assert(!msaa_draws);
    funcs->pfnDestroyRenderTargetView(handle, wrong_rtv);
    for (UINT i = 0; i < ARRAYSIZE(depth); ++i)
        funcs->pfnDestroyDepthStencilView(handle, (D3D10DDI_HDEPTHSTENCILVIEW){&depth[i]});
    printf("%s 4x attachment matrix: allocation, atomic bind rejection and resolve admission PASS\n",
        msaa_format_name());
}

static struct osvgpu_wddm_indexed_draw large_msaa_command;
static D3DDDI_ALLOCATIONLIST large_msaa_refs[6];
static unsigned large_msaa_draws;

static HRESULT APIENTRY render_large_msaa_draw(HANDLE handle, D3DDDICB_RENDER *args)
{
    const struct osvgpu_wddm_indexed_draw *packet = &large_msaa_command;
    const struct osvgpu_wddm_draw *draw = &packet->draw;
    assert(handle == (HANDLE)2 && args->hContext == (HANDLE)3);
    assert(args->CommandLength == sizeof(*packet) && args->NumAllocations == 6);
    assert(draw->operation == OSVGPU_WDDM_COMMAND_INDEXED_DRAW &&
        draw->target == 0 && draw->vs == 1 && draw->ps == 2 &&
        (draw->depth_control & OSVGPU_DRAW_DEPTH_INDEX_MASK) == 4 &&
        draw->cbufs[0][0].allocation == 4 && packet->index_allocation == 5);
    assert(large_msaa_refs[0].hAllocation ==
        (srgb_target_fixture ? SRGB_TARGET_ALLOCATION : 501) && large_msaa_refs[0].WriteOperation &&
        large_msaa_refs[3].hAllocation == live_depth_allocation &&
        large_msaa_refs[4].hAllocation == 525 && !large_msaa_refs[4].WriteOperation &&
        large_msaa_refs[5].hAllocation == 526 && !large_msaa_refs[5].WriteOperation);
    const struct osvgpu_draw_allocation alloc[] = {
        {0x100000, 4096, OSVGPU_UMD_RESOURCE_RGBA8_4X, 9, 5, 128,
            srgb_target_fixture ? DXGI_FORMAT_R8G8B8A8_UNORM : msaa_format},
        {0x110000, 4096, OSVGPU_UMD_RESOURCE_BUFFER, 1024, 1, 1024, 0},
        {0x120000, 4096, OSVGPU_UMD_RESOURCE_BUFFER, 1024, 1, 1024, 0},
        {0x130000, depth_desc.allocation_bytes, depth_desc.flags, 9, 5,
            depth_desc.pitch, depth_desc.format},
        {0x140000, 4096, OSVGPU_UMD_RESOURCE_BUFFER, 256, 1, 256, 0},
        {0x150000, 4096, OSVGPU_UMD_RESOURCE_BUFFER, 64, 1, 64, 0},
    };
    struct osvgpu_texture_pools pools;
    uint32_t push[OSVGPU_C997_4X_DRAW_MAX_DWORDS];
    size_t words = 0;
    assert(!osvgpu_indexed_draw_prepare(packet, sizeof(*packet), alloc, ARRAYSIZE(alloc),
        0x200000, &pools, push, ARRAYSIZE(push), &words, NULL));
    assert(words == 771u + 4u * large_msaa_draws);
    ++large_msaa_draws;
    return S_OK;
}

/* Exercise submission of indexed 4x draws that exceeded the old 768-word
 * encoder limit. The RenderCb mock encodes the packet without drawing pixels. */
static void check_large_4x_draw(D3D10DDI_DEVICEFUNCS *funcs, D3D10DDI_HDEVICE handle)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    osvgpu_umd_shader *ps = device->shaders[0], *vs = device->shaders[1];
    const uint32_t ps_mask = ps->program.cb_mask, vs_mask = vs->program.cb_mask;
    osvgpu_umd_resource constants = {.device = device, .allocated = TRUE, .resident = TRUE,
        .allocation = 525, .bind_flags = D3D10_DDI_BIND_CONSTANT_BUFFER,
        .desc = {.width = 256, .flags = OSVGPU_UMD_RESOURCE_BUFFER}};
    osvgpu_umd_resource indices = {.device = device, .allocated = TRUE, .resident = TRUE,
        .allocation = 526, .bind_flags = D3D10_DDI_BIND_INDEX_BUFFER,
        .desc = {.width = 64, .flags = OSVGPU_UMD_RESOURCE_BUFFER}};
    osvgpu_umd_resource *bound[2][14];
    for (UINT stage = 0; stage < 2; ++stage)
        for (UINT slot = 0; slot < 14; ++slot) {
            bound[stage][slot] = device->constant_buffers[stage][slot];
            device->constant_buffers[stage][slot] = &constants;
        }
    osvgpu_umd_resource *const index_buffer = device->index_buffer;
    const DXGI_FORMAT index_format = device->index_format;
    const UINT index_offset = device->index_offset;
    device->index_buffer = &indices;
    device->index_format = DXGI_FORMAT_R16_UINT;
    device->index_offset = 0;
    osvgpu_umd_raster *const raster_state = device->raster_state;
    osvgpu_umd_raster biased = {0};
    biased.desc.FillMode = D3D10_DDI_FILL_SOLID;
    biased.desc.CullMode = D3D10_DDI_CULL_NONE;
    biased.desc.DepthBias = 1;
    device->raster_state = &biased;
    funcs->pfnSetBlendState(handle, (D3D10DDI_HBLENDSTATE){0}, NULL, 0x5);
    const D3DDDI_DEVICECALLBACKS *saved_callbacks = device->callbacks;
    D3DDDI_DEVICECALLBACKS callbacks = *saved_callbacks;
    callbacks.pfnRenderCb = render_large_msaa_draw;
    void *saved_command = device->command_buffer;
    const UINT saved_command_size = device->command_buffer_size;
    D3DDDI_ALLOCATIONLIST *saved_list = device->allocation_list;
    const UINT saved_list_size = device->allocation_list_size;
    device->callbacks = &callbacks;
    device->command_buffer = &large_msaa_command;
    device->command_buffer_size = sizeof(large_msaa_command);
    device->allocation_list = large_msaa_refs;
    device->allocation_list_size = ARRAYSIZE(large_msaa_refs);
    large_msaa_draws = 0;
    for (UINT buffers = 27; buffers <= 28; ++buffers) {
        vs->program.cb_mask = 0x3fffu;
        ps->program.cb_mask = (1u << (buffers - 14)) - 1u;
        const UINT refused = device->refused_draws;
        funcs->pfnDrawIndexed(handle, 3, 0, 0);
        assert(device->refused_draws == refused &&
            device->last_error == S_OK && !device->render_pending &&
            large_msaa_draws == buffers - 26u);
    }
    device->callbacks = saved_callbacks;
    device->command_buffer = saved_command;
    device->command_buffer_size = saved_command_size;
    device->allocation_list = saved_list;
    device->allocation_list_size = saved_list_size;
    funcs->pfnSetBlendState(handle, (D3D10DDI_HBLENDSTATE){0}, NULL, UINT_MAX);
    device->raster_state = raster_state;
    device->index_buffer = index_buffer;
    device->index_format = index_format;
    device->index_offset = index_offset;
    for (UINT stage = 0; stage < 2; ++stage)
        for (UINT slot = 0; slot < 14; ++slot)
            device->constant_buffers[stage][slot] = bound[stage][slot];
    vs->program.cb_mask = vs_mask;
    ps->program.cb_mask = ps_mask;
}

/* Compare the complete sample backing, including the bytes outside the view. */
static void check_bgra8_depth_samples(unsigned written_mask)
{
    uint8_t expected[sizeof(msaa_mappings[0])];
    const uint8_t bgra[] = {191, 128, 64, 64};
    memset(expected, 0xcd, sizeof(expected));
    for (unsigned y = 0; y < 5; ++y)
        for (unsigned x = 0; x <= 4; ++x)
            for (unsigned sample = 0; sample < 4; ++sample)
                if ((written_mask & (1u << sample)) && (x < 4 || !(sample & 1)))
                    memcpy(expected + fixture_msaa_offset(x, y, sample), bgra, sizeof(bgra));
    assert(!memcmp(msaa_mappings[0], expected, sizeof(expected)));
}

static void check_bgra8_depth_resolve(void)
{
    const uint8_t full[] = {191, 128, 64, 64};
    const uint8_t edge[] = {198, 167, 135, 135};
    for (unsigned i = 0; i < sizeof(msaa_mappings[1]); ++i) {
        const unsigned y = i / OSVGPU_UMD_ROW_ALIGNMENT;
        const unsigned x = (i % OSVGPU_UMD_ROW_ALIGNMENT) / 4;
        const uint8_t expected = y >= 5 || x > 4 ? 0xcd :
            (x == 4 ? edge : full)[i % 4];
        assert(msaa_mappings[1][i] == expected);
    }
    puts("BGRA8 4x + D24S8: modeled sample and resolved color bytes and padding PASS");
}

static void test_paired_depth_msaa(D3D10DDI_DEVICEFUNCS *funcs, D3D10DDI_HDEVICE handle,
    D3D10DDI_HRENDERTARGETVIEW color, D3D10DDI_HRENDERTARGETVIEW single)
{
    osvgpu_umd_device *device = handle.pDrvPrivate;
    const D3D10DDI_MIPINFO mip = {9, 5, 1, 9, 5, 1};
    const D3D10DDIARG_CREATERESOURCE args = {
        .pMipInfoList = &mip, .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D,
        .Usage = D3D10_DDI_USAGE_DEFAULT, .BindFlags = D3D10_DDI_BIND_DEPTH_STENCIL,
        .Format = DXGI_FORMAT_D24_UNORM_S8_UINT, .MipLevels = 1, .ArraySize = 1,
        .SampleDesc = {4, 0},
    };
    osvgpu_umd_resource resource = {0};
    osvgpu_umd_dsv view = {0};
    const D3D10DDI_HRESOURCE zs = {&resource};
    const D3D10DDI_HDEPTHSTENCILVIEW dsv = {&view}, no_depth = {0};
    const D3D10DDIARG_CREATEDEPTHSTENCILVIEW desc = {
        .hDrvResource = zs, .Format = args.Format, .ResourceDimension = args.ResourceDimension,
        .Tex2D.ArraySize = 1,
    };
    const BOOL check_bgra = !srgb_target_fixture && msaa_format == DXGI_FORMAT_B8G8R8A8_UNORM;
    if (check_bgra) memset(msaa_mappings[0], 0xcd, sizeof(msaa_mappings[0]));
    depth_draw_fixture = TRUE;
    funcs->pfnCreateResource(handle, &args, zs, (D3D10DDI_HRTRESOURCE){(HANDLE)8});
    assert(resource.allocated);
    funcs->pfnCreateDepthStencilView(handle, &desc, dsv, (D3D10DDI_HRTDEPTHSTENCILVIEW){0});
    assert(view.resource == &resource);
    run_depth_clears(funcs, handle, dsv, 2, FALSE);
    depth_samples = malloc(depth_desc.allocation_bytes);
    assert(depth_samples);
    for (UINT i = 0; i < depth_desc.allocation_bytes / 4; ++i) depth_samples[i] = 0x53ffffffu;
    funcs->pfnSetBlendState(handle, (D3D10DDI_HBLENDSTATE){0}, NULL, UINT_MAX);
    depth_draws = 0;
    if (!srgb_target_fixture) {
        const D3D10DDI_HDEPTHSTENCILVIEW unregistered_dsv = {(void *)(uintptr_t)1};
        const D3D10DDI_HRENDERTARGETVIEW unregistered_rtv = {(void *)(uintptr_t)1};
        funcs->pfnSetRenderTargets(handle, &color, 1, 0, no_depth);
        msaa_expected_mask = 15;
        const UINT color_draws = msaa_draws;
        funcs->pfnSetRenderTargets(handle, &color, 1, 0, unregistered_dsv);
        assert(FAILED(device->last_error) && !device->depth_view &&
            device->render_target_count == 1 && device->render_targets[0] == color.pDrvPrivate);
        funcs->pfnDraw(handle, 3, 0);
        assert(msaa_draws == color_draws && !device->render_pending);
        assert(device->depth_4x_bind_rejected);
        funcs->pfnSetRenderTargets(handle, &color, 1, 0, no_depth);
        funcs->pfnDraw(handle, 3, 0);
        assert(msaa_draws == color_draws + 1 && device->last_error == S_OK);

        funcs->pfnSetRenderTargets(handle, &color, 1, 0, dsv);
        assert(device->depth_view == &view && !device->depth_4x_bind_rejected);
        const D3D10DDI_HRENDERTARGETVIEW *const invalid_views[] = {
            &unregistered_rtv, NULL, &color
        };
        const UINT invalid_counts[] = {1, 1, 9};
        for (UINT i = 0; i < ARRAYSIZE(invalid_views); ++i) {
            funcs->pfnSetRenderTargets(handle, invalid_views[i], invalid_counts[i], 0,
                i == 2 ? no_depth : dsv);
            assert(FAILED(device->last_error) && device->depth_4x_bind_rejected &&
                device->depth_view == &view && device->render_target_count == 1 &&
                device->render_targets[0] == color.pDrvPrivate);
            funcs->pfnDraw(handle, 3, 0);
            assert(!depth_draws && msaa_draws == color_draws + 1 && !device->render_pending);
            funcs->pfnSetRenderTargets(handle, &color, 1, 0, dsv);
            assert(!device->depth_4x_bind_rejected);
        }
        funcs->pfnSetRenderTargets(handle, &single, 1, 0, dsv);
        assert(device->depth_view == &view && device->render_targets[0] == color.pDrvPrivate &&
            device->depth_4x_bind_rejected && FAILED(device->last_error));
        funcs->pfnDraw(handle, 3, 0);
        assert(!depth_draws && !device->render_pending);
    } else {
        funcs->pfnSetRenderTargets(handle, &color, 1, 0, no_depth);
        funcs->pfnDraw(handle, 3, 0);
        assert(depth_draws == 1 && depth_draw_hits == 90);
        depth_draws = 0;
        memset(srgb_target_samples, 0xcd, sizeof(srgb_target_samples));
    }
    funcs->pfnSetRenderTargets(handle, &color, 1, 0, dsv);
    funcs->pfnClearDepthStencilView(handle, dsv, D3D10_DDI_CLEAR_DEPTH, 0.0f, 0);
    funcs->pfnDraw(handle, 3, 0);
    assert(depth_draws == 1 && !depth_draw_hits && device->last_error == S_OK);
    if (check_bgra) check_bgra8_depth_samples(0);

    const D3D10_DDI_DEPTH_STENCIL_DESC read_only = {
        .DepthEnable = TRUE, .DepthFunc = D3D10_DDI_COMPARISON_LESS,
        .DepthWriteMask = D3D10_DDI_DEPTH_WRITE_MASK_ZERO,
    };
    osvgpu_umd_depth depth_state;
    const D3D10DDI_HDEPTHSTENCILSTATE state = {&depth_state};
    funcs->pfnCreateDepthStencilState(handle, &read_only, state, (D3D10DDI_HRTDEPTHSTENCILSTATE){0});
    funcs->pfnSetDepthStencilState(handle, state, 0);
    funcs->pfnClearDepthStencilView(handle, dsv, D3D10_DDI_CLEAR_DEPTH, 1.0f, 0);
    for (UINT sample = 0; sample < 4; ++sample) {
        funcs->pfnSetBlendState(handle, (D3D10DDI_HBLENDSTATE){0}, NULL, 1u << sample);
        funcs->pfnDraw(handle, 3, 0);
        assert(depth_draws == 2 + sample && depth_draw_hits == (sample & 1 ? 20u : 25u));
        if (check_bgra) check_bgra8_depth_samples((2u << sample) - 1);
        if (srgb_target_fixture) {
            const uint8_t encoded[] = {137, 188, 225, 64};
            const uint8_t untouched[] = {0xcd, 0xcd, 0xcd, 0xcd};
            for (UINT y = 0; y < 5; ++y)
                for (UINT x = 0; x < 9; ++x)
                    for (UINT i = 0; i < 4; ++i) {
                        const BOOL written = i <= sample && (x < 4 || (x == 4 && !(i & 1)));
                        assert(!memcmp(srgb_target_samples[y][x][i],
                            written ? encoded : untouched, sizeof(encoded)));
                    }
        }
    }
    funcs->pfnSetBlendState(handle, (D3D10DDI_HBLENDSTATE){0}, NULL, 0);
    funcs->pfnDraw(handle, 3, 0);
    assert(depth_draws == 5 && !device->render_pending);
    funcs->pfnSetDepthStencilState(handle, (D3D10DDI_HDEPTHSTENCILSTATE){0}, 0);
    funcs->pfnDestroyDepthStencilState(handle, state);
    funcs->pfnSetBlendState(handle, (D3D10DDI_HBLENDSTATE){0}, NULL, UINT_MAX);
    funcs->pfnDraw(handle, 3, 0);
    assert(depth_draws == 6 && depth_draw_hits == 90);
    funcs->pfnDraw(handle, 3, 0);
    assert(depth_draws == 7 && !depth_draw_hits);
    for (UINT i = 0; i < depth_desc.allocation_bytes / 4; ++i)
        assert(depth_samples[i] >> 24 == 0x53);
    /* Card #227, the probe's stencil case: REPLACE 1 on samples 0 and 1, then
     * EQUAL 0 takes only the other two. Depth values stay as cleared. */
    D3D10_DDI_DEPTH_STENCIL_DESC stencil = {
        .DepthEnable = FALSE, .DepthFunc = D3D10_DDI_COMPARISON_ALWAYS,
        .StencilEnable = TRUE, .StencilReadMask = 0xff, .StencilWriteMask = 0xff,
        .FrontFace = {D3D10_DDI_STENCIL_OP_KEEP, D3D10_DDI_STENCIL_OP_KEEP,
            D3D10_DDI_STENCIL_OP_REPLACE, D3D10_DDI_COMPARISON_ALWAYS},
    };
    stencil.BackFace = stencil.FrontFace;
    osvgpu_umd_depth write_state, equal_state;
    const D3D10DDI_HDEPTHSTENCILSTATE write_handle = {&write_state};
    const D3D10DDI_HDEPTHSTENCILSTATE equal_handle = {&equal_state};
    funcs->pfnCreateDepthStencilState(handle, &stencil, write_handle,
        (D3D10DDI_HRTDEPTHSTENCILSTATE){0});
    stencil.FrontFace.StencilPassOp = D3D10_DDI_STENCIL_OP_KEEP;
    stencil.FrontFace.StencilFunc = D3D10_DDI_COMPARISON_EQUAL;
    stencil.BackFace = stencil.FrontFace;
    funcs->pfnCreateDepthStencilState(handle, &stencil, equal_handle,
        (D3D10DDI_HRTDEPTHSTENCILSTATE){0});
    funcs->pfnClearDepthStencilView(handle, dsv,
        D3D10_DDI_CLEAR_DEPTH | D3D10_DDI_CLEAR_STENCIL, 1.0f, 0);
    funcs->pfnSetDepthStencilState(handle, write_handle, 1);
    funcs->pfnSetBlendState(handle, (D3D10DDI_HBLENDSTATE){0}, NULL, 0x3);
    funcs->pfnDraw(handle, 3, 0);
    assert(depth_draws == 8 && depth_draw_hits == 45 && device->last_error == S_OK);
    funcs->pfnSetDepthStencilState(handle, equal_handle, 0);
    funcs->pfnSetBlendState(handle, (D3D10DDI_HBLENDSTATE){0}, NULL, UINT_MAX);
    funcs->pfnDraw(handle, 3, 0);
    assert(depth_draws == 9 && depth_draw_hits == 45 && device->last_error == S_OK);
    check_large_4x_draw(funcs, handle);
    for (UINT y = 0; y < 5; ++y)
        for (UINT x = 0; x < 9; ++x)
            for (UINT sample = 0; sample < 4; ++sample) {
                const uint32_t value =
                    depth_samples[(2 * y + sample / 2) * 32 + 2 * x + sample % 2];
                const BOOL covered = x < 4 || (x == 4 && !(sample & 1));
                assert(value >> 24 == (covered && sample < 2 ? 1u : 0u));
                assert((value & 0xffffffu) == 0xffffffu);
            }
    funcs->pfnSetDepthStencilState(handle, (D3D10DDI_HDEPTHSTENCILSTATE){0}, 0);
    funcs->pfnDestroyDepthStencilState(handle, write_handle);
    funcs->pfnDestroyDepthStencilState(handle, equal_handle);
    free(depth_samples);
    depth_samples = NULL;

    funcs->pfnSetRenderTargets(handle, &single, 1, 0, no_depth);
    const unsigned draws = msaa_draws;
    funcs->pfnDraw(handle, 3, 0);
    assert(device->last_error == S_OK && !device->depth_view && msaa_draws == draws + 1);
    funcs->pfnDestroyDepthStencilView(handle, dsv);
    funcs->pfnDestroyResource(handle, zs);
    assert(!live_depth_allocation && depth_evictions == depth_residency_refs &&
        stock_depth_allocations == stock_depth_deallocations);
    depth_draw_fixture = FALSE;
    funcs->pfnSetRenderTargets(handle, &color, 1, 0, no_depth);
    printf("%s 4x + D24S8: matching bind, fail-closed malformed handles and mismatch, LESS pass/fail, "
        "sample masks, depth writes, stencil per sample, large indexed draw submitted and 1x follow-up passed\n",
        srgb_target_fixture ? "RGBA8 sRGB" : msaa_format_name());
}

static void test_typed_srgb_draw(D3D10DDI_DEVICEFUNCS *funcs, D3D10DDI_HDEVICE handle,
    D3D10DDI_HRENDERTARGETVIEW single)
{
    const D3D10DDI_MIPINFO mip = {9, 5, 1, 9, 5, 1};
    const D3D10DDIARG_CREATERESOURCE args = {
        .pMipInfoList = &mip, .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D,
        .Usage = D3D10_DDI_USAGE_DEFAULT, .BindFlags = D3D10_DDI_BIND_RENDER_TARGET,
        .Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, .MipLevels = 1, .ArraySize = 1,
        .SampleDesc = {4, 0},
    };
    osvgpu_umd_resource color = {0};
    osvgpu_umd_rtv view = {0};
    const D3D10DDI_HRESOURCE resource = {&color};
    const D3D10DDI_HRENDERTARGETVIEW rtv = {&view};
    funcs->pfnCreateResource(handle, &args, resource, (D3D10DDI_HRTRESOURCE){(HANDLE)15});
    assert(color.allocated && srgb_target_live);
    const D3D10DDIARG_CREATERENDERTARGETVIEW desc = {
        .hDrvResource = resource, .Format = args.Format,
        .ResourceDimension = args.ResourceDimension, .Tex2D.ArraySize = 1,
    };
    assert(funcs->pfnCalcPrivateRenderTargetViewSize(handle, &desc) == sizeof(view));
    D3D10DDIARG_CREATERENDERTARGETVIEW incompatible = desc;
    incompatible.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    assert(funcs->pfnCalcPrivateRenderTargetViewSize(handle, &incompatible) == (SIZE_T)-1);
    funcs->pfnCreateRenderTargetView(handle, &desc, rtv, (D3D10DDI_HRTRENDERTARGETVIEW){0});
    assert(view.resource == &color && view.format == args.Format);

    srgb_target_fixture = TRUE;
    test_paired_depth_msaa(funcs, handle, rtv, single);
    funcs->pfnDestroyRenderTargetView(handle, rtv);
    funcs->pfnDestroyResource(handle, resource);
    assert(!srgb_target_live && !srgb_target_resident);
    srgb_target_fixture = FALSE;
    puts("Typed sRGB draw: C997 d6, modeled 137/188/225/64, four sample masks, paired depth and 1x recovery passed");
}

/* Independent one-GOB color address oracle. The seeded samples vary
 * across pixel, channel and sample, including at both GOB boundaries. */
static unsigned srgb_fixture_offset(unsigned x, unsigned y, unsigned columns)
{
    const unsigned tile = (y / 8) * columns + x / 16;
    return tile * 512 + ((x / 8) % 2) * 256 + ((y / 4) % 2) * 128 +
        ((x / 4) % 2) * 64 + (y % 4) * 16 + (x % 4) * 4;
}

static HRESULT APIENTRY present_srgb_1x(HANDLE runtime, DXGIDDICB_PRESENT *args)
{
    assert(runtime == (HANDLE)2 && args->hContext == (HANDLE)3 &&
        args->hSrcAllocation == 523 && !args->hDstAllocation &&
        srgb_present_resident && !srgb_locked);
    assert(!memcmp(srgb_maps[2], (const uint8_t[]){188,188,76,59}, 4));
    ++srgb_presents;
    return srgb_fail_present ? E_FAIL : S_OK;
}

static HRESULT APIENTRY unexpected_msaa_mode(HANDLE runtime, D3DDDICB_SETDISPLAYMODE *args)
{
    (void)runtime;
    (void)args;
    assert(!"MSAA backing reached the mode-set callback");
    return E_FAIL;
}

static void test_resolve_present_blt(const D3D10DDI_DEVICEFUNCS *funcs,
    D3D10DDI_HDEVICE handle, const DXGI_DDI_BASE_FUNCTIONS *dxgi,
    DXGI_DDI_ARG_BLT blt, const osvgpu_umd_resource *dst, const uint8_t expected[4096])
{
    const UINT attempts = srgb_lock_attempts, unlocks = srgb_unlocks;
    uint8_t original_source[4096];
    memcpy(original_source, srgb_maps[0], sizeof(original_source));
    memset(srgb_maps[2], 0xcd, sizeof(srgb_maps[2]));
    if (GetEnvironmentVariableA("OSVGPU_TEST_RESOLVE_BLT_BASELINE", NULL, 0)) {
        assert(dxgi->pfnBlt(&blt) == E_INVALIDARG && srgb_lock_attempts == attempts);
        memcpy(srgb_maps[2], expected, sizeof(srgb_maps[2]));
        puts("Reviewed Resolve|Present Blt rejected before any lock");
        return;
    }

    DXGI_DDI_ARG_BLT invalid[7];
    for (UINT i = 0; i < ARRAYSIZE(invalid); ++i) invalid[i] = blt;
    invalid[0].Flags.Present = FALSE;
    invalid[1].Flags.Stretch = TRUE;
    invalid[2].Flags.Value |= 0x10;
    invalid[3].Rotate = DXGI_DDI_MODE_ROTATION_ROTATE90;
    invalid[4].SrcSubresource = 1;
    invalid[5].DstSubresource = 1;
    invalid[6].DstLeft = 1;
    for (UINT i = 0; i < ARRAYSIZE(invalid); ++i)
        assert(dxgi->pfnBlt(&invalid[i]) == DXGI_ERROR_UNSUPPORTED);
    assert(srgb_lock_attempts == attempts && srgb_unlocks == unlocks);
    srgb_fail_read = TRUE;
    assert(dxgi->pfnBlt(&blt) == E_FAIL && srgb_lock_attempts == attempts + 1 &&
        srgb_unlocks == unlocks && !srgb_locked);
    srgb_fail_read = FALSE;
    srgb_fail_write = TRUE;
    assert(dxgi->pfnBlt(&blt) == E_FAIL && srgb_lock_attempts == attempts + 3 &&
        srgb_unlocks == unlocks + 1 && !srgb_locked);
    for (UINT i = 0; i < sizeof(srgb_maps[2]); ++i) assert(srgb_maps[2][i] == 0xcd);
    srgb_fail_write = FALSE;
    assert(dxgi->pfnBlt(&blt) == S_OK && srgb_lock_attempts == attempts + 5 &&
        srgb_unlocks == unlocks + 2 && !srgb_locked);
    assert(!memcmp(expected, srgb_maps[2], sizeof(srgb_maps[2])));

    /* Mock DXGI handing an opened BGRA UNORM allocation to the UMD. */
    osvgpu_umd_resource composition = {0};
    osvgpu_umd_resource_desc backing = dst->desc;
    backing.format = DXGI_FORMAT_B8G8R8A8_UNORM;
    D3DDDI_OPENALLOCATIONINFO allocation = {.hAllocation = 527,
        .pPrivateDriverData = &backing, .PrivateDriverDataSize = sizeof(backing)};
    const D3D10DDIARG_OPENRESOURCE open = {
        .NumAllocations = 1, .pOpenAllocationInfo = &allocation,
    };
    const D3D10DDI_HRESOURCE resource = {&composition};
    funcs->pfnOpenResource(handle, &open, resource, (D3D10DDI_HRTRESOURCE){(HANDLE)16});
    assert(composition.allocated && !composition.pixels && composition.allocation == 527);
    blt.hDstResource = (DXGI_DDI_HRESOURCE)(uintptr_t)&composition;
    assert(dxgi->pfnBlt(&blt) == DXGI_ERROR_UNSUPPORTED && srgb_lock_attempts == attempts + 5);
    blt.Flags.Convert = TRUE;
    assert(dxgi->pfnBlt(&blt) == S_OK && srgb_lock_attempts == attempts + 7 &&
        srgb_unlocks == unlocks + 3 && !srgb_locked);
    uint8_t expected_bgra[4096];
    memcpy(expected_bgra, expected, sizeof(expected_bgra));
    for (UINT y = 0; y < 5; ++y)
        for (UINT x = 0; x < 9; ++x) {
            const UINT offset = 256 * y + 4 * x;
            expected_bgra[offset] = expected[offset + 2];
            expected_bgra[offset + 2] = expected[offset];
        }
    assert(!memcmp(expected_bgra, srgb_maps[2], sizeof(expected_bgra)));
    assert(!memcmp(original_source, srgb_maps[0], sizeof(original_source)));
    funcs->pfnDestroyResource(handle, resource);
    assert(srgb_composition_closed && !composition.allocated);
    /* Restore RGBA through the real callback for the subsequent Present. */
    blt.hDstResource = (DXGI_DDI_HRESOURCE)(uintptr_t)dst;
    blt.Flags.Convert = FALSE;
    assert(dxgi->pfnBlt(&blt) == S_OK && !memcmp(expected, srgb_maps[2], sizeof(srgb_maps[2])));
    puts("Resolve|Present Blt: exact RGBA and encoded BGRA bytes, padding, rejection and lock retry passed");
}

static void test_private_srgb_resolve(const D3D10DDI_DEVICEFUNCS *funcs,
    D3D10DDI_HDEVICE handle, const DXGI_DDI_BASE_FUNCTIONS *dxgi, BOOL enabled)
{
    const DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    D3D10DDI_MIPINFO mip = {800, 600, 1, 800, 600, 1};
    D3D10DDIARG_CREATERESOURCE args = {
        .pMipInfoList = &mip, .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D,
        .Usage = D3D10_DDI_USAGE_DEFAULT, .BindFlags = D3D10_DDI_BIND_RENDER_TARGET,
        .Format = format, .MipLevels = 1, .ArraySize = 1, .SampleDesc = {4, 0},
    };
    DXGI_DDI_PRIMARY_DESC primary = {.Flags = DXGI_DDI_PRIMARY_OPTIONAL};
    args.pPrimaryDesc = &primary;
    args.BindFlags |= D3D10_DDI_BIND_PRESENT;
    args.MiscFlags = D3D10_DDI_RESOURCE_MISC_DISCARD_ON_PRESENT;
    UINT quality = UINT_MAX, support = UINT_MAX;
    funcs->pfnCheckMultisampleQualityLevels(handle, format, 4, &quality);
    funcs->pfnCheckFormatSupport(handle, format, &support);
    /* The sRGB view of the 4x colour format is answered like the UNORM one:
     * only where 4x is admitted, and never as a loadable surface. */
    assert(quality == (UINT)enabled &&
        !!(support & D3D10_DDI_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET) == !!enabled &&
        !(support & D3D10_DDI_FORMAT_SUPPORT_MULTISAMPLE_LOAD));
    osvgpu_umd_resource resources[3] = {0};
    const D3D10DDI_HRESOURCE source = {&resources[0]};
    const D3D10DDI_HRTRESOURCE stock = {(HANDLE)11};
    const UINT present_bind = args.BindFlags;
    for (UINT i = 0; i < 3; ++i) {
        primary.Flags = i == 0 ? 0 : i == 1 ? DXGI_DDI_PRIMARY_OPTIONAL | DXGI_DDI_PRIMARY_STEREO :
                                            DXGI_DDI_PRIMARY_OPTIONAL;
        primary.VidPnSourceId = i == 2 ? 1 : 0;
        assert(funcs->pfnCalcPrivateResourceSize(handle, &args) == (SIZE_T)-1);
        funcs->pfnCreateResource(handle, &args, source, stock);
        assert(!srgb_allocations && !resources[0].allocated && !primary.DriverFlags);
    }
    primary.Flags = DXGI_DDI_PRIMARY_OPTIONAL;
    primary.VidPnSourceId = 0;
    if (!enabled) {
        assert(funcs->pfnCalcPrivateResourceSize(handle, &args) == (SIZE_T)-1);
        funcs->pfnCreateResource(handle, &args, source, stock);
        assert(!srgb_allocations && !resources[0].allocated && !primary.DriverFlags);
        args.BindFlags = D3D10_DDI_BIND_RENDER_TARGET;
        args.pPrimaryDesc = NULL;
        args.MiscFlags = 0;
        assert(funcs->pfnCalcPrivateResourceSize(handle, &args) == (SIZE_T)-1);
        puts("Production 800x600 typed 4x: quality zero, presentable and offscreen allocation gated");
        return;
    }
    D3D10DDIARG_CREATERESOURCE invalid = args;
    invalid.BindFlags = D3D10_DDI_BIND_RENDER_TARGET;
    invalid.pPrimaryDesc = NULL;
    assert(funcs->pfnCalcPrivateResourceSize(handle, &invalid) == (SIZE_T)-1);
    invalid = args;
    invalid.MiscFlags |= D3D10_DDI_RESOURCE_MISC_SHARED;
    assert(funcs->pfnCalcPrivateResourceSize(handle, &invalid) == (SIZE_T)-1);
    const SIZE_T optional_size = funcs->pfnCalcPrivateResourceSize(handle, &args);
    if (optional_size == (SIZE_T)-1) {
        funcs->pfnCreateResource(handle, &args, source, stock);
        assert(!srgb_allocations && !resources[0].allocated && !primary.DriverFlags);
        puts("Predecessor optional 800x600 typed 4x DISCARD_ON_PRESENT rejected before AllocateCb");
    }
    assert(optional_size == sizeof(resources[0]));
    srgb_fail_allocate = TRUE;
    funcs->pfnCreateResource(handle, &args, source, stock);
    assert(!resources[0].allocated && !resources[0].pixels &&
        !srgb_allocations && !primary.DriverFlags);
    srgb_fail_allocate = FALSE;
    funcs->pfnCreateResource(handle, &args, source, stock);
    assert(resources[0].allocated && resources[0].presentable && resources[0].format == format &&
        (primary.DriverFlags & DXGI_DDI_PRIMARY_DRIVER_FLAG_NO_SCANOUT));
    const D3D10DDIARG_CREATERENDERTARGETVIEW rtv_desc = {
        .hDrvResource = source, .Format = format, .ResourceDimension = args.ResourceDimension,
        .Tex2D.ArraySize = 1,
    };
    osvgpu_umd_rtv render_view = {0};
    const D3D10DDI_HRENDERTARGETVIEW rtv = {&render_view};
    funcs->pfnCreateRenderTargetView(handle, &rtv_desc, rtv, (D3D10DDI_HRTRENDERTARGETVIEW){0});
    assert(render_view.resource == &resources[0] && render_view.format == format);
    funcs->pfnDestroyRenderTargetView(handle, rtv);
    funcs->pfnDestroyResource(handle, source);
    assert(srgb_deallocations == 1);
    mip = (D3D10DDI_MIPINFO){9, 5, 1, 9, 5, 1};
    args.pPrimaryDesc = NULL;
    args.BindFlags = present_bind;
    funcs->pfnCreateResource(handle, &args, source, (D3D10DDI_HRTRESOURCE){(HANDLE)12});
    assert(resources[0].allocated && resources[0].presentable && resources[0].format == format);
    const DXGI_DDI_HDEVICE dxgi_device = (DXGI_DDI_HDEVICE)(uintptr_t)handle.pDrvPrivate;
    const DXGI_DDI_HRESOURCE msaa = (DXGI_DDI_HRESOURCE)(uintptr_t)&resources[0];
    DXGI_DDI_ARG_PRESENT present = {.hDevice = dxgi_device, .hSurfaceToPresent = msaa};
    assert(dxgi->pfnPresent(&present) == E_INVALIDARG && !srgb_presents);
    DXGI_DDI_ARG_SETDISPLAYMODE mode = {.hDevice = dxgi_device, .hResource = msaa};
    assert(dxgi->pfnSetDisplayMode(&mode) == E_INVALIDARG);

    const uint8_t input[][4][4] = {
        {{0,255,16,4},{255,0,32,32},{0,255,64,64},{255,0,128,136}},
        {{16,2,240,20},{32,5,12,40},{64,9,110,60},{128,14,190,80}},
        {{9,200,1,255},{10,190,64,0},{11,180,128,33},{12,170,192,32}},
        {{128,64,32,255},{128,64,32,255},{128,64,32,255},{128,64,32,255}},
        {{0,4,8,12},{5,7,9,13},{2,6,10,14},{3,5,7,15}},
    };
    /* Independent Decimal EOTF/OETF oracle, archived with the replay.
     * The last pixel exercises exact midpoints on the linear toe. */
    const uint8_t result[][4] = {
        {188,188,76,59},{76,8,167,50},{11,185,123,80},{128,64,32,255},{3,6,9,14}
    };
    memset(srgb_maps, 0xcd, sizeof(srgb_maps));
    for (UINT y = 0; y < 5; ++y)
        for (UINT x = 0; x < 9; ++x)
            for (UINT s = 0; s < 4; ++s) {
                const UINT address = srgb_fixture_offset(2*x + s%2, 2*y + s/2, 2);
                memcpy(srgb_maps[0] + address, input[(x+2*y)%ARRAYSIZE(input)][(s+x+y)%4], 4);
            }

    osvgpu_umd_device *device = handle.pDrvPrivate;
    args.SampleDesc.Count = 1;
    args.MiscFlags = 0;
    for (UINT i = 1; i <= 2; ++i) {
        const D3D10DDI_HRESOURCE dst = {&resources[i]};
        args.BindFlags = i == 1 ? D3D10_DDI_BIND_RENDER_TARGET : D3D10_DDI_BIND_SHADER_RESOURCE;
        funcs->pfnCreateResource(handle, &args, dst, (D3D10DDI_HRTRESOURCE){(HANDLE)(uintptr_t)(12+i)});
        assert(resources[i].allocated && resources[i].format == format);
        if (i == 2) {
            const DXGI_DDI_HRESOURCE single = (DXGI_DDI_HRESOURCE)(uintptr_t)&resources[i];
            DXGI_DDI_ARG_BLT blt = {.hDevice = dxgi_device, .hSrcResource = msaa,
                .hDstResource = single, .DstRight = 9, .DstBottom = 5,
                .Rotate = DXGI_DDI_MODE_ROTATION_IDENTITY};
            assert(dxgi->pfnBlt(&blt) == E_INVALIDARG);
            DXGI_DDI_HRESOURCE ids[] = {msaa, single};
            DXGI_DDI_ARG_ROTATE_RESOURCE_IDENTITIES rotate = {
                .hDevice = dxgi_device, .Resources = ARRAYSIZE(ids), .pResources = ids};
            assert(dxgi->pfnRotateResourceIdentities(&rotate) == E_INVALIDARG);
            assert(resources[0].allocation == 521 && resources[i].allocation == 523);
            present.hSurfaceToPresent = single;
            present.hDstResource = msaa;
            assert(dxgi->pfnPresent(&present) == E_INVALIDARG && !srgb_presents);
            present.hDstResource = 0;
        }
        uint8_t expected[4096];
        memset(expected, 0xcd, sizeof(expected));
        for (UINT y = 0; y < 5; ++y)
            for (UINT x = 0; x < 9; ++x)
                memcpy(expected + (i == 1 ? srgb_fixture_offset(x, y, 1) : 256*y+4*x),
                    result[(x+2*y)%ARRAYSIZE(result)], 4);
        const UINT before = srgb_lock_attempts;
        funcs->pfnResourceResolveSubresource(handle, dst, 0, source, 0, DXGI_FORMAT_R8G8B8A8_UNORM);
        assert(device->last_error == DXGI_ERROR_UNSUPPORTED && srgb_lock_attempts == before);
        funcs->pfnResourceResolveSubresource(handle, dst, 1, source, 0, format);
        assert(device->last_error == DXGI_ERROR_UNSUPPORTED && srgb_lock_attempts == before);
        srgb_fail_write = TRUE;
        const UINT unlocks = srgb_unlocks;
        funcs->pfnResourceResolveSubresource(handle, dst, 0, source, 0, format);
        assert(device->last_error == E_FAIL && srgb_lock_attempts == before + 2 &&
            srgb_unlocks == unlocks + 1 && !srgb_locked);
        for (UINT b = 0; b < sizeof(expected); ++b) assert(srgb_maps[i][b] == 0xcd);
        srgb_fail_write = FALSE;
        funcs->pfnResourceResolveSubresource(handle, dst, 0, source, 0, format);
        assert(device->last_error == S_OK && srgb_lock_attempts == before + 4 &&
            srgb_unlocks == unlocks + 2 && !srgb_locked &&
            !memcmp(expected, srgb_maps[i], sizeof(expected)));
        if (i == 2) {
            DXGI_DDI_ARG_BLT blt = {.hDevice = dxgi_device, .hSrcResource = msaa,
                .hDstResource = (DXGI_DDI_HRESOURCE)(uintptr_t)&resources[i],
                .DstRight = 9, .DstBottom = 5, .Rotate = DXGI_DDI_MODE_ROTATION_IDENTITY};
            blt.Flags.Resolve = TRUE;
            blt.Flags.Present = TRUE;
            test_resolve_present_blt(funcs, handle, dxgi, blt, &resources[i], expected);
            assert(!srgb_presents);
            srgb_fail_present = TRUE;
            assert(dxgi->pfnPresent(&present) == E_FAIL && srgb_presents == 1);
            srgb_fail_present = FALSE;
            assert(dxgi->pfnPresent(&present) == S_OK && srgb_presents == 2);
        }
    }
    for (UINT i = 0; i < 3; ++i)
        funcs->pfnDestroyResource(handle, (D3D10DDI_HRESOURCE){&resources[i]});
    assert(srgb_deallocations == srgb_allocations && srgb_allocations == 4);
    assert(!srgb_present_resident);
    puts("Optional 800x600 typed 4x: non-primary backing and NO_SCANOUT; explicit resolve and distinct 1x Present passed");
}

#include "test_umd_staging_subresources.inc"
#include "test_umd_array_sample.inc"

/* BGRA8 4x in the qualification profile (card #140), on the driver's own
 * functions: what is admitted, the allocation a creation asks for, and the CPU
 * resolve over mapped bytes. No draw, clear or GPU work happens here. */
static osvgpu_umd_resource_desc bgra_4x_desc;
static uint8_t bgra_4x_maps[2][4096];
static unsigned bgra_4x_locks;

static HRESULT APIENTRY allocate_bgra_4x(HANDLE handle, D3DDDICB_ALLOCATE *args)
{
    (void)handle;
    assert(args->NumAllocations == 1 &&
        args->pAllocationInfo2->PrivateDriverDataSize == sizeof(bgra_4x_desc));
    memcpy(&bgra_4x_desc, args->pAllocationInfo2->pPrivateDriverData, sizeof(bgra_4x_desc));
    args->pAllocationInfo2->hAllocation = 901;
    return S_OK;
}

static HRESULT APIENTRY lock_bgra_4x(HANDLE handle, D3DDDICB_LOCK *args)
{
    (void)handle;
    assert(args->hAllocation == 901 || args->hAllocation == 902);
    args->pData = bgra_4x_maps[args->hAllocation - 901];
    ++bgra_4x_locks;
    return S_OK;
}

static HRESULT APIENTRY unlock_bgra_4x(HANDLE handle, const D3DDDICB_UNLOCK *args)
{
    (void)handle;
    assert(args->NumAllocations == 2);
    return S_OK;
}

static void test_bgra8_4x_profile(void)
{
    osvgpu_umd_device d = {0};
    d.magic = OSVGPU_UMD_DEVICE_HANDLE_MAGIC;
    d.runtime_device.handle = &d;
    const D3D10DDI_HDEVICE dh = {&d};
    const D3D10DDI_MIPINFO mip = {.TexelWidth = 9, .TexelHeight = 5, .TexelDepth = 1};
    D3D10DDIARG_CREATERESOURCE args = {
        .pMipInfoList = &mip, .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D,
        .Usage = D3D10_DDI_USAGE_DEFAULT, .BindFlags = D3D10_DDI_BIND_RENDER_TARGET,
        .Format = DXGI_FORMAT_B8G8R8A8_UNORM, .MipLevels = 1, .ArraySize = 1,
        .SampleDesc = {4, 0},
    };
    const DXGI_FORMAT admitted[] = {
        DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB,
    };
    const DXGI_FORMAT refused[] = {
        DXGI_FORMAT_B8G8R8X8_UNORM, DXGI_FORMAT_B8G8R8A8_TYPELESS,
        DXGI_FORMAT_R10G10B10A2_UNORM,
    };
    UINT quality, support;
    for (UINT qualify = 0; qualify < 2; ++qualify) {
        d.qualify_rgba8_4x = qualify;
        for (UINT i = 0; i < ARRAYSIZE(admitted); ++i) {
            args.Format = admitted[i];
            osvgpu_check_multisample(dh, admitted[i], 4, &quality);
            assert(quality == qualify);
            osvgpu_check_format_support(dh, admitted[i], &support);
            assert(!!(support & D3D10_DDI_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET) ==
                !!qualify);
            assert(osvgpu_calc_private_resource_size(dh, &args) ==
                (qualify ? sizeof(osvgpu_umd_resource) : (SIZE_T)-1));
        }
        for (UINT i = 0; i < ARRAYSIZE(refused); ++i) {
            args.Format = refused[i];
            osvgpu_check_multisample(dh, refused[i], 4, &quality);
            /* The typeless parent answers like its typed formats, which the
             * runtime requires (card #155); it is still not creatable. */
            assert(quality == (refused[i] == DXGI_FORMAT_B8G8R8A8_TYPELESS ? qualify : 0u));
            assert(osvgpu_calc_private_resource_size(dh, &args) == (SIZE_T)-1);
        }
    }
    /* The swap-chain discard form stays RGBA8 only. */
    args.Format = DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    args.BindFlags = D3D10_DDI_BIND_RENDER_TARGET | D3D10_DDI_BIND_PRESENT;
    assert(osvgpu_calc_private_resource_size(dh, &args) == (SIZE_T)-1);
    args.BindFlags = D3D10_DDI_BIND_RENDER_TARGET;

    D3DDDI_DEVICECALLBACKS callbacks = {
        .pfnAllocateCb = allocate_bgra_4x, .pfnLockCb = lock_bgra_4x,
        .pfnUnlockCb = unlock_bgra_4x,
    };
    d.callbacks = &callbacks;
    for (UINT i = 0; i < ARRAYSIZE(admitted); ++i) {
        const BOOL srgb = admitted[i] == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
        osvgpu_umd_resource source = {0};
        args.Format = admitted[i];
        memset(&bgra_4x_desc, 0, sizeof(bgra_4x_desc));
        d.last_error = S_OK;
        osvgpu_create_resource(dh, &args, (D3D10DDI_HRESOURCE){&source},
            (D3D10DDI_HRTRESOURCE){(HANDLE)31});
        assert(d.last_error == S_OK && source.allocated && source.allocation == 901);
        assert(bgra_4x_desc.flags == OSVGPU_UMD_RESOURCE_RGBA8_4X &&
            bgra_4x_desc.format == DXGI_FORMAT_B8G8R8A8_UNORM &&
            bgra_4x_desc.width == 9 && bgra_4x_desc.height == 5 &&
            bgra_4x_desc.pitch == 128 && bgra_4x_desc.allocation_bytes == 4096);

        /* A 1x linear destination in the same order. */
        osvgpu_umd_resource destination = {
            .magic = OSVGPU_UMD_RESOURCE_HANDLE_MAGIC, .device = &d,
            .allocated = TRUE, .allocation = 902, .usage = D3D10_DDI_USAGE_DEFAULT,
            .format = admitted[i], .pixels = bgra_4x_maps[1],
            .desc = {.format = DXGI_FORMAT_B8G8R8A8_UNORM, .width = 9, .height = 5,
                .pitch = 64, .allocation_bytes = 4096},
        };
        /* Four samples per byte lane, different in every lane: stored bytes
         * 0 and 2 (blue and red here) must not change places. */
        struct osvgpu_mip_layout samples;
        assert(!osvgpu_rgba8_4x_layout_make(9, 5, &samples));
        static const uint8_t lanes[4][4] = {
            {0, 0, 255, 255}, /* byte 0 */
            {10, 20, 30, 40}, /* byte 1 */
            {200, 200, 200, 200}, /* byte 2 */
            {0, 100, 100, 200}, /* alpha */
        };
        memset(bgra_4x_maps, 0xcd, sizeof(bgra_4x_maps));
        for (UINT y = 0; y < 5; ++y)
            for (UINT x = 0; x < 9; ++x)
                for (UINT sample = 0; sample < 4; ++sample) {
                    UINT offset;
                    assert(!osvgpu_rgba8_4x_sample_offset(&samples, x, y, sample, &offset));
                    for (UINT lane = 0; lane < 4; ++lane)
                        bgra_4x_maps[0][offset + lane] = lanes[lane][sample];
                }
        /* UNORM averages the stored values; sRGB averages colour in linear
         * light (two black and two white give 188) and alpha as stored. */
        const uint8_t expected_unorm[4] = {128, 25, 200, 100};
        const uint8_t expected_srgb[4] = {188, 27, 200, 100};
        const uint8_t *expected = srgb ? expected_srgb : expected_unorm;
        bgra_4x_locks = 0;
        d.last_error = E_FAIL;
        osvgpu_resolve_subresource(dh, (D3D10DDI_HRESOURCE){&destination}, 0,
            (D3D10DDI_HRESOURCE){&source}, 0, admitted[i]);
        assert(d.last_error == S_OK && bgra_4x_locks == 2);
        for (UINT y = 0; y < 5; ++y) {
            for (UINT x = 0; x < 9; ++x)
                assert(!memcmp(bgra_4x_maps[1] + y * 64 + x * 4, expected, 4));
            for (UINT x = 36; x < 64; ++x)
                assert(bgra_4x_maps[1][y * 64 + x] == 0xcd);
        }
        /* The other channel order is not a resolve format for this pair. */
        d.last_error = S_OK;
        bgra_4x_locks = 0;
        osvgpu_resolve_subresource(dh, (D3D10DDI_HRESOURCE){&destination}, 0,
            (D3D10DDI_HRESOURCE){&source}, 0,
            srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM);
        assert(FAILED(d.last_error) && !bgra_4x_locks);
        destination.desc.format = DXGI_FORMAT_R8G8B8A8_UNORM;
        d.last_error = S_OK;
        osvgpu_resolve_subresource(dh, (D3D10DDI_HRESOURCE){&destination}, 0,
            (D3D10DDI_HRESOURCE){&source}, 0, admitted[i]);
        assert(FAILED(d.last_error) && !bgra_4x_locks);
        VirtualFree(source.pixels, 0, MEM_RELEASE);
    }
    puts("BGRA8 4x profile: admission, allocation request and CPU resolve bytes PASS");
}

/* 4x D24S8 with a 4x colour target of either channel order (card #228), through
 * the driver's own pfnSetRenderTargets handler. Only the binding is exercised:
 * no draw, and nothing runs on a GPU. */
static void test_4x_depth_binding(void)
{
    static const struct { UINT storage; DXGI_FORMAT format; } colors[] = {
        {DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM},
        {DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB},
        {DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM},
        {DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB},
    };
    for (UINT c = 0; c < ARRAYSIZE(colors); ++c) {
        osvgpu_umd_device device = {0};
        device.magic = OSVGPU_UMD_DEVICE_HANDLE_MAGIC;
        const D3D10DDI_HDEVICE dh = {&device};
        osvgpu_umd_resource target = {
            .magic = OSVGPU_UMD_RESOURCE_HANDLE_MAGIC, .device = &device, .allocated = TRUE,
            .format = colors[c].format,
            .desc = {.format = colors[c].storage, .width = 9, .height = 5,
                .flags = OSVGPU_UMD_RESOURCE_RGBA8_4X},
        };
        osvgpu_umd_resource depth = {
            .magic = OSVGPU_UMD_RESOURCE_HANDLE_MAGIC, .device = &device, .allocated = TRUE,
            .format = DXGI_FORMAT_D24_UNORM_S8_UINT,
            .desc = {.format = DXGI_FORMAT_D24_UNORM_S8_UINT, .width = 9, .height = 5,
                .flags = OSVGPU_UMD_RESOURCE_D24S8_4X},
        };
        osvgpu_umd_rtv rtv = {.magic = OSVGPU_UMD_VIEW_HANDLE_MAGIC, .resource = &target,
            .format = colors[c].format};
        osvgpu_umd_dsv dsv = {.resource = &depth};
        device.rtv_list = &rtv;
        device.depth_views = &dsv;
        const D3D10DDI_HRENDERTARGETVIEW color_handle = {&rtv};
        const D3D10DDI_HDEPTHSTENCILVIEW depth_handle = {&dsv}, no_depth = {0};

        osvgpu_set_render_targets(dh, &color_handle, 1, 0, depth_handle);
        assert(device.depth_view == &dsv && device.render_targets[0] == &rtv &&
            device.render_target_count == 1 && !device.depth_4x_bind_rejected);

        /* Each of these is refused, and the earlier attachments stay unbound.
         * The last is a depth resource that carries the 4x D24S8 flag with
         * another format. Resource creation does not make one, so this only
         * holds the bind's own format check in place (card #263). */
        for (UINT bad = 0; bad < 6; ++bad) {
            osvgpu_set_render_targets(dh, NULL, 0, 1, no_depth);
            const osvgpu_umd_resource kept_target = target, kept_depth = depth;
            const osvgpu_umd_rtv kept_rtv = rtv;
            if (bad == 0) depth.desc.width = 8;
            if (bad == 1) depth.desc.flags = OSVGPU_UMD_RESOURCE_DEPTH;
            if (bad == 2) target.desc.flags = 0;
            if (bad == 3) target.desc.format = DXGI_FORMAT_R10G10B10A2_UNORM;
            if (bad == 4) rtv.format = colors[c].format == (DXGI_FORMAT)colors[c].storage ?
                colors[(c + 1) % ARRAYSIZE(colors)].format : (DXGI_FORMAT)colors[c].storage;
            if (bad == 5) depth.format = depth.desc.format = DXGI_FORMAT_D32_FLOAT;
            osvgpu_set_render_targets(dh, &color_handle, 1, 0, depth_handle);
            assert(!device.depth_view && !device.render_targets[0]);
            assert(device.depth_4x_bind_rejected);
            target = kept_target; depth = kept_depth; rtv = kept_rtv;
        }
    }
    puts("4x D24S8 binds with RGBA8 and BGRA8 4x targets, UNORM and sRGB; mismatches refused PASS");
}

static void test_internal_rgba8_4x(PFND3D10DDI_OPENADAPTER open_adapter, BOOL enabled,
    BOOL staging_busy_only, BOOL subresources, BOOL use_10_1)
{
    D3DDDI_DEVICECALLBACKS callbacks = {
        .pfnAllocateCb = allocate_msaa, .pfnDeallocateCb = deallocate_msaa,
        .pfnRenderCb = render_msaa, .pfnLockCb = lock_msaa, .pfnUnlockCb = unlock_msaa,
    };
    if (subresources) {
        callbacks.pfnAllocateCb = allocate_staging_mip;
        callbacks.pfnDeallocateCb = deallocate_staging_mip;
        callbacks.pfnRenderCb = render_staging_mip;
        callbacks.pfnLockCb = lock_staging_mip;
        callbacks.pfnUnlockCb = unlock_staging_mip;
    }
    if (array_sampling)
        callbacks.pfnRenderCb = render_array_sample;
    callbacks.pfnSetDisplayModeCb = unexpected_msaa_mode;
    callbacks.pfnCreateContextCb = create_msaa_context;
    callbacks.pfnDestroyContextCb = destroy_msaa_context;
    callbacks.pfnCreatePagingQueueCb = create_msaa_queue;
    callbacks.pfnDestroyPagingQueueCb = destroy_msaa_queue;
    callbacks.pfnMakeResidentCb = subresources ? resident_staging_mip : resident_msaa;
    callbacks.pfnEvictCb = subresources ? evict_staging_mip : evict_msaa;
    callbacks.pfnEscapeCb = unexpected_msaa_escape;
    callbacks.pfnWaitForSynchronizationObjectFromCpuCb = wait_msaa;
    const D3DDDI_ADAPTERCALLBACKS adapter_callbacks = {.pfnQueryAdapterInfoCb = query_msaa};
    D3D10DDI_ADAPTERFUNCS adapter_funcs;
    D3D10_2DDI_ADAPTERFUNCS adapter_funcs_2;
    D3D10DDIARG_OPENADAPTER open = {
        .hRTAdapter = {(HANDLE)1}, .Interface = D3D10_0_7_DDI_INTERFACE_VERSION,
        .pAdapterCallbacks = &adapter_callbacks, .pAdapterFuncs = &adapter_funcs,
    };
    if (use_10_1) {
        open.Interface = D3D10_1_7_DDI_INTERFACE_VERSION;
        open.pAdapterFuncs_2 = &adapter_funcs_2;
    }
    assert(open_adapter(&open) == S_OK);
    if (msaa_release && use_10_1) {
        UINT count = 0;
        UINT64 versions[4];
        assert(adapter_funcs_2.pfnGetSupportedVersions(open.hAdapter, &count, NULL) == S_OK);
        assert(count && count <= ARRAYSIZE(versions));
        assert(adapter_funcs_2.pfnGetSupportedVersions(open.hAdapter, &count, versions) == S_OK);
        assert(versions[0] == D3D10_1_7_DDI_SUPPORTED);
    }
    if (use_10_1) {
        adapter_funcs.pfnCalcPrivateDeviceSize = adapter_funcs_2.pfnCalcPrivateDeviceSize;
        adapter_funcs.pfnCreateDevice = adapter_funcs_2.pfnCreateDevice;
        adapter_funcs.pfnCloseAdapter = adapter_funcs_2.pfnCloseAdapter;
    }
    osvgpu_umd_device device;
    const D3D10DDI_HDEVICE handle = {&device};
    D3D10DDI_DEVICEFUNCS funcs;
    D3D10_1DDI_DEVICEFUNCS funcs_10_1;
    DXGI1_3_DDI_BASE_FUNCTIONS dxgi = {0};
    DXGI_DDI_BASE_CALLBACKS dxgi_callbacks = {.pfnPresentCb = present_srgb_1x};
    D3D10DDIARG_CREATEDEVICE create = {
        .hRTDevice = {(HANDLE)2}, .Interface = open.Interface, .hDrvDevice = handle,
        .pKTCallbacks = &callbacks, .pDeviceFuncs = &funcs,
        .DXGIBaseDDI = {.pDXGIBaseCallbacks = &dxgi_callbacks, .pDXGIDDIBaseFunctions = (void *)&dxgi},
    };
    struct staging_busy_runtime core_runtime = {0};
    const D3D10DDI_CORELAYER_DEVICECALLBACKS core = {.pfnSetErrorCb = staging_busy_error};
    create.hRTCoreLayer.handle = &core_runtime;
    create.pUMCallbacks = &core;
    if (use_10_1) create.p10_1DeviceFuncs = &funcs_10_1;
    const SIZE_T device_size = adapter_funcs.pfnCalcPrivateDeviceSize(open.hAdapter, NULL);
    const SIZE_T common_size = offsetof(osvgpu_umd_device, last_error) + sizeof(device.last_error);
    assert(device_size >= common_size && device_size <= sizeof(device));
    assert(adapter_funcs.pfnCreateDevice(open.hAdapter, &create) == S_OK);
    /* This fixture invokes only callbacks with the same slot and signature
     * in both tables. The UMD uses the same common prefix in production. */
    if (use_10_1) memcpy(&funcs, &funcs_10_1, sizeof(funcs));
    if (array_sampling) {
        test_array_sample(handle, &funcs, use_10_1 ? &funcs_10_1 : NULL, &core_runtime);
    } else if (subresources) {
        test_staging_subresources(handle, &funcs, use_10_1 ? &funcs_10_1 : NULL, &core_runtime);
    } else {
        test_staging_busy(&funcs);
    }
    if (staging_busy_only || subresources) {
        funcs.pfnDestroyDevice(handle);
        assert(adapter_funcs.pfnCloseAdapter(open.hAdapter) == S_OK);
        return;
    }
    UINT quality = UINT_MAX;
    funcs.pfnCheckMultisampleQualityLevels(handle, DXGI_FORMAT_R8G8B8A8_UNORM, 4, &quality);
    assert(quality == (UINT)enabled);
    funcs.pfnCheckMultisampleQualityLevels(handle, DXGI_FORMAT_R8G8B8A8_UNORM, 2, &quality);
    assert(!quality);
    funcs.pfnCheckMultisampleQualityLevels(handle, DXGI_FORMAT_B8G8R8A8_UNORM, 4, &quality);
    assert(quality == (UINT)enabled);
    const D3D10DDI_HRESOURCE src = {&msaa_source}, dst = {&msaa_destination};
    D3D10DDI_MIPINFO mip = {.TexelWidth = 9, .TexelHeight = 5, .TexelDepth = 1};
    D3D10DDIARG_CREATERESOURCE args = {
        .pMipInfoList = &mip, .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D,
        .Usage = D3D10_DDI_USAGE_DEFAULT, .BindFlags = D3D10_DDI_BIND_RENDER_TARGET,
        .Format = msaa_format, .MipLevels = 1, .ArraySize = 1,
        .SampleDesc = {4, 0},
    };
    UINT support = UINT_MAX;
    funcs.pfnCheckFormatSupport(handle, args.Format, &support);
    assert(support == (D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE |
        D3D10_DDI_FORMAT_SUPPORT_RENDERTARGET | D3D10_DDI_FORMAT_SUPPORT_BLENDABLE |
        (enabled ? D3D10_DDI_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET : 0)));
    funcs.pfnCheckFormatSupport(handle, DXGI_FORMAT_B8G8R8A8_UNORM, &support);
    assert(!!(support & D3D10_DDI_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET) == !!enabled &&
        !(support & D3D10_DDI_FORMAT_SUPPORT_MULTISAMPLE_LOAD));
    if (msaa_release || msaa_compiled)
        test_private_srgb_resolve(&funcs, handle, (const DXGI_DDI_BASE_FUNCTIONS *)&dxgi, enabled);
    if (msaa_release) {
        test_release_rgba8_samples(&funcs, handle, args);
        funcs.pfnDestroyDevice(handle);
        assert(adapter_funcs.pfnCloseAdapter(open.hAdapter) == S_OK);
        return;
    }
    if (!enabled) {
        /* A direct create must reject even when the caller skips sizing. */
        funcs.pfnCreateResource(handle, &args, src, (D3D10DDI_HRTRESOURCE){(HANDLE)1});
        assert(!msaa_allocations && !msaa_source.allocated && !msaa_source.magic);
        assert(funcs.pfnCalcPrivateResourceSize(handle, &args) == (SIZE_T)-1);
        assert(!funcs.pfnResourceResolveSubresource);
        osvgpu_umd_rtv view = {0};
        const D3D10DDI_HRENDERTARGETVIEW rtv = {&view};
        const D3D10DDIARG_CREATERENDERTARGETVIEW view_args = {
            .hDrvResource = src, .Format = args.Format,
            .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D, .Tex2D.ArraySize = 1,
        };
        assert(funcs.pfnCalcPrivateRenderTargetViewSize(handle, &view_args) == (SIZE_T)-1);
        funcs.pfnCreateRenderTargetView(handle, &view_args, rtv,
            (D3D10DDI_HRTRENDERTARGETVIEW){0});
        assert(!view.resource && !device.rtv_list);
        device.last_error = S_OK;
        funcs.pfnSetRenderTargets(handle, &rtv, 1, 0, (D3D10DDI_HDEPTHSTENCILVIEW){0});
        assert(FAILED(device.last_error) && !device.render_target_count && !device.render_targets[0]);
        funcs.pfnClearRenderTargetView(handle, rtv, (FLOAT[]){0, 0, 0, 1});
        funcs.pfnDraw(handle, 3, 0);
        funcs.pfnFlush(handle);
        assert(!device.render_pending && !msaa_allocations && !msaa_resident &&
            !msaa_clears && !msaa_draws && !msaa_locks && !msaa_unlocks);
        funcs.pfnDestroyDevice(handle);
        assert(adapter_funcs.pfnCloseAdapter(open.hAdapter) == S_OK);
        puts("RGBA8 4x control: caps off, size/create/view/bind rejected, resolve absent, no allocation or submission");
        return;
    }
    assert(funcs.pfnResourceResolveSubresource);
    args.SampleDesc.Quality = 1;
    assert(funcs.pfnCalcPrivateResourceSize(handle, &args) == (SIZE_T)-1);
    args.SampleDesc.Quality = 0;
    args.BindFlags |= D3D10_DDI_BIND_SHADER_RESOURCE;
    assert(funcs.pfnCalcPrivateResourceSize(handle, &args) == (SIZE_T)-1);
    args.BindFlags = D3D10_DDI_BIND_RENDER_TARGET;
    mip.TexelWidth = 4096;
    mip.TexelHeight = 257;
    assert(funcs.pfnCalcPrivateResourceSize(handle, &args) == (SIZE_T)-1);
    mip.TexelHeight = 256;
    assert(funcs.pfnCalcPrivateResourceSize(handle, &args) == sizeof(msaa_source));
    mip.TexelWidth = 9;
    mip.TexelHeight = 5;
    funcs.pfnCreateResource(handle, &args, src, (D3D10DDI_HRTRESOURCE){(HANDLE)1});
    args.SampleDesc.Count = 1;
    args.BindFlags = D3D10_DDI_BIND_SHADER_RESOURCE;
    funcs.pfnCreateResource(handle, &args, dst, (D3D10DDI_HRTRESOURCE){(HANDLE)2});
    assert(msaa_allocations == 2);

    osvgpu_umd_rtv view, unbound;
    D3D10DDI_HRENDERTARGETVIEW views[] = {{&view}, {&unbound}};
    const D3D10DDIARG_CREATERENDERTARGETVIEW rtv = {
        .hDrvResource = src, .Format = args.Format,
        .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D,
        .Tex2D.ArraySize = 1,
    };
    const D3D10DDI_HDEPTHSTENCILVIEW no_depth = {0};
    funcs.pfnCreateRenderTargetView(handle, &rtv, views[0], (D3D10DDI_HRTRENDERTARGETVIEW){0});
    funcs.pfnCreateRenderTargetView(handle, &rtv, views[1], (D3D10DDI_HRTRENDERTARGETVIEW){0});
    funcs.pfnSetRenderTargets(handle, views, 1, 0, no_depth);
    assert(device.render_targets[0] == &view && device.render_target_count == 1);
    funcs.pfnSetRenderTargets(handle, views, 2, 0, no_depth);
    assert(FAILED(device.last_error) && device.render_target_count == 1);
    funcs.pfnSetBlendState(handle, (D3D10DDI_HBLENDSTATE){0}, NULL, 0);
    assert(osvgpu_build_draw(&device, 3, 0) == S_OK);
    assert(osvgpu_copy_region_now(&device, &msaa_destination, 0, 0, 0, 0,
        &msaa_source, 0, NULL) == E_INVALIDARG);

    funcs.pfnClearRenderTargetView(handle, views[0],
        (FLOAT[]){msaa_compiled ? 0 : 1, 0, msaa_compiled ? 1 : 0, 1});
    assert(msaa_clears == 1 && device.last_error == S_OK);
    funcs.pfnResourceResolveSubresource(handle, dst, 0, src, 0, args.Format);
    assert(device.last_error == S_OK && msaa_locks == 2 && msaa_unlocks == 1);
    if (!msaa_compiled) check_msaa_resolve(FALSE);
    /* Model uploaded programs for the software oracle only. The fixture runs the render packet encoder
     * and a software coverage model, so no native instructions run. */
    osvgpu_umd_shader vs = {
        .magic = OSVGPU_SHADER_HANDLE_MAGIC, .device = &device, .stage = OSVGPU_SHADER_VERTEX,
    };
    osvgpu_umd_shader ps = {
        .magic = OSVGPU_SHADER_HANDLE_MAGIC, .device = &device, .stage = OSVGPU_SHADER_PIXEL,
    };
    vs.program_resource = ps.program_resource = (osvgpu_umd_resource){
        .allocated = TRUE, .resident = TRUE, .device = &device,
    };
    vs.program_resource.allocation = 503;
    ps.program_resource.allocation = 504;
    vs.program.code_bytes = 112;
    ps.program.code_bytes = 256;
    vs.program.gprs = ps.program.gprs = 24;
    const D3D10DDI_HSHADER vs_handle = msaa_compiled ?
        create_compiled_msaa_shader(&funcs, handle, TRUE) : (D3D10DDI_HSHADER){&vs};
    const D3D10DDI_HSHADER ps_handle = msaa_compiled ?
        create_compiled_msaa_shader(&funcs, handle, FALSE) : (D3D10DDI_HSHADER){&ps};
    if (msaa_compiled) {
        char path[4096];
        const DWORD length = GetModuleFileNameA(device.compiler_module, path, sizeof(path));
        assert(length && length < sizeof(path));
        printf("LoadedCompilerPath=%s\n", path);
    }
    funcs.pfnVsSetShader(handle, vs_handle);
    funcs.pfnPsSetShader(handle, ps_handle);
    funcs.pfnIaSetTopology(handle, D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    const D3D10_DDI_VIEWPORT viewport = {.Width = 9, .Height = 5, .MaxDepth = 1};
    funcs.pfnSetViewports(handle, 1, 0, &viewport);
    funcs.pfnSetBlendState(handle, (D3D10DDI_HBLENDSTATE){0}, NULL, UINT_MAX);
    osvgpu_umd_raster raster;
    D3D10DDI_HRASTERIZERSTATE raster_handle = {&raster};
    if (msaa_compiled) {
        const D3D10_DDI_RASTERIZER_DESC desc = {
            .FillMode = D3D10_DDI_FILL_SOLID, .CullMode = D3D10_DDI_CULL_NONE,
            .DepthClipEnable = TRUE, .MultisampleEnable = TRUE,
        };
        assert(funcs.pfnCalcPrivateRasterizerStateSize(handle, &desc) == sizeof(raster));
        funcs.pfnCreateRasterizerState(handle, &desc, raster_handle, (D3D10DDI_HRTRASTERIZERSTATE){0});
        funcs.pfnSetRasterizerState(handle, raster_handle);
    }
    osvgpu_umd_resource single_sample = {0};
    const D3D10DDI_HRESOURCE single = {&single_sample};
    osvgpu_umd_rtv single_view = {0};
    const D3D10DDI_HRENDERTARGETVIEW single_rtv = {&single_view};
    osvgpu_umd_resource extra[4] = {0};
    if (msaa_compiled) {
        D3D10DDIARG_CREATERENDERTARGETVIEW single_args = rtv;
        single_args.hDrvResource = single;
        args.BindFlags = D3D10_DDI_BIND_RENDER_TARGET;
        funcs.pfnCreateResource(handle, &args, single, (D3D10DDI_HRTRESOURCE){(HANDLE)3});
        funcs.pfnCreateRenderTargetView(handle, &single_args, single_rtv,
            (D3D10DDI_HRTRENDERTARGETVIEW){0});
        assert(single_view.resource == &single_sample);
        check_msaa_attachments(&funcs, handle, args, rtv, views[0], single_rtv, extra);
        const D3D10DDI_HBLENDSTATE blend = {0};
        unsigned draws = 0;
        for (unsigned upper = 0; upper < 2; ++upper) {
            for (unsigned step = 0; step < 16; ++step) {
                const unsigned mask = (step + 1) & 15u;
                msaa_expected_mask = mask;
                const UINT api_mask = mask | (upper ? 0xfffffff0u : 0);
                funcs.pfnSetBlendState(handle, blend, NULL, api_mask);
                funcs.pfnDraw(handle, 3, 0);
                draws += mask != 0;
                assert(msaa_draws == draws && device.last_error == S_OK);
                funcs.pfnSetRenderTargets(handle, &single_rtv, 1, !upper && !step ? 2 : 0, no_depth);
                funcs.pfnDraw(handle, 3, 0);
                draws += mask & 1u;
                assert(msaa_draws == draws && device.last_error == S_OK);
                funcs.pfnSetRenderTargets(handle, views, 1, 0, no_depth);
            }
        }
        assert(draws == 46);
        test_paired_depth_msaa(&funcs, handle, views[0], single_rtv);
        test_typed_srgb_draw(&funcs, handle, single_rtv);
        funcs.pfnSetRenderTargets(handle, views, 1, 0, no_depth);
        funcs.pfnResourceResolveSubresource(handle, dst, 0, src, 0, args.Format);
        assert(device.last_error == S_OK && msaa_locks == 4 && msaa_unlocks == 2);
        if (msaa_format == DXGI_FORMAT_B8G8R8A8_UNORM) check_bgra8_depth_resolve();
        funcs.pfnSetRasterizerState(handle, (D3D10DDI_HRASTERIZERSTATE){0});
        funcs.pfnDestroyRasterizerState(handle, raster_handle);
        funcs.pfnDestroyShader(handle, vs_handle);
        funcs.pfnDestroyShader(handle, ps_handle);
        free(vs_handle.pDrvPrivate);
        free(ps_handle.pDrvPrivate);
        assert(msaa_program_evictions == 2 && msaa_program_frees == 2);
    } else {
        funcs.pfnDraw(handle, 3, 0);
        assert(msaa_draws == 1 && device.last_error == S_OK);
        msaa_fail_write = TRUE;
        funcs.pfnResourceResolveSubresource(handle, dst, 0, src, 0, args.Format);
        assert(device.last_error == E_FAIL && msaa_locks == 4 && msaa_unlocks == 2);
        check_msaa_resolve(FALSE);
        msaa_fail_write = FALSE;
        funcs.pfnResourceResolveSubresource(handle, dst, 0, src, 0, args.Format);
        assert(device.last_error == S_OK && msaa_locks == 6 && msaa_unlocks == 3);
        check_msaa_resolve(TRUE);
        assert(((uint8_t *)msaa_destination.pixels)[0] == 0);
    }

    funcs.pfnDestroyResource(handle, src);
    assert(!view.resource && !unbound.resource && !device.render_targets[0]);
    funcs.pfnClearRenderTargetView(handle, views[0], (FLOAT[]){0, 0, 0, 0});
    assert(msaa_clears == 1);
    funcs.pfnDestroyRenderTargetView(handle, views[0]);
    funcs.pfnDestroyRenderTargetView(handle, views[1]);
    funcs.pfnDestroyResource(handle, dst);
    if (msaa_compiled) {
        funcs.pfnDestroyRenderTargetView(handle, single_rtv);
        funcs.pfnDestroyResource(handle, single);
        for (UINT i = 0; i < ARRAYSIZE(extra); ++i)
            funcs.pfnDestroyResource(handle, (D3D10DDI_HRESOURCE){&extra[i]});
    }
    assert(!device.rtv_list && msaa_deallocations == msaa_allocations && !msaa_resident && !msaa_locked);
    funcs.pfnDestroyDevice(handle);
    assert(adapter_funcs.pfnCloseAdapter(open.hAdapter) == S_OK);
    if (msaa_compiled)
        printf("%s 4x compiled route: all 16 masks with and without upper bits, alternating 4x/1x "
            "draw state, clear and resolve lock sequence PASS\n", msaa_format_name());
    else
        printf("%s 4x callback fixture: clear and draw each matched 45 pixels and padding; failed lock preserved clear\n",
            msaa_format_name());
}

/* The callback fixture again on a BGRA8 target, after the RGBA8 run: create,
 * bind, clear, draw and resolve through the driver's own callbacks, with a
 * software model standing in for the GPU's clear and draw. */
static void test_bgra8_4x_callbacks(PFND3D10DDI_OPENADAPTER open_adapter)
{
    msaa_allocations = msaa_deallocations = msaa_clears = msaa_draws = 0;
    msaa_locks = msaa_unlocks = msaa_resident = msaa_locked = 0;
    msaa_source = msaa_destination = (osvgpu_umd_resource){0};
    memset(msaa_resources, 0, sizeof(msaa_resources));
    memset(msaa_descs, 0, sizeof(msaa_descs));
    memset(&msaa_command, 0, sizeof(msaa_command));
    memset(msaa_refs, 0, sizeof(msaa_refs));
    msaa_format = DXGI_FORMAT_B8G8R8A8_UNORM;
    test_internal_rgba8_4x(open_adapter, TRUE, FALSE, FALSE, FALSE);
    msaa_format = DXGI_FORMAT_R8G8B8A8_UNORM;
}
