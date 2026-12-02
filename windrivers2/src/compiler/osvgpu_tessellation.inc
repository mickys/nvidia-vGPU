/* SPDX-License-Identifier: MIT */

/* The accepted token profile is the implicit hull control-point copy with
 * constant outer/inner factors and a domain shader with barycentric position
 * interpolation. Match operands as well as opcodes before passing the code
 * to vkd3d. Each row starts a DXBC instruction. The factor literals are the
 * only variable words. */
static const uint32_t triangle_hull_tokens[] = {
    0x00030050, 54,                     /* hs_5_0 */
    0x01000071,                         /* hs_decls */
    0x01001893,                         /* input control points = 3 */
    0x01001894,                         /* output control points = 3 */
    0x01001095,                         /* triangle domain */
    0x01000896,                         /* integer partitioning */
    0x01001897,                         /* clockwise triangles */
    0x0100086a,                         /* refactoringAllowed */
    0x01000073,                         /* fork phase: three outer factors */
    0x02000099, 3,
    0x0200005f, 0x00017000,             /* vForkInstanceID */
    0x04000067, 0x00102012, 0, 0x11,    /* finalTriUeq0EdgeTessFactor */
    0x04000067, 0x00102012, 1, 0x12,    /* finalTriVeq0EdgeTessFactor */
    0x04000067, 0x00102012, 2, 0x13,    /* finalTriWeq0EdgeTessFactor */
    0x02000068, 1,                      /* dcl_temps */
    0x0400005b, 0x00102012, 0, 3,       /* dcl_indexrange o0.x 3 */
    0x04000036, 0x00100012, 0, 0x0001700a, /* mov r0.x, vForkInstanceID.x */
    0x06000036, 0x00902012, 0x0010000a, 0, 0x00004001, 0, /* mov o[r0.x].x, literal */
    0x0100003e,
    0x01000073,                         /* fork phase: one inner factor */
    0x04000067, 0x00102012, 3, 0x14,    /* finalTriInsideTessFactor */
    0x05000036, 0x00102012, 3, 0x00004001, 0, /* mov o3.x, literal */
    0x0100003e,
};

static const uint32_t triangle_domain_tokens[] = {
    0x00040050, 43,                     /* ds_5_0 */
    0x01001893,                         /* input control points = 3 */
    0x01001095,                         /* triangle domain */
    0x0100086a,                         /* refactoringAllowed */
    0x0200005f, 0x0001c072,             /* vDomain.xyz */
    0x0400005f, 0x002190f2, 3, 0,       /* vicp[3][0].xyzw */
    0x04000067, 0x001020f2, 0, 1,       /* o0.xyzw, position */
    0x02000068, 1,                      /* dcl_temps */
    0x07000038, 0x001000f2, 0, 0x0001c556, 0x00219e46, 1, 0, /* mul with vDomain.y */
    0x09000032, 0x001000f2, 0, 0x00219e46, 0, 0, 0x0001c006, 0x00100e46, 0, /* mad with x */
    0x09000032, 0x001020f2, 0, 0x00219e46, 2, 0, 0x0001caa6, 0x00100e46, 0, /* mad with z */
    0x0100003e,
};

static int tessellation_tokens(const struct vkd3d_shader_code *code, bool hull)
{
    const uint32_t *profile = hull ? triangle_hull_tokens : triangle_domain_tokens;
    const size_t profile_size = hull ? sizeof(triangle_hull_tokens) : sizeof(triangle_domain_tokens);
    uint32_t words[ARRAY_SIZE(triangle_hull_tokens)];

    if (code->size < 8 || code->size % 4) return OSVGPU_COMPILE_INVALID;
    memcpy(words, code->code, 8);
    if (words[1] != code->size / 4) return OSVGPU_COMPILE_INVALID;
    if (words[0] != profile[0] || code->size != profile_size)
        return OSVGPU_COMPILE_UNSUPPORTED;
    memcpy(words, code->code, profile_size);
    for (size_t i = 2; i < code->size / 4;) {
        unsigned length = (words[i] >> 24) & 0x7f;
        if (!length || length > code->size / 4 - i) return OSVGPU_COMPILE_INVALID;
        i += length;
    }
    if (hull) {
        /* Positive, normal floats in the integer tessellation range [1,64]. */
        const size_t literals[] = {41, 52}; /* Outer and inner MOV sources. */
        for (size_t i = 0; i < ARRAY_SIZE(literals); ++i) {
            uint32_t *word = &words[literals[i]];
            if (*word < 0x3f800000 || *word > 0x42800000) return OSVGPU_COMPILE_UNSUPPORTED;
            *word = 0;
        }
    }
    return memcmp(words, profile, profile_size) ? OSVGPU_COMPILE_UNSUPPORTED : 0;
}

static bool tessellation_element(const struct vkd3d_shader_signature_element *e,
    const char *name, unsigned index, unsigned sysval, unsigned reg, unsigned mask, unsigned used_mask)
{
    return !strcmp(e->semantic_name, name) && e->semantic_index == index &&
        e->sysval_semantic == sysval && e->register_index == reg &&
        e->mask == mask && e->used_mask == used_mask && e->stream_index == 0 &&
        e->component_type == VKD3D_SHADER_COMPONENT_FLOAT &&
        e->min_precision == VKD3D_SHADER_MINIMUM_PRECISION_NONE;
}

static int tessellation_validate(const struct vkd3d_shader_code *dxbc, bool hull)
{
    /* The profile uses small, resource-free DXBC containers. */
    if (dxbc->size > 4096) return OSVGPU_COMPILE_UNSUPPORTED;
    struct vkd3d_shader_dxbc_desc desc = {0};
    const struct vkd3d_shader_code *code = NULL;
    unsigned signatures = 0;
    int status = OSVGPU_COMPILE_INVALID;

    if (vkd3d_shader_parse_dxbc(dxbc, 0, &desc, NULL) < 0) return status;
    for (size_t i = 0; i < desc.section_count; ++i) {
        const struct vkd3d_shader_dxbc_section_desc *s = &desc.sections[i];
        unsigned signature;
        switch (s->tag) {
        case 0x58454853: /* SHEX */
            if (code) goto done;
            code = &s->data;
            continue;
        case 0x4e475349: signature = 1; break; /* ISGN */
        case 0x4e47534f: signature = 2; break; /* OSGN */
        case 0x47534350: signature = 4; break; /* PCSG */
        case 0x46454452: /* RDEF */
        case 0x54415453: /* STAT */
            continue;
        default:
            status = OSVGPU_COMPILE_UNSUPPORTED;
            goto done;
        }
        if (signatures & signature) goto done;
        signatures |= signature;
    }
    if (!code || signatures != 7) goto done;
    status = tessellation_tokens(code, hull);
    if (status) goto done;

    struct vkd3d_shader_scan_signature_info sig = {
        .type = VKD3D_SHADER_STRUCTURE_TYPE_SCAN_SIGNATURE_INFO,
    };
    const struct vkd3d_shader_compile_info scan = {
        .type = VKD3D_SHADER_STRUCTURE_TYPE_COMPILE_INFO,
        .next = &sig,
        .source = *dxbc,
        .source_type = VKD3D_SHADER_SOURCE_DXBC_TPF,
        .target_type = VKD3D_SHADER_TARGET_SPIRV_BINARY,
        .log_level = VKD3D_SHADER_LOG_ERROR,
    };
    if (vkd3d_shader_scan(&scan, NULL) < 0) {
        status = OSVGPU_COMPILE_INVALID;
        goto done;
    }
    status = OSVGPU_COMPILE_UNSUPPORTED;
    if (sig.input.element_count == 1 && sig.output.element_count == 1 &&
        sig.patch_constant.element_count == 4 &&
        tessellation_element(sig.input.elements, "POSITION", 0, VKD3D_SHADER_SV_NONE, 0, 15, 15) &&
        tessellation_element(sig.output.elements, hull ? "POSITION" : "SV_Position", 0,
            hull ? VKD3D_SHADER_SV_NONE : VKD3D_SHADER_SV_POSITION, 0, 15, 15)) {
        status = 0;
        for (unsigned i = 0; i < 4; ++i) {
            const bool inside = i == 3;
            if (!tessellation_element(&sig.patch_constant.elements[i],
                    inside ? "SV_InsideTessFactor" : "SV_TessFactor", inside ? 0 : i,
                    inside ? VKD3D_SHADER_SV_TESS_FACTOR_TRIINT :
                             VKD3D_SHADER_SV_TESS_FACTOR_TRIEDGE, i, 1, hull ? 1 : 0)) {
                status = OSVGPU_COMPILE_UNSUPPORTED;
                break;
            }
        }
    }
    vkd3d_shader_free_scan_signature_info(&sig);
done:
    vkd3d_shader_free_dxbc(&desc);
    return status;
}

static int tessellation_compile(const struct vkd3d_shader_code *dxbc, unsigned stage,
    struct osvgpu_compiled_program *out, char *error, uint32_t error_bytes)
{
    const struct vkd3d_shader_compile_info info = {
        .type = VKD3D_SHADER_STRUCTURE_TYPE_COMPILE_INFO,
        .source = *dxbc,
        .source_type = VKD3D_SHADER_SOURCE_DXBC_TPF,
        .target_type = VKD3D_SHADER_TARGET_SPIRV_BINARY,
        .log_level = VKD3D_SHADER_LOG_ERROR,
    };
    struct vkd3d_shader_code spirv = {0};
    char *messages = NULL;
    const char *lowering_error = NULL;
    int status;
    if (vkd3d_shader_compile(&info, &spirv, &messages) < 0) {
        status = OSVGPU_COMPILE_FAILED;
    } else {
        status = compile_native(spirv.code, spirv.size / 4, "main", stage, 0,
            false, NULL, out, NULL, NULL, NULL, &lowering_error, NULL, false, NULL, NULL, NULL);
        vkd3d_shader_free_shader_code(&spirv);
    }
    if (status) fail(error, error_bytes, status, lowering_error ? lowering_error :
        messages ? messages : "Tessellation stage compilation failed");
    vkd3d_shader_free_messages(messages);
    return status;
}

int osvgpu_compile_tessellation_pair(const void *hull, size_t hull_bytes,
    const void *domain, size_t domain_bytes, struct osvgpu_tessellation_pair *out,
    char *error, uint32_t error_bytes)
{
    if (!hull || !domain || !hull_bytes || !domain_bytes || !out ||
        out->hull.size != sizeof(out->hull) || out->hull.abi != OSVGPU_COMPILER_ABI ||
        out->domain.size != sizeof(out->domain) || out->domain.abi != OSVGPU_COMPILER_ABI ||
        out->hull.code || out->domain.code)
        return fail(error, error_bytes, OSVGPU_COMPILE_INVALID, "Invalid tessellation pair request");

    const struct vkd3d_shader_code hs = {hull, hull_bytes}, ds = {domain, domain_bytes};
    int status = tessellation_validate(&hs, true);
    if (status) return fail(error, error_bytes, status, "Hull DXBC is outside the triangle profile");
    status = tessellation_validate(&ds, false);
    if (status) return fail(error, error_bytes, status, "Domain DXBC is outside the triangle profile");

    const struct osvgpu_compiled_program empty = {
        .size = sizeof(empty), .abi = OSVGPU_COMPILER_ABI,
    };
    struct osvgpu_tessellation_pair pair = {.hull = empty, .domain = empty};
    status = tessellation_compile(&hs, OSVGPU_TESS_HULL, &pair.hull, error, error_bytes);
    if (!status)
        status = tessellation_compile(&ds, OSVGPU_TESS_DOMAIN, &pair.domain, error, error_bytes);
    if (status) {
        osvgpu_compiler_free(&pair.hull);
        osvgpu_compiler_free(&pair.domain);
        return status;
    }

    pair.input_control_points = pair.output_control_points = 3;
    pair.control_point_register = 0;
    pair.control_point_mask = 15;
    pair.outer_factor_count = 3;
    pair.inner_factor_count = 1;
    pair.tessellator_domain = 2; /* triangle */
    pair.partitioning = VKD3D_SHADER_TESSELLATOR_PARTITIONING_INTEGER;
    pair.output_primitive = VKD3D_SHADER_TESSELLATOR_OUTPUT_TRIANGLE_CW;
    *out = pair;
    if (error && error_bytes) error[0] = 0;
    return 0;
}
