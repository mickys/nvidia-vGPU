/* Typed SM5 compute uses vkd3d's DXBC frontend and the storage-image NIR
 * lowering shared with Vulkan. The runtime binds R32_UINT views exclusively. */
static bool d3d11_compute_tokens(const uint32_t *tokens, uint32_t count,
    uint32_t local[3])
{
    if (!tokens || count < 2 || count > 4096 || tokens[0] != 0x00050050u ||
        tokens[1] != count || osvgpu_shader_validate_framing(tokens, count))
        return false;
    for (uint32_t i = 2; i < count;) {
        const uint32_t token = tokens[i];
        const uint32_t length = (token >> 24) & 127u;
        if (!length || length > count - i) return false;
        switch (token & 0x7ffu) {
        case 0x01: /* and */
        case 0x1e: /* iadd */
        case 0x23: /* imad */
        case 0x26: /* imul */
        case 0x28: /* ineg */
        case 0x29: /* ishl */
        case 0x2a: /* ishr */
        case 0x36: /* mov */
        case 0x3a: /* nop */
        case 0x3b: /* not */
        case 0x3c: /* or */
        case 0x3e: /* ret */
        case 0x4e: /* udiv */
        case 0x51: /* umul */
        case 0x52: /* umad */
        case 0x55: /* ushr */
        case 0x57: /* xor */
        case 0x5f: /* dcl_input */
        case 0x9c: /* dcl_uav_typed */
        case 0xa3: /* ld_uav_typed */
        case 0xa4: /* store_uav_typed */
            break;
        case 0x68: /* dcl_temps */
            if (length != 2 || tokens[i + 1] > 64) return false;
            break;
        case 0x6a: /* dcl_global_flags: refactoring allowed */
            if (length != 1 || (token & 0x00fff7ffu) != 0x6au) return false;
            break;
        case 0x9b: /* dcl_thread_group */
            if (length != 4 || local[0]) return false;
            for (unsigned axis = 0; axis < 3; ++axis)
                local[axis] = tokens[i + axis + 1];
            if (!local[0] || local[0] > 1024 || !local[1] || local[1] > 1024 ||
                !local[2] || local[2] > 64 || local[0] * local[1] * local[2] > 1024)
                return false;
            break;
        default:
            return false;
        }
        i += length;
    }
    return local[0] != 0;
}

/* vkd3d emits an unknown format for write-only UAVs. The DDI profile fixes
 * the format at R32ui for both reads and writes. */
static bool d3d11_compute_spirv(uint32_t *code, size_t count)
{
    if (count < 5) return false;
    for (size_t i = 5; i < count;) {
        const unsigned length = code[i] >> 16;
        if (!length || length > count - i) return false;
        if ((code[i] & 0xffffu) == SpvOpTypeImage) {
            if (length != 9 || (code[i + 3] != SpvDimBuffer && code[i + 3] != SpvDim2D) ||
                code[i + 5] || code[i + 6] || code[i + 7] != 2 ||
                (code[i + 8] != SpvImageFormatUnknown && code[i + 8] != SpvImageFormatR32ui))
                return false;
            code[i + 4] = 0;
            code[i + 8] = SpvImageFormatR32ui;
        }
        i += length;
    }
    return true;
}

OSVGPU_COMPILER_API int osvgpu_compiler_compile_d3d11_compute(
    const uint32_t *tokens, uint32_t count, struct osvgpu_spirv_compute_profile *out,
    char *error, uint32_t error_bytes)
{
    if (!out || out->size != sizeof(*out) || out->abi != OSVGPU_SPIRV_COMPUTE_IMAGE_PROFILE_ABI ||
        out->native.program.size != sizeof(out->native.program) ||
        out->native.program.abi != OSVGPU_COMPILER_ABI || out->native.program.code)
        return fail(error, error_bytes, OSVGPU_COMPILE_INVALID, "Invalid D3D11 compute output");

    struct osvgpu_spirv_compute_profile result = {
        .size = sizeof(result), .abi = OSVGPU_SPIRV_COMPUTE_IMAGE_PROFILE_ABI,
        .native.program = {.size = sizeof(result.native.program), .abi = OSVGPU_COMPILER_ABI},
    };
    if (!d3d11_compute_tokens(tokens, count, result.native.local_size))
        return fail(error, error_bytes, OSVGPU_COMPILE_UNSUPPORTED, "Unsupported SM5 compute instruction");

    struct vkd3d_shader_code dxbc = {0}, spirv = {0};
    struct vkd3d_shader_scan_descriptor_info scan = {
        .type = VKD3D_SHADER_STRUCTURE_TYPE_SCAN_DESCRIPTOR_INFO,
    };
    const struct vkd3d_shader_dxbc_section_desc section = {
        0x58454853u, {tokens, count * sizeof(*tokens)}, /* SHEX */
    };
    char *messages = NULL;
    int status = OSVGPU_COMPILE_FAILED;
    const char *reason = NULL;
    if (vkd3d_shader_serialize_dxbc(1, &section, &dxbc, &messages) < 0) {
        vkd3d_shader_free_messages(messages);
        return fail(error, error_bytes, status, "Could not frame SM5 compute tokens");
    }
    vkd3d_shader_free_messages(messages);
    messages = NULL;
    struct vkd3d_shader_compile_info info = {
        .type = VKD3D_SHADER_STRUCTURE_TYPE_COMPILE_INFO, .next = &scan, .source = dxbc,
        .source_type = VKD3D_SHADER_SOURCE_DXBC_TPF,
        .target_type = VKD3D_SHADER_TARGET_SPIRV_BINARY,
        .log_level = VKD3D_SHADER_LOG_ERROR,
    };
    if (vkd3d_shader_scan(&info, &messages) < 0)
        goto done;
    vkd3d_shader_free_messages(messages);
    messages = NULL;
    struct vkd3d_shader_resource_binding bindings[8] = {0};
    unsigned used = 0;
    status = OSVGPU_COMPILE_UNSUPPORTED;
    if (scan.descriptor_count > sizeof(bindings) / sizeof(bindings[0]))
        goto done;
    for (unsigned i = 0; i < scan.descriptor_count; ++i) {
        const struct vkd3d_shader_descriptor_info *desc = &scan.descriptors[i];
        const bool buffer = desc->resource_type == VKD3D_SHADER_RESOURCE_BUFFER;
        if (desc->type != VKD3D_SHADER_DESCRIPTOR_TYPE_UAV || desc->count != 1 ||
            desc->register_space || desc->register_index >= 8 ||
            (used & (1u << desc->register_index)) ||
            (!buffer && desc->resource_type != VKD3D_SHADER_RESOURCE_TEXTURE_2D) ||
            desc->resource_data_type != VKD3D_SHADER_RESOURCE_DATA_UINT ||
            (desc->flags & ~VKD3D_SHADER_DESCRIPTOR_INFO_FLAG_UAV_READ))
            goto done;
        used |= 1u << desc->register_index;
        bindings[i] = (struct vkd3d_shader_resource_binding){
            .type = VKD3D_SHADER_DESCRIPTOR_TYPE_UAV,
            .register_index = desc->register_index,
            .shader_visibility = VKD3D_SHADER_VISIBILITY_COMPUTE,
            .flags = buffer ? VKD3D_SHADER_BINDING_FLAG_BUFFER : VKD3D_SHADER_BINDING_FLAG_IMAGE,
            .binding = {0, desc->register_index, 1},
        };
        result.storage[i] = (struct osvgpu_spirv_descriptor){0, desc->register_index};
        /* vkd3d reports reads but does not publish a write bit. Conservatively
         * mark each bound UAV writable for VidMm and allocation-list ordering. */
        const unsigned access = OSVGPU_SPIRV_COMPUTE_IMAGE | OSVGPU_SPIRV_COMPUTE_WRITE |
            (desc->flags & VKD3D_SHADER_DESCRIPTOR_INFO_FLAG_UAV_READ ?
                OSVGPU_SPIRV_COMPUTE_READ : 0) |
            (buffer ? OSVGPU_COMPUTE_IMAGE_TEXEL_BUFFER : 0);
        result.accesses[i] = (struct osvgpu_spirv_storage_access){.slot = i, .access = access};
    }
    result.storage_count = result.access_count = scan.descriptor_count;
    const struct vkd3d_shader_interface_info interface = {
        .type = VKD3D_SHADER_STRUCTURE_TYPE_INTERFACE_INFO,
        .bindings = bindings, .binding_count = scan.descriptor_count,
    };
    info.next = &interface;
    if (vkd3d_shader_compile(&info, &spirv, &messages) < 0) {
        status = OSVGPU_COMPILE_FAILED;
        goto done;
    }
    if (d3d11_compute_spirv((uint32_t *)spirv.code, spirv.size / sizeof(uint32_t)))
        status = compile_native(spirv.code, spirv.size / sizeof(uint32_t), "main",
            OSVGPU_SHADER_COMPUTE, 0, false, NULL, &result.native.program, NULL, NULL, NULL,
            &reason, &result.native, false, NULL, NULL, &result, NULL);
    vkd3d_shader_free_shader_code(&spirv);
done:
    if (!status) {
        *out = result;
        if (error && error_bytes) error[0] = 0;
    } else {
        fail(error, error_bytes, status, reason ? reason :
            messages ? messages : "Unsupported D3D11 typed UAV program");
    }
    vkd3d_shader_free_scan_descriptor_info(&scan);
    vkd3d_shader_free_shader_code(&dxbc);
    vkd3d_shader_free_messages(messages);
    return status;
}
