// SPDX-License-Identifier: MIT
// vkCmdSet* dynamic state. Included by osvgpu_vulkan_icd.cpp.
//
// The setters update state held by the command buffer. They add nothing to the
// recorded command list and emit no GPU work: a draw has to copy the state it
// needs (see dynamic_state.hpp). Storage comes from the command pool's
// allocator, with object scope, on the first setter and is released with the
// recorded commands.
//
// The checks cover what the state's consumer relies on: array bounds, enum
// ranges, booleans and numeric ranges that need no feature. Valid-usage rules
// tied to a device feature (wideLines, multiViewport, fillModeNonSolid and so
// on) are not checked. A rejected call changes no state and makes
// vkEndCommandBuffer fail.

// Command lookup. Each command belongs to one group:
//   core10  Vulkan 1.0 names: always resolved.
//   core13  names Vulkan 1.3 took from the extensions (no suffix): resolved
//           only when the reported device API version is 1.3 or later.
//           Enabling an extension does not unlock them.
//   edsN    suffixed names of VK_EXT_extended_dynamic_state{,2,3}: resolved
//           only on a device that enabled that extension. The device API
//           version does not unlock them.
//   eds3_base  the part of eds3 that needs no further extension.
// The shipped ICD reports API 1.0 and resolves core10. A miniport with the
// raster state capability adds VK_EXT_extended_dynamic_state (eds1,
// vulkan/raster_state.inc); one with the output state capability also adds
// eds2 and eds3_base (vulkan/output_state.inc).
// Attachment work also exposes the base EDS3 commands for fragment restrictions.
static constexpr uint32_t osvgpu_dynamic_group_core10 = 1u << 0;
static constexpr uint32_t osvgpu_dynamic_group_core13 = 1u << 1;
static constexpr uint32_t osvgpu_dynamic_group_eds1 = 1u << 2;
static constexpr uint32_t osvgpu_dynamic_group_eds2 = 1u << 3;
static constexpr uint32_t osvgpu_dynamic_group_eds3 = 1u << 4;
// The commands VK_EXT_extended_dynamic_state3 provides without any further
// extension. A device that offers only that extension resolves these
// (vulkan/fragment_restriction.inc).
static constexpr uint32_t osvgpu_dynamic_group_eds3_base = 1u << 5;

#ifdef OSVGPU_DYNAMIC_STATE_FIXTURE
static constexpr bool osvgpu_dynamic_extensions_available = true;
#else
static constexpr bool osvgpu_dynamic_extensions_available = false;
#endif

// The groups a device with this API version and these extensions resolves.
static constexpr uint32_t dynamic_state_groups_for(uint32_t api_version,
    bool eds1, bool eds2, bool eds3)
{
    return osvgpu_dynamic_group_core10 |
        (api_version >= VK_API_VERSION_1_3 ? osvgpu_dynamic_group_core13 : 0u) |
        (eds1 ? osvgpu_dynamic_group_eds1 : 0u) |
        (eds2 ? osvgpu_dynamic_group_eds2 : 0u) |
        (eds3 ? osvgpu_dynamic_group_eds3 : 0u);
}

// vkGetInstanceProcAddr: what some device of this driver could resolve.
static constexpr uint32_t dynamic_state_instance_groups()
{
    return dynamic_state_groups_for(osvgpu_device_api_version,
#ifdef OSVGPU_RECORDING_FIXTURE
        true, // its VK_EXT_extended_dynamic_state
#else
        osvgpu_dynamic_extensions_available,
#endif
        osvgpu_dynamic_extensions_available, osvgpu_dynamic_extensions_available);
}

static void discard_dynamic_state(VkCommandBuffer buffer)
{
    if (buffer->dynamic_state)
        std::memset(buffer->dynamic_state, 0, sizeof(*buffer->dynamic_state));
}

static void reject_dynamic_state(VkCommandBuffer buffer)
{
    buffer->bad_command = true;
}

// Returns the state to update, or null when the command must be ignored.
static osvgpu_dynamic_state *dynamic_state_for(VkCommandBuffer buffer, bool arguments_valid)
{
    if (!command_buffer_recording(buffer)) return nullptr;
    // These setters append no record, so the stream gate does not see them.
    if (!admit_command(buffer, osvgpu_command_class::state)) return nullptr;
    if (!arguments_valid) {
        reject_dynamic_state(buffer);
        return nullptr;
    }
    if (!buffer->dynamic_state) {
        // Kept across commands until the command buffer is reset or freed,
        // so it has the buffer's lifetime, not the current command's.
        void *storage = allocate_command_storage(buffer->pool,
            sizeof(osvgpu_dynamic_state), alignof(osvgpu_dynamic_state),
            VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
        if (!storage) {
            buffer->bad_command = true;
            buffer->recording_error = VK_ERROR_OUT_OF_HOST_MEMORY;
            return nullptr;
        }
        buffer->dynamic_state = new (storage) osvgpu_dynamic_state{};
    }
    return buffer->dynamic_state;
}

static bool dynamic_bool(VkBool32 value) { return value == VK_FALSE || value == VK_TRUE; }
static bool dynamic_finite(float value) { return __builtin_isfinite(value); }
static bool dynamic_unit(float value) { return value >= 0.0f && value <= 1.0f; }

static bool dynamic_range(uint32_t first, uint32_t count, uint32_t limit)
{
    return count && first < limit && count <= limit - first;
}

static uint32_t dynamic_range_mask(uint32_t first, uint32_t count)
{
    return ((1u << count) - 1u) << first;
}

template <typename Value>
static void set_dynamic_value(VkCommandBuffer buffer, bool valid, osvgpu_dynamic_bit bit,
    Value osvgpu_dynamic_state::*member, Value value)
{
    if (auto *state = dynamic_state_for(buffer, valid)) {
        state->*member = value;
        state->valid |= uint64_t{1} << bit;
    }
}

// Commands with one VkBool32 argument.
#define OSVGPU_DYNAMIC_BOOL(function, bit, member) \
    static VKAPI_ATTR void VKAPI_CALL function(VkCommandBuffer buffer, VkBool32 value) \
    { \
        set_dynamic_value(buffer, dynamic_bool(value), bit, \
            &osvgpu_dynamic_state::member, value); \
    }
OSVGPU_DYNAMIC_BOOL(cmd_set_depth_test_enable, OSVGPU_DYN_DEPTH_TEST_ENABLE, depth_test_enable)
OSVGPU_DYNAMIC_BOOL(cmd_set_depth_write_enable, OSVGPU_DYN_DEPTH_WRITE_ENABLE, depth_write_enable)
OSVGPU_DYNAMIC_BOOL(cmd_set_depth_bounds_test_enable, OSVGPU_DYN_DEPTH_BOUNDS_TEST_ENABLE,
    depth_bounds_test_enable)
OSVGPU_DYNAMIC_BOOL(cmd_set_stencil_test_enable, OSVGPU_DYN_STENCIL_TEST_ENABLE,
    stencil_test_enable)
OSVGPU_DYNAMIC_BOOL(cmd_set_rasterizer_discard_enable, OSVGPU_DYN_RASTERIZER_DISCARD_ENABLE,
    rasterizer_discard_enable)
OSVGPU_DYNAMIC_BOOL(cmd_set_depth_bias_enable, OSVGPU_DYN_DEPTH_BIAS_ENABLE, depth_bias_enable)
OSVGPU_DYNAMIC_BOOL(cmd_set_primitive_restart_enable, OSVGPU_DYN_PRIMITIVE_RESTART_ENABLE,
    primitive_restart_enable)
OSVGPU_DYNAMIC_BOOL(cmd_set_depth_clamp_enable, OSVGPU_DYN_DEPTH_CLAMP_ENABLE,
    depth_clamp_enable)
OSVGPU_DYNAMIC_BOOL(cmd_set_alpha_to_coverage_enable, OSVGPU_DYN_ALPHA_TO_COVERAGE_ENABLE,
    alpha_to_coverage_enable)
OSVGPU_DYNAMIC_BOOL(cmd_set_alpha_to_one_enable, OSVGPU_DYN_ALPHA_TO_ONE_ENABLE,
    alpha_to_one_enable)
OSVGPU_DYNAMIC_BOOL(cmd_set_logic_op_enable, OSVGPU_DYN_LOGIC_OP_ENABLE, logic_op_enable)
OSVGPU_DYNAMIC_BOOL(cmd_set_depth_clip_enable, OSVGPU_DYN_DEPTH_CLIP_ENABLE, depth_clip_enable)
OSVGPU_DYNAMIC_BOOL(cmd_set_sample_locations_enable, OSVGPU_DYN_SAMPLE_LOCATIONS_ENABLE,
    sample_locations_enable)
OSVGPU_DYNAMIC_BOOL(cmd_set_line_stipple_enable, OSVGPU_DYN_LINE_STIPPLE_ENABLE,
    line_stipple_enable)
OSVGPU_DYNAMIC_BOOL(cmd_set_depth_clip_negative_one_to_one,
    OSVGPU_DYN_DEPTH_CLIP_NEGATIVE_ONE_TO_ONE, depth_clip_negative_one_to_one)
#undef OSVGPU_DYNAMIC_BOOL

// Commands with one enumerant in [0, last].
#define OSVGPU_DYNAMIC_ENUM(function, type, bit, member, last) \
    static VKAPI_ATTR void VKAPI_CALL function(VkCommandBuffer buffer, type value) \
    { \
        set_dynamic_value(buffer, static_cast<uint32_t>(value) <= \
            static_cast<uint32_t>(last), bit, &osvgpu_dynamic_state::member, value); \
    }
OSVGPU_DYNAMIC_ENUM(cmd_set_front_face, VkFrontFace, OSVGPU_DYN_FRONT_FACE, front_face,
    VK_FRONT_FACE_CLOCKWISE)
OSVGPU_DYNAMIC_ENUM(cmd_set_primitive_topology, VkPrimitiveTopology,
    OSVGPU_DYN_PRIMITIVE_TOPOLOGY, primitive_topology, VK_PRIMITIVE_TOPOLOGY_PATCH_LIST)
OSVGPU_DYNAMIC_ENUM(cmd_set_depth_compare_op, VkCompareOp, OSVGPU_DYN_DEPTH_COMPARE_OP,
    depth_compare_op, VK_COMPARE_OP_ALWAYS)
OSVGPU_DYNAMIC_ENUM(cmd_set_logic_op, VkLogicOp, OSVGPU_DYN_LOGIC_OP, logic_op,
    VK_LOGIC_OP_SET)
OSVGPU_DYNAMIC_ENUM(cmd_set_polygon_mode, VkPolygonMode, OSVGPU_DYN_POLYGON_MODE,
    polygon_mode, VK_POLYGON_MODE_POINT)
OSVGPU_DYNAMIC_ENUM(cmd_set_tessellation_domain_origin, VkTessellationDomainOrigin,
    OSVGPU_DYN_TESSELLATION_DOMAIN_ORIGIN, tessellation_domain_origin,
    VK_TESSELLATION_DOMAIN_ORIGIN_LOWER_LEFT)
OSVGPU_DYNAMIC_ENUM(cmd_set_conservative_rasterization_mode,
    VkConservativeRasterizationModeEXT, OSVGPU_DYN_CONSERVATIVE_RASTERIZATION_MODE,
    conservative_rasterization_mode,
    VK_CONSERVATIVE_RASTERIZATION_MODE_UNDERESTIMATE_EXT)
OSVGPU_DYNAMIC_ENUM(cmd_set_provoking_vertex_mode, VkProvokingVertexModeEXT,
    OSVGPU_DYN_PROVOKING_VERTEX_MODE, provoking_vertex_mode,
    VK_PROVOKING_VERTEX_MODE_LAST_VERTEX_EXT)
OSVGPU_DYNAMIC_ENUM(cmd_set_line_rasterization_mode, VkLineRasterizationModeEXT,
    OSVGPU_DYN_LINE_RASTERIZATION_MODE, line_rasterization_mode,
    VK_LINE_RASTERIZATION_MODE_RECTANGULAR_SMOOTH)
#undef OSVGPU_DYNAMIC_ENUM

static VKAPI_ATTR void VKAPI_CALL cmd_set_viewport_range(VkCommandBuffer buffer,
    uint32_t first, uint32_t count, const VkViewport *viewports, bool with_count)
{
    if (!command_buffer_recording(buffer)) return;
    bool valid = viewports && dynamic_range(first, count, osvgpu_dynamic_max_viewports);
    for (uint32_t i = 0; valid && i < count; ++i) {
        const VkViewport &v = viewports[i];
        // VK_KHR_maintenance1 or a 1.1 device permits a zero or negative height.
        valid = dynamic_finite(v.x) && dynamic_finite(v.y) &&
            dynamic_finite(v.width) && v.width > 0.0f && dynamic_finite(v.height) &&
            (buffer->owner->maintenance1_enabled ||
                osvgpu_device_api_version >= VK_API_VERSION_1_1 || v.height > 0.0f) &&
            dynamic_unit(v.minDepth) && dynamic_unit(v.maxDepth);
    }
    auto *state = dynamic_state_for(buffer, valid);
    if (!state) return;
    std::memcpy(&state->viewports[first], viewports, count * sizeof(*viewports));
    state->viewport_mask |= dynamic_range_mask(first, count);
    if (with_count) {
        state->viewport_count = count;
        state->valid |= uint64_t{1} << OSVGPU_DYN_VIEWPORT_COUNT;
    }
}

static VKAPI_ATTR void VKAPI_CALL cmd_set_scissor_range(VkCommandBuffer buffer,
    uint32_t first, uint32_t count, const VkRect2D *scissors, bool with_count)
{
    bool valid = scissors && dynamic_range(first, count, osvgpu_dynamic_max_viewports);
    for (uint32_t i = 0; valid && i < count; ++i) {
        const VkRect2D &s = scissors[i];
        valid = s.offset.x >= 0 && s.offset.y >= 0 &&
            static_cast<uint64_t>(s.offset.x) + s.extent.width <= INT32_MAX &&
            static_cast<uint64_t>(s.offset.y) + s.extent.height <= INT32_MAX;
    }
    auto *state = dynamic_state_for(buffer, valid);
    if (!state) return;
    std::memcpy(&state->scissors[first], scissors, count * sizeof(*scissors));
    state->scissor_mask |= dynamic_range_mask(first, count);
    if (with_count) {
        state->scissor_count = count;
        state->valid |= uint64_t{1} << OSVGPU_DYN_SCISSOR_COUNT;
    }
}

static VKAPI_ATTR void VKAPI_CALL cmd_set_viewport(VkCommandBuffer buffer, uint32_t first,
    uint32_t count, const VkViewport *viewports)
{
    cmd_set_viewport_range(buffer, first, count, viewports, false);
}

static VKAPI_ATTR void VKAPI_CALL cmd_set_viewport_with_count(VkCommandBuffer buffer,
    uint32_t count, const VkViewport *viewports)
{
    cmd_set_viewport_range(buffer, 0, count, viewports, true);
}

static VKAPI_ATTR void VKAPI_CALL cmd_set_scissor(VkCommandBuffer buffer, uint32_t first,
    uint32_t count, const VkRect2D *scissors)
{
    cmd_set_scissor_range(buffer, first, count, scissors, false);
}

static VKAPI_ATTR void VKAPI_CALL cmd_set_scissor_with_count(VkCommandBuffer buffer,
    uint32_t count, const VkRect2D *scissors)
{
    cmd_set_scissor_range(buffer, 0, count, scissors, true);
}

static VKAPI_ATTR void VKAPI_CALL cmd_set_line_width(VkCommandBuffer buffer, float width)
{
    set_dynamic_value(buffer, dynamic_finite(width) && width > 0.0f,
        OSVGPU_DYN_LINE_WIDTH, &osvgpu_dynamic_state::line_width, width);
}

static VKAPI_ATTR void VKAPI_CALL cmd_set_depth_bias(VkCommandBuffer buffer,
    float constant_factor, float clamp, float slope_factor)
{
    auto *state = dynamic_state_for(buffer, dynamic_finite(constant_factor) &&
        dynamic_finite(clamp) && dynamic_finite(slope_factor));
    if (!state) return;
    state->depth_bias_constant = constant_factor;
    state->depth_bias_clamp = clamp;
    state->depth_bias_slope = slope_factor;
    state->valid |= uint64_t{1} << OSVGPU_DYN_DEPTH_BIAS;
}

static VKAPI_ATTR void VKAPI_CALL cmd_set_blend_constants(VkCommandBuffer buffer,
    const float constants[4])
{
    auto *state = dynamic_state_for(buffer, constants != nullptr);
    if (!state) return;
    std::memcpy(state->blend_constants, constants, sizeof(state->blend_constants));
    state->valid |= uint64_t{1} << OSVGPU_DYN_BLEND_CONSTANTS;
}

static VKAPI_ATTR void VKAPI_CALL cmd_set_depth_bounds(VkCommandBuffer buffer,
    float minimum, float maximum)
{
    // Unlike a viewport's depth range, the bounds are ordered
    // (VUID-vkCmdSetDepthBounds-minDepthBounds-10912).
    auto *state = dynamic_state_for(buffer, dynamic_unit(minimum) && dynamic_unit(maximum) &&
        minimum <= maximum);
    if (!state) return;
    state->min_depth_bounds = minimum;
    state->max_depth_bounds = maximum;
    state->valid |= uint64_t{1} << OSVGPU_DYN_DEPTH_BOUNDS;
}

static bool dynamic_faces(VkStencilFaceFlags faces)
{
    return faces && !(faces & ~static_cast<VkStencilFaceFlags>(VK_STENCIL_FACE_FRONT_AND_BACK));
}

static void set_dynamic_stencil_word(VkCommandBuffer buffer, VkStencilFaceFlags faces,
    uint32_t value, uint32_t osvgpu_dynamic_stencil_face::*member,
    VkStencilFaceFlags osvgpu_dynamic_state::*seen)
{
    auto *state = dynamic_state_for(buffer, dynamic_faces(faces));
    if (!state) return;
    if (faces & VK_STENCIL_FACE_FRONT_BIT) state->stencil[0].*member = value;
    if (faces & VK_STENCIL_FACE_BACK_BIT) state->stencil[1].*member = value;
    state->*seen |= faces;
}

static VKAPI_ATTR void VKAPI_CALL cmd_set_stencil_compare_mask(VkCommandBuffer buffer,
    VkStencilFaceFlags faces, uint32_t value)
{
    set_dynamic_stencil_word(buffer, faces, value,
        &osvgpu_dynamic_stencil_face::compare_mask,
        &osvgpu_dynamic_state::stencil_compare_mask_faces);
}

static VKAPI_ATTR void VKAPI_CALL cmd_set_stencil_write_mask(VkCommandBuffer buffer,
    VkStencilFaceFlags faces, uint32_t value)
{
    set_dynamic_stencil_word(buffer, faces, value,
        &osvgpu_dynamic_stencil_face::write_mask,
        &osvgpu_dynamic_state::stencil_write_mask_faces);
}

static VKAPI_ATTR void VKAPI_CALL cmd_set_stencil_reference(VkCommandBuffer buffer,
    VkStencilFaceFlags faces, uint32_t value)
{
    set_dynamic_stencil_word(buffer, faces, value,
        &osvgpu_dynamic_stencil_face::reference,
        &osvgpu_dynamic_state::stencil_reference_faces);
}

static VKAPI_ATTR void VKAPI_CALL cmd_set_stencil_op(VkCommandBuffer buffer,
    VkStencilFaceFlags faces, VkStencilOp fail_op, VkStencilOp pass_op,
    VkStencilOp depth_fail_op, VkCompareOp compare_op)
{
    const auto op = [](VkStencilOp value) {
        return static_cast<uint32_t>(value) <= VK_STENCIL_OP_DECREMENT_AND_WRAP;
    };
    auto *state = dynamic_state_for(buffer, dynamic_faces(faces) && op(fail_op) &&
        op(pass_op) && op(depth_fail_op) &&
        static_cast<uint32_t>(compare_op) <= VK_COMPARE_OP_ALWAYS);
    if (!state) return;
    for (uint32_t face = 0; face < 2; ++face) {
        if (!(faces & (face ? VK_STENCIL_FACE_BACK_BIT : VK_STENCIL_FACE_FRONT_BIT))) continue;
        state->stencil[face].fail_op = fail_op;
        state->stencil[face].pass_op = pass_op;
        state->stencil[face].depth_fail_op = depth_fail_op;
        state->stencil[face].compare_op = compare_op;
    }
    state->stencil_op_faces |= faces;
}

static VKAPI_ATTR void VKAPI_CALL cmd_set_cull_mode(VkCommandBuffer buffer,
    VkCullModeFlags mode)
{
    set_dynamic_value(buffer,
        !(mode & ~static_cast<VkCullModeFlags>(VK_CULL_MODE_FRONT_AND_BACK)),
        OSVGPU_DYN_CULL_MODE, &osvgpu_dynamic_state::cull_mode, mode);
}

static bool dynamic_sample_count(VkSampleCountFlagBits samples)
{
    const uint32_t value = static_cast<uint32_t>(samples);
    return value && value <= VK_SAMPLE_COUNT_64_BIT && !(value & (value - 1));
}

static VKAPI_ATTR void VKAPI_CALL cmd_set_rasterization_samples(VkCommandBuffer buffer,
    VkSampleCountFlagBits samples)
{
    set_dynamic_value(buffer, dynamic_sample_count(samples),
        OSVGPU_DYN_RASTERIZATION_SAMPLES, &osvgpu_dynamic_state::rasterization_samples,
        samples);
}

static VKAPI_ATTR void VKAPI_CALL cmd_set_sample_mask(VkCommandBuffer buffer,
    VkSampleCountFlagBits samples, const VkSampleMask *mask)
{
    auto *state = dynamic_state_for(buffer, dynamic_sample_count(samples) && mask);
    if (!state) return;
    // One word per 32 samples, rounded up.
    state->sample_mask[0] = mask[0];
    state->sample_mask[1] = samples == VK_SAMPLE_COUNT_64_BIT ? mask[1] : 0;
    state->sample_mask_samples = samples;
    state->valid |= uint64_t{1} << OSVGPU_DYN_SAMPLE_MASK;
}

static VKAPI_ATTR void VKAPI_CALL cmd_set_color_blend_enable(VkCommandBuffer buffer,
    uint32_t first, uint32_t count, const VkBool32 *enables)
{
    bool valid = enables && dynamic_range(first, count, osvgpu_dynamic_max_attachments);
    for (uint32_t i = 0; valid && i < count; ++i) valid = dynamic_bool(enables[i]);
    auto *state = dynamic_state_for(buffer, valid);
    if (!state) return;
    std::memcpy(&state->color_blend_enables[first], enables, count * sizeof(*enables));
    state->color_blend_enable_mask |= dynamic_range_mask(first, count);
}

static VKAPI_ATTR void VKAPI_CALL cmd_set_color_blend_equation(VkCommandBuffer buffer,
    uint32_t first, uint32_t count, const VkColorBlendEquationEXT *equations)
{
    const auto factor = [](VkBlendFactor value) {
        return static_cast<uint32_t>(value) <= VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA;
    };
    const auto op = [](VkBlendOp value) {
        return static_cast<uint32_t>(value) <= VK_BLEND_OP_MAX;
    };
    bool valid = equations && dynamic_range(first, count, osvgpu_dynamic_max_attachments);
    for (uint32_t i = 0; valid && i < count; ++i) {
        const VkColorBlendEquationEXT &e = equations[i];
        valid = factor(e.srcColorBlendFactor) && factor(e.dstColorBlendFactor) &&
            op(e.colorBlendOp) && factor(e.srcAlphaBlendFactor) &&
            factor(e.dstAlphaBlendFactor) && op(e.alphaBlendOp);
    }
    auto *state = dynamic_state_for(buffer, valid);
    if (!state) return;
    std::memcpy(&state->color_blend_equations[first], equations,
        count * sizeof(*equations));
    state->color_blend_equation_mask |= dynamic_range_mask(first, count);
    state->color_blend_advanced_mask &= ~dynamic_range_mask(first, count);
}

static VKAPI_ATTR void VKAPI_CALL cmd_set_color_blend_advanced(VkCommandBuffer buffer,
    uint32_t first, uint32_t count, const VkColorBlendAdvancedEXT *equations)
{
    bool valid = equations && dynamic_range(first, count, osvgpu_dynamic_max_attachments);
    for (uint32_t i = 0; valid && i < count; ++i) {
        const VkColorBlendAdvancedEXT &e = equations[i];
        // The advanced operations, or one of the basic blend operations.
        valid = (static_cast<uint32_t>(e.advancedBlendOp) <= VK_BLEND_OP_MAX ||
                (e.advancedBlendOp >= VK_BLEND_OP_ZERO_EXT &&
                 e.advancedBlendOp <= VK_BLEND_OP_BLUE_EXT)) &&
            dynamic_bool(e.srcPremultiplied) && dynamic_bool(e.dstPremultiplied) &&
            static_cast<uint32_t>(e.blendOverlap) <= VK_BLEND_OVERLAP_CONJOINT_EXT &&
            dynamic_bool(e.clampResults);
    }
    auto *state = dynamic_state_for(buffer, valid);
    if (!state) return;
    std::memcpy(&state->color_blend_advanced[first], equations, count * sizeof(*equations));
    state->color_blend_advanced_mask |= dynamic_range_mask(first, count);
    state->color_blend_equation_mask &= ~dynamic_range_mask(first, count);
}

static VKAPI_ATTR void VKAPI_CALL cmd_set_color_write_mask(VkCommandBuffer buffer,
    uint32_t first, uint32_t count, const VkColorComponentFlags *masks)
{
    constexpr VkColorComponentFlags components = VK_COLOR_COMPONENT_R_BIT |
        VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    bool valid = masks && dynamic_range(first, count, osvgpu_dynamic_max_attachments);
    for (uint32_t i = 0; valid && i < count; ++i) valid = !(masks[i] & ~components);
    auto *state = dynamic_state_for(buffer, valid);
    if (!state) return;
    std::memcpy(&state->color_write_masks[first], masks, count * sizeof(*masks));
    state->color_write_mask_mask |= dynamic_range_mask(first, count);
}

static VKAPI_ATTR void VKAPI_CALL cmd_set_rasterization_stream(VkCommandBuffer buffer,
    uint32_t stream)
{
    set_dynamic_value(buffer, stream < osvgpu_dynamic_max_streams,
        OSVGPU_DYN_RASTERIZATION_STREAM, &osvgpu_dynamic_state::rasterization_stream,
        stream);
}

static VKAPI_ATTR void VKAPI_CALL cmd_set_extra_primitive_overestimation_size(
    VkCommandBuffer buffer, float size)
{
    set_dynamic_value(buffer, dynamic_finite(size) && size >= 0.0f,
        OSVGPU_DYN_EXTRA_PRIMITIVE_OVERESTIMATION_SIZE,
        &osvgpu_dynamic_state::extra_primitive_overestimation_size, size);
}

struct osvgpu_dynamic_command {
    const char *name;
    PFN_vkVoidFunction function;
    uint32_t groups;
};

static PFN_vkVoidFunction dynamic_state_proc(const char *name, uint32_t groups)
{
#define DYNAMIC(vk_name, function, group) \
    {#vk_name, reinterpret_cast<PFN_vkVoidFunction>(function), group}
// A command that Vulkan 1.3 took from an extension, under both names.
#define PROMOTED(vk_name, function, group) \
    DYNAMIC(vk_name, function, osvgpu_dynamic_group_core13), \
    DYNAMIC(vk_name##EXT, function, group)
    static const osvgpu_dynamic_command commands[] = {
        DYNAMIC(vkCmdSetViewport, cmd_set_viewport, osvgpu_dynamic_group_core10),
        DYNAMIC(vkCmdSetScissor, cmd_set_scissor, osvgpu_dynamic_group_core10),
        DYNAMIC(vkCmdSetLineWidth, cmd_set_line_width, osvgpu_dynamic_group_core10),
        DYNAMIC(vkCmdSetDepthBias, cmd_set_depth_bias, osvgpu_dynamic_group_core10),
        DYNAMIC(vkCmdSetBlendConstants, cmd_set_blend_constants, osvgpu_dynamic_group_core10),
        DYNAMIC(vkCmdSetDepthBounds, cmd_set_depth_bounds, osvgpu_dynamic_group_core10),
        DYNAMIC(vkCmdSetStencilCompareMask, cmd_set_stencil_compare_mask,
            osvgpu_dynamic_group_core10),
        DYNAMIC(vkCmdSetStencilWriteMask, cmd_set_stencil_write_mask,
            osvgpu_dynamic_group_core10),
        DYNAMIC(vkCmdSetStencilReference, cmd_set_stencil_reference,
            osvgpu_dynamic_group_core10),
        PROMOTED(vkCmdSetCullMode, cmd_set_cull_mode, osvgpu_dynamic_group_eds1),
        PROMOTED(vkCmdSetFrontFace, cmd_set_front_face, osvgpu_dynamic_group_eds1),
        PROMOTED(vkCmdSetPrimitiveTopology, cmd_set_primitive_topology,
            osvgpu_dynamic_group_eds1),
        PROMOTED(vkCmdSetViewportWithCount, cmd_set_viewport_with_count,
            osvgpu_dynamic_group_eds1),
        PROMOTED(vkCmdSetScissorWithCount, cmd_set_scissor_with_count,
            osvgpu_dynamic_group_eds1),
        PROMOTED(vkCmdSetDepthTestEnable, cmd_set_depth_test_enable,
            osvgpu_dynamic_group_eds1),
        PROMOTED(vkCmdSetDepthWriteEnable, cmd_set_depth_write_enable,
            osvgpu_dynamic_group_eds1),
        PROMOTED(vkCmdSetDepthCompareOp, cmd_set_depth_compare_op,
            osvgpu_dynamic_group_eds1),
        PROMOTED(vkCmdSetDepthBoundsTestEnable, cmd_set_depth_bounds_test_enable,
            osvgpu_dynamic_group_eds1),
        PROMOTED(vkCmdSetStencilTestEnable, cmd_set_stencil_test_enable,
            osvgpu_dynamic_group_eds1),
        PROMOTED(vkCmdSetStencilOp, cmd_set_stencil_op, osvgpu_dynamic_group_eds1),
        PROMOTED(vkCmdSetRasterizerDiscardEnable, cmd_set_rasterizer_discard_enable,
            osvgpu_dynamic_group_eds2),
        PROMOTED(vkCmdSetDepthBiasEnable, cmd_set_depth_bias_enable,
            osvgpu_dynamic_group_eds2),
        PROMOTED(vkCmdSetPrimitiveRestartEnable, cmd_set_primitive_restart_enable,
            osvgpu_dynamic_group_eds2),
        DYNAMIC(vkCmdSetLogicOpEXT, cmd_set_logic_op, osvgpu_dynamic_group_eds2),
#define EDS3(vk_name, function) DYNAMIC(vk_name, function, osvgpu_dynamic_group_eds3)
#define EDS3_BASE(vk_name, function) DYNAMIC(vk_name, function, \
    osvgpu_dynamic_group_eds3 | osvgpu_dynamic_group_eds3_base)
        EDS3_BASE(vkCmdSetDepthClampEnableEXT, cmd_set_depth_clamp_enable),
        EDS3_BASE(vkCmdSetPolygonModeEXT, cmd_set_polygon_mode),
        EDS3_BASE(vkCmdSetRasterizationSamplesEXT, cmd_set_rasterization_samples),
        EDS3_BASE(vkCmdSetSampleMaskEXT, cmd_set_sample_mask),
        EDS3_BASE(vkCmdSetAlphaToCoverageEnableEXT, cmd_set_alpha_to_coverage_enable),
        EDS3_BASE(vkCmdSetAlphaToOneEnableEXT, cmd_set_alpha_to_one_enable),
        EDS3_BASE(vkCmdSetLogicOpEnableEXT, cmd_set_logic_op_enable),
        EDS3_BASE(vkCmdSetColorBlendEnableEXT, cmd_set_color_blend_enable),
        EDS3_BASE(vkCmdSetColorBlendEquationEXT, cmd_set_color_blend_equation),
        EDS3_BASE(vkCmdSetColorWriteMaskEXT, cmd_set_color_write_mask),
        EDS3(vkCmdSetTessellationDomainOriginEXT, cmd_set_tessellation_domain_origin),
        EDS3(vkCmdSetRasterizationStreamEXT, cmd_set_rasterization_stream),
        EDS3(vkCmdSetConservativeRasterizationModeEXT,
            cmd_set_conservative_rasterization_mode),
        EDS3(vkCmdSetExtraPrimitiveOverestimationSizeEXT,
            cmd_set_extra_primitive_overestimation_size),
        EDS3(vkCmdSetDepthClipEnableEXT, cmd_set_depth_clip_enable),
        EDS3(vkCmdSetSampleLocationsEnableEXT, cmd_set_sample_locations_enable),
        EDS3(vkCmdSetColorBlendAdvancedEXT, cmd_set_color_blend_advanced),
        EDS3(vkCmdSetProvokingVertexModeEXT, cmd_set_provoking_vertex_mode),
        EDS3(vkCmdSetLineRasterizationModeEXT, cmd_set_line_rasterization_mode),
        EDS3(vkCmdSetLineStippleEnableEXT, cmd_set_line_stipple_enable),
        EDS3(vkCmdSetDepthClipNegativeOneToOneEXT, cmd_set_depth_clip_negative_one_to_one),
#undef EDS3_BASE
#undef EDS3
    };
#undef PROMOTED
#undef DYNAMIC
    // Pointer type checks: each entry must match its PFN signature.
#define SIGNATURE(vk_name, function) \
    static_assert(__is_same(decltype(&function), PFN_##vk_name), #vk_name)
    SIGNATURE(vkCmdSetViewport, cmd_set_viewport);
    SIGNATURE(vkCmdSetScissor, cmd_set_scissor);
    SIGNATURE(vkCmdSetLineWidth, cmd_set_line_width);
    SIGNATURE(vkCmdSetDepthBias, cmd_set_depth_bias);
    SIGNATURE(vkCmdSetBlendConstants, cmd_set_blend_constants);
    SIGNATURE(vkCmdSetDepthBounds, cmd_set_depth_bounds);
    SIGNATURE(vkCmdSetStencilCompareMask, cmd_set_stencil_compare_mask);
    SIGNATURE(vkCmdSetStencilWriteMask, cmd_set_stencil_write_mask);
    SIGNATURE(vkCmdSetStencilReference, cmd_set_stencil_reference);
    SIGNATURE(vkCmdSetCullMode, cmd_set_cull_mode);
    SIGNATURE(vkCmdSetFrontFace, cmd_set_front_face);
    SIGNATURE(vkCmdSetPrimitiveTopology, cmd_set_primitive_topology);
    SIGNATURE(vkCmdSetViewportWithCount, cmd_set_viewport_with_count);
    SIGNATURE(vkCmdSetScissorWithCount, cmd_set_scissor_with_count);
    SIGNATURE(vkCmdSetDepthTestEnable, cmd_set_depth_test_enable);
    SIGNATURE(vkCmdSetDepthWriteEnable, cmd_set_depth_write_enable);
    SIGNATURE(vkCmdSetDepthCompareOp, cmd_set_depth_compare_op);
    SIGNATURE(vkCmdSetDepthBoundsTestEnable, cmd_set_depth_bounds_test_enable);
    SIGNATURE(vkCmdSetStencilTestEnable, cmd_set_stencil_test_enable);
    SIGNATURE(vkCmdSetStencilOp, cmd_set_stencil_op);
    SIGNATURE(vkCmdSetRasterizerDiscardEnable, cmd_set_rasterizer_discard_enable);
    SIGNATURE(vkCmdSetDepthBiasEnable, cmd_set_depth_bias_enable);
    SIGNATURE(vkCmdSetPrimitiveRestartEnable, cmd_set_primitive_restart_enable);
    SIGNATURE(vkCmdSetLogicOpEXT, cmd_set_logic_op);
    SIGNATURE(vkCmdSetDepthClampEnableEXT, cmd_set_depth_clamp_enable);
    SIGNATURE(vkCmdSetPolygonModeEXT, cmd_set_polygon_mode);
    SIGNATURE(vkCmdSetRasterizationSamplesEXT, cmd_set_rasterization_samples);
    SIGNATURE(vkCmdSetSampleMaskEXT, cmd_set_sample_mask);
    SIGNATURE(vkCmdSetAlphaToCoverageEnableEXT, cmd_set_alpha_to_coverage_enable);
    SIGNATURE(vkCmdSetAlphaToOneEnableEXT, cmd_set_alpha_to_one_enable);
    SIGNATURE(vkCmdSetLogicOpEnableEXT, cmd_set_logic_op_enable);
    SIGNATURE(vkCmdSetColorBlendEnableEXT, cmd_set_color_blend_enable);
    SIGNATURE(vkCmdSetColorBlendEquationEXT, cmd_set_color_blend_equation);
    SIGNATURE(vkCmdSetColorWriteMaskEXT, cmd_set_color_write_mask);
    SIGNATURE(vkCmdSetTessellationDomainOriginEXT, cmd_set_tessellation_domain_origin);
    SIGNATURE(vkCmdSetRasterizationStreamEXT, cmd_set_rasterization_stream);
    SIGNATURE(vkCmdSetConservativeRasterizationModeEXT,
        cmd_set_conservative_rasterization_mode);
    SIGNATURE(vkCmdSetExtraPrimitiveOverestimationSizeEXT,
        cmd_set_extra_primitive_overestimation_size);
    SIGNATURE(vkCmdSetDepthClipEnableEXT, cmd_set_depth_clip_enable);
    SIGNATURE(vkCmdSetSampleLocationsEnableEXT, cmd_set_sample_locations_enable);
    SIGNATURE(vkCmdSetColorBlendAdvancedEXT, cmd_set_color_blend_advanced);
    SIGNATURE(vkCmdSetProvokingVertexModeEXT, cmd_set_provoking_vertex_mode);
    SIGNATURE(vkCmdSetLineRasterizationModeEXT, cmd_set_line_rasterization_mode);
    SIGNATURE(vkCmdSetLineStippleEnableEXT, cmd_set_line_stipple_enable);
    SIGNATURE(vkCmdSetDepthClipNegativeOneToOneEXT, cmd_set_depth_clip_negative_one_to_one);
#undef SIGNATURE
    for (const auto &command : commands)
        if ((command.groups & groups) && !std::strcmp(name, command.name))
            return command.function;
    return nullptr;
}

#ifdef OSVGPU_WDDM_FIXTURE
extern "C" const osvgpu_dynamic_state *osvgpu_vulkan_fixture_dynamic_state(
    VkCommandBuffer buffer)
{
    return buffer ? buffer->dynamic_state : nullptr;
}
#endif
