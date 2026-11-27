/* MIT. Opt-in direct D3D constant-buffer slots; no descriptor tables or dummy
 * addresses. Runtime must bind the returned per-stage slot mask before draw. */
struct osvgpu_ubo_lowering {
    uint32_t mask;
    bool unsupported;
    const struct osvgpu_spirv_resources *resources;
};

static unsigned osvgpu_cbuf_slot(const struct osvgpu_spirv_resources *resources,
    bool push, uint32_t set, uint32_t binding)
{
    for (unsigned i = 0; i < OSVGPU_SPIRV_GRAPHICS_CBUFS; i++) {
        const struct osvgpu_spirv_cbuf *slot = &resources->slot[i];
        if (slot->bytes && slot->push_constant == push &&
            (push || (slot->set == set && slot->binding == binding)))
            return i;
    }
    return OSVGPU_SPIRV_GRAPHICS_CBUFS;
}
static bool osvgpu_lower_ubo_deref(nir_builder *b,nir_intrinsic_instr *load,void *data)
{
    struct osvgpu_ubo_lowering *ctx=data;
    if(load->intrinsic!=nir_intrinsic_load_deref)return false;
    nir_deref_instr *deref=nir_src_as_deref(load->src[0]);
    const bool push = nir_deref_mode_is(deref, nir_var_mem_push_const);
    if (!push && !nir_deref_mode_is(deref, nir_var_mem_ubo)) return false;
    nir_deref_instr *root=deref;
    while (root && root->deref_type != (push ? nir_deref_type_var : nir_deref_type_cast)) {
        if(root->deref_type!=nir_deref_type_array && root->deref_type!=nir_deref_type_struct){
            ctx->unsupported=true;return false;
        }
        root=nir_deref_instr_parent(root);
    }
    nir_intrinsic_instr *descriptor=root && !push?nir_src_as_intrinsic(root->parent):NULL;
    nir_intrinsic_instr *index=descriptor && descriptor->intrinsic==nir_intrinsic_load_vulkan_descriptor?
        nir_src_as_intrinsic(descriptor->src[0]):NULL;
    unsigned binding = OSVGPU_SPIRV_GRAPHICS_CBUFS;
    if (push && root && ctx->resources) {
        binding = osvgpu_cbuf_slot(ctx->resources, true, 0, 0);
    } else if (index && index->intrinsic == nir_intrinsic_vulkan_resource_index &&
        nir_src_is_const(index->src[0]) && nir_src_as_uint(index->src[0]) == 0) {
        const uint32_t set = nir_intrinsic_desc_set(index);
        const uint32_t descriptor_binding = nir_intrinsic_binding(index);
        if (ctx->resources)
            binding = osvgpu_cbuf_slot(ctx->resources, false, set, descriptor_binding);
        else if (!set)
            binding = descriptor_binding;
    }
    if (binding >= OSVGPU_SPIRV_GRAPHICS_CBUFS) {
        ctx->unsupported = true;
        return false;
    }
    b->cursor=nir_before_instr(&load->instr);
    nir_def *address=nir_imm_ivec2(b,binding,0);
    nir_deref_path path;nir_deref_path_init(&path,deref,NULL);
    for(nir_deref_instr **p=&path.path[1];*p;p++)
        address=nir_explicit_io_address_from_deref(b,*p,address,nir_address_format_32bit_index_offset);
    nir_deref_path_finish(&path);
    if (push) {
        nir_def *value = nir_ldc_nv(b, load->def.num_components, load->def.bit_size,
            nir_channel(b, address, 0), nir_channel(b, address, 1),
            .align_mul = 4, .align_offset = 0);
        nir_def_rewrite_uses(&load->def, value);
    } else {
        nir_lower_explicit_io_instr(b,load,address,nir_address_format_32bit_index_offset);
    }
    ctx->mask|=1u<<binding;
    return true;
}
static bool osvgpu_lower_ubo_load(nir_builder *b,nir_intrinsic_instr *load,void *data)
{
    (void)data;
    if(load->intrinsic!=nir_intrinsic_load_ubo)return false;
    b->cursor=nir_before_instr(&load->instr);
    nir_def *value=nir_ldc_nv(b,load->def.num_components,load->def.bit_size,
        load->src[0].ssa,load->src[1].ssa,.access=nir_intrinsic_access(load),
        .align_mul=nir_intrinsic_align_mul(load),.align_offset=nir_intrinsic_align_offset(load));
    nir_def_rewrite_uses(&load->def,value);return true;
}
static bool osvgpu_lower_ubos(nir_shader *nir,uint32_t *mask,
    const struct osvgpu_spirv_resources *resources)
{
    struct osvgpu_ubo_lowering ctx = {.resources = resources};
    nir_shader_intrinsics_pass(nir,osvgpu_lower_ubo_deref,nir_metadata_control_flow,&ctx);
    if(ctx.unsupported)return false;
    nir_shader_intrinsics_pass(nir,osvgpu_lower_ubo_load,nir_metadata_control_flow,NULL);
    nir_opt_dce(nir);nir_remove_dead_derefs(nir);
    *mask = ctx.mask;
    if (resources) {
        for (unsigned i = 0; i < OSVGPU_SPIRV_GRAPHICS_CBUFS; i++)
            if (resources->slot[i].bytes) *mask |= 1u << i;
    }
    return true;
}
