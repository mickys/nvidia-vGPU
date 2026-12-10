#include "osvgpu/draw.h"

static BOOL osvgpu_d3d12_vertex_allocation(struct osvgpu_d3d12_device *device,
    const D3D12DDI_VERTEX_BUFFER_VIEW *view, struct osvgpu_draw_allocation *alloc, UINT *offset)
{
    BOOL found = FALSE;
    AcquireSRWLockShared(&device->buffer_lock);
    for (const struct osvgpu_d3d12_resource *r = device->buffers; r; r = r->next_buffer) {
        const UINT64 base = r->backing->address + r->offset;
        if (view->BufferLocation < base || view->BufferLocation - base > r->bytes) continue;
        const UINT delta = (UINT)(view->BufferLocation - base);
        if (!view->SizeInBytes || view->SizeInBytes > r->bytes - delta) continue;
        *offset = delta;
        const UINT end = delta + view->SizeInBytes;
        *alloc = (struct osvgpu_draw_allocation){base, osvgpu_d3d12_align_bytes(r->bytes, OSVGPU_PAGE_BYTES),
            OSVGPU_UMD_RESOURCE_BUFFER, end, 1, end, 0};
        found = TRUE;
        break;
    }
    ReleaseSRWLockShared(&device->buffer_lock);
    return found;
}

static struct osvgpu_draw_allocation osvgpu_d3d12_program_allocation(
    const struct osvgpu_d3d12_program *program)
{
    return (struct osvgpu_draw_allocation){program->image->address, program->image->bytes,
        OSVGPU_UMD_RESOURCE_BUFFER, program->bytes, 1, program->bytes, 0};
}

static UINT osvgpu_d3d12_float_bits(FLOAT value)
{
    UINT bits;
    memcpy(&bits, &value, sizeof(bits));
    return bits;
}

#include "osvgpu_umd_d3d12_indexed.inc"

static void osvgpu_d3d12_record_draw(D3D12DDI_HCOMMANDLIST handle, UINT count,
    UINT instances, UINT first, UINT first_instance, BOOL indexed, INT base_vertex)
{
    struct osvgpu_d3d12_list *list = osvgpu_d3d12_list_from(handle);
    if (!list || FAILED(list->recording_error)) return;
    if (!count || !instances) return;
    if (!osvgpu_d3d12_target_ready(list) || !list->render_target.pDrvPrivate ||
        list->topology != D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST ||
        list->viewport_count != 1 || list->scissor_count != 1)
        goto unsupported;
    const struct osvgpu_d3d12_resource *rt = osvgpu_d3d12_resource_from(list->device, list->render_target);
    const struct osvgpu_d3d12_pipeline *p = list->pipeline.pDrvPrivate;
    if (!rt || !p || p->tag != OSVGPU_D3D12_GRAPHICS_PSO || !p->vertex.image || !p->pixel.image ||
        !p->layout.count || p->layout.count > 32 || !p->target_count || p->target_count > 2 || p->targets[0] != rt->format ||
        p->samples.Count != 1 || !(p->sample_mask & 1) ||
        p->depth.StencilEnable || (p->raster.FillMode != D3D12DDI_FILL_MODE_SOLID && p->raster.FillMode != D3D12DDI_FILL_MODE_WIREFRAME) ||
        !p->raster.DepthClipEnable || p->blend.AlphaToCoverageEnable)
        goto unsupported;
    struct osvgpu_draw_allocation alloc[OSVGPU_DRAW_MAX_ALLOCATIONS] = {
        osvgpu_d3d12_attachment(rt), osvgpu_d3d12_program_allocation(&p->vertex),
        osvgpu_d3d12_program_allocation(&p->pixel),
    };
    const D3D12DDI_VIEWPORT *v = &list->viewports[0];
    struct osvgpu_wddm_draw d = {
        .magic = OSVGPU_WDDM_COMMAND_MAGIC, .version = OSVGPU_WDDM_COMMAND_VERSION,
        .size = sizeof(d), .operation = OSVGPU_WDDM_COMMAND_DRAW, .target = 0, .vs = 1, .ps = 2,
        .vs_bytes = p->vertex.bytes - OSVGPU_SHADER_HEADER_BYTES,
        .ps_bytes = p->pixel.bytes - OSVGPU_SHADER_HEADER_BYTES,
        .vs_gprs = p->vertex.registers, .ps_gprs = p->pixel.registers,
        .width = rt->width, .height = rt->height, .pitch = rt->pitch, .format = alloc[0].format,
        .topology = list->topology, .first = first, .count = count, .instances = instances,
        .first_instance = first_instance, .attribute_count = p->layout.count, .flags = OSVGPU_DRAW_SCISSOR,
        .blend.write_mask = p->blend.RenderTarget[0].RenderTargetWriteMask,
        .viewport_scale = {osvgpu_d3d12_float_bits(v->Width / 2), osvgpu_d3d12_float_bits(-v->Height / 2),
            osvgpu_d3d12_float_bits(v->MaxDepth - v->MinDepth)},
        .viewport_offset = {osvgpu_d3d12_float_bits(v->TopLeftX + v->Width / 2),
            osvgpu_d3d12_float_bits(v->TopLeftY + v->Height / 2), osvgpu_d3d12_float_bits(v->MinDepth)},
        .depth_min = osvgpu_d3d12_float_bits(v->MinDepth), .depth_max = osvgpu_d3d12_float_bits(v->MaxDepth),
    };
    UINT refs = 3;
    UINT stream_map[32] = {0};
    for (UINT i = 0; i < p->layout.count; ++i) {
        const D3D12DDIARG_INPUT_ELEMENT_DESC *e = &p->layout.elements[i];
        if (e->InputSlot >= 32 || e->InputSlotClass > 1) goto unsupported;
        UINT slot = e->InputSlot;
        if (!stream_map[slot]) {
            const D3D12DDI_VERTEX_BUFFER_VIEW *vb = &list->vertices[slot];
            UINT offset;
            if (!osvgpu_d3d12_vertex_allocation(list->device, vb, &alloc[refs], &offset)) goto unsupported;
            d.buffers[d.buffer_count++] = (struct osvgpu_draw_buffer){refs++, offset, vb->StrideInBytes, 0};
            stream_map[slot] = d.buffer_count;
        }
        d.attributes[i] = (struct osvgpu_draw_attribute){e->InputRegister, stream_map[slot]-1,
            e->AlignedByteOffset, e->Format, e->InputSlotClass, e->InstanceDataStepRate};
    }
    if (p->raster.CullMode == D3D12DDI_CULL_MODE_FRONT) d.flags |= OSVGPU_DRAW_CULL_FRONT;
    if (p->raster.CullMode == D3D12DDI_CULL_MODE_BACK) d.flags |= OSVGPU_DRAW_CULL_BACK;
    if (p->raster.FrontCounterClockwise) d.flags |= OSVGPU_DRAW_FRONT_CCW;
    if (p->raster.FillMode == D3D12DDI_FILL_MODE_WIREFRAME) d.flags |= OSVGPU_DRAW_WIREFRAME;
    if (!osvgpu_d3d12_blend(&p->blend.RenderTarget[0], &d.blend)) goto unsupported;
    memcpy(d.scissor, list->scissors, sizeof(d.scissor));
    if (list->count + list->dispatch_count * OSVGPU_D3D12_DISPATCH_DWORDS + 1536 > OSVGPU_D3D12_LIST_DWORDS &&
        !osvgpu_d3d12_seal_chunk(list)) goto unsupported;
    UINT space = OSVGPU_D3D12_LIST_DWORDS - list->count - list->dispatch_count * OSVGPU_D3D12_DISPATCH_DWORDS;
    if (space < OSVGPU_C997_DRAW_MAX_DWORDS + 6) goto unsupported;
    UINT32 *push = list->words + list->count;
    /* The clear is a 2D operation. Drain it before the first raster write,
     * and drain C997 before a transition and readback use the 2D engine. */
    push[0] = 0x20016000u; push[1] = OSVGPU_TWOD_CLASS;
    push[2] = 0x20016044u; push[3] = 0;
    size_t written;
    if (!osvgpu_d3d12_encode_graphics(list, p, &d, alloc, refs, indexed, base_vertex,
            push + 4, space - 6, &written)) goto unsupported;
    push[4 + written] = 0x20010044u;
    push[5 + written] = 0;
    list->count += (UINT)written + 6;
    return;
unsupported:
    osvgpu_d3d12_unsupported_command(handle,
        indexed ? offsetof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0062, pfnDrawIndexedInstanced) :
        offsetof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0062, pfnDrawInstanced));
}

static void APIENTRY osvgpu_d3d12_draw(D3D12DDI_HCOMMANDLIST handle, UINT count,
    UINT instances, UINT first, UINT first_instance)
{
    osvgpu_d3d12_record_draw(handle, count, instances, first, first_instance, FALSE, 0);
}

static void APIENTRY osvgpu_d3d12_draw_indexed(D3D12DDI_HCOMMANDLIST handle, UINT count,
    UINT instances, UINT first, INT base_vertex, UINT first_instance)
{
    osvgpu_d3d12_record_draw(handle, count, instances, first, first_instance, TRUE, base_vertex);
}
