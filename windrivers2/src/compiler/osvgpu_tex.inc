/* MIT. Fixed per-stage descriptor pools preserve D3D t/s register indices.
 * Interface mapping: SRV set1 bindings0..127, sampler set2 bindings0..15.
 * Call only after frontend validation; pool storage is a runtime obligation. */
struct osvgpu_texture_usage {
    uint32_t resources[4], buffers[4], arrays[4], cubes[4], textures_1d[4];
    uint32_t samplers;
    struct osvgpu_spirv_sampled_resources *sampled;
    unsigned image_count, sampler_count;
    bool invalid, allow_buffers, allow_array_sample, allow_cube_sample, require_scene_pairs;
    bool null_multisample; /* OSVGPU_COMPILE_NULL_MULTISAMPLE */
    bool null_volume;      /* OSVGPU_COMPILE_NULL_VOLUME */
    bool sample_1d;
    bool zero_1d;          /* OSVGPU_COMPILE_ZERO_1D */
};

/* The reads and queries Direct3D has on a non-array texture that give zero with
 * nothing bound; CalculateLevelOfDetail is among them (D3D11.3, 22.5.6). */
static bool osvgpu_zero_when_empty(nir_texop op)
{
    return op == nir_texop_tex || op == nir_texop_txb || op == nir_texop_txl ||
        op == nir_texop_txd || op == nir_texop_txf || op == nir_texop_txs ||
        op == nir_texop_query_levels || op == nir_texop_lod;
}

/* Whether an instruction reads a slot that is always empty. */
static bool osvgpu_empty_slot_read(const struct osvgpu_texture_usage *usage,
                                   const nir_tex_instr *tex)
{
    if (usage->null_multisample && tex->sampler_dim == GLSL_SAMPLER_DIM_MS)
        return tex->op == nir_texop_txf_ms || tex->op == nir_texop_txs ||
            tex->op == nir_texop_texture_samples;
    if (usage->null_volume && tex->sampler_dim == GLSL_SAMPLER_DIM_3D)
        return osvgpu_zero_when_empty(tex->op);
    return false;
}

static bool osvgpu_sample_xyz_supported(nir_builder *b, const nir_tex_instr *tex,
                                        bool allow_gradients)
{
    /* NAK preprocess lowers cube SampleGrad to a size query and SampleLevel
     * using the projected gradients. The cube instruction retains XYZ for
     * hardware face selection. */
    const bool cube_level = tex->sampler_dim == GLSL_SAMPLER_DIM_CUBE && tex->op == nir_texop_txl;
    const bool explicit_gradients = allow_gradients && tex->op == nir_texop_txd;
    if (b->shader->info.stage != MESA_SHADER_FRAGMENT ||
        (tex->op != nir_texop_tex && !explicit_gradients && !cube_level) ||
        tex->coord_components != 3 ||
        nir_alu_type_get_base_type(tex->dest_type) != nir_type_float)
        return false;

    unsigned gradients = 0;
    for (unsigned i = 0; i < tex->num_srcs; i++) {
        switch (tex->src[i].src_type) {
        case nir_tex_src_offset: {
            if (!tex->is_array || explicit_gradients)
                return false;
            nir_def *offset = tex->src[i].src.ssa;
            if (offset->num_components != 2 || offset->bit_size != 32)
                return false;
            nir_scalar x = {offset, 0}, y = {offset, 1};
            if (!nir_scalar_is_const(x) || !nir_scalar_is_const(y))
                return false;
            const int64_t dx = nir_scalar_as_int(x), dy = nir_scalar_as_int(y);
            /* Stock separable blur kernels reach 15 taps (offsets -7 through 7). */
            if (dx < -7 || dx > 7 || dy < -7 || dy > 7 || (dx && dy))
                return false;
            break;
        }
        case nir_tex_src_coord:
        case nir_tex_src_texture_deref:
        case nir_tex_src_sampler_deref:
            break;
        case nir_tex_src_lod:
            if (!cube_level || tex->src[i].src.ssa->num_components != 1 ||
                tex->src[i].src.ssa->bit_size != 32)
                return false;
            break;
        case nir_tex_src_ddx:
        case nir_tex_src_ddy: {
            const nir_def *gradient = tex->src[i].src.ssa;
            if (!explicit_gradients || gradient->num_components != 2 ||
                gradient->bit_size != 32)
                return false;
            const unsigned bit = tex->src[i].src_type == nir_tex_src_ddx ? 1u : 2u;
            if (gradients & bit)
                return false;
            gradients |= bit;
            break;
        }
        default:
            return false;
        }
    }
    int coord = nir_tex_instr_src_index(tex, nir_tex_src_coord);
    return (!explicit_gradients || gradients == 3) && coord >= 0 &&
           tex->src[coord].src.ssa->num_components == 3 &&
           tex->src[coord].src.ssa->bit_size == 32;
}

/* Direct3D SampleLevel and Load on a 2D array: a level named by the shader,
 * three coordinates, a float result and no texel offset. Load's coordinates
 * are integers and it has no sampler. */
static bool osvgpu_array_level_supported(const nir_tex_instr *tex)
{
    const bool load = tex->op == nir_texop_txf;
    if ((tex->op != nir_texop_txl && !load) || tex->coord_components != 3 ||
        nir_alu_type_get_base_type(tex->dest_type) != nir_type_float)
        return false;
    bool coordinate = false, level = false;
    for (unsigned i = 0; i < tex->num_srcs; i++) {
        switch (tex->src[i].src_type) {
        case nir_tex_src_coord:
            coordinate = tex->src[i].src.ssa->num_components == 3 &&
                tex->src[i].src.ssa->bit_size == 32;
            break;
        case nir_tex_src_lod:
            level = tex->src[i].src.ssa->num_components == 1 &&
                tex->src[i].src.ssa->bit_size == 32;
            break;
        case nir_tex_src_texture_deref:
            break;
        case nir_tex_src_sampler_deref:
            if (load)
                return false;
            break;
        default:
            return false;
        }
    }
    return coordinate && level;
}

static unsigned osvgpu_texture_slot(const nir_variable *var,
    struct osvgpu_spirv_descriptor *slots, unsigned *count, unsigned capacity)
{
    unsigned slot;
    for (slot = 0; slot < *count; slot++)
        if (slots[slot].set == var->data.descriptor_set &&
            slots[slot].binding == var->data.binding)
            return slot;
    if (slot < capacity) {
        slots[slot] = (struct osvgpu_spirv_descriptor){
            var->data.descriptor_set, var->data.binding,
        };
        ++*count;
    }
    return slot;
}

static bool osvgpu_lower_texture(nir_builder *b,nir_instr *instr,void *data)
{
    struct osvgpu_texture_usage *usage=data;
    if(instr->type!=nir_instr_type_tex)return false;
    nir_tex_instr *tex=nir_instr_as_tex(instr);
    /* A slot that is always empty: zero, and no slot. */
    if (!usage->sampled && osvgpu_empty_slot_read(usage, tex)) {
        b->cursor = nir_before_instr(instr);
        nir_def_rewrite_uses(&tex->def,
            nir_imm_zero(b, tex->def.num_components, tex->def.bit_size));
        nir_instr_remove(instr);
        return true;
    }
    /* A Texture1D read: zero, and the slot is claimed, so that the caller sees
     * what is bound there (card #343). No sampler is claimed. */
    if (!usage->sampled && usage->zero_1d && tex->sampler_dim == GLSL_SAMPLER_DIM_1D &&
        !tex->is_array && !tex->is_shadow && osvgpu_zero_when_empty(tex->op) &&
        (b->shader->info.stage == MESA_SHADER_VERTEX ||
         b->shader->info.stage == MESA_SHADER_FRAGMENT)) {
        const int source = nir_tex_instr_src_index(tex, nir_tex_src_texture_deref);
        nir_deref_instr *deref = source < 0 ? NULL : nir_src_as_deref(tex->src[source].src);
        const nir_variable *var = deref && deref->deref_type == nir_deref_type_var ?
            nir_deref_instr_get_variable(deref) : NULL;
        if (!var || var->data.descriptor_set != 1 || var->data.binding >= 128) {
            usage->invalid = true;
            return false;
        }
        const unsigned word = var->data.binding / 32;
        const uint32_t bit = 1u << (var->data.binding % 32);
        if ((usage->arrays[word] | usage->buffers[word] | usage->cubes[word]) & bit) {
            usage->invalid = true; /* the slot was claimed as another shape */
            return false;
        }
        usage->resources[word] |= bit;
        b->cursor = nir_before_instr(instr);
        nir_def_rewrite_uses(&tex->def,
            nir_imm_zero(b, tex->def.num_components, tex->def.bit_size));
        nir_instr_remove(instr);
        return true;
    }
    bool input_attachment = false;
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
    input_attachment = usage->sampled && tex->sampler_dim == GLSL_SAMPLER_DIM_SUBPASS &&
        tex->op == nir_texop_txf && b->shader->info.stage == MESA_SHADER_FRAGMENT;
    if (input_attachment) {
        /* The driver binds a 2D view of the exact framebuffer layer for this
         * draw. Only the fragment coordinate is needed in that view. */
        const int coord = nir_tex_instr_src_index(tex, nir_tex_src_coord);
        if (coord < 0 || tex->coord_components != 3) {
            usage->invalid = true;
            return false;
        }
        b->cursor = nir_before_instr(instr);
        nir_src_rewrite(&tex->src[coord].src, nir_trim_vector(b, tex->src[coord].src.ssa, 2));
        tex->sampler_dim = GLSL_SAMPLER_DIM_2D;
        tex->is_array = false;
        tex->coord_components = 2;
    }
#endif
    bool buffer=tex->sampler_dim==GLSL_SAMPLER_DIM_BUF;
    const bool cube = tex->sampler_dim == GLSL_SAMPLER_DIM_CUBE;
    const bool volume = usage->sampled && tex->sampler_dim == GLSL_SAMPLER_DIM_3D;
    /* Direct3D GetDimensions on a 2D array: its size and its mip count. The
     * query has no coordinate, so the rules for an array sample do not apply. */
    const bool array_query = tex->is_array && !usage->sampled &&
        tex->sampler_dim == GLSL_SAMPLER_DIM_2D &&
        b->shader->info.stage == MESA_SHADER_FRAGMENT &&
        (tex->op == nir_texop_txs || tex->op == nir_texop_query_levels);
    /* TextureCube.GetDimensions in a Direct3D pixel shader, under the cube
     * opt-in (card #331). As above it has no coordinate. The slot is reported as
     * a cube, and the user-mode driver drops a draw with a view bound in a cube
     * slot, so the query only runs on the empty slot's null header. */
    const bool cube_query = b->shader->info.stage == MESA_SHADER_FRAGMENT &&
        (tex->op == nir_texop_txs || tex->op == nir_texop_query_levels);
    const bool array_level = tex->is_array && !usage->sampled &&
        tex->sampler_dim == GLSL_SAMPLER_DIM_2D &&
        b->shader->info.stage == MESA_SHADER_FRAGMENT &&
        osvgpu_array_level_supported(tex);
    /* A size query reads the ONE_D header without a coordinate or sampler. */
    const bool texture_1d_query = tex->op == nir_texop_txs || tex->op == nir_texop_query_levels;
    const bool texture_1d = tex->sampler_dim == GLSL_SAMPLER_DIM_1D && usage->sample_1d &&
        b->shader->info.stage == MESA_SHADER_FRAGMENT && !tex->is_array &&
        (texture_1d_query ||
         (tex->op == nir_texop_tex && tex->coord_components == 1 &&
          nir_alu_type_get_base_type(tex->dest_type) == nir_type_float &&
          nir_tex_instr_src_index(tex, nir_tex_src_offset) < 0));
    if((tex->sampler_dim!=GLSL_SAMPLER_DIM_2D && !texture_1d && !buffer && !cube && !volume) ||
       (cube && !usage->sampled && (!usage->allow_cube_sample || tex->is_array ||
        (!cube_query && !osvgpu_sample_xyz_supported(b, tex, false)))) ||
       (buffer && (!usage->allow_buffers || tex->op!=nir_texop_txf ||
        (nir_alu_type_get_base_type(tex->dest_type)!=nir_type_float &&
         nir_alu_type_get_base_type(tex->dest_type)!=nir_type_uint &&
         nir_alu_type_get_base_type(tex->dest_type)!=nir_type_int))) ||
       (tex->is_array && (buffer || !usage->allow_array_sample ||
        (!array_query && !array_level &&
         !osvgpu_sample_xyz_supported(b, tex, true)))) ||
       tex->is_shadow){
        usage->invalid=true;return false;
    }
    int ti=nir_tex_instr_src_index(tex,nir_tex_src_texture_deref);
    int si=nir_tex_instr_src_index(tex,nir_tex_src_sampler_deref);
    if(ti<0 || (nir_tex_instr_need_sampler(tex) && si<0)){
        usage->invalid=true;return false;
    }
    nir_deref_instr *td=nir_src_as_deref(tex->src[ti].src);
    nir_deref_instr *sd=si<0?NULL:nir_src_as_deref(tex->src[si].src);
    if(td->deref_type!=nir_deref_type_var || (sd && sd->deref_type!=nir_deref_type_var)){
        usage->invalid=true;return false;
    }
    nir_variable *tv=nir_deref_instr_get_variable(td);
    nir_variable *sv=sd?nir_deref_instr_get_variable(sd):NULL;
    unsigned t, s;
    if (usage->sampled && buffer) {
        /* A uniform texel buffer: a fetch, with an image slot and no sampler. */
        if (sv || b->shader->info.stage != MESA_SHADER_FRAGMENT ||
            tex->op != nir_texop_txf) {
            usage->invalid = true;
            return false;
        }
        t = osvgpu_texture_slot(tv, usage->sampled->images, &usage->image_count,
            OSVGPU_SPIRV_IMAGE_SLOTS);
        s = 0;
        if (t >= OSVGPU_SPIRV_IMAGE_SLOTS) {
            usage->invalid = true;
            return false;
        }
    } else if (usage->sampled) {
        if ((!sv && !input_attachment) || buffer || tex->is_array ||
            b->shader->info.stage != MESA_SHADER_FRAGMENT ||
            (!input_attachment && tex->op != nir_texop_tex && tex->op != nir_texop_txl)) {
            usage->invalid = true;
            return false;
        }
        if (input_attachment) {
            t = tv->data.index;
            if (t >= OSVGPU_SPIRV_INPUT_ATTACHMENT_SLOTS) {
                usage->invalid = true;
                return false;
            }
            struct osvgpu_spirv_descriptor *input = &usage->sampled->images[t];
            if ((usage->resources[0] & (1u << t)) &&
                (input->set != tv->data.descriptor_set || input->binding != tv->data.binding)) {
                usage->invalid = true;
                return false;
            }
            *input = (struct osvgpu_spirv_descriptor){tv->data.descriptor_set, tv->data.binding};
        } else {
            t = osvgpu_texture_slot(tv, usage->sampled->images, &usage->image_count,
                OSVGPU_SPIRV_IMAGE_SLOTS);
        }
        s = sv ? osvgpu_texture_slot(sv, usage->sampled->samplers, &usage->sampler_count,
            OSVGPU_SPIRV_SAMPLER_SLOTS) : 0;
        if (t >= OSVGPU_SPIRV_IMAGE_SLOTS || s >= OSVGPU_SPIRV_SAMPLER_SLOTS) {
            usage->invalid = true;
            return false;
        }
    } else {
        if (tv->data.descriptor_set != 1 || tv->data.binding >= 128 ||
            (sv && (sv->data.descriptor_set != 2 || sv->data.binding >= 16))) {
            usage->invalid = true;
            return false;
        }
        t = tv->data.binding;
        s = sv ? sv->data.binding : 0;
    }
    if (usage->require_scene_pairs) {
        const bool material = t == 0 && s == 0 && !tex->is_array && !buffer &&
            tex->op == nir_texop_tex && b->shader->info.stage == MESA_SHADER_FRAGMENT;
        const bool shadow = t == 5 && s == 5 && tex->is_array && tex->op == nir_texop_txd;
        if (!sv || (!material && !shadow)) {
            usage->invalid = true;
            return false;
        }
    }
    /* The separable variance blur uses signed axial offsets on t5/s5. */
    if (tex->is_array && nir_tex_instr_src_index(tex, nir_tex_src_offset) >= 0 &&
        (t != 5 || !sv || s != 5)) {
        usage->invalid = true;
        return false;
    }
    const uint32_t bit = 1u << (t % 32);
    const unsigned word = t / 32;
    if ((usage->resources[word] & bit) &&
        (((usage->arrays[word] & bit) != 0) != tex->is_array ||
         ((usage->buffers[word] & bit) != 0) != buffer ||
         ((usage->cubes[word] & bit) != 0) != cube ||
         ((usage->textures_1d[word] & bit) != 0) != texture_1d)) {
        usage->invalid = true;
        return false;
    }
    usage->resources[word] |= bit;
    if (buffer) usage->buffers[word] |= bit;
    if (cube) usage->cubes[word] |= bit;
    if (texture_1d) usage->textures_1d[word] |= bit;
    if (tex->is_array) usage->arrays[word] |= bit;
    if(sv)usage->samplers|=1u<<s;
    b->cursor=nir_before_instr(instr);
    /* Load's layer is already an integer. */
    if (tex->is_array && !array_query && tex->op != nir_texop_txf) {
        int coord = nir_tex_instr_src_index(tex, nir_tex_src_coord);
        nir_def *xyz = tex->src[coord].src.ssa;
        /* DXBC uses round-to-nearest-even for the array coordinate. Give
         * NAK an exact integer float so its subsequent +0.5/truncation
         * preserves ties. The TIC applies the narrower view depth and
         * mip bounds. Preserve XY and the LOD source, including explicit
         * XY gradients. */
        nir_def *layer = nir_fround_even(b, nir_channel(b, xyz, 2));
        layer = nir_fmax(b, layer, nir_imm_float(b, 0.0f));
        layer = nir_fmin(b, layer, nir_imm_float(b, 2047.0f));
        nir_src_rewrite(&tex->src[coord].src,
            nir_vec3(b, nir_channel(b, xyz, 0), nir_channel(b, xyz, 1), layer));
    }
    /* Remove higher-index source first so the other index remains valid. */
    if(si>ti){nir_tex_instr_remove_src(tex,si);nir_tex_instr_remove_src(tex,ti);}
    else {nir_tex_instr_remove_src(tex,ti);if(si>=0)nir_tex_instr_remove_src(tex,si);}
    /* Hardware pools are shared: reserve VS [0,128), PS [128,256),
     * and corresponding 16-entry sampler ranges. */
    unsigned stage=b->shader->info.stage==MESA_SHADER_FRAGMENT?1:0;
    nir_tex_instr_add_src(tex,nir_tex_src_texture_handle,
        nir_imm_int(b,(t+stage*128)|((s+stage*16)<<20)));
    return true;
}
static bool osvgpu_lower_textures(nir_shader *nir, struct osvgpu_texture_usage *usage,
    uint32_t flags, struct osvgpu_spirv_sampled_resources *sampled)
{
    memset(usage,0,sizeof(*usage));
    usage->sampled = sampled;
    /* The sampled SPIR-V profile reads uniform texel buffers. */
    usage->allow_buffers=(flags&OSVGPU_COMPILE_BUFFER_LOADS)!=0 || sampled;
    usage->allow_array_sample=(flags&OSVGPU_COMPILE_ARRAY_SAMPLE)!=0;
    usage->allow_cube_sample = (flags & OSVGPU_COMPILE_CUBE_SAMPLE) != 0;
    usage->require_scene_pairs = (flags & OSVGPU_COMPILE_SCENE_PAIRS) != 0;
    usage->null_multisample = (flags & OSVGPU_COMPILE_NULL_MULTISAMPLE) != 0;
    usage->null_volume = (flags & OSVGPU_COMPILE_NULL_VOLUME) != 0;
    usage->sample_1d = (flags & OSVGPU_COMPILE_SAMPLE_1D) != 0;
    usage->zero_1d = (flags & OSVGPU_COMPILE_ZERO_1D) != 0;
    nir_shader_instructions_pass(nir,osvgpu_lower_texture,nir_metadata_control_flow,usage);
    return !usage->invalid && (!usage->require_scene_pairs ||
        (usage->resources[0] == 0x21u && usage->arrays[0] == 0x20u));
}
