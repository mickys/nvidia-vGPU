#if OSVGPU_INTERNAL_D3D12_LINEAR_RESOURCES
static int check_explicit_heap_categories(void)
{
    reset_resource_mock(F_NONE);
    D3D12DDIARG_CREATEHEAP_0001 props = heap_args(131072, D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE);
    struct osvgpu_d3d12_heap heap;
    props.Flags = D3D12DDI_HEAP_FLAG_BUFFERS | D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES;
    CHECK(create_resource(&props, &heap, NULL, NULL) == E_INVALIDARG);
    CHECK(!resource_mock.allocs);
    props.Flags = D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES;
    CHECK(create_resource(&props, &heap, NULL, NULL) == S_OK);

    D3D12DDIARG_CREATERESOURCE_0003 texture = tex_args(32, 32, NULL);
    texture.ReuseBufferGPUVA.BaseAddress.UMD.Offset = 65536;
    struct osvgpu_d3d12_resource a, b;
    CHECK(create_resource(NULL, &heap, &texture, &a) == E_INVALIDARG);
    texture.Flags = 0;
    CHECK(create_resource(NULL, &heap, &texture, &a) == S_OK);
    CHECK(create_resource(NULL, &heap, &texture, &b) == S_OK);
    CHECK(a.offset == 65536 && b.offset == 65536 && a.backing == b.backing);
    D3D12DDI_COMMAND_LIST_FUNCS_3D_0062 commands;
    CHECK(osvgpu_d3d12_init_table((D3D12DDI_HADAPTER){0}, D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D,
        &commands, sizeof(commands), (D3D12DDI_HRTTABLE){0}) == S_OK);
    struct osvgpu_d3d12_list list = {.magic = OSVGPU_D3D12_LIST_MAGIC, .device = &resource_device,
        .recording = TRUE};
    resource_core.pfnSetCommandListErrorCb = mock_set_list_error;
    resource_device.copy = OSVGPU_D3D12_COPY_BOUND;
    const D3D12DDIARG_RESOURCE_BARRIER_0022 alias = {
        .Type = D3D12DDI_RESOURCE_BARRIER_TYPE_0022_RANGED,
        .Flags = D3D12DDI_RESOURCE_BARRIER_FLAG_0022_ALIASING | D3D12DDI_RESOURCE_BARRIER_FLAG_END_ONLY,
        .Ranged = {.hResource = {&b}, .Range = {0, UINT64_MAX}},
    };
    commands.pfnResourceBarrier((D3D12DDI_HCOMMANDLIST){&list}, 1, &alias);
    CHECK(!list.recording_error && list.count == 4 && list.words[2] == 0x20016044);
    CHECK(resource_mock.allocs == 1 && resource_mock.maps == 1 &&
          resource_mock.reserved_size == 131072);
    destroy_resource(&heap, NULL);
    destroy_resource(NULL, &a);
    CHECK(!resource_mock.deallocs);
    destroy_resource(NULL, &b);
    CHECK(resource_mock.deallocs == 1 && !pages_committed(resource_mock.pages));

    texture.Layout = D3D12DDI_TL_64KB_TILE_UNDEFINED_SWIZZLE;
    texture.ReuseBufferGPUVA.BaseAddress.UMD.Offset = 0;
    CHECK(create_resource(NULL, NULL, &texture, &a) == E_NOTIMPL);
    CHECK(resource_mock.allocs == 1);
    texture = tex_args(32, 32, NULL);
    texture.SampleDesc.Count = 4;
    CHECK(create_resource(&props, &heap, &texture, &a) == E_NOTIMPL);
    CHECK(resource_mock.allocs == 1);
    D3D12DDI_DEVICE_FUNCS_CORE_0062 table;
    osvgpu_d3d12_fill_core(&table);
    UINT quality = UINT_MAX;
    table.pfnCheckMultisampleQualityLevels(resource_handle, texture.Format, 4, 0, &quality);
    CHECK(!quality);
    puts("D3D12 explicit heap categories, single allocation accounting, reserved refusal and no 4x support passed");
    return 0;
}

#define COPY_WINDOW 65536u
#define COPY_VA 0x300000000ull
static unsigned char copy_storage[4 * COPY_WINDOW];

static unsigned char *translate_texture_copy(void *context, uint64_t address)
{
    (void)context;
    return address >= COPY_VA && address - COPY_VA < sizeof(copy_storage) ?
        copy_storage + (address - COPY_VA) : NULL;
}

static int check_linear_texture_copies(void)
{
    static const struct {
        DXGI_FORMAT format;
        UINT blocks, rows, unit;
    } cases[] = {
        {DXGI_FORMAT_R8_UNORM, 16, 16, 1},
        {DXGI_FORMAT_R8G8B8A8_UNORM, 16, 16, 4},
        {DXGI_FORMAT_B8G8R8A8_UNORM, 16, 16, 4},
        {DXGI_FORMAT_R16G16B16A16_FLOAT, 16, 16, 8},
        {DXGI_FORMAT_BC1_UNORM, 4, 4, 8},
        {DXGI_FORMAT_BC3_UNORM, 4, 4, 16},
        {DXGI_FORMAT_BC7_UNORM, 4, 4, 16},
    };
    D3D12DDI_COMMAND_LIST_FUNCS_3D_0062 commands;
    CHECK(osvgpu_d3d12_init_table((D3D12DDI_HADAPTER){0}, D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D,
        &commands, sizeof(commands), (D3D12DDI_HRTTABLE){0}) == S_OK);
    for (UINT c = 0; c < ARRAYSIZE(cases); ++c) {
        memset(copy_storage, 0xee, sizeof(copy_storage));
        const UINT row_bytes = cases[c].blocks * cases[c].unit;
        const UINT rows = cases[c].rows;
        const UINT footprint_bytes = (rows - 1) * 512 + row_bytes;
        for (UINT y = 0; y < rows; ++y)
            for (UINT x = 0; x < row_bytes; ++x)
                copy_storage[512 + y * 512 + x] = (unsigned char)(y * 17 + x);

        reset_resource_mock(F_NONE);
        D3D12DDIARG_CREATERESOURCE_0003 texture = tex_args(16, 16, NULL);
        texture.Format = cases[c].format;
        texture.Flags = 0;
        const D3D12DDIARG_CREATEHEAP_0001 props = heap_args(COPY_WINDOW,
            D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE);
        /* The mock reserve callback supplies a single known VA. Give each
         * backing a separate test mapping for the method-stream interpreter. */
        struct osvgpu_d3d12_heap heaps[4];
        struct osvgpu_d3d12_resource resources[4];
        const D3D12DDIARG_CREATERESOURCE_0003 buffer = buffer_args(512 + footprint_bytes);
        for (UINT i = 0; i < ARRAYSIZE(resources); ++i) {
            CHECK(create_resource(&props, &heaps[i], (i == 0 || i == 3) ? &buffer : &texture,
                &resources[i]) == S_OK);
            resources[i].backing->address = COPY_VA + i * COPY_WINDOW;
        }
        CHECK(resources[1].bytes == rows * 256 && resources[1].pitch == 256);

        const D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT layout = {
            .Format = texture.Format, .PhysicalWidth = cases[c].blocks,
            .PhysicalHeight = rows, .PhysicalDepth = 1, .Pitch = 512,
        };
        const D3D12DDIARG_PLACED_RESOURCE footprint = {
            .Layout = D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, .pLayout = &layout,
        };
        const D3D12DDIARG_VIRTUAL_SUBRESOURCE_PITCHED_LAYOUT virtual_layout = {
            .Format = texture.Format, .VirtualWidth = 16, .VirtualHeight = 16, .VirtualDepth = 1,
            .PhysicalWidth = cases[c].blocks, .PhysicalHeight = rows, .PhysicalDepth = 1, .Pitch = 512,
        };
        const D3D12DDIARG_PLACED_RESOURCE virtual_footprint = {
            .Layout = D3D12DDI_RL_PLACED_VIRTUAL_SUBRESOURCE_PITCHED, .pLayout = &virtual_layout,
        };
        const D3D12DDIARG_PLACED_RESOURCE subresource = {.Layout = D3D12DDI_RL_SELECT_SUBRESOURCE};
        const D3D12DDIARG_BUFFER_PLACEMENT upload = {.BaseAddress.UMD = {{&resources[0]}, 512}};
        const D3D12DDIARG_BUFFER_PLACEMENT source = {.BaseAddress.UMD = {{&resources[1]}, 0}};
        const D3D12DDIARG_BUFFER_PLACEMENT target = {.BaseAddress.UMD = {{&resources[2]}, 0}};
        const D3D12DDIARG_BUFFER_PLACEMENT readback = {.BaseAddress.UMD = {{&resources[3]}, 512}};
        struct osvgpu_d3d12_list list = {
            .magic = OSVGPU_D3D12_LIST_MAGIC, .device = &resource_device, .recording = TRUE,
        };
        const D3D12DDI_HCOMMANDLIST command = {&list};
        resource_core.pfnSetCommandListErrorCb = mock_set_list_error;
        resource_device.copy = OSVGPU_D3D12_COPY_BOUND;

        /* One uncompressed boxed copy and full copies for BC storage. */
        const BOOL boxed = rows == 16;
        const D3D12DDI_BOX box = {.Left = 1, .Top = 1, .Right = 5, .Bottom = 5, .Back = 1};
        commands.pfnCopyTextureRegion(command, &source, subresource, 0, 0, 0, &upload, footprint, NULL);
        commands.pfnCopyTextureRegion(command, &target, subresource, boxed ? 2 : 0, boxed ? 2 : 0, 0,
            &source, subresource, boxed ? &box : NULL);
        commands.pfnCopyTextureRegion(command, &readback, virtual_footprint, 0, 0, 0, &target, subresource, NULL);
        CHECK(!list.recording_error && list.count == 3 * OSVGPU_TWOD_COPY_DWORDS);
        struct standin_run replay = {.twod_bound = 1};
        standin_execute(list.words, list.count, translate_texture_copy, NULL, &replay);
        CHECK(!replay.fault && replay.copies == 3);
        const unsigned char *mapped = copy_storage + 3 * COPY_WINDOW;
        CHECK(mapped[511] == 0xee);
        for (UINT y = 0; y < rows; ++y)
            for (UINT x = 0; x < 512; ++x) {
                unsigned char expected = 0xee;
                if (!boxed && x < row_bytes)
                    expected = copy_storage[512 + y * 512 + x];
                if (boxed && y >= 2 && y < 6 && x >= 2 * cases[c].unit && x < 6 * cases[c].unit)
                    expected = copy_storage[512 + (y - 1) * 512 + x - cases[c].unit];
                CHECK(mapped[512 + y * 512 + x] == expected);
            }
        for (UINT i = 0; i < ARRAYSIZE(resources); ++i)
            destroy_resource(&heaps[i], &resources[i]);
    }
    puts("D3D12 pitched texture upload, boxed copy, BC block copies and readback bytes passed");
    return 0;
}
#endif
