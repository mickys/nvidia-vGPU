/* MIT. The private compute dispatch binds a real GPU address in CB0. */
struct osvgpu_compute_lowering {
    const struct osvgpu_spirv_compute *program;
    unsigned stores;
};

static bool osvgpu_lower_compute_store(nir_builder *b, nir_intrinsic_instr *store, void *data)
{
    struct osvgpu_compute_lowering *lowering = data;
    const struct osvgpu_spirv_compute *program = lowering->program;
    if (store->intrinsic != nir_intrinsic_store_deref)
        return false;
    nir_deref_instr *field = nir_src_as_deref(store->src[0]);
    if (!nir_deref_mode_is(field, nir_var_mem_ssbo) ||
        field->deref_type != nir_deref_type_struct || field->strct.index != 0)
        return false;
    nir_deref_instr *root = nir_deref_instr_parent(field);
    nir_intrinsic_instr *desc = root && root->deref_type == nir_deref_type_cast ?
        nir_src_as_intrinsic(root->parent) : NULL;
    nir_intrinsic_instr *index = desc && desc->intrinsic == nir_intrinsic_load_vulkan_descriptor ?
        nir_src_as_intrinsic(desc->src[0]) : NULL;
    if (!index || index->intrinsic != nir_intrinsic_vulkan_resource_index ||
        nir_intrinsic_desc_set(index) != program->storage_set ||
        nir_intrinsic_binding(index) != program->storage_binding ||
        glsl_get_struct_field_offset(root->type, 0) != (int)program->storage_offset ||
        !nir_src_is_const(index->src[0]) || nir_src_as_uint(index->src[0]) != 0 ||
        store->src[1].ssa->num_components != 1 || store->src[1].ssa->bit_size != 32 ||
        nir_intrinsic_write_mask(store) != 1)
        return false;

    b->cursor = nir_before_instr(&store->instr);
    nir_def *base_words = nir_ldc_nv(b, 2, 32, nir_imm_int(b, program->address_cb), nir_imm_int(b, program->address_cb_offset),
        .align_mul = 8);
    nir_def *address = nir_explicit_io_address_from_deref(b, field,
        nir_pack_64_2x32(b, base_words), nir_address_format_64bit_global);
    nir_lower_explicit_io_instr(b, store, address, nir_address_format_64bit_global);
    ++lowering->stores;
    return true;
}

static bool osvgpu_lower_compute_storage(nir_shader *nir, const struct osvgpu_spirv_compute *program)
{
    struct osvgpu_compute_lowering lowering = { .program = program };
    nir_shader_intrinsics_pass(nir, osvgpu_lower_compute_store, nir_metadata_control_flow, &lowering);
    if (lowering.stores != 1)
        return false;
    nir_opt_dce(nir);
    nir_remove_dead_derefs(nir);
    return true;
}

struct physical_store_lowering {
    unsigned loads;
    unsigned stores;
};

static bool lower_physical_store(nir_builder *b, nir_intrinsic_instr *intrinsic, void *data)
{
    struct physical_store_lowering *state = data;
    if (intrinsic->intrinsic == nir_intrinsic_store_global) {
        if (intrinsic->src[0].ssa->bit_size == 32 &&
            intrinsic->src[0].ssa->num_components == 1 &&
            intrinsic->src[1].ssa->bit_size == 64 &&
            nir_intrinsic_write_mask(intrinsic) == 1)
            ++state->stores;
        return false;
    }
    if (intrinsic->intrinsic != nir_intrinsic_load_push_constant ||
        intrinsic->def.num_components != 1 || intrinsic->def.bit_size != 64 ||
        nir_intrinsic_base(intrinsic) != 0 ||
        !nir_src_is_const(intrinsic->src[0]) || nir_src_as_uint(intrinsic->src[0]))
        return false;
    b->cursor = nir_before_instr(&intrinsic->instr);
    nir_def *words = nir_ldc_nv(b, 2, 32, nir_imm_int(b, 0), nir_imm_int(b, 0),
        .align_mul = 8);
    nir_def_rewrite_uses(&intrinsic->def, nir_pack_64_2x32(b, words));
    nir_instr_remove(&intrinsic->instr);
    ++state->loads;
    return true;
}

static bool lower_physical_store_shader(nir_shader *nir)
{
    nir_lower_explicit_io(nir, nir_var_mem_push_const, nir_address_format_32bit_offset);
    nir_lower_explicit_io(nir, nir_var_mem_global, nir_address_format_64bit_global);
    nir_opt_constant_folding(nir);
    struct physical_store_lowering state = {0};
    nir_shader_intrinsics_pass(nir, lower_physical_store, nir_metadata_control_flow, &state);
    nir_opt_dce(nir);
    nir_remove_dead_derefs(nir);
    return state.loads == 1 && state.stores == 1;
}

struct compute_profile_lowering {
    const struct osvgpu_spirv_compute_profile *profile;
    bool rejected;
};

static bool lower_profile_access(nir_builder *b, nir_intrinsic_instr *instr, void *data)
{
    struct compute_profile_lowering *state = data;
    const struct osvgpu_spirv_compute_profile *profile = state->profile;
    /* NAK expands GlobalInvocationId into (group + base_group) * local_size
     * + local_id. The separate SPIR-V base_global addition must stay zero
     * because it would add the same origin a second time. */
    if (instr->intrinsic == nir_intrinsic_load_base_global_invocation_id ||
        instr->intrinsic == nir_intrinsic_load_base_workgroup_id) {
        b->cursor = nir_before_instr(&instr->instr);
        nir_def *base;
        if (instr->intrinsic == nir_intrinsic_load_base_workgroup_id &&

            (profile->abi == OSVGPU_SPIRV_COMPUTE_TILED_PROFILE_ABI ||
             profile->abi == OSVGPU_SPIRV_COMPUTE_GENERAL_PROFILE_ABI ||
             profile->abi == OSVGPU_SPIRV_COMPUTE_IMAGE_PROFILE_ABI)) {
            base = nir_ldc_nv(b, 3, 32, nir_imm_int(b, 0),
                nir_imm_int(b, OSVGPU_SPIRV_COMPUTE_GROUP_BASE_OFFSET), .align_mul = 4);
            base = nir_u2uN(b, base, instr->def.bit_size);
        } else {
            base = nir_imm_zero(b, instr->def.num_components, instr->def.bit_size);
        }
        nir_def_replace(&instr->def, base);
        return true;
    }
    if (instr->intrinsic == nir_intrinsic_load_num_workgroups) {
        b->cursor = nir_before_instr(&instr->instr);
        nir_def *groups = nir_ldc_nv(b, 3, 32, nir_imm_int(b, 0),
            nir_imm_int(b, OSVGPU_SPIRV_COMPUTE_GROUP_COUNT_OFFSET), .align_mul = 4);
        nir_def_replace(&instr->def, groups);
        return true;
    }

    if (instr->intrinsic == nir_intrinsic_image_deref_load ||
        instr->intrinsic == nir_intrinsic_image_deref_store ||
        instr->intrinsic == nir_intrinsic_image_deref_atomic) {
        nir_deref_instr *deref = nir_src_as_deref(instr->src[0]);
        nir_variable *var = deref->deref_type == nir_deref_type_var ? deref->var : NULL;
        unsigned slot = 0;
        if (profile->abi == OSVGPU_SPIRV_COMPUTE_IMAGE_PROFILE_ABI && var) {
            for (; slot < profile->storage_count; ++slot)
                if (profile->storage[slot].set == var->data.descriptor_set &&
                    profile->storage[slot].binding == var->data.binding)
                    break;
        } else {
            state->rejected = true;
        }
        if (state->rejected || slot == profile->storage_count) {
            state->rejected = true;
            return false;
        }
        /* Slot zero is reserved for the null texture descriptor. */
        b->cursor = nir_before_instr(&instr->instr);
        nir_rewrite_image_intrinsic(instr, nir_imm_int(b, slot + 1), nir_image_intrinsic_type_bindless);
        return true;
    }
    if (instr->intrinsic != nir_intrinsic_load_deref &&
        instr->intrinsic != nir_intrinsic_store_deref &&
        instr->intrinsic != nir_intrinsic_deref_atomic)
        return false;

    nir_deref_instr *deref = nir_src_as_deref(instr->src[0]);
    if (!nir_deref_mode_is(deref, nir_var_mem_ssbo)) return false;
    nir_deref_path path;
    nir_deref_path_init(&path, deref, NULL);
    nir_deref_instr *root = path.path[0];
    nir_intrinsic_instr *desc = root->deref_type == nir_deref_type_cast ?
        nir_src_as_intrinsic(root->parent) : NULL;
    nir_intrinsic_instr *index = desc && desc->intrinsic == nir_intrinsic_load_vulkan_descriptor ?
        nir_src_as_intrinsic(desc->src[0]) : NULL;
    unsigned slot = 0;
    if (index && index->intrinsic == nir_intrinsic_vulkan_resource_index &&
        nir_src_is_const(index->src[0]) && !nir_src_as_uint(index->src[0])) {
        for (; slot < profile->storage_count; ++slot)
            if (profile->storage[slot].set == nir_intrinsic_desc_set(index) &&
                profile->storage[slot].binding == nir_intrinsic_binding(index))
                break;
    } else {
        state->rejected = true;
    }
    for (nir_deref_instr **p = path.path + 1; *p; ++p)
        if ((*p)->deref_type != nir_deref_type_array && (*p)->deref_type != nir_deref_type_struct)
            state->rejected = true;
    if (slot == profile->storage_count || state->rejected) {
        state->rejected = true;
        nir_deref_path_finish(&path);
        return false;
    }

    b->cursor = nir_before_instr(&instr->instr);
    nir_def *words = nir_ldc_nv(b, 2, 32, nir_imm_int(b, 0),
        nir_imm_int(b, slot * 8), .align_mul = 8);
    nir_def *address = nir_pack_64_2x32(b, words);
    for (nir_deref_instr **p = path.path + 1; *p; ++p)
        address = nir_explicit_io_address_from_deref(b, *p, address, nir_address_format_64bit_global);
    nir_deref_path_finish(&path);
    nir_lower_explicit_io_instr(b, instr, address, nir_address_format_64bit_global);
    return true;
}

static bool osvgpu_lower_profile_storage(nir_shader *nir, const struct osvgpu_spirv_compute_profile *profile)
{
    struct compute_profile_lowering state = {.profile = profile};
    nir_shader_intrinsics_pass(nir, lower_profile_access, nir_metadata_control_flow, &state);
    nir_opt_dce(nir);
    nir_remove_dead_derefs(nir);
    return !state.rejected;
}
