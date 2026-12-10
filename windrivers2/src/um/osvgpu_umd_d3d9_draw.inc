/* Draws of pre-transformed, coloured vertices, included by
 * osvgpu_umd_d3d9_context.c when the HAL switch is on.
 *
 * These caps claim no hardware vertex processing, so d3d9.dll transforms
 * vertices itself (running a vertex shader on the CPU if there is one) and
 * hands the driver screen-space vertices in a buffer of its own, with
 * SetStreamSource and DrawPrimitive2. It may draw while it holds that buffer
 * locked (D3DDDI_LOCKFLAGS.MightDrawFromLocked). The driver converts them to clip space
 * into a vertex buffer it owns and draws with two pass-through shaders through
 * the miniport's ordinary draw packet.
 *
 * Indexed draws arrive as DrawIndexedPrimitive2, with the indices behind a CPU
 * pointer. The driver reads them while it converts, so the packet it submits is
 * not indexed.
 *
 * Covered: triangle lists, strips and fans (drawn as lists), and points, line
 * lists and line strips one pixel wide, of POSITIONT and COLOR0, one render
 * target, culling, the viewport, the scissor test, the
 * colour write mask, alpha blending, the depth and stencil tests on a D24S8
 * surface, and one fixed-function texture stage: level 0 of a video-memory
 * texture, sampled with TEXCOORD0, combined with the diffuse colour and the
 * texture factor by the operations of osvgpu_d3d9_combiner.h.
 *
 * The hardware takes no linear colour target beside its block-linear depth
 * buffer. A draw that tests either goes to a block-linear copy of the render
 * target: the driver copies the target into it first, and the miniport's
 * batched packet copies the drawn rectangle back.
 * Everything else the packet could not express is refused. */

#define OSVGPU_D3D9_VERTEX_BYTES 65536u
#define OSVGPU_D3D9_MAX_VERTICES (OSVGPU_D3D9_VERTEX_BYTES / sizeof(osvgpu_d3d9_clip_vertex))

typedef struct osvgpu_d3d9_clip_vertex {
    float position[4], color[4];
} osvgpu_d3d9_clip_vertex;

/* vs_4_0: mov o0 (SV_Position), v0; mov o1, v1. */
static const uint32_t osvgpu_d3d9_vs[] = {
    0x00010040u, 26u,
    0x0300005fu, 0x001010f2u, 0u,                 /* dcl_input v0.xyzw */
    0x0300005fu, 0x001010f2u, 1u,                 /* dcl_input v1.xyzw */
    0x04000067u, 0x001020f2u, 0u, 1u,             /* dcl_output_siv o0, position */
    0x03000065u, 0x001020f2u, 1u,                 /* dcl_output o1.xyzw */
    0x05000036u, 0x001020f2u, 0u, 0x00101e46u, 0u,
    0x05000036u, 0x001020f2u, 1u, 0x00101e46u, 1u,
    0x0100003eu,
};
/* ps_4_0: mov o0 (SV_Target), v1. */
static const uint32_t osvgpu_d3d9_ps[] = {
    0x00000040u, 14u,
    0x03001062u, 0x001010f2u, 1u,                 /* dcl_input_ps linear v1.xyzw */
    0x03000065u, 0x001020f2u, 0u,                 /* dcl_output o0.xyzw */
    0x05000036u, 0x001020f2u, 0u, 0x00101e46u, 1u,
    0x0100003eu,
};

typedef struct osvgpu_d3d9_textured_vertex {
    float position[4], color[4];
    /* u, v, and whether the colour and the alpha take the texture. */
    float coord[4];
} osvgpu_d3d9_textured_vertex;

/* vs_4_0: mov o0 (SV_Position), v0; mov o1, v1; mov o2, v2. */
static const uint32_t osvgpu_d3d9_textured_vs[] = {
    0x00010040u, 37u,
    0x0300005fu, 0x001010f2u, 0u,                 /* dcl_input v0.xyzw */
    0x0300005fu, 0x001010f2u, 1u,                 /* dcl_input v1.xyzw */
    0x0300005fu, 0x001010f2u, 2u,                 /* dcl_input v2.xyzw */
    0x04000067u, 0x001020f2u, 0u, 1u,             /* dcl_output_siv o0, position */
    0x03000065u, 0x001020f2u, 1u,                 /* dcl_output o1.xyzw */
    0x03000065u, 0x001020f2u, 2u,                 /* dcl_output o2.xyzw */
    0x05000036u, 0x001020f2u, 0u, 0x00101e46u, 0u,
    0x05000036u, 0x001020f2u, 1u, 0x00101e46u, 1u,
    0x05000036u, 0x001020f2u, 2u, 0x00101e46u, 2u,
    0x0100003eu,
};
/* ps_4_0: r0 = sample(t0, s0, v2.xy); each channel then takes the texel or one,
 * as v2.zzzw says, and is multiplied by v1. */
static const uint32_t osvgpu_d3d9_textured_ps[] = {
    0x00000040u, 59u,
    0x0300005au, 0x00106000u, 0u,                 /* dcl_sampler s0 */
    0x04001858u, 0x00107000u, 0u, 0x00005555u,    /* dcl_resource_texture2d t0 */
    0x03001062u, 0x001010f2u, 1u,                 /* dcl_input_ps linear v1.xyzw */
    0x03001062u, 0x001010f2u, 2u,                 /* dcl_input_ps linear v2.xyzw */
    0x03000065u, 0x001020f2u, 0u,                 /* dcl_output o0.xyzw */
    0x02000068u, 1u,                              /* dcl_temps 1 */
    /* sample r0, v2.xyxx, t0, s0 */
    0x09000045u, 0x001000f2u, 0u, 0x00101046u, 2u, 0x00107e46u, 0u, 0x00106000u, 0u,
    /* add r0, r0, l(-1) */
    0x0a000000u, 0x001000f2u, 0u, 0x00100e46u, 0u,
    0x00004002u, 0xbf800000u, 0xbf800000u, 0xbf800000u, 0xbf800000u,
    /* mad r0, r0, v2.zzzw, l(1) */
    0x0c000032u, 0x001000f2u, 0u, 0x00100e46u, 0u, 0x00101ea6u, 2u,
    0x00004002u, 0x3f800000u, 0x3f800000u, 0x3f800000u, 0x3f800000u,
    /* mul o0, r0, v1 */
    0x07000038u, 0x001020f2u, 0u, 0x00100e46u, 0u, 0x00101e46u, 1u,
    0x0100003eu,
};

/* A combiner that is not a plain product: the diffuse colour is passed as it
 * is, with the texture factor beside it. A draw that adds the specular colour
 * has that behind it, as four floats. */
typedef struct osvgpu_d3d9_combiner_vertex {
    float position[4], color[4];
    float coord[4]; /* u, v */
    float factor[4];
} osvgpu_d3d9_combiner_vertex;

_Static_assert(OSVGPU_D3D9_TOP_DISABLE == D3DTOP_DISABLE &&
    OSVGPU_D3D9_TOP_BLENDCURRENTALPHA == D3DTOP_BLENDCURRENTALPHA &&
    OSVGPU_D3D9_TOP_MODULATEALPHA_ADDCOLOR == D3DTOP_MODULATEALPHA_ADDCOLOR &&
    OSVGPU_D3D9_TOP_DOTPRODUCT3 == D3DTOP_DOTPRODUCT3 &&
    OSVGPU_D3D9_TOP_LERP == D3DTOP_LERP && OSVGPU_D3D9_TA_TFACTOR == D3DTA_TFACTOR &&
    OSVGPU_D3D9_TA_SPECULAR == D3DTA_SPECULAR &&
    OSVGPU_D3D9_TA_TEXTURE == D3DTA_TEXTURE && OSVGPU_D3D9_TA_CURRENT == D3DTA_CURRENT &&
    OSVGPU_D3D9_TA_COMPLEMENT == D3DTA_COMPLEMENT &&
    OSVGPU_D3D9_TA_ALPHAREPLICATE == D3DTA_ALPHAREPLICATE, "D3D9 combiner values");

/* ps_4_0: the untextured draw's colour in v1, tested with v2. The vertex
 * shader is the textured draw's, which passes three attributes through. */
static const uint32_t osvgpu_d3d9_alpha_ps[] = {
    0x00000040u, 95u,
    0x03001062u, 0x001010f2u, 1u,                 /* dcl_input_ps linear v1.xyzw */
    0x03000862u, 0x001010f2u, 2u,                 /* dcl_input_ps constant v2.xyzw */
    0x03000065u, 0x001020f2u, 0u,                 /* dcl_output o0.xyzw */
    0x02000068u, 2u,                              /* dcl_temps 2 */
    0x05000036u, 0x001000f2u, 0u, 0x00101e46u, 1u, /* mov r0, v1 */
    OSVGPU_D3D9_ALPHA_TEST(2u),
    0x05000036u, 0x001020f2u, 0u, 0x00100e46u, 0u, /* mov o0, r0 */
    0x0100003eu,
};
/* vs_4_0: mov o0 (SV_Position), v0; mov o1, v1; mov o2, v2; mov o3, v3. */
static const uint32_t osvgpu_d3d9_alpha_textured_vs[] = {
    0x00010040u, 48u,
    0x0300005fu, 0x001010f2u, 0u,
    0x0300005fu, 0x001010f2u, 1u,
    0x0300005fu, 0x001010f2u, 2u,
    0x0300005fu, 0x001010f2u, 3u,
    0x04000067u, 0x001020f2u, 0u, 1u,             /* dcl_output_siv o0, position */
    0x03000065u, 0x001020f2u, 1u,
    0x03000065u, 0x001020f2u, 2u,
    0x03000065u, 0x001020f2u, 3u,
    0x05000036u, 0x001020f2u, 0u, 0x00101e46u, 0u,
    0x05000036u, 0x001020f2u, 1u, 0x00101e46u, 1u,
    0x05000036u, 0x001020f2u, 2u, 0x00101e46u, 2u,
    0x05000036u, 0x001020f2u, 3u, 0x00101e46u, 3u,
    0x0100003eu,
};
/* ps_4_0: the textured draw's colour, tested with v3. */
static const uint32_t osvgpu_d3d9_alpha_textured_ps[] = {
    0x00000040u, 138u,
    0x0300005au, 0x00106000u, 0u,                 /* dcl_sampler s0 */
    0x04001858u, 0x00107000u, 0u, 0x00005555u,    /* dcl_resource_texture2d t0 */
    0x03001062u, 0x001010f2u, 1u,                 /* dcl_input_ps linear v1.xyzw */
    0x03001062u, 0x001010f2u, 2u,                 /* dcl_input_ps linear v2.xyzw */
    0x03000862u, 0x001010f2u, 3u,                 /* dcl_input_ps constant v3.xyzw */
    0x03000065u, 0x001020f2u, 0u,                 /* dcl_output o0.xyzw */
    0x02000068u, 2u,                              /* dcl_temps 2 */
    /* sample r0, v2.xyxx, t0, s0 */
    0x09000045u, 0x001000f2u, 0u, 0x00101046u, 2u, 0x00107e46u, 0u, 0x00106000u, 0u,
    /* add r0, r0, l(-1) */
    0x0a000000u, 0x001000f2u, 0u, 0x00100e46u, 0u,
    0x00004002u, 0xbf800000u, 0xbf800000u, 0xbf800000u, 0xbf800000u,
    /* mad r0, r0, v2.zzzw, l(1) */
    0x0c000032u, 0x001000f2u, 0u, 0x00100e46u, 0u, 0x00101ea6u, 2u,
    0x00004002u, 0x3f800000u, 0x3f800000u, 0x3f800000u, 0x3f800000u,
    /* mul r0, r0, v1 */
    0x07000038u, 0x001000f2u, 0u, 0x00100e46u, 0u, 0x00101e46u, 1u,
    OSVGPU_D3D9_ALPHA_TEST(3u),
    0x05000036u, 0x001020f2u, 0u, 0x00100e46u, 0u, /* mov o0, r0 */
    0x0100003eu,
};
_Static_assert(ARRAYSIZE(osvgpu_d3d9_alpha_ps) == 95, "alpha shader length");
_Static_assert(ARRAYSIZE(osvgpu_d3d9_alpha_textured_vs) == 48, "alpha shader length");
_Static_assert(ARRAYSIZE(osvgpu_d3d9_alpha_textured_ps) == 138, "alpha shader length");

/* A device-private allocation (no runtime resource), resident for its life. */
static void release_internal(osvgpu_d3d9_device *device, osvgpu_d3d9_internal *buffer)
{
    HRESULT status = S_OK;
    BOOL finished = !buffer->submitted;
    if (buffer->allocation) {
        if (buffer->submitted && device->deallocate2) {
            D3DDDICB_DEALLOCATE2 synchronous = {
                .NumAllocations = 1, .HandleList = &buffer->allocation,
            };
            synchronous.Flags.SynchronousDestroy = 1;
            status = device->deallocate2(device->runtime_device, &synchronous);
            finished = TRUE;
        } else {
            const D3DDDICB_DEALLOCATE deallocate = {
                .NumAllocations = 1, .HandleList = &buffer->allocation,
            };
            status = device->deallocate(device->runtime_device, &deallocate);
        }
    }
    /* As for render targets: pages the GPU may still read are never freed. */
    if (buffer->pages && SUCCEEDED(status) && finished)
        VirtualFree(buffer->pages, 0, MEM_RELEASE);
    *buffer = (osvgpu_d3d9_internal){0};
}

/* The caller has allocated and filled buffer->pages, which desc names. */
static HRESULT publish_allocation(osvgpu_d3d9_device *device, osvgpu_d3d9_internal *buffer,
                                  osvgpu_umd_resource_desc desc)
{
    D3DDDI_ALLOCATIONINFO2 info = {
        .pSystemMem = buffer->pages, .pPrivateDriverData = &desc,
        .PrivateDriverDataSize = sizeof(desc),
    };
    D3DDDICB_ALLOCATE allocate = {.NumAllocations = 1, .pAllocationInfo2 = &info};
    HRESULT status = device->allocate(device->runtime_device, &allocate);
    if (FAILED(status) || !info.hAllocation) {
        /* The kernel may still hold the pages; without a handle they stay. */
        buffer->pages = NULL;
        return FAILED(status) ? status : E_FAIL;
    }
    buffer->allocation = info.hAllocation;
    status = make_allocation_resident(device, info.hAllocation);
    if (FAILED(status))
        release_internal(device, buffer);
    return status;
}

static HRESULT publish_internal(osvgpu_d3d9_device *device, osvgpu_d3d9_internal *buffer,
                                UINT used, UINT bytes)
{
    const osvgpu_umd_resource_desc desc = {
        .magic = OSVGPU_UMD_RESOURCE_MAGIC, .version = OSVGPU_UMD_RESOURCE_VERSION,
        .size = sizeof(desc), .width = used, .height = 1, .pitch = used,
        .flags = OSVGPU_UMD_RESOURCE_BUFFER, .allocation_bytes = bytes,
        .user_address = (UINT64)(ULONG_PTR)buffer->pages,
    };
    return publish_allocation(device, buffer, desc);
}

/* Submits one packet, behind `header` if that has any bytes, with its
 * allocation list. The caller marks the allocations as submitted first. */
static HRESULT submit_wrapped(osvgpu_d3d9_device *device, const void *header,
                              UINT header_bytes, const void *packet, UINT bytes,
                              const D3DKMT_HANDLE *allocations, UINT writes, UINT count)
{
    if (!device->render || !device->command_buffer ||
        device->command_buffer_size < header_bytes + bytes ||
        !device->allocation_list || device->allocation_list_size < count)
        return D3DERR_NOTAVAILABLE;
    for (UINT i = 0; i < count; ++i)
        device->allocation_list[i] = (D3DDDI_ALLOCATIONLIST){
            .hAllocation = allocations[i], .WriteOperation = (writes >> i) & 1u,
        };
    if (header_bytes)
        memcpy(device->command_buffer, header, header_bytes);
    memcpy((BYTE *)device->command_buffer + header_bytes, packet, bytes);
    D3DDDICB_RENDER render = {
        .CommandLength = header_bytes + bytes, .NumAllocations = count,
        .hContext = device->context,
    };
    HRESULT status = device->render(device->runtime_device, &render);
    if (FAILED(status)) return status;
    device->command_buffer = render.pNewCommandBuffer;
    device->command_buffer_size = render.NewCommandBufferSize;
    device->allocation_list = render.pNewAllocationList;
    device->allocation_list_size = render.NewAllocationListSize;
    return status;
}

static HRESULT submit_packet(osvgpu_d3d9_device *device, const void *packet, UINT bytes,
                             const D3DKMT_HANDLE *allocations, UINT writes, UINT count)
{
    return submit_wrapped(device, NULL, 0, packet, bytes, allocations, writes, count);
}

/* Occlusion queries. Each report is 16 bytes. */
#define OSVGPU_D3D9_SAMPLE_REPORTS 4096u
#define OSVGPU_D3D9_SAMPLE_RING_BYTES \
    (OSVGPU_D3D9_SAMPLE_REPORTS * (UINT)sizeof(struct osvgpu_sample_report))
/* A count no draw can reach, in a report the GPU has not written. */
#define OSVGPU_D3D9_NO_SAMPLES UINT64_MAX
/* Past the display watchdog's two seconds, after which the context is lost. */
#define OSVGPU_D3D9_RING_WAIT_MS 10000u

static HRESULT prepare_sample_ring(osvgpu_d3d9_device *device)
{
    if (device->sample_ring.allocation) return S_OK;
    if (!device->allocate || !device->deallocate) return D3DERR_NOTAVAILABLE;
    device->sample_ring.pages = VirtualAlloc(NULL, OSVGPU_D3D9_SAMPLE_RING_BYTES,
        MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!device->sample_ring.pages) return E_OUTOFMEMORY;
    const HRESULT status = publish_internal(device, &device->sample_ring,
        OSVGPU_D3D9_SAMPLE_RING_BYTES, OSVGPU_D3D9_SAMPLE_RING_BYTES);
    if (FAILED(status) && device->sample_ring.pages && !device->sample_ring.allocation) {
        VirtualFree(device->sample_ring.pages, 0, MEM_RELEASE);
        device->sample_ring.pages = NULL;
    }
    return status;
}

/* Adds to the query the reports of its draws before `upto` that it does not
 * hold yet. The GPU must have finished those draws. */
static void collect_samples(const osvgpu_d3d9_device *device, osvgpu_d3d9_query *query,
                            UINT64 upto)
{
    const volatile struct osvgpu_sample_report *reports = device->sample_ring.pages;
    MemoryBarrier();
    for (; query->first < upto; ++query->first) {
        const UINT64 samples = reports[query->first % OSVGPU_D3D9_SAMPLE_REPORTS].samples;
        if (samples == OSVGPU_D3D9_NO_SAMPLES)
            query->lost = TRUE;
        else
            query->samples += samples;
    }
}

/* Makes the next report free. When every one is taken, waits for the context
 * and moves all of them into the queries that own them. */
static HRESULT reserve_sample_report(osvgpu_d3d9_device *device)
{
    if (device->next_counted - device->oldest_counted < OSVGPU_D3D9_SAMPLE_REPORTS)
        return S_OK;
    HANDLE done;
    const HRESULT status = signal_context(device, &done);
    if (FAILED(status)) return status;
    const DWORD waited = WaitForSingleObject(done, OSVGPU_D3D9_RING_WAIT_MS);
    CloseHandle(done);
    if (waited != WAIT_OBJECT_0) return E_FAIL;
    for (osvgpu_d3d9_query *query = device->queries; query; query = query->next)
        if (query->type == D3DDDIQUERYTYPE_OCCLUSION)
            collect_samples(device, query,
                            query->counting ? device->next_counted : query->end);
    device->oldest_counted = device->next_counted;
    return S_OK;
}

/* Submits a draw packet. While an occlusion query is counting it goes behind
 * the counted-draw header, with the report ring last in the list; the caller
 * has reserved the report. */
static HRESULT submit_counted(osvgpu_d3d9_device *device, const void *packet, UINT bytes,
                              const D3DKMT_HANDLE *allocations, UINT writes, UINT count)
{
    if (!device->counting_queries)
        return submit_packet(device, packet, bytes, allocations, writes, count);
    D3DKMT_HANDLE listed[8];
    if (count >= ARRAYSIZE(listed)) return E_UNEXPECTED;
    memcpy(listed, allocations, count * sizeof(listed[0]));
    listed[count] = device->sample_ring.allocation;
    const UINT report = (UINT)(device->next_counted % OSVGPU_D3D9_SAMPLE_REPORTS);
    const struct osvgpu_wddm_counted_draw header = {
        .magic = OSVGPU_WDDM_COMMAND_MAGIC, .version = OSVGPU_WDDM_COMMAND_VERSION,
        .size = (UINT)sizeof(header) + bytes,
        .operation = OSVGPU_WDDM_COMMAND_COUNTED_DRAW,
        .report_offset = report * (UINT)sizeof(struct osvgpu_sample_report),
    };
    volatile struct osvgpu_sample_report *reports = device->sample_ring.pages;
    reports[report].samples = OSVGPU_D3D9_NO_SAMPLES;
    MemoryBarrier();
    device->sample_ring.submitted = TRUE;
    const HRESULT status = submit_wrapped(device, &header, sizeof(header), packet, bytes,
        listed, writes | (1u << count), count + 1u);
    /* A draw that was not submitted counts nothing and leaves the report free. */
    if (SUCCEEDED(status))
        ++device->next_counted;
    return status;
}

/* Asks the GPU to write its time into the query's report, after the work before
 * it. The marker, written inverted first, tells this report from an old one. */
static HRESULT submit_timestamp(osvgpu_d3d9_device *device, osvgpu_d3d9_internal *report,
                                UINT marker)
{
    if (!report->allocation) {
        report->pages = VirtualAlloc(NULL, OSVGPU_PAGE_BYTES, MEM_RESERVE | MEM_COMMIT,
                                     PAGE_READWRITE);
        if (!report->pages) return E_OUTOFMEMORY;
        const HRESULT published = publish_internal(device, report, OSVGPU_PAGE_BYTES,
                                                   OSVGPU_PAGE_BYTES);
        if (FAILED(published)) return published;
    }
    volatile struct osvgpu_timestamp_report *at = report->pages;
    at->marker = ~marker;
    MemoryBarrier();
    const struct osvgpu_wddm_timestamp packet = {
        .magic = OSVGPU_WDDM_COMMAND_MAGIC, .version = OSVGPU_WDDM_COMMAND_VERSION,
        .size = sizeof(packet), .operation = OSVGPU_WDDM_COMMAND_TIMESTAMP,
        .marker = marker,
    };
    report->submitted = TRUE;
    return submit_packet(device, &packet, sizeof(packet), &report->allocation, 1u, 1u);
}

static HRESULT prepare_tiled_target(osvgpu_d3d9_device *device,
                                    osvgpu_d3d9_resource *target)
{
    if (target->tiled.allocation) return S_OK;
    /* A render target has one level; a chain's copy has all of them. */
    const UINT levels = target->levels ? target->levels : 1;
    struct osvgpu_mip_layout layout;
    if (osvgpu_color_mip_layout_make(target->wddm_format, target->width, target->height,
                                     levels, &layout))
        return D3DERR_NOTAVAILABLE;
    const UINT bytes = (layout.bytes + OSVGPU_PAGE_BYTES - 1u) & ~(OSVGPU_PAGE_BYTES - 1u);
    target->tiled.pages = VirtualAlloc(NULL, bytes, MEM_RESERVE | MEM_COMMIT,
                                       PAGE_READWRITE);
    if (!target->tiled.pages) return E_OUTOFMEMORY;
    const osvgpu_umd_resource_desc desc = {
        .magic = OSVGPU_UMD_RESOURCE_MAGIC, .version = OSVGPU_UMD_RESOURCE_VERSION,
        .size = sizeof(desc), .width = layout.levels[0].width,
        .height = layout.levels[0].height, .pitch = layout.levels[0].row_bytes,
        .format = target->wddm_format,
        .flags = OSVGPU_UMD_RESOURCE_TILED_MIPS | (levels << OSVGPU_UMD_RESOURCE_MIP_SHIFT),
        .allocation_bytes = bytes,
        .user_address = (UINT64)(ULONG_PTR)target->tiled.pages,
    };
    target->tiled_pitch = desc.pitch;
    return publish_allocation(device, &target->tiled, desc);
}

/* A mip filter reads across levels, which needs them in one block-linear
 * texture; the chain itself is linear. This fills the chain's block-linear copy
 * from it, one copy per level: level 0 with the level copy, whose source is the
 * linear surface at the allocation's start, and each smaller level with the
 * copy that names a source level (card #296). It is done again before every
 * mip-filtered draw, so no write of the chain can leave the copy stale. */
static HRESULT fill_mip_copy(osvgpu_d3d9_device *device, osvgpu_d3d9_resource *texture)
{
    HRESULT status = prepare_tiled_target(device, texture);
    for (UINT level = 0; SUCCEEDED(status) && level < texture->levels; ++level) {
        const osvgpu_d3d9_resource *at = level_of(texture, level);
        const UINT bytes = level ? (UINT)sizeof(osvgpu_wddm_level_source_copy) :
            (UINT)sizeof(osvgpu_wddm_level_copy);
        const osvgpu_wddm_level_source_copy command = {
            .level = {
                .copy = {OSVGPU_WDDM_COMMAND_MAGIC, OSVGPU_WDDM_COMMAND_VERSION, bytes,
                         OSVGPU_WDDM_COMMAND_COPY_COLOR_LEVEL, 0, 0, 0, 0,
                         at->width, at->height},
                .destination_level = level,
            },
            .source_level = level, /* not part of level 0's shorter packet */
        };
        const D3DKMT_HANDLE copied[2] = {texture->allocation, texture->tiled.allocation};
        texture->submitted = texture->tiled.submitted = TRUE; /* Even if the call fails. */
        status = submit_packet(device, &command, bytes, copied, 2u, 2);
    }
    return status;
}

/* The same packaged compiler the Direct3D 10/11 paths load, from the
 * directory of this module. It stays loaded (card #67). */
static HRESULT load_compiler(osvgpu_d3d9_device *device)
{
    static const WCHAR name[] = L"osvgpu-shader-compiler.dll";
    HMODULE self, module;
    WCHAR path[MAX_PATH];
    if (device->compile) return S_OK;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            (LPCWSTR)osvgpu_d3d9_vs, &self))
        return HRESULT_FROM_WIN32(GetLastError());
    DWORD length = GetModuleFileNameW(self, path, MAX_PATH);
    if (!length || length >= MAX_PATH) return E_FAIL;
    while (length && path[length - 1] != L'\\' && path[length - 1] != L'/')
        --length;
    if (length + ARRAYSIZE(name) > MAX_PATH) return E_FAIL;
    memcpy(path + length, name, sizeof(name));
    module = LoadLibraryExW(path, NULL,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!module) return HRESULT_FROM_WIN32(GetLastError());
    FARPROC compile = GetProcAddress(module, "osvgpu_compiler_compile");
    FARPROC free_program = GetProcAddress(module, "osvgpu_compiler_free");
    if (!compile || !free_program) {
        FreeLibrary(module);
        return HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
    }
    HMODULE pinned;
    (void)GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
        GET_MODULE_HANDLE_EX_FLAG_PIN, (LPCWSTR)(ULONG_PTR)compile, &pinned);
    memcpy(&device->compile, &compile, sizeof(device->compile));
    memcpy(&device->free_program, &free_program, sizeof(device->free_program));
    return S_OK;
}

static HRESULT build_program(osvgpu_d3d9_device *device, UINT stage,
                             const uint32_t *code, UINT dwords,
                             const struct osvgpu_compiler_signature *inputs, UINT input_count,
                             const struct osvgpu_compiler_signature *outputs, UINT output_count,
                             UINT samplers, osvgpu_d3d9_program *program)
{
    const struct osvgpu_compile_request request = {
        .size = sizeof(request), .abi = OSVGPU_COMPILER_ABI, .stage = stage, .sm = 89,
        .dwords = dwords, .code = code, .inputs = inputs, .input_count = input_count,
        .outputs = outputs, .output_count = output_count,
        .flags = OSVGPU_COMPILE_BOUND_CBUFS | OSVGPU_COMPILE_BOUND_TEXTURES |
            OSVGPU_COMPILE_ZERO_BASED_VERTEX_ID | OSVGPU_COMPILE_BUFFER_LOADS,
    };
    struct osvgpu_compiled_program compiled = {
        .size = sizeof(compiled), .abi = OSVGPU_COMPILER_ABI,
    };
    char error[256] = {0};
    const int result = device->compile(&request, &compiled, error, sizeof(error));
    if (result)
        return result == OSVGPU_COMPILE_NOMEM ? E_OUTOFMEMORY : E_FAIL;
    HRESULT status = E_FAIL;
    size_t bytes = 0, used = 0;
    /* A combiner may name the texel and not depend on it (the alpha of an
     * X8R8G8B8 one, say); the compiler then drops the sample. */
    if (compiled.code && compiled.gprs && compiled.gprs <= 255 && !compiled.local_bytes &&
        !compiled.cb_mask && !(compiled.sampler_mask & ~samplers) &&
        !(compiled.srv_mask[0] & ~samplers) && !compiled.srv_mask[1] &&
        !compiled.srv_mask[2] && !compiled.srv_mask[3] &&
        !osvgpu_shader_image_size(compiled.code_bytes, OSVGPU_D3D9_VERTEX_BYTES, &bytes)) {
        program->buffer.pages = VirtualAlloc(NULL, bytes, MEM_RESERVE | MEM_COMMIT,
                                             PAGE_READWRITE);
        if (!program->buffer.pages) {
            status = E_OUTOFMEMORY;
        } else if (!osvgpu_shader_image_pack(compiled.sph, compiled.code, compiled.code_bytes,
                       program->buffer.pages, bytes, &used)) {
            program->code_bytes = compiled.code_bytes;
            program->gprs = compiled.gprs;
            status = publish_internal(device, &program->buffer, (UINT)used, (UINT)bytes);
        }
        if (FAILED(status) && program->buffer.pages && !program->buffer.allocation) {
            VirtualFree(program->buffer.pages, 0, MEM_RELEASE);
            program->buffer.pages = NULL;
        }
    }
    device->free_program(&compiled);
    return status;
}

static void release_pipeline(osvgpu_d3d9_device *device)
{
    release_internal(device, &device->vs.buffer);
    release_internal(device, &device->ps.buffer);
    release_internal(device, &device->textured_vs.buffer);
    release_internal(device, &device->textured_ps.buffer);
    release_internal(device, &device->alpha_ps.buffer);
    release_internal(device, &device->alpha_textured_vs.buffer);
    release_internal(device, &device->alpha_textured_ps.buffer);
    for (UINT i = 0; i < ARRAYSIZE(device->combiner_vs); ++i)
        release_internal(device, &device->combiner_vs[i].buffer);
    for (UINT i = 0; i < ARRAYSIZE(device->combiners); ++i)
        release_internal(device, &device->combiners[i].ps.buffer);
    release_internal(device, &device->vertices);
}

static HRESULT prepare_pipeline(osvgpu_d3d9_device *device)
{
    static const struct osvgpu_compiler_signature
        vs_in[] = {{0, 0, 0xf}, {0, 1, 0xf}},
        vs_out[] = {{1, 0, 0xf}, {0, 1, 0xf}},
        ps_in[] = {{0, 1, 0xf}},
        ps_out[] = {{0, 0, 0xf}};
    if (device->vertices.allocation) return S_OK;
    if (!device->allocate || !device->deallocate) return D3DERR_NOTAVAILABLE;
    HRESULT status = load_compiler(device);
    if (SUCCEEDED(status))
        status = build_program(device, OSVGPU_SHADER_VERTEX, osvgpu_d3d9_vs,
            ARRAYSIZE(osvgpu_d3d9_vs), vs_in, 2, vs_out, 2, 0, &device->vs);
    if (SUCCEEDED(status))
        status = build_program(device, OSVGPU_SHADER_PIXEL, osvgpu_d3d9_ps,
            ARRAYSIZE(osvgpu_d3d9_ps), ps_in, 1, ps_out, 1, 0, &device->ps);
    if (SUCCEEDED(status)) {
        device->vertices.pages = VirtualAlloc(NULL, OSVGPU_D3D9_VERTEX_BYTES,
            MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        status = device->vertices.pages ?
            publish_internal(device, &device->vertices, OSVGPU_D3D9_VERTEX_BYTES,
                             OSVGPU_D3D9_VERTEX_BYTES) : E_OUTOFMEMORY;
    }
    if (FAILED(status))
        release_pipeline(device);
    return status;
}

/* Built on the first textured draw, after prepare_pipeline. */
static HRESULT prepare_textured_pipeline(osvgpu_d3d9_device *device)
{
    static const struct osvgpu_compiler_signature
        vs_in[] = {{0, 0, 0xf}, {0, 1, 0xf}, {0, 2, 0xf}},
        vs_out[] = {{1, 0, 0xf}, {0, 1, 0xf}, {0, 2, 0xf}},
        ps_in[] = {{0, 1, 0xf}, {0, 2, 0xf}},
        ps_out[] = {{0, 0, 0xf}};
    HRESULT status = S_OK;
    if (!device->textured_vs.buffer.allocation)
        status = build_program(device, OSVGPU_SHADER_VERTEX, osvgpu_d3d9_textured_vs,
            ARRAYSIZE(osvgpu_d3d9_textured_vs), vs_in, 3, vs_out, 3, 0,
            &device->textured_vs);
    if (SUCCEEDED(status) && !device->textured_ps.buffer.allocation)
        status = build_program(device, OSVGPU_SHADER_PIXEL, osvgpu_d3d9_textured_ps,
            ARRAYSIZE(osvgpu_d3d9_textured_ps), ps_in, 2, ps_out, 1, 1,
            &device->textured_ps);
    return status;
}

/* One channel of the stage's combiner. The operations and arguments covered all
 * come to a product of the texel and the diffuse colour, each taken or not. */
static BOOL combiner(DWORD operation, DWORD first, DWORD second, BOOL *texture,
                     BOOL *diffuse)
{
    DWORD arguments[2] = {first, second};
    UINT from = 0, to = 2;
    if (operation == D3DTOP_SELECTARG1) to = 1;
    else if (operation == D3DTOP_SELECTARG2) from = 1;
    else if (operation != D3DTOP_MODULATE) return FALSE;
    *texture = *diffuse = FALSE;
    for (UINT i = from; i < to; ++i) {
        BOOL *taken;
        if (arguments[i] == D3DTA_TEXTURE) taken = texture;
        /* At stage 0 the current colour is the diffuse one. */
        else if (arguments[i] == D3DTA_DIFFUSE || arguments[i] == D3DTA_CURRENT)
            taken = diffuse;
        else return FALSE;
        if (*taken) return FALSE; /* a square */
        *taken = TRUE;
    }
    return TRUE;
}

/* What the pixel is made of. texture is NULL for a draw that samples nothing.
 * Without general, the pixel is a product of the texel and the diffuse colour,
 * each taken as the four flags say; with it, combiner says what it is. */
typedef struct osvgpu_d3d9_stage {
    osvgpu_d3d9_resource *texture;
    BOOL color_texture, color_diffuse, alpha_texture, alpha_diffuse;
    BOOL general;
    /* The diffuse colour stands for stages that were not looked at: stage 0 is
     * not covered, or it is a product that reads no texture and stage 1 is on.
     * A draw that adds the specular colour is then refused. */
    BOOL unchecked;
    osvgpu_d3d9_combiner combiner;
    struct osvgpu_texture_sampler sampler;
    UINT level; /* The one level sampled; 0 is the whole texture's first. */
} osvgpu_d3d9_stage;

/* Whether smaller level `level` of the chain lies where the miniport works it
 * out to be from the allocation's dimensions. */
static BOOL level_at_its_place(const osvgpu_d3d9_resource *texture, DWORD level)
{
    uint64_t offset;
    uint32_t width, height, pitch;
    const osvgpu_d3d9_resource *at = &texture->mips[level - 1u];
    return !osvgpu_linear_level_make(texture->width, texture->height, level, &offset,
               &width, &height, &pitch) &&
        offset == at->offset && width == at->width && height == at->height &&
        pitch == at->pitch;
}

/* D3DSAMP_MAXMIPLEVEL with no mip filter samples that level alone. The packet
 * names the level, so the chain has to lie where the miniport looks. */
static BOOL level_can_be_named(const osvgpu_d3d9_device *device,
    const osvgpu_d3d9_resource *texture, DWORD level)
{
    return device->level_views && level < texture->levels &&
        level_at_its_place(texture, level);
}

/* A mip filter on a chain is taken for a point or linear one on a chain whose
 * levels lie where the miniport's level copy looks. Every format a stage samples
 * has 32-bit texels at each level in video memory: those of a narrow or
 * compressed format were converted as they were written. */
static BOOL chain_can_be_mip_filtered(const osvgpu_d3d9_device *device,
    const osvgpu_d3d9_resource *texture)
{
    const DWORD *state = device->stage;
    const DWORD filter = state[D3DDDITSS_MIPFILTER];
    if (!device->mip_copies || (filter != D3DTEXF_POINT && filter != D3DTEXF_LINEAR))
        return FALSE;
    for (UINT level = 1; level < texture->levels; ++level)
        if (!level_at_its_place(texture, level))
            return FALSE;
    return TRUE;
}

/* D3DSAMP_MIPMAPLODBIAS, a float in the state's bits, as the packet's bias in
 * 256ths, rounded as the Direct3D 10/11 path rounds its own. FALSE for what the
 * packet cannot hold, a NaN among it. */
static BOOL mip_lod_bias(DWORD bits, int32_t *out)
{
    float bias;
    memcpy(&bias, &bits, sizeof(bias));
    if (!(bias >= -16.0f && bias <= 15.99609375f))
        return FALSE;
    *out = (int32_t)(bias * 256.0 + (bias < 0.0f ? -0.5 : 0.5));
    return TRUE;
}

static BOOL vertex_elements(const osvgpu_d3d9_decl *decl, BOOL specular, UINT *position,
                            UINT *color, UINT *second, UINT *coord);

/* Whether a stage may read D3DTA_SPECULAR: the vertex has one second colour of
 * type D3DCOLOR, and either a texture is bound (card #268) or stage 1 is off
 * (card #292). Anywhere else such a stage stays not covered: with a texture
 * bound it is refused, and without one the diffuse colour is drawn. (With
 * stage 1 on, a covered stage on a bound texture is refused further on; one
 * without a texture is left uncovered so that it is still drawn, not refused.) */
static BOOL specular_argument_allowed(const osvgpu_d3d9_device *device)
{
    UINT position, color, second, coord;
    return (device->texture || device->second_stage_operation == D3DTOP_DISABLE) &&
        vertex_elements(device->decl, TRUE, &position, &color, &second, &coord) &&
        second != UINT_MAX;
}

static HRESULT texture_stage(const osvgpu_d3d9_device *device, osvgpu_d3d9_stage *stage)
{
    const DWORD *state = device->stage;
    *stage = (osvgpu_d3d9_stage){.color_diffuse = TRUE, .alpha_diffuse = TRUE};
    if (state[D3DDDITSS_COLOROP] == D3DTOP_DISABLE) return S_OK;
    BOOL color_texture = FALSE, color_diffuse = TRUE;
    BOOL alpha_texture = FALSE, alpha_diffuse = TRUE;
    const BOOL product =
        combiner(state[D3DDDITSS_COLOROP], state[D3DDDITSS_COLORARG1],
                 state[D3DDDITSS_COLORARG2], &color_texture, &color_diffuse) &&
        /* A disabled alpha operation keeps the diffuse alpha. */
        (state[D3DDDITSS_ALPHAOP] == D3DTOP_DISABLE ||
         combiner(state[D3DDDITSS_ALPHAOP], state[D3DDDITSS_ALPHAARG1],
                  state[D3DDDITSS_ALPHAARG2], &alpha_texture, &alpha_diffuse));
    const uint32_t color_arguments[3] = {state[D3DDDITSS_COLORARG0],
        state[D3DDDITSS_COLORARG1], state[D3DDDITSS_COLORARG2]};
    const uint32_t alpha_arguments[3] = {state[D3DDDITSS_ALPHAARG0],
        state[D3DDDITSS_ALPHAARG1], state[D3DDDITSS_ALPHAARG2]};
    osvgpu_d3d9_combiner key;
    const BOOL covered = osvgpu_d3d9_combiner_make_from(state[D3DDDITSS_COLOROP],
        color_arguments, state[D3DDDITSS_ALPHAOP], alpha_arguments,
        specular_argument_allowed(device) ? OSVGPU_D3D9_TA_SPECULAR :
            OSVGPU_D3D9_TA_TFACTOR, &key);
    if (!device->texture) {
        /* With no texture bound, a stage that reads one is left out and the
         * pixel is the diffuse colour. So is one that is not covered, which
         * was never refused without a texture. */
        if (product || !covered ||
            osvgpu_d3d9_combiner_reads(&key, OSVGPU_D3D9_TA_TEXTURE)) {
            stage->unchecked = product ?
                !color_texture && !alpha_texture &&
                    device->second_stage_operation != D3DTOP_DISABLE :
                !covered;
            return S_OK;
        }
    }
    if (!product && !covered) return D3DERR_NOTAVAILABLE;
    if (device->second_stage_operation != D3DTOP_DISABLE)
        return D3DERR_NOTAVAILABLE;
    if (product) {
        stage->color_diffuse = color_diffuse;
        stage->alpha_diffuse = alpha_diffuse;
        if (!color_texture && !alpha_texture) return S_OK;
    } else {
        stage->general = TRUE;
        stage->combiner = key;
        if (!osvgpu_d3d9_combiner_reads(&key, OSVGPU_D3D9_TA_TEXTURE)) return S_OK;
    }

    osvgpu_d3d9_resource *texture = find_resource((HANDLE)device, device->texture);
    if (!texture || !texture->allocation || texture->buffer || texture->volume ||
        texture->opened || texture->depth_surface ||
        (texture->format != D3DDDIFMT_A8R8G8B8 && texture->format != D3DDDIFMT_X8R8G8B8 &&
         !widened_texel_bytes(texture->format) && !block_bytes(texture->format)))
        return D3DERR_NOTAVAILABLE;
    const DWORD minify = state[D3DDDITSS_MINFILTER], magnify = state[D3DDDITSS_MAGFILTER];
    const DWORD u = state[D3DDDITSS_ADDRESSU], v = state[D3DDDITSS_ADDRESSV];
    /* D3DSAMP_MAXMIPLEVEL is the largest level that may be sampled, and a level
     * the chain does not have is refused. Without a mip filter that one level is
     * sampled. With one, the draw reads the chain's block-linear copy, and the
     * level and the LOD bias go into the sampler: its smallest LOD and its bias.
     * A texture of one level has no smaller one to ask for or to filter to. */
    const BOOL filtered = texture->levels > 1 &&
        state[D3DDDITSS_MIPFILTER] != D3DTEXF_NONE;
    const DWORD largest = texture->levels > 1 ? state[D3DDDITSS_MAXMIPLEVEL] : 0;
    int32_t bias = 0;
    if ((filtered && (!chain_can_be_mip_filtered(device, texture) ||
                      largest >= texture->levels ||
                      !mip_lod_bias(state[D3DDDITSS_MIPMAPLODBIAS], &bias))) ||
        (!filtered && largest && !level_can_be_named(device, texture, largest)) ||
        (minify != D3DTEXF_POINT && minify != D3DTEXF_LINEAR) ||
        (magnify != D3DTEXF_POINT && magnify != D3DTEXF_LINEAR) ||
        u < D3DTADDRESS_WRAP || u > D3DTADDRESS_CLAMP ||
        v < D3DTADDRESS_WRAP || v > D3DTADDRESS_CLAMP ||
        state[D3DDDITSS_TEXCOORDINDEX] || state[D3DDDITSS_TEXTURETRANSFORMFLAGS] ||
        state[D3DDDITSS_SRGBTEXTURE])
        return D3DERR_NOTAVAILABLE;
    stage->texture = texture;
    stage->level = filtered ? 0 : largest;
    OSVGPU_D3D9_TRACE("D3D9Mip alloc level max filter", texture->allocation,
        stage->level, state[D3DDDITSS_MAXMIPLEVEL], state[D3DDDITSS_MIPFILTER]);
    stage->color_texture = color_texture;
    stage->alpha_texture = alpha_texture;
    /* D3DTADDRESS wrap, mirror and clamp have the packet's values. */
    stage->sampler = (struct osvgpu_texture_sampler){
        .min_linear = minify == D3DTEXF_LINEAR, .mag_linear = magnify == D3DTEXF_LINEAR,
        .address_u = u, .address_v = v, .address_w = D3DTADDRESS_CLAMP,
        /* The packet's none, point and linear: 0, 1 and 2. */
        .mip_filter = !filtered ? 0u : state[D3DDDITSS_MIPFILTER] == D3DTEXF_LINEAR ? 2u : 1u,
        .min_lod = filtered ? largest << 8 : 0u,
        .max_lod = 4095,
        .lod_bias = bias,
    };
    return S_OK;
}

/* Built on the first draw with an alpha test, after the pipeline the draw would
 * use without one. */
static HRESULT prepare_alpha_pipeline(osvgpu_d3d9_device *device, BOOL textured)
{
    static const struct osvgpu_compiler_signature
        vs_in[] = {{0, 0, 0xf}, {0, 1, 0xf}, {0, 2, 0xf}, {0, 3, 0xf}},
        vs_out[] = {{1, 0, 0xf}, {0, 1, 0xf}, {0, 2, 0xf}, {0, 3, 0xf}},
        ps_in[] = {{0, 1, 0xf}, {0, 2, 0xf}, {0, 3, 0xf}},
        ps_out[] = {{0, 0, 0xf}};
    HRESULT status = S_OK;
    if (!textured) {
        if (!device->alpha_ps.buffer.allocation)
            status = build_program(device, OSVGPU_SHADER_PIXEL, osvgpu_d3d9_alpha_ps,
                ARRAYSIZE(osvgpu_d3d9_alpha_ps), ps_in, 2, ps_out, 1, 0,
                &device->alpha_ps);
        return status;
    }
    if (!device->alpha_textured_vs.buffer.allocation)
        status = build_program(device, OSVGPU_SHADER_VERTEX, osvgpu_d3d9_alpha_textured_vs,
            ARRAYSIZE(osvgpu_d3d9_alpha_textured_vs), vs_in, 4, vs_out, 4, 0,
            &device->alpha_textured_vs);
    if (SUCCEEDED(status) && !device->alpha_textured_ps.buffer.allocation)
        status = build_program(device, OSVGPU_SHADER_PIXEL, osvgpu_d3d9_alpha_textured_ps,
            ARRAYSIZE(osvgpu_d3d9_alpha_textured_ps), ps_in, 3, ps_out, 1, 1,
            &device->alpha_textured_ps);
    return status;
}

/* The specular colour is added by the combiner's shader, so a draw that adds one
 * takes that path whatever stage 0 is. A product keeps its own states there,
 * which read the diffuse colour as it is; a stage that samples nothing here
 * leaves the diffuse colour. */
static void add_specular(const DWORD *state, osvgpu_d3d9_stage *stage)
{
    const uint32_t color_arguments[3] = {state[D3DDDITSS_COLORARG0],
        state[D3DDDITSS_COLORARG1], state[D3DDDITSS_COLORARG2]};
    const uint32_t alpha_arguments[3] = {state[D3DDDITSS_ALPHAARG0],
        state[D3DDDITSS_ALPHAARG1], state[D3DDDITSS_ALPHAARG2]};
    osvgpu_d3d9_specular_combiner(stage->general, stage->texture != NULL,
        state[D3DDDITSS_COLOROP], color_arguments, state[D3DDDITSS_ALPHAOP],
        alpha_arguments, &stage->combiner);
    if (!stage->general) {
        stage->general = TRUE;
        stage->color_diffuse = stage->alpha_diffuse = TRUE;
    }
}

/* Built on the first draw that uses a combiner, after prepare_pipeline. */
static HRESULT prepare_combiner_pipeline(osvgpu_d3d9_device *device,
    const osvgpu_d3d9_combiner *key, BOOL texture_alpha_one, BOOL alpha_test,
    osvgpu_d3d9_program **vs, osvgpu_d3d9_program **ps)
{
    static const struct osvgpu_compiler_signature
        vs_in[] = {{0, 0, 0xf}, {0, 1, 0xf}, {0, 2, 0xf}, {0, 3, 0xf}, {0, 4, 0xf},
                   {0, 5, 0xf}},
        vs_out[] = {{1, 0, 0xf}, {0, 1, 0xf}, {0, 2, 0xf}, {0, 3, 0xf}, {0, 4, 0xf},
                    {0, 5, 0xf}},
        ps_in[] = {{0, 1, 0xf}, {0, 2, 0xf}, {0, 3, 0xf}, {0, 4, 0xf}, {0, 5, 0xf}},
        ps_out[] = {{0, 0, 0xf}};
    uint32_t code[OSVGPU_D3D9_COMBINER_TOKENS];
    const UINT attributes = 4u + (osvgpu_d3d9_combiner_takes_specular(key) ? 1u : 0u) +
        (alpha_test ? 1u : 0u);
    *vs = &device->combiner_vs[attributes - 4u];
    if (!(*vs)->buffer.allocation) {
        const UINT dwords = osvgpu_d3d9_passthrough_vs(attributes, code);
        const HRESULT status = build_program(device, OSVGPU_SHADER_VERTEX, code, dwords,
            vs_in, attributes, vs_out, attributes, 0, *vs);
        if (FAILED(status)) return status;
    }
    for (UINT i = 0; i < ARRAYSIZE(device->combiners); ++i) {
        osvgpu_d3d9_combiner_program *entry = &device->combiners[i];
        if (entry->ps.buffer.allocation && !memcmp(&entry->key, key, sizeof(*key)) &&
            entry->texture_alpha_one == (BYTE)texture_alpha_one &&
            entry->alpha_test == (BYTE)alpha_test) {
            *ps = &entry->ps;
            return S_OK;
        }
    }
    unsigned test_dwords;
    const uint32_t *test = osvgpu_d3d9_combiner_alpha_test(key, &test_dwords);
    const UINT dwords = osvgpu_d3d9_combiner_ps(key, texture_alpha_one,
        alpha_test ? test : NULL, alpha_test ? test_dwords : 0, code);
    osvgpu_d3d9_combiner_program *entry = &device->combiners[device->next_combiner];
    device->next_combiner = (device->next_combiner + 1u) % ARRAYSIZE(device->combiners);
    release_internal(device, &entry->ps.buffer);
    entry->key = *key;
    entry->texture_alpha_one = (BYTE)texture_alpha_one;
    entry->alpha_test = (BYTE)alpha_test;
    *ps = &entry->ps;
    return build_program(device, OSVGPU_SHADER_PIXEL, code, dwords, ps_in,
        attributes - 1u, ps_out, 1,
        osvgpu_d3d9_combiner_reads(key, OSVGPU_D3D9_TA_TEXTURE), &entry->ps);
}

/* The packet takes the Direct3D 10 values, which Direct3D 9's factors 1..11,
 * BLENDFACTOR and INVBLENDFACTOR share. The two legacy BOTH factors and the
 * second-source ones are not covered. */
static BOOL blend_factor(DWORD factor, BOOL alpha_channel, BOOL destination_alpha,
                         uint32_t *out)
{
    if ((factor < D3DBLEND_ZERO || factor > D3DBLEND_SRCALPHASAT) &&
        factor != D3DBLEND_BLENDFACTOR && factor != D3DBLEND_INVBLENDFACTOR)
        return FALSE;
    if (alpha_channel) {
        /* In the alpha channel a colour factor means its alpha. */
        if (factor == D3DBLEND_SRCCOLOR) factor = D3DBLEND_SRCALPHA;
        else if (factor == D3DBLEND_INVSRCCOLOR) factor = D3DBLEND_INVSRCALPHA;
        else if (factor == D3DBLEND_DESTCOLOR) factor = D3DBLEND_DESTALPHA;
        else if (factor == D3DBLEND_INVDESTCOLOR) factor = D3DBLEND_INVDESTALPHA;
        else if (factor == D3DBLEND_SRCALPHASAT) factor = D3DBLEND_ONE;
    }
    if (!destination_alpha) {
        /* An X8R8G8B8 target reads as alpha one, but is stored with alpha. */
        if (factor == D3DBLEND_DESTALPHA) factor = D3DBLEND_ONE;
        else if (factor == D3DBLEND_INVDESTALPHA ||
                 factor == D3DBLEND_SRCALPHASAT) factor = D3DBLEND_ZERO;
    }
    *out = factor;
    return TRUE;
}

static BOOL blend_state(const DWORD *state, D3DDDIFORMAT target,
                        struct osvgpu_draw_blend *blend)
{
    *blend = (struct osvgpu_draw_blend){
        .write_mask = state[D3DDDIRS_COLORWRITEENABLE] & 0xfu,
    };
    if (!state[D3DDDIRS_ALPHABLENDENABLE]) return TRUE;
    const BOOL separate = state[D3DDDIRS_SEPARATEALPHABLENDENABLE] != 0;
    const BOOL destination_alpha = target == D3DDDIFMT_A8R8G8B8;
    blend->enable = 1;
    /* D3DBLENDOP has the Direct3D 10 values too. */
    blend->color_op = state[D3DDDIRS_BLENDOP];
    blend->alpha_op = state[separate ? D3DDDIRS_BLENDOPALPHA : D3DDDIRS_BLENDOP];
    if (!blend_factor(state[D3DDDIRS_SRCBLEND], FALSE, destination_alpha,
                      &blend->color_src) ||
        !blend_factor(state[D3DDDIRS_DESTBLEND], FALSE, destination_alpha,
                      &blend->color_dst) ||
        !blend_factor(state[separate ? D3DDDIRS_SRCBLENDALPHA : D3DDDIRS_SRCBLEND],
                      TRUE, destination_alpha, &blend->alpha_src) ||
        !blend_factor(state[separate ? D3DDDIRS_DESTBLENDALPHA : D3DDDIRS_DESTBLEND],
                      TRUE, destination_alpha, &blend->alpha_dst))
        return FALSE;
    const D3DCOLOR constant = state[D3DDDIRS_BLENDFACTOR];
    const float rgba[4] = {
        ((constant >> 16) & 0xffu) / 255.0f, ((constant >> 8) & 0xffu) / 255.0f,
        (constant & 0xffu) / 255.0f, ((constant >> 24) & 0xffu) / 255.0f,
    };
    memcpy(blend->constant, rgba, sizeof(rgba));
    return osvgpu_blend_valid(blend);
}

static BOOL stencil_face(const DWORD *state, D3DDDIRENDERSTATETYPE fail,
                         D3DDDIRENDERSTATETYPE depth_fail, D3DDDIRENDERSTATETYPE pass,
                         D3DDDIRENDERSTATETYPE compare, struct osvgpu_stencil_face *face)
{
    const DWORD operations[3] = {state[fail], state[depth_fail], state[pass]};
    for (UINT i = 0; i < 3; ++i)
        if (operations[i] < D3DSTENCILOP_KEEP || operations[i] > D3DSTENCILOP_DECR)
            return FALSE;
    if (state[compare] < D3DCMP_NEVER || state[compare] > D3DCMP_ALWAYS)
        return FALSE;
    *face = (struct osvgpu_stencil_face){
        (uint8_t)operations[0], (uint8_t)operations[1], (uint8_t)operations[2],
        (uint8_t)state[compare],
    };
    return TRUE;
}

/* D3DSTENCILOP and D3DCMPFUNC have the Direct3D 10 values the packet takes.
 * Clockwise is the front here, so the D3DRS_CCW_ states are the back face's and
 * count only in two-sided mode. */
static BOOL stencil_state(const DWORD *state, struct osvgpu_stencil_state *out)
{
    *out = (struct osvgpu_stencil_state){
        .reference = (uint8_t)state[D3DDDIRS_STENCILREF],
        .read_mask = (uint8_t)state[D3DDDIRS_STENCILMASK],
        .write_mask = (uint8_t)state[D3DDDIRS_STENCILWRITEMASK],
    };
    if (!stencil_face(state, D3DDDIRS_STENCILFAIL, D3DDDIRS_STENCILZFAIL,
                      D3DDDIRS_STENCILPASS, D3DDDIRS_STENCILFUNC, &out->front))
        return FALSE;
    out->back = out->front;
    return !state[D3DDDIRS_TWOSIDEDSTENCILMODE] ||
        stencil_face(state, D3DDDIRS_CCW_STENCILFAIL, D3DDDIRS_CCW_STENCILZFAIL,
                     D3DDDIRS_CCW_STENCILPASS, D3DDDIRS_CCW_STENCILFUNC, &out->back);
}

static HRESULT APIENTRY set_stream_source(HANDLE handle, const D3DDDIARG_SETSTREAMSOURCE *args)
{
    osvgpu_d3d9_device *device = handle;
    if (!device || !args) return E_INVALIDARG;
    if (args->Stream) /* Only stream 0 is drawn from. */
        return args->hVertexBuffer ? D3DERR_NOTAVAILABLE : S_OK;
    if (args->hVertexBuffer && !find_resource(device, args->hVertexBuffer))
        return E_INVALIDARG;
    device->stream = args->hVertexBuffer;
    device->user_stream = NULL;
    device->stream_offset = args->Offset;
    device->stream_stride = args->Stride;
    return S_OK;
}

/* DrawPrimitiveUP: the vertices stay in application memory, whose size the
 * driver is not told. The draw call that follows reads them. */
static HRESULT APIENTRY set_stream_source_um(HANDLE handle,
    const D3DDDIARG_SETSTREAMSOURCEUM *args, const void *vertices)
{
    osvgpu_d3d9_device *device = handle;
    if (!device || !args) return E_INVALIDARG;
    if (args->Stream)
        return vertices ? D3DERR_NOTAVAILABLE : S_OK;
    device->stream = NULL;
    device->user_stream = vertices;
    device->stream_offset = 0;
    device->stream_stride = args->Stride;
    return S_OK;
}

/* The declarations d3d9.dll builds for XYZRHW vertices, its own transformed ones
 * included: a position, perhaps a diffuse colour, perhaps coordinates, and with
 * `specular` perhaps a specular colour. *color, *second (the specular colour)
 * and *coord (the first set, as two floats) are UINT_MAX when absent; a vertex
 * without a specular colour adds nothing. What the draw does not read is skipped:
 * coordinates of other sets or types (the runtime adds a one-float set to
 * untextured vertices it transformed), and a second colour where `specular` is
 * not set: specular is off and the stage does not read it. */
static BOOL vertex_elements(const osvgpu_d3d9_decl *decl, BOOL specular, UINT *position,
                            UINT *color, UINT *second, UINT *coord)
{
    BOOL have_position = FALSE, have_color = FALSE, have_coord = FALSE;
    *color = *second = *coord = UINT_MAX;
    if (!decl) return FALSE;
    for (UINT i = 0; i < decl->count; ++i) {
        const D3DDDIVERTEXELEMENT *e = &decl->elements[i];
        if (e->Stream) return FALSE;
        if (e->Usage == D3DDECLUSAGE_TEXCOORD &&
            (e->UsageIndex || e->Type != D3DDECLTYPE_FLOAT2))
            continue;
        if (e->Usage == D3DDECLUSAGE_COLOR && e->UsageIndex == 1) {
            if (!specular) continue;
            if (e->Type != D3DDECLTYPE_D3DCOLOR || *second != UINT_MAX)
                return FALSE;
            *second = e->Offset;
            continue;
        }
        if (e->UsageIndex) return FALSE;
        if (e->Usage == D3DDECLUSAGE_POSITIONT && e->Type == D3DDECLTYPE_FLOAT4 &&
            !have_position) {
            *position = e->Offset;
            have_position = TRUE;
        } else if (e->Usage == D3DDECLUSAGE_COLOR && e->Type == D3DDECLTYPE_D3DCOLOR &&
                   !have_color) {
            *color = e->Offset;
            have_color = TRUE;
        } else if (e->Usage == D3DDECLUSAGE_TEXCOORD && e->Type == D3DDECLTYPE_FLOAT2 &&
                   !have_coord) {
            *coord = e->Offset;
            have_coord = TRUE;
        } else {
            return FALSE;
        }
    }
    return have_position;
}

/* Where in the draw's own sequence its i-th submitted corner is. A fan is
 * submitted as a list: triangle t takes vertices 0, t + 1 and t + 2. */
static UINT sequence_position(D3DPRIMITIVETYPE type, UINT i)
{
    if (type != D3DPT_TRIANGLEFAN) return i;
    return i % 3u ? i / 3u + i % 3u : 0;
}

/* The vertex the draw's i-th corner uses. */
static UINT vertex_index(const BYTE *indices, UINT index_size, UINT i)
{
    if (!indices) return i;
    if (index_size == sizeof(WORD)) {
        WORD index;
        memcpy(&index, indices + (size_t)i * sizeof(index), sizeof(index));
        return index;
    }
    UINT index;
    memcpy(&index, indices + (size_t)i * sizeof(index), sizeof(index));
    return index;
}

/* Stream 0's bytes, or NULL without a stream. A pointer the caller gave has no
 * known end. */
static const BYTE *stream_bytes(osvgpu_d3d9_device *device, UINT64 *bytes)
{
    *bytes = INT64_MAX;
    if (device->user_stream) return device->user_stream;
    const osvgpu_d3d9_resource *stream = find_resource(device, device->stream);
    if (!stream || !stream->buffer || !stream->pixels) return NULL;
    *bytes = stream->width;
    return stream->pixels;
}

/* Whether every vertex the draw uses holds its first `used` bytes. vertex_zero
 * and indices are draw_vertices'. */
static BOOL vertices_hold(osvgpu_d3d9_device *device, D3DPRIMITIVETYPE type, UINT count,
    INT64 vertex_zero, const BYTE *indices, UINT index_size, UINT used)
{
    UINT64 bytes;
    const UINT stride = device->stream_stride;
    if (!stream_bytes(device, &bytes) || !stride || stride < used) return FALSE;
    const INT64 first = (INT64)device->stream_offset + vertex_zero;
    for (UINT i = 0; i < count; ++i) {
        const INT64 at = first +
            (INT64)((UINT64)vertex_index(indices, index_size,
                                         sequence_position(type, i)) * stride);
        if (at < 0 || (UINT64)at + used > bytes) return FALSE;
    }
    return TRUE;
}

/* Submits the draw, as the miniport's textured packet if the stage samples.
 * texture_index is then the texture's place in the allocation list. */
static HRESULT submit_draw(osvgpu_d3d9_device *device,
                           const struct osvgpu_wddm_draw *draw,
                           const osvgpu_d3d9_stage *stage, UINT texture_index,
                           const D3DKMT_HANDLE *allocations, UINT writes, UINT count)
{
    if (!stage->texture)
        return submit_counted(device, draw, sizeof(*draw), allocations, writes, count);
    struct osvgpu_wddm_textured_draw packet = {.draw = *draw};
    packet.draw.operation = OSVGPU_WDDM_COMMAND_TEXTURED_DRAW;
    packet.draw.size = sizeof(packet);
    /* Stage 1 of the packet is the pixel shader. */
    packet.textures.srv_mask[1][0] = 1u;
    packet.textures.sampler_mask[1] = 1u;
    packet.textures.allocations[1][0] = texture_index;
    packet.textures.samplers[1][0] = stage->sampler;
    /* A zero view is the texture from its start, level 0. */
    if (stage->level)
        packet.textures.views[1][0] = (struct osvgpu_buffer_view){
            OSVGPU_TEXTURE_LINEAR_LEVEL_VIEW, stage->level, 1};
    stage->texture->submitted = TRUE;
    return submit_counted(device, &packet, sizeof(packet), allocations, writes, count);
}

static HRESULT draw_window(osvgpu_d3d9_device *device, D3DPRIMITIVETYPE type,
                           UINT primitives, INT64 vertex_zero,
                           const BYTE *indices, UINT index_size,
                           UINT window_first, UINT window_count);

/* The `count` vertices of a draw as several draws of at most `capacity` each,
 * in order, so that together they draw its primitives once each (card #308;
 * any draw too large for one, card #356).
 * `count` counts the vertices as submitted: a fan is a list by then. A part of a
 * list ends between primitives. A part of a strip repeats the vertices the next
 * primitive shares, and a part of a triangle strip starts at an even vertex, so
 * that each triangle keeps its winding. A part that fails leaves the ones before
 * it drawn. */
static HRESULT draw_parts(osvgpu_d3d9_device *device, D3DPRIMITIVETYPE type,
                          UINT primitives, INT64 vertex_zero,
                          const BYTE *indices, UINT index_size,
                          UINT count, UINT capacity)
{
    const UINT unit = type == D3DPT_TRIANGLELIST || type == D3DPT_TRIANGLEFAN ? 3u :
        type == D3DPT_LINELIST || type == D3DPT_TRIANGLESTRIP ? 2u : 1u;
    const UINT shared = type == D3DPT_TRIANGLESTRIP ? 2u :
        type == D3DPT_LINESTRIP ? 1u : 0u;
    const UINT limit = capacity - capacity % unit;
    if (limit <= shared) return D3DERR_NOTAVAILABLE;
    for (UINT first = 0;;) {
        const UINT part = min(limit, count - first);
        const HRESULT status = draw_window(device, type, primitives, vertex_zero,
                                           indices, index_size, first, part);
        if (FAILED(status) || first + part == count) return status;
        first += part - shared;
    }
}

/* vertex_zero is the byte offset in stream 0 of the vertex that index 0, or the
 * first vertex of a draw without indices, names. It may be negative when there
 * are indices. indices points at the draw's first index and is NULL without.
 * A window_count of zero draws the whole of it; otherwise the window_count
 * submitted vertices from window_first on (draw_parts). */
static HRESULT draw_window(osvgpu_d3d9_device *device, D3DPRIMITIVETYPE type,
                           UINT primitives, INT64 vertex_zero,
                           const BYTE *indices, UINT index_size,
                           UINT window_first, UINT window_count)
{
    if (!primitives) return S_OK;
    if (type < D3DPT_POINTLIST || type > D3DPT_TRIANGLEFAN ||
        primitives > OSVGPU_D3D9_MAX_VERTICES)
        return D3DERR_NOTAVAILABLE;
    const BOOL points = type == D3DPT_POINTLIST;
    const BOOL lines = type == D3DPT_LINELIST || type == D3DPT_LINESTRIP;
    const UINT count = points ? primitives :
        type == D3DPT_LINELIST ? primitives * 2u :
        type == D3DPT_LINESTRIP ? primitives + 1u :
        type == D3DPT_TRIANGLESTRIP ? primitives + 2u : primitives * 3u;
    if (count > OSVGPU_D3D9_MAX_VERTICES) return D3DERR_NOTAVAILABLE;

    const DWORD *state = device->states;
    if (state[D3DDDIRS_FOGENABLE] || state[D3DDDIRS_SRGBWRITEENABLE] ||
        state[D3DDDIRS_FILLMODE] != D3DFILL_SOLID ||
        state[D3DDDIRS_SHADEMODE] != D3DSHADE_GOURAUD)
        return D3DERR_NOTAVAILABLE;
    /* The packet draws points of size one and aliased lines. D3DRS_LASTPIXEL
     * changes nothing: WARP leaves a line's end pixel unlit with either value,
     * as the diamond-exit rule does. */
    if ((points && (state[D3DDDIRS_POINTSIZE] != OSVGPU_D3D9_POINT_SIZE_ONE ||
                    state[D3DDDIRS_POINTSPRITEENABLE])) ||
        (lines && state[D3DDDIRS_ANTIALIASEDLINEENABLE]))
        return D3DERR_NOTAVAILABLE;

    /* A test that always passes is no test. D3DCMPFUNC minus one is the mask of
     * the outcomes that pass: smaller 1, equal 2, greater 4. */
    BOOL alpha_test = FALSE;
    DWORD alpha_passes = 0;
    if (state[D3DDDIRS_ALPHATESTENABLE]) {
        const DWORD function = state[D3DDDIRS_ALPHAFUNC];
        if (function < D3DCMP_NEVER || function > D3DCMP_ALWAYS)
            return D3DERR_NOTAVAILABLE;
        alpha_test = function != D3DCMP_ALWAYS;
        alpha_passes = function - D3DCMP_NEVER;
    }

    osvgpu_d3d9_stage stage;
    const HRESULT staged = texture_stage(device, &stage);
    if (FAILED(staged)) return staged;
    const BOOL textured = stage.texture != NULL;
    /* The textured packet has only been checked with triangles. */
    if (textured && (points || lines)) return D3DERR_NOTAVAILABLE;
    UINT position_offset = 0, color_offset = UINT_MAX, coord_offset = UINT_MAX;
    UINT specular_offset = UINT_MAX;
    const BOOL read = stage.general &&
        osvgpu_d3d9_combiner_reads(&stage.combiner, OSVGPU_D3D9_TA_SPECULAR);
    if (!vertex_elements(device->decl, state[D3DDDIRS_SPECULARENABLE] != 0 || read,
                         &position_offset, &color_offset, &specular_offset,
                         &coord_offset))
        return D3DERR_NOTAVAILABLE;
    /* With no texture bound, stage 1 off and the add off, a stage that reads the
     * second colour was drawn as the diffuse colour before card #292: in the
     * 32-byte vertex (48 with an alpha test), without the second colour. Where a
     * vertex does not hold the second colour it is still drawn that way, so that
     * a draw which succeeded does not fail. More vertices than fit at the
     * combiner's 80 (96) bytes are drawn in parts, below (card #308). */
    const BOOL untextured_read =
        read && !device->texture && !state[D3DDDIRS_SPECULARENABLE];
    if (untextured_read && color_offset != UINT_MAX) {
        const UINT used = max(max(position_offset + 16u, color_offset + 4u),
                              specular_offset + 4u);
        if (!vertices_hold(device, type, count, vertex_zero, indices, index_size, used)) {
            stage = (osvgpu_d3d9_stage){.color_diffuse = TRUE, .alpha_diffuse = TRUE};
            specular_offset = UINT_MAX;
        }
    }
    /* The vertex carries the second colour on if it is added or read. */
    const BOOL specular = specular_offset != UINT_MAX;
    const BOOL added = specular && state[D3DDDIRS_SPECULARENABLE] != 0;
    if (added && stage.unchecked) return D3DERR_NOTAVAILABLE;
    if (added) add_specular(device->stage, &stage);
    const BOOL general = stage.general;
    /* Without a texture the colour comes from the vertex. A combiner may not
     * read it, and one that does takes white where there is none. */
    if (textured ? coord_offset == UINT_MAX : !general && color_offset == UINT_MAX)
        return D3DERR_NOTAVAILABLE;
    /* The specular colour and then the alpha test each add one four-float
     * attribute behind the others. */
    const UINT plain_bytes = general ?
        sizeof(osvgpu_d3d9_combiner_vertex) + (specular ? 4u * sizeof(float) : 0u) :
        textured ? sizeof(osvgpu_d3d9_textured_vertex) : sizeof(osvgpu_d3d9_clip_vertex);
    const UINT vertex_bytes = plain_bytes + (alpha_test ? 4u * sizeof(float) : 0u);
    const UINT submitted = window_count ? window_count : count;
    if (submitted > OSVGPU_D3D9_VERTEX_BYTES / vertex_bytes) {
        /* A part is never larger than the capacity it was cut for. */
        if (window_count) return D3DERR_NOTAVAILABLE;
        return draw_parts(device, type, primitives, vertex_zero, indices, index_size,
                          count, OSVGPU_D3D9_VERTEX_BYTES / vertex_bytes);
    }
    UINT64 vertex_data_bytes;
    const BYTE *vertex_data = stream_bytes(device, &vertex_data_bytes);
    if (!vertex_data) return E_INVALIDARG;
    const UINT stride = device->stream_stride;
    UINT used = position_offset + 16u;
    if (color_offset != UINT_MAX) used = max(used, color_offset + 4u);
    if (specular) used = max(used, specular_offset + 4u);
    if (textured) used = max(used, coord_offset + 8u);
    const INT64 first = (INT64)device->stream_offset + vertex_zero;
    /* Every vertex is checked before anything is written or submitted. */
    if (!vertices_hold(device, type, count, vertex_zero, indices, index_size, used))
        return E_INVALIDARG;
    osvgpu_d3d9_resource *target = device->render_target;
    if (!target || !target->allocation) return E_INVALIDARG;
    if (textured && stage.texture->allocation == target->allocation)
        return D3DERR_NOTAVAILABLE;
    struct osvgpu_draw_blend blend;
    if (!blend_state(state, target->format, &blend)) return D3DERR_NOTAVAILABLE;
    /* Without a bound depth buffer the depth and stencil states have no effect. */
    osvgpu_d3d9_resource *depth = NULL;
    BOOL depth_test = FALSE, stencil_test = FALSE;
    struct osvgpu_stencil_state stencil = {0};
    if (device->depth_stencil) {
        if (state[D3DDDIRS_ZENABLE] > D3DZB_TRUE)
            return D3DERR_NOTAVAILABLE; /* a w-buffer */
        depth_test = state[D3DDDIRS_ZENABLE] != 0;
        stencil_test = state[D3DDDIRS_STENCILENABLE] != 0;
        if (depth_test || stencil_test) depth = device->depth_stencil;
    }
    if (depth && (depth->width != target->width || depth->height != target->height))
        return D3DERR_NOTAVAILABLE;
    if (depth_test && (state[D3DDDIRS_ZFUNC] < D3DCMP_NEVER ||
                       state[D3DDDIRS_ZFUNC] > D3DCMP_ALWAYS))
        return D3DERR_NOTAVAILABLE;
    if (stencil_test && !stencil_state(state, &stencil))
        return D3DERR_NOTAVAILABLE;

    /* Pre-transformed vertices are placed by the viewport only as a clip. */
    LONG left = 0, top = 0, right = target->width, bottom = target->height;
    if (device->viewport.Width && device->viewport.Height) {
        left = max(left, (LONG)device->viewport.X);
        top = max(top, (LONG)device->viewport.Y);
        right = min(right, (LONG)(device->viewport.X + device->viewport.Width));
        bottom = min(bottom, (LONG)(device->viewport.Y + device->viewport.Height));
    }
    if (device->scissor_test) {
        left = max(left, device->scissor.left);
        top = max(top, device->scissor.top);
        right = min(right, device->scissor.right);
        bottom = min(bottom, device->scissor.bottom);
    }
    if (left >= right || top >= bottom) return S_OK;

    HRESULT status = prepare_pipeline(device);
    osvgpu_d3d9_program *combiner_vs = NULL, *combiner_ps = NULL;
    if (SUCCEEDED(status) && general)
        status = prepare_combiner_pipeline(device, &stage.combiner,
            /* Only an X8R8G8B8 texture has bytes that are not its alpha. */
            textured && stage.texture->format == D3DDDIFMT_X8R8G8B8, alpha_test,
            &combiner_vs, &combiner_ps);
    /* The untextured alpha test shares the textured draw's vertex shader. */
    if (SUCCEEDED(status) && !general && (textured || alpha_test))
        status = prepare_textured_pipeline(device);
    if (SUCCEEDED(status) && !general && alpha_test)
        status = prepare_alpha_pipeline(device, textured);
    if (FAILED(status)) return status;
    /* A counted draw has a header and one more allocation. */
    const BOOL counted = device->counting_queries != 0;
    const UINT packet_bytes = (textured ? sizeof(struct osvgpu_wddm_textured_draw) :
        sizeof(struct osvgpu_wddm_draw)) +
        (counted ? sizeof(struct osvgpu_wddm_counted_draw) : 0u);
    if (!device->render || !device->lock_allocation || !device->unlock_allocation ||
        !device->command_buffer || device->command_buffer_size < packet_bytes ||
        !device->allocation_list ||
        device->allocation_list_size <
            (depth ? 6u : 4u) + (textured ? 1u : 0u) + (counted ? 1u : 0u))
        return D3DERR_NOTAVAILABLE;
    if (counted) {
        status = reserve_sample_report(device);
        if (FAILED(status)) return status;
    }
    if (depth) {
        status = prepare_tiled_target(device, target);
        if (FAILED(status)) return status;
    }
    /* The allocation the draw samples. */
    D3DKMT_HANDLE sampled = textured ? stage.texture->allocation : 0;
    if (textured && stage.sampler.mip_filter) {
        status = fill_mip_copy(device, stage.texture);
        if (FAILED(status)) return status;
        sampled = stage.texture->tiled.allocation;
    }

    /* Locking waits for the draw that read the buffer last. */
    D3DDDICB_LOCK lock = {.hAllocation = device->vertices.allocation};
    lock.Flags.LockEntire = TRUE;
    status = device->lock_allocation(device->runtime_device, &lock);
    if (FAILED(status)) return status;
    if (!lock.pData) {
        status = E_FAIL;
    } else {
        /* Direct3D 9 puts pixel centres on integer coordinates; the hardware
         * samples at the half. */
        const float half_width = target->width * 0.5f, half_height = target->height * 0.5f;
        BYTE *out = lock.pData;
        for (UINT i = 0; i < submitted; ++i) {
            const BYTE *in = vertex_data + (first +
                (INT64)((UINT64)vertex_index(indices, index_size,
                    sequence_position(type, window_first + i)) * stride));
            float xyzrhw[4];
            D3DCOLOR color = 0xffffffffu; /* a vertex without a diffuse colour */
            memcpy(xyzrhw, in + position_offset, sizeof(xyzrhw));
            if (color_offset != UINT_MAX) memcpy(&color, in + color_offset, sizeof(color));
            /* A channel that leaves the diffuse colour out multiplies by one. */
            if (!stage.color_diffuse) color |= 0x00ffffffu;
            if (!stage.alpha_diffuse) color |= 0xff000000u;
            const float w = xyzrhw[3] != 0.0f ? 1.0f / xyzrhw[3] : 1.0f;
            const osvgpu_d3d9_clip_vertex vertex = {
                .position = {
                    ((xyzrhw[0] + 0.5f) / half_width - 1.0f) * w,
                    (1.0f - (xyzrhw[1] + 0.5f) / half_height) * w,
                    xyzrhw[2] * w, w,
                },
                .color = {
                    ((color >> 16) & 0xffu) / 255.0f, ((color >> 8) & 0xffu) / 255.0f,
                    (color & 0xffu) / 255.0f, ((color >> 24) & 0xffu) / 255.0f,
                },
            };
            BYTE *to = out + (size_t)i * vertex_bytes;
            memcpy(to, &vertex, sizeof(vertex));
            if (general) {
                float coord[4] = {0};
                if (textured) memcpy(coord, in + coord_offset, 2 * sizeof(float));
                memcpy(to + offsetof(osvgpu_d3d9_combiner_vertex, coord), coord,
                       sizeof(coord));
                const D3DCOLOR constant = state[D3DDDIRS_TEXTUREFACTOR];
                const float factor[4] = {
                    ((constant >> 16) & 0xffu) / 255.0f,
                    ((constant >> 8) & 0xffu) / 255.0f,
                    (constant & 0xffu) / 255.0f, ((constant >> 24) & 0xffu) / 255.0f,
                };
                memcpy(to + offsetof(osvgpu_d3d9_combiner_vertex, factor), factor,
                       sizeof(factor));
                if (specular) {
                    D3DCOLOR second;
                    memcpy(&second, in + specular_offset, sizeof(second));
                    const float added[4] = {
                        ((second >> 16) & 0xffu) / 255.0f,
                        ((second >> 8) & 0xffu) / 255.0f,
                        (second & 0xffu) / 255.0f, ((second >> 24) & 0xffu) / 255.0f,
                    };
                    memcpy(to + sizeof(osvgpu_d3d9_combiner_vertex), added,
                           sizeof(added));
                }
            } else if (textured) {
                float coord[4];
                memcpy(coord, in + coord_offset, 2 * sizeof(float));
                coord[2] = stage.color_texture ? 1.0f : 0.0f;
                /* The alpha of an X8R8G8B8 texel reads as one. */
                /* Only an X8R8G8B8 texture has bytes that are not its alpha: a
                 * converted one holds the alpha its format reads as. */
                coord[3] = stage.alpha_texture &&
                    stage.texture->format != D3DDDIFMT_X8R8G8B8 ? 1.0f : 0.0f;
                memcpy(to + offsetof(osvgpu_d3d9_textured_vertex, coord), coord,
                       sizeof(coord));
            }
            if (alpha_test) {
                const float test[4] = {
                    (float)(state[D3DDDIRS_ALPHAREF] & 0xffu),
                    alpha_passes & 1u ? 1.0f : 0.0f, alpha_passes & 2u ? 1.0f : 0.0f,
                    alpha_passes & 4u ? 1.0f : 0.0f,
                };
                memcpy(to + plain_bytes, test, sizeof(test));
            }
        }
    }
    D3DDDICB_UNLOCK unlock = {.NumAllocations = 1, .phAllocations = &lock.hAllocation};
    const HRESULT released = device->unlock_allocation(device->runtime_device, &unlock);
    if (FAILED(status)) return status;
    if (FAILED(released)) return released;

    osvgpu_d3d9_program *vs = textured ? &device->textured_vs : &device->vs;
    osvgpu_d3d9_program *ps = textured ? &device->textured_ps : &device->ps;
    if (alpha_test) {
        vs = textured ? &device->alpha_textured_vs : &device->textured_vs;
        ps = textured ? &device->alpha_textured_ps : &device->alpha_ps;
    }
    if (general) {
        vs = combiner_vs;
        ps = combiner_ps;
    }
    const UINT attributes = general ? (specular ? 5u : 4u) : textured ? 3u : 2u;
    struct osvgpu_wddm_draw command = {
        .magic = OSVGPU_WDDM_COMMAND_MAGIC, .version = OSVGPU_WDDM_COMMAND_VERSION,
        .size = sizeof(command), .operation = OSVGPU_WDDM_COMMAND_DRAW,
        .target = 0, .vs = 1, .ps = 2,
        .vs_bytes = vs->code_bytes, .ps_bytes = ps->code_bytes,
        .vs_gprs = vs->gprs, .ps_gprs = ps->gprs,
        .width = target->width, .height = target->height, .pitch = target->pitch,
        .format = target->wddm_format,
        /* D3DPT_POINTLIST to D3DPT_TRIANGLESTRIP have the Direct3D 10 values. */
        .topology = type == D3DPT_TRIANGLEFAN ? D3DPT_TRIANGLELIST : type,
        .count = submitted, .instances = 1,
        .buffer_count = 1, .attribute_count = attributes + (alpha_test ? 1u : 0u),
        .buffers = {{.allocation = 3, .stride = vertex_bytes}},
        .attributes = {
            {.reg = 0, .offset = 0, .format = DXGI_FORMAT_R32G32B32A32_FLOAT},
            {.reg = 1, .offset = 16, .format = DXGI_FORMAT_R32G32B32A32_FLOAT},
        },
        .blend = blend,
    };
    /* Entries past attribute_count have to stay zero. */
    for (UINT i = 2; i < attributes; ++i)
        command.attributes[i] = (struct osvgpu_draw_attribute){
            .reg = i, .offset = 16u * i, .format = DXGI_FORMAT_R32G32B32A32_FLOAT};
    if (alpha_test)
        command.attributes[attributes] = (struct osvgpu_draw_attribute){
            .reg = attributes, .offset = plain_bytes,
            .format = DXGI_FORMAT_R32G32B32A32_FLOAT};
    /* Direct3D 9 names the winding it culls; clockwise is the front here. */
    if (state[D3DDDIRS_CULLMODE] == D3DCULL_CCW) command.flags |= OSVGPU_DRAW_CULL_BACK;
    if (state[D3DDDIRS_CULLMODE] == D3DCULL_CW) command.flags |= OSVGPU_DRAW_CULL_FRONT;
    const float scale[3] = {target->width * 0.5f, -(target->height * 0.5f), 1.0f};
    const float offset[3] = {target->width * 0.5f, target->height * 0.5f, 0.0f};
    const float depth_max = 1.0f;
    memcpy(command.viewport_scale, scale, sizeof(scale));
    memcpy(command.viewport_offset, offset, sizeof(offset));
    memcpy(&command.depth_max, &depth_max, sizeof(depth_max));
    if (left || top || right != (LONG)target->width || bottom != (LONG)target->height) {
        command.flags |= OSVGPU_DRAW_SCISSOR;
        command.scissor[0] = left;
        command.scissor[1] = top;
        command.scissor[2] = right;
        command.scissor[3] = bottom;
    }

    if (!depth) {
        const D3DKMT_HANDLE allocations[5] = {
            target->allocation, vs->buffer.allocation, ps->buffer.allocation,
            device->vertices.allocation, sampled,
        };
        /* Even if the call fails. */
        target->submitted = TRUE;
        vs->buffer.submitted = ps->buffer.submitted = TRUE;
        device->vertices.submitted = TRUE;
        return submit_draw(device, &command, &stage, 4, allocations, 1u, textured ? 5 : 4);
    }

    /* D3DCMPFUNC has the Direct3D 10 values the packet takes. The depth buffer
     * is allocation 4, named one-based. */
    command.depth_control = 5u;
    if (depth_test)
        command.depth_control |=
            (state[D3DDDIRS_ZFUNC] << OSVGPU_DRAW_DEPTH_COMPARE_SHIFT) |
            (state[D3DDDIRS_ZWRITEENABLE] ? OSVGPU_DRAW_DEPTH_WRITE : 0u);
    if (stencil_test) {
        command.depth_control |= OSVGPU_DRAW_STENCIL_ENABLE;
        command.stencil = stencil;
    }
    command.flags |= OSVGPU_DRAW_BATCHED_BACKING;
    command.pitch = target->tiled_pitch;
    const osvgpu_wddm_color_copy copy = {
        OSVGPU_WDDM_COMMAND_MAGIC, OSVGPU_WDDM_COMMAND_VERSION, sizeof(copy),
        OSVGPU_WDDM_COMMAND_COPY_COLOR, left, top, left, top, right - left, bottom - top,
    };
    const D3DKMT_HANDLE copied[2] = {target->allocation, target->tiled.allocation};
    target->submitted = target->tiled.submitted = TRUE;
    status = submit_packet(device, &copy, sizeof(copy), copied, 2u, 2);
    if (FAILED(status)) return status;
    /* The linear target is last: the miniport copies the drawn rectangle to it.
     * A texture comes before it. */
    D3DKMT_HANDLE allocations[7] = {
        target->tiled.allocation, vs->buffer.allocation, ps->buffer.allocation,
        device->vertices.allocation, depth->allocation,
    };
    UINT listed = 5;
    if (textured) allocations[listed++] = sampled;
    const UINT linear = listed;
    allocations[listed++] = target->allocation;
    depth->submitted = TRUE;
    vs->buffer.submitted = ps->buffer.submitted = TRUE;
    device->vertices.submitted = TRUE;
    return submit_draw(device, &command, &stage, 5, allocations,
        (1u << 0) | (1u << linear) |
            (osvgpu_draw_writes_depth(&command) ? 1u << 4 : 0u), listed);
}

static HRESULT draw_vertices(osvgpu_d3d9_device *device, D3DPRIMITIVETYPE type,
                             UINT primitives, INT64 vertex_zero,
                             const BYTE *indices, UINT index_size)
{
    return draw_window(device, type, primitives, vertex_zero, indices, index_size, 0, 0);
}

/* The older entry, which names the first vertex by number. The runtime uses it
 * for DrawPrimitiveUP. */
static HRESULT APIENTRY draw_primitive(HANDLE handle, const D3DDDIARG_DRAWPRIMITIVE *args,
                                       const UINT *edge_flags)
{
    (void)edge_flags; /* They only matter to wireframe, which is refused. */
    const osvgpu_d3d9_device *device = handle;
    if (!device || !args) return E_INVALIDARG;
    return draw_vertices(handle, args->PrimitiveType, args->PrimitiveCount,
                         (INT64)((UINT64)args->VStart * device->stream_stride), NULL, 0);
}

static HRESULT APIENTRY draw_primitive2(HANDLE handle, const D3DDDIARG_DRAWPRIMITIVE2 *args)
{
    if (!handle || !args) return E_INVALIDARG;
    return draw_vertices(handle, args->PrimitiveType, args->PrimitiveCount,
                         args->FirstVertexOffset, NULL, 0);
}

static HRESULT APIENTRY draw_indexed_primitive2(
    HANDLE handle, const D3DDDIARG_DRAWINDEXEDPRIMITIVE2 *args, UINT index_size,
    const void *indices, const UINT *edge_flags)
{
    (void)edge_flags; /* They only matter to wireframe, which is refused. */
    if (!handle || !args || !indices ||
        (index_size != sizeof(WORD) && index_size != sizeof(UINT)))
        return E_INVALIDARG;
    OSVGPU_D3D9_TRACE("D3D9DrawIndexed2 type base min num", (UINT)args->PrimitiveType,
        (UINT)args->BaseVertexOffset, args->MinIndex, args->NumVertices);
    OSVGPU_D3D9_TRACE("D3D9DrawIndexed2 start prims size", args->StartIndexOffset,
        args->PrimitiveCount, index_size);
    return draw_vertices(handle, args->PrimitiveType, args->PrimitiveCount,
                         args->BaseVertexOffset,
                         (const BYTE *)indices + args->StartIndexOffset, index_size);
}

static HRESULT APIENTRY set_indices(HANDLE handle, const D3DDDIARG_SETINDICES *args)
{
    osvgpu_d3d9_device *device = handle;
    if (!device || !args) return E_INVALIDARG;
    osvgpu_d3d9_resource *buffer = NULL;
    if (args->hIndexBuffer) {
        buffer = find_resource(device, args->hIndexBuffer);
        if (!buffer || !buffer->buffer || !buffer->pixels ||
            !((args->Stride == 2 && buffer->format == D3DDDIFMT_INDEX16) ||
              (args->Stride == 4 && buffer->format == D3DDDIFMT_INDEX32)))
            return E_INVALIDARG;
    }
    device->index_buffer = buffer;
    device->user_indices = NULL;
    device->index_size = args->Stride;
    return S_OK;
}

static HRESULT APIENTRY set_indices_um(HANDLE handle, UINT size, const void *indices)
{
    osvgpu_d3d9_device *device = handle;
    if (!device || (size != 2 && size != 4)) return E_INVALIDARG;
    device->index_buffer = NULL;
    device->user_indices = indices;
    device->index_size = size;
    return S_OK;
}

static HRESULT APIENTRY draw_indexed_primitive(HANDLE handle,
    const D3DDDIARG_DRAWINDEXEDPRIMITIVE *args)
{
    osvgpu_d3d9_device *device = handle;
    if (!device || !args) return E_INVALIDARG;
    const osvgpu_d3d9_resource *buffer = device->index_buffer;
    const BYTE *indices = buffer ? buffer->pixels : device->user_indices;
    if (!indices) return E_INVALIDARG;
    if (!args->PrimitiveCount) return S_OK;
    UINT64 count = args->PrimitiveCount;
    switch (args->PrimitiveType) {
    case D3DPT_POINTLIST: break;
    case D3DPT_LINELIST: count *= 2; break;
    case D3DPT_LINESTRIP: count++; break;
    case D3DPT_TRIANGLELIST: count *= 3; break;
    case D3DPT_TRIANGLESTRIP:
    case D3DPT_TRIANGLEFAN: count += 2; break;
    default: return D3DERR_NOTAVAILABLE;
    }
    const UINT64 end = ((UINT64)args->StartIndex + count) * device->index_size;
    if ((buffer && end > buffer->width) || end > UINTPTR_MAX - (uintptr_t)indices)
        return E_INVALIDARG;
    return draw_vertices(device, args->PrimitiveType, args->PrimitiveCount,
        (INT64)args->BaseVertexIndex * device->stream_stride,
        indices + (UINT64)args->StartIndex * device->index_size, device->index_size);
}
