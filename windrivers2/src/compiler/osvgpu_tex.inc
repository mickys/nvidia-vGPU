/* MIT. Fixed per-stage descriptor pools preserve D3D t/s register indices.
 * Interface mapping: SRV set1 bindings0..127, sampler set2 bindings0..15.
 * Call only after frontend validation; pool storage is a runtime obligation. */
struct osvgpu_texture_usage {
    uint32_t resources[4], buffers[4];
    uint32_t samplers;
    bool invalid, allow_buffers;
};
static bool osvgpu_lower_texture(nir_builder *b,nir_instr *instr,void *data)
{
    struct osvgpu_texture_usage *usage=data;
    if(instr->type!=nir_instr_type_tex)return false;
    nir_tex_instr *tex=nir_instr_as_tex(instr);
    bool buffer=tex->sampler_dim==GLSL_SAMPLER_DIM_BUF;
    if((tex->sampler_dim!=GLSL_SAMPLER_DIM_2D && !buffer) ||
       (buffer && (!usage->allow_buffers || tex->op!=nir_texop_txf ||
        (nir_alu_type_get_base_type(tex->dest_type)!=nir_type_float &&
         nir_alu_type_get_base_type(tex->dest_type)!=nir_type_uint))) ||
       tex->is_array || tex->is_shadow){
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
    if(tv->data.descriptor_set!=1 || tv->data.binding>=128 ||
       (sv && (sv->data.descriptor_set!=2 || sv->data.binding>=16))){
        usage->invalid=true;return false;
    }
    unsigned t=tv->data.binding,s=sv?sv->data.binding:0;
    usage->resources[t/32]|=1u<<(t%32);
    if(buffer)usage->buffers[t/32]|=1u<<(t%32);
    if(sv)usage->samplers|=1u<<s;
    b->cursor=nir_before_instr(instr);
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
static bool osvgpu_lower_textures(nir_shader *nir,struct osvgpu_texture_usage *usage,bool allow_buffers)
{
    memset(usage,0,sizeof(*usage));usage->allow_buffers=allow_buffers;
    nir_shader_instructions_pass(nir,osvgpu_lower_texture,nir_metadata_control_flow,usage);
    return !usage->invalid;
}
