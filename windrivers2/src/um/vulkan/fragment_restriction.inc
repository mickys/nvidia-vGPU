// SPDX-License-Identifier: MIT
// VK_EXT_discard_rectangles, VK_EXT_color_write_enable and the sample mask of
// VK_EXT_extended_dynamic_state3. Included by osvgpu_vulkan_icd.cpp after
// dynamic_state.inc and before spirv_graphics.inc.
//
// All of it is done by the ICD with what the miniport already offers. Each draw
// record keeps its restriction (osvgpu_draw_fragment_state). When it executes:
//   - the discard rectangle test becomes one draw packet for each of the
//     disjoint scissor boxes that make up the passing part of the scissor.
//     The boxes do not overlap, so every pixel still sees the primitives of
//     the draw once and in order;
//   - a draw with a sample mask that removes the only sample is not sent;
//   - the draw packet always writes all four channels, so for a draw whose
//     effective color mask (colorWriteMask, or nothing while color writes are
//     disabled) is not all four, the ICD copies the draw's scissor box of the
//     attachment before the packets and puts the protected channels back after
//     them. The draw itself runs, so whatever else it writes is kept.
// This relies on the limits of the graphics profile: one single-sample,
// pitch-linear RGBA8 color attachment in host memory, no blending or logic op,
// no shader stores, no sample counter, and a queue that WAITS FOR EVERY PACKET.
// Whoever makes the queue asynchronous, or adds one of the others, must
// replace the copy with a color mask in the draw packet. D16 draws submit one
// triangle per packet within each box, before the protected channels are restored.
// Neither load operations nor vkCmdClearAttachments are affected: their
// records carry no restriction.
//
// They need attachment work, which lets one render pass take several packets.
// Without it nothing here is listed, reported, accepted or dispatched.

enum : uint32_t {
    OSVGPU_RESTRICT_DISCARD_RECTANGLES = 1u << 0, // VK_EXT_discard_rectangles
    OSVGPU_RESTRICT_COLOR_WRITE_EXTENSION = 1u << 1,
    OSVGPU_RESTRICT_COLOR_WRITE_FEATURE = 1u << 2,
    OSVGPU_RESTRICT_DYNAMIC_STATE3 = 1u << 3, // VK_EXT_extended_dynamic_state3
    OSVGPU_RESTRICT_SAMPLE_MASK_FEATURE = 1u << 4,
};

struct osvgpu_restriction_extension {
    const char *name;
    uint32_t spec_version, bit;
};

static const osvgpu_restriction_extension osvgpu_restriction_extensions[] = {
    {VK_EXT_DISCARD_RECTANGLES_EXTENSION_NAME, VK_EXT_DISCARD_RECTANGLES_SPEC_VERSION,
        OSVGPU_RESTRICT_DISCARD_RECTANGLES},
    {VK_EXT_COLOR_WRITE_ENABLE_EXTENSION_NAME, VK_EXT_COLOR_WRITE_ENABLE_SPEC_VERSION,
        OSVGPU_RESTRICT_COLOR_WRITE_EXTENSION},
#ifndef OSVGPU_DYNAMIC_STATE_FIXTURE
    // The dynamic state fixture offers this one itself, with every command.
    {VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME,
        VK_EXT_EXTENDED_DYNAMIC_STATE_3_SPEC_VERSION, OSVGPU_RESTRICT_DYNAMIC_STATE3},
#endif
};
static constexpr uint32_t osvgpu_restriction_extension_count =
    sizeof(osvgpu_restriction_extensions) / sizeof(osvgpu_restriction_extensions[0]);

// What the adapter can do.
static bool physical_fragment_restriction_supported(VkPhysicalDevice physical)
{
    return physical_graphics_enabled(physical, true, true, true);
}

// Whether the extensions of this file exist for this physical device's
// instance: the adapter supports them and their instance dependencies are
// enabled (device_extension_dependencies.inc). The three have the same
// dependency, so one answer serves their commands, features and properties.
static bool physical_restriction_available(VkPhysicalDevice physical)
{
    for (const auto &extension : osvgpu_restriction_extensions)
        if (!device_extension_dependencies_met(physical->instance, extension.name))
            return false;
    return physical_fragment_restriction_supported(physical);
}

// What the adapter can list. vkEnumerateDeviceExtensionProperties applies the
// instance dependency filter to each entry.
static uint32_t physical_restriction_extension_count(VkPhysicalDevice physical)
{
    return physical_fragment_restriction_supported(physical) ?
        osvgpu_restriction_extension_count : 0;
}

static void write_restriction_extension(uint32_t index, VkExtensionProperties &out)
{
    out = {};
    std::strcpy(out.extensionName, osvgpu_restriction_extensions[index].name);
    out.specVersion = osvgpu_restriction_extensions[index].spec_version;
}

// The extension bit of a name this physical device can enable, or zero.
static uint32_t restriction_extension_bit(VkPhysicalDevice physical, const char *name)
{
    for (const auto &extension : osvgpu_restriction_extensions)
        if (!std::strcmp(name, extension.name))
            return physical_fragment_restriction_supported(physical) &&
                device_extension_dependencies_met(physical->instance, name) ? extension.bit : 0;
    return 0;
}

// Reads one structure of the vkCreateDevice chain. Structures of extensions
// this device cannot offer are left alone, like any unknown structure.
static VkResult read_restriction_feature(VkPhysicalDevice physical,
    const VkBaseInStructure &node, uint32_t &requested)
{
    if (node.sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COLOR_WRITE_ENABLE_FEATURES_EXT) {
        if (physical_fragment_restriction_supported(physical) && reinterpret_cast<
                const VkPhysicalDeviceColorWriteEnableFeaturesEXT &>(node).colorWriteEnable)
            requested |= OSVGPU_RESTRICT_COLOR_WRITE_FEATURE;
    } else if (node.sType ==
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT) {
#ifndef OSVGPU_DYNAMIC_STATE_FIXTURE
        if (!physical_fragment_restriction_supported(physical)) return VK_SUCCESS;
        VkPhysicalDeviceExtendedDynamicState3FeaturesEXT features;
        std::memcpy(&features, &node, sizeof(features));
        if (features.extendedDynamicState3SampleMask)
            requested |= OSVGPU_RESTRICT_SAMPLE_MASK_FEATURE;
        features.extendedDynamicState3SampleMask = VK_FALSE;
        // Every other member is a feature this device does not offer. The
        // range ends at the last member: the structure has tail padding.
        constexpr size_t first = offsetof(VkPhysicalDeviceExtendedDynamicState3FeaturesEXT,
            extendedDynamicState3TessellationDomainOrigin);
        constexpr size_t end = offsetof(VkPhysicalDeviceExtendedDynamicState3FeaturesEXT,
            extendedDynamicState3ShadingRateImageEnable) + sizeof(VkBool32);
        const auto *bytes = reinterpret_cast<const unsigned char *>(&features);
        for (size_t at = first; at < end; ++at)
            if (bytes[at]) return VK_ERROR_FEATURE_NOT_PRESENT;
#endif
    }
    return VK_SUCCESS;
}

// Each feature needs its extension.
static bool restriction_request_valid(uint32_t enabled)
{
    return (!(enabled & OSVGPU_RESTRICT_COLOR_WRITE_FEATURE) ||
            (enabled & OSVGPU_RESTRICT_COLOR_WRITE_EXTENSION)) &&
        (!(enabled & OSVGPU_RESTRICT_SAMPLE_MASK_FEATURE) ||
            (enabled & OSVGPU_RESTRICT_DYNAMIC_STATE3));
}

static void fill_restriction_features(VkPhysicalDevice physical, void *chain)
{
    if (!physical_restriction_available(physical)) return;
    for (auto *item = static_cast<VkBaseOutStructure *>(chain); item; item = item->pNext) {
        if (item->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COLOR_WRITE_ENABLE_FEATURES_EXT) {
            reinterpret_cast<VkPhysicalDeviceColorWriteEnableFeaturesEXT *>(item)
                ->colorWriteEnable = VK_TRUE;
        }
#ifndef OSVGPU_DYNAMIC_STATE_FIXTURE
        else if (item->sType ==
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT) {
            auto *features =
                reinterpret_cast<VkPhysicalDeviceExtendedDynamicState3FeaturesEXT *>(item);
            const auto sType = features->sType;
            void *next = features->pNext;
            *features = {};
            features->sType = sType;
            features->pNext = next;
            features->extendedDynamicState3SampleMask = VK_TRUE;
        }
#endif
    }
}

// Returns whether the structure was one of ours.
static bool fill_restriction_properties(VkPhysicalDevice physical, VkBaseOutStructure *item)
{
    // The capability is asked for only when one of these is in the chain.
    if (item->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DISCARD_RECTANGLE_PROPERTIES_EXT) {
        if (!physical_restriction_available(physical)) return false;
        reinterpret_cast<VkPhysicalDeviceDiscardRectanglePropertiesEXT *>(item)
            ->maxDiscardRectangles = osvgpu_max_discard_rectangles;
        return true;
    }
#ifndef OSVGPU_DYNAMIC_STATE_FIXTURE
    if (item->sType ==
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_PROPERTIES_EXT) {
        if (!physical_restriction_available(physical)) return false;
        reinterpret_cast<VkPhysicalDeviceExtendedDynamicState3PropertiesEXT *>(item)
            ->dynamicPrimitiveTopologyUnrestricted = VK_FALSE;
        return true;
    }
#endif
    return false;
}

// ---- Command buffer setters ------------------------------------------------

static VKAPI_ATTR void VKAPI_CALL cmd_set_discard_rectangle(VkCommandBuffer buffer,
    uint32_t first, uint32_t count, const VkRect2D *rectangles)
{
    bool valid = rectangles && dynamic_range(first, count, osvgpu_max_discard_rectangles);
    // Unlike a pipeline's static rectangles, these may not start below zero or
    // end beyond the int32 range.
    for (uint32_t i = 0; valid && i < count; ++i)
        valid = rectangles[i].offset.x >= 0 && rectangles[i].offset.y >= 0 &&
            int64_t{rectangles[i].offset.x} + rectangles[i].extent.width <= INT32_MAX &&
            int64_t{rectangles[i].offset.y} + rectangles[i].extent.height <= INT32_MAX;
    auto *state = dynamic_state_for(buffer, valid);
    if (!state) return;
    std::memcpy(&state->discard_rectangles[first], rectangles, count * sizeof(*rectangles));
    state->discard_rectangle_mask |= dynamic_range_mask(first, count);
}

static VKAPI_ATTR void VKAPI_CALL cmd_set_discard_rectangle_enable(VkCommandBuffer buffer,
    VkBool32 enable)
{
    set_dynamic_value(buffer, dynamic_bool(enable), OSVGPU_DYN_DISCARD_RECTANGLE_ENABLE,
        &osvgpu_dynamic_state::discard_rectangle_enable, enable);
}

static VKAPI_ATTR void VKAPI_CALL cmd_set_discard_rectangle_mode(VkCommandBuffer buffer,
    VkDiscardRectangleModeEXT mode)
{
    set_dynamic_value(buffer, mode == VK_DISCARD_RECTANGLE_MODE_INCLUSIVE_EXT ||
            mode == VK_DISCARD_RECTANGLE_MODE_EXCLUSIVE_EXT,
        OSVGPU_DYN_DISCARD_RECTANGLE_MODE,
        &osvgpu_dynamic_state::discard_rectangle_mode, mode);
}

static VKAPI_ATTR void VKAPI_CALL cmd_set_color_write_enable(VkCommandBuffer buffer,
    uint32_t count, const VkBool32 *enables)
{
    // The count is bounded by maxColorAttachments, which is 1 on the only
    // devices that dispatch this command.
    const bool valid = count == 1 && enables && dynamic_bool(enables[0]);
    set_dynamic_value(buffer, valid, OSVGPU_DYN_COLOR_WRITE_ENABLE,
        &osvgpu_dynamic_state::color_write_enable, valid ? enables[0] : VK_FALSE);
}

// ---- Pipeline state --------------------------------------------------------

// Handles one of this file's dynamic states. "handled" says whether it was one.
// A state whose extension or feature is not enabled, or that is listed twice,
// refuses the pipeline.
static bool restriction_dynamic_state(VkDynamicState state, uint32_t enabled,
    osvgpu_pipeline_fragment_state &out, bool &handled)
{
    uint32_t needed = 0;
    bool *flag = nullptr;
    switch (state) {
    case VK_DYNAMIC_STATE_DISCARD_RECTANGLE_EXT:
        needed = OSVGPU_RESTRICT_DISCARD_RECTANGLES;
        flag = &out.dynamic_discard_rectangles;
        break;
    case VK_DYNAMIC_STATE_DISCARD_RECTANGLE_ENABLE_EXT:
        needed = OSVGPU_RESTRICT_DISCARD_RECTANGLES;
        flag = &out.dynamic_discard_enable;
        break;
    case VK_DYNAMIC_STATE_DISCARD_RECTANGLE_MODE_EXT:
        needed = OSVGPU_RESTRICT_DISCARD_RECTANGLES;
        flag = &out.dynamic_discard_mode;
        break;
    case VK_DYNAMIC_STATE_COLOR_WRITE_ENABLE_EXT:
        needed = OSVGPU_RESTRICT_COLOR_WRITE_FEATURE;
        flag = &out.dynamic_color_write;
        break;
    case VK_DYNAMIC_STATE_SAMPLE_MASK_EXT:
        needed = OSVGPU_RESTRICT_SAMPLE_MASK_FEATURE;
        flag = &out.dynamic_sample_mask;
        break;
    default:
        handled = false;
        return true;
    }
    handled = true;
    if (!(enabled & needed) || *flag) return false;
    *flag = true;
    return true;
}

// The static values of a pipeline whose dynamic flags are already in "out".
// "restrict" is false on a device without attachment work, which takes no
// sample mask. The pipeline's own chain and the color blend state's chain each
// read the applicable structure of an enabled extension and skip other nodes.
static bool restriction_pipeline_state(const VkGraphicsPipelineCreateInfo &info,
    uint32_t enabled, bool restrict_draws, osvgpu_pipeline_fragment_state &out)
{
    const VkPipelineDiscardRectangleStateCreateInfoEXT *discard = nullptr;
    const VkPipelineColorWriteCreateInfoEXT *color = nullptr;
    if (walk_create_info_chain(info.pNext, [&](const VkBaseInStructure &node) {
            if (node.sType ==
                    VK_STRUCTURE_TYPE_PIPELINE_DISCARD_RECTANGLE_STATE_CREATE_INFO_EXT &&
                (enabled & OSVGPU_RESTRICT_DISCARD_RECTANGLES)) {
                discard = reinterpret_cast<
                    const VkPipelineDiscardRectangleStateCreateInfoEXT *>(&node);
            }
            return VK_SUCCESS;
        }) != VK_SUCCESS)
        return false;
    if (!info.pColorBlendState || !info.pMultisampleState) return false;
    if (walk_create_info_chain(info.pColorBlendState->pNext,
            [&](const VkBaseInStructure &node) {
                if (node.sType == VK_STRUCTURE_TYPE_PIPELINE_COLOR_WRITE_CREATE_INFO_EXT &&
                    (enabled & OSVGPU_RESTRICT_COLOR_WRITE_EXTENSION)) {
                    color = reinterpret_cast<const VkPipelineColorWriteCreateInfoEXT *>(&node);
                }
                return VK_SUCCESS;
            }) != VK_SUCCESS)
        return false;

    // Without attachment work the ICD cannot restore channels (see above).
    const VkColorComponentFlags all = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
        VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    out.color_write_mask = info.pColorBlendState->pAttachments[0].colorWriteMask;
    if ((out.color_write_mask & ~all) || (!restrict_draws && out.color_write_mask != all))
        return false;

    out.color_write = true;
    if (color) {
        if (color->attachmentCount != info.pColorBlendState->attachmentCount ||
            color->attachmentCount != 1 || !color->pColorWriteEnables)
            return false;
        // The array is ignored while the state is dynamic.
        if (!out.dynamic_color_write) {
            if (!dynamic_bool(color->pColorWriteEnables[0]) ||
                (!color->pColorWriteEnables[0] &&
                    !(enabled & OSVGPU_RESTRICT_COLOR_WRITE_FEATURE)))
                return false;
            out.color_write = color->pColorWriteEnables[0] == VK_TRUE;
        }
    }

    const VkSampleMask *mask = info.pMultisampleState->pSampleMask;
    if (mask && !restrict_draws) return false;
    out.sample_mask = !out.dynamic_sample_mask && mask ? mask[0] : ~VkSampleMask{0};

    // Without the structure there is no test, unless the rectangles are
    // dynamic: then all of them take part (VUID-vkCmdDraw-09236) once the
    // enable, which can only be on if it is dynamic too, says so.
    out.discard_mode = VK_DISCARD_RECTANGLE_MODE_EXCLUSIVE_EXT;
    out.discard_count = out.dynamic_discard_rectangles ? osvgpu_max_discard_rectangles : 0;
    out.discard_enable = false;
    if (discard) {
        if (discard->flags || discard->discardRectangleCount > osvgpu_max_discard_rectangles ||
            (discard->discardRectangleMode != VK_DISCARD_RECTANGLE_MODE_INCLUSIVE_EXT &&
             discard->discardRectangleMode != VK_DISCARD_RECTANGLE_MODE_EXCLUSIVE_EXT))
            return false;
        out.discard_count = discard->discardRectangleCount;
        out.discard_enable = discard->discardRectangleCount != 0;
        if (!out.dynamic_discard_mode) out.discard_mode = discard->discardRectangleMode;
        if (!out.dynamic_discard_rectangles && out.discard_count) {
            if (!discard->pDiscardRectangles) return false;
            // Any rectangle is legal here, including negative offsets.
            std::memcpy(out.discard_rectangles, discard->pDiscardRectangles,
                out.discard_count * sizeof(VkRect2D));
        }
    }
    return true;
}

// vkCmdBindPipeline: a state the pipeline fixes makes the command buffer's
// value for it undefined.
static void invalidate_restriction_dynamic_state(osvgpu_dynamic_state &state,
    const osvgpu_pipeline_fragment_state &pipeline)
{
    const auto forget = [&](bool dynamic, osvgpu_dynamic_bit bit) {
        if (!dynamic) state.valid &= ~(uint64_t{1} << bit);
    };
    if (!pipeline.dynamic_discard_rectangles) state.discard_rectangle_mask = 0;
    forget(pipeline.dynamic_discard_enable, OSVGPU_DYN_DISCARD_RECTANGLE_ENABLE);
    forget(pipeline.dynamic_discard_mode, OSVGPU_DYN_DISCARD_RECTANGLE_MODE);
    forget(pipeline.dynamic_color_write, OSVGPU_DYN_COLOR_WRITE_ENABLE);
    forget(pipeline.dynamic_sample_mask, OSVGPU_DYN_SAMPLE_MASK);
}

// The restriction of a draw being recorded. False if the draw needs a dynamic
// value that has not been set.
static bool resolve_draw_fragment_state(const osvgpu_dynamic_state *state,
    const osvgpu_pipeline_fragment_state &pipeline, osvgpu_draw_fragment_state &out)
{
    out = {};
    const auto is_set = [&](osvgpu_dynamic_bit bit) { return state && state->is_set(bit); };

    bool color_write = pipeline.color_write;
    if (pipeline.dynamic_color_write) {
        if (!is_set(OSVGPU_DYN_COLOR_WRITE_ENABLE)) return false;
        color_write = state->color_write_enable == VK_TRUE;
    }
    VkSampleMask sample_mask = pipeline.sample_mask;
    if (pipeline.dynamic_sample_mask) {
        if (!is_set(OSVGPU_DYN_SAMPLE_MASK)) return false;
        sample_mask = state->sample_mask[0];
    }
    out.no_coverage = !(sample_mask & 1u);
    const VkColorComponentFlags all = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
        VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    out.preserve_channels = all & ~(color_write ? pipeline.color_write_mask : 0u);

    bool discard = pipeline.discard_enable;
    if (pipeline.dynamic_discard_enable) {
        if (!is_set(OSVGPU_DYN_DISCARD_RECTANGLE_ENABLE)) return false;
        discard = state->discard_rectangle_enable == VK_TRUE;
    }
    if (!discard) return true;
    out.discard_enabled = true;
    out.discard_mode = pipeline.discard_mode;
    if (pipeline.dynamic_discard_mode) {
        if (!is_set(OSVGPU_DYN_DISCARD_RECTANGLE_MODE)) return false;
        out.discard_mode = state->discard_rectangle_mode;
    }
    out.discard_count = pipeline.discard_count;
    if (pipeline.dynamic_discard_rectangles) {
        const uint32_t needed = (1u << out.discard_count) - 1u;
        if (needed && (!state || (state->discard_rectangle_mask & needed) != needed))
            return false;
        if (needed)
            std::memcpy(out.discard_rectangles, state->discard_rectangles,
                out.discard_count * sizeof(VkRect2D));
    } else {
        std::memcpy(out.discard_rectangles, pipeline.discard_rectangles,
            sizeof(out.discard_rectangles));
    }
    return true;
}

// ---- Color write mask ------------------------------------------------------

// The pixels of one box of the color attachment, copied before a draw whose
// color mask protects some channels. restore() puts exactly those channels back.
// "pixels" is the first byte of the box in the pitch-linear RGBA8 attachment.
struct osvgpu_preserved_channels {
    unsigned char *pixels = nullptr;
    unsigned char *copy = nullptr;
    size_t pitch = 0, row_bytes = 0, rows = 0;
    uint32_t channels = 0; // VkColorComponentFlags; bit i is byte i of a pixel

    bool save(unsigned char *attachment, size_t attachment_pitch, const int32_t (&box)[4],
        uint32_t preserve)
    {
        pitch = attachment_pitch;
        row_bytes = static_cast<size_t>(box[2] - box[0]) * 4;
        rows = static_cast<size_t>(box[3] - box[1]);
        channels = preserve;
        pixels = attachment + static_cast<size_t>(box[1]) * pitch +
            static_cast<size_t>(box[0]) * 4;
        copy = static_cast<unsigned char *>(std::malloc(row_bytes * rows));
        if (!copy) return false;
        MemoryBarrier();
        for (size_t y = 0; y < rows; ++y)
            std::memcpy(copy + y * row_bytes, pixels + y * pitch, row_bytes);
        return true;
    }
    void restore()
    {
        if (!copy) return;
        MemoryBarrier();
        for (size_t y = 0; y < rows; ++y)
            for (size_t x = 0; x < row_bytes; ++x)
                if (channels & (1u << (x & 3u)))
                    pixels[y * pitch + x] = copy[y * row_bytes + x];
        MemoryBarrier();
    }
    ~osvgpu_preserved_channels() { std::free(copy); }
};

// ---- Dispatch --------------------------------------------------------------

// The four commands that belong to this file. The sample mask setter and the
// other nine commands of VK_EXT_extended_dynamic_state3 that need no further
// extension come from dynamic_state.inc (group eds3_base).
static PFN_vkVoidFunction restriction_command(const char *name, uint32_t enabled)
{
#define RESTRICTION_PROC(vk_name, function, bit) \
    static_assert(__is_same(decltype(&function), PFN_##vk_name), #vk_name); \
    if ((enabled & bit) && !std::strcmp(name, #vk_name)) \
        return reinterpret_cast<PFN_vkVoidFunction>(function)
    RESTRICTION_PROC(vkCmdSetDiscardRectangleEXT, cmd_set_discard_rectangle,
        OSVGPU_RESTRICT_DISCARD_RECTANGLES);
    RESTRICTION_PROC(vkCmdSetDiscardRectangleEnableEXT, cmd_set_discard_rectangle_enable,
        OSVGPU_RESTRICT_DISCARD_RECTANGLES);
    RESTRICTION_PROC(vkCmdSetDiscardRectangleModeEXT, cmd_set_discard_rectangle_mode,
        OSVGPU_RESTRICT_DISCARD_RECTANGLES);
    RESTRICTION_PROC(vkCmdSetColorWriteEnableEXT, cmd_set_color_write_enable,
        OSVGPU_RESTRICT_COLOR_WRITE_EXTENSION);
#undef RESTRICTION_PROC
    return nullptr;
}

// What vkGetInstanceProcAddr resolves if the extensions are available on some
// physical device of the instance (physical_restriction_available).
static PFN_vkVoidFunction restriction_instance_command(const char *name)
{
    if (auto command = restriction_command(name,
            OSVGPU_RESTRICT_DISCARD_RECTANGLES | OSVGPU_RESTRICT_COLOR_WRITE_EXTENSION))
        return command;
    return dynamic_state_proc(name, osvgpu_dynamic_group_eds3_base);
}
