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
