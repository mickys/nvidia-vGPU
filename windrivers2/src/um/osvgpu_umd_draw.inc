/* Allocation-index command construction; kernel resolves every GPU address. */
static UINT osvgpu_draw_reference(osvgpu_umd_resource **resources,UINT *count,
    osvgpu_umd_resource *resource)
{
    for(UINT i=0;i<*count;i++)if(resources[i]->allocation==resource->allocation)return i;
    if(*count==OSVGPU_DRAW_MAX_ALLOCATIONS)return OSVGPU_DRAW_UNBOUND;
    resources[*count]=resource;return (*count)++;
}
static BOOL osvgpu_rg32_horizontal_blur_sampler(const D3D10_DDI_SAMPLER_DESC *d)
{
    return d->Filter == D3D10_DDI_FILTER_MIN_MAG_MIP_POINT &&
        d->AddressU == D3D10_DDI_TEXTURE_ADDRESS_CLAMP &&
        d->AddressV == D3D10_DDI_TEXTURE_ADDRESS_CLAMP &&
        d->AddressW == D3D10_DDI_TEXTURE_ADDRESS_BORDER &&
        d->ComparisonFunc == D3D10_DDI_COMPARISON_NEVER &&
        !d->MipLODBias && !d->MinLOD && !d->MaxLOD &&
        !d->BorderColor[0] && !d->BorderColor[1] && !d->BorderColor[2] && !d->BorderColor[3];
}

/* Direct3D's state for a sampler slot with nothing bound: linear filtering,
 * clamp addressing and every mip level. */
static const osvgpu_umd_sampler osvgpu_default_sampler = {
    .desc = {
        .Filter = D3D10_DDI_FILTER_MIN_MAG_MIP_LINEAR,
        .AddressU = D3D10_DDI_TEXTURE_ADDRESS_CLAMP,
        .AddressV = D3D10_DDI_TEXTURE_ADDRESS_CLAMP,
        .AddressW = D3D10_DDI_TEXTURE_ADDRESS_CLAMP,
        .MaxAnisotropy = 1,
        .ComparisonFunc = D3D10_DDI_COMPARISON_NEVER,
        .BorderColor = {1.0f, 1.0f, 1.0f, 1.0f},
        .MinLOD = -3.402823466e38f,
        .MaxLOD = 3.402823466e38f,
    },
    .packet = {
        .min_linear = 1, .mag_linear = 1,
        .address_u = D3D10_DDI_TEXTURE_ADDRESS_CLAMP,
        .address_v = D3D10_DDI_TEXTURE_ADDRESS_CLAMP,
        .address_w = D3D10_DDI_TEXTURE_ADDRESS_CLAMP,
        .mip_filter = 2, .max_lod = 4095,
    },
    .packet_supported = TRUE,
};

/* Every refusal records the check that made it, without changing the returned
 * HRESULT, so that a dropped draw can name it (osvgpu_draw_result). */
static void osvgpu_note_refusal(osvgpu_umd_device *device, unsigned line, const char *reason)
{
    device->refusal_line = line;
    device->refusal_reason = reason;
#if OSVGPU_DDI_TRACE
    osvgpu_trace_status("Draw validation source line", (HRESULT)line);
#endif
}
#define OSVGPU_DRAW_REJECTION_BECAUSE(reason) \
    (osvgpu_note_refusal(device, __LINE__, reason), DXGI_ERROR_UNSUPPORTED)
#define OSVGPU_DRAW_REJECTION() OSVGPU_DRAW_REJECTION_BECAUSE(NULL)
/* Gives a sampler's custom BORDER colour an entry in the draw's table, the one
 * an equal colour already has, and points the packet's border axes at it.
 * FALSE: the draw names more colours than the table holds. */
static BOOL osvgpu_draw_border(struct osvgpu_draw_textures *textures,
    UINT *used, const D3D10_DDI_SAMPLER_DESC *desc,
    struct osvgpu_texture_sampler *packet)
{
    uint32_t *const axes[3] = {&packet->address_u, &packet->address_v,
        &packet->address_w};
    if (!osvgpu_address_is_custom_border(*axes[0]) &&
        !osvgpu_address_is_custom_border(*axes[1]) &&
        !osvgpu_address_is_custom_border(*axes[2]))
        return TRUE;
    const struct osvgpu_border_color color = osvgpu_sampler_border(desc);
    UINT entry = 0;
    while (entry < *used &&
           memcmp(&textures->borders[entry], &color, sizeof(color)))
        ++entry;
    if (entry == *used) {
        if (entry == OSVGPU_BORDER_COLORS)
            return FALSE;
        textures->borders[entry] = color;
        ++*used;
    }
    for (UINT axis = 0; axis < 3; ++axis)
        if (osvgpu_address_is_custom_border(*axes[axis]))
            *axes[axis] = OSVGPU_ADDRESS_BORDER_CUSTOM + entry;
    return TRUE;
}

/* Whether the draw packet's cube view can say what a view in a cube slot is: the
 * pixel stage's view of an FP16 cube and a range of its mips, as the miniport's
 * header rule takes them (asked here at a stand-in address; any other resource
 * fails it). The view holds no minimum LOD of the resource. The draw cannot also
 * write the cube: a view of one is only made where shader resource is the
 * resource's one bind. */
static BOOL osvgpu_cube_view_supported(UINT stage, const osvgpu_umd_srv *view)
{
    const osvgpu_umd_resource *r = view->resource;
    const struct osvgpu_draw_allocation described = {0x200u, r->desc.allocation_bytes,
        r->desc.flags, r->desc.width, r->desc.height, r->desc.pitch, r->desc.format};
    uint32_t header[8];
    return stage == 1 && view->dimension == D3D10DDIRESOURCE_TEXTURECUBE && !(r->resource_min_lod > (FLOAT)view->first_mip) &&
        !osvgpu_fp16_cube_texture_header(&described, view->first_mip, view->mip_count, header);
}

static HRESULT osvgpu_draw_textures(osvgpu_umd_device *device,
    struct osvgpu_draw_textures *textures,osvgpu_umd_resource **resources,
    UINT *references,osvgpu_umd_resource *target,UINT target_mip,BOOL *active)
{
    memset(textures,0,sizeof(*textures));*active=FALSE;
    UINT border_colors = 0;
    for(UINT stage=0;stage<2;stage++){
        const osvgpu_umd_shader *shader=device->shaders[stage==0?1:0];
        if(!shader)continue;
        const struct osvgpu_compiled_program *p=&shader->program;
        memcpy(textures->srv_mask[stage],p->srv_mask,sizeof(p->srv_mask));
        textures->sampler_mask[stage]=p->sampler_mask;
        if(p->sampler_mask&~0xffffu)return OSVGPU_DRAW_REJECTION();
        BOOL array_sample = FALSE, bc1_aniso = FALSE, rg32_blur = FALSE, bgra_array = FALSE, scene_array = FALSE;
        UINT views = 0, pitch_unorm8_views = 0, mip_unorm8_views = 0;
        UINT resource_min_lod = 0;
        BOOL clamp_active = FALSE;
        for(UINT slot=0;slot<128;slot++){
            if(!(p->srv_mask[slot/32]&(1u<<(slot%32))))continue;
            *active=TRUE;
            osvgpu_umd_srv *v=device->shader_resources[stage][slot];
            /* An empty slot is legal: every read is zero and every size
             * query reports zero. The miniport zeroes the whole texture pool
             * and writes headers only for slots in the packet's SRV mask, and
             * an all-zero header is the null descriptor on this hardware (Mesa
             * NIL: from Volta on, zeros). So an empty slot leaves the mask,
             * whatever dimension the shader declares for it. */
            if(!v){
                textures->srv_mask[stage][slot/32]&=~(1u<<(slot%32));
                continue;
            }
            osvgpu_umd_resource *r=v->resource;
            if (v->device != device || !r || !r->allocated || r->device != device)
                return OSVGPU_DRAW_REJECTION();
            const BOOL texture_1d = (shader->texture_1d_mask[slot / 32] & (1u << (slot % 32))) != 0;
            if (texture_1d != (r->texture_1d != FALSE) ||
                (!texture_1d && r->desc.flags == OSVGPU_UMD_RESOURCE_TILED_RGBA32_1D))
                return OSVGPU_DRAW_REJECTION();
            if (texture_1d) {
                const struct osvgpu_draw_allocation described = {0x200u, r->desc.allocation_bytes,
                    r->desc.flags, r->desc.width, r->desc.height, r->desc.pitch, r->desc.format};
                uint32_t header[8];
                if (!OSVGPU_INTERNAL_TILED_RGBA32_1D || stage != 1 || !device->adapter ||
                    !(device->adapter->adapter_info.features & OSVGPU_UMD_FEATURE_TILED_RGBA32_1D) ||
                    v->format != DXGI_FORMAT_R32G32B32A32_FLOAT ||
                    v->first_mip || v->mip_count != 1 || v->first_layer || v->layer_count != 1 ||
                    r->resource_min_lod > 0.0f || osvgpu_rgba32_1d_texture_header(&described, header))
                    return OSVGPU_DRAW_REJECTION();
            }
            /* The view of a typeless depth buffer exists, but no encoder here
             * samples depth storage. */
            if (r->desc.flags == OSVGPU_UMD_RESOURCE_DEPTH)
                return OSVGPU_DRAW_REJECTION();
            const BOOL tiled_bc1 = (r->desc.flags & OSVGPU_UMD_RESOURCE_TILED_BC1_SRGB) != 0;
            const BOOL bc1 = tiled_bc1 || (r->desc.flags & OSVGPU_UMD_RESOURCE_LINEAR_BC1_SRGB);
            const BOOL bc1_normal = v->format == DXGI_FORMAT_BC1_UNORM;
            /* A linear BC1 view, UNORM or sRGB, binds at any vertex or pixel
             * slot with any sampler or none (cards #195, #260 and #294). The
             * block-linear chain stays at pixel t0 with s0 alone. */
            if (bc1 && ((tiled_bc1 ? stage != 1 || !osvgpu_single_pixel_texture_binding(textures) :
                    osvgpu_umd_mip_count(r->desc.flags) != 1) ||
                !osvgpu_bc1_srgb_srv_supported(r, v->format, v->first_mip,
                    v->mip_count, v->first_layer, v->layer_count)))
                return OSVGPU_DRAW_REJECTION();
            bc1_aniso |= tiled_bc1 || (stage == 1 && bc1 && !bc1_normal && OSVGPU_BC1_PITCH_ANISO_BUILD &&
                (device->adapter->adapter_info.features & OSVGPU_UMD_FEATURE_BC1_PITCH_ANISO) &&
                osvgpu_single_pixel_texture_binding(textures));
            const BOOL bc3 = (r->desc.flags &
                (OSVGPU_UMD_RESOURCE_LINEAR_BC3 | OSVGPU_UMD_RESOURCE_TILED_BC3)) != 0;
            /* Linear BC3_UNORM: any vertex or pixel slot and sampler (cards
             * #195 and #294). The tiled mip chain and the sRGB view stay at
             * pixel t0 with s0, as the shared validator and the miniport
             * require. */
            const BOOL bc3_narrow = v->format != DXGI_FORMAT_BC3_UNORM ||
                (r->desc.flags & OSVGPU_UMD_RESOURCE_TILED_BC3);
            if (bc3 ? (bc3_narrow && (stage != 1 || slot != 0 || !(p->sampler_mask & 1u))) ||
                    !osvgpu_bc3_srv_supported(r, v->format, v->first_mip,
                        v->mip_count, v->first_layer, v->layer_count) : !bc1 && r->linear_mip_count)
                return OSVGPU_DRAW_REJECTION();
            const BOOL array = (shader->array_mask[slot/32] & (1u << (slot%32))) != 0;
            /* The miniport does not know how the shader samples a slot, so a cube
             * view goes to a cube slot and nothing else does (card #360). */
            const BOOL cube = (shader->cube_mask[slot/32] & (1u << (slot%32))) != 0;
            if (cube && !osvgpu_cube_view_supported(stage, v))
                return OSVGPU_DRAW_REJECTION_BECAUSE(
                    "a cube slot holds a view the packet cannot describe");
            const BOOL vertical = array && stage == 1 &&
                slot == OSVGPU_RG32_HORIZONTAL_BLUR_SLOT &&
                p->sampler_mask == OSVGPU_RG32_HORIZONTAL_BLUR_MASK &&
                osvgpu_array_sample_capable(device) &&
                (device->adapter->adapter_info.features & OSVGPU_UMD_FEATURE_RG32_VERTICAL_BLUR) &&
                device->render_target_count == 1 && v->format == DXGI_FORMAT_R32G32_FLOAT &&
                !v->first_layer && v->layer_count == 1 && !v->first_mip && v->mip_count == 1 &&
                osvgpu_rg32_horizontal_blur_target(r->desc.format, r->desc.width,
                    r->desc.height, r->desc.flags) &&
                osvgpu_scene_shadow_resource(target->desc.format, target->desc.width,
                    target->desc.height, target->desc.flags);
            if (!vertical && !cube &&
                array != ((r->desc.flags & OSVGPU_UMD_RESOURCE_TILED_ARRAY) != 0))
                return OSVGPU_DRAW_REJECTION();
            if (vertical) {
                textures->views[stage][slot] = (struct osvgpu_buffer_view){
                    OSVGPU_TEXTURE_RG32_VERTICAL_BLUR_VIEW, 0, 0x10001u,
                };
                rg32_blur = TRUE;
            } else if (array) {
                struct osvgpu_mip_layout layout;
                const BOOL rg32 = v->format == DXGI_FORMAT_R32G32_FLOAT;
                const BOOL srgb = v->format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB &&
                    r->desc.format == OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM &&
                    OSVGPU_BGRA_SRGB_ARRAY_SAMPLE_BUILD && osvgpu_bgra_srgb_array_capable(device) &&
                    (device->adapter->adapter_info.features & OSVGPU_UMD_FEATURE_BGRA_SRGB_ARRAY_SAMPLE) &&
                    !slot && osvgpu_single_pixel_texture_binding(textures);
                const BOOL scene = rg32 && stage == 1 && slot == 5 && shader->scene_pairs &&
                    (device->adapter->adapter_info.features & OSVGPU_UMD_FEATURE_RG32_SCENE_DRAW) &&
                    (device->adapter->adapter_info.features & OSVGPU_UMD_FEATURE_SCENE_SAMPLER) &&
                    osvgpu_scene_shadow_resource(r->desc.format, r->desc.width,
                        r->desc.height, r->desc.flags) &&
                    !v->first_layer && v->layer_count == 3 && !v->first_mip && v->mip_count == 1;
                scene_array |= scene;
                /* A shader that only asks for the size has no sampler. */
                if (stage != 1 || !osvgpu_array_sample_capable(device) ||
                    (!rg32 && !srgb && v->format != DXGI_FORMAT_R8G8B8A8_UNORM) ||
                    (rg32 && !scene && (!(device->adapter->adapter_info.features &
                               OSVGPU_UMD_FEATURE_RG32_HORIZONTAL_BLUR) ||
                        !osvgpu_scene_shadow_resource(r->desc.format, r->desc.width,
                            r->desc.height, r->desc.flags) ||
                        device->render_target_count != 1 ||
                        !osvgpu_rg32_horizontal_blur_target(target->desc.format, target->desc.width,
                            target->desc.height, target->desc.flags) ||
                        slot != OSVGPU_RG32_HORIZONTAL_BLUR_SLOT ||
                        p->sampler_mask != OSVGPU_RG32_HORIZONTAL_BLUR_MASK ||
                        v->first_mip || v->mip_count != 1 || v->layer_count != 1)) ||
                    osvgpu_array_layout_from_resource(&r->desc, &layout) ||
                    v->first_mip >= layout.count || !v->mip_count ||
                    v->mip_count > layout.count - v->first_mip)
                    return OSVGPU_DRAW_REJECTION();
                const UINT layers = osvgpu_umd_layer_count(r->desc.flags);
                if (v->first_layer >= layers || !v->layer_count ||
                    v->layer_count > layers - v->first_layer)
                    return OSVGPU_DRAW_REJECTION();

                struct osvgpu_array_span span;
                const UINT first = v->first_layer * layout.count + v->first_mip;
                const UINT last = (v->first_layer + v->layer_count - 1) * layout.count +
                    v->first_mip + v->mip_count - 1;
                if (osvgpu_array_span_make(&layout, layers, r->desc.allocation_bytes, first, &span) ||
                    osvgpu_array_span_make(&layout, layers, r->desc.allocation_bytes, last, &span))
                    return OSVGPU_DRAW_REJECTION();
                textures->views[stage][slot] = osvgpu_array_view(
                    v->first_layer, v->layer_count, v->first_mip, v->mip_count);
                if (rg32 && !scene) {
                    textures->views[stage][slot].format = OSVGPU_TEXTURE_RG32_HORIZONTAL_BLUR_VIEW;
                    rg32_blur = TRUE;
                } else {
                    array_sample = TRUE;
                    bgra_array |= srgb;
                }
            }
            if(r->allocation == target->allocation) {
                /* Only multi-level targets render into a separate backing.
                 * Keep the entire sampled view disjoint from the write mip. */
                const UINT levels = target->desc.flags >> OSVGPU_UMD_RESOURCE_MIP_SHIFT;
                if(r != target || levels <= 1 || !v->mip_count ||
                   v->first_mip >= levels || v->mip_count > levels - v->first_mip ||
                   (target_mip >= v->first_mip && target_mip - v->first_mip < v->mip_count))
                    return OSVGPU_DRAW_REJECTION();
            }
            BOOL buffer=(p->buffer_mask[slot/32]&(1u<<(slot%32)))!=0;
            if(buffer!=(r->desc.flags==OSVGPU_UMD_RESOURCE_BUFFER))return OSVGPU_DRAW_REJECTION();
            if(buffer){
                UINT element_bytes=osvgpu_buffer_format_bytes(v->format);
                UINT64 end=((UINT64)v->first_element+v->element_count)*element_bytes;
                if(!element_bytes || !v->element_count ||
                   end>r->desc.width || end>r->desc.allocation_bytes)return OSVGPU_DRAW_REJECTION();
                textures->views[stage][slot]=(struct osvgpu_buffer_view){
                    v->format,v->first_element,v->element_count};
            } else if (bc1 || bc3 || (r->desc.flags & OSVGPU_UMD_RESOURCE_TILED_BC)) {
                textures->views[stage][slot] = (struct osvgpu_buffer_view){
                    v->format, v->first_mip, v->mip_count};
            } else if (texture_1d) {
                textures->views[stage][slot] = (struct osvgpu_buffer_view){
                    OSVGPU_TEXTURE_RGBA32_1D_VIEW, 0, 1};
            } else if (cube) {
                textures->views[stage][slot] = (struct osvgpu_buffer_view){
                    v->format == DXGI_FORMAT_R8G8B8A8_UNORM ? OSVGPU_TEXTURE_RGBA8_CUBE_VIEW : OSVGPU_TEXTURE_FP16_CUBE_VIEW, v->first_mip, v->mip_count};
            } else if (!array) {
                struct osvgpu_buffer_view *view = &textures->views[stage][slot];
#if OSVGPU_INTERNAL_PLANE_VIEWS
                if (r->plane_storage && osvgpu_planar(r->format)) view->format = v->format;
#endif
                if (osvgpu_rgba8_is_srgb(v->format)) view->format = v->format;
#if OSVGPU_INTERNAL_D3D9_HAL
                if (osvgpu_opaque_view_of_shared(r, v->format)) view->format = v->format;
#endif
                if (r->desc.flags & OSVGPU_UMD_RESOURCE_TILED_MIPS) {
                    view->first = v->first_mip;
                    view->count = v->mip_count;
                }
            }
            if (r->resource_min_lod > (FLOAT)v->first_mip) {
                /* Only the admitted SM5 pixel sampling subset has no other
                 * SRV operations that would need their own clamp handling. */
                if (stage != 1 || !shader->dwords || shader->code[0] != 0x50u ||
                    !(r->desc.flags & OSVGPU_UMD_RESOURCE_TILED_MIPS) ||
                    !v->mip_count || r->resource_min_lod > (FLOAT)(v->first_mip + v->mip_count - 1))
                    return OSVGPU_DRAW_REJECTION();
                clamp_active = TRUE;
                const double relative = (double)r->resource_min_lod - v->first_mip;
                resource_min_lod = (UINT)(relative * 256.0 + 0.5);
                /* Require a unique SRV/sampler pairing even if rounding
                 * moves the resource clamp to zero. */
                if (!p->sampler_mask || (p->sampler_mask & (p->sampler_mask - 1)))
                    return OSVGPU_DRAW_REJECTION();
            }
            ++views;
            if (osvgpu_aniso_unorm8_view(r->desc.format, textures->views[stage][slot].format)) {
                if (!r->desc.flags)
                    ++pitch_unorm8_views;
                else if (r->desc.flags & OSVGPU_UMD_RESOURCE_TILED_MIPS)
                    ++mip_unorm8_views;
            }
            UINT index=osvgpu_draw_reference(resources,references,r);
            if(index==OSVGPU_DRAW_UNBOUND)return OSVGPU_DRAW_REJECTION();
            textures->allocations[stage][slot]=index;
        }
        if (clamp_active && views != 1)
            return OSVGPU_DRAW_REJECTION();
        BOOL scene_sampler = FALSE;
        for(UINT slot=0;slot<16;slot++){
            if(!(p->sampler_mask&(1u<<slot)))continue;
            *active=TRUE;
            const osvgpu_umd_sampler *sampler=device->samplers[stage][slot];
            if (rg32_blur) {
                if (!sampler || sampler->device != device ||
                    !osvgpu_rg32_horizontal_blur_sampler(&sampler->desc))
                    return OSVGPU_DRAW_REJECTION();
                textures->samplers[stage][slot] = (struct osvgpu_texture_sampler){
                    .address_u = 3, .address_v = 3, .address_w = 4,
                    .mip_filter = OSVGPU_SAMPLER_RG32_HORIZONTAL_BLUR,
                };
                continue;
            }
            if (sampler && (sampler->device != device || !sampler->packet_supported))
                return OSVGPU_DRAW_REJECTION();
            if (!sampler) sampler = &osvgpu_default_sampler;
            /* The anisotropic rules below describe a bound view. With none in
             * the stage, every sample reads a null header, so the filter
             * cannot matter. */
            if (!views && sampler->packet.mip_filter >= OSVGPU_SAMPLER_MIP_LINEAR_ANISO_16 &&
                sampler->packet.mip_filter <= OSVGPU_SAMPLER_ANISO_LAST) {
                textures->samplers[stage][slot] = osvgpu_default_sampler.packet;
                continue;
            }
            struct osvgpu_texture_sampler packet = sampler->packet;
            if (!osvgpu_draw_border(textures, &border_colors, &sampler->desc,
                                    &packet))
                return OSVGPU_DRAW_REJECTION();
            if (clamp_active) {
                if (packet.mip_filter != 1 && packet.mip_filter != 2)
                    return OSVGPU_DRAW_REJECTION();
                /* The resource clamp is applied after the sampler interval. */
                if (packet.min_lod < resource_min_lod)
                    packet.min_lod = resource_min_lod;
                if (packet.max_lod < packet.min_lod)
                    packet.max_lod = packet.min_lod;
            }
            if (packet.mip_filter == OSVGPU_SAMPLER_SCENE_SHADOW) {
                if (stage != 1 || slot != 5 || !scene_array || !shader->scene_pairs ||
                    !(p->srv_mask[0] & (1u << 5)) ||
                    !(shader->array_mask[0] & (1u << 5)))
                    return OSVGPU_DRAW_REJECTION();
                const osvgpu_umd_resource_desc *shadow = &device->shader_resources[1][5]->resource->desc;
                if (!osvgpu_scene_shadow_resource(shadow->format, shadow->width,
                    shadow->height, shadow->flags)) return OSVGPU_DRAW_REJECTION();
                textures->samplers[stage][slot] = packet;
                scene_sampler = TRUE;
                continue;
            }
            if (bgra_array && packet.mip_filter == OSVGPU_SAMPLER_MIP_LINEAR_ANISO_16) {
                packet.mip_filter = OSVGPU_SAMPLER_ANISO_LAST;
                if (!osvgpu_aniso_unrestricted_lod(&sampler->desc) ||
                    !osvgpu_aniso_16_wrap_sampler(&packet))
                    return OSVGPU_DRAW_REJECTION();
                textures->samplers[stage][slot] = packet;
                continue;
            }
            if (array_sample && (!osvgpu_array_sampler_supported(&packet) ||
                sampler->desc.MipLODBias != 0 || sampler->desc.MinLOD > 0 ||
                sampler->desc.MaxLOD < 15.99609375f))
                return OSVGPU_DRAW_REJECTION();
            if (bc1_aniso && packet.mip_filter == OSVGPU_SAMPLER_MIP_LINEAR_ANISO_16) {
                packet.mip_filter = OSVGPU_SAMPLER_ANISO_LAST;
                if (!osvgpu_aniso_unrestricted_lod(&sampler->desc) || !osvgpu_aniso_16_wrap_sampler(&packet))
                    return OSVGPU_DRAW_REJECTION();
            } else if (packet.mip_filter == OSVGPU_SAMPLER_MIP_LINEAR_ANISO_16) {
                if (stage != 1 || views != 1)
                    return OSVGPU_DRAW_REJECTION();
                if (mip_unorm8_views == 1 && device->adapter &&
                    (device->adapter->adapter_info.features & OSVGPU_UMD_FEATURE_TEXTURE_2D_ANISO) &&
                    osvgpu_aniso_unrestricted_lod(&sampler->desc))
                    packet.mip_filter = OSVGPU_SAMPLER_ANISO_LAST;
                else if (pitch_unorm8_views != 1)
                    return OSVGPU_DRAW_REJECTION();
            } else if (packet.mip_filter >= OSVGPU_SAMPLER_ANISO_BASE &&
                       (stage != 1 || views != 1 || pitch_unorm8_views + mip_unorm8_views != 1))
                return OSVGPU_DRAW_REJECTION();
            textures->samplers[stage][slot] = packet;
        }
        if (rg32_blur && !osvgpu_rg32_horizontal_blur_bindings(textures))
            return OSVGPU_DRAW_REJECTION();
        if (scene_array != scene_sampler ||
            (scene_sampler && !osvgpu_scene_sampler_bindings(textures)))
            return OSVGPU_DRAW_REJECTION();
    }
    return S_OK;
}

/* A bound cube can be described only to a miniport that stores FP16 cubes,
 * whose draw packet has a view for one (cards #335 and #360); otherwise the draw
 * is dropped here. An empty cube slot has nothing to describe: it leaves the SRV
 * mask like any empty slot, and its samples read the null header (card #293). */
static BOOL osvgpu_draw_bound_cube(const osvgpu_umd_device *device,
    const osvgpu_umd_shader *ps)
{
    if (device->adapter && (device->adapter->adapter_info.features &
                            OSVGPU_UMD_FEATURE_FP16_CUBE_STORAGE))
        return FALSE;
    for (UINT slot = 0; slot < 128; ++slot)
        if ((ps->cube_mask[slot / 32] & (1u << (slot % 32))) &&
            device->shader_resources[1][slot] &&
            device->shader_resources[1][slot]->format != DXGI_FORMAT_R8G8B8A8_UNORM)
            return TRUE;
    return FALSE;
}

static BOOL osvgpu_blend_packet(const osvgpu_umd_device *device, UINT target,
    struct osvgpu_draw_blend *out)
{
    const osvgpu_umd_blend *state=device->blend_state;
    struct osvgpu_draw_blend b={0};
    if (target >= D3D10_DDI_SIMULTANEOUS_RENDER_TARGET_COUNT) return FALSE;
    const D3D10_DDI_RENDER_TARGET_BLEND_DESC1 *rt = state ?
        &state->desc.RenderTarget[state->desc.IndependentBlendEnable ? target : 0] : NULL;
    b.write_mask = rt ? rt->RenderTargetWriteMask : 15;
    if (state && state->desc.AlphaToCoverageEnable) {
        const osvgpu_umd_rtv *view = device->render_targets[0];
        if (!device->adapter || device->render_target_count != 1 || !view || !view->resource ||
            (osvgpu_color_samples(view->resource->desc.flags) > 1 ?
             !(device->adapter->adapter_info.features3 & OSVGPU_UMD_FEATURE3_ALPHA_COVERAGE_4X) :
             !(device->adapter->adapter_info.features & OSVGPU_UMD_FEATURE_ALPHA_COVERAGE_1X)) ||
            (device->raster_state && device->raster_state->desc.FillMode != D3D10_DDI_FILL_SOLID) ||
            !OSVGPU_ESCAPE_FORMAT_IS_RGBA8(view->format) ||
            (device->topology != D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST &&
             device->topology != D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP))
            return FALSE;
    }
    if (rt && rt->BlendEnable) {
        b.enable=1;b.color_op=rt->BlendOp;
        b.color_src=rt->SrcBlend;b.color_dst=rt->DestBlend;
        b.alpha_op=rt->BlendOpAlpha;
        b.alpha_src=rt->SrcBlendAlpha;b.alpha_dst=rt->DestBlendAlpha;
        for(UINT i=0;i<4;i++) {
            FLOAT factor=device->blend_factor[i];
            if(factor!=factor)return FALSE;
            factor=!(factor>0.0f)?0.0f:factor>1.0f?1.0f:factor;
            memcpy(&b.constant[i],&factor,4);
        }
    }
    if(!osvgpu_blend_valid(&b))return FALSE;
    if(osvgpu_blend_second_source(&b) && device->render_target_count>1)return FALSE;
    *out=b;return TRUE;
}
/* The SM4 shaders below move one float4 unchanged from VB0 to stream 0.
 * For these instructions SO can use an ordered buffer-region copy. Check
 * every instruction, including the vertex order emitted by the GS. */
static BOOL osvgpu_identity_shader(const osvgpu_umd_shader *shader,
    const UINT *tokens, UINT words)
{
    if (!shader || shader->dwords < 2) return FALSE;
    const UINT *body = shader->code + 2;
    UINT size = shader->dwords - 2;
    if (size && *body == 0x0100086a) { ++body; --size; } /* refactoringAllowed */
    if (shader->stage == OSVGPU_SHADER_GEOMETRY && size == words + 1 &&
        body[size-2] == 0x01000009 && body[size-1] == 0x0100003e) /* cut; ret */
        return !memcmp(body, tokens, (words-1) * sizeof(UINT));
    return size == words && !memcmp(body, tokens, words * sizeof(UINT));
}

static BOOL osvgpu_position_capture(const osvgpu_umd_device *device)
{
    static const UINT vertex[] = {
        0x0300005f,0x001010f2,0, 0x04000067,0x001020f2,0,1,
        0x05000036,0x001020f2,0,0x00101e46,0, 0x0100003e
    };
    static const UINT geometry[] = {
        0x05000061,0x002010f2,3,0,1, 0x0100185d,0x0100285c,
        0x04000067,0x001020f2,0,1, 0x0200005e,3,
        0x06000036,0x001020f2,0,0x00201e46,0,0,0x01000013,
        0x06000036,0x001020f2,0,0x00201e46,1,0,0x01000013,
        0x06000036,0x001020f2,0,0x00201e46,2,0,0x01000013,
        0x0100003e
    };
    const osvgpu_umd_shader *gs = device->shaders[OSVGPU_SHADER_GEOMETRY];
    const osvgpu_umd_layout *layout = device->input_layout;
    return gs && gs->so_count == 1 && gs->so_stride[0] == 16 &&
        gs->so_entries[0].RegisterIndex == 0 && gs->so_entries[0].RegisterMask == 15 &&
        gs->so_entries[0].OutputSlot == 0 && layout && layout->count == 1 &&
        layout->elements[0].InputSlot == 0 && layout->elements[0].InputRegister == 0 &&
        layout->elements[0].AlignedByteOffset == 0 &&
        layout->elements[0].InputSlotClass == D3D10_DDI_INPUT_PER_VERTEX_DATA &&
        layout->elements[0].Format == DXGI_FORMAT_R32G32B32A32_FLOAT &&
        device->vertex_strides[0] == 16 && device->vertex_buffers[0] &&
        device->stream_outputs[0] && device->stream_outputs[0] != device->vertex_buffers[0] &&
        !device->stream_outputs[1] && !device->stream_outputs[2] && !device->stream_outputs[3] &&
        device->topology == D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST &&
        osvgpu_identity_shader(device->shaders[OSVGPU_SHADER_VERTEX], vertex, ARRAYSIZE(vertex)) &&
        osvgpu_identity_shader(gs, geometry, ARRAYSIZE(geometry));
}

static BOOL osvgpu_direct_triangle_link(const osvgpu_umd_device *device,
    const osvgpu_umd_shader *gs)
{
    const osvgpu_umd_shader *vs = device->shaders[OSVGPU_SHADER_VERTEX];
    if (!gs->triangle_passthrough || gs->so_count || !vs ||
        device->topology != D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST ||
        vs->signatures.NumOutputSignatureEntries != gs->signatures.NumInputSignatureEntries)
        return FALSE;
    for (UINT i = 0; i < vs->signatures.NumOutputSignatureEntries; ++i) {
        const D3D10DDIARG_SIGNATURE_ENTRY *out = &vs->signatures.pOutputSignature[i];
        const D3D10DDIARG_SIGNATURE_ENTRY *in = &gs->signatures.pInputSignature[i];
        if (in->Register != out->Register || in->Mask != out->Mask || in->SystemValue != out->SystemValue)
            return FALSE;
    }
    return TRUE;
}

/* VS-only SO is captured before the raster half of the same draw. */
static BOOL osvgpu_vertex_only_so(const osvgpu_umd_device *device)
{
    const osvgpu_umd_shader *gs = device->shaders[OSVGPU_SHADER_GEOMETRY];
    return OSVGPU_INTERNAL_STREAM_OUTPUT && gs && gs->so_count && !gs->dwords;
}

static BOOL osvgpu_draw_profile(osvgpu_umd_device *device)
{
    for (UINT i=0;i<4;++i) if (device->stream_outputs[i]) {
        if (osvgpu_vertex_only_so(device) || osvgpu_position_capture(device)) break;
        return FALSE;
    }
    const osvgpu_umd_raster *raster=device->raster_state;
    /* Raster defaults are solid,
     * clockwise-front, back-face cull, depth clip on, and no bias/scissor. */
    if(raster && ((raster->desc.FillMode!=D3D10_DDI_FILL_SOLID &&
                   raster->desc.FillMode!=D3D10_DDI_FILL_WIREFRAME) ||
        raster->desc.CullMode<D3D10_DDI_CULL_NONE || raster->desc.CullMode>D3D10_DDI_CULL_BACK ||
        !osvgpu_finite(raster->desc.DepthBiasClamp) ||
        !osvgpu_finite(raster->desc.SlopeScaledDepthBias)))return FALSE;
    if(raster && raster->desc.FillMode==D3D10_DDI_FILL_WIREFRAME &&
        device->topology>=D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST &&
        (raster->desc.MultisampleEnable || raster->desc.AntialiasedLineEnable))return FALSE;
    struct osvgpu_draw_blend blend;
    return osvgpu_blend_packet(device,0,&blend);
}
/* Convert a viewport edge to an exclusive pixel-center boundary. Clamp
 * before converting so offscreen and fractional viewports stay bounded. */
static LONG osvgpu_viewport_pixel_edge(double edge, UINT extent)
{
    const double center = edge - 0.5;
    if (center <= 0) return 0;
    if (center >= extent) return (LONG)extent;
    const LONG integer = (LONG)center;
    return integer + (center > integer);
}

static BOOL osvgpu_draw_viewport_slot(const osvgpu_umd_device *device,
    UINT slot, UINT width, UINT height, struct osvgpu_draw_viewport *out)
{
    const D3D10_DDI_VIEWPORT *vp = &device->viewports[slot];
    const osvgpu_umd_raster *raster = device->raster_state;
    if (!vp->Width || !vp->Height)
        return FALSE;
    FLOAT scale[3] = {vp->Width * 0.5f, -vp->Height * 0.5f, vp->MaxDepth - vp->MinDepth};
    FLOAT offset[3] = {vp->TopLeftX + scale[0], vp->TopLeftY - scale[1], vp->MinDepth};
    memcpy(out->scale, scale, sizeof(scale));
    memcpy(out->offset, offset, sizeof(offset));
    memcpy(&out->depth_min, &vp->MinDepth, sizeof(vp->MinDepth));
    memcpy(&out->depth_max, &vp->MaxDepth, sizeof(vp->MaxDepth));
    int32_t *r = out->scissor;
    r[0] = osvgpu_viewport_pixel_edge(vp->TopLeftX, width);
    r[1] = osvgpu_viewport_pixel_edge(vp->TopLeftY, height);
    r[2] = osvgpu_viewport_pixel_edge((double)vp->TopLeftX + vp->Width, width);
    r[3] = osvgpu_viewport_pixel_edge((double)vp->TopLeftY + vp->Height, height);
    if (raster && raster->desc.ScissorEnable) {
        if (slot >= device->scissor_count)
            return FALSE;
        const D3D10_DDI_RECT *clip = &device->scissors[slot];
        r[0] = max(r[0], clip->left);
        r[1] = max(r[1], clip->top);
        r[2] = min(r[2], clip->right);
        r[3] = min(r[3], clip->bottom);
    }
    return r[2] > r[0] && r[3] > r[1];
}

static BOOL osvgpu_shader_selects_viewport(const osvgpu_umd_shader *shader)
{
    if (!shader)
        return FALSE;
    for (UINT i = 0; i < shader->signatures.NumOutputSignatureEntries; ++i)
        if (shader->signatures.pOutputSignature[i].SystemValue == 5u)
            return TRUE;
    return FALSE;
}

#if OSVGPU_INTERNAL_GEOMETRY_DRAW
static BOOL osvgpu_full_signature(const D3D10DDIARG_SIGNATURE_ENTRY *entry,
    UINT count, UINT system_value)
{
    return count == 1 && entry && entry->SystemValue == system_value &&
        entry->Register == 0 && entry->Mask == 15;
}

static BOOL osvgpu_shader_resource_free(const osvgpu_umd_shader *shader)
{
    const struct osvgpu_compiled_program *p = &shader->program;
    return !p->local_bytes && !p->cb_mask && !p->sampler_mask &&
        !(p->srv_mask[0] | p->srv_mask[1] | p->srv_mask[2] | p->srv_mask[3]);
}

static BOOL osvgpu_geometry_output_signature(const D3D10DDIARG_STAGE_IO_SIGNATURES *io)
{
    if (osvgpu_full_signature(io->pOutputSignature, io->NumOutputSignatureEntries, 1))
        return TRUE;
    return io->NumOutputSignatureEntries == 2 &&
        osvgpu_full_signature(io->pOutputSignature, 1, 1) &&
        io->pOutputSignature[1].SystemValue == 5u &&
        io->pOutputSignature[1].Register == 1 && io->pOutputSignature[1].Mask == 1;
}

static BOOL osvgpu_geometry_linkage(const osvgpu_umd_shader *vs,
    const osvgpu_umd_shader *gs, const osvgpu_umd_shader *ps)
{
    const D3D10DDIARG_STAGE_IO_SIGNATURES *v = &vs->signatures;
    const D3D10DDIARG_STAGE_IO_SIGNATURES *g = &gs->signatures;
    const D3D10DDIARG_STAGE_IO_SIGNATURES *p = &ps->signatures;
    const uint32_t *sph = gs->program.sph;

    /* C797 SPHV4T1: VTG v4, GS, stream zero, one thread per primitive,
     * triangle strip of at most three vertices, position in and out. */
#ifdef OSVGPU_TEST_INLINE_GEOMETRY_PROGRAMS
    if (!vs->driver_owned_program || !gs->driver_owned_program || !ps->driver_owned_program)
        return FALSE;
#endif
    return SUCCEEDED(gs->native_status) && gs->program_resource.allocated &&
        osvgpu_shader_resource_free(vs) && osvgpu_shader_resource_free(gs) &&
        osvgpu_shader_resource_free(ps) &&
        osvgpu_full_signature(v->pOutputSignature, v->NumOutputSignatureEntries, 1) &&
        osvgpu_full_signature(g->pInputSignature, g->NumInputSignatureEntries, 1) &&
        osvgpu_geometry_output_signature(g) &&
        !p->NumInputSignatureEntries &&
        osvgpu_full_signature(p->pOutputSignature, p->NumOutputSignatureEntries, 0) &&
        (sph[0] & 0xf0003fffu) == 0x10001081u &&
        (sph[2] >> 24) == 1u && ((sph[3] >> 24) & 15u) == 7u &&
        (sph[4] & 0xfffu) == 3u &&
        (sph[5] >> 28) == 15u && ((sph[13] >> 12) & 15u) == 15u;
}
#endif

typedef HRESULT (*osvgpu_encode_prepared_draw_fn)(void *, struct osvgpu_wddm_draw *,
    osvgpu_umd_resource *const *, UINT);

#if OSVGPU_INTERNAL_D3D11_DDI
#include "../osvgpu_tessellation_draw.h"
/* The shader's owned token stream passed osvgpu_shader_validate_framing. */
static UINT osvgpu_tessellation_declaration(const osvgpu_umd_shader *shader, UINT declaration)
{
    UINT points = 0;
    for (UINT i = 2; i < shader->dwords;) {
        const UINT token = shader->code[i];
        const UINT opcode = token & 0x7ffu;
        const UINT length = opcode == 53u ? shader->code[i + 1] : (token >> 24) & 0x7fu;
        if (opcode == declaration) {
            if (points || length != 1 || (token & 0x80000000u))
                return 0;
            points = (token >> 11) & 0xffu;
            if (!points || points > 32)
                return 0;
        }
        i += length;
    }
    return points;
}
#endif

static BOOL osvgpu_has_sample_query(const osvgpu_umd_device *device)
{
    for (const osvgpu_umd_event_query *q = device->active_queries; q; q = q->next)
        if (!q->failed && osvgpu_query_counts_samples(q->type)) return TRUE;
    return FALSE;
}

static void osvgpu_wrap_counted_draw(osvgpu_umd_device *device, UINT *bytes, UINT *refs)
{
    const struct osvgpu_wddm_counted_draw header = {
        .magic = OSVGPU_WDDM_COMMAND_MAGIC, .version = OSVGPU_WDDM_COMMAND_VERSION,
        .size = *bytes + sizeof(header), .operation = OSVGPU_WDDM_COMMAND_COUNTED_DRAW,
    };
    memmove((BYTE *)device->command_buffer + sizeof(header), device->command_buffer, *bytes);
    memcpy(device->command_buffer, &header, sizeof(header));
    *bytes = header.size;
    D3DDDI_ALLOCATIONLIST *report_ref = &device->allocation_list[(*refs)++];
    memset(report_ref, 0, sizeof(*report_ref));
    report_ref->hAllocation = device->query_report->allocation;
    report_ref->WriteOperation = TRUE;
    ((volatile struct osvgpu_sample_report *)device->query_report->pixels)->samples = UINT64_MAX;
    MemoryBarrier();
}

static UINT osvgpu_query_primitive_count(UINT topology, UINT vertices)
{
    switch (topology) {
    case D3D10_DDI_PRIMITIVE_TOPOLOGY_POINTLIST: return vertices;
    case D3D10_DDI_PRIMITIVE_TOPOLOGY_LINELIST: return vertices / 2;
    case D3D10_DDI_PRIMITIVE_TOPOLOGY_LINESTRIP: return vertices > 1 ? vertices - 1 : 0;
    case D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST: return vertices / 3;
    case D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP: return vertices > 2 ? vertices - 2 : 0;
    default: return 0;
    }
}

static HRESULT osvgpu_record_query_draw(osvgpu_umd_device *device,
    const struct osvgpu_wddm_draw *draw, BOOL counted, BOOL geometry, HRESULT status)
{
    struct osvgpu_sample_report report = {0};
    if (counted && SUCCEEDED(status)) {
        status = osvgpu_read_query_report(device, &report, sizeof(report));
        if (SUCCEEDED(status) && report.samples == UINT64_MAX) status = E_FAIL;
    }
    const UINT64 vertices = (UINT64)draw->count * draw->instances;
    const UINT64 primitives = (UINT64)osvgpu_query_primitive_count(draw->topology, draw->count) *
        draw->instances;
    for (osvgpu_umd_event_query *q = device->active_queries; q; q = q->next) {
        if (counted && osvgpu_query_counts_samples(q->type)) {
            if (FAILED(status)) q->failed = TRUE;
            else if (!q->failed) q->samples += report.samples;
        } else if (SUCCEEDED(status) && osvgpu_query_is_pipeline(q->type)) {
            q->pipeline.IAVertices += vertices;
            q->pipeline.IAPrimitives += primitives;
            q->pipeline.VSInvocations += vertices; /* Assumes no vertex reuse. */
            if (geometry) {
                q->pipeline.GSInvocations += primitives;
                q->pipeline.GSPrimitives += primitives; /* Admitted one-to-one GS. */
            }
            q->pipeline.CInvocations += primitives;
            q->pipeline.CPrimitives += primitives; /* Assumes no clipping or culling. */
        }
    }
    return status;
}

static HRESULT osvgpu_prepare_draw(osvgpu_umd_device *device,UINT count,UINT first,
    BOOL indexed,INT base_vertex,UINT instances,UINT first_instance,
    osvgpu_encode_prepared_draw_fn encode, void *opaque)
{
    if (device->predicate_skip) return S_OK;
    device->refusal_line = 0;
    device->refusal_reason = NULL;
#if OSVGPU_INTERNAL_D3D11_DDI
    const UINT patch_points = osvgpu_patch_points(device->topology);
    const osvgpu_umd_shader *hull = device->shaders[OSVGPU_UMD_STAGE_HULL];
    const osvgpu_umd_shader *domain = device->shaders[OSVGPU_UMD_STAGE_DOMAIN];
    if (patch_points || hull || domain) {
        enum { INPUT_CONTROL_POINT_COUNT = 0x93, OUTPUT_CONTROL_POINT_COUNT = 0x94,
            TESS_DOMAIN = 0x95 };
        if (!patch_points)
            return OSVGPU_DRAW_REJECTION_BECAUSE("tessellation requires patch topology");
        if (!hull || !domain)
            return OSVGPU_DRAW_REJECTION_BECAUSE("patch draw requires both hull and domain shaders");
        const UINT output_points = osvgpu_tessellation_declaration(hull, OUTPUT_CONTROL_POINT_COUNT);
        if (osvgpu_tessellation_declaration(hull, INPUT_CONTROL_POINT_COUNT) != patch_points ||
            !output_points ||
            osvgpu_tessellation_declaration(domain, INPUT_CONTROL_POINT_COUNT) != output_points)
            return OSVGPU_DRAW_REJECTION_BECAUSE("tessellation control-point declarations must match the patch and stage linkage");
        const UINT hs_domain = osvgpu_tessellation_declaration(hull, TESS_DOMAIN);
        if (!hs_domain || hs_domain > 3 ||
            osvgpu_tessellation_declaration(domain, TESS_DOMAIN) != hs_domain)
            return OSVGPU_DRAW_REJECTION_BECAUSE("tessellation domain declarations must match");
        count -= count % patch_points;
        if (!count) return S_OK;
#ifdef OSVGPU_TEST_PRIVATE_TESSELLATION
        if (!encode || indexed || instances != 1 || first_instance)
#endif
        {
            osvgpu_note_refusal(device, __LINE__, "tessellation submission unavailable");
            return device->fl11_trial_device ? E_NOTIMPL : DXGI_ERROR_UNSUPPORTED;
        }
    }
#endif
    if (device->stream_outputs[0] && !osvgpu_vertex_only_so(device)) {
        if (encode || indexed || instances != 1 || first_instance || first || count != 3 ||
            !osvgpu_position_capture(device)) return OSVGPU_DRAW_REJECTION();
        osvgpu_umd_resource *src = device->vertex_buffers[0], *dst = device->stream_outputs[0];
        const UINT bytes = 3 * 16;
        const UINT left = device->vertex_offsets[0];
        if (left > src->desc.width || bytes > src->desc.width - left)
            return OSVGPU_DRAW_REJECTION();
        const BOOL written = dst->so_end <= dst->desc.width && bytes <= dst->desc.width - dst->so_end;
        if (written) {
            D3D10_DDI_BOX box = {left, 0, 0, left + bytes, 1, 1};
            HRESULT copied = osvgpu_copy_region_now(device, dst, 0, dst->so_end, 0, 0, src, 0, &box);
            if (FAILED(copied)) return copied;
            dst->so_end += bytes;
            dst->so_vertices += 3;
        }
        osvgpu_record_so_counts(device, 1, written);
        if (!device->render_target_count && !device->depth_view) return S_OK;
    }
    if (device->depth_4x_bind_rejected) return OSVGPU_DRAW_REJECTION();
    const osvgpu_umd_rtv *view = device->render_target_count ? device->render_targets[0] : NULL;
    const osvgpu_umd_resource *selected_depth = device->depth_view ? device->depth_view->resource : NULL;
    const UINT samples = view && view->resource ? osvgpu_color_samples(view->resource->desc.flags) :
        selected_depth ? osvgpu_depth_samples(selected_depth->desc.flags) : 1;
    const BOOL msaa = samples > 1;
    const UINT full_mask = (1u << samples) - 1u;
    const UINT active_samples = device->sample_mask & full_mask;
    if (!active_samples) return S_OK;
    if (msaa && (device->render_target_count > 1 ||
        (device->raster_state && device->raster_state->desc.FillMode != D3D10_DDI_FILL_SOLID) ||
        (device->topology != D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST &&
         device->topology != D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP)))
        return OSVGPU_DRAW_REJECTION();
    struct osvgpu_wddm_draw command;
    osvgpu_umd_resource *resources[OSVGPU_DRAW_MAX_ALLOCATIONS];
    osvgpu_umd_shader *vs=device->shaders[1],*ps=device->shaders[0];
    osvgpu_umd_layout *layout=device->input_layout;
    osvgpu_umd_resource *target;
    UINT references=0;
    HRESULT status;
    if(!device->context_created) return OSVGPU_DRAW_REJECTION();
    if(!osvgpu_draw_profile(device)) return OSVGPU_DRAW_REJECTION();
    /* A null PS produces no color output. Keep the runtime's RTV binding
     * intact and submit just the single-sample depth/stencil work. */
    const BOOL null_ps_with_rtv = !ps && device->render_target_count == 1 && device->depth_view;
    if (null_ps_with_rtv) {
        if (device->blend_state && device->blend_state->desc.AlphaToCoverageEnable)
            return OSVGPU_DRAW_REJECTION();
        const osvgpu_umd_resource *color = view ? view->resource : NULL;
        const osvgpu_umd_resource *depth = device->depth_view->resource;
        if (msaa || !color || !color->allocated || color->device != device || !depth ||
            view->layer || !osvgpu_color_texel_bytes(color->desc.format) ||
            max(1u, color->desc.width >> view->mip) != depth->desc.width ||
            max(1u, color->desc.height >> view->mip) != depth->desc.height)
            return OSVGPU_DRAW_REJECTION();
    }
    const BOOL depth_only = device->depth_view &&
        (!device->render_target_count || null_ps_with_rtv);
    const BOOL mrt = device->render_target_count > 1;
    if(device->render_target_count > OSVGPU_DRAW_COLOR_TARGETS)
        return OSVGPU_DRAW_REJECTION();
    if(!depth_only && (!device->render_target_count || !device->render_targets[0]))
        return OSVGPU_DRAW_REJECTION();
    if(!vs || (!ps && !depth_only))
        return OSVGPU_DRAW_REJECTION();
    osvgpu_umd_shader *gs = device->shaders[OSVGPU_SHADER_GEOMETRY];
    /* The capture check proved this shader emits the original triangle in
     * order. Rasterize the VS output directly on the default miniport. */
    if (device->stream_outputs[0]) gs = NULL;
#if OSVGPU_INTERNAL_STREAM_OUTPUT
    if (osvgpu_vertex_only_so(device)) gs = NULL;
#endif
    if (gs && osvgpu_direct_triangle_link(device, gs)) gs = NULL;
    if (gs) {
#if OSVGPU_INTERNAL_GEOMETRY_DRAW
        const osvgpu_umd_raster *raster = device->raster_state;
        const D3D10DDIARG_INPUT_ELEMENT_DESC *position = layout && layout->count == 1 ?
            &layout->elements[0] : NULL;
        struct osvgpu_draw_blend blend;
        if (!device->qualify_geometry_draw || device->render_target_count != 1 ||
            device->depth_view || !ps || indexed || instances != 1 || first_instance ||
            first || count != 3 || !position || position->InputRegister || position->InputSlot ||
            position->AlignedByteOffset || position->Format != DXGI_FORMAT_R32G32B32A32_FLOAT ||
            position->InputSlotClass != D3D10_DDI_INPUT_PER_VERTEX_DATA ||
            position->InstanceDataStepRate || !device->vertex_buffers[0] ||
            device->vertex_offsets[0] || device->vertex_strides[0] != 16 ||
            device->topology != D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST ||
            (raster && raster->desc.FillMode != D3D10_DDI_FILL_SOLID) ||
            (device->blend_state && device->blend_state->desc.AlphaToCoverageEnable) ||
            !osvgpu_blend_packet(device, 0, &blend) || blend.enable || blend.write_mask != 15 ||
            !osvgpu_geometry_linkage(vs, gs, ps))
            return OSVGPU_DRAW_REJECTION();
#else
        return OSVGPU_DRAW_REJECTION();
#endif
    }
    if(FAILED(vs->native_status) || (ps && FAILED(ps->native_status)))
        return OSVGPU_DRAW_REJECTION_BECAUSE("a bound shader did not compile");
    if(vs->program.local_bytes || (ps && ps->program.local_bytes))
        return OSVGPU_DRAW_REJECTION();
    if(!vs->program_resource.allocated || (ps && !ps->program_resource.allocated))
        return OSVGPU_DRAW_REJECTION_BECAUSE("a bound shader has no uploaded program");
    if (ps && osvgpu_draw_bound_cube(device, ps)) {
        return OSVGPU_DRAW_REJECTION_BECAUSE("the pixel shader samples a bound cube texture");
    }
    target=depth_only?device->depth_view->resource:device->render_targets[0]->resource;
    if(!target || !target->allocated || target->device!=device ||
        (depth_only ? !osvgpu_depth_sample_bytes(target->desc.format) :
#if OSVGPU_INTERNAL_PLANE_VIEWS
         !target->plane_storage &&
#endif
         !osvgpu_color_texel_bytes(target->desc.format)))
        return OSVGPU_DRAW_REJECTION();
    UINT target_slice = 0;
    if (target->desc.flags & OSVGPU_UMD_RESOURCE_TILED_ARRAY) {
        struct osvgpu_array_span span;
        if ((!indexed && (!device->adapter || !(device->adapter->adapter_info.features &
                OSVGPU_UMD_FEATURE_RG32_VERTICAL_BLUR))) || depth_only || mrt || gs ||
            osvgpu_rg32_render_slice(&target->desc, view->layer + 1, &span))
            return OSVGPU_DRAW_REJECTION();
        target_slice = view->layer + 1;
    }
    if (gs && (target->desc.flags ||
        device->render_targets[0]->format != DXGI_FORMAT_R8G8B8A8_UNORM))
        return OSVGPU_DRAW_REJECTION();
    const UINT target_mip = depth_only ? 0 : device->render_targets[0]->mip;
    UINT width = max(1u,target->desc.width >> target_mip);
    UINT height = max(1u,target->desc.height >> target_mip);
#if OSVGPU_INTERNAL_PLANE_VIEWS
    if (!depth_only && target->plane_storage) {
        struct osvgpu_plane_span plane;
        if (mrt || device->depth_view || !osvgpu_plane_span(target->format, view->format,
            target->desc.width, target->desc.height, &plane)) return OSVGPU_DRAW_REJECTION();
        width = plane.width;
        height = plane.height;
    }
#endif
    if(!device->viewport_count)return S_OK;
    const BOOL multiple_viewports = osvgpu_shader_selects_viewport(gs ? gs : vs);
    if (multiple_viewports) {
#if OSVGPU_INTERNAL_D3D11_DDI
        if (!device->d3d11_viewport_draws || indexed || mrt || msaa || depth_only ||
            target_slice || osvgpu_umd_mip_count(target->desc.flags) > 1 || encode)
            return OSVGPU_DRAW_REJECTION_BECAUSE("viewport-array draw shape unavailable");
#else
        return OSVGPU_DRAW_REJECTION_BECAUSE("viewport-array draw needs D3D11 DDI");
#endif
    }
    status=osvgpu_submit_pending_render(device);if(FAILED(status))return status;
    memset(&command,0,sizeof(command));
    if(!osvgpu_blend_packet(device,0,&command.blend))return OSVGPU_DRAW_REJECTION();
    if (device->blend_state && device->blend_state->desc.AlphaToCoverageEnable)
        command.flags |= OSVGPU_DRAW_ALPHA_COVERAGE;
    command.magic=OSVGPU_WDDM_COMMAND_MAGIC;command.version=OSVGPU_WDDM_COMMAND_VERSION;
    command.size=sizeof(command);command.operation=OSVGPU_WDDM_COMMAND_DRAW;
    command.flags |= target_slice << OSVGPU_DRAW_RT_LAYER_SHIFT;
    if (msaa && active_samples != full_mask)
        command.flags |= active_samples << (samples == 8 ?
            OSVGPU_DRAW_SAMPLE_MASK_8X_SHIFT : OSVGPU_DRAW_SAMPLE_MASK_SHIFT);
    const BOOL mip_backing = !depth_only &&
        osvgpu_umd_mip_count(target->desc.flags) > 1;
    osvgpu_umd_resource *backing = NULL;
    if (mrt && mip_backing) return OSVGPU_DRAW_REJECTION();
    if (mip_backing) {
        status = osvgpu_get_tiled_render_backing(target, target_mip, &backing);
        if (FAILED(status)) return status;
    }
    command.target=osvgpu_draw_reference(resources,&references,backing ? backing : target);
    command.vs=osvgpu_draw_reference(resources,&references,&vs->program_resource);
    command.ps=ps?osvgpu_draw_reference(resources,&references,&ps->program_resource):
                  OSVGPU_DRAW_UNBOUND;
    if(depth_only){
        memset(&command.blend,0,sizeof(command.blend));
        command.flags|=OSVGPU_DRAW_DEPTH_ONLY;
    }
    static const D3D10_DDI_DEPTH_STENCIL_DESC default_depth={
        .DepthEnable=TRUE,
        .DepthWriteMask=D3D10_DDI_DEPTH_WRITE_MASK_ALL,
        .DepthFunc=D3D10_DDI_COMPARISON_LESS,
    };
    const D3D10_DDI_DEPTH_STENCIL_DESC *depth=device->depth_state ?
        &device->depth_state->desc : &default_depth;
    /* Missing depth or stencil components always pass their respective tests. */
    osvgpu_umd_resource *zs=device->depth_view?device->depth_view->resource:NULL;
    if(device->depth_view && !zs && (depth->DepthEnable || depth->StencilEnable))
        return OSVGPU_DRAW_REJECTION();
    const BOOL stencil_enabled=zs && depth->StencilEnable &&
        osvgpu_depth_has_stencil(zs->desc.format);
    if (msaa && device->depth_view &&
        (!zs || !zs->allocated || zs->device != device ||
         osvgpu_depth_samples(zs->desc.flags) != samples ||
         (zs->desc.format != DXGI_FORMAT_D24_UNORM_S8_UINT &&
          !(osvgpu_extended_msaa_capable(device) && zs->desc.format == DXGI_FORMAT_D32_FLOAT)) ||
         zs->desc.width != width || zs->desc.height != height))
        return OSVGPU_DRAW_REJECTION();
    if(zs && (depth->DepthEnable || stencil_enabled)){
        if(!zs->allocated || zs->device!=device ||
           zs->desc.flags != (samples == 8 ? OSVGPU_UMD_RESOURCE_DEPTH_8X :
               msaa ? OSVGPU_UMD_RESOURCE_DEPTH_4X : OSVGPU_UMD_RESOURCE_DEPTH) ||
           zs->desc.width!=width || zs->desc.height!=height ||
           (depth->DepthEnable && (depth->DepthFunc<1 || depth->DepthFunc>8 ||
                                   depth->DepthWriteMask>1)))
            return OSVGPU_DRAW_REJECTION();
        UINT ref=osvgpu_draw_reference(resources,&references,zs);
        if(ref==OSVGPU_DRAW_UNBOUND)return OSVGPU_DRAW_REJECTION();
        command.depth_control=ref+1;
        if(depth->DepthEnable){
            command.depth_control|=(UINT)depth->DepthFunc<<OSVGPU_DRAW_DEPTH_COMPARE_SHIFT;
            if(depth->DepthWriteMask)command.depth_control|=OSVGPU_DRAW_DEPTH_WRITE;
        }
        if(stencil_enabled){
            const D3D10_DDI_DEPTH_STENCILOP_DESC faces[]={depth->FrontFace,depth->BackFace};
            struct osvgpu_stencil_face *out[]={&command.stencil.front,&command.stencil.back};
            for(UINT i=0;i<2;++i){
                const D3D10_DDI_DEPTH_STENCILOP_DESC *face=&faces[i];
                if(face->StencilFailOp<1 || face->StencilFailOp>8 ||
                   face->StencilDepthFailOp<1 || face->StencilDepthFailOp>8 ||
                   face->StencilPassOp<1 || face->StencilPassOp>8 ||
                   face->StencilFunc<1 || face->StencilFunc>8)return OSVGPU_DRAW_REJECTION();
                *out[i]=(struct osvgpu_stencil_face){face->StencilFailOp,
                    face->StencilDepthFailOp,face->StencilPassOp,face->StencilFunc};
            }
            command.depth_control|=OSVGPU_DRAW_STENCIL_ENABLE;
            command.stencil.reference=(UINT8)device->stencil_ref;
            command.stencil.read_mask=depth->StencilReadMask;
            command.stencil.write_mask=depth->StencilWriteMask;
        }
    }
    if(depth_only && !command.depth_control)return S_OK;
    command.vs_bytes=vs->program.code_bytes;command.vs_gprs=vs->program.gprs;
    if(ps){
        command.ps_bytes=ps->program.code_bytes;
        command.ps_gprs=ps->program.gprs;
    }
    command.width=width;command.height=height;
    command.pitch=target->desc.pitch;
    command.format=depth_only ? target->desc.format : device->render_targets[0]->format;
    const osvgpu_umd_raster *raster=device->raster_state;
    UINT cull=raster?raster->desc.CullMode:D3D10_DDI_CULL_BACK;
    if(cull==D3D10_DDI_CULL_FRONT)command.flags|=OSVGPU_DRAW_CULL_FRONT;
    if(cull==D3D10_DDI_CULL_BACK)command.flags|=OSVGPU_DRAW_CULL_BACK;
    if(raster && !raster->desc.DepthClipEnable)command.flags|=OSVGPU_DRAW_NO_DEPTH_CLIP;
    if(raster && raster->desc.FrontCounterClockwise)command.flags|=OSVGPU_DRAW_FRONT_CCW;
    if(raster && raster->desc.FillMode==D3D10_DDI_FILL_WIREFRAME)command.flags|=OSVGPU_DRAW_WIREFRAME;
    if(raster){
        const FLOAT bias=(FLOAT)raster->desc.DepthBias;
        memcpy(&command.depth_bias,&bias,sizeof(bias));
        memcpy(&command.slope_scaled_depth_bias,&raster->desc.SlopeScaledDepthBias,sizeof(FLOAT));
        memcpy(&command.depth_bias_clamp,&raster->desc.DepthBiasClamp,sizeof(FLOAT));
    }
    command.topology=device->topology;command.first=first;command.count=count;command.instances=instances;command.first_instance=first_instance;
    if(raster && raster->desc.AntialiasedLineEnable && !raster->desc.MultisampleEnable &&
        command.blend.enable &&
        (command.topology==D3D10_DDI_PRIMITIVE_TOPOLOGY_LINELIST ||
         command.topology==D3D10_DDI_PRIMITIVE_TOPOLOGY_LINESTRIP))
        command.flags|=OSVGPU_DRAW_SMOOTH_LINE;
    if(!indexed && (UINT64)first+count-1>UINT_MAX)return OSVGPU_DRAW_REJECTION();
    if(layout){
        command.attribute_count=layout->count;
        for(UINT i=0;i<layout->count;i++){
            const D3D10DDIARG_INPUT_ELEMENT_DESC *e=&layout->elements[i];
            if(e->InputSlotClass!=D3D10_DDI_INPUT_PER_INSTANCE_DATA &&
               (e->InputSlotClass!=D3D10_DDI_INPUT_PER_VERTEX_DATA || e->InstanceDataStepRate))
                return OSVGPU_DRAW_REJECTION();
            command.attributes[i]=(struct osvgpu_draw_attribute){e->InputRegister,
                e->InputSlot,e->AlignedByteOffset,e->Format,
                e->InputSlotClass==D3D10_DDI_INPUT_PER_INSTANCE_DATA,e->InstanceDataStepRate};
            if(command.buffer_count<=e->InputSlot)command.buffer_count=e->InputSlot+1;
        }
    }
    for(UINT i=0;i<command.buffer_count;i++){
        osvgpu_umd_resource *resource=device->vertex_buffers[i];
        command.buffers[i].allocation=OSVGPU_DRAW_UNBOUND;
        if(!resource)continue;
        if(resource->device!=device || !resource->allocated)return OSVGPU_DRAW_REJECTION();
        command.buffers[i].allocation=osvgpu_draw_reference(resources,&references,resource);
        command.buffers[i].offset=device->vertex_offsets[i];
        command.buffers[i].stride=device->vertex_strides[i];
    }
    struct osvgpu_draw_viewport viewport_array[OSVGPU_DRAW_VIEWPORTS] = {0};
    const UINT active_viewports = multiple_viewports ? device->viewport_count : 1;
    const struct osvgpu_draw_viewport *first_viewport = NULL;
    for (UINT i = 0; i < active_viewports; ++i) {
        struct osvgpu_draw_viewport *vp = &viewport_array[i];
        if (osvgpu_draw_viewport_slot(device, i, width, height, vp)) {
            if (!first_viewport) first_viewport = vp;
        } else {
            memset(vp, 0, sizeof(*vp));
        }
    }
    if (!first_viewport) return S_OK;
    memcpy(command.viewport_scale, first_viewport->scale, sizeof(command.viewport_scale));
    memcpy(command.viewport_offset, first_viewport->offset, sizeof(command.viewport_offset));
    command.depth_min = first_viewport->depth_min;
    command.depth_max = first_viewport->depth_max;
    memcpy(command.scissor, first_viewport->scissor, sizeof(command.scissor));
    if (command.scissor[0] || command.scissor[1] ||
        command.scissor[2] != (LONG)width || command.scissor[3] != (LONG)height ||
        (raster && raster->desc.ScissorEnable))
        command.flags |= OSVGPU_DRAW_SCISSOR;
    else
        memset(command.scissor,0,sizeof(command.scissor));
    for(UINT stage=0;stage<OSVGPU_DRAW_CBUF_STAGES;stage++){
        const osvgpu_umd_shader *shader=stage==0?vs:ps;
        if(!shader)continue;
        command.cb_mask[stage]=shader->program.cb_mask;
        if(command.cb_mask[stage]&~0x3fffu)return OSVGPU_DRAW_REJECTION();
        for(UINT slot=0;slot<OSVGPU_DRAW_CBUF_SLOTS;slot++){
            if(!(command.cb_mask[stage]&(1u<<slot)))continue;
            osvgpu_umd_resource *r=device->constant_buffers[stage][slot];
            if(!r){
                status=osvgpu_get_zero_cbuf(device,&r);if(FAILED(status))return status;
            }
            if(r->device!=device || !r->allocated ||
                !(r->bind_flags&D3D10_DDI_BIND_CONSTANT_BUFFER) ||
                r->desc.flags!=OSVGPU_UMD_RESOURCE_BUFFER || !r->desc.width ||
                r->desc.width>65536 || r->desc.width%16)return OSVGPU_DRAW_REJECTION();
            command.cbufs[stage][slot]=(struct osvgpu_draw_cbuf){
                osvgpu_draw_reference(resources,&references,r),0,(r->desc.width+255u)&~255u};
        }
    }
    struct osvgpu_wddm_textured_draw textured;
    BOOL textured_active=FALSE;
    status=osvgpu_draw_textures(device,&textured.textures,resources,&references,target,target_mip,&textured_active);
    if(FAILED(status))return status;
    if (textured.textures.views[1][0].format == OSVGPU_DXGI_FORMAT_BC3_UNORM_SRGB &&
        !(resources[textured.textures.allocations[1][0]]->desc.flags & OSVGPU_UMD_RESOURCE_TILED_BC)) {
        if (!OSVGPU_INTERNAL_BC3_SRGB_DRAW || !device->adapter ||
            !(device->adapter->adapter_info.features & OSVGPU_UMD_FEATURE_BC3_SRGB_DRAW))
            return OSVGPU_DRAW_REJECTION();
        if (textured.textures.samplers[1][5].mip_filter == OSVGPU_SAMPLER_SCENE_SHADOW) {
            const osvgpu_umd_resource_desc *material =
                &resources[textured.textures.allocations[1][0]]->desc;
            if (!(device->adapter->adapter_info.features & OSVGPU_UMD_FEATURE_BC3_SCENE_DRAW) ||
                !osvgpu_scene_bc3_resource(material->format, material->width, material->height,
                    material->flags))
                return OSVGPU_DRAW_REJECTION();
        } else if (!indexed || mrt || gs || msaa || device->depth_view || mip_backing || target_slice ||
                   instances != 1 || first_instance ||
                   !osvgpu_bc3_srgb_material_bindings(&textured.textures)) {
            return OSVGPU_DRAW_REJECTION();
        }
    }
    if (textured.textures.samplers[1][5].mip_filter == OSVGPU_SAMPLER_SCENE_SHADOW &&
        (!indexed || mrt || gs || msaa || depth_only || target_slice ||
         command.topology != D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST ||
         instances != 1 || first_instance))
        return OSVGPU_DRAW_REJECTION();
    const UINT blur_view = textured.textures.views[1][OSVGPU_RG32_HORIZONTAL_BLUR_SLOT].format;
    const BOOL vertical_blur = blur_view == OSVGPU_TEXTURE_RG32_VERTICAL_BLUR_VIEW;
    if ((vertical_blur || blur_view == OSVGPU_TEXTURE_RG32_HORIZONTAL_BLUR_VIEW) &&
        (indexed || mrt || gs || depth_only || count != 4 || first ||
         instances != 1 || first_instance ||
         device->topology != D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP))
        return OSVGPU_DRAW_REJECTION();
    if (target_slice && (textured_active || !indexed) && !vertical_blur)
        return OSVGPU_DRAW_REJECTION();
    struct osvgpu_wddm_indexed_mrt_draw indexed_mrt_packet={0};
    struct osvgpu_wddm_mrt_draw *mrt_packet=&indexed_mrt_packet.mrt;
    if(mrt){
        if(command.depth_control && !target->desc.flags)
            return OSVGPU_DRAW_REJECTION();
        mrt_packet->target_count=device->render_target_count;
        for(UINT slot=1;slot<mrt_packet->target_count;slot++){
            const osvgpu_umd_rtv *view=device->render_targets[slot];
            osvgpu_umd_resource *color=view ? view->resource : NULL;
            if(!color || !color->allocated || color->device!=device || view->mip ||
               (color->desc.flags & OSVGPU_UMD_RESOURCE_TILED_ARRAY) ||
                !osvgpu_color_texel_bytes(color->desc.format) ||
                color->desc.width!=width || color->desc.height!=height ||
                (color->desc.flags >> OSVGPU_UMD_RESOURCE_MIP_SHIFT)>1 ||
                (command.depth_control && !color->desc.flags) ||
                !osvgpu_blend_packet(device,slot,&mrt_packet->additional_blend[slot-1]))
                return OSVGPU_DRAW_REJECTION();
            const UINT next=references;
            const UINT ref=osvgpu_draw_reference(resources,&references,color);
            if(ref==OSVGPU_DRAW_UNBOUND || ref!=next)return OSVGPU_DRAW_REJECTION();
            mrt_packet->additional_targets[slot-1]=ref |
                (osvgpu_rgba8_is_srgb(view->format) ? OSVGPU_DRAW_TARGET_SRGB : 0);
        }
    }
    struct osvgpu_draw_index index={0};
    if(indexed){
        osvgpu_umd_resource *ib=device->index_buffer;
        UINT element=device->index_format==DXGI_FORMAT_R16_UINT?2u:
            device->index_format==DXGI_FORMAT_R32_UINT?4u:0u;
        if(!ib || !ib->allocated || ib->device!=device || !element ||
            ib->desc.flags!=OSVGPU_UMD_RESOURCE_BUFFER || !(ib->bind_flags&D3D10_DDI_BIND_INDEX_BUFFER) ||
            device->index_offset%element ||
            (UINT64)device->index_offset+((UINT64)first+count)*element>ib->desc.width)
            return OSVGPU_DRAW_REJECTION();
        index.allocation=osvgpu_draw_reference(resources,&references,ib);
        if(index.allocation==OSVGPU_DRAW_UNBOUND)return OSVGPU_DRAW_REJECTION();
        index.offset=device->index_offset;
        index.format=device->index_format;
        index.base_vertex=base_vertex;
    }
    if (!encode && !gs &&
        osvgpu_c997_draw_words(&command, mrt ? mrt_packet : NULL, textured_active, indexed, msaa) >
            (msaa ? OSVGPU_C997_4X_DRAW_MAX_DWORDS : OSVGPU_C997_DRAW_MAX_DWORDS))
        return OSVGPU_DRAW_REJECTION_BECAUSE(msaa ?
            "4x draw command over the miniport's limit" : "1x draw command over the miniport's limit");
    if (multiple_viewports && command.depth_control && !target->desc.flags)
        return OSVGPU_DRAW_REJECTION_BECAUSE("viewport-array draw needs a directly renderable target");
    BOOL batch_backing = FALSE;
    D3D10_DDI_BOX backing_box;
    const D3D10_DDI_BOX *backing_region = NULL;
    UINT backing_x = 0, backing_y = 0;
    if (mip_backing || (command.depth_control && !target->desc.flags)) {
        if (!backing) {
            status = osvgpu_get_tiled_render_backing(target, target_mip, &backing);
            if (FAILED(status)) return status;
        }
        /* The miniport refuses batching for geometry draws, and the linear
         * target needs one more allocation slot. Both use the separate copies. */
        batch_backing = !mip_backing && !gs && device->batched_color_copy &&
            OSVGPU_ESCAPE_FORMAT_IS_RGBA8(target->desc.format) &&
            target->usage == D3D10_DDI_USAGE_DEFAULT &&
            references < OSVGPU_DRAW_MAX_ALLOCATIONS;
        if (batch_backing) {
            resources[references++] = target;
            command.flags |= OSVGPU_DRAW_BATCHED_BACKING;
        } else {
            /* The clipped scissor bounds color writes in both directions. */
            if (command.flags & OSVGPU_DRAW_SCISSOR) {
                backing_x = (UINT)command.scissor[0];
                backing_y = (UINT)command.scissor[1];
                backing_box = (D3D10_DDI_BOX){backing_x, backing_y, 0,
                    (UINT)command.scissor[2], (UINT)command.scissor[3], 1};
                backing_region = &backing_box;
            }
            status = osvgpu_copy_region_now(device, backing, 0, backing_x, backing_y,
                0, target, target_mip, backing_region);
            if (FAILED(status)) return status;
        }
        resources[command.target] = backing;
        command.pitch = backing->desc.pitch;
    }
    if (encode && (gs || indexed || mrt || textured_active || backing || depth_only))
        return OSVGPU_DRAW_REJECTION();
    UINT packet_bytes;
#if OSVGPU_INTERNAL_GEOMETRY_DRAW
    UINT geometry_ref = OSVGPU_DRAW_UNBOUND;
    if (gs) {
        const UINT next_ref = references;
        geometry_ref = osvgpu_draw_reference(resources, &references, &gs->program_resource);
        if (geometry_ref != next_ref) return OSVGPU_DRAW_REJECTION();
        packet_bytes = multiple_viewports ? sizeof(struct osvgpu_wddm_geometry_viewport_draw) :
            sizeof(struct osvgpu_wddm_geometry_draw);
    } else
#endif
    if(mrt)packet_bytes=textured_active?sizeof(struct osvgpu_wddm_textured_mrt_draw):
        indexed?sizeof(indexed_mrt_packet):sizeof(*mrt_packet);
    else if (multiple_viewports) packet_bytes = sizeof(struct osvgpu_wddm_viewport_draw);
    else packet_bytes=indexed?sizeof(struct osvgpu_wddm_indexed_draw):textured_active?sizeof(textured):sizeof(command);
    const BOOL counting = !encode && osvgpu_has_sample_query(device);
    if (multiple_viewports && counting)
        return OSVGPU_DRAW_REJECTION_BECAUSE("viewport-array draw cannot count samples");
    const UINT extra_bytes = counting ? sizeof(struct osvgpu_wddm_counted_draw) : 0;
    if (!encode && (!device->command_buffer || device->command_buffer_size < packet_bytes + extra_bytes ||
        !device->allocation_list || device->allocation_list_size < references + counting))
        return OSVGPU_DRAW_REJECTION();
    for(UINT i=0;i<references;i++){
        status=osvgpu_make_resource_resident(resources[i]);if(FAILED(status))return status;
    }
    if (encode) return encode(opaque, &command, resources, references);
    if (counting) {
        status = osvgpu_make_resource_resident(device->query_report);
        if (FAILED(status)) return status;
    }
    memset(device->allocation_list,0,references*sizeof(device->allocation_list[0]));
    for(UINT i=0;i<references;i++){
        device->allocation_list[i].hAllocation=resources[i]->allocation;
        device->allocation_list[i].WriteOperation=(!depth_only && i==command.target) ||
            (batch_backing && i==references-1u) ||
            (osvgpu_draw_writes_depth(&command) &&
             i+1==(command.depth_control & OSVGPU_DRAW_DEPTH_INDEX_MASK));
    }
#if OSVGPU_INTERNAL_GEOMETRY_DRAW
    if (gs) {
        struct osvgpu_wddm_geometry_draw packet = {
            command, geometry_ref, gs->program.code_bytes, gs->program.gprs,
        };
        packet.draw.size = packet_bytes;
        packet.draw.operation = OSVGPU_WDDM_COMMAND_GEOMETRY_DRAW;
        memcpy(device->command_buffer, &packet, sizeof(packet));
        if (multiple_viewports) {
            struct osvgpu_wddm_geometry_viewport_draw *extended = device->command_buffer;
            memcpy(extended->viewports, viewport_array, sizeof(viewport_array));
        }
    } else
#endif
    if(mrt){
        for(UINT slot=1;slot<mrt_packet->target_count;slot++){
            const UINT allocation=mrt_packet->additional_targets[slot-1] & ~OSVGPU_DRAW_TARGET_SRGB;
            device->allocation_list[allocation].WriteOperation=TRUE;
        }
        mrt_packet->draw=command;
        mrt_packet->draw.size=packet_bytes;
        if(indexed)indexed_mrt_packet.index=index;
        if(textured_active){
            struct osvgpu_wddm_textured_mrt_draw *packet=device->command_buffer;
            mrt_packet->draw.operation=OSVGPU_WDDM_COMMAND_TEXTURED_MRT_DRAW;
            packet->draw=indexed_mrt_packet;
            packet->textures=textured.textures;
        }else{
            mrt_packet->draw.operation=indexed?OSVGPU_WDDM_COMMAND_INDEXED_MRT_DRAW:OSVGPU_WDDM_COMMAND_MRT_DRAW;
            memcpy(device->command_buffer,&indexed_mrt_packet,packet_bytes);
        }
    }else if(indexed){
        struct osvgpu_wddm_indexed_draw packet={command,textured.textures,
            index.allocation,index.offset,index.format,index.base_vertex};
        packet.draw.size=sizeof(packet);
        packet.draw.operation=OSVGPU_WDDM_COMMAND_INDEXED_DRAW;
        memcpy(device->command_buffer,&packet,sizeof(packet));
    } else if (multiple_viewports) {
        struct osvgpu_wddm_viewport_draw *packet = device->command_buffer;
        textured.draw = command;
        textured.draw.size = sizeof(*packet);
        textured.draw.operation = OSVGPU_WDDM_COMMAND_TEXTURED_DRAW;
        packet->textured = textured;
        memcpy(packet->viewports, viewport_array, sizeof(viewport_array));
    }else if(textured_active){
        textured.draw=command;textured.draw.size=sizeof(textured);
        textured.draw.operation=OSVGPU_WDDM_COMMAND_TEXTURED_DRAW;
        memcpy(device->command_buffer,&textured,sizeof(textured));
    }else memcpy(device->command_buffer,&command,sizeof(command));
    if (counting) osvgpu_wrap_counted_draw(device, &packet_bytes, &references);
    device->pending_command_bytes=packet_bytes;device->pending_allocations=references;
    device->render_pending=TRUE;
#if OSVGPU_DDI_TRACE
    if (textured_active && osvgpu_bgra_read_enabled()) {
        for (UINT stage = 0; stage < 2; ++stage) {
            for (UINT slot = 0; slot < 128; ++slot) {
                if (!(textured.textures.srv_mask[stage][slot / 32] & (1u << (slot % 32))))
                    continue;
                const osvgpu_umd_srv *view = device->shader_resources[stage][slot];
                const UINT index = textured.textures.allocations[stage][slot];
                osvgpu_trace_bgra_read(L"draw-packet", view->resource,
                    depth_only ? NULL : resources[command.target],
                    device->allocation_list[index].hAllocation, UINT_MAX, view, stage, slot);
            }
        }
    }
#endif
    status=osvgpu_submit_pending_render(device);
    if (device->active_queries)
        status = osvgpu_record_query_draw(device, &command, counting,
            device->shaders[OSVGPU_SHADER_GEOMETRY] != NULL, status);
    if (FAILED(status) && (msaa || gs || counting || multiple_viewports)) {
        device->render_pending = FALSE;
        device->pending_command_bytes = 0;
        device->pending_allocations = 0;
    }
#if OSVGPU_INTERNAL_GEOMETRY_DRAW
    if (status == S_OK && device->geometry_receipts)
        osvgpu_record_qualified_draw(device, gs != NULL);
#endif
#ifdef OSVGPU_WOW64_UMD
    /* Both bound shaders passed the native compilation and upload checks above. */
    if (status == S_OK && device->wow64_draw_receipts)
        osvgpu_record_wow64_draw(device, ps ? device->compiler_module : NULL);
#endif
    if (SUCCEEDED(status) && batch_backing) target->gpu_copy_written = TRUE;
    if (SUCCEEDED(status) && backing && !batch_backing)
        status = osvgpu_copy_region_now(device, target, target_mip, backing_x, backing_y,
            0, backing, 0, backing_region);
#if OSVGPU_DDI_TRACE
    if(FAILED(status)){
        osvgpu_trace_status("Rejected draw first",command.first);
        osvgpu_trace_status("Rejected draw count",command.count);
        osvgpu_trace_status("Rejected draw indexed",indexed);
        osvgpu_trace_status("Rejected draw base vertex",base_vertex);
        osvgpu_trace_status("Rejected draw topology",command.topology);
        for(UINT i=0;i<command.attribute_count;i++){
            const struct osvgpu_draw_attribute *a=&command.attributes[i];
            const struct osvgpu_draw_buffer *b=&command.buffers[a->slot];
            osvgpu_trace_status("Rejected attribute ordinal",i);
            osvgpu_trace_status("Rejected attribute register",a->reg);
            osvgpu_trace_status("Rejected attribute slot",a->slot);
            osvgpu_trace_status("Rejected attribute format",a->format);
            osvgpu_trace_status("Rejected attribute offset",a->offset);
            osvgpu_trace_status("Rejected buffer offset",b->offset);
            osvgpu_trace_status("Rejected buffer stride",b->stride);
            if(b->allocation<references)
                osvgpu_trace_status("Rejected buffer width",resources[b->allocation]->desc.width);
        }
    }
#endif
    return status;
}
#undef OSVGPU_DRAW_REJECTION
#undef OSVGPU_DRAW_REJECTION_BECAUSE
static HRESULT osvgpu_build_draw_internal(osvgpu_umd_device *device,UINT count,UINT first,
    BOOL indexed,INT base_vertex,UINT instances,UINT first_instance)
{
    return osvgpu_prepare_draw(device, count, first, indexed, base_vertex,
        instances, first_instance, NULL, NULL);
}

#ifdef OSVGPU_TEST_PRIVATE_TESSELLATION
#include "osvgpu_umd_tessellation.inc"
#endif
/* A draw has no way to report "unsupported": the runtime accepts only
 * D3DDDIERR_DEVICEREMOVED from it and treats any other code as a fatal driver
 * error. Reporting removal for state this driver cannot express made DWM
 * rebuild its device and reach the same draw again. Such a refusal reaches no
 * render target, so drop the draw, report it and keep the device. A retained submission
 * that cannot be sent also returns DXGI_ERROR_UNSUPPORTED; that one, like every
 * other failure, still removes the device. */
static void osvgpu_draw_result(osvgpu_umd_device *device, HRESULT status)
{
    if (SUCCEEDED(status)) return;
    if (status != DXGI_ERROR_UNSUPPORTED || device->render_pending) {
        osvgpu_shader_error(device);
        return;
    }
    device->last_error = status;
    ++device->refused_draws;
    osvgpu_report_dropped_draw(device->refusal_line, device->refusal_reason, status);
}
#if OSVGPU_INTERNAL_STREAM_OUTPUT
#include "osvgpu_umd_so_draw.inc"

static BOOL osvgpu_draw_with_stream_output(osvgpu_umd_device *device,
    UINT count, UINT first, BOOL indexed, INT base_vertex, UINT instances, UINT first_instance)
{
    const osvgpu_umd_shader *so = device->shaders[OSVGPU_SHADER_GEOMETRY];
    if (!so || !so->so_count) return FALSE;
    const BOOL rasterize = !so->so_no_raster && (device->render_target_count || device->depth_view);
    if (!osvgpu_stream_output_bound(device)) return !rasterize;
    device->refusal_line = __LINE__;
    device->refusal_reason = "stream output shader or draw state";
    if (rasterize && so->dwords) {
        osvgpu_draw_result(device, DXGI_ERROR_UNSUPPORTED);
        return TRUE;
    }
    HRESULT status = osvgpu_capture_stream_output(device, so, count, first,
        indexed, base_vertex, instances, first_instance);
    if (SUCCEEDED(status) && rasterize)
        status = osvgpu_build_draw_internal(device, count, first, indexed,
            base_vertex, instances, first_instance);
    osvgpu_draw_result(device, status);
    return TRUE;
}
#endif
static HRESULT osvgpu_build_draw(osvgpu_umd_device *device,UINT count,UINT first)
{return osvgpu_build_draw_internal(device,count,first,FALSE,0,1,0);}
static void APIENTRY osvgpu_draw_indexed(D3D10DDI_HDEVICE handle,UINT count,UINT first,INT base_vertex)
{
    osvgpu_umd_device *device=osvgpu_device_from_handle(handle);
    if(!device || device->predicate_skip || !count)return;
#if OSVGPU_INTERNAL_STREAM_OUTPUT
    if (osvgpu_draw_with_stream_output(device, count, first, TRUE, base_vertex, 1, 0)) return;
#endif
    HRESULT status=osvgpu_build_draw_internal(device,count,first,TRUE,base_vertex,1,0);
#if OSVGPU_DDI_TRACE
    osvgpu_trace_status("DrawIndexed submit",status);
#endif
    osvgpu_draw_result(device,status);
}
static void APIENTRY osvgpu_draw(D3D10DDI_HDEVICE handle,UINT count,UINT first)
{
    osvgpu_umd_device *device=osvgpu_device_from_handle(handle);
    if(!device || device->predicate_skip || !count)return;
#if OSVGPU_INTERNAL_STREAM_OUTPUT
    if (osvgpu_draw_with_stream_output(device, count, first, FALSE, 0, 1, 0)) return;
#endif
#if OSVGPU_INTERNAL_SPIRV_SUBMIT
    if (osvgpu_dispatch_spirv_draw(device, count, first)) return;
#endif
    HRESULT status=osvgpu_build_draw(device,count,first);
#if OSVGPU_DDI_TRACE
    osvgpu_trace_status("Draw submit",status);
#endif
    osvgpu_draw_result(device,status);
}

#if OSVGPU_INTERNAL_STREAM_OUTPUT
static void APIENTRY osvgpu_draw_auto(D3D10DDI_HDEVICE handle)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    if (!device) return;
    const osvgpu_umd_resource *buffer = device->vertex_buffers[0];
    const UINT stride = device->vertex_strides[0], offset = device->vertex_offsets[0];
    if (!buffer || !(buffer->bind_flags & D3D10_DDI_BIND_STREAM_OUTPUT) ||
        !stride || offset >= buffer->so_filled)
        return;
    osvgpu_draw(handle, (buffer->so_filled - offset) / stride, 0);
}
#endif

/* Hardware iterates instances using the stream divisors in the draw packet.
 * The encoder applies the start to per-instance stream addresses. */
static void osvgpu_draw_instances(D3D10DDI_HDEVICE handle,UINT count,
    UINT instances,UINT first,INT base_vertex,UINT first_instance,BOOL indexed)
{
    osvgpu_umd_device *device=osvgpu_device_from_handle(handle);
    if(!device || device->predicate_skip || !count || !instances)return;
#if OSVGPU_INTERNAL_STREAM_OUTPUT
    if (osvgpu_draw_with_stream_output(device, count, first, indexed, base_vertex,
            instances, first_instance)) return;
#endif
    HRESULT status=osvgpu_build_draw_internal(device,count,first,indexed,base_vertex,instances,first_instance);
#if OSVGPU_DDI_TRACE
    osvgpu_trace_status(indexed?"DrawIndexedInstanced submit":"DrawInstanced submit",status);
    if(FAILED(status)){
        osvgpu_trace_status("Instanced count",count);
        osvgpu_trace_status("Instanced instances",instances);
        osvgpu_trace_status("Instanced first",first);
        osvgpu_trace_status("Instanced base vertex",base_vertex);
        osvgpu_trace_status("Instanced first instance",first_instance);
    }
#endif
    osvgpu_draw_result(device,status);
}
#if !OSVGPU_INTERNAL_STREAM_OUTPUT
static void APIENTRY osvgpu_draw_auto_10(D3D10DDI_HDEVICE handle)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    if (!device || !device->vertex_buffers[0]) return;
    osvgpu_draw(handle, device->vertex_buffers[0]->so_vertices, 0);
}
#endif
static void APIENTRY osvgpu_draw_indexed_instanced(D3D10DDI_HDEVICE handle,
    UINT count,UINT instances,UINT first,INT base_vertex,UINT first_instance)
{osvgpu_draw_instances(handle,count,instances,first,base_vertex,first_instance,TRUE);}
static void APIENTRY osvgpu_draw_instanced(D3D10DDI_HDEVICE handle,
    UINT count,UINT instances,UINT first,UINT first_instance)
{osvgpu_draw_instances(handle,count,instances,first,0,first_instance,FALSE);}

/* Read the runtime allocation after earlier GPU writes have completed. The
 * private CPU shadow is not authoritative for a GPU-produced argument buffer. */
static HRESULT osvgpu_read_indirect_args(osvgpu_umd_device *device,
    D3D10DDI_HRESOURCE handle, UINT offset, void *out, UINT bytes)
{
    osvgpu_umd_resource *resource = osvgpu_resource_from_handle(handle);
    if (!device || !resource || resource->device != device || !resource->allocated ||
        !resource->allocation || resource->mapped ||
        resource->desc.flags != OSVGPU_UMD_RESOURCE_BUFFER ||
        resource->usage != D3D10_DDI_USAGE_DEFAULT ||
        resource->misc_flags != D3D11_DDI_RESOURCE_MISC_DRAWINDIRECT_ARGS ||
        (offset & 3u) || offset > resource->desc.width ||
        bytes > resource->desc.width - offset || !device->callbacks ||
        !device->callbacks->pfnLockCb || !device->callbacks->pfnUnlockCb)
        return E_INVALIDARG;
    HRESULT status = osvgpu_submit_pending_render(device);
    if (FAILED(status)) return status;
    D3DDDICB_LOCK lock = {0};
    lock.hAllocation = resource->allocation;
    lock.Flags.LockEntire = TRUE;
    lock.Flags.ReadOnly = TRUE;
    status = device->callbacks->pfnLockCb(device->runtime_device.handle, &lock);
    if (FAILED(status)) return status;
    if (lock.pData) memcpy(out, (const BYTE *)lock.pData + offset, bytes);
    else status = E_FAIL;
    D3DDDICB_UNLOCK unlock = {0};
    unlock.NumAllocations = 1;
    unlock.phAllocations = &lock.hAllocation;
    HRESULT unlock_status = device->callbacks->pfnUnlockCb(device->runtime_device.handle, &unlock);
    if (SUCCEEDED(status)) status = unlock_status;
    return status;
}

/* The private prepare path uses the same synchronized argument read as
 * indirect drawing. Public tables still install the refusal stub. */
static void APIENTRY osvgpu_cs_dispatch_indirect_11(D3D10DDI_HDEVICE handle,
    D3D10DDI_HRESOURCE arguments, UINT offset)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    if (!device || !device->qualify_compute_prepare) return;
    UINT groups[3];
    const HRESULT status = osvgpu_read_indirect_args(device, arguments, offset, groups, sizeof(groups));
    if (FAILED(status)) {
        osvgpu_shader_error(device);
        return;
    }
    osvgpu_cs_dispatch_11(handle, groups[0], groups[1], groups[2]);
}

static void osvgpu_draw_indirect(D3D10DDI_HDEVICE handle,
    D3D10DDI_HRESOURCE arguments, UINT offset, BOOL indexed)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    if (!device || device->predicate_skip) return;
    UINT words[5] = {0};
    HRESULT status = osvgpu_read_indirect_args(device, arguments, offset, words,
        indexed ? 20u : 16u);
    if (FAILED(status)) {
        osvgpu_shader_error_at(device, status, __FILE__, __LINE__);
        return;
    }
    if (indexed)
        osvgpu_draw_indexed_instanced(handle, words[0], words[1], words[2],
            (INT)words[3], words[4]);
    else
        osvgpu_draw_instanced(handle, words[0], words[1], words[2], words[3]);
}
static void APIENTRY osvgpu_draw_indexed_instanced_indirect(D3D10DDI_HDEVICE handle,
    D3D10DDI_HRESOURCE arguments, UINT offset)
{ osvgpu_draw_indirect(handle, arguments, offset, TRUE); }
static void APIENTRY osvgpu_draw_instanced_indirect(D3D10DDI_HDEVICE handle,
    D3D10DDI_HRESOURCE arguments, UINT offset)
{ osvgpu_draw_indirect(handle, arguments, offset, FALSE); }
