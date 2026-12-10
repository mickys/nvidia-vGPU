/* Heap and resource lifetime with stand-in VidMm callbacks. */
enum { F_NONE, F_ALLOC, F_PQ, F_RESERVE, F_MAP, F_MAP_PENDING_TIMEOUT, F_MAP_MISMATCH, F_RESIDENT,
       F_DESTROY_PQ, F_DEALLOC, F_FREEVA, F_ALLOC_REMOVED, F_MAP_REMOVED, F_RESIDENT_PENDING_TIMEOUT };
static struct {
    int fail;
    volatile UINT64 fence;
    int pq_live, pq_created, allocs, deallocs, reserves, frees, maps, residents, set_error;
    UINT64 reserved_va, reserved_size, freed_va, freed_size, map_base, map_pages;
    BYTE *pages;
    int pages_committed_at_dealloc;
    UINT allocation_version;
    HANDLE created_resource, released_resource;
    UINT released_allocations;
    osvgpu_umd_resource_desc private_layout, allocation_layout;
} resource_mock;
static BOOL pages_committed(const void *p)
{
    MEMORY_BASIC_INFORMATION mbi;
    return p && VirtualQuery(p, &mbi, sizeof(mbi)) && mbi.State == MEM_COMMIT;
}
static HRESULT APIENTRY k_create_pq(HANDLE d, D3DDDICB_CREATEPAGINGQUEUE *a)
{
    (void)d;
    if (resource_mock.fail == F_PQ)
        return E_INVALIDARG;
    a->hPagingQueue = 0x600;
    a->FenceValueCPUVirtualAddress = (void *)&resource_mock.fence;
    ++resource_mock.pq_live;
    ++resource_mock.pq_created;
    return S_OK;
}
static HRESULT APIENTRY k_destroy_pq(HANDLE d, const D3DDDI_DESTROYPAGINGQUEUE *a)
{
    (void)d;
    (void)a;
    if (resource_mock.fail == F_DESTROY_PQ)
        return E_FAIL;
    --resource_mock.pq_live;
    return S_OK;
}
static HRESULT APIENTRY k_reserve(HANDLE d, D3DDDI_RESERVEGPUVIRTUALADDRESS *a)
{
    (void)d;
    ++resource_mock.reserves;
    if (resource_mock.fail == F_RESERVE)
        return E_INVALIDARG;
    a->VirtualAddress = 0x200000000ull;
    resource_mock.reserved_va = a->VirtualAddress;
    resource_mock.reserved_size = a->Size;
    return S_OK;
}
static HRESULT APIENTRY k_map(HANDLE d, D3DDDI_MAPGPUVIRTUALADDRESS *a)
{
    (void)d;
    ++resource_mock.maps;
    resource_mock.map_base = a->BaseAddress;
    resource_mock.map_pages = a->SizeInPages;
    if (resource_mock.fail == F_MAP)
        return E_INVALIDARG;
    if (resource_mock.fail == F_MAP_REMOVED)
        return D3DDDIERR_DEVICEREMOVED;
    a->VirtualAddress = resource_mock.fail == F_MAP_MISMATCH ? a->BaseAddress + 0x10000 : a->BaseAddress;
    a->PagingFenceValue = resource_mock.fence + 1;
    if (resource_mock.fail != F_MAP_PENDING_TIMEOUT)
        resource_mock.fence++;
    return E_PENDING;
}
static HRESULT APIENTRY k_free(HANDLE d, const D3DDDICB_FREEGPUVIRTUALADDRESS *a)
{
    (void)d;
    ++resource_mock.frees;
    resource_mock.freed_va = a->BaseAddress;
    resource_mock.freed_size = a->Size;
    return resource_mock.fail == F_FREEVA ? E_FAIL : S_OK;
}
static HRESULT APIENTRY k_resident(HANDLE d, D3DDDI_MAKERESIDENT *a)
{
    (void)d;
    ++resource_mock.residents;
    if (resource_mock.fail == F_RESIDENT)
        return E_OUTOFMEMORY;
    a->PagingFenceValue = resource_mock.fence + 1;
    if (resource_mock.fail != F_RESIDENT_PENDING_TIMEOUT)
        resource_mock.fence++;
    return E_PENDING;
}
static HRESULT APIENTRY c_alloc(D3D12DDI_HRTDEVICE d, D3D12DDICB_ALLOCATE_0022 *a)
{
    (void)d;
    const osvgpu_umd_resource_desc *desc = a->pAllocationInfo->pPrivateDriverData;
    resource_mock.created_resource = a->hResource;
    if (a->pPrivateDriverData && a->PrivateDriverDataSize == sizeof(*desc))
        memcpy(&resource_mock.private_layout, a->pPrivateDriverData, sizeof(*desc));
    resource_mock.allocation_layout = *desc;
    resource_mock.pages = (BYTE *)(ULONG_PTR)desc->user_address;
    resource_mock.allocation_version = desc->version;
    if (resource_mock.fail == F_ALLOC)
        return E_INVALIDARG;
    if (resource_mock.fail == F_ALLOC_REMOVED)
        return D3DDDIERR_DEVICEREMOVED;
    a->pAllocationInfo->hAllocation = 0x700;
    ++resource_mock.allocs;
    return S_OK;
}
static HRESULT APIENTRY c_dealloc(D3D12DDI_HRTDEVICE d, const D3D12DDICB_DEALLOCATE_0022 *a)
{
    (void)d;
    resource_mock.released_resource = a->hResource;
    resource_mock.released_allocations = a->NumAllocations;
    resource_mock.pages_committed_at_dealloc = pages_committed(resource_mock.pages);
    if (resource_mock.fail == F_DEALLOC)
        return E_FAIL;
    ++resource_mock.deallocs;
    return S_OK;
}
static void APIENTRY c_set_error(D3D10DDI_HRTDEVICE d, HRESULT s)
{
    (void)d;
    (void)s;
    ++resource_mock.set_error;
}
static D3DDDI_DEVICECALLBACKS resource_kernel;
static D3D12DDI_CORELAYER_DEVICECALLBACKS_0062 resource_core;
static struct osvgpu_d3d12_device resource_device;
static D3D12DDI_HDEVICE resource_handle;
static void reset_resource_mock(int fail)
{
    memset(&resource_mock, 0, sizeof(resource_mock));
    resource_mock.fail = fail;
    resource_kernel = (D3DDDI_DEVICECALLBACKS){.pfnCreatePagingQueueCb = k_create_pq, .pfnDestroyPagingQueueCb = k_destroy_pq,
        .pfnReserveGpuVirtualAddressCb = k_reserve, .pfnMapGpuVirtualAddressCb = k_map,
        .pfnFreeGpuVirtualAddressCb = k_free, .pfnMakeResidentCb = k_resident};
    resource_core = (D3D12DDI_CORELAYER_DEVICECALLBACKS_0062){.pfnAllocateCb = c_alloc, .pfnDeallocateCb = c_dealloc, .pfnSetErrorCb = c_set_error};
    resource_device = (struct osvgpu_d3d12_device){.magic = OSVGPU_D3D12_DEVICE_MAGIC, .runtime_device = (HANDLE)0x10, .kernel = &resource_kernel, .core = &resource_core};
    resource_handle.pDrvPrivate = &resource_device;
    osvgpu_d3d12_wait_ms = 20;
}
static D3D12DDIARG_CREATEHEAP_0001 heap_args(UINT64 bytes, D3D12DDI_CPU_PAGE_PROPERTY cpu)
{
    return (D3D12DDIARG_CREATEHEAP_0001){.ByteSize = bytes, .Alignment = 65536,
        .MemoryPool = cpu == D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE ? D3D12DDI_MEMORY_POOL_L1 : D3D12DDI_MEMORY_POOL_L0,
        .CPUPageProperty = cpu, .CreationNodeMask = 1, .VisibleNodeMask = 1};
}
static D3D12DDIARG_CREATERESOURCE_0003 buffer_args(UINT64 width)
{
    return (D3D12DDIARG_CREATERESOURCE_0003){.ResourceType = D3D12DDI_RT_BUFFER, .Width = width, .Height = 1,
        .DepthOrArraySize = 1, .MipLevels = 1, .SampleDesc = {1, 0}, .Layout = D3D12DDI_TL_ROW_MAJOR};
}
static D3D12DDIARG_CREATERESOURCE_0003 tex_args(UINT w, UINT h, const D3D12DDIARG_ROW_MAJOR_RESOURCE_LAYOUT *rm)
{
    return (D3D12DDIARG_CREATERESOURCE_0003){.ResourceType = D3D12DDI_RT_TEXTURE2D, .Width = w, .Height = h,
        .DepthOrArraySize = 1, .MipLevels = 1, .Format = DXGI_FORMAT_R8G8B8A8_UNORM, .SampleDesc = {1, 0},
        .Layout = rm ? D3D12DDI_TL_ROW_MAJOR : D3D12DDI_TL_UNDEFINED, .pRowMajorLayout = rm,
        .Flags = D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET};
}
static HRESULT create_resource(const D3D12DDIARG_CREATEHEAP_0001 *h, struct osvgpu_d3d12_heap *heap,
    const D3D12DDIARG_CREATERESOURCE_0003 *r, struct osvgpu_d3d12_resource *res)
{
    return osvgpu_d3d12_create_heap_resource(resource_handle, h, (D3D12DDI_HHEAP){heap}, (D3D12DDI_HRTRESOURCE){0}, r, NULL,
        (D3D12DDI_HPROTECTEDRESOURCESESSION_0030){0}, (D3D12DDI_HRESOURCE){res});
}
static void destroy_resource(struct osvgpu_d3d12_heap *heap, struct osvgpu_d3d12_resource *res)
{
    osvgpu_d3d12_destroy_heap_resource(resource_handle, (D3D12DDI_HHEAP){heap}, (D3D12DDI_HRESOURCE){res});
}
static int check_shared_bgra(void)
{
    reset_resource_mock(F_NONE);
    D3D12DDI_DEVICE_FUNCS_CORE_0062 table;
    osvgpu_d3d12_fill_core(&table);
    D3D12DDIARG_CREATERESOURCE_0003 texture = tex_args(65, 17, NULL);
    texture.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    texture.Flags = D3D12DDI_RESOURCE_FLAG_0003_SIMULTANEOUS_ACCESS |
        D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE;
    D3D12DDIARG_CREATEHEAP_0001 desc = heap_args(UINT64_MAX, D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE);
    struct osvgpu_d3d12_heap heap = {0}, other_heap = {0};
    struct osvgpu_d3d12_resource res = {0}, other = {0};
    const D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session = {0};
    D3D12DDI_HRTRESOURCE creator = {(HANDLE)0x111}, opener = {(HANDLE)0x222};
    HRESULT status = table.pfnCreateHeapAndResource(resource_handle, &desc,
        (D3D12DDI_HHEAP){&heap}, creator, &texture, NULL, session, (D3D12DDI_HRESOURCE){&res});
    if (!OSVGPU_INTERNAL_INTEROP_BACKING) {
        CHECK(FAILED(status) && !resource_mock.allocs);
        return 0;
    }
    CHECK(status == S_OK && resource_mock.created_resource == creator.handle);
    const osvgpu_umd_resource_desc *priv = &resource_mock.private_layout;
    CHECK(!resource_mock.pages && !memcmp(priv, &resource_mock.allocation_layout, sizeof(*priv)) &&
        priv->width == 65 && priv->height == 17 && priv->pitch == 512 &&
        priv->format == DXGI_FORMAT_B8G8R8A8_UNORM && priv->allocation_bytes == 65536);
    D3DDDI_OPENALLOCATIONINFO allocation = {.hAllocation = 0x701,
        .pPrivateDriverData = &resource_mock.allocation_layout, .PrivateDriverDataSize = sizeof(*priv)};
    D3D12DDIARG_OPENHEAP_0003 open = {.NumAllocations = 1, .pOpenAllocationInfo = &allocation,
        .hKMResource = {0x601}, .pPrivateDriverData = &resource_mock.private_layout,
        .PrivateDriverDataSize = sizeof(*priv)};
    D3D12DDI_HEAP_AND_RESOURCE_SIZES sizes = table.pfnCalcPrivateOpenedHeapAndResourceSizes(
        resource_handle, &open, session);
    CHECK(sizes.Heap == sizeof(heap) && sizes.Resource == sizeof(res));
    CHECK(table.pfnOpenHeapAndResource(resource_handle, &open, (D3D12DDI_HHEAP){&other_heap},
        opener, session, (D3D12DDI_HRESOURCE){&other}) == S_OK);
    CHECK(other.width == 65 && other.pitch == 512 && other.backing->allocation == 0x701 &&
        other.backing != res.backing && resource_mock.allocs == 1 && resource_mock.maps == 2);
    destroy_resource(&heap, &res);
    CHECK(resource_mock.released_resource == creator.handle && !resource_mock.released_allocations);
    destroy_resource(&other_heap, &other);
    CHECK(resource_mock.released_resource == opener.handle && !resource_mock.released_allocations &&
        resource_mock.deallocs == 2 && resource_mock.frees == 2);
    return 0;
}

static int retained_count(void)
{
    int count = 0;
    for (const struct osvgpu_d3d12_heap_backing *b = osvgpu_d3d12_retained_backings;
         b; b = b->retained_next)
        ++count;
    return count;
}
/* Translated buffer heap properties for a non-UMA adapter. Drive the DDI
 * table in the order captured by trial 2911. Heap properties are the
 * non-UMA translation, since trial 2911 stopped at allocation info. */
static int check_committed_buffers(void)
{
    static const D3D12DDI_CPU_PAGE_PROPERTY properties[] = {
        D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE,
        D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE,
        D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK, /* READBACK */
        D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK, /* CUSTOM L0 */
    };
    static const struct {
        int failure;
        HRESULT status;
    } cases[] = {
        {F_NONE, S_OK},
        {F_ALLOC, E_OUTOFMEMORY},
        {F_PQ, E_OUTOFMEMORY},
        {F_RESERVE, E_OUTOFMEMORY},
        {F_MAP, E_OUTOFMEMORY},
        {F_RESIDENT, E_OUTOFMEMORY},
        {F_RESIDENT_PENDING_TIMEOUT, D3DDDIERR_DEVICEREMOVED},
        {F_MAP_REMOVED, D3DDDIERR_DEVICEREMOVED},
    };
    D3D12DDI_DEVICE_FUNCS_CORE_0062 table;
    osvgpu_d3d12_fill_core(&table);
    for (UINT i = 0; i < ARRAYSIZE(properties); i++) {
        D3D12DDIARG_CREATERESOURCE_0003 buffer = buffer_args(65536);
        buffer.Flags = D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE |
            D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS;
        D3D12DDIARG_CREATEHEAP_0001 heap = heap_args(UINT64_MAX, properties[i]);
        heap.Flags = D3D12DDI_HEAP_FLAG_BUFFERS;
        if (heap.MemoryPool == D3D12DDI_MEMORY_POOL_L0)
            heap.Flags |= D3D12DDI_HEAP_FLAG_COHERENT_SYSTEMWIDE;
        for (UINT j = 0; j < ARRAYSIZE(cases); j++) {
            const int before = retained_count();
            reset_resource_mock(cases[j].failure);
            D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 info;
            for (UINT query = 0; query < 2; query++) {
                memset(&info, 0xff, sizeof(info));
                table.pfnCheckResourceAllocationInfo(resource_handle, &buffer,
                    D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_SHADER_RESOURCE |
                    D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_UNORDERED_ACCESS |
                    D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_DETERMINISTIC, 65536, 1, &info);
                CHECK(info.ResourceDataSize == 65536 && info.ResourceDataAlignment == 65536 &&
                    info.Layout == D3D12DDI_TL_ROW_MAJOR && !info.AdditionalDataSize &&
                    !info.AdditionalDataHeaderSize);
            }
            const D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session = {0};
            const D3D12DDI_HEAP_AND_RESOURCE_SIZES sizes =
                table.pfnCalcPrivateHeapAndResourceSizes(resource_handle, &heap, &buffer, session);
            CHECK(sizes.Heap && sizes.Resource);
            const D3D12DDI_HHEAP h = {calloc(1, sizes.Heap)};
            const D3D12DDI_HRESOURCE r = {calloc(1, sizes.Resource)};
            CHECK(h.pDrvPrivate && r.pDrvPrivate);
            const HRESULT result = table.pfnCreateHeapAndResource(resource_handle, &heap, h,
                (D3D12DDI_HRTRESOURCE){0}, &buffer, NULL, session, r);
            CHECK(result == cases[j].status);
            if (result == S_OK) {
                /* CORE_0062 reads INFO_0022 in this little-endian wire order. */
                static const BYTE expected_info[48] = {
                    [2] = 1, [26] = 1, [28] = 1, [32] = 1, [36] = 1,
                };
                CHECK(sizeof(info) == sizeof(expected_info));
                CHECK(!memcmp(&info, expected_info, sizeof(expected_info)));
                CHECK(((struct osvgpu_d3d12_heap *)h.pDrvPrivate)->backing->bytes == 65536);
                CHECK(resource_mock.fence == 2 && !resource_mock.pq_live);
                MEMORY_BASIC_INFORMATION memory;
                CHECK(VirtualQuery(resource_mock.pages, &memory, sizeof(memory)) == sizeof(memory));
                const BOOL wc = properties[i] == D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE;
                /* Wine accepts PAGE_WRITECOMBINE but does not report it. */
                if (!GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version"))
                    CHECK(!!(memory.Protect & PAGE_WRITECOMBINE) == wc);
                CHECK(resource_mock.allocation_version == (wc ?
                    OSVGPU_UMD_RESOURCE_WRITE_COMBINE_VERSION : OSVGPU_UMD_RESOURCE_VERSION));
                void *cpu = NULL;
                if (properties[i] == D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE) {
                    CHECK(table.pfnMapHeap(resource_handle, h, &cpu) == E_INVALIDARG && !cpu);
                } else {
                    CHECK(table.pfnMapHeap(resource_handle, h, &cpu) == S_OK &&
                        cpu == resource_mock.pages);
                    ((volatile BYTE *)cpu)[65535] = 0x7d;
                    table.pfnUnmapHeap(resource_handle, h);
                    CHECK(table.pfnMapHeap(resource_handle, h, &cpu) == S_OK &&
                        ((const volatile BYTE *)cpu)[65535] == 0x7d);
                    table.pfnUnmapHeap(resource_handle, h);
                }
                table.pfnDestroyHeapAndResource(resource_handle, h, r);
                CHECK(resource_mock.deallocs == 1 && resource_mock.frees == 1 &&
                    !pages_committed(resource_mock.pages));
            } else if (result == D3DDDIERR_DEVICEREMOVED) {
                CHECK(resource_device.removed && resource_mock.set_error == 1 &&
                    retained_count() == before + 1 && resource_mock.pq_live &&
                    pages_committed(resource_mock.pages) && !resource_mock.deallocs &&
                    !resource_mock.frees);
                void *cpu = resource_mock.pages;
                CHECK(table.pfnMapHeap(resource_handle, h, &cpu) == result && !cpu);
            } else {
                CHECK(!resource_mock.pq_live && !pages_committed(resource_mock.pages) &&
                    retained_count() == before && !resource_device.removed);
            }
            free(r.pDrvPrivate);
            free(h.pDrvPrivate);
        }
    }
    return 0;
}

static int check_buffer_flags(void)
{
    static const D3D12DDI_RESOURCE_FLAGS_0003 refused[] = {
        D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET,
        D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL,
        D3D12DDI_RESOURCE_FLAG_0003_CROSS_ADAPTER,
        D3D12DDI_RESOURCE_FLAG_0003_SIMULTANEOUS_ACCESS,
        D3D12DDI_RESOURCE_FLAG_0020_VIDEO_DECODE_REFERENCE_ONLY,
        D3D12DDI_RESOURCE_FLAG_0020_CONTENT_PROTECTION,
        D3D12DDI_RESOURCE_FLAG_0041_ONLY_NON_RT_DS_TEXTURE_PLACEMENT,
        D3D12DDI_RESOURCE_FLAG_0041_ONLY_RT_DS_TEXTURE_PLACEMENT,
        D3D12DDI_RESOURCE_FLAG_0041_4MB_ALIGNED,
        D3D12DDI_RESOURCE_FLAG_0073_SAMPLER_FEEDBACK,
        D3D12DDI_RESOURCE_FLAG_0080_VIDEO_ENCODE_REFERENCE_ONLY,
        D3D12DDI_RESOURCE_FLAG_0088_RAYTRACING_ACCELERATION_STRUCTURE,
    };
    reset_resource_mock(F_NONE);
    D3D12DDIARG_CREATERESOURCE_0003 buffer = buffer_args(65536);
    D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 info;
    D3D12DDIARG_CREATEHEAP_0001 heap = heap_args(65536, D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK);
    struct osvgpu_d3d12_heap h;
    struct osvgpu_d3d12_resource r;

    static const D3D12DDI_RESOURCE_FLAGS_0003 accepted[] = {
        D3D12DDI_RESOURCE_FLAG_0003_NONE,
        D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE,
        D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS,
    };
    for (UINT i = 0; i < ARRAYSIZE(accepted); i++) {
        buffer.Flags = accepted[i];
        osvgpu_d3d12_check_allocation_info(resource_handle, &buffer, 0, 0, 1, &info);
        CHECK(info.ResourceDataSize == 65536 && info.ResourceDataAlignment == 65536);
        CHECK(create_resource(&heap, &h, &buffer, &r) == S_OK);
        destroy_resource(&h, &r);
    }
    osvgpu_d3d12_check_allocation_info(resource_handle, &buffer, 0, 4194304, 1, &info);
    CHECK(info.ResourceDataSize == ~(UINT64)0);
    for (UINT i = 0; i < ARRAYSIZE(refused); i++) {
        buffer.Flags = D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE |
            D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS | refused[i];
        osvgpu_d3d12_check_allocation_info(resource_handle, &buffer, 0, 65536, 1, &info);
        CHECK(info.ResourceDataSize == ~(UINT64)0);
        CHECK(create_resource(&heap, &h, &buffer, &r) == E_OUTOFMEMORY);
        CHECK(!h.backing && !r.backing);
    }
    return 0;
}

static int check_resources(void)
{
    CHECK(check_buffer_flags() == 0);
    struct osvgpu_d3d12_heap heap;
    struct osvgpu_d3d12_resource res, placed, tex;
    D3D12DDIARG_CREATEHEAP_0001 h;
    D3D12DDIARG_CREATERESOURCE_0003 r;
    /* Committed WB buffer: exact reserve/map/free tuple, pages freed after dealloc. */
    reset_resource_mock(F_NONE);
    h = heap_args(131072, D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK);
    r = buffer_args(100000);
    CHECK(create_resource(&h, &heap, &r, &res) == S_OK);
    CHECK(resource_mock.reserved_size == 131072 &&
          resource_mock.map_base == resource_mock.reserved_va && resource_mock.map_pages == 32 &&
          resource_mock.pq_live == 0 && resource_mock.residents == 1);
    CHECK(osvgpu_d3d12_resource_address(resource_handle, (D3D12DDI_HRESOURCE){&res}) == 0x200000000ull);
    void *cpu = NULL;
    CHECK(osvgpu_d3d12_map_heap(resource_handle, (D3D12DDI_HHEAP){&heap}, &cpu) == S_OK &&
          cpu == resource_mock.pages);
    BYTE *pages = resource_mock.pages;
    destroy_resource(&heap, &res);
    CHECK(resource_mock.deallocs == 1 && resource_mock.pages_committed_at_dealloc &&
          !pages_committed(pages) && resource_mock.frees == 1 &&
          resource_mock.freed_va == resource_mock.reserved_va && resource_mock.freed_size == resource_mock.reserved_size);
    CHECK(!heap.backing && !res.backing);
    destroy_resource(&heap, &res);
    CHECK(resource_mock.deallocs == 1 && resource_mock.frees == 1);
    /* placed buffer on a base buffer: base destroyed first keeps the backing. */
    reset_resource_mock(F_NONE);
    h = heap_args(262144, D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE);
    r = buffer_args(262144);
    CHECK(create_resource(&h, &heap, &r, &res) == S_OK);
    D3D12DDIARG_CREATERESOURCE_0003 pr = buffer_args(65536);
    pr.ReuseBufferGPUVA.BaseAddress.UMD.hResource.pDrvPrivate = &res;
    pr.ReuseBufferGPUVA.BaseAddress.UMD.Offset = 131072;
    CHECK(create_resource(NULL, &heap, &pr, &placed) == S_OK);
    CHECK(osvgpu_d3d12_resource_address(resource_handle, (D3D12DDI_HRESOURCE){&placed}) == 0x200000000ull + 131072);
    D3D12DDIARG_CREATERESOURCE_0003 over = pr;
    over.ReuseBufferGPUVA.BaseAddress.UMD.Offset = 262144;
    struct osvgpu_d3d12_resource junk;
    CHECK(create_resource(NULL, &heap, &over, &junk) == E_OUTOFMEMORY);
    over.Width = 65537;
    over.ReuseBufferGPUVA.BaseAddress.UMD.Offset = 196608;
    CHECK(create_resource(NULL, &heap, &over, &junk) == E_OUTOFMEMORY); /* padded span past the base */
    { /* glue (card #264): CopyBufferRegion's view of r2 buffers */
        struct osvgpu_d3d12_span span;
        CHECK(osvgpu_d3d12_buffer_span(&resource_device, (D3D12DDI_HRESOURCE){&placed}, &span) &&
              span.address == 0x200000000ull + 131072 && span.bytes == 65536 && span.mapped == 131072);
        CHECK(osvgpu_d3d12_buffer_span(&resource_device, (D3D12DDI_HRESOURCE){&res}, &span) &&
              span.address == 0x200000000ull && span.bytes == 262144 && span.mapped == 262144);
    }
    destroy_resource(&heap, &res);
    CHECK(resource_mock.deallocs == 0 && resource_mock.frees == 0);
    destroy_resource(NULL, &placed);
    CHECK(resource_mock.deallocs == 1 && resource_mock.frees == 1);
    /* textures: 64x1 ROW_MAJOR RowPitch 256 SlicePitch 0 accepted; bad pitch refused; WB texture refused. */
    reset_resource_mock(F_NONE);
    h = heap_args(65536, D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE);
    D3D12DDIARG_ROW_MAJOR_RESOURCE_LAYOUT rm = {256, 0};
    r = tex_args(64, 1, &rm);
    CHECK(create_resource(&h, &heap, &r, &tex) == S_OK && tex.pitch == 256 && tex.bytes == 256);
    destroy_resource(&heap, &tex);
    rm.RowPitch = 320;
    r = tex_args(64, 1, &rm);
    CHECK(create_resource(&h, &heap, &r, &tex) == E_OUTOFMEMORY);
    rm.RowPitch = 252;
    r = tex_args(63, 1, &rm);
    CHECK(create_resource(&h, &heap, &r, &tex) == E_OUTOFMEMORY);
    h = heap_args(65536, D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK);
    r = tex_args(16, 16, NULL);
    CHECK(create_resource(&h, &heap, &r, &tex) == E_OUTOFMEMORY);
    /* A placed texture cannot use a write-back base buffer. */
    reset_resource_mock(F_NONE);
    h = heap_args(131072, D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK);
    r = buffer_args(131072);
    CHECK(create_resource(&h, &heap, &r, &res) == S_OK);
    D3D12DDIARG_CREATERESOURCE_0003 pt = tex_args(16, 16, NULL);
    pt.ReuseBufferGPUVA.BaseAddress.UMD.hResource.pDrvPrivate = &res;
    CHECK(create_resource(NULL, &heap, &pt, &tex) == E_OUTOFMEMORY);
    destroy_resource(&heap, &res);
    /* heap size bounds */
    reset_resource_mock(F_NONE);
    h = heap_args((UINT64)OSVGPU_RESOURCE_MAX_BYTES + 1, D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE);
    CHECK(create_resource(&h, &heap, NULL, NULL) == E_OUTOFMEMORY && resource_mock.allocs == 0);
    h = heap_args(OSVGPU_RESOURCE_MAX_BYTES, D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE);
    CHECK(create_resource(&h, &heap, NULL, NULL) == S_OK);
    destroy_resource(&heap, NULL);
    CHECK(resource_mock.deallocs == 1 && resource_mock.frees == 1);
    h = heap_args(0x100000000ull + 65536, D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE);
    CHECK(create_resource(&h, &heap, NULL, NULL) == E_OUTOFMEMORY && resource_mock.allocs == 1);
    h = heap_args(UINT64_MAX, D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE);
    r = buffer_args((UINT64)OSVGPU_RESOURCE_MAX_BYTES + 1);
    CHECK(create_resource(&h, &heap, &r, &res) == E_OUTOFMEMORY && resource_mock.allocs == 1);
    CHECK(create_resource(&h, &heap, NULL, NULL) == E_OUTOFMEMORY && resource_mock.allocs == 1);
    r = buffer_args(100000);
    CHECK(create_resource(&h, &heap, &r, &res) == S_OK);
    CHECK(heap.backing->bytes == 131072 && res.bytes == 100000);
    destroy_resource(&heap, &res);
    /* allocation info */
    D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 info;
    r = buffer_args(100000);
    osvgpu_d3d12_check_allocation_info(resource_handle, &r, 0, 0, 1, &info);
    CHECK(info.ResourceDataSize == 131072 && info.ResourceDataAlignment == 65536);
    r = buffer_args((UINT64)OSVGPU_RESOURCE_MAX_BYTES + 1);
    osvgpu_d3d12_check_allocation_info(resource_handle, &r, 0, 0, 1, &info);
    CHECK(info.ResourceDataSize == ~(UINT64)0);
    /* Failure paths */
    h = heap_args(65536, D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE);
    r = buffer_args(65536);
    reset_resource_mock(F_ALLOC);
    CHECK(create_resource(&h, &heap, &r, &res) == E_OUTOFMEMORY);
    CHECK(!pages_committed(resource_mock.pages) && !resource_mock.pq_created);
    reset_resource_mock(F_RESERVE);
    CHECK(create_resource(&h, &heap, &r, &res) == E_OUTOFMEMORY);
    CHECK(resource_mock.pq_live == 0 && resource_mock.deallocs == 1 && resource_mock.frees == 0 &&
          !pages_committed(resource_mock.pages) && !resource_device.removed && !heap.backing && !res.backing);
    reset_resource_mock(F_MAP);
    CHECK(create_resource(&h, &heap, &r, &res) == E_OUTOFMEMORY);
    CHECK(resource_mock.pq_live == 0 && resource_mock.deallocs == 1 && resource_mock.frees == 1 &&
          resource_mock.freed_va == resource_mock.reserved_va && !resource_device.removed);
    reset_resource_mock(F_RESIDENT);
    CHECK(create_resource(&h, &heap, &r, &res) == E_OUTOFMEMORY);
    CHECK(resource_mock.pq_live == 0 && resource_mock.deallocs == 1 && resource_mock.frees == 1 &&
          !resource_device.removed);
    reset_resource_mock(F_MAP_MISMATCH);
    HRESULT mm = create_resource(&h, &heap, &r, &res);
    CHECK(mm == E_OUTOFMEMORY && resource_mock.pq_live == 0 && resource_mock.deallocs == 1 &&
          resource_mock.frees == 1 && resource_mock.freed_va == resource_mock.reserved_va);
    int before = retained_count();
    reset_resource_mock(F_MAP_PENDING_TIMEOUT);
    CHECK(create_resource(&h, &heap, &r, &res) == D3DDDIERR_DEVICEREMOVED);
    CHECK(resource_mock.pq_live == 1 && resource_mock.deallocs == 0 && resource_mock.frees == 0 &&
          pages_committed(resource_mock.pages) && resource_device.removed &&
          resource_mock.set_error == 1 && retained_count() == before + 1);
    CHECK(create_resource(&h, &heap, &r, &res) == D3DDDIERR_DEVICEREMOVED); /* removed device refuses */
    before = retained_count();
    reset_resource_mock(F_MAP_REMOVED);
    CHECK(create_resource(&h, &heap, &r, &res) == D3DDDIERR_DEVICEREMOVED);
    CHECK(resource_mock.deallocs == 0 && pages_committed(resource_mock.pages) &&
          retained_count() == before + 1 && resource_device.removed);
    before = retained_count();
    reset_resource_mock(F_DESTROY_PQ);
    CHECK(create_resource(&h, &heap, &r, &res) == D3DDDIERR_DEVICEREMOVED);
    CHECK(resource_mock.deallocs == 0 && pages_committed(resource_mock.pages) &&
          retained_count() == before + 1 && resource_device.removed);
    before = retained_count();
    reset_resource_mock(F_ALLOC_REMOVED);
    CHECK(create_resource(&h, &heap, &r, &res) == D3DDDIERR_DEVICEREMOVED);
    CHECK(retained_count() == before + 1 && pages_committed(resource_mock.pages) &&
          resource_mock.pq_created == 0);
    reset_resource_mock(F_PQ);
    CHECK(create_resource(&h, &heap, &r, &res) == E_OUTOFMEMORY && resource_mock.deallocs == 1 &&
          resource_mock.reserves == 0);
    /* Destroy-time dealloc failure: pages kept, VA kept, device removed */
    reset_resource_mock(F_NONE);
    CHECK(create_resource(&h, &heap, &r, &res) == S_OK);
    resource_mock.fail = F_DEALLOC;
    before = retained_count();
    destroy_resource(&heap, &res);
    CHECK(retained_count() == before + 1 && pages_committed(resource_mock.pages) &&
          resource_mock.frees == 0 && resource_device.removed);
    /* Destroy-time VA free failure: pages released, only VA retained */
    reset_resource_mock(F_NONE);
    CHECK(create_resource(&h, &heap, &r, &res) == S_OK);
    resource_mock.fail = F_FREEVA;
    before = retained_count();
    destroy_resource(&heap, &res);
    CHECK(retained_count() == before + 1 && !pages_committed(resource_mock.pages) &&
          resource_mock.deallocs == 1 && resource_device.removed);
    return 0;
}
