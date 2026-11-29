// SPDX-License-Identifier: MIT
// Output state of the WDDM graphics path: rasterizer discard, primitive
// restart, polygon mode, the colour blend of the single target, and
// VK_EXT_extended_dynamic_state2 and 3. Included by osvgpu_vulkan_icd.cpp
// before raster_state.inc.
//
// All of it needs a miniport with OSVGPU_UMD_FEATURE2_SPIRV_OUTPUT_STATE (which
// implies the raster state capability). Without that bit pipelines keep the
// fixed profile (fill, no blend, all channels written, no restart, no discard),
// neither extension is listed or dispatched, and fillModeNonSolid stays FALSE.
//
// VK_EXT_extended_dynamic_state2. extendedDynamicState2 is TRUE; the logic op
// and patch control point features are FALSE. Rasterizer discard produces no
// fragments and this driver has no vertex-stage side effect (no transform
// feedback, no vertex stores, no pipeline statistics), so a discarded draw is
// not submitted. Depth bias changes only fragment depth, which nothing reads
// without a depth attachment. A D16 draw with the depth test enabled consumes
// the enable value (resolve_draw_depth_bias in spirv_graphics.inc).
//
// VK_EXT_extended_dynamic_state3. Only the polygon mode, blend enable, blend
// equation and write mask features are TRUE. The extension's other commands
// that need no further extension are dispatched, record their value, and no
// pipeline can declare their state dynamic.
//
// vkCmdSetLineWidth: wideLines is FALSE, so one is the only line width.

static bool physical_output_enabled(VkPhysicalDevice physical)
{
    return osvgpu_raster_discovery &&
        physical_graphics_enabled(physical, true, true, true, true, true, true);
}

static bool output_enabled(VkDevice device)
{
    return raster_enabled(device) && device->transfer->backend.spirv_output_state;
}

// Core features a device request may enable. False for any other feature.
static bool read_graphics_core_features(VkPhysicalDevice physical,
    const VkPhysicalDeviceFeatures &requested, uint32_t &draw_features, uint32_t &output_features)
{
    VkPhysicalDeviceFeatures rest = requested;
#ifndef OSVGPU_DYNAMIC_STATE_FIXTURE
    if (rest.drawIndirectFirstInstance == VK_TRUE && physical_instancing_enabled(physical))
        rest.drawIndirectFirstInstance = VK_FALSE;
#endif
    if (rest.fillModeNonSolid == VK_TRUE && physical_output_enabled(physical)) {
        output_features |= osvgpu_output_fill_mode_non_solid;
        rest.fillModeNonSolid = VK_FALSE;
    }
    return osvgpu_read_core_features(physical, rest, draw_features);
}

static void output_get_core_features(VkPhysicalDevice physical, VkPhysicalDeviceFeatures &out)
{
    if (physical_output_enabled(physical)) out.fillModeNonSolid = VK_TRUE;
}

#ifndef OSVGPU_DYNAMIC_STATE_FIXTURE
// The extension feature structures of a device request. "ds2" and "ds3" are
// set when a feature of that extension was requested. False for a feature this
// device does not offer. Other structures are not an error.
[[maybe_unused]] static bool output_requested_features(const VkBaseInStructure &node, uint32_t &enabled,
    bool &ds2, bool &ds3, bool fragment_supported)
{
    if (node.sType ==
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_2_FEATURES_EXT) {
        const auto &f = reinterpret_cast<
            const VkPhysicalDeviceExtendedDynamicState2FeaturesEXT &>(node);
        if (f.extendedDynamicState2LogicOp || f.extendedDynamicState2PatchControlPoints ||
            f.extendedDynamicState2 > VK_TRUE)
            return false;
        if (f.extendedDynamicState2) {
            enabled |= osvgpu_output_dynamic_state2;
            ds2 = true;
        }
    } else if (node.sType ==
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT) {
        VkPhysicalDeviceExtendedDynamicState3FeaturesEXT rest;
        std::memcpy(&rest, &node, sizeof(rest));
        const struct { VkBool32 *requested; uint32_t bit; } offered[] = {
            {&rest.extendedDynamicState3ColorBlendEnable, osvgpu_output_ds3_blend_enable},
            {&rest.extendedDynamicState3ColorBlendEquation, osvgpu_output_ds3_blend_equation},
            {&rest.extendedDynamicState3ColorWriteMask, osvgpu_output_ds3_write_mask},
            {&rest.extendedDynamicState3PolygonMode, osvgpu_output_ds3_polygon_mode}};
        for (const auto &item : offered) {
            if (*item.requested == VK_TRUE) {
                enabled |= item.bit;
                ds3 = true;
                *item.requested = VK_FALSE;
            }
        }
        if (fragment_supported && rest.extendedDynamicState3SampleMask == VK_TRUE)
            rest.extendedDynamicState3SampleMask = VK_FALSE;
        // Everything after sType and pNext is a VkBool32.
        const size_t first = offsetof(VkPhysicalDeviceExtendedDynamicState3FeaturesEXT,
            extendedDynamicState3TessellationDomainOrigin);
        const size_t end = offsetof(VkPhysicalDeviceExtendedDynamicState3FeaturesEXT,
            extendedDynamicState3ShadingRateImageEnable) + sizeof(VkBool32);
        const auto *bytes = reinterpret_cast<const unsigned char *>(&rest);
        for (size_t at = first; at < end; ++at)
            if (bytes[at]) return false;
    }
    return true;
}

// vkGetPhysicalDeviceFeatures2 and vkGetPhysicalDeviceProperties2.
static void output_report_features(VkPhysicalDevice physical, void *next)
{
    if (!skip_create_info_chain(next)) return;
    const VkBool32 capable = physical_output_enabled(physical) ? VK_TRUE : VK_FALSE;
    for (auto *chain = static_cast<VkBaseOutStructure *>(next); chain; chain = chain->pNext) {
        if (chain->sType ==
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_2_FEATURES_EXT) {
            auto *f = reinterpret_cast<VkPhysicalDeviceExtendedDynamicState2FeaturesEXT *>(chain);
            f->extendedDynamicState2 = capable;
            f->extendedDynamicState2LogicOp = VK_FALSE;
            f->extendedDynamicState2PatchControlPoints = VK_FALSE;
        } else if (chain->sType ==
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT) {
            auto *f = reinterpret_cast<VkPhysicalDeviceExtendedDynamicState3FeaturesEXT *>(chain);
            void *const after = f->pNext;
            *f = {};
            f->sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT;
            f->pNext = after;
            f->extendedDynamicState3ColorBlendEnable = capable;
            f->extendedDynamicState3ColorBlendEquation = capable;
            f->extendedDynamicState3ColorWriteMask = capable;
            f->extendedDynamicState3PolygonMode = capable;
        }
    }
}
#endif

static void output_report_property(VkPhysicalDevice physical, VkBaseOutStructure *node)
{
    if (node->sType ==
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_PROPERTIES_EXT &&
        physical_output_enabled(physical))
        reinterpret_cast<VkPhysicalDeviceExtendedDynamicState3PropertiesEXT *>(node)->
            dynamicPrimitiveTopologyUnrestricted = VK_FALSE;
}

// What a pipeline may use, from its device.
struct osvgpu_pipeline_gates {
    bool raster, extended_dynamic; // vulkan/raster_state.inc
    bool output;                   // The miniport has the output state profile.
    uint32_t features;             // osvgpu_output_* the device enabled.
    bool depth_bias;               // The miniport can bias a D16 draw.
};

static osvgpu_pipeline_gates pipeline_gates(VkDevice device)
{
    return {raster_enabled(device),
        (device->dynamic_state_groups & osvgpu_dynamic_group_eds1) != 0,
        output_enabled(device), device->output_features,
        graphics_enabled(device) && device->transfer->backend.spirv_depth_bias};
}

// The mask bit of a dynamic state of the two extensions, or 64. Each needs its
// extension's feature. (Blend constants and line width are core states, which
// vulkan/raster_state.inc reads for every pipeline.)
static uint32_t output_dynamic_bit(VkDynamicState state, const osvgpu_pipeline_gates &gates)
{
    if (!gates.output) return 64;
    uint32_t bit = 64, needs = 0;
    switch (state) {
    case VK_DYNAMIC_STATE_RASTERIZER_DISCARD_ENABLE:
        bit = OSVGPU_DYN_RASTERIZER_DISCARD_ENABLE;
        needs = osvgpu_output_dynamic_state2;
        break;
    case VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE:
        bit = OSVGPU_DYN_DEPTH_BIAS_ENABLE;
        needs = osvgpu_output_dynamic_state2;
        break;
    case VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE:
        bit = OSVGPU_DYN_PRIMITIVE_RESTART_ENABLE;
        needs = osvgpu_output_dynamic_state2;
        break;
    case VK_DYNAMIC_STATE_POLYGON_MODE_EXT:
        bit = OSVGPU_DYN_POLYGON_MODE;
        needs = osvgpu_output_ds3_polygon_mode;
        break;
    case VK_DYNAMIC_STATE_COLOR_BLEND_ENABLE_EXT:
        bit = osvgpu_raster_color_blend_enable;
        needs = osvgpu_output_ds3_blend_enable;
        break;
    case VK_DYNAMIC_STATE_COLOR_BLEND_EQUATION_EXT:
        bit = osvgpu_raster_color_blend_equation;
        needs = osvgpu_output_ds3_blend_equation;
        break;
    case VK_DYNAMIC_STATE_COLOR_WRITE_MASK_EXT:
        bit = osvgpu_raster_color_write_mask;
        needs = osvgpu_output_ds3_write_mask;
        break;
    default: break;
    }
    return (gates.features & needs) ? bit : 64;
}

// A Vulkan blend factor as the D3D code of struct osvgpu_draw_blend, or 0. The
// dual source factors need dualSrcBlend, which is FALSE. In the alpha equation a
// colour factor means that factor's alpha component.
static uint32_t output_blend_factor(VkBlendFactor factor, bool alpha)
{
    switch (factor) {
    case VK_BLEND_FACTOR_ZERO: return 1;
    case VK_BLEND_FACTOR_ONE: return 2;
    case VK_BLEND_FACTOR_SRC_COLOR: return alpha ? 5 : 3;
    case VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR: return alpha ? 6 : 4;
    case VK_BLEND_FACTOR_SRC_ALPHA: return 5;
    case VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA: return 6;
    case VK_BLEND_FACTOR_DST_ALPHA: return 7;
    case VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA: return 8;
    case VK_BLEND_FACTOR_DST_COLOR: return alpha ? 7 : 9;
    case VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR: return alpha ? 8 : 10;
    // One in the alpha equation.
    case VK_BLEND_FACTOR_SRC_ALPHA_SATURATE: return alpha ? 2 : 11;
    // 14 and 15 take the constant of the channel they scale; 20 and 21 take
    // the constant's alpha for the colour channels.
    case VK_BLEND_FACTOR_CONSTANT_COLOR: return 14;
    case VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR: return 15;
    case VK_BLEND_FACTOR_CONSTANT_ALPHA: return alpha ? 14 : 20;
    case VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA: return alpha ? 15 : 21;
    default: return 0;
    }
}

static bool output_blend_uses_constant(VkBlendFactor factor)
{
    return factor >= VK_BLEND_FACTOR_CONSTANT_COLOR &&
        factor <= VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
}

// One equation of an enabled blend. False for an operation or factor that this
// device does not have. Minimum and maximum ignore their factors.
static bool output_blend_equation(VkBlendOp op, VkBlendFactor source,
    VkBlendFactor destination, bool alpha, uint32_t &wire_op, uint32_t &wire_source,
    uint32_t &wire_destination, bool &constants)
{
    if (static_cast<uint32_t>(op) > VK_BLEND_OP_MAX) return false;
    wire_op = static_cast<uint32_t>(op) + 1;
    wire_source = output_blend_factor(source, alpha);
    wire_destination = output_blend_factor(destination, alpha);
    if (!wire_source || !wire_destination) return false;
    if (op == VK_BLEND_OP_MIN || op == VK_BLEND_OP_MAX)
        wire_source = wire_destination = 2;
    else
        constants |= output_blend_uses_constant(source) ||
            output_blend_uses_constant(destination);
    return true;
}

static bool output_static_equation(const VkPipelineColorBlendAttachmentState &a)
{
    uint32_t unused[3];
    bool constants = false;
    return output_blend_equation(a.colorBlendOp, a.srcColorBlendFactor,
            a.dstColorBlendFactor, false, unused[0], unused[1], unused[2], constants) &&
        output_blend_equation(a.alphaBlendOp, a.srcAlphaBlendFactor,
            a.dstAlphaBlendFactor, true, unused[0], unused[1], unused[2], constants);
}

// The profile of a miniport without the capability.
static osvgpu_pipeline_output output_default_pipeline()
{
    osvgpu_pipeline_output output{};
    output.blend.colorWriteMask = 15;
    return output;
}

// The rasterization, input assembly and colour blend values a pipeline keeps on
// a capable miniport. "fixed.dynamic" and "fixed.topology" are already read.
static bool output_pipeline_values(const VkGraphicsPipelineCreateInfo &info,
    const osvgpu_pipeline_gates &gates, osvgpu_pipeline_raster &fixed)
{
    const auto &raster = *info.pRasterizationState;
    const auto &assembly = *info.pInputAssemblyState;
    auto &out = fixed.output;
    out = output_default_pipeline();
    if (gates.features & osvgpu_output_depth_clip_enable) {
        if (walk_create_info_chain(raster.pNext, [&](const VkBaseInStructure &node) {
                if (node.sType != VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_DEPTH_CLIP_STATE_CREATE_INFO_EXT)
                    return VK_SUCCESS;
                const auto &clip = reinterpret_cast<
                    const VkPipelineRasterizationDepthClipStateCreateInfoEXT &>(node);
                if (clip.flags || clip.depthClipEnable > VK_TRUE) return VK_ERROR_FEATURE_NOT_PRESENT;
                out.no_depth_clip = clip.depthClipEnable == VK_FALSE;
                return VK_SUCCESS;
            }) != VK_SUCCESS)
            return false;
    }
    if (!fixed.is_dynamic(OSVGPU_DYN_RASTERIZER_DISCARD_ENABLE))
        out.discard = raster.rasterizerDiscardEnable != VK_FALSE;
    if (!fixed.is_dynamic(OSVGPU_DYN_PRIMITIVE_RESTART_ENABLE) &&
        assembly.primitiveRestartEnable) {
        // Restart of a list topology needs primitiveTopologyListRestart.
        if (assembly.topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST &&
            !fixed.is_dynamic(OSVGPU_DYN_PRIMITIVE_TOPOLOGY) &&
            !(gates.features & osvgpu_output_list_restart))
            return false;
        out.restart = true;
    }
    // Static rasterizer discard: the fragment output state is ignored.
    if (out.discard) return true;
    if (!fixed.is_dynamic(OSVGPU_DYN_POLYGON_MODE)) {
        if (raster.polygonMode != VK_POLYGON_MODE_FILL &&
            !((raster.polygonMode == VK_POLYGON_MODE_LINE ||
                    raster.polygonMode == VK_POLYGON_MODE_POINT) &&
                (gates.features & osvgpu_output_fill_mode_non_solid)))
            return false;
        out.polygon_mode = raster.polygonMode;
    }
    const auto *blend = info.pColorBlendState;
    // logicOp is FALSE.
    if (!blend || blend->flags || blend->logicOpEnable) return false;
    const bool dynamic_enable = fixed.is_dynamic(osvgpu_raster_color_blend_enable);
    const bool dynamic_equation = fixed.is_dynamic(osvgpu_raster_color_blend_equation);
    const bool dynamic_mask = fixed.is_dynamic(osvgpu_raster_color_write_mask);
    if (!fixed.is_dynamic(OSVGPU_DYN_BLEND_CONSTANTS))
        std::memcpy(out.constants, blend->blendConstants, sizeof(out.constants));
    // With all three dynamic the attachment array is ignored.
    if (dynamic_enable && dynamic_equation && dynamic_mask) return true;
    if (blend->attachmentCount != 1 || !blend->pAttachments) return false;
    const auto &a = blend->pAttachments[0];
    if (!dynamic_mask) {
        if (a.colorWriteMask & ~15u) return false;
        out.blend.colorWriteMask = a.colorWriteMask;
    }
    if (!dynamic_enable) {
        if (a.blendEnable > VK_TRUE) return false;
        out.blend.blendEnable = a.blendEnable;
    }
    if (!dynamic_equation && (dynamic_enable || a.blendEnable)) {
        if (!output_static_equation(a)) return false;
        out.blend.colorBlendOp = a.colorBlendOp;
        out.blend.srcColorBlendFactor = a.srcColorBlendFactor;
        out.blend.dstColorBlendFactor = a.dstColorBlendFactor;
        out.blend.alphaBlendOp = a.alphaBlendOp;
        out.blend.srcAlphaBlendFactor = a.srcAlphaBlendFactor;
        out.blend.dstAlphaBlendFactor = a.dstAlphaBlendFactor;
    }
    return true;
}

// Whether a draw is discarded. False when the state is dynamic and unset.
static bool output_resolve_discard(const osvgpu_dynamic_state *state,
    const osvgpu_pipeline_raster &fixed, bool &discard)
{
    discard = fixed.output.discard;
    if (!fixed.is_dynamic(OSVGPU_DYN_RASTERIZER_DISCARD_ENABLE)) return true;
    if (!state || !state->is_set(OSVGPU_DYN_RASTERIZER_DISCARD_ENABLE)) return false;
    discard = state->rasterizer_discard_enable != VK_FALSE;
    return true;
}

// Blend constants of a UNORM target are clamped to [0,1]. NaN becomes zero.
static uint32_t output_constant_bits(float value)
{
    const float clamped = value > 0.0f ? (value < 1.0f ? value : 1.0f) : 0.0f;
    uint32_t bits;
    std::memcpy(&bits, &clamped, sizeof(bits));
    return bits;
}

// The output state of a draw. "restart" is the primitive restart enable; it has
// an effect only on indexed draws, so the caller adds it to the packet. False
// means a dynamic state is unset or has a value this device cannot draw.
static bool output_resolve_draw(const osvgpu_dynamic_state *state,
    const osvgpu_pipeline_raster &fixed, uint32_t features, bool discard,
    VkPrimitiveTopology topology, bool &restart, osvgpu_spirv_output_state &out)
{
    auto set = [state](osvgpu_dynamic_bit bit) { return state && state->is_set(bit); };
    out = {};
    out.blend.write_mask = 15;
    restart = fixed.output.restart;
    if (fixed.is_dynamic(OSVGPU_DYN_PRIMITIVE_RESTART_ENABLE)) {
        if (!set(OSVGPU_DYN_PRIMITIVE_RESTART_ENABLE)) return false;
        restart = state->primitive_restart_enable != VK_FALSE;
    }
    if (restart && topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST &&
        !(features & osvgpu_output_list_restart)) {
        // A dynamic enable must be false for a list (no
        // primitiveTopologyListRestart). A static one, on a pipeline whose
        // dynamic topology a command made a list, restarts nothing.
        if (fixed.is_dynamic(OSVGPU_DYN_PRIMITIVE_RESTART_ENABLE)) return false;
        restart = false;
    }
    if (discard) return true;
    // Required of every draw, although only a depth test consumes the value.
    if (fixed.is_dynamic(OSVGPU_DYN_DEPTH_BIAS_ENABLE) && !set(OSVGPU_DYN_DEPTH_BIAS_ENABLE))
        return false;
    VkPolygonMode mode = fixed.output.polygon_mode;
    if (fixed.is_dynamic(OSVGPU_DYN_POLYGON_MODE)) {
        if (!set(OSVGPU_DYN_POLYGON_MODE)) return false;
        mode = state->polygon_mode;
        if (mode != VK_POLYGON_MODE_FILL &&
            !((mode == VK_POLYGON_MODE_LINE || mode == VK_POLYGON_MODE_POINT) &&
                (features & osvgpu_output_fill_mode_non_solid)))
            return false;
    }
    out.polygon_mode = mode == VK_POLYGON_MODE_LINE ? OSVGPU_SPIRV_POLYGON_LINE :
        mode == VK_POLYGON_MODE_POINT ? OSVGPU_SPIRV_POLYGON_POINT : OSVGPU_SPIRV_POLYGON_FILL;
    // wideLines is FALSE.
    if (mode == VK_POLYGON_MODE_LINE && fixed.is_dynamic(OSVGPU_DYN_LINE_WIDTH) &&
        (!set(OSVGPU_DYN_LINE_WIDTH) || state->line_width != 1.0f))
        return false;
    VkPipelineColorBlendAttachmentState blend = fixed.output.blend;
    if (fixed.is_dynamic(osvgpu_raster_color_blend_enable)) {
        if (!state || !(state->color_blend_enable_mask & 1u)) return false;
        blend.blendEnable = state->color_blend_enables[0];
    }
    if (fixed.is_dynamic(osvgpu_raster_color_write_mask)) {
        if (!state || !(state->color_write_mask_mask & 1u)) return false;
        blend.colorWriteMask = state->color_write_masks[0];
    }
    out.blend.write_mask = blend.colorWriteMask;
    if (!blend.blendEnable) return true;
    if (fixed.is_dynamic(osvgpu_raster_color_blend_equation)) {
        if (!state || !(state->color_blend_equation_mask & 1u)) return false;
        const auto &equation = state->color_blend_equations[0];
        blend.colorBlendOp = equation.colorBlendOp;
        blend.srcColorBlendFactor = equation.srcColorBlendFactor;
        blend.dstColorBlendFactor = equation.dstColorBlendFactor;
        blend.alphaBlendOp = equation.alphaBlendOp;
        blend.srcAlphaBlendFactor = equation.srcAlphaBlendFactor;
        blend.dstAlphaBlendFactor = equation.dstAlphaBlendFactor;
    }
    bool constants = false;
    auto &wire = out.blend;
    if (!output_blend_equation(blend.colorBlendOp, blend.srcColorBlendFactor,
            blend.dstColorBlendFactor, false, wire.color_op, wire.color_src,
            wire.color_dst, constants) ||
        !output_blend_equation(blend.alphaBlendOp, blend.srcAlphaBlendFactor,
            blend.dstAlphaBlendFactor, true, wire.alpha_op, wire.alpha_src,
            wire.alpha_dst, constants))
        return false;
    wire.enable = 1;
    const float *values = fixed.output.constants;
    if (fixed.is_dynamic(OSVGPU_DYN_BLEND_CONSTANTS)) {
        if (constants && !set(OSVGPU_DYN_BLEND_CONSTANTS)) return false;
        values = set(OSVGPU_DYN_BLEND_CONSTANTS) ? state->blend_constants : nullptr;
    }
    for (int i = 0; i < 4; ++i)
        wire.constant[i] = constants && values ? output_constant_bits(values[i]) : 0u;
    return true;
}

// A successful bind makes the dynamic values of the pipeline's static states
// undefined.
static void output_bind_pipeline(osvgpu_dynamic_state &state,
    const osvgpu_pipeline_raster &fixed)
{
    static const osvgpu_dynamic_bit bits[] = {OSVGPU_DYN_BLEND_CONSTANTS,
        OSVGPU_DYN_LINE_WIDTH, OSVGPU_DYN_RASTERIZER_DISCARD_ENABLE,
        OSVGPU_DYN_DEPTH_BIAS_ENABLE, OSVGPU_DYN_PRIMITIVE_RESTART_ENABLE,
        OSVGPU_DYN_POLYGON_MODE};
    for (const auto bit : bits)
        if (!fixed.is_dynamic(bit)) state.valid &= ~(uint64_t{1} << bit);
    if (!fixed.is_dynamic(osvgpu_raster_color_blend_enable)) state.color_blend_enable_mask = 0;
    if (!fixed.is_dynamic(osvgpu_raster_color_blend_equation))
        state.color_blend_equation_mask = 0;
    if (!fixed.is_dynamic(osvgpu_raster_color_write_mask)) state.color_write_mask_mask = 0;
}

// extendedDynamicState2PatchControlPoints is FALSE (there is no tessellation),
// so the command has no valid use.
static VKAPI_ATTR void VKAPI_CALL cmd_set_patch_control_points(VkCommandBuffer buffer, uint32_t)
{
    if (command_buffer_recording(buffer)) reject_dynamic_state(buffer);
}
static_assert(__is_same(decltype(&cmd_set_patch_control_points),
    PFN_vkCmdSetPatchControlPointsEXT), "vkCmdSetPatchControlPointsEXT");

// The commands of the two extensions; the Vulkan 1.3 names stay absent on this
// 1.0 device. The dependency-gated commands of the third are not part of it.
static PFN_vkVoidFunction output_command(const char *name, uint32_t groups)
{
    if ((groups & osvgpu_dynamic_group_eds2) &&
        !std::strcmp(name, "vkCmdSetPatchControlPointsEXT"))
        return reinterpret_cast<PFN_vkVoidFunction>(cmd_set_patch_control_points);
    return dynamic_state_proc(name, groups);
}

// The other commands are resolved through the device's dynamic state groups.
static PFN_vkVoidFunction output_device_proc(VkDevice device, const char *name)
{
    if (!output_enabled(device) ||
        !(device->dynamic_state_groups & osvgpu_dynamic_group_eds2) ||
        std::strcmp(name, "vkCmdSetPatchControlPointsEXT"))
        return nullptr;
    return reinterpret_cast<PFN_vkVoidFunction>(cmd_set_patch_control_points);
}

// vkGetInstanceProcAddr resolves them once a device can enable the extensions.
static PFN_vkVoidFunction output_instance_proc(VkInstance instance, const char *name)
{
    const auto command = output_command(name,
        osvgpu_dynamic_group_eds2 | osvgpu_dynamic_group_eds3_base);
    if (!command) return nullptr;
    if (!osvgpu_raster_discovery || !instance) return nullptr;
    discovery_lock_guard guard(instance->discovery_lock);
    if (discover_instance_adapters(instance) != VK_SUCCESS) return nullptr;
    for (uint32_t i = 0; i < instance->physical_count; ++i) {
        auto *physical = instance->physical_devices[i];
        if (physical->seen_generation == instance->adapter_generation &&
            instance->properties2_enabled && physical_output_enabled(physical))
            return command;
    }
    return nullptr;
}
