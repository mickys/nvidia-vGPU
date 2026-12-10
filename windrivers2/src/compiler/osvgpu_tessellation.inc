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

static const uint32_t quad_hull_tokens[] = {
    0x00030050, 0x0000004e, 0x01000071, 0x01002093, 0x01002094, 0x01001895,
    0x01002096, 0x01001897, 0x0100086a, 0x01000073, 0x02000099, 0x00000004,
    0x0200005f, 0x00017000, 0x04000067, 0x00102012, 0x00000000, 0x0000000b,
    0x04000067, 0x00102012, 0x00000001, 0x0000000c, 0x04000067, 0x00102012,
    0x00000002, 0x0000000d, 0x04000067, 0x00102012, 0x00000003, 0x0000000e,
    0x02000068, 0x00000001, 0x0400005b, 0x00102012, 0x00000000, 0x00000004,
    0x04000036, 0x00100012, 0x00000000, 0x0001700a, 0x06000036, 0x00902012,
    0x0010000a, 0x00000000, 0x00004001, 0x00000000, 0x0100003e, 0x01000073,
    0x02000099, 0x00000002, 0x0200005f, 0x00017000, 0x04000067, 0x00102012,
    0x00000004, 0x0000000f, 0x04000067, 0x00102012, 0x00000005, 0x00000010,
    0x02000068, 0x00000001, 0x0400005b, 0x00102012, 0x00000004, 0x00000002,
    0x04000036, 0x00100012, 0x00000000, 0x0001700a, 0x07000036, 0x00d02012,
    0x00000004, 0x0010000a, 0x00000000, 0x00004001, 0x00000000, 0x0100003e,
};

static const uint32_t quad_domain_tokens[] = {
    0x00040050, 0x00000048, 0x01002093, 0x01001895, 0x0100086a, 0x0200005f,
    0x0001c032, 0x0400005f, 0x002190f2, 0x00000004, 0x00000000, 0x04000067,
    0x001020f2, 0x00000000, 0x00000001, 0x02000068, 0x00000002, 0x0a000000,
    0x001000f2, 0x00000000, 0x80219e46, 0x00000041, 0x00000002, 0x00000000,
    0x00219e46, 0x00000003, 0x00000000, 0x09000032, 0x001000f2, 0x00000000,
    0x0001c006, 0x00100e46, 0x00000000, 0x00219e46, 0x00000002, 0x00000000,
    0x0a000000, 0x001000f2, 0x00000001, 0x80219e46, 0x00000041, 0x00000000,
    0x00000000, 0x00219e46, 0x00000001, 0x00000000, 0x09000032, 0x001000f2,
    0x00000001, 0x0001c006, 0x00100e46, 0x00000001, 0x00219e46, 0x00000000,
    0x00000000, 0x08000000, 0x001000f2, 0x00000000, 0x00100e46, 0x00000000,
    0x80100e46, 0x00000041, 0x00000001, 0x08000032, 0x001020f2, 0x00000000,
    0x0001c556, 0x00100e46, 0x00000000, 0x00100e46, 0x00000001, 0x0100003e,
};

static const uint32_t isoline_hull_tokens[] = {
    0x00030050, 0x00000032, 0x01000071, 0x01001093, 0x01001094, 0x01000895,
    0x01001896, 0x01001097, 0x0100086a, 0x00001835, 0x0000000a, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x01000073, 0x02000099, 0x00000002, 0x0200005f, 0x00017000,
    0x04000067, 0x00102012, 0x00000000, 0x00000016, 0x04000067, 0x00102012,
    0x00000001, 0x00000015, 0x02000068, 0x00000001, 0x0400005b, 0x00102012,
    0x00000000, 0x00000002, 0x04000036, 0x00100012, 0x00000000, 0x0001700a,
    0x07000036, 0x00902012, 0x0010000a, 0x00000000, 0x0090900a, 0x0010000a,
    0x00000000, 0x0100003e,
};

static const uint32_t isoline_domain_tokens[] = {
    0x00040050, 0x00000030, 0x01001093, 0x01000895, 0x0100086a, 0x0200005f,
    0x0001c032, 0x0400005f, 0x002190f2, 0x00000002, 0x00000000, 0x04000067,
    0x001020f2, 0x00000000, 0x00000001, 0x02000068, 0x00000001, 0x0a000000,
    0x001000f2, 0x00000000, 0x80219e46, 0x00000041, 0x00000000, 0x00000000,
    0x00219e46, 0x00000001, 0x00000000, 0x09000032, 0x001000f2, 0x00000000,
    0x0001c006, 0x00100e46, 0x00000000, 0x00219e46, 0x00000000, 0x00000000,
    0x06000000, 0x00102022, 0x00000000, 0x0010001a, 0x00000000, 0x0001c01a,
    0x05000036, 0x001020d2, 0x00000000, 0x00100e06, 0x00000000, 0x0100003e,
};

static const uint32_t single_point_isoline_hull_tokens[] = {
    0x00030050, 0x00000041, 0x01000071, 0x01000893, 0x01000894, 0x01000895,
    0x01001896, 0x01001097, 0x0100086a, 0x00001835, 0x0000000a, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x01000072, 0x0400005f, 0x002010f2, 0x00000001, 0x00000000,
    0x03000065, 0x001020f2, 0x00000000, 0x06000036, 0x001020f2, 0x00000000,
    0x00201e46, 0x00000000, 0x00000000, 0x0100003e, 0x01000073, 0x02000099,
    0x00000002, 0x0200005f, 0x00017000, 0x04000067, 0x00102012, 0x00000000,
    0x00000016, 0x04000067, 0x00102012, 0x00000001, 0x00000015, 0x02000068,
    0x00000001, 0x0400005b, 0x00102012, 0x00000000, 0x00000002, 0x04000036,
    0x00100012, 0x00000000, 0x0001700a, 0x07000036, 0x00902012, 0x0010000a,
    0x00000000, 0x0090900a, 0x0010000a, 0x00000000, 0x0100003e,
};

static const uint32_t single_point_isoline_domain_tokens[] = {
    0x00040050, 0x00000026, 0x01000893, 0x01000895, 0x0100086a, 0x0200005f,
    0x0001c032, 0x0400005f, 0x002190f2, 0x00000001, 0x00000000, 0x04000067,
    0x001020f2, 0x00000000, 0x00000001, 0x02000068, 0x00000001, 0x04000036,
    0x00100032, 0x00000000, 0x0001c046, 0x08000036, 0x001000c2, 0x00000000,
    0x00004002, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x08000000,
    0x001020f2, 0x00000000, 0x00100e46, 0x00000000, 0x00219e46, 0x00000000,
    0x00000000, 0x0100003e,
};

/* The templates come from tests/shaders/tessellation-*.hlsl. Only the
 * control-point declarations, partitioning and bounded factor literals vary.
 * Match every other token before handing code to the translator. */
static int tessellation_tokens(const struct vkd3d_shader_code *code, bool hull,
    struct osvgpu_tessellation_pair *pair)
{
    static const struct {
        const uint32_t *hs, *ds;
        size_t hs_bytes, ds_bytes;
        unsigned min_points, outer, inner, literals[3];
    } profiles[] = {
        {isoline_hull_tokens, isoline_domain_tokens,
         sizeof(isoline_hull_tokens), sizeof(isoline_domain_tokens), 2, 2, 0, {11, 15}},
        {triangle_hull_tokens, triangle_domain_tokens,
         sizeof(triangle_hull_tokens), sizeof(triangle_domain_tokens), 3, 3, 1, {41, 52}},
        {quad_hull_tokens, quad_domain_tokens,
         sizeof(quad_hull_tokens), sizeof(quad_domain_tokens), 4, 4, 2, {45, 76}},
        {single_point_isoline_hull_tokens, single_point_isoline_domain_tokens,
         sizeof(single_point_isoline_hull_tokens), sizeof(single_point_isoline_domain_tokens),
         1, 2, 0, {11, 15}},
    };
    uint32_t words[ARRAY_SIZE(quad_hull_tokens)];
    if (code->size < 16 || code->size % 4) return OSVGPU_COMPILE_INVALID;
    if (code->size > sizeof(words)) return OSVGPU_COMPILE_UNSUPPORTED;
    memcpy(words, code->code, code->size);
    if (words[1] != code->size / 4) return OSVGPU_COMPILE_INVALID;
    const unsigned domain = ((words[hull ? 5 : 3] >> 11) & 0x7u);
    if (!domain || domain > 3) return OSVGPU_COMPILE_UNSUPPORTED;
    const unsigned points = (words[hull ? 3 : 2] >> 11) & 0xffu;
    const unsigned index = domain == 1 && points == 1 ? 3 : domain - 1;
    const uint32_t *profile = hull ? profiles[index].hs : profiles[index].ds;
    const size_t bytes = hull ? profiles[index].hs_bytes : profiles[index].ds_bytes;
    if (code->size != bytes) return OSVGPU_COMPILE_UNSUPPORTED;

    if (points < profiles[index].min_points || points > 32) return OSVGPU_COMPILE_UNSUPPORTED;
    const uint32_t points_mask = 0xffu << 11;
    const unsigned point_decl = hull ? 3 : 2;
    words[point_decl] = (words[point_decl] & ~points_mask) | (profile[point_decl] & points_mask);
    if (hull) {
        const unsigned partition = (words[6] >> 11) & 0x7u;
        if (((words[4] >> 11) & 0xffu) != points ||
            (partition != VKD3D_SHADER_TESSELLATOR_PARTITIONING_INTEGER &&
             partition != VKD3D_SHADER_TESSELLATOR_PARTITIONING_FRACTIONAL_ODD &&
             partition != VKD3D_SHADER_TESSELLATOR_PARTITIONING_FRACTIONAL_EVEN))
            return OSVGPU_COMPILE_UNSUPPORTED;
        words[4] = (words[4] & ~points_mask) | (profile[4] & points_mask);
        words[6] = (words[6] & ~(0x7u << 11)) | (profile[6] & (0x7u << 11));
        for (size_t i = 0; profiles[index].literals[i]; ++i) {
            uint32_t *word = &words[profiles[index].literals[i]];
            const bool density = domain == 1 && i == 0;
            const uint32_t min = !density && partition == 4 ? 0x40000000 : 0x3f800000;
            const uint32_t max = !density && partition == 3 ? 0x427c0000 : 0x42800000;
            if (*word < min || *word > max) return OSVGPU_COMPILE_UNSUPPORTED;
            *word = 0;
        }
        pair->input_control_points = pair->output_control_points = points;
        pair->control_point_mask = 15;
        pair->outer_factor_count = profiles[index].outer;
        pair->inner_factor_count = profiles[index].inner;
        pair->tessellator_domain = domain;
        pair->partitioning = partition;
        pair->output_primitive = domain == 1 ? VKD3D_SHADER_TESSELLATOR_OUTPUT_LINE :
            VKD3D_SHADER_TESSELLATOR_OUTPUT_TRIANGLE_CW;
    } else {
        /* dcl_input vicp[points][0] carries a second copy of the input count. */
        if (domain != pair->tessellator_domain || points != pair->output_control_points ||
            words[9] != points) return OSVGPU_COMPILE_UNSUPPORTED;
        words[9] = profile[9];
    }
    return memcmp(words, profile, bytes) ? OSVGPU_COMPILE_UNSUPPORTED : 0;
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

static int tessellation_validate(const struct vkd3d_shader_code *dxbc, bool hull,
    struct osvgpu_tessellation_pair *pair)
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
    status = tessellation_tokens(code, hull, pair);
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
        sig.patch_constant.element_count == pair->outer_factor_count + pair->inner_factor_count &&
        tessellation_element(sig.input.elements, "POSITION", 0, VKD3D_SHADER_SV_NONE, 0, 15, 15) &&
        tessellation_element(sig.output.elements, hull ? "POSITION" : "SV_Position", 0,
            hull ? VKD3D_SHADER_SV_NONE : VKD3D_SHADER_SV_POSITION, 0, 15, 15)) {
        status = 0;
        for (unsigned i = 0; i < sig.patch_constant.element_count; ++i) {
            const bool inside = i >= pair->outer_factor_count;
            const unsigned semantic = pair->tessellator_domain == 1 ?
                (i ? VKD3D_SHADER_SV_TESS_FACTOR_LINEDET : VKD3D_SHADER_SV_TESS_FACTOR_LINEDEN) :
                pair->tessellator_domain == 2 ?
                (inside ? VKD3D_SHADER_SV_TESS_FACTOR_TRIINT : VKD3D_SHADER_SV_TESS_FACTOR_TRIEDGE) :
                (inside ? VKD3D_SHADER_SV_TESS_FACTOR_QUADINT : VKD3D_SHADER_SV_TESS_FACTOR_QUADEDGE);
            if (!tessellation_element(&sig.patch_constant.elements[i],
                    inside ? "SV_InsideTessFactor" : "SV_TessFactor",
                    inside ? i - pair->outer_factor_count : i, semantic, i, 1, hull ? 1 : 0)) {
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
    struct osvgpu_compiled_program *out, char *error, uint32_t error_bytes,
    const struct osvgpu_tessellation_pair *pair)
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
            false, NULL, out, NULL, NULL, NULL, &lowering_error, NULL, false, NULL, NULL, NULL, pair);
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
    const struct osvgpu_compiled_program empty = {
        .size = sizeof(empty), .abi = OSVGPU_COMPILER_ABI,
    };
    struct osvgpu_tessellation_pair pair = {.hull = empty, .domain = empty};
    int status = tessellation_validate(&hs, true, &pair);
    if (status) return fail(error, error_bytes, status, "Unsupported hull DXBC or linkage");
    status = tessellation_validate(&ds, false, &pair);
    if (status) return fail(error, error_bytes, status, "Unsupported domain DXBC or linkage");

    status = tessellation_compile(&hs, OSVGPU_TESS_HULL, &pair.hull, error, error_bytes, &pair);
    if (!status)
        status = tessellation_compile(&ds, OSVGPU_TESS_DOMAIN, &pair.domain, error, error_bytes, &pair);
    if (status) {
        osvgpu_compiler_free(&pair.hull);
        osvgpu_compiler_free(&pair.domain);
        return status;
    }

    *out = pair;
    if (error && error_bytes) error[0] = 0;
    return 0;
}
