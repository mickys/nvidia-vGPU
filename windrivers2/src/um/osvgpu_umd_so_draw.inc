typedef struct {
    osvgpu_umd_resource *resource;
    D3DKMT_HANDLE allocation;
    BYTE *data;
} osvgpu_so_mapping;

typedef struct {
    const osvgpu_umd_shader *shader;
    osvgpu_so_mapping *target;
    UINT cursor[4];
    UINT primitive_size, emitted;
    UINT64 needed, written;
    BOOL overflow;
    osvgpu_so_registers strip[3];
} osvgpu_so_capture;

static void osvgpu_so_write_primitive(osvgpu_so_capture *capture, const UINT vertex[3])
{
    ++capture->needed;
    if (capture->overflow) return;
    for (UINT slot = 0; slot < 4; ++slot) {
        const osvgpu_so_mapping *target = &capture->target[slot];
        const UINT bytes = capture->shader->so_stride[slot] * capture->primitive_size;
        if (target->resource && bytes > target->resource->desc.width - capture->cursor[slot]) {
            capture->overflow = TRUE;
            return;
        }
    }
    ++capture->written;
    for (UINT v = 0; v < capture->primitive_size; ++v) {
        UINT position[4];
        memcpy(position, capture->cursor, sizeof(position));
        for (UINT i = 0; i < capture->shader->so_count; ++i) {
            const D3D10DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY *entry = &capture->shader->so_entries[i];
            const UINT slot = entry->OutputSlot;
            BYTE *data = capture->target[slot].data;
            if (!data) continue;
            for (UINT c = 0; c < 4; ++c) {
                if (!(entry->RegisterMask & (1u << c))) continue;
                if (entry->RegisterIndex != UINT_MAX)
                    memcpy(data + position[slot],
                        &capture->strip[vertex[v]].reg[entry->RegisterIndex].word[c], sizeof(UINT));
                position[slot] += sizeof(UINT);
            }
        }
        for (UINT slot = 0; slot < 4; ++slot)
            if (capture->target[slot].data) capture->cursor[slot] += capture->shader->so_stride[slot];
    }
}

static void osvgpu_so_emit(void *context, const osvgpu_so_registers *vertex)
{
    osvgpu_so_capture *capture = context;
    const UINT size = capture->primitive_size;
    const UINT index = capture->emitted++;
    capture->strip[index % size] = *vertex;
    if (index + 1 < size) return;
    UINT order[3];
    for (UINT i = 0; i < size; ++i) order[i] = (index + 1 - size + i) % size;
    if (size == 3 && (index & 1)) {
        const UINT first = order[0];
        order[0] = order[1];
        order[1] = first;
    }
    osvgpu_so_write_primitive(capture, order);
}

static void osvgpu_so_cut(void *context)
{
    osvgpu_so_capture *capture = context;
    capture->emitted = 0;
}

static HRESULT osvgpu_so_lock(osvgpu_umd_device *device,
    osvgpu_so_mapping *mapping, osvgpu_umd_resource *resource, BOOL read)
{
    D3DDDICB_LOCK lock = {0};
    lock.hAllocation = resource->allocation;
    lock.Flags.LockEntire = TRUE;
    lock.Flags.ReadOnly = read;
    HRESULT status = device->callbacks->pfnLockCb(device->runtime_device.handle, &lock);
    if (SUCCEEDED(status)) {
        mapping->resource = resource;
        mapping->allocation = lock.hAllocation;
        mapping->data = lock.pData;
        if (!mapping->data) status = E_FAIL;
    }
    return status;
}

static HRESULT osvgpu_so_unlock(osvgpu_umd_device *device, const osvgpu_so_mapping *mapping)
{
    if (!mapping->allocation) return S_OK;
    D3DDDICB_UNLOCK unlock = {0};
    unlock.NumAllocations = 1;
    unlock.phAllocations = &mapping->allocation;
    return device->callbacks->pfnUnlockCb(device->runtime_device.handle, &unlock);
}

static UINT osvgpu_so_input_words(DXGI_FORMAT format)
{
    switch (format) {
    case DXGI_FORMAT_R32_FLOAT: case DXGI_FORMAT_R32_SINT: case DXGI_FORMAT_R32_UINT: return 1;
    case DXGI_FORMAT_R32G32_FLOAT: case DXGI_FORMAT_R32G32_SINT: case DXGI_FORMAT_R32G32_UINT: return 2;
    case DXGI_FORMAT_R32G32B32_FLOAT: case DXGI_FORMAT_R32G32B32_SINT:
    case DXGI_FORMAT_R32G32B32_UINT: return 3;
    case DXGI_FORMAT_R32G32B32A32_FLOAT: case DXGI_FORMAT_R32G32B32A32_SINT:
    case DXGI_FORMAT_R32G32B32A32_UINT: return 4;
    default: return 0;
    }
}

static BOOL osvgpu_so_float_input(DXGI_FORMAT format)
{
    return format == DXGI_FORMAT_R32_FLOAT || format == DXGI_FORMAT_R32G32_FLOAT ||
        format == DXGI_FORMAT_R32G32B32_FLOAT || format == DXGI_FORMAT_R32G32B32A32_FLOAT;
}

static void osvgpu_so_vertex(const osvgpu_umd_device *device, const osvgpu_umd_shader *shader,
    const osvgpu_so_mapping input[32], UINT vertex, UINT instance, UINT first_instance,
    osvgpu_so_registers *out)
{
    osvgpu_so_registers regs = {0};
    const osvgpu_umd_layout *layout = device->input_layout;
    for (UINT i = 0; layout && i < layout->count; ++i) {
        const D3D10DDIARG_INPUT_ELEMENT_DESC *element = &layout->elements[i];
        const UINT slot = element->InputSlot;
        if (!input[slot].data) continue;
        const UINT rate = element->InstanceDataStepRate;
        const UINT element_index = element->InputSlotClass == D3D10_DDI_INPUT_PER_INSTANCE_DATA ?
            first_instance + (rate ? instance / rate : 0) : vertex;
        const UINT64 offset = (UINT64)device->vertex_strides[slot] * element_index +
            device->vertex_offsets[slot] + (UINT64)element->AlignedByteOffset;
        const UINT width = input[slot].resource->desc.width;
        const UINT components = osvgpu_so_input_words(element->Format);
        osvgpu_so_vector *reg = &regs.reg[element->InputRegister];
        reg->word[3] = osvgpu_so_float_input(element->Format) ? 0x3f800000 : 1;
        if (offset <= width && components * sizeof(UINT) <= width - offset)
            memcpy(reg->word, input[slot].data + offset, components * sizeof(UINT));
    }
    osvgpu_so_machine machine = {.input = &regs};
    osvgpu_so_execute(shader->code, &machine);
    *out = machine.output;
}

static HRESULT osvgpu_capture_stream_output(osvgpu_umd_device *device,
    const osvgpu_umd_shader *so, UINT count, UINT first,
    BOOL indexed, INT base_vertex, UINT instances, UINT first_instance)
{
    const osvgpu_umd_shader *vs = device->shaders[OSVGPU_SHADER_VERTEX];
    const osvgpu_umd_layout *layout = device->input_layout;
    osvgpu_so_mapping input[32] = {0}, target[4] = {0}, indices = {0};
    osvgpu_so_capture capture = {.shader = so, .target = target};
    if (!vs || first > UINT_MAX - (count - 1) || !device->callbacks ||
        !device->callbacks->pfnLockCb || !device->callbacks->pfnUnlockCb)
        return DXGI_ERROR_UNSUPPORTED;
    if (first_instance > UINT_MAX - (instances - 1)) return DXGI_ERROR_UNSUPPORTED;
    const UINT index_bytes = device->index_format == DXGI_FORMAT_R16_UINT ? 2 :
        device->index_format == DXGI_FORMAT_R32_UINT ? 4 : 0;
    osvgpu_umd_resource *ib = device->index_buffer;
    const UINT64 index_start = (UINT64)first * index_bytes + device->index_offset;
    if (indexed && (!ib || !index_bytes ||
            index_start + (UINT64)count * index_bytes > ib->desc.width))
        return DXGI_ERROR_UNSUPPORTED;
    const UINT topology = device->topology;
    UINT size;
    switch (topology) {
    case D3D10_DDI_PRIMITIVE_TOPOLOGY_POINTLIST: size = 1; break;
    case D3D10_DDI_PRIMITIVE_TOPOLOGY_LINELIST:
    case D3D10_DDI_PRIMITIVE_TOPOLOGY_LINESTRIP: size = 2; break;
    case D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST:
    case D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP: size = 3; break;
    default: return DXGI_ERROR_UNSUPPORTED;
    }
    if (count < size) return S_OK;
    for (UINT slot = 0; slot < 4; ++slot)
        if (so->so_stride[slot] && !device->stream_outputs[slot]) return S_OK;
    const BOOL strip = topology == D3D10_DDI_PRIMITIVE_TOPOLOGY_LINESTRIP ||
        topology == D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP;
    osvgpu_so_registers vertices[3] = {0};
    osvgpu_so_machine preflight = {.input = vertices};
    if (!osvgpu_so_execute(vs->code, &preflight)) return DXGI_ERROR_UNSUPPORTED;
    capture.primitive_size = size;
    if (so->dwords) {
        preflight = (osvgpu_so_machine){.input = vertices, .input_vertices = size};
        if (!osvgpu_so_execute(so->code, &preflight) || preflight.input_primitive != size)
            return DXGI_ERROR_UNSUPPORTED;
        capture.primitive_size = (preflight.output_topology + 1) / 2;
    }
    for (UINT i = 0; layout && i < layout->count; ++i) {
        const D3D10DDIARG_INPUT_ELEMENT_DESC *element = &layout->elements[i];
        if (!osvgpu_so_input_words(element->Format))
            return DXGI_ERROR_UNSUPPORTED;
    }
    HRESULT status = osvgpu_submit_pending_render(device);
    if (FAILED(status)) return status;
    for (UINT i = 0; layout && i < layout->count && SUCCEEDED(status); ++i) {
        const UINT slot = layout->elements[i].InputSlot;
        osvgpu_umd_resource *r = device->vertex_buffers[slot];
        if (!r || input[slot].resource) continue;
        for (UINT j = 0; j < 4; ++j)
            if (device->stream_outputs[j] == r) status = DXGI_ERROR_UNSUPPORTED;
        /* A vertex buffer can feed several input slots with distinct strides.
         * Reuse the mapping and leave unlock ownership with the first slot. */
        for (UINT j = 0; j < 32; ++j) {
            if (input[j].resource == r) {
                input[slot].resource = r;
                input[slot].data = input[j].data;
                break;
            }
        }
        if (SUCCEEDED(status) && !input[slot].resource)
            status = osvgpu_so_lock(device, &input[slot], r, TRUE);
    }
    if (indexed && SUCCEEDED(status)) {
        for (UINT slot = 0; slot < 4; ++slot)
            if (device->stream_outputs[slot] == ib) status = DXGI_ERROR_UNSUPPORTED;
        for (UINT slot = 0; slot < 32; ++slot) {
            if (input[slot].resource != ib) continue;
            indices.resource = ib;
            indices.data = input[slot].data;
            break;
        }
        if (SUCCEEDED(status) && !indices.resource)
            status = osvgpu_so_lock(device, &indices, ib, TRUE);
    }
    for (UINT slot = 0; slot < 4 && SUCCEEDED(status); ++slot) {
        osvgpu_umd_resource *r = device->stream_outputs[slot];
        if (!r || !so->so_stride[slot]) continue;
        capture.cursor[slot] = r->so_filled;
        status = osvgpu_so_lock(device, &target[slot], r, FALSE);
    }
    if (SUCCEEDED(status)) {
        const UINT restart = index_bytes == 2 ? UINT16_MAX : UINT_MAX;
        for (UINT instance = 0; instance < instances; ++instance) {
            UINT assembled = 0, primitive = 0;
            osvgpu_so_registers ring[3];
            for (UINT i = 0; i < count; ++i) {
                UINT vertex = first + i;
                if (indexed) {
                    vertex = 0;
                    memcpy(&vertex, indices.data + index_start + (UINT64)i * index_bytes, index_bytes);
                    if (strip && vertex == restart) {
                        assembled = primitive = 0;
                        continue;
                    }
                    vertex += (UINT)base_vertex;
                }
                osvgpu_so_vertex(device, vs, input, vertex, instance, first_instance,
                    &ring[assembled++ % size]);
                if (assembled < size) continue;
                for (UINT v = 0; v < size; ++v) {
                    const UINT lane = size == 3 && strip && (primitive & 1) && v < 2 ? 1 - v : v;
                    vertices[v] = ring[(assembled - size + lane) % size];
                }
                osvgpu_so_cut(&capture);
                if (so->dwords) {
                    osvgpu_so_machine gs = {.input = vertices, .input_vertices = size,
                        .emit = osvgpu_so_emit, .cut = osvgpu_so_cut, .context = &capture};
                    osvgpu_so_execute(so->code, &gs);
                } else {
                    for (UINT v = 0; v < size; ++v) osvgpu_so_emit(&capture, &vertices[v]);
                }
                if (!strip) assembled = 0;
                ++primitive;
            }
        }
    }
    const HRESULT index_unlock = osvgpu_so_unlock(device, &indices);
    if (SUCCEEDED(status)) status = index_unlock;
    for (UINT slot = 0; slot < 4; ++slot) {
        HRESULT unlock = osvgpu_so_unlock(device, &target[slot]);
        if (SUCCEEDED(status) && SUCCEEDED(unlock) && target[slot].resource) {
            osvgpu_umd_resource *r = target[slot].resource;
            r->so_filled = capture.cursor[slot];
            /* If LockCb returned a different mapping, later CPU copies must
             * read the runtime allocation instead of the private upload pointer. */
            if (target[slot].data != r->pixels) r->gpu_referenced = TRUE;
        }
        if (SUCCEEDED(status)) status = unlock;
    }
    for (UINT slot = 0; slot < 32; ++slot) {
        HRESULT unlock = osvgpu_so_unlock(device, &input[slot]);
        if (SUCCEEDED(status)) status = unlock;
    }
    if (SUCCEEDED(status)) osvgpu_record_so_counts(device, capture.needed, capture.written);
    return status;
}

static BOOL osvgpu_stream_output_bound(const osvgpu_umd_device *device)
{
    for (UINT slot = 0; slot < 4; ++slot)
        if (device->stream_outputs[slot]) return TRUE;
    return FALSE;
}
