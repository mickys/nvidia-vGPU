#include "osvgpu/texture.h"

/* Resolve t0, s0 or b0 in register space zero against the bound CPU metadata.
 * A table may contain several ranges and use APPEND offsets. */
static const struct osvgpu_d3d12_view *osvgpu_d3d12_table_view(
    const struct osvgpu_d3d12_list *list, const struct osvgpu_d3d12_root *root,
    D3D12DDI_DESCRIPTOR_RANGE_TYPE kind, D3D12DDI_SHADER_VISIBILITY stage, UINT slot)
{
    for (UINT i = 0; i < root->desc.NumParameters; ++i) {
        const D3D12DDI_ROOT_PARAMETER_0013 *p = root->desc.pRootParameters + i;
        if (p->ParameterType != D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE ||
            (p->ShaderVisibility && p->ShaderVisibility != stage)) continue;
        UINT64 end = 0;
        for (UINT j = 0; j < p->DescriptorTable.NumDescriptorRanges; ++j) {
            const D3D12DDI_DESCRIPTOR_RANGE_0013 *r = p->DescriptorTable.pDescriptorRanges + j;
            const UINT64 start = r->OffsetInDescriptorsFromTableStart == UINT_MAX ?
                end : r->OffsetInDescriptorsFromTableStart;
            end = start + r->NumDescriptors;
            if (r->RangeType != kind || r->RegisterSpace || slot < r->BaseShaderRegister || slot - r->BaseShaderRegister >= r->NumDescriptors)
                continue;
            const UINT64 index = start + slot - r->BaseShaderRegister;
            for (UINT h = 0; h < 2; ++h) {
                const struct osvgpu_d3d12_descriptor_heap *heap = list->heaps[h].pDrvPrivate;
                if (!heap || !heap->backing || heap->type != (kind == D3D12DDI_DESCRIPTOR_RANGE_TYPE_SAMPLER ?
                        D3D12DDI_DESCRIPTOR_HEAP_TYPE_SAMPLER : D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV))
                    continue;
                UINT64 base = list->tables[i].ptr;
                if (base < heap->backing->address) continue;
                UINT64 delta = base - heap->backing->address;
                if (delta % 32 || delta / 32 >= heap->count || index >= heap->count - delta / 32)
                    continue;
                return (const struct osvgpu_d3d12_view *)heap->cpu + delta / 32 + index;
            }
        }
    }
    return NULL;
}

static void osvgpu_d3d12_drop_constants(struct osvgpu_d3d12_constants *head)
{
    while (head && !InterlockedDecrement(&head->refs)) {
        struct osvgpu_d3d12_constants *previous = head->previous;
        osvgpu_d3d12_release_backing(head->backing);
        HeapFree(GetProcessHeap(), 0, head);
        head = previous;
    }
}

static struct osvgpu_d3d12_heap_backing *osvgpu_d3d12_snapshot_constants(
    struct osvgpu_d3d12_list *list, const UINT values[64])
{
    for (struct osvgpu_d3d12_constants *c = list->snapshots; c; c = c->previous)
        if (!memcmp(c->backing->memory, values, 256)) return c->backing;
    struct osvgpu_d3d12_constants *c = HeapAlloc(GetProcessHeap(), 0, sizeof(*c));
    if (!c) return NULL;
    const D3D12DDIARG_CREATEHEAP_0001 props = {.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK};
    if (FAILED(osvgpu_d3d12_new_backing(list->device, &props, 256, &c->backing))) {
        HeapFree(GetProcessHeap(), 0, c);
        return NULL;
    }
    memcpy(c->backing->memory, values, 256);
    c->refs = 1;
    c->previous = list->snapshots;
    list->snapshots = c;
    return c->backing;
}

static BOOL osvgpu_d3d12_constant_binding(struct osvgpu_d3d12_list *list,
    const struct osvgpu_d3d12_root *root, struct osvgpu_draw_allocation *alloc,
    struct osvgpu_draw_cbuf *cb, UINT slot, D3D12DDI_SHADER_VISIBILITY stage, UINT ref)
{
    UINT64 va = 0;
    for (UINT i = 0; i < root->desc.NumParameters; ++i) {
        const D3D12DDI_ROOT_PARAMETER_0013 *p = root->desc.pRootParameters + i;
        if (p->ParameterType == D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS &&
            !p->Constants.RegisterSpace && p->Constants.ShaderRegister == slot &&
            (!p->ShaderVisibility || p->ShaderVisibility == stage)) {
            if (i >= 64 || p->Constants.Num32BitValues > 64) return FALSE;
            struct osvgpu_d3d12_heap_backing *b = osvgpu_d3d12_snapshot_constants(list, list->graphics_constants[i]);
            if (!b) return FALSE;
            *alloc = (struct osvgpu_draw_allocation){b->address, b->bytes, OSVGPU_UMD_RESOURCE_BUFFER, 256, 1, 256, 0};
            *cb = (struct osvgpu_draw_cbuf){ref, 0, 256};
            return TRUE;
        }
        if (p->ParameterType == D3D12DDI_ROOT_PARAMETER_TYPE_CBV &&
            !p->Descriptor.RegisterSpace && p->Descriptor.ShaderRegister == slot &&
            (!p->ShaderVisibility || p->ShaderVisibility == stage))
            va = list->cbvs[i];
    }
    UINT bytes = 0;
    if (!va) {
        const struct osvgpu_d3d12_view *view = osvgpu_d3d12_table_view(list, root,
            D3D12DDI_DESCRIPTOR_RANGE_TYPE_CBV, stage, slot);
        if (!view || view->kind != OSVGPU_VIEW_CBV) return FALSE;
        va = view->address;
        bytes = view->size;
    }
    if (!va || (va & 255)) return FALSE;
    BOOL found = FALSE;
    AcquireSRWLockShared(&list->device->buffer_lock);
    for (const struct osvgpu_d3d12_resource *r = list->device->buffers; r; r = r->next_buffer) {
        UINT64 base = r->backing->address + r->offset;
        if (va < base || va - base >= r->bytes) continue;
        UINT remaining = r->bytes - (UINT)(va-base);
        UINT length = bytes ? bytes : (UINT)osvgpu_d3d12_align_bytes(min(remaining, 65536u), 256);
        UINT64 page = va & ~(UINT64)(OSVGPU_PAGE_BYTES-1);
        UINT offset = (UINT)(va - page);
        UINT64 span = osvgpu_d3d12_align_bytes(r->bytes, OSVGPU_PAGE_BYTES) - (page-base);
        if (length > osvgpu_d3d12_align_bytes(remaining, 256) || offset + length > span) continue;
        *alloc = (struct osvgpu_draw_allocation){page, span, OSVGPU_UMD_RESOURCE_BUFFER,
            offset + length, 1, offset + length, 0};
        *cb = (struct osvgpu_draw_cbuf){ref, offset, length};
        found = TRUE;
        break;
    }
    ReleaseSRWLockShared(&list->device->buffer_lock);
    return found;
}

static BOOL osvgpu_d3d12_sample_binding(const struct osvgpu_d3d12_list *list,
    const struct osvgpu_d3d12_root *root, struct osvgpu_texture_sampler *sampler, UINT slot)
{
    UINT filter, u, v, w, max_lod;
    const struct osvgpu_d3d12_view *view = osvgpu_d3d12_table_view(list, root,
        D3D12DDI_DESCRIPTOR_RANGE_TYPE_SAMPLER, D3D12DDI_SHADER_VISIBILITY_PIXEL, slot);
    if (view && view->kind == OSVGPU_VIEW_SAMPLER) {
        max_lod = view->size; filter = view->filter; u = view->u; v = view->v; w = view->w;
    } else {
        const D3D12DDI_STATIC_SAMPLER *s = root->desc.pStaticSamplers;
        UINT i = 0;
        while (i < root->desc.NumStaticSamplers && (s[i].ShaderRegister != slot || s[i].RegisterSpace)) ++i;
        if (i == root->desc.NumStaticSamplers) return FALSE;
        s += i;
        if (
            (s->ShaderVisibility && s->ShaderVisibility != D3D12DDI_SHADER_VISIBILITY_PIXEL) ||
            s->MipLODBias || s->MinLOD > 0 || s->MaxLOD < 0) return FALSE;
        max_lod = s->MaxLOD >= 15.996f ? 4095u : (UINT)(s->MaxLOD * 256);
        filter = s->Filter; u = s->AddressU; v = s->AddressV; w = s->AddressW;
    }
    if ((filter & ~0x15u) || u < 1 || u > 3 || v < 1 || v > 3 || w < 1 || w > 3) return FALSE;
    *sampler = (struct osvgpu_texture_sampler){.address_u = u, .address_v = v, .address_w = w,
        .min_linear = !!(filter & 16), .mag_linear = !!(filter & 4),
        .mip_filter = 1 + (filter & 1), .max_lod = max_lod};
    return TRUE;
}

/* Each distinct set of hardware descriptors stays immutable until the render
 * target is destroyed. Replaying a list therefore retains its original TICs. */
static struct osvgpu_d3d12_heap_backing *osvgpu_d3d12_draw_pool(
    struct osvgpu_d3d12_resource *target, const struct osvgpu_texture_pools *contents)
{
    AcquireSRWLockExclusive(&target->pool_lock);
    struct osvgpu_d3d12_heap_backing *pool = target->texture_pool;
    while (pool && memcmp(pool->memory, contents, sizeof(*contents))) pool = pool->pool_next;
    if (!pool) {
        const D3D12DDIARG_CREATEHEAP_0001 props = {.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK};
        if (SUCCEEDED(osvgpu_d3d12_new_backing(target->backing->device, &props, sizeof(*contents), &pool))) {
            memcpy(pool->memory, contents, sizeof(*contents));
            pool->pool_next = target->texture_pool;
            target->texture_pool = pool;
        }
    }
    ReleaseSRWLockExclusive(&target->pool_lock);
    return pool;
}

static struct osvgpu_draw_allocation osvgpu_d3d12_attachment(const struct osvgpu_d3d12_resource *r)
{
    UINT flags = r->gpu_flags;
    if (flags & OSVGPU_UMD_RESOURCE_TILED_MIPS)
        flags = OSVGPU_UMD_RESOURCE_TILED_MIPS | (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    return (struct osvgpu_draw_allocation){r->backing->address + r->offset,
        osvgpu_d3d12_align_bytes(r->bytes, OSVGPU_PAGE_BYTES), flags, r->width, r->height, r->pitch, osvgpu_d3d12_storage_format(r->format)};
}

static BOOL osvgpu_d3d12_blend(const D3D12DDI_RENDER_TARGET_BLEND_DESC *rt, struct osvgpu_draw_blend *out)
{
    *out = (struct osvgpu_draw_blend){.write_mask = rt->RenderTargetWriteMask};
    if (rt->LogicOpEnable) return FALSE;
    if (rt->BlendEnable) {
        out->enable = 1;
        out->color_src = rt->SrcBlend;
        out->color_dst = rt->DestBlend;
        out->color_op = rt->BlendOp;
        out->alpha_src = rt->SrcBlendAlpha;
        out->alpha_dst = rt->DestBlendAlpha;
        out->alpha_op = rt->BlendOpAlpha;
        if (rt->SrcBlend == D3D12DDI_BLEND_BLEND_FACTOR || rt->DestBlend == D3D12DDI_BLEND_BLEND_FACTOR ||
            rt->SrcBlend == D3D12DDI_BLEND_INVBLEND_FACTOR || rt->DestBlend == D3D12DDI_BLEND_INVBLEND_FACTOR)
            return FALSE;
    }
    return osvgpu_blend_valid(out);
}

static BOOL osvgpu_d3d12_encode_graphics(struct osvgpu_d3d12_list *list,
    const struct osvgpu_d3d12_pipeline *p, struct osvgpu_wddm_draw *d,
    struct osvgpu_draw_allocation *alloc, UINT refs, BOOL indexed, INT base_vertex,
    UINT32 *push, UINT space, size_t *written)
{
    const struct osvgpu_d3d12_root *root = list->graphics_root.pDrvPrivate;
    if ((p->vertex.cb_mask || p->pixel.cb_mask || p->pixel.srv_mask || p->pixel.sampler_mask) &&
        (!root || root->tag != OSVGPU_D3D12_ROOT_TAG)) return FALSE;
    struct osvgpu_draw_index index = {0};
    if (indexed) {
        index = (struct osvgpu_draw_index){.allocation = refs, .format = list->index.Format,
            .base_vertex = base_vertex};
        const D3D12DDI_VERTEX_BUFFER_VIEW range = {.BufferLocation = list->index.BufferLocation,
            .SizeInBytes = list->index.SizeInBytes};
        if (!osvgpu_d3d12_vertex_allocation(list->device, &range, &alloc[refs++], &index.offset))
            return FALSE;
    }
    for (UINT stage = 0; stage < 2; ++stage) {
        d->cb_mask[stage] = stage ? p->pixel.cb_mask : p->vertex.cb_mask;
        for (UINT slot = 0; slot < 4; ++slot) {
            if (!(d->cb_mask[stage] & (1u << slot))) continue;
            if (!osvgpu_d3d12_constant_binding(list, root, &alloc[refs], &d->cbufs[stage][slot],
                    slot, stage ? D3D12DDI_SHADER_VISIBILITY_PIXEL : D3D12DDI_SHADER_VISIBILITY_VERTEX, refs))
                return FALSE;
            ++refs;
        }
    }
    if (p->depth.DepthEnable) {
        const struct osvgpu_d3d12_resource *depth = osvgpu_d3d12_resource_from(list->device, list->depth_target);
        if (!depth || depth->format != p->depth_format) return FALSE;
        alloc[refs++] = osvgpu_d3d12_attachment(depth);
        d->depth_control = refs | (p->depth.DepthFunc << OSVGPU_DRAW_DEPTH_COMPARE_SHIFT) |
            (p->depth.DepthWriteMask ? OSVGPU_DRAW_DEPTH_WRITE : 0);
    }
    struct osvgpu_draw_textures textures = {0};
    textures.srv_mask[1][0] = p->pixel.srv_mask;
    textures.sampler_mask[1] = p->pixel.sampler_mask;
    for (UINT slot = 0; slot < 8; ++slot) {
        if (!(p->pixel.srv_mask & (1u << slot))) continue;
        const struct osvgpu_d3d12_view *v = osvgpu_d3d12_table_view(list, root,
            D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV, D3D12DDI_SHADER_VISIBILITY_PIXEL, slot);
        if (!v || v->kind != OSVGPU_VIEW_SRV) return FALSE;
        const struct osvgpu_d3d12_resource *tex = osvgpu_d3d12_resource_from(list->device, v->resource);
        if (!tex) return FALSE;
        if (tex->gpu_flags & OSVGPU_UMD_RESOURCE_TILED_MIPS) {
            textures.views[1][slot].first = v->u;
            textures.views[1][slot].count = v->size;
        }
        textures.allocations[1][slot] = refs;
        alloc[refs] = osvgpu_d3d12_attachment(tex);
        alloc[refs].flags = tex->gpu_flags;
        alloc[refs++].bytes = tex->bytes;
    }
    for (UINT slot = 0; slot < 4; ++slot)
        if ((p->pixel.sampler_mask & (1u << slot)) &&
            !osvgpu_d3d12_sample_binding(list, root, &textures.samplers[1][slot], slot)) return FALSE;
    BOOL sampled = p->pixel.srv_mask || p->pixel.sampler_mask;
    struct osvgpu_texture_pools pools;
    struct osvgpu_d3d12_heap_backing *pool = NULL;
    if (sampled || indexed) {
        if (osvgpu_texture_pools_build(&textures, alloc, refs, 0, &pools)) return FALSE;
        pool = osvgpu_d3d12_draw_pool(list->render_target.pDrvPrivate, &pools);
        if (!pool) return FALSE;
    }
    if (p->target_count == 2) {
        const struct osvgpu_d3d12_resource *second = osvgpu_d3d12_resource_from(list->device, list->second_target);
        if (!second || second->format != p->targets[1]) return FALSE;
        struct osvgpu_wddm_textured_mrt_draw mrt = {0};
        mrt.draw.mrt.draw = *d;
        mrt.draw.mrt.target_count = 2;
        mrt.draw.mrt.additional_targets[0] = refs;
        alloc[refs++] = osvgpu_d3d12_attachment(second);
        if (!osvgpu_d3d12_blend(&p->blend.RenderTarget[p->blend.IndependentBlendEnable ? 1 : 0],
                &mrt.draw.mrt.additional_blend[0])) return FALSE;
        mrt.draw.index = index;
        if (sampled) {
            mrt.draw.mrt.draw.size = sizeof(mrt);
            mrt.draw.mrt.draw.operation = OSVGPU_WDDM_COMMAND_TEXTURED_MRT_DRAW;
            mrt.textures = textures;
            return !osvgpu_textured_mrt_draw_prepare(&mrt, sizeof(mrt), alloc, refs, pool->address,
                &pools, push, space, written, NULL);
        }
        if (indexed) {
            mrt.draw.mrt.draw.size = sizeof(mrt.draw);
            mrt.draw.mrt.draw.operation = OSVGPU_WDDM_COMMAND_INDEXED_MRT_DRAW;
            return !osvgpu_encode_c997_indexed_mrt_draw(&mrt.draw, sizeof(mrt.draw), alloc, refs, push, space, written);
        }
        mrt.draw.mrt.draw.size = sizeof(mrt.draw.mrt);
        mrt.draw.mrt.draw.operation = OSVGPU_WDDM_COMMAND_MRT_DRAW;
        return !osvgpu_encode_c997_mrt_draw(&mrt.draw.mrt, sizeof(mrt.draw.mrt), alloc, refs, push, space, written);
    }
    if (indexed) {
        struct osvgpu_wddm_indexed_draw packet = {.draw = *d, .textures = textures,
            .index_allocation = index.allocation, .index_format = index.format,
            .index_offset = index.offset, .base_vertex = index.base_vertex};
        packet.draw.size = sizeof(packet);
        packet.draw.operation = OSVGPU_WDDM_COMMAND_INDEXED_DRAW;
        return !osvgpu_indexed_draw_prepare(&packet, sizeof(packet), alloc, refs, pool->address,
            &pools, push, space, written, NULL);
    }
    if (sampled)
        return !osvgpu_encode_c997_textured_draw(d, &textures, alloc, refs, pool->address, push, space, written);
    return !osvgpu_encode_c997_draw(d, alloc, refs, push, space, written);
}
