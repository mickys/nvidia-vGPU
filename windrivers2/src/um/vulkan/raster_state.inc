// SPDX-License-Identifier: MIT
// Rasterization state of the WDDM graphics path: cull mode, front face,
// triangle topology, the vertex binding, and VK_EXT_extended_dynamic_state.
// Included by osvgpu_vulkan_icd.cpp before spirv_graphics.inc.
//
// All of it needs a miniport with OSVGPU_UMD_FEATURE2_SPIRV_RASTER_STATE.
// Without that bit the graphics path keeps its fixed profile (triangle list,
// cull none, vertex offset zero) and the extension is neither listed nor
// dispatched.
//
// The D16 path resolves depth test, write, comparison and bias for each
// recorded draw. Color-only draws consume no depth or stencil state. The D16
// path exposes neither a stencil attachment nor depth bounds testing.

static bool physical_raster_enabled(VkPhysicalDevice physical)
{
    return osvgpu_raster_discovery &&
        physical_graphics_enabled(physical, true, true, true, true, true);
}

// What enumeration and instance lookup offer. VK_EXT_extended_dynamic_state
// depends on VK_KHR_get_physical_device_properties2 for this Vulkan 1.0 device,
// so an instance without it is offered nothing.
static bool raster_extension_available(VkPhysicalDevice physical)
{
    return physical->instance->properties2_enabled && physical_raster_enabled(physical);
}

static bool raster_enabled(VkDevice device)
{
    return graphics_enabled(device) && device->transfer->backend.spirv_raster_state;
}

static bool raster_triangle_topology(VkPrimitiveTopology topology)
{
    return topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST ||
        topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP ||
        topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
}

// The mask bit of a dynamic state of VK_EXT_extended_dynamic_state, or 64.
static uint32_t raster_extended_dynamic_bit(VkDynamicState state)
{
    switch (state) {
    case VK_DYNAMIC_STATE_CULL_MODE: return OSVGPU_DYN_CULL_MODE;
    case VK_DYNAMIC_STATE_FRONT_FACE: return OSVGPU_DYN_FRONT_FACE;
    case VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY: return OSVGPU_DYN_PRIMITIVE_TOPOLOGY;
    case VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT: return OSVGPU_DYN_VIEWPORT_COUNT;
    case VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT: return OSVGPU_DYN_SCISSOR_COUNT;
    case VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE: return osvgpu_raster_binding_stride;
    case VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE: return OSVGPU_DYN_DEPTH_TEST_ENABLE;
    case VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE: return OSVGPU_DYN_DEPTH_WRITE_ENABLE;
    case VK_DYNAMIC_STATE_DEPTH_COMPARE_OP: return OSVGPU_DYN_DEPTH_COMPARE_OP;
    case VK_DYNAMIC_STATE_DEPTH_BOUNDS_TEST_ENABLE:
        return OSVGPU_DYN_DEPTH_BOUNDS_TEST_ENABLE;
    case VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE: return OSVGPU_DYN_STENCIL_TEST_ENABLE;
    case VK_DYNAMIC_STATE_STENCIL_OP: return osvgpu_raster_stencil_op;
    default: return 64;
    }
}

// The mask bit of the Vulkan 1.0 dynamic states other than viewport and
// scissor, or 64. A colour-only triangle pipeline may declare any of them. The
// output state profile consumes the line width and the blend constants
// (vulkan/output_state.inc); nothing consumes the others, as there is no depth
// or stencil attachment.
static uint32_t raster_core_dynamic_bit(VkDynamicState state)
{
    switch (state) {
    case VK_DYNAMIC_STATE_LINE_WIDTH: return OSVGPU_DYN_LINE_WIDTH;
    case VK_DYNAMIC_STATE_DEPTH_BIAS: return OSVGPU_DYN_DEPTH_BIAS;
    case VK_DYNAMIC_STATE_BLEND_CONSTANTS: return OSVGPU_DYN_BLEND_CONSTANTS;
    case VK_DYNAMIC_STATE_DEPTH_BOUNDS: return OSVGPU_DYN_DEPTH_BOUNDS;
    case VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK: return osvgpu_raster_stencil_compare_mask;
    case VK_DYNAMIC_STATE_STENCIL_WRITE_MASK: return osvgpu_raster_stencil_write_mask;
    case VK_DYNAMIC_STATE_STENCIL_REFERENCE: return osvgpu_raster_stencil_reference;
    default: return 64;
    }
}

// Reads the pipeline's dynamic state list. "gates" says what the miniport and
// the device's extensions and features allow.
static bool raster_dynamic_states(const VkGraphicsPipelineCreateInfo &info,
    const osvgpu_pipeline_gates &gates, bool &dynamic_viewport, bool &dynamic_scissor,
    osvgpu_pipeline_raster &fixed, uint32_t restriction_enabled,
    osvgpu_pipeline_fragment_state &fragment)
{
    const auto *dynamic = info.pDynamicState;
    if (!dynamic) return true;
    // Each state at most once, which the checks below enforce.
    if (!skip_create_info_chain(dynamic->pNext) || dynamic->flags || dynamic->dynamicStateCount > 64 ||
        (dynamic->dynamicStateCount && !dynamic->pDynamicStates))
        return false;
    bool plain_viewport = false, plain_scissor = false;
    for (uint32_t i = 0; i < dynamic->dynamicStateCount; ++i) {
        const VkDynamicState state = dynamic->pDynamicStates[i];
        if (state == VK_DYNAMIC_STATE_VIEWPORT) {
            if (plain_viewport) return false;
            plain_viewport = true;
        } else if (state == VK_DYNAMIC_STATE_SCISSOR) {
            if (plain_scissor) return false;
            plain_scissor = true;
        } else {
            uint32_t bit = raster_core_dynamic_bit(state);
            if (bit == 64 && gates.extended_dynamic) bit = raster_extended_dynamic_bit(state);
            if (bit == 64) bit = output_dynamic_bit(state, gates);
            if (bit == 64) {
                bool handled = false;
                if (!restriction_dynamic_state(state, restriction_enabled, fragment, handled) || !handled)
                    return false;
                continue;
            }
            if (fixed.is_dynamic(bit)) return false;
            fixed.dynamic |= uint64_t{1} << bit;
        }
    }
    const bool viewport_count = fixed.is_dynamic(OSVGPU_DYN_VIEWPORT_COUNT);
    const bool scissor_count = fixed.is_dynamic(OSVGPU_DYN_SCISSOR_COUNT);
    if ((plain_viewport && viewport_count) || (plain_scissor && scissor_count)) return false;
    dynamic_viewport = plain_viewport || viewport_count;
    dynamic_scissor = plain_scissor || scissor_count;
    return true;
}

// The static values the pipeline keeps. A draw reads them only for the states
// the pipeline does not leave dynamic (resolve_draw_depth_bias checks them).
static void raster_depth_bias_values(
    const VkPipelineRasterizationStateCreateInfo &rasterization, osvgpu_pipeline_raster &fixed)
{
    fixed.depth_bias_enable = rasterization.depthBiasEnable != VK_FALSE;
    fixed.depth_bias_constant = rasterization.depthBiasConstantFactor;
    fixed.depth_bias_clamp = rasterization.depthBiasClamp;
    fixed.depth_bias_slope = rasterization.depthBiasSlopeFactor;
}

// The static values the pipeline keeps. Without the raster profile only the
// original fixed state is accepted.
static bool raster_pipeline_values(const VkPipelineInputAssemblyStateCreateInfo &assembly,
    const VkPipelineRasterizationStateCreateInfo &rasterization, bool raster,
    osvgpu_pipeline_raster &fixed)
{
    fixed.topology = assembly.topology;
    if (!raster)
        return assembly.topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST &&
            !rasterization.cullMode;
    // A dynamic topology stays in the static topology's class.
    const bool points = OSVGPU_INTERNAL_POINT_LIST &&
        assembly.topology == VK_PRIMITIVE_TOPOLOGY_POINT_LIST &&
        !fixed.is_dynamic(OSVGPU_DYN_PRIMITIVE_TOPOLOGY) && !assembly.primitiveRestartEnable;
    if (!points && !raster_triangle_topology(assembly.topology)) return false;
    if (!fixed.is_dynamic(OSVGPU_DYN_CULL_MODE)) {
        if (rasterization.cullMode & ~VkCullModeFlags{VK_CULL_MODE_FRONT_AND_BACK})
            return false;
        fixed.cull_mode = rasterization.cullMode;
    }
    if (!fixed.is_dynamic(OSVGPU_DYN_FRONT_FACE)) {
        if (rasterization.frontFace != VK_FRONT_FACE_COUNTER_CLOCKWISE &&
            rasterization.frontFace != VK_FRONT_FACE_CLOCKWISE)
            return false;
        fixed.front_face = rasterization.frontFace;
    }
    return true;
}

// A successful bind makes the dynamic values of the pipeline's static states
// undefined, so a later pipeline that wants one needs it set again.
static void raster_bind_pipeline(VkCommandBuffer buffer, const osvgpu_pipeline_raster &fixed)
{
    if (!fixed.is_dynamic(osvgpu_raster_binding_stride))
        buffer->graphics_binding.stride_set = false;
    auto *state = buffer->dynamic_state;
    if (!state) return;
    if (output_enabled(buffer->owner)) output_bind_pipeline(*state, fixed);
    static const osvgpu_dynamic_bit bits[] = {OSVGPU_DYN_CULL_MODE, OSVGPU_DYN_FRONT_FACE,
        OSVGPU_DYN_PRIMITIVE_TOPOLOGY, OSVGPU_DYN_VIEWPORT_COUNT, OSVGPU_DYN_SCISSOR_COUNT,
        OSVGPU_DYN_DEPTH_TEST_ENABLE, OSVGPU_DYN_DEPTH_WRITE_ENABLE,
        OSVGPU_DYN_DEPTH_COMPARE_OP, OSVGPU_DYN_DEPTH_BOUNDS_TEST_ENABLE,
        OSVGPU_DYN_STENCIL_TEST_ENABLE, OSVGPU_DYN_DEPTH_BIAS};
    for (const auto bit : bits)
        if (!fixed.is_dynamic(bit)) state->valid &= ~(uint64_t{1} << bit);
    if (!fixed.is_dynamic(osvgpu_raster_stencil_op)) state->stencil_op_faces = 0;
}

struct osvgpu_raster_draw {
    osvgpu_spirv_raster_state packet;
    osvgpu_spirv_output_state output; // vulkan/output_state.inc
    bool discard, restart;
    bool uses_output; // The output state differs from the fixed profile.
    uint32_t stride;
    bool uses_packet; // The state differs from the fixed profile.
    bool empty;       // Valid, and produces no fragments.
};

// The raster state of a draw with this pipeline. False means a state the
// pipeline leaves dynamic has not been set, or has a value this device cannot
// draw. The depth and stencil states have no consumer (see the top comment).
static bool raster_resolve_draw(VkCommandBuffer buffer, const osvgpu_pipeline_raster &fixed,
    osvgpu_raster_draw &draw)
{
    const auto *state = buffer->dynamic_state;
    bool discard = false;
    if (!output_resolve_discard(state, fixed, discard)) return false;
    // A discarded draw rasterizes nothing, so the viewport state is not needed.
    static const osvgpu_dynamic_bit required[] = {OSVGPU_DYN_CULL_MODE,
        OSVGPU_DYN_FRONT_FACE, OSVGPU_DYN_PRIMITIVE_TOPOLOGY, OSVGPU_DYN_VIEWPORT_COUNT,
        OSVGPU_DYN_SCISSOR_COUNT};
    for (uint32_t i = 0; i < (discard ? 3u : 5u); ++i)
        if (fixed.is_dynamic(required[i]) && (!state || !state->is_set(required[i])))
            return false;
    // maxViewports is one.
    if (!discard &&
        ((fixed.is_dynamic(OSVGPU_DYN_VIEWPORT_COUNT) && state->viewport_count != 1) ||
         (fixed.is_dynamic(OSVGPU_DYN_SCISSOR_COUNT) && state->scissor_count != 1)))
        return false;
    const VkCullModeFlags cull = fixed.is_dynamic(OSVGPU_DYN_CULL_MODE) ?
        state->cull_mode : fixed.cull_mode;
    const VkFrontFace face = fixed.is_dynamic(OSVGPU_DYN_FRONT_FACE) ?
        state->front_face : fixed.front_face;
    const VkPrimitiveTopology topology = fixed.is_dynamic(OSVGPU_DYN_PRIMITIVE_TOPOLOGY) ?
        state->primitive_topology : fixed.topology;
    const bool points = OSVGPU_INTERNAL_POINT_LIST && topology == VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    if (!points && !raster_triangle_topology(topology)) return false;
    draw = {};
    draw.stride = fixed.stride;
    if (fixed.is_dynamic(osvgpu_raster_binding_stride)) {
        if (!buffer->graphics_binding.stride_set) return false;
        draw.stride = buffer->graphics_binding.stride;
    }
    draw.discard = discard;
    draw.output.blend.write_mask = 15;
    if (output_enabled(buffer->owner)) {
        if (!output_resolve_draw(state, fixed, buffer->owner->output_features, discard,
                topology, draw.restart, draw.output))
            return false;
        draw.uses_output = !discard && (draw.output.polygon_mode ||
            draw.output.blend.enable || draw.output.blend.write_mask != 15);
    }
    // With stride zero all vertices coincide, so every triangle has no area. In
    // line and point mode such a triangle would still produce fragments.
    draw.empty = discard || (!points && (cull == VK_CULL_MODE_FRONT_AND_BACK ||
        (!draw.stride && !draw.output.polygon_mode)));
    // The front face matters only while something is culled.
    if (cull && !points) {
        draw.packet.flags =
            ((cull & VK_CULL_MODE_FRONT_BIT) ? OSVGPU_SPIRV_RASTER_CULL_FRONT : 0u) |
            ((cull & VK_CULL_MODE_BACK_BIT) ? OSVGPU_SPIRV_RASTER_CULL_BACK : 0u) |
            (face == VK_FRONT_FACE_COUNTER_CLOCKWISE ? OSVGPU_SPIRV_RASTER_FRONT_CCW : 0u);
    }
    draw.packet.topology =
        points ? OSVGPU_SPIRV_TOPOLOGY_POINT_LIST :
        topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP ?
            OSVGPU_SPIRV_TOPOLOGY_TRIANGLE_STRIP :
        topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN ?
            OSVGPU_SPIRV_TOPOLOGY_TRIANGLE_FAN : OSVGPU_SPIRV_TOPOLOGY_TRIANGLE_LIST;
    draw.packet.vertex_offset = static_cast<uint32_t>(buffer->graphics_binding.offset);
    draw.uses_packet = draw.packet.flags || draw.packet.topology ||
        draw.packet.vertex_offset;
    return true;
}

// Binding zero is the only binding (maxVertexInputBindings is one). Only the
// rules of the bind commands are checked here. Whether the bound offset and
// stride can be fetched from is a rule of the draw that consumes them
// (record_graphics_draw), and a later bind replaces them before that.
static void record_vertex_binding(VkCommandBuffer buffer, uint32_t first, uint32_t count,
    const VkBuffer *buffers, const VkDeviceSize *offsets, const VkDeviceSize *sizes,
    const VkDeviceSize *strides, bool binding2)
{
    if (!command_buffer_recording(buffer)) return;
    // vkCmdBindVertexBuffers2 permits an empty range without size and stride
    // arrays; it binds nothing.
    if (binding2 && !first && !count && !sizes && !strides) return;
    if (first || count != 1 || !buffers || !offsets || !buffers[0] ||
        buffers[0]->owner != buffer->owner ||
        !(buffers[0]->usage & VK_BUFFER_USAGE_VERTEX_BUFFER_BIT) ||
        offsets[0] >= buffers[0]->size) {
        buffer->bad_command = true;
        return;
    }
    VkDeviceSize end = buffers[0]->size;
    if (sizes && sizes[0] != VK_WHOLE_SIZE) {
        if (sizes[0] > buffers[0]->size - offsets[0]) {
            buffer->bad_command = true;
            return;
        }
        end = offsets[0] + sizes[0];
    }
    // maxVertexInputBindingStride is 16.
    if (strides && strides[0] > 16) {
        buffer->bad_command = true;
        return;
    }
    buffer->graphics_vertices = buffers[0];
    buffer->graphics_binding.offset = offsets[0];
    buffer->graphics_binding.end = end;
    if (strides) {
        buffer->graphics_binding.stride = static_cast<uint32_t>(strides[0]);
        buffer->graphics_binding.stride_set = true;
    }
}

static VKAPI_ATTR void VKAPI_CALL cmd_bind_vertex_buffers2_raster(VkCommandBuffer buffer,
    uint32_t first, uint32_t count, const VkBuffer *buffers, const VkDeviceSize *offsets,
    const VkDeviceSize *sizes, const VkDeviceSize *strides)
{
    record_vertex_binding(buffer, first, count, buffers, offsets, sizes, strides, true);
}
static_assert(__is_same(decltype(&cmd_bind_vertex_buffers2_raster), PFN_vkCmdBindVertexBuffers2EXT),
    "vkCmdBindVertexBuffers2EXT");

// The suffixed commands of VK_EXT_extended_dynamic_state. Eleven of them are
// dynamic state setters; the Vulkan 1.3 names stay absent on this 1.0 device.
static PFN_vkVoidFunction extended_dynamic_command(const char *name)
{
    if (!std::strcmp(name, "vkCmdBindVertexBuffers2EXT"))
        return reinterpret_cast<PFN_vkVoidFunction>(cmd_bind_vertex_buffers2_raster);
    return dynamic_state_proc(name, osvgpu_dynamic_group_eds1);
}

static PFN_vkVoidFunction raster_device_proc(VkDevice device, const char *name)
{
    return (device->dynamic_state_groups & osvgpu_dynamic_group_eds1) ?
        extended_dynamic_command(name) : nullptr;
}

// vkGetInstanceProcAddr resolves them once a device can enable the extension.
static PFN_vkVoidFunction raster_instance_proc(VkInstance instance, const char *name)
{
    const auto command = extended_dynamic_command(name);
    if (!command) return nullptr;
    if (!osvgpu_raster_discovery || !instance) return nullptr;
    discovery_lock_guard guard(instance->discovery_lock);
    if (discover_instance_adapters(instance) != VK_SUCCESS) return nullptr;
    for (uint32_t i = 0; i < instance->physical_count; ++i) {
        auto *physical = instance->physical_devices[i];
        if (physical->seen_generation == instance->adapter_generation &&
            raster_extension_available(physical)) return command;
    }
    return nullptr;
}

// vkGetPhysicalDeviceFeatures2: the extension requires its one feature.
[[maybe_unused]] static void raster_report_features(VkPhysicalDevice physical, void *next)
{
    if (!skip_create_info_chain(next)) return;
    for (auto *chain = static_cast<VkBaseOutStructure *>(next); chain; chain = chain->pNext)
        if (chain->sType ==
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT)
            reinterpret_cast<VkPhysicalDeviceExtendedDynamicStateFeaturesEXT *>(chain)->
                extendedDynamicState = physical_raster_enabled(physical) ? VK_TRUE : VK_FALSE;
}
