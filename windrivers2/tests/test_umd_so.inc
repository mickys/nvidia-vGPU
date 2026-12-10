/* Shader tokens from suite640 vertex and passthrough. */
static const UINT so_test_vertex[] = {
    0x00010040, 0x00000031, 0x0300005f, 0x00101072, 0x00000000, 0x0300005f,
    0x001010f2, 0x00000001, 0x04000067, 0x001020f2, 0x00000000, 0x00000001,
    0x03000065, 0x001020f2, 0x00000001, 0x03000065, 0x00102032, 0x00000002,
    0x05000036, 0x00102072, 0x00000000, 0x00101246, 0x00000000, 0x05000036,
    0x00102082, 0x00000000, 0x00004001, 0x3f800000, 0x05000036, 0x001020f2,
    0x00000001, 0x00101e46, 0x00000001, 0x0f000032, 0x00102032, 0x00000002,
    0x00101046, 0x00000000, 0x00004002, 0x3f000000, 0xbf000000, 0x00000000,
    0x00000000, 0x00004002, 0x3f000000, 0x3f000000, 0x00000000, 0x00000000,
    0x0100003e,
};
static const UINT so_test_passthrough[] = {
    0x00020040, 0x00000057, 0x05000061, 0x002010f2, 0x00000003, 0x00000000,
    0x00000001, 0x0400005f, 0x002010f2, 0x00000003, 0x00000001, 0x0400005f,
    0x00201032, 0x00000003, 0x00000002, 0x0100185d, 0x0100285c, 0x04000067,
    0x001020f2, 0x00000000, 0x00000001, 0x03000065, 0x001020f2, 0x00000001,
    0x03000065, 0x00102032, 0x00000002, 0x0200005e, 0x00000003, 0x06000036,
    0x001020f2, 0x00000000, 0x00201e46, 0x00000000, 0x00000000, 0x06000036,
    0x001020f2, 0x00000001, 0x00201e46, 0x00000000, 0x00000001, 0x06000036,
    0x00102032, 0x00000002, 0x00201046, 0x00000000, 0x00000002, 0x01000013,
    0x06000036, 0x001020f2, 0x00000000, 0x00201e46, 0x00000001, 0x00000000,
    0x06000036, 0x001020f2, 0x00000001, 0x00201e46, 0x00000001, 0x00000001,
    0x06000036, 0x00102032, 0x00000002, 0x00201046, 0x00000001, 0x00000002,
    0x01000013, 0x06000036, 0x001020f2, 0x00000000, 0x00201e46, 0x00000002,
    0x00000000, 0x06000036, 0x001020f2, 0x00000001, 0x00201e46, 0x00000002,
    0x00000001, 0x06000036, 0x00102032, 0x00000002, 0x00201046, 0x00000002,
    0x00000002, 0x01000013, 0x0100003e,
};

typedef struct {
    osvgpu_umd_device *device;
    BYTE *data[7];
    UINT locks, renders, expected_count, expected_offset;
    const void *expected_capture;
    UINT expected_capture_bytes;
} so_test_fixture;

static HRESULT APIENTRY so_test_lock(HANDLE handle, D3DDDICB_LOCK *lock)
{
    so_test_fixture *fixture = handle;
    assert(lock->hAllocation >= 1 && lock->hAllocation <= 7 && lock->Flags.LockEntire);
    assert(lock->Flags.ReadOnly == (lock->hAllocation == 1 || lock->hAllocation > 5));
    lock->pData = fixture->data[lock->hAllocation - 1];
    ++fixture->locks;
    return S_OK;
}

static HRESULT APIENTRY so_test_unlock(HANDLE handle, const D3DDDICB_UNLOCK *unlock)
{
    so_test_fixture *fixture = handle;
    assert(unlock->NumAllocations == 1 && fixture->locks);
    --fixture->locks;
    return S_OK;
}

static HRESULT APIENTRY so_test_render(HANDLE handle, D3DDDICB_RENDER *render)
{
    so_test_fixture *fixture = handle;
    const struct osvgpu_wddm_draw *draw = fixture->device->command_buffer;
    assert(render->CommandLength == sizeof(*draw) && render->NumAllocations == 4);
    assert(draw->operation == OSVGPU_WDDM_COMMAND_DRAW && draw->count == fixture->expected_count && draw->first == 0);
    assert(draw->buffers[0].stride == 28 && draw->buffers[0].offset == fixture->expected_offset);
    const UINT source = fixture->expected_capture ? 1 : 2;
    assert(fixture->device->allocation_list[draw->buffers[0].allocation].hAllocation == source);
    if (fixture->expected_capture)
        assert(!memcmp(fixture->data[1], fixture->expected_capture, fixture->expected_capture_bytes));
    ++fixture->renders;
    return S_OK;
}

static void test_so_capture_and_draw_auto(void)
{
    FLOAT triangle[3][7] = {
        {-.75f,-.5f,.5f,1,0,0,1}, {0,.75f,.5f,0,1,0,1}, {.75f,-.5f,.5f,0,0,1,1},
    };
    BYTE stream[4][8 * 28];
    memset(stream, 0x5a, sizeof(stream));
    struct osvgpu_wddm_draw packet;
    D3DDDI_ALLOCATIONLIST refs[OSVGPU_DRAW_MAX_ALLOCATIONS];
    const D3DDDI_DEVICECALLBACKS callbacks = {
        .pfnLockCb = so_test_lock, .pfnUnlockCb = so_test_unlock, .pfnRenderCb = so_test_render,
    };
    so_test_fixture fixture = {
        .data = {(BYTE *)triangle, stream[0], stream[1], stream[2], stream[3]},
    };
    osvgpu_umd_device device = {
        .magic = OSVGPU_UMD_DEVICE_HANDLE_MAGIC, .context_created = TRUE, .context = (HANDLE)1,
        .runtime_device.handle = &fixture, .callbacks = &callbacks,
        .command_buffer = &packet, .command_buffer_size = sizeof(packet),
        .allocation_list = refs, .allocation_list_size = ARRAYSIZE(refs),
        .sample_mask = UINT_MAX, .topology = D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST,
        .viewport_count = 1, .viewports = {{0, 0, 32, 32, 0, 1}},
    };
    fixture.device = &device;
    const D3D10DDI_HDEVICE h = {&device};
    D3D10DDIARG_SIGNATURE_ENTRY varying[] = {
        {.SystemValue = D3D10_SB_NAME_POSITION, .Register = 0, .Mask = 15},
        {.Register = 1, .Mask = 15}, {.Register = 2, .Mask = 3},
    };
    const D3D10DDIARG_STAGE_IO_SIGNATURES signature = {
        .pInputSignature = varying, .NumInputSignatureEntries = ARRAYSIZE(varying),
        .pOutputSignature = varying, .NumOutputSignatureEntries = ARRAYSIZE(varying),
    };
    const D3D10DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY entries[] = {{0, 0, 7}, {0, 1, 15}};
    const D3D10DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT desc = {
        so_test_passthrough, entries, ARRAYSIZE(entries), sizeof(triangle[0]),
    };
    SIZE_T size = osvgpu_calc_gs_so_10(h, &desc, &signature);
    assert(size != (SIZE_T)-1);
    D3D10DDI_HSHADER gs = {calloc(1, size)};
    assert(gs.pDrvPrivate);
    osvgpu_create_gs_so_10(h, &desc, gs, (D3D10DDI_HRTSHADER){0}, &signature);
    osvgpu_bind_gs(h, gs);
    assert(device.shaders[OSVGPU_SHADER_GEOMETRY] == gs.pDrvPrivate);

    osvgpu_umd_shader *vs = calloc(1, sizeof(*vs) + sizeof(so_test_vertex));
    assert(vs);
    vs->dwords = ARRAYSIZE(so_test_vertex);
    memcpy(vs->code, so_test_vertex, sizeof(so_test_vertex));
    vs->native_status = S_OK;
    device.shaders[OSVGPU_SHADER_VERTEX] = vs;
    osvgpu_umd_layout layout = {.count = 2, .elements = {
        {0, 0, DXGI_FORMAT_R32G32B32_FLOAT, D3D10_DDI_INPUT_PER_VERTEX_DATA, 0, 0},
        {0, 12, DXGI_FORMAT_R32G32B32A32_FLOAT, D3D10_DDI_INPUT_PER_VERTEX_DATA, 0, 1},
    }};
    device.input_layout = &layout;
    osvgpu_umd_resource buffers[5];
    for (UINT i = 0; i < ARRAYSIZE(buffers); ++i)
        buffers[i] = (osvgpu_umd_resource){.magic = OSVGPU_UMD_RESOURCE_HANDLE_MAGIC,
            .device = &device, .allocated = TRUE, .resident = TRUE, .allocation = i + 1,
            .bind_flags = D3D10_DDI_BIND_VERTEX_BUFFER | (i ? D3D10_DDI_BIND_STREAM_OUTPUT : 0),
            .desc = {.flags = OSVGPU_UMD_RESOURCE_BUFFER, .width = i ? sizeof(stream[0]) : sizeof(triangle)}};
    device.vertex_buffers[0] = &buffers[0];
    device.vertex_strides[0] = sizeof(triangle[0]);
    const D3D10DDI_HRESOURCE targets[] = {{&buffers[1]}, {&buffers[2]}, {&buffers[3]}, {&buffers[4]}};

    osvgpu_so_targets(h, 1, 0, targets, &(UINT){4});
    osvgpu_draw(h, 3, 0);
    assert(!fixture.locks && !fixture.renders && device.last_error == S_OK);
    assert(buffers[1].so_filled == 4 + sizeof(triangle));
    assert(!memcmp(stream[0] + 4, triangle, sizeof(triangle)));
    osvgpu_so_targets(h, 0, 1, NULL, NULL);
    osvgpu_so_targets(h, 1, 0, targets, &(UINT){UINT_MAX});
    osvgpu_draw(h, 3, 0);
    assert(buffers[1].so_filled == 4 + 2 * sizeof(triangle));
    assert(!memcmp(stream[0] + 4 + sizeof(triangle), triangle, sizeof(triangle)));
    assert(stream[0][0] == 0x5a && stream[0][buffers[1].so_filled] == 0x5a);
    puts("PASS stream-output capture, byte offsets and append");

    osvgpu_so_targets(h, 0, 1, NULL, NULL);
    osvgpu_destroy_shader(h, gs);
    free(gs.pDrvPrivate);
    osvgpu_vertex_buffers(h, 0, 1, targets, &(UINT){28}, &(UINT){4});
    osvgpu_umd_resource color = {.device = &device, .allocated = TRUE, .resident = TRUE,
        .allocation = 10, .desc = {.width = 32, .height = 32, .pitch = 128,
            .allocation_bytes = 4096, .format = DXGI_FORMAT_R8G8B8A8_UNORM}};
    osvgpu_umd_rtv view = {.resource = &color, .format = DXGI_FORMAT_R8G8B8A8_UNORM};
    osvgpu_umd_shader ps = {.native_status = S_OK, .program = {.code_bytes = 112, .gprs = 24}};
    vs->program = ps.program;
    ps.program_resource = (osvgpu_umd_resource){.device = &device, .allocated = TRUE,
        .resident = TRUE, .allocation = 11};
    vs->program_resource = ps.program_resource;
    vs->program_resource.allocation = 12;
    device.shaders[OSVGPU_SHADER_PIXEL] = &ps;
    device.render_target_count = 1;
    device.render_targets[0] = &view;
    fixture.expected_count = 6;
    fixture.expected_offset = 4;
    osvgpu_draw_auto(h);
    assert(fixture.renders == 1 && device.last_error == S_OK);
    puts("PASS DrawAuto replay submits the captured range from IA slot zero");

    device.render_target_count = 0;
    device.vertex_buffers[0] = &buffers[0];
    device.vertex_offsets[0] = 0;
    const D3D11DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY split[] = {
        {0, 0, 0, 7}, {0, 1, 1, 15}, {0, 2, 0, 8}, {0, 3, 2, 3},
    };
    const UINT strides[] = {12, 16, 4, 8};
    const D3D11DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT desc11 = {
        so_test_passthrough, split, ARRAYSIZE(split), strides, ARRAYSIZE(strides), UINT_MAX,
    };
    D3D11DDI_DEVICEFUNCS functions;
    osvgpu_init_11_table(&functions, &device);
    size = functions.pfnCalcPrivateGeometryShaderWithStreamOutput(h, &desc11, &signature);
    assert(size != (SIZE_T)-1 && functions.pfnDrawAuto == osvgpu_draw_auto);
    gs.pDrvPrivate = calloc(1, size);
    assert(gs.pDrvPrivate);
    functions.pfnCreateGeometryShaderWithStreamOutput(h, &desc11, gs,
        (D3D10DDI_HRTSHADER){0}, &signature);
    functions.pfnGsSetShader(h, gs);
    buffers[4].desc.width = 3 * strides[3];
    functions.pfnSoSetTargets(h, 4, 0, targets, (const UINT[4]){0});
    functions.pfnDraw(h, 3, 0);
    for (UINT i = 0; i < 4; ++i) assert(buffers[i + 1].so_filled == 3 * strides[i]);
    for (UINT i = 0; i < 3; ++i) {
        assert(!memcmp(stream[0] + i * strides[0], triangle[i], strides[0]));
        assert(!memcmp(stream[1] + i * strides[1], triangle[i] + 3, strides[1]));
        const FLOAT one = 1.0f;
        assert(!memcmp(stream[2] + i * strides[2], &one, sizeof(one)));
        const FLOAT uv[] = {triangle[i][0] * .5f + .5f, .5f - triangle[i][1] * .5f};
        assert(!memcmp(stream[3] + i * strides[3], uv, sizeof(uv)));
    }
    functions.pfnDraw(h, 3, 0);
    for (UINT i = 0; i < 4; ++i) assert(buffers[i + 1].so_filled == 3 * strides[i]);
    assert(!fixture.locks && fixture.renders == 1 && device.last_error == S_OK);
    osvgpu_destroy_shader(h, gs);
    free(gs.pDrvPrivate);
    puts("PASS four D3D11 SO buffers and whole-primitive overflow");

    size = osvgpu_calc_gs_so_10(h, &desc, &signature);
    gs.pDrvPrivate = calloc(1, size);
    assert(gs.pDrvPrivate);
    osvgpu_create_gs_so_10(h, &desc, gs, (D3D10DDI_HRTSHADER){0}, &signature);
    osvgpu_bind_gs(h, gs);
    const UINT16 index_data[] = {99, 3, 1, 2};
    fixture.data[5] = (BYTE *)index_data;
    osvgpu_umd_resource ib = buffers[0];
    ib.allocation = 6;
    ib.bind_flags = D3D10_DDI_BIND_INDEX_BUFFER;
    ib.desc.width = sizeof(index_data);
    osvgpu_index_buffer(h, (D3D10DDI_HRESOURCE){&ib}, DXGI_FORMAT_R16_UINT, 0);
    osvgpu_so_targets(h, 1, 3, targets, &(UINT){0});
    osvgpu_draw_indexed(h, 3, 1, -1);
    assert(buffers[1].so_filled == sizeof(triangle));
    for (UINT i = 0; i < 3; ++i)
        assert(!memcmp(stream[0] + i * 28, triangle[(i + 2) % 3], 28));
    puts("PASS indexed capture follows index order and signed base vertex");

    const FLOAT colors[3][4] = {{0}, {1,1,1,1}, {0,0,0,1}};
    fixture.data[6] = (BYTE *)colors;
    osvgpu_umd_resource instance_buffer = buffers[0];
    instance_buffer.allocation = 7;
    instance_buffer.desc.width = sizeof(colors);
    osvgpu_vertex_buffers(h, 1, 1, &(D3D10DDI_HRESOURCE){&instance_buffer},
        &(UINT){16}, &(UINT){0});
    const D3D10DDIARG_INPUT_ELEMENT_DESC color_element = layout.elements[1];
    layout.elements[1] = (D3D10DDIARG_INPUT_ELEMENT_DESC){
        1, 0, DXGI_FORMAT_R32G32B32A32_FLOAT, D3D10_DDI_INPUT_PER_INSTANCE_DATA, 1, 1};
    osvgpu_so_targets(h, 1, 0, targets, &(UINT){0});
    osvgpu_draw_instanced(h, 3, 2, 0, 1);
    assert(buffers[1].so_filled == 2 * sizeof(triangle));
    for (UINT i = 0; i < 6; ++i) {
        assert(!memcmp(stream[0] + i * 28, triangle[i % 3], 12));
        assert(!memcmp(stream[0] + i * 28 + 12, colors[1 + i / 3], 16));
    }
    puts("PASS instanced capture uses the first instance and per-instance input rate");
    layout.elements[1] = color_element;
    osvgpu_destroy_shader(h, gs);
    free(gs.pDrvPrivate);

    /* Duplicate the suite GS body with an explicit cut between the strips. */
    UINT expanded[2 * ARRAYSIZE(so_test_passthrough)];
    UINT body = 2;
    while ((so_test_passthrough[body] & 2047) != SO_MOV)
        body += (so_test_passthrough[body] >> 24) & 127;
    const UINT body_words = ARRAYSIZE(so_test_passthrough) - body - 1;
    memcpy(expanded, so_test_passthrough, (body + body_words) * sizeof(UINT));
    expanded[body - 1] = 6;
    UINT end = body + body_words;
    expanded[end++] = 0x01000009;
    memcpy(expanded + end, so_test_passthrough + body, body_words * sizeof(UINT));
    end += body_words;
    expanded[end++] = 0x0100003e;
    expanded[1] = end;
    D3D10DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT more = desc;
    more.pShaderCode = expanded;
    size = osvgpu_calc_gs_so_10(h, &more, &signature);
    gs.pDrvPrivate = calloc(1, size);
    assert(gs.pDrvPrivate);
    osvgpu_create_gs_so_10(h, &more, gs, (D3D10DDI_HRTSHADER){0}, &signature);
    osvgpu_bind_gs(h, gs);
    osvgpu_so_targets(h, 1, 0, targets, &(UINT){0});
    osvgpu_draw(h, 3, 0);
    assert(buffers[1].so_filled == 2 * sizeof(triangle));
    assert(!memcmp(stream[0], triangle, sizeof(triangle)));
    assert(!memcmp(stream[0] + sizeof(triangle), triangle, sizeof(triangle)));
    puts("PASS expanded geometry capture uses emits and cut, independent of input count");
    osvgpu_destroy_shader(h, gs);
    free(gs.pDrvPrivate);

    D3D10DDIARG_STAGE_IO_SIGNATURES vs_only_signature = signature;
    vs_only_signature.NumInputSignatureEntries = 0;
    more.pShaderCode = NULL;
    size = osvgpu_calc_gs_so_10(h, &more, &vs_only_signature);
    gs.pDrvPrivate = calloc(1, size);
    assert(gs.pDrvPrivate);
    osvgpu_create_gs_so_10(h, &more, gs, (D3D10DDI_HRTSHADER){0}, &vs_only_signature);
    osvgpu_bind_gs(h, gs);
    device.render_target_count = 1;
    fixture.expected_count = 3;
    fixture.expected_offset = 0;
    fixture.expected_capture = triangle;
    fixture.expected_capture_bytes = sizeof(triangle);
    memset(stream[0], 0x5a, sizeof(stream[0]));
    osvgpu_so_targets(h, 1, 0, targets, &(UINT){0});
    osvgpu_draw(h, 3, 0);
    assert(buffers[1].so_filled == sizeof(triangle));
    assert(fixture.renders == 2 && !fixture.locks && device.last_error == S_OK);
    assert(device.stream_outputs[0] == &buffers[1]);
    puts("PASS VS capture and raster submission in the same draw callback");
    osvgpu_destroy_shader(h, gs);
    free(gs.pDrvPrivate);
    free(vs);
}
