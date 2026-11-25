static BYTE uav_clear_bytes[64];
static unsigned uav_clear_locks, uav_clear_unlocks, uav_clear_renders;
static int uav_clear_order, uav_clear_expect_flush;
static HRESULT uav_clear_lock_result, uav_clear_unlock_result;
static BOOL uav_clear_null_mapping;
static HRESULT uav_clear_render_result;
static void APIENTRY error_resource11(D3D10DDI_HRTCORELAYER core, HRESULT status);

static void test_d3d11_uav_r16_creation(void)
{
    osvgpu_umd_device device = {0};
    const D3D10DDI_CORELAYER_DEVICECALLBACKS core = {.pfnSetErrorCb = error_resource11};
    D3D11DDI_DEVICEFUNCS funcs = {0};
    D3D10DDI_HDEVICE handle = {&device};
    osvgpu_umd_resource resource = {
        .magic = OSVGPU_UMD_RESOURCE_HANDLE_MAGIC, .device = &device,
        .allocated = TRUE, .bind_flags = D3D11_DDI_BIND_UNORDERED_ACCESS,
        .desc = {.flags = OSVGPU_UMD_RESOURCE_BUFFER, .width = 32, .allocation_bytes = 64},
    };
    D3D11DDIARG_CREATEUNORDEREDACCESSVIEW desc = {
        .hDrvResource = {&resource}, .Format = DXGI_FORMAT_R16_UINT,
        .ResourceDimension = D3D10DDIRESOURCE_BUFFER,
        .Buffer = {.FirstElement = 15, .NumElements = 1},
    };
    osvgpu_umd_uav state;
    D3D11DDI_HUNORDEREDACCESSVIEW view = {&state};

    device.magic = OSVGPU_UMD_DEVICE_HANDLE_MAGIC;
    device.core_callbacks = &core;
    osvgpu_set_uav_callbacks_11(&funcs);
    assert(funcs.pfnCalcPrivateUnorderedAccessViewSize(handle, &desc) == sizeof(state));
    desc.Buffer.NumElements = 2;
    assert(funcs.pfnCalcPrivateUnorderedAccessViewSize(handle, &desc) == (SIZE_T)-1);
    desc.Buffer.NumElements = 1;
    resource.desc.width = 31;
    assert(funcs.pfnCalcPrivateUnorderedAccessViewSize(handle, &desc) == (SIZE_T)-1);
    resource.desc.width = 32;
    resource.desc.allocation_bytes = 31;
    assert(funcs.pfnCalcPrivateUnorderedAccessViewSize(handle, &desc) == (SIZE_T)-1);
    resource.desc.allocation_bytes = 64;

    memset(&state, 0xa5, sizeof(state));
    funcs.pfnCreateUnorderedAccessView(handle, &desc, view,
        (D3D11DDI_HRTUNORDEREDACCESSVIEW){0});
    assert(state.device == &device && state.resource == &resource &&
        state.format == DXGI_FORMAT_R16_UINT && state.first_element == 15 &&
        state.element_count == 1 && device.uav_list == &state && device.last_error == S_OK);
    funcs.pfnDestroyUnorderedAccessView(handle, view);
    assert(!state.device && !state.resource && !device.uav_list);
    puts("D3D11 R16_UINT created-view sizing: logical width, allocation limit, ownership and destruction passed");
}

static HRESULT APIENTRY uav_clear_lock(HANDLE handle, D3DDDICB_LOCK *args)
{
    assert(handle == (HANDLE)31 && args->hAllocation == 901);
    assert(args->Flags.LockEntire && args->Flags.WriteOnly);
    if (uav_clear_expect_flush) assert(uav_clear_order == 1);
    ++uav_clear_locks;
    if (FAILED(uav_clear_lock_result)) return uav_clear_lock_result;
    if (!uav_clear_null_mapping) args->pData = uav_clear_bytes;
    uav_clear_order = 2;
    return S_OK;
}

static HRESULT APIENTRY uav_clear_unlock(HANDLE handle, const D3DDDICB_UNLOCK *args)
{
    assert(handle == (HANDLE)31 && args->NumAllocations == 1 &&
        *args->phAllocations == 901);
    ++uav_clear_unlocks;
    if (uav_clear_expect_flush) assert(uav_clear_order == 2);
    return uav_clear_unlock_result;
}

static HRESULT APIENTRY uav_clear_render(HANDLE handle, D3DDDICB_RENDER *args)
{
    assert(handle == (HANDLE)31 && args->CommandLength == 1 &&
        args->NumAllocations == 1);
    ++uav_clear_renders;
    uav_clear_order = 1;
    return uav_clear_render_result;
}

static void test_d3d11_clear_uav_uint(void)
{
    osvgpu_umd_device device = {0};
    osvgpu_umd_device foreign_resource_owner = {0};
    D3D10DDI_HDEVICE handle = {&device};
    D3D11DDI_DEVICEFUNCS funcs;
    D3DDDI_DEVICECALLBACKS callbacks = {
        .pfnLockCb = uav_clear_lock,
        .pfnUnlockCb = uav_clear_unlock,
        .pfnRenderCb = uav_clear_render,
    };
    osvgpu_umd_resource resource = {
        .magic = OSVGPU_UMD_RESOURCE_HANDLE_MAGIC,
        .device = &device,
        .allocation = 901,
        .usage = D3D10_DDI_USAGE_DEFAULT,
        .bind_flags = D3D11_DDI_BIND_UNORDERED_ACCESS,
        .allocated = TRUE,
        .desc = {.flags = OSVGPU_UMD_RESOURCE_BUFFER,
            .width = sizeof(uav_clear_bytes), .allocation_bytes = sizeof(uav_clear_bytes)},
    };
    osvgpu_umd_uav view = {.device = &device, .resource = &resource,
        .format = DXGI_FORMAT_R32_UINT, .first_element = 2, .element_count = 3};
    osvgpu_umd_uav foreign_view = {.device = &device, .resource = &resource,
        .format = DXGI_FORMAT_R32_UINT, .first_element = 2, .element_count = 3};
    BYTE pending_command = 0;
    D3DDDI_ALLOCATIONLIST pending_allocation = {.hAllocation = 777};
    const UINT values[4] = {0x12345678u, 0x87654321u, 0x7fc12345u, 0xff800001u};
    const D3D11DDI_HUNORDEREDACCESSVIEW view_handle = {&view};
    BYTE before[sizeof(uav_clear_bytes)];

    device.magic = OSVGPU_UMD_DEVICE_HANDLE_MAGIC;
    device.callbacks = &callbacks;
    device.runtime_device.handle = (HANDLE)31;
    device.uav_list = &view;
    osvgpu_init_11_table(&funcs, &device);
    assert(funcs.pfnClearUnorderedAccessViewUint == osvgpu_clear_uav_uint_11);
    device.context_created = TRUE; device.context = (HANDLE)4;
    device.command_buffer = &pending_command; device.command_buffer_size = 1;
    device.allocation_list = &pending_allocation; device.allocation_list_size = 1;

    /* R32_UINT writes one full word per element, respecting prefix/suffix guards. */
    memset(uav_clear_bytes, 0xa5, sizeof(uav_clear_bytes));
    uav_clear_locks = uav_clear_unlocks = uav_clear_renders = 0;
    uav_clear_order = 0; uav_clear_expect_flush = TRUE;
    uav_clear_lock_result = uav_clear_unlock_result = uav_clear_render_result = S_OK;
    uav_clear_null_mapping = FALSE;
    device.render_pending = TRUE; device.pending_command_bytes = 1;
    device.pending_allocations = 1;
    funcs.pfnClearUnorderedAccessViewUint(handle, view_handle, values);
    assert(device.last_error == S_OK && !device.render_pending &&
        uav_clear_renders == 1 && uav_clear_locks == 1 && uav_clear_unlocks == 1);
    uav_clear_expect_flush = FALSE;
    for (UINT i = 0; i < sizeof(uav_clear_bytes); ++i) {
        BYTE expected = i >= 8 && i < 20 ? ((const BYTE *)&values[0])[i % 4] : 0xa5;
        assert(uav_clear_bytes[i] == expected);
    }

    /* The 128-bit FLOAT view receives all four original UINT bit patterns. */
    view.format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    view.first_element = 1; view.element_count = 1;
    resource.desc.width = sizeof(uav_clear_bytes) / 2 - 1;
    funcs.pfnClearUnorderedAccessViewUint(handle, view_handle, values);
    assert(device.last_error == E_INVALIDARG && uav_clear_locks == 1);
    resource.desc.width = sizeof(uav_clear_bytes);
    memset(uav_clear_bytes, 0xa5, sizeof(uav_clear_bytes));
    funcs.pfnClearUnorderedAccessViewUint(handle, view_handle, values);
    assert(device.last_error == S_OK && uav_clear_locks == 2 && uav_clear_unlocks == 2);
    for (UINT i = 0; i < 16; ++i) assert(uav_clear_bytes[i] == 0xa5);
    for (UINT i = 32; i < sizeof(uav_clear_bytes); ++i) assert(uav_clear_bytes[i] == 0xa5);
    assert(!memcmp(uav_clear_bytes + 16, values, sizeof(values)));

    /* RGBA32_UINT has the same raw four-word clear contract and stride. */
    view.format = DXGI_FORMAT_R32G32B32A32_UINT;
    view.first_element = 2; view.element_count = 2;
    memset(uav_clear_bytes, 0xa5, sizeof(uav_clear_bytes));
    funcs.pfnClearUnorderedAccessViewUint(handle, view_handle, values);
    assert(device.last_error == S_OK && uav_clear_locks == 3 && uav_clear_unlocks == 3);
    for (UINT i = 0; i < 32; ++i) assert(uav_clear_bytes[i] == 0xa5);
    for (UINT i = 32; i < 64; ++i)
        assert(uav_clear_bytes[i] == ((const BYTE *)values)[(i - 32) % sizeof(values)]);

    /* R16_UINT copies only the low word of Values[0]. */
    view.format = DXGI_FORMAT_R16_UINT;
    view.first_element = 5; view.element_count = 3;
    memset(uav_clear_bytes, 0xa5, sizeof(uav_clear_bytes));
    funcs.pfnClearUnorderedAccessViewUint(handle, view_handle, values);
    assert(device.last_error == S_OK && uav_clear_locks == 4 && uav_clear_unlocks == 4);
    for (UINT i = 0; i < sizeof(uav_clear_bytes); ++i)
        assert(uav_clear_bytes[i] == (i >= 10 && i < 16 ?
            ((const BYTE *)&values[0])[i % 2] : 0xa5));

    /* R8_UINT copies only the low byte of Values[0]. */
    view.format = DXGI_FORMAT_R8_UINT;
    view.first_element = 3; view.element_count = 5;
    memset(uav_clear_bytes, 0xa5, sizeof(uav_clear_bytes));
    funcs.pfnClearUnorderedAccessViewUint(handle, view_handle, values);
    assert(device.last_error == S_OK && uav_clear_locks == 5 && uav_clear_unlocks == 5);
    for (UINT i = 0; i < sizeof(uav_clear_bytes); ++i)
        assert(uav_clear_bytes[i] == (i >= 3 && i < 8 ? 0x78 : 0xa5));

    /* RGBA8_UINT is four independently truncated channels in a 4-byte element. */
    view.format = DXGI_FORMAT_R8G8B8A8_UINT;
    view.first_element = 2; view.element_count = 3;
    memset(uav_clear_bytes, 0xa5, sizeof(uav_clear_bytes));
    funcs.pfnClearUnorderedAccessViewUint(handle, view_handle, values);
    assert(device.last_error == S_OK && uav_clear_locks == 6 && uav_clear_unlocks == 6);
    for (UINT i = 0; i < sizeof(uav_clear_bytes); ++i) {
        BYTE expected = 0xa5;
        if (i >= 8 && i < 20)
            expected = (BYTE)values[(i - 8) % 4];
        assert(uav_clear_bytes[i] == expected);
    }

    memcpy(before, uav_clear_bytes, sizeof(before));
    uav_clear_expect_flush = FALSE;
    funcs.pfnClearUnorderedAccessViewUint(handle, view_handle, NULL);
    assert(device.last_error == E_INVALIDARG && uav_clear_locks == 6 &&
        !memcmp(before, uav_clear_bytes, sizeof(before)));
    funcs.pfnClearUnorderedAccessViewUint(handle,
        (D3D11DDI_HUNORDEREDACCESSVIEW){&foreign_view}, values);
    assert(device.last_error == E_INVALIDARG && uav_clear_locks == 6);
    resource.device = &foreign_resource_owner;
    funcs.pfnClearUnorderedAccessViewUint(handle, view_handle, values);
    assert(device.last_error == E_INVALIDARG && uav_clear_locks == 6);
    resource.device = &device;
    resource.magic = 0;
    funcs.pfnClearUnorderedAccessViewUint(handle, view_handle, values);
    assert(device.last_error == E_INVALIDARG && uav_clear_locks == 6);
    resource.magic = OSVGPU_UMD_RESOURCE_HANDLE_MAGIC;
    view.format = DXGI_FORMAT_R32_SINT;
    funcs.pfnClearUnorderedAccessViewUint(handle, view_handle, values);
    assert(device.last_error == E_INVALIDARG && uav_clear_locks == 6);
    view.format = DXGI_FORMAT_R8_UINT;
    view.first_element = UINT_MAX; view.element_count = 2;
    funcs.pfnClearUnorderedAccessViewUint(handle, view_handle, values);
    assert(device.last_error == E_INVALIDARG && uav_clear_locks == 6);
    view.first_element = 3; view.element_count = 5;

    /* Exercise RGBA8_UINT via the public create, clear and destroy callbacks. */
    osvgpu_umd_uav rgba8_state = {0};
    D3D11DDI_HUNORDEREDACCESSVIEW rgba8_handle = {&rgba8_state};
    D3D11DDIARG_CREATEUNORDEREDACCESSVIEW rgba8_desc = {
        .hDrvResource = {&resource}, .Format = DXGI_FORMAT_R8G8B8A8_UINT,
        .ResourceDimension = D3D10DDIRESOURCE_BUFFER,
        .Buffer = {.FirstElement = 1, .NumElements = 15},
    };
    assert(funcs.pfnCalcPrivateUnorderedAccessViewSize(handle, &rgba8_desc) == sizeof(rgba8_state));
    funcs.pfnCreateUnorderedAccessView(handle, &rgba8_desc, rgba8_handle,
        (D3D11DDI_HRTUNORDEREDACCESSVIEW){0});
    assert(rgba8_state.device == &device && rgba8_state.resource == &resource &&
        rgba8_state.format == DXGI_FORMAT_R8G8B8A8_UINT &&
        rgba8_state.first_element == 1 && rgba8_state.element_count == 15 &&
        device.uav_list == &rgba8_state);
    UINT rgba8_values[4] = {0x12345678u, 0xabcdef01u, 0xffffff80u, 0x01020304u};
    memset(uav_clear_bytes, 0xa5, sizeof(uav_clear_bytes));
    UINT rgba8_locks = uav_clear_locks, rgba8_unlocks = uav_clear_unlocks;
    funcs.pfnClearUnorderedAccessViewUint(handle, rgba8_handle, rgba8_values);
    assert(device.last_error == S_OK && uav_clear_locks == rgba8_locks + 1 &&
        uav_clear_unlocks == rgba8_unlocks + 1);
    for (UINT i = 0; i < sizeof(uav_clear_bytes); ++i) {
        BYTE expected = 0xa5;
        if (i >= 4)
            expected = (BYTE)rgba8_values[(i - 4) % 4];
        assert(uav_clear_bytes[i] == expected);
    }
    memcpy(before, uav_clear_bytes, sizeof(before));
    funcs.pfnClearUnorderedAccessViewFloat(handle, rgba8_handle, (const FLOAT *)rgba8_values);
    assert(device.last_error == E_INVALIDARG && uav_clear_locks == rgba8_locks + 1 &&
        uav_clear_unlocks == rgba8_unlocks + 1 &&
        !memcmp(before, uav_clear_bytes, sizeof(before)));
    rgba8_desc.Buffer.FirstElement = 15; rgba8_desc.Buffer.NumElements = 2;
    assert(funcs.pfnCalcPrivateUnorderedAccessViewSize(handle, &rgba8_desc) == (SIZE_T)-1);
    rgba8_state.first_element = 15; rgba8_state.element_count = 2;
    funcs.pfnClearUnorderedAccessViewUint(handle, rgba8_handle, rgba8_values);
    assert(device.last_error == E_INVALIDARG && uav_clear_locks == rgba8_locks + 1 &&
        !memcmp(before, uav_clear_bytes, sizeof(before)));
    funcs.pfnDestroyUnorderedAccessView(handle, rgba8_handle);
    assert(!rgba8_state.device && device.uav_list == &view);

    /* A mapped or non-default resource is rejected before locking. */
    resource.mapped = 1;
    funcs.pfnClearUnorderedAccessViewUint(handle, view_handle, values);
    assert(device.last_error == E_INVALIDARG && uav_clear_locks == 7);
    resource.mapped = 0; resource.usage = D3D10_DDI_USAGE_DYNAMIC;
    funcs.pfnClearUnorderedAccessViewUint(handle, view_handle, values);
    assert(device.last_error == E_INVALIDARG && uav_clear_locks == 7);
    resource.usage = D3D10_DDI_USAGE_DEFAULT;

    memcpy(before, uav_clear_bytes, sizeof(before));
    uav_clear_lock_result = E_FAIL;
    funcs.pfnClearUnorderedAccessViewUint(handle, view_handle, values);
    assert(device.last_error == E_FAIL && uav_clear_locks == 8 &&
        uav_clear_unlocks == 7 && !memcmp(before, uav_clear_bytes, sizeof(before)));
    uav_clear_lock_result = S_OK; uav_clear_null_mapping = TRUE;
    funcs.pfnClearUnorderedAccessViewUint(handle, view_handle, values);
    assert(device.last_error == E_FAIL && uav_clear_locks == 9 &&
        uav_clear_unlocks == 8 && !memcmp(before, uav_clear_bytes, sizeof(before)));
    uav_clear_null_mapping = FALSE; uav_clear_unlock_result = E_FAIL;
    funcs.pfnClearUnorderedAccessViewUint(handle, view_handle, values);
    assert(device.last_error == E_FAIL && uav_clear_locks == 10 && uav_clear_unlocks == 9);

    /* A failed pending Render returns before Lock and leaves every byte intact. */
    memcpy(before, uav_clear_bytes, sizeof(before));
    uav_clear_unlock_result = S_OK; uav_clear_render_result = E_FAIL;
    device.render_pending = TRUE; device.pending_command_bytes = 1;
    device.pending_allocations = 1;
    funcs.pfnClearUnorderedAccessViewUint(handle, view_handle, values);
    assert(device.last_error == E_FAIL && device.render_pending &&
        uav_clear_renders == 2 && uav_clear_locks == 10 && uav_clear_unlocks == 9 &&
        !memcmp(before, uav_clear_bytes, sizeof(before)));
    puts("D3D11 ClearUnorderedAccessViewUint: typed formats, ownership, range guards, callback failures and render ordering passed");
}

static void test_d3d11_clear_uav_float(void)
{
    osvgpu_umd_device device = {0}, foreign_owner = {0};
    D3D10DDI_HDEVICE handle = {&device};
    D3D11DDI_DEVICEFUNCS funcs;
    D3DDDI_DEVICECALLBACKS callbacks = {
        .pfnLockCb = uav_clear_lock, .pfnUnlockCb = uav_clear_unlock,
        .pfnRenderCb = uav_clear_render,
    };
    osvgpu_umd_resource resource = {
        .magic = OSVGPU_UMD_RESOURCE_HANDLE_MAGIC, .device = &device,
        .allocation = 901, .usage = D3D10_DDI_USAGE_DEFAULT,
        .bind_flags = D3D11_DDI_BIND_UNORDERED_ACCESS, .allocated = TRUE,
        .desc = {.flags = OSVGPU_UMD_RESOURCE_BUFFER,
            .width = sizeof(uav_clear_bytes), .allocation_bytes = sizeof(uav_clear_bytes)},
    };
    osvgpu_umd_uav view = {.device = &device, .resource = &resource,
        .format = DXGI_FORMAT_R32G32B32A32_FLOAT, .first_element = 1, .element_count = 2};
    osvgpu_umd_uav foreign_view = view;
    D3D11DDI_HUNORDEREDACCESSVIEW view_handle = {&view};
    const FLOAT values[4] = {1.25f, -3.5f, 0.0f, -0.0f};
    const UINT nonfinite_bits[4] = {0x7f800000u, 0xff800000u, 0x7fc12345u, 0xffc54321u};
    FLOAT nonfinite[4];
    BYTE before[sizeof(uav_clear_bytes)];
    BYTE pending_command = 0;
    D3DDDI_ALLOCATIONLIST pending_allocation = {.hAllocation = 777};

    device.magic = OSVGPU_UMD_DEVICE_HANDLE_MAGIC;
    device.callbacks = &callbacks; device.runtime_device.handle = (HANDLE)31;
    device.uav_list = &view;
    osvgpu_init_11_table(&funcs, &device);
    assert(funcs.pfnClearUnorderedAccessViewFloat == osvgpu_clear_uav_float_11);
    device.context_created = TRUE; device.context = (HANDLE)4;
    device.command_buffer = &pending_command; device.command_buffer_size = 1;
    device.allocation_list = &pending_allocation; device.allocation_list_size = 1;
    memset(uav_clear_bytes, 0xa5, sizeof(uav_clear_bytes));
    uav_clear_locks = uav_clear_unlocks = uav_clear_renders = 0;
    uav_clear_order = 0; uav_clear_expect_flush = TRUE;
    uav_clear_lock_result = uav_clear_unlock_result = uav_clear_render_result = S_OK;
    uav_clear_null_mapping = FALSE;
    memcpy(nonfinite, nonfinite_bits, sizeof(nonfinite));
    device.render_pending = TRUE; device.pending_command_bytes = 1;
    device.pending_allocations = 1;
    funcs.pfnClearUnorderedAccessViewFloat(handle, view_handle, values);
    assert(device.last_error == S_OK && !device.render_pending &&
        uav_clear_renders == 1 && uav_clear_locks == 1 && uav_clear_unlocks == 1);
    uav_clear_expect_flush = FALSE;
    for (UINT i = 0; i < sizeof(uav_clear_bytes); ++i) {
        BYTE expected = i >= 16 && i < 48 ? ((const BYTE *)values)[(i - 16) % 16] : 0xa5;
        assert(uav_clear_bytes[i] == expected);
    }

    /* The typed FLOAT path copies finite values and signed zero bit-for-bit. */
    memset(uav_clear_bytes, 0xa5, sizeof(uav_clear_bytes));
    view.first_element = 2; view.element_count = 1;
    funcs.pfnClearUnorderedAccessViewFloat(handle, view_handle, nonfinite);
    assert(device.last_error == S_OK && uav_clear_locks == 2 && uav_clear_unlocks == 2);
    assert(!memcmp(uav_clear_bytes + 32, nonfinite, sizeof(nonfinite)));
    for (UINT i = 0; i < 32; ++i) assert(uav_clear_bytes[i] == 0xa5);
    for (UINT i = 48; i < sizeof(uav_clear_bytes); ++i) assert(uav_clear_bytes[i] == 0xa5);

    memcpy(before, uav_clear_bytes, sizeof(before));
    funcs.pfnClearUnorderedAccessViewFloat(handle, view_handle, NULL);
    assert(device.last_error == E_INVALIDARG && uav_clear_locks == 2 &&
        !memcmp(before, uav_clear_bytes, sizeof(before)));
    view.format = DXGI_FORMAT_R8_UINT;
    funcs.pfnClearUnorderedAccessViewFloat(handle, view_handle, values);
    assert(device.last_error == E_INVALIDARG && uav_clear_locks == 2 &&
        !memcmp(before, uav_clear_bytes, sizeof(before)));
    view.format = DXGI_FORMAT_R32_UINT;
    funcs.pfnClearUnorderedAccessViewFloat(handle, view_handle, values);
    assert(device.last_error == E_INVALIDARG && uav_clear_locks == 2);
    view.format = DXGI_FORMAT_R32G32B32A32_UINT;
    funcs.pfnClearUnorderedAccessViewFloat(handle, view_handle, values);
    assert(device.last_error == E_INVALIDARG && uav_clear_locks == 2 &&
        !memcmp(before, uav_clear_bytes, sizeof(before)));
    view.format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    view_handle = (D3D11DDI_HUNORDEREDACCESSVIEW){&foreign_view};
    funcs.pfnClearUnorderedAccessViewFloat(handle, view_handle, values);
    assert(device.last_error == E_INVALIDARG && uav_clear_locks == 2);
    view_handle = (D3D11DDI_HUNORDEREDACCESSVIEW){&view};
    resource.device = &foreign_owner;
    funcs.pfnClearUnorderedAccessViewFloat(handle, view_handle, values);
    assert(device.last_error == E_INVALIDARG && uav_clear_locks == 2);
    resource.device = &device;
    view.first_element = UINT_MAX; view.element_count = 2;
    funcs.pfnClearUnorderedAccessViewFloat(handle, view_handle, values);
    assert(device.last_error == E_INVALIDARG && uav_clear_locks == 2);
    view.first_element = 2; view.element_count = 1;
    resource.allocated = FALSE;
    funcs.pfnClearUnorderedAccessViewFloat(handle, view_handle, values);
    assert(device.last_error == E_INVALIDARG && uav_clear_locks == 2);
    resource.allocated = TRUE;
    resource.allocation = 0;
    funcs.pfnClearUnorderedAccessViewFloat(handle, view_handle, values);
    assert(device.last_error == E_INVALIDARG && uav_clear_locks == 2);
    resource.allocation = 901;
    resource.bind_flags = 0;
    funcs.pfnClearUnorderedAccessViewFloat(handle, view_handle, values);
    assert(device.last_error == E_INVALIDARG && uav_clear_locks == 2);
    resource.bind_flags = D3D11_DDI_BIND_UNORDERED_ACCESS;
    D3DDDI_DEVICECALLBACKS missing_lock = callbacks;
    missing_lock.pfnLockCb = NULL; device.callbacks = &missing_lock;
    funcs.pfnClearUnorderedAccessViewFloat(handle, view_handle, values);
    assert(device.last_error == E_INVALIDARG && uav_clear_locks == 2);
    D3DDDI_DEVICECALLBACKS missing_unlock = callbacks;
    missing_unlock.pfnUnlockCb = NULL; device.callbacks = &missing_unlock;
    funcs.pfnClearUnorderedAccessViewFloat(handle, view_handle, values);
    assert(device.last_error == E_INVALIDARG && uav_clear_locks == 2);
    device.callbacks = &callbacks;
    resource.mapped = 1;
    funcs.pfnClearUnorderedAccessViewFloat(handle, view_handle, values);
    assert(device.last_error == E_INVALIDARG && uav_clear_locks == 2);
    resource.mapped = 0; resource.usage = D3D10_DDI_USAGE_DYNAMIC;
    funcs.pfnClearUnorderedAccessViewFloat(handle, view_handle, values);
    assert(device.last_error == E_INVALIDARG && uav_clear_locks == 2);
    resource.usage = D3D10_DDI_USAGE_DEFAULT;

    memcpy(before, uav_clear_bytes, sizeof(before));
    uav_clear_lock_result = E_FAIL;
    funcs.pfnClearUnorderedAccessViewFloat(handle, view_handle, values);
    assert(device.last_error == E_FAIL && uav_clear_locks == 3 &&
        uav_clear_unlocks == 2 && !memcmp(before, uav_clear_bytes, sizeof(before)));
    uav_clear_lock_result = S_OK; uav_clear_null_mapping = TRUE;
    funcs.pfnClearUnorderedAccessViewFloat(handle, view_handle, values);
    assert(device.last_error == E_FAIL && uav_clear_locks == 4 && uav_clear_unlocks == 3 &&
        !memcmp(before, uav_clear_bytes, sizeof(before)));
    uav_clear_null_mapping = FALSE; uav_clear_unlock_result = E_FAIL;
    funcs.pfnClearUnorderedAccessViewFloat(handle, view_handle, values);
    assert(device.last_error == E_FAIL && uav_clear_locks == 5 && uav_clear_unlocks == 4);
    memcpy(before, uav_clear_bytes, sizeof(before));
    uav_clear_unlock_result = S_OK; uav_clear_render_result = E_FAIL;
    device.render_pending = TRUE; device.pending_command_bytes = 1; device.pending_allocations = 1;
    funcs.pfnClearUnorderedAccessViewFloat(handle, view_handle, values);
    assert(device.last_error == E_FAIL && device.render_pending && uav_clear_renders == 2 &&
        uav_clear_locks == 5 && uav_clear_unlocks == 4 &&
        !memcmp(before, uav_clear_bytes, sizeof(before)));
    uav_clear_render_result = S_OK;
    /* Exercise the actual created R32_FLOAT view through both clear callbacks.
     * Only Values[0] belongs to a single-component element; all other bytes
     * and the two surrounding ranges must remain unchanged. */
    device.render_pending = FALSE;
    device.pending_command_bytes = device.pending_allocations = 0;
    uav_clear_unlock_result = S_OK;
    uav_clear_null_mapping = FALSE;
    osvgpu_umd_uav single_state = {0};
    D3D11DDI_HUNORDEREDACCESSVIEW single_handle = {&single_state};
    D3D11DDIARG_CREATEUNORDEREDACCESSVIEW single_desc = {
        .hDrvResource = {&resource}, .Format = DXGI_FORMAT_R32_FLOAT,
        .ResourceDimension = D3D10DDIRESOURCE_BUFFER,
        .Buffer = {.FirstElement = 2, .NumElements = 3},
    };
    assert(funcs.pfnCalcPrivateUnorderedAccessViewSize(handle, &single_desc) == sizeof(single_state));
    funcs.pfnCreateUnorderedAccessView(handle, &single_desc, single_handle,
        (D3D11DDI_HRTUNORDEREDACCESSVIEW){0});
    assert(single_state.device == &device && single_state.resource == &resource &&
        single_state.format == DXGI_FORMAT_R32_FLOAT && device.uav_list == &single_state);
    const UINT patterns[] = {0x80000000u, 0x7fc12345u, 0x7f800000u, 0x3fa00000u};
    for (UINT p = 0; p < ARRAYSIZE(patterns); ++p) {
        UINT raw[4] = {patterns[p], 0xdeadbeefu, 0xff800000u, 0x7fc54321u};
        FLOAT single_values[4];
        memcpy(single_values, raw, sizeof(raw));
        memset(uav_clear_bytes, 0xa5, sizeof(uav_clear_bytes));
        const UINT locks = uav_clear_locks, unlocks = uav_clear_unlocks;
        funcs.pfnClearUnorderedAccessViewFloat(handle, single_handle, single_values);
        assert(device.last_error == S_OK && uav_clear_locks == locks + 1 &&
            uav_clear_unlocks == unlocks + 1);
        for (UINT i = 0; i < sizeof(uav_clear_bytes); ++i)
            assert(uav_clear_bytes[i] == (i >= 8 && i < 20 ?
                ((BYTE *)&raw[0])[(i - 8) % sizeof(UINT)] : 0xa5));
        memset(uav_clear_bytes, 0xa5, sizeof(uav_clear_bytes));
        funcs.pfnClearUnorderedAccessViewUint(handle, single_handle, raw);
        assert(device.last_error == S_OK && uav_clear_locks == locks + 2 &&
            uav_clear_unlocks == unlocks + 2);
        for (UINT i = 0; i < sizeof(uav_clear_bytes); ++i)
            assert(uav_clear_bytes[i] == (i >= 8 && i < 20 ?
                ((BYTE *)&raw[0])[(i - 8) % sizeof(UINT)] : 0xa5));
    }
    memcpy(before, uav_clear_bytes, sizeof(before));
    UINT locks_before = uav_clear_locks;
    single_state.first_element = UINT_MAX;
    funcs.pfnClearUnorderedAccessViewFloat(handle, single_handle, values);
    assert(device.last_error == E_INVALIDARG && uav_clear_locks == locks_before &&
        !memcmp(before, uav_clear_bytes, sizeof(before)));
    single_state.first_element = 2;
    device.render_pending = TRUE;
    device.pending_command_bytes = device.pending_allocations = 1;
    uav_clear_render_result = E_FAIL;
    funcs.pfnClearUnorderedAccessViewFloat(handle, single_handle, values);
    assert(device.last_error == E_FAIL && device.render_pending &&
        uav_clear_locks == locks_before && !memcmp(before, uav_clear_bytes, sizeof(before)));
    device.render_pending = FALSE;
    device.pending_command_bytes = device.pending_allocations = 0;
    uav_clear_render_result = S_OK;
    funcs.pfnDestroyUnorderedAccessView(handle, single_handle);
    assert(!single_state.device && device.uav_list == &view);
    /* A view created through the public DDI owns the exact two-word clear. */
    osvgpu_umd_uav pair_state = {0};
    D3D11DDI_HUNORDEREDACCESSVIEW pair_handle = {&pair_state};
    D3D11DDIARG_CREATEUNORDEREDACCESSVIEW pair_desc = single_desc;
    pair_desc.Format = DXGI_FORMAT_R32G32_UINT;
    pair_desc.Buffer.FirstElement = 1;
    pair_desc.Buffer.NumElements = 2;
    assert(funcs.pfnCalcPrivateUnorderedAccessViewSize(handle, &pair_desc) == sizeof(pair_state));
    funcs.pfnCreateUnorderedAccessView(handle, &pair_desc, pair_handle,
        (D3D11DDI_HRTUNORDEREDACCESSVIEW){0});
    assert(pair_state.device == &device && pair_state.resource == &resource &&
        pair_state.format == DXGI_FORMAT_R32G32_UINT && device.uav_list == &pair_state);
    const UINT pair_values[4] = {0x01234567u, 0x89abcdefu, 0xdeadbeefu, 0x76543210u};
    UINT pair_locks = uav_clear_locks, pair_unlocks = uav_clear_unlocks;
    memset(uav_clear_bytes, 0xa5, sizeof(uav_clear_bytes));
    funcs.pfnClearUnorderedAccessViewUint(handle, pair_handle, pair_values);
    assert(device.last_error == S_OK && uav_clear_locks == pair_locks + 1 &&
        uav_clear_unlocks == pair_unlocks + 1);
    for (UINT i = 0; i < sizeof(uav_clear_bytes); ++i)
        assert(uav_clear_bytes[i] == (i >= 8 && i < 24 ?
            ((const BYTE *)pair_values)[(i - 8) % 8] : 0xa5));
    memcpy(before, uav_clear_bytes, sizeof(before));
    funcs.pfnClearUnorderedAccessViewFloat(handle, pair_handle, values);
    assert(device.last_error == E_INVALIDARG && uav_clear_locks == pair_locks + 1 &&
        uav_clear_unlocks == pair_unlocks + 1 && !memcmp(before, uav_clear_bytes, sizeof(before)));
    pair_state.first_element = 7; pair_state.element_count = 1;
    memset(uav_clear_bytes, 0xa5, sizeof(uav_clear_bytes));
    funcs.pfnClearUnorderedAccessViewUint(handle, pair_handle, pair_values);
    assert(device.last_error == S_OK && uav_clear_locks == pair_locks + 2 &&
        uav_clear_unlocks == pair_unlocks + 2);
    for (UINT i = 0; i < sizeof(uav_clear_bytes); ++i)
        assert(uav_clear_bytes[i] == (i >= 56 && i < 64 ?
            ((const BYTE *)pair_values)[i - 56] : 0xa5));
    memcpy(before, uav_clear_bytes, sizeof(before));
    pair_desc.Buffer.FirstElement = 7; pair_desc.Buffer.NumElements = 2;
    assert(funcs.pfnCalcPrivateUnorderedAccessViewSize(handle, &pair_desc) == (SIZE_T)-1);
    pair_state.element_count = 2;
    funcs.pfnClearUnorderedAccessViewUint(handle, pair_handle, pair_values);
    assert(device.last_error == E_INVALIDARG && uav_clear_locks == pair_locks + 2 &&
        !memcmp(before, uav_clear_bytes, sizeof(before)));
    pair_state.element_count = 1; resource.desc.width = 63;
    funcs.pfnClearUnorderedAccessViewUint(handle, pair_handle, pair_values);
    assert(device.last_error == E_INVALIDARG && uav_clear_locks == pair_locks + 2 &&
        !memcmp(before, uav_clear_bytes, sizeof(before)));
    resource.desc.width = 64;
    funcs.pfnDestroyUnorderedAccessView(handle, pair_handle);
    assert(!pair_state.device && device.uav_list == &view);
    osvgpu_umd_uav pair_float_state = {0};
    D3D11DDI_HUNORDEREDACCESSVIEW pair_float_handle = {&pair_float_state};
    D3D11DDIARG_CREATEUNORDEREDACCESSVIEW pair_float_desc = single_desc;
    pair_float_desc.Format = DXGI_FORMAT_R32G32_FLOAT;
    pair_float_desc.Buffer.FirstElement = 1;
    pair_float_desc.Buffer.NumElements = 2;
    assert(funcs.pfnCalcPrivateUnorderedAccessViewSize(handle, &pair_float_desc) == sizeof(pair_float_state));
    funcs.pfnCreateUnorderedAccessView(handle, &pair_float_desc, pair_float_handle,
        (D3D11DDI_HRTUNORDEREDACCESSVIEW){0});
    assert(pair_float_state.device == &device && pair_float_state.resource == &resource &&
        pair_float_state.format == DXGI_FORMAT_R32G32_FLOAT && device.uav_list == &pair_float_state);
    const UINT pair_patterns[][4] = {
        {0x80000000u,0x7fc12345u,0xdeadbeefu,0x01234567u},
        {0x7f800000u,0xff800000u,0x7fc54321u,0x3f800000u},
        {0x3fa00000u,0xc0200000u,0u,~0u},
    };
    for (UINT p = 0; p < ARRAYSIZE(pair_patterns); ++p) {
        FLOAT pair_float_values[4];
        memcpy(pair_float_values, pair_patterns[p], sizeof(pair_float_values));
        UINT locks = uav_clear_locks, unlocks = uav_clear_unlocks;
        memset(uav_clear_bytes, 0xa5, sizeof(uav_clear_bytes));
        funcs.pfnClearUnorderedAccessViewFloat(handle, pair_float_handle, pair_float_values);
        assert(device.last_error == S_OK && uav_clear_locks == locks + 1 && uav_clear_unlocks == unlocks + 1);
        for (UINT i = 0; i < sizeof(uav_clear_bytes); ++i)
            assert(uav_clear_bytes[i] == (i >= 8 && i < 24 ?
                ((const BYTE *)pair_patterns[p])[(i - 8) % 8] : 0xa5));
        memset(uav_clear_bytes, 0xa5, sizeof(uav_clear_bytes));
        funcs.pfnClearUnorderedAccessViewUint(handle, pair_float_handle, pair_patterns[p]);
        assert(device.last_error == S_OK && uav_clear_locks == locks + 2 && uav_clear_unlocks == unlocks + 2);
        for (UINT i = 0; i < sizeof(uav_clear_bytes); ++i)
            assert(uav_clear_bytes[i] == (i >= 8 && i < 24 ?
                ((const BYTE *)pair_patterns[p])[(i - 8) % 8] : 0xa5));
    }
    pair_float_state.first_element = 7; pair_float_state.element_count = 1;
    UINT float_locks = uav_clear_locks;
    FLOAT final_values[4];memcpy(final_values,pair_patterns[0],sizeof(final_values));
    memset(uav_clear_bytes,0xa5,sizeof(uav_clear_bytes));
    funcs.pfnClearUnorderedAccessViewFloat(handle,pair_float_handle,final_values);
    assert(device.last_error==S_OK && uav_clear_locks==float_locks+1);
    for(UINT i=0;i<sizeof(uav_clear_bytes);++i)
        assert(uav_clear_bytes[i]==(i>=56 && i<64 ? ((const BYTE *)pair_patterns[0])[i-56] : 0xa5));
    memcpy(before,uav_clear_bytes,sizeof(before));
    pair_float_state.element_count=2;
    funcs.pfnClearUnorderedAccessViewFloat(handle,pair_float_handle,final_values);
    assert(device.last_error==E_INVALIDARG && uav_clear_locks==float_locks+1 && !memcmp(before,uav_clear_bytes,sizeof(before)));
    pair_float_state.element_count=1;resource.desc.allocation_bytes=63;
    funcs.pfnClearUnorderedAccessViewFloat(handle,pair_float_handle,final_values);
    assert(device.last_error==E_INVALIDARG && uav_clear_locks==float_locks+1 && !memcmp(before,uav_clear_bytes,sizeof(before)));
    pair_float_state.first_element=0;
    funcs.pfnClearUnorderedAccessViewFloat(handle,pair_float_handle,final_values);
    assert(device.last_error==S_OK && uav_clear_locks==float_locks+2);
    resource.desc.allocation_bytes=64;
    funcs.pfnDestroyUnorderedAccessView(handle,pair_float_handle);
    assert(!pair_float_state.device && device.uav_list==&view);
    puts("D3D11 R32G32_FLOAT created-view Float/Uint clears: pair bits, guards, final element and independent limits passed");
    puts("D3D11 R32G32_UINT created-view Uint clear: two channels, guards, final element and rejection passed");
    /* R16_UINT uses a two-byte typed element and the low word of Values[0]. */
    osvgpu_umd_uav word_state = {0};
    D3D11DDI_HUNORDEREDACCESSVIEW word_handle = {&word_state};
    D3D11DDIARG_CREATEUNORDEREDACCESSVIEW word_desc = single_desc;
    word_desc.Format = DXGI_FORMAT_R16_UINT;
    word_desc.Buffer.FirstElement = 5;
    word_desc.Buffer.NumElements = 3;
    assert(funcs.pfnCalcPrivateUnorderedAccessViewSize(handle, &word_desc) == sizeof(word_state));
    funcs.pfnCreateUnorderedAccessView(handle, &word_desc, word_handle,
        (D3D11DDI_HRTUNORDEREDACCESSVIEW){0});
    assert(word_state.device == &device && word_state.resource == &resource &&
        word_state.format == DXGI_FORMAT_R16_UINT && word_state.first_element == 5 &&
        word_state.element_count == 3 && device.uav_list == &word_state);
    const UINT word_values[4] = {0x12345678u, 0xdeadbeefu, 0x76543210u, 0x01020304u};
    UINT word_locks = uav_clear_locks, word_unlocks = uav_clear_unlocks;
    memset(uav_clear_bytes, 0xa5, sizeof(uav_clear_bytes));
    funcs.pfnClearUnorderedAccessViewUint(handle, word_handle, word_values);
    assert(device.last_error == S_OK && uav_clear_locks == word_locks + 1 &&
        uav_clear_unlocks == word_unlocks + 1);
    for (UINT i = 0; i < sizeof(uav_clear_bytes); ++i)
        assert(uav_clear_bytes[i] == (i >= 10 && i < 16 ?
            ((const BYTE *)&word_values[0])[i % 2] : 0xa5));
    memcpy(before, uav_clear_bytes, sizeof(before));
    funcs.pfnClearUnorderedAccessViewFloat(handle, word_handle, values);
    assert(device.last_error == E_INVALIDARG && uav_clear_locks == word_locks + 1 &&
        uav_clear_unlocks == word_unlocks + 1 && !memcmp(before, uav_clear_bytes, sizeof(before)));
    word_state.first_element = 31; word_state.element_count = 1;
    memset(uav_clear_bytes, 0xa5, sizeof(uav_clear_bytes));
    funcs.pfnClearUnorderedAccessViewUint(handle, word_handle, word_values);
    assert(device.last_error == S_OK && uav_clear_locks == word_locks + 2 &&
        uav_clear_unlocks == word_unlocks + 2);
    for (UINT i = 0; i < sizeof(uav_clear_bytes); ++i)
        assert(uav_clear_bytes[i] == (i >= 62 ? ((const BYTE *)&word_values[0])[i % 2] : 0xa5));
    word_desc.Buffer.FirstElement = 31;
    word_desc.Buffer.NumElements = 2;
    assert(funcs.pfnCalcPrivateUnorderedAccessViewSize(handle, &word_desc) == (SIZE_T)-1);
    word_state.first_element = 5; word_state.element_count = 3;
    resource.desc.allocation_bytes = 15;
    memset(uav_clear_bytes, 0xa5, sizeof(uav_clear_bytes));
    funcs.pfnClearUnorderedAccessViewUint(handle, word_handle, word_values);
    assert(device.last_error == E_INVALIDARG && uav_clear_locks == word_locks + 2 &&
        uav_clear_unlocks == word_unlocks + 2);
    resource.desc.allocation_bytes = sizeof(uav_clear_bytes);
    funcs.pfnDestroyUnorderedAccessView(handle, word_handle);
    assert(!word_state.device && device.uav_list == &view);
    puts("D3D11 R16_UINT created-view Uint clear: low word, two-byte stride, final element and rejection passed");
    /* R16G16_UINT is a four-byte element with two independently truncated channels. */
    osvgpu_umd_uav rg16_state = {0};
    D3D11DDI_HUNORDEREDACCESSVIEW rg16_handle = {&rg16_state};
    D3D11DDIARG_CREATEUNORDEREDACCESSVIEW rg16_desc = single_desc;
    rg16_desc.Format = DXGI_FORMAT_R16G16_UINT;
    rg16_desc.Buffer.FirstElement = 3;
    rg16_desc.Buffer.NumElements = 4;
    assert(funcs.pfnCalcPrivateUnorderedAccessViewSize(handle, &rg16_desc) == sizeof(rg16_state));
    funcs.pfnCreateUnorderedAccessView(handle, &rg16_desc, rg16_handle,
        (D3D11DDI_HRTUNORDEREDACCESSVIEW){0});
    assert(rg16_state.device == &device && rg16_state.resource == &resource &&
        rg16_state.format == DXGI_FORMAT_R16G16_UINT && rg16_state.first_element == 3 &&
        rg16_state.element_count == 4 && device.uav_list == &rg16_state);
    const UINT rg16_values[4] = {0x12345678u, 0x9abcdeffu, 0xdeadbeefu, 0x76543210u};
    const USHORT rg16_channels[2] = {0x5678u, 0xdeffu};
    UINT rg16_locks = uav_clear_locks, rg16_unlocks = uav_clear_unlocks;
    memset(uav_clear_bytes, 0xa5, sizeof(uav_clear_bytes));
    funcs.pfnClearUnorderedAccessViewUint(handle, rg16_handle, rg16_values);
    assert(device.last_error == S_OK && uav_clear_locks == rg16_locks + 1 &&
        uav_clear_unlocks == rg16_unlocks + 1);
    for (UINT i = 0; i < sizeof(uav_clear_bytes); ++i) {
        BYTE expected = 0xa5;
        if (i >= 12 && i < 28)
            expected = ((const BYTE *)rg16_channels)[(i - 12) % sizeof(rg16_channels)];
        assert(uav_clear_bytes[i] == expected);
    }
    /* Last valid single element; logical-width and allocation bounds fail before Lock. */
    rg16_state.first_element = 15; rg16_state.element_count = 1;
    memset(uav_clear_bytes, 0xa5, sizeof(uav_clear_bytes));
    funcs.pfnClearUnorderedAccessViewUint(handle, rg16_handle, rg16_values);
    assert(device.last_error == S_OK && uav_clear_locks == rg16_locks + 2);
    for (UINT i = 0; i < sizeof(uav_clear_bytes); ++i)
        assert(uav_clear_bytes[i] == (i >= 60 ? ((const BYTE *)rg16_channels)[(i - 60) % 4] : 0xa5));
    BYTE rg16_before[sizeof(uav_clear_bytes)];
    memcpy(rg16_before, uav_clear_bytes, sizeof(rg16_before));
    rg16_state.first_element = 15; rg16_state.element_count = 2;
    funcs.pfnClearUnorderedAccessViewUint(handle, rg16_handle, rg16_values);
    assert(device.last_error == E_INVALIDARG && uav_clear_locks == rg16_locks + 2 &&
        !memcmp(rg16_before, uav_clear_bytes, sizeof(rg16_before)));
    rg16_desc.Buffer.FirstElement = 15; rg16_desc.Buffer.NumElements = 2;
    assert(funcs.pfnCalcPrivateUnorderedAccessViewSize(handle, &rg16_desc) == (SIZE_T)-1);
    rg16_state.first_element = 3; rg16_state.element_count = 4;
    resource.desc.width = 27;
    funcs.pfnClearUnorderedAccessViewUint(handle, rg16_handle, rg16_values);
    assert(device.last_error == E_INVALIDARG && uav_clear_locks == rg16_locks + 2 &&
        !memcmp(rg16_before, uav_clear_bytes, sizeof(rg16_before)));
    resource.desc.width = sizeof(uav_clear_bytes);
    resource.desc.allocation_bytes = 27;
    funcs.pfnClearUnorderedAccessViewUint(handle, rg16_handle, rg16_values);
    assert(device.last_error == E_INVALIDARG && uav_clear_locks == rg16_locks + 2 &&
        !memcmp(rg16_before, uav_clear_bytes, sizeof(rg16_before)));
    resource.desc.allocation_bytes = sizeof(uav_clear_bytes);
    funcs.pfnClearUnorderedAccessViewFloat(handle, rg16_handle, (const FLOAT *)rg16_values);
    assert(device.last_error == E_INVALIDARG && uav_clear_locks == rg16_locks + 2 &&
        !memcmp(rg16_before, uav_clear_bytes, sizeof(rg16_before)));
    osvgpu_umd_uav rg16_foreign_state = rg16_state;
    D3D11DDI_HUNORDEREDACCESSVIEW rg16_foreign_handle = {&rg16_foreign_state};
    funcs.pfnClearUnorderedAccessViewUint(handle, rg16_foreign_handle, rg16_values);
    assert(device.last_error == E_INVALIDARG && uav_clear_locks == rg16_locks + 2);
    rg16_foreign_state = rg16_state;
    rg16_foreign_state.device = &foreign_owner;
    funcs.pfnClearUnorderedAccessViewUint(handle, rg16_foreign_handle, rg16_values);
    assert(device.last_error == E_INVALIDARG && uav_clear_locks == rg16_locks + 2);
    resource.device = &foreign_owner;
    funcs.pfnClearUnorderedAccessViewUint(handle, rg16_handle, rg16_values);
    assert(device.last_error == E_INVALIDARG && uav_clear_locks == rg16_locks + 2 &&
        !memcmp(rg16_before, uav_clear_bytes, sizeof(rg16_before)));
    resource.device = &device;
    funcs.pfnDestroyUnorderedAccessView(handle, rg16_foreign_handle);
    assert(rg16_state.device == &device && device.uav_list == &rg16_state);
    funcs.pfnDestroyUnorderedAccessView(handle, rg16_handle);
    assert(!rg16_state.device && !rg16_state.resource && device.uav_list == &view);
    puts("D3D11 R16G16_UINT created-view Uint clear: low 16-bit channels, four-byte stride, guards, final element, bounds and ownership passed");
    puts("D3D11 R32_FLOAT created-view Float/Uint clears: first component bits, guards and failures passed");
    puts("D3D11 ClearUnorderedAccessViewFloat: typed FLOAT bits, ownership, range guards, callback failures and render ordering passed");
}
