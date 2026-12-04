// SPDX-License-Identifier: MIT
// Rasterizer discard, primitive restart, polygon mode, the colour blend of the
// single target and VK_EXT_extended_dynamic_state2/3 on the WDDM graphics path.
// The harness (fake KMT, scene, geometry) is test_vulkan_raster_state.cpp.
//
// Native (pixels, through a Vulkan loader; vertex.spv, fragment.spv and
// constant-color.spv in the current directory):
//   test_vulkan_output_state.exe output|absent <vulkan-1.dll> [<icd.dll>]
// "output" needs a miniport with the output state capability; "absent" one
// without it and checks that nothing of this was offered.
//
// Fixture (the ICD linked with a fake KMT): every submitted packet is passed to
// the miniport's encoder, and the packet and C997 methods are checked.
// Recording rejections (invalid usage) are tested only here.
//   test_vulkan_output_state_fixture.exe [no-output-bit | no-raster-bit]
#define OSVGPU_OUTPUT_STATE_TEST
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-variable"
#include "test_vulkan_raster_state.cpp"

#include <algorithm>
#include <cmath>

// The commands of VK_EXT_extended_dynamic_state2 and of the part of the third
// extension that needs no further extension.
#define EDS2_FUNCTIONS(X) X(vkCmdSetRasterizerDiscardEnableEXT) \
    X(vkCmdSetPrimitiveRestartEnableEXT) X(vkCmdSetDepthBiasEnableEXT) \
    X(vkCmdSetLogicOpEXT) X(vkCmdSetPatchControlPointsEXT)
#define EDS3_FUNCTIONS(X) X(vkCmdSetPolygonModeEXT) X(vkCmdSetColorBlendEnableEXT) \
    X(vkCmdSetColorBlendEquationEXT) X(vkCmdSetColorWriteMaskEXT) \
    X(vkCmdSetDepthClampEnableEXT) X(vkCmdSetRasterizationSamplesEXT) \
    X(vkCmdSetSampleMaskEXT) X(vkCmdSetAlphaToCoverageEnableEXT) \
    X(vkCmdSetAlphaToOneEnableEXT) X(vkCmdSetLogicOpEnableEXT)
#define MORE_FUNCTIONS(X) X(vkCmdClearAttachments)
#define DECLARE(name) static PFN_##name p_##name;
EDS2_FUNCTIONS(DECLARE)
EDS3_FUNCTIONS(DECLARE)
MORE_FUNCTIONS(DECLARE)
DECLARE(vkGetPhysicalDeviceFeatures)
DECLARE(vkGetPhysicalDeviceProperties2KHR)
#undef DECLARE

static VkShaderModule constant_shader;

// ------------------------------------------------------------------ device --
struct device_request {
    bool eds1 = true, eds2 = true, eds3 = true;
    bool fill = true;          // fillModeNonSolid
    bool features2 = false;    // Core features through VkPhysicalDeviceFeatures2.
    VkBool32 ds1 = VK_TRUE, ds2 = VK_TRUE;
    VkBool32 sample_mask = VK_FALSE;
    VkBool32 ds3_enable = VK_TRUE, ds3_equation = VK_TRUE, ds3_mask = VK_TRUE,
        ds3_polygon = VK_TRUE;
    std::function<void(VkPhysicalDeviceExtendedDynamicState2FeaturesEXT &,
        VkPhysicalDeviceExtendedDynamicState3FeaturesEXT &, VkPhysicalDeviceFeatures &)> edit;
};

static VkResult make_output_device(const device_request &request)
{
    const float priority = 1;
    VkDeviceQueueCreateInfo queue_info{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &priority;
    VkPhysicalDeviceExtendedDynamicStateFeaturesEXT first{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT};
    first.extendedDynamicState = request.eds1 ? request.ds1 : VK_FALSE;
    VkPhysicalDeviceExtendedDynamicState2FeaturesEXT second{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_2_FEATURES_EXT};
    second.extendedDynamicState2 = request.eds2 ? request.ds2 : VK_FALSE;
    VkPhysicalDeviceExtendedDynamicState3FeaturesEXT third{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT};
    if (request.eds3) {
        third.extendedDynamicState3SampleMask = request.sample_mask;
        third.extendedDynamicState3ColorBlendEnable = request.ds3_enable;
        third.extendedDynamicState3ColorBlendEquation = request.ds3_equation;
        third.extendedDynamicState3ColorWriteMask = request.ds3_mask;
        third.extendedDynamicState3PolygonMode = request.ds3_polygon;
    }
    VkPhysicalDeviceFeatures core{};
    core.fillModeNonSolid = request.fill;
    if (request.edit) request.edit(second, third, core);
    VkPhysicalDeviceFeatures2 core2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    core2.features = core;
    // Each structure only with its extension.
    void *chain = nullptr;
    auto push = [&chain](auto &node) { node.pNext = chain; chain = &node; };
    if (request.eds3) push(third);
    if (request.eds2) push(second);
    if (request.eds1) push(first);
    if (request.features2) push(core2);
    std::vector<const char *> names;
    if (request.eds1) names.push_back(VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME);
    if (request.eds2) names.push_back(VK_EXT_EXTENDED_DYNAMIC_STATE_2_EXTENSION_NAME);
    if (request.eds3) names.push_back(VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME);
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    info.pNext = chain;
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue_info;
    info.enabledExtensionCount = static_cast<uint32_t>(names.size());
    info.ppEnabledExtensionNames = names.data();
    info.pEnabledFeatures = request.features2 ? nullptr : &core;
    device = VK_NULL_HANDLE;
    return p_vkCreateDevice(physical, &info, nullptr, &device);
}

static void destroy_only_device()
{
    auto destroy = reinterpret_cast<PFN_vkDestroyDevice>(
        p_vkGetDeviceProcAddr(device, "vkDestroyDevice"));
    NEED(destroy);
    destroy(device, nullptr);
}

static int resolve_output_functions()
{
    int resolved = 0;
#define LOAD(name) p_##name = reinterpret_cast<PFN_##name>(p_vkGetDeviceProcAddr(device, #name)); \
    resolved += p_##name != nullptr;
    EDS2_FUNCTIONS(LOAD)
    EDS3_FUNCTIONS(LOAD)
#undef LOAD
    return resolved;
}

static void load_more_functions()
{
#define LOAD(name) load_one(p_##name, #name);
    MORE_FUNCTIONS(LOAD)
#undef LOAD
}

// ---------------------------------------------------------------- pipeline --
static VkPipelineColorBlendAttachmentState opaque(VkColorComponentFlags mask = 15)
{
    return {VK_FALSE, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO, VK_BLEND_OP_ADD,
        VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO, VK_BLEND_OP_ADD, mask};
}

static VkPipelineColorBlendAttachmentState blending(VkBlendFactor source,
    VkBlendFactor destination, VkBlendOp op, VkBlendFactor alpha_source,
    VkBlendFactor alpha_destination, VkBlendOp alpha_op, VkColorComponentFlags mask = 15)
{
    return {VK_TRUE, source, destination, op, alpha_source, alpha_destination, alpha_op, mask};
}

struct description {
    VkPrimitiveTopology topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkCullModeFlags cull = VK_CULL_MODE_NONE;
    bool restart = false, discard = false;
    VkPolygonMode polygon = VK_POLYGON_MODE_FILL;
    VkPipelineColorBlendAttachmentState blend = opaque();
    float constants[4] = {};
    std::vector<VkDynamicState> dynamic;
    uint32_t stages = 2;
    bool no_output_state = false; // Null viewport, multisample and blend state.
    bool null_attachments = false;
    float line_width = 1;
    VkViewport viewport = full_viewport;
    bool depth_bias = false, logic_op = false;
};

static VkResult make_output_pipeline(const description &state, VkPipeline &pipeline,
    VkPipelineCache cache = VK_NULL_HANDLE)
{
    VkPipelineShaderStageCreateInfo stages[2]{};
    for (auto &stage : stages)
        stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vertex_shader;
    stages[0].pName = "copyPosition";
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = constant_shader;
    stages[1].pName = "shade";
    const VkVertexInputBindingDescription binding{0, 16, VK_VERTEX_INPUT_RATE_VERTEX};
    const VkVertexInputAttributeDescription attribute{0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 0};
    VkPipelineVertexInputStateCreateInfo input{
        VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    input.vertexBindingDescriptionCount = input.vertexAttributeDescriptionCount = 1;
    input.pVertexBindingDescriptions = &binding;
    input.pVertexAttributeDescriptions = &attribute;
    VkPipelineInputAssemblyStateCreateInfo assembly{
        VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = state.topology;
    assembly.primitiveRestartEnable = state.restart;
    VkPipelineViewportStateCreateInfo views{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    views.viewportCount = views.scissorCount = 1;
    views.pViewports = &state.viewport;
    views.pScissors = &full_scissor;
    for (VkDynamicState item : state.dynamic) {
        if (item == VK_DYNAMIC_STATE_VIEWPORT) views.pViewports = nullptr;
        if (item == VK_DYNAMIC_STATE_SCISSOR) views.pScissors = nullptr;
        if (item == VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT) {
            views.viewportCount = 0;
            views.pViewports = nullptr;
        }
        if (item == VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT) {
            views.scissorCount = 0;
            views.pScissors = nullptr;
        }
    }
    VkPipelineRasterizationStateCreateInfo raster{
        VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.lineWidth = state.line_width;
    raster.cullMode = state.cull;
    raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    raster.rasterizerDiscardEnable = state.discard;
    raster.polygonMode = state.polygon;
    raster.depthBiasEnable = state.depth_bias;
    VkPipelineMultisampleStateCreateInfo multisample{
        VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendStateCreateInfo blend{
        VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blend.attachmentCount = 1;
    blend.pAttachments = state.null_attachments ? nullptr : &state.blend;
    blend.logicOpEnable = state.logic_op;
    std::memcpy(blend.blendConstants, state.constants, sizeof(state.constants));
    VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamic.dynamicStateCount = static_cast<uint32_t>(state.dynamic.size());
    dynamic.pDynamicStates = state.dynamic.data();
    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    info.stageCount = state.stages;
    info.pStages = stages;
    info.pVertexInputState = &input;
    info.pInputAssemblyState = &assembly;
    info.pRasterizationState = &raster;
    if (!state.no_output_state) {
        info.pViewportState = &views;
        info.pMultisampleState = &multisample;
        info.pColorBlendState = &blend;
    }
    info.pDynamicState = state.dynamic.empty() ? nullptr : &dynamic;
    info.layout = layout;
    info.renderPass = pass;
    info.basePipelineIndex = -1;
    pipeline = VK_NULL_HANDLE;
    return p_vkCreateGraphicsPipelines(device, cache, 1, &info, nullptr, &pipeline);
}

// Pipelines live until the end of the suite.
static std::vector<VkPipeline> pipelines;
static VkPipeline output_pipeline(const description &state)
{
    VkPipeline pipeline;
    const VkResult result = make_output_pipeline(state, pipeline);
    if (result != VK_SUCCESS) std::printf("pipeline in %s: %d\n", current_case, result);
    NEED(result == VK_SUCCESS);
    pipelines.push_back(pipeline);
    return pipeline;
}

// ------------------------------------------------------------------ colour --
// The source colour (constant-color.spv), the clear colour and the blend
// constants that the cases use, all exact in UNORM8.
static const int source_bytes[4] = {204, 102, 51, 153};
static const int clear_bytes[4] = {51, 153, 255, 102};
static const float blend_constants[4] = {0.6f, 0.2f, 0.4f, 0.8f};

struct colour { int c[4]; };
static const colour source_colour{{204, 102, 51, 153}};
static const colour clear_colour{{51, 153, 255, 102}};

static double factor_value(VkBlendFactor factor, int channel, const double s[4],
    const double d[4], const double k[4])
{
    switch (static_cast<int>(factor)) {
    case 0: return 0;
    case 1: return 1;
    case 2: return s[channel];
    case 3: return 1 - s[channel];
    case 4: return d[channel];
    case 5: return 1 - d[channel];
    case 6: return s[3];
    case 7: return 1 - s[3];
    case 8: return d[3];
    case 9: return 1 - d[3];
    case 10: return k[channel];
    case 11: return 1 - k[channel];
    case 12: return k[3];
    case 13: return 1 - k[3];
    case 14: return channel < 3 ? std::min(s[3], 1 - d[3]) : 1;
    }
    return 0;
}

// The Vulkan blend and write mask equations, in double precision.
static colour blended(const VkPipelineColorBlendAttachmentState &state,
    const float constants[4], const colour &destination = clear_colour)
{
    double s[4], d[4], k[4];
    for (int i = 0; i < 4; ++i) {
        s[i] = source_bytes[i] / 255.0;
        d[i] = destination.c[i] / 255.0;
        k[i] = std::min(1.0, std::max(0.0, static_cast<double>(constants[i])));
    }
    colour out = destination;
    for (int i = 0; i < 4; ++i) {
        if (!(state.colorWriteMask & (1u << i))) continue;
        double value = s[i];
        if (state.blendEnable) {
            const bool alpha = i == 3;
            const VkBlendOp op = alpha ? state.alphaBlendOp : state.colorBlendOp;
            const double a = s[i] * factor_value(
                alpha ? state.srcAlphaBlendFactor : state.srcColorBlendFactor, i, s, d, k);
            const double b = d[i] * factor_value(
                alpha ? state.dstAlphaBlendFactor : state.dstColorBlendFactor, i, s, d, k);
            value = op == VK_BLEND_OP_ADD ? a + b : op == VK_BLEND_OP_SUBTRACT ? a - b :
                op == VK_BLEND_OP_REVERSE_SUBTRACT ? b - a :
                op == VK_BLEND_OP_MIN ? std::min(s[i], d[i]) : std::max(s[i], d[i]);
        }
        out.c[i] = static_cast<int>(std::min(1.0, std::max(0.0, value)) * 255 + 0.5);
    }
    return out;
}

static bool pixel_is(uint32_t x, uint32_t y, const colour &want, int tolerance)
{
    const unsigned char *actual = pixels + (y * extent + x) * 4;
    bool matches = true;
    for (int c = 0; c < 4; ++c) matches &= std::abs(actual[c] - want.c[c]) <= tolerance;
    return matches;
}

static void expect_pixel(const sample &point, const colour &want)
{
    // One step for the UNORM8 conversion of a blended value; exact otherwise.
    const bool matches = pixel_is(point.x, point.y, want, 1);
    CHECK(matches);
    const unsigned char *actual = pixels + (point.y * extent + point.x) * 4;
    std::printf("%s %s %s (%u,%u) = %u %u %u %u want %d %d %d %d\n",
        matches ? "pixel" : "BADPIXEL", current_case, point.name, point.x, point.y,
        actual[0], actual[1], actual[2], actual[3], want.c[0], want.c[1], want.c[2], want.c[3]);
}

// All six samples: those named show "colour", the others the clear colour.
static std::function<void()> covers(std::set<std::string> covered,
    colour shown = source_colour)
{
    return [=] {
        for (const auto &point : samples)
            expect_pixel(point, covered.count(point.name) ? shown : clear_colour);
    };
}

// The two triangles of the pair, each with its own colour.
static std::function<void()> pair_colours(colour left, colour right)
{
    return [=] {
        for (const auto &point : samples)
            expect_pixel(point, !std::strcmp(point.name, "a") || !std::strcmp(point.name, "L") ?
                left : !std::strcmp(point.name, "b") ? right : clear_colour);
    };
}

static uint32_t drawn_pixels()
{
    uint32_t count = 0;
    for (uint32_t y = 0; y < extent; ++y)
        for (uint32_t x = 0; x < extent; ++x) count += !pixel_is(x, y, clear_colour, 0);
    return count;
}

static bool drawn_near(uint32_t x, uint32_t y)
{
    for (int dy = -1; dy <= 1; ++dy)
        for (int dx = -1; dx <= 1; ++dx)
            if (!pixel_is(x + dx, y + dy, clear_colour, 0)) return true;
    return false;
}

struct spot { uint32_t x, y; };
// The left triangle's corners are (3.2,6.4), (3.2,57.6) and (28.8,6.4); the
// right one's (35.2,6.4), (60.8,6.4) and (35.2,57.6).
static const spot corners[2][3] = {{{3, 6}, {3, 57}, {28, 6}}, {{35, 6}, {60, 6}, {35, 57}}};
static const spot middles[2][3] = {{{3, 32}, {16, 6}, {16, 32}}, {{35, 32}, {48, 6}, {48, 32}}};
static const spot centres[2] = {{11, 23}, {43, 23}};

enum shape { none, filled, lines, points };

// What each triangle of the pair looks like, and how many pixels were written.
static std::function<void()> shapes(shape left, shape right)
{
    return [=] {
        const shape wanted[2] = {left, right};
        uint32_t low = 0, high = 0;
        for (int side = 0; side < 2; ++side) {
            const shape want = wanted[side];
            const bool centre = !pixel_is(centres[side].x, centres[side].y, clear_colour, 0);
            CHECK(centre == (want == filled));
            for (const auto &item : corners[side])
                if (want == lines || want == points) CHECK(drawn_near(item.x, item.y));
                else if (want == none) CHECK(!drawn_near(item.x, item.y));
            for (const auto &item : middles[side])
                CHECK(drawn_near(item.x, item.y) == (want == lines || want == filled));
            // Area 655; perimeter about 128 pixels along the major axes; a
            // one-pixel point writes exactly one pixel.
            low += want == filled ? 600 : want == lines ? 115 : want == points ? 3 : 0;
            high += want == filled ? 710 : want == lines ? 142 : want == points ? 3 : 0;
        }
        const uint32_t count = drawn_pixels();
        const bool matches = count >= low && count <= high;
        CHECK(matches);
        std::printf("%s %s drawn pixels %u want %u..%u\n", matches ? "pixel" : "BADPIXEL",
            current_case, count, low, high);
        // Every written pixel has the shader's colour.
        uint32_t other = 0;
        for (uint32_t y = 0; y < extent; ++y)
            for (uint32_t x = 0; x < extent; ++x)
                other += !pixel_is(x, y, clear_colour, 0) && !pixel_is(x, y, source_colour, 0);
        CHECK(!other);
    };
}

// ------------------------------------------------------------------ packets --
// What the miniport should receive for one draw. The Vulkan state is encoded
// here independently of the driver.
struct wire_draw {
    bool output = false;
    bool restart = false;
    uint32_t polygon = 0;
    VkPipelineColorBlendAttachmentState blend = opaque();
    float constants[4] = {};
    uint32_t stride = 16;
    float depth_low = 0, depth_high = 1; // The viewport's depth clamp range.
};

static wire_draw plain_packet() { return {}; }
static wire_draw blend_packet(const VkPipelineColorBlendAttachmentState &state,
    const float *constants = nullptr)
{
    wire_draw out;
    out.output = state.blendEnable || state.colorWriteMask != 15;
    out.blend = state;
    if (constants) std::memcpy(out.constants, constants, sizeof(out.constants));
    return out;
}
static wire_draw polygon_packet(uint32_t polygon)
{
    wire_draw out;
    out.output = polygon != 0;
    out.polygon = polygon;
    return out;
}
static wire_draw restart_packet()
{
    wire_draw out;
    out.output = out.restart = true;
    return out;
}

#ifdef OSVGPU_WDDM_FIXTURE
static osvgpu_spirv_output_state expected_output(const wire_draw &draw)
{
    // Indexed by VkBlendFactor; the alpha equation takes alpha components.
    static const uint32_t colour_code[15] = {1, 2, 3, 4, 9, 10, 5, 6, 7, 8, 14, 15, 20, 21, 11};
    static const uint32_t alpha_code[15] = {1, 2, 5, 6, 7, 8, 5, 6, 7, 8, 14, 15, 14, 15, 2};
    osvgpu_spirv_output_state out{};
    out.flags = draw.restart;
    out.polygon_mode = draw.polygon;
    out.blend.write_mask = draw.blend.colorWriteMask;
    if (!draw.blend.blendEnable) return out;
    const auto &b = draw.blend;
    const bool low = b.colorBlendOp >= VK_BLEND_OP_MIN, alpha_low = b.alphaBlendOp >= VK_BLEND_OP_MIN;
    out.blend.enable = 1;
    out.blend.color_op = b.colorBlendOp + 1;
    out.blend.color_src = low ? 2 : colour_code[b.srcColorBlendFactor];
    out.blend.color_dst = low ? 2 : colour_code[b.dstColorBlendFactor];
    out.blend.alpha_op = b.alphaBlendOp + 1;
    out.blend.alpha_src = alpha_low ? 2 : alpha_code[b.srcAlphaBlendFactor];
    out.blend.alpha_dst = alpha_low ? 2 : alpha_code[b.dstAlphaBlendFactor];
    auto constant = [](VkBlendFactor f) {
        return f >= VK_BLEND_FACTOR_CONSTANT_COLOR &&
            f <= VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
    };
    if ((!low && (constant(b.srcColorBlendFactor) || constant(b.dstColorBlendFactor))) ||
        (!alpha_low && (constant(b.srcAlphaBlendFactor) || constant(b.dstAlphaBlendFactor))))
        for (int i = 0; i < 4; ++i) {
            const float value = std::min(1.0f, std::max(0.0f, draw.constants[i]));
            std::memcpy(&out.blend.constant[i], &value, 4);
        }
    return out;
}
#endif

static void check_output_packets(const std::vector<wire_draw> &expected)
{
#ifdef OSVGPU_WDDM_FIXTURE
    CHECK(fake::draws.size() == expected.size());
    for (size_t i = 0; i < fake::draws.size() && i < expected.size(); ++i) {
        const auto &s = fake::draws[i];
        const auto &want = expected[i];
        const uint32_t operation = s.packet.draw.work.pass.draw.operation;
        CHECK(s.status == OSVGPU_OK);
        CHECK((operation == OSVGPU_WDDM_COMMAND_SPIRV_OUTPUT_DRAW) == want.output);
        CHECK(!want.output || s.bytes == sizeof(osvgpu_wddm_spirv_output_draw));
        CHECK(s.packet.draw.work.pass.draw.state.stride == want.stride);
        if (want.output) // The output packet carries the raster state's depth range.
            CHECK(!std::memcmp(&s.packet.raster.depth_min, &want.depth_low, 4) &&
                !std::memcmp(&s.packet.raster.depth_max, &want.depth_high, 4));
        const auto output = expected_output(want);
        if (want.output) {
            const bool same = !std::memcmp(&s.output, &output, sizeof(output));
            CHECK(same);
            if (!same) {
                const auto *got = reinterpret_cast<const uint32_t *>(&s.output);
                const auto *wanted = reinterpret_cast<const uint32_t *>(&output);
                for (size_t w = 0; w < sizeof(output) / 4; ++w)
                    if (got[w] != wanted[w]) std::printf("  word %zu = 0x%x want 0x%x\n", w,
                        got[w], wanted[w]);
            }
        }
        const auto polygon = fake::method_values(s.push, 0x0dac);
        CHECK(polygon.size() == 1 && polygon[0] ==
            (want.polygon == 1 ? 0x1b01u : want.polygon == 2 ? 0x1b00u : 0x1b02u));
        const auto restart = fake::method_values(s.push, 0x1644);
        CHECK(restart.size() == 1 && restart[0] == (want.restart ? 1u : 0u));
        const auto enable = fake::method_values(s.push, 0x1360);
        CHECK(enable.size() == 1 && enable[0] == output.blend.enable);
        const auto mask = fake::method_values(s.push, 0x1a00);
        const uint32_t m = want.blend.colorWriteMask;
        CHECK(mask.size() == 1 && mask[0] ==
            ((m & 1) | (m & 2) << 3 | (m & 4) << 6 | (m & 8) << 9));
    }
#else
    (void)expected;
#endif
}

// ------------------------------------------------------------------- cases --
static void begin_output_commands(const VkClearValue *value = nullptr)
{
    NEED(p_vkResetCommandBuffer(command, 0) == VK_SUCCESS);
    VkCommandBufferBeginInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    NEED(p_vkBeginCommandBuffer(command, &info) == VK_SUCCESS);
    VkClearValue clear{};
    for (int i = 0; i < 4; ++i) clear.color.float32[i] = clear_bytes[i] / 255.0f;
    VkRenderPassBeginInfo render{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    render.renderPass = pass;
    render.framebuffer = framebuffer;
    render.renderArea = full_scissor;
    render.clearValueCount = 1;
    render.pClearValues = value ? value : &clear;
    p_vkCmdBeginRenderPass(command, &render, VK_SUBPASS_CONTENTS_INLINE);
}

static void output_case(const std::string &name, const std::function<void()> &record,
    const std::function<void()> &pixel_check, const std::vector<wire_draw> &packets)
{
    static std::vector<std::string *> names;
    names.push_back(new std::string(name));
    current_case = names.back()->c_str();
    const int before = failures;
    begin_output_commands();
    record();
    const VkResult ended = end_commands();
    CHECK(ended == VK_SUCCESS);
    if (ended == VK_SUCCESS) {
#ifdef OSVGPU_WDDM_FIXTURE
        fake::draws.clear();
#endif
        NEED(p_vkResetFences(device, 1, &fence) == VK_SUCCESS);
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &command;
        const VkResult submitted = p_vkQueueSubmit(queue, 1, &submit, fence);
        CHECK(submitted == VK_SUCCESS);
        if (submitted == VK_SUCCESS) {
            NEED(p_vkWaitForFences(device, 1, &fence, VK_TRUE, 5000000000ull) == VK_SUCCESS);
            if (fixture_build) check_output_packets(packets);
            else pixel_check();
        }
    }
    ++cases_run;
    std::printf("case %s %s\n", current_case, failures == before ? "ok" : "FAILED");
}

// One draw of the triangle pair with a pipeline and any state set after it.
static std::function<void()> pair_draw(VkPipeline pipeline,
    std::function<void()> state = [] {})
{
    return [=] {
        bind(pipeline);
        state();
        vertices_at(at_pair);
        draw(6);
    };
}

static void set_scissor_half(bool right)
{
    const VkRect2D half{{right ? 32 : 0, 0}, {32, 64}};
    p_vkCmdSetScissor(command, 0, 1, &half);
}

static void static_blend_cases()
{
    static const char *factor_names[15] = {"zero", "one", "src-color", "inv-src-color",
        "dst-color", "inv-dst-color", "src-alpha", "inv-src-alpha", "dst-alpha",
        "inv-dst-alpha", "constant-color", "inv-constant-color", "constant-alpha",
        "inv-constant-alpha", "src-alpha-saturate"};
    auto one_case = [&](const std::string &name,
            const VkPipelineColorBlendAttachmentState &blend, const float *constants) {
        description state;
        state.blend = blend;
        std::memcpy(state.constants, constants, sizeof(state.constants));
        const colour want = blended(blend, constants);
        output_case(name, pair_draw(output_pipeline(state)), pair_colours(want, want),
            {blend_packet(blend, constants)});
    };
    // Every factor in the source and in the destination position, of both
    // equations. The other term is zero so each factor shows alone.
    for (int f = 0; f < 15; ++f) {
        const auto factor = static_cast<VkBlendFactor>(f);
        one_case(std::string("factor-src-") + factor_names[f],
            blending(factor, VK_BLEND_FACTOR_ZERO, VK_BLEND_OP_ADD, factor,
                VK_BLEND_FACTOR_ZERO, VK_BLEND_OP_ADD), blend_constants);
        one_case(std::string("factor-dst-") + factor_names[f],
            blending(VK_BLEND_FACTOR_ZERO, factor, VK_BLEND_OP_ADD, VK_BLEND_FACTOR_ZERO,
                factor, VK_BLEND_OP_ADD), blend_constants);
    }
    static const char *op_names[5] = {"add", "subtract", "reverse-subtract", "min", "max"};
    for (int op = 0; op < 5; ++op)
        one_case(std::string("op-color-") + op_names[op] + "-alpha-" + op_names[(op + 2) % 5],
            blending(VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_DST_COLOR,
                static_cast<VkBlendOp>(op), VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA,
                VK_BLEND_FACTOR_ONE, static_cast<VkBlendOp>((op + 2) % 5)), blend_constants);
    one_case("separate-alpha", blending(VK_BLEND_FACTOR_SRC_ALPHA,
        VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_OP_ADD, VK_BLEND_FACTOR_ONE,
        VK_BLEND_FACTOR_ZERO, VK_BLEND_OP_ADD), blend_constants);
    const float outside[4] = {2.0f, -1.0f, 0.4f, 1.5f};
    one_case("constants-clamped", blending(VK_BLEND_FACTOR_CONSTANT_COLOR,
        VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR, VK_BLEND_OP_ADD,
        VK_BLEND_FACTOR_CONSTANT_ALPHA, VK_BLEND_FACTOR_ZERO, VK_BLEND_OP_ADD), outside);
    auto disabled = blending(VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ZERO, VK_BLEND_OP_ADD,
        VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ZERO, VK_BLEND_OP_ADD);
    disabled.blendEnable = VK_FALSE;
    one_case("blend-disabled-ignores-factors", disabled, blend_constants);
    for (uint32_t mask = 0; mask < 16; ++mask)
        one_case("write-mask-" + std::to_string(mask), opaque(mask), blend_constants);
    for (uint32_t mask : {5u, 10u})
        one_case("blend-with-write-mask-" + std::to_string(mask),
            blending(VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE, VK_BLEND_OP_ADD,
                VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE, VK_BLEND_OP_ADD, mask),
            blend_constants);
}

static const VkPipelineColorBlendAttachmentState additive = blending(VK_BLEND_FACTOR_ONE,
    VK_BLEND_FACTOR_ONE, VK_BLEND_OP_ADD, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE,
    VK_BLEND_OP_SUBTRACT);

static void blend_order_cases()
{
    description state;
    state.blend = additive;
    const VkPipeline add = output_pipeline(state);
    const VkPipeline plain = output_pipeline(description{});
    const colour once = blended(additive, blend_constants);
    const colour twice = blended(additive, blend_constants, once);
    // Two draws blend with each other's result.
    output_case("blend-accumulates", [&] {
            bind(add);
            vertices_at(at_pair);
            draw(6);
            draw(3);
        }, pair_colours(twice, once),
        {blend_packet(additive), blend_packet(additive)});
    // A draw without blend or mask after one with them.
    description masked_state;
    masked_state.blend = opaque(0);
    const VkPipeline masked = output_pipeline(masked_state);
    output_case("blend-then-plain", [&] {
            bind(add);
            vertices_at(at_pair);
            draw(3, 0);
            bind(plain);
            vertices_at(at_pair);
            draw(3, 3);
        }, pair_colours(once, source_colour), {blend_packet(additive), plain_packet()});
    output_case("masked-then-plain", [&] {
            bind(masked);
            vertices_at(at_pair);
            draw(3, 0);
            bind(plain);
            vertices_at(at_pair);
            draw(3, 3);
        }, pair_colours(clear_colour, source_colour),
        {blend_packet(opaque(0)), plain_packet()});
    // vkCmdClearAttachments writes every channel after a masked draw.
    output_case("clear-after-masked-draw", [&] {
            bind(masked);
            vertices_at(at_pair);
            draw(6);
            VkClearAttachment attachment{};
            attachment.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            attachment.clearValue.color.float32[1] = 1;
            const VkClearRect rect{full_scissor, 0, 1};
            p_vkCmdClearAttachments(command, 1, &attachment, 1, &rect);
        }, [] { for (const auto &point : samples) expect_pixel(point, {{0, 255, 0, 0}}); },
        {blend_packet(opaque(0))});
}

static void dynamic_blend_cases()
{
    const auto equation_of = [](const VkPipelineColorBlendAttachmentState &b) {
        return VkColorBlendEquationEXT{b.srcColorBlendFactor, b.dstColorBlendFactor,
            b.colorBlendOp, b.srcAlphaBlendFactor, b.dstAlphaBlendFactor, b.alphaBlendOp};
    };
    const auto first = blending(VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_SRC_COLOR,
        VK_BLEND_OP_ADD, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE,
        VK_BLEND_OP_REVERSE_SUBTRACT);
    const auto second = blending(VK_BLEND_FACTOR_DST_ALPHA, VK_BLEND_FACTOR_ONE,
        VK_BLEND_OP_REVERSE_SUBTRACT, VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ZERO,
        VK_BLEND_OP_ADD);

    // Each command alone, with a static value that says the opposite.
    for (VkBool32 value : {VK_TRUE, VK_FALSE}) {
        description state;
        state.blend = first;
        state.blend.blendEnable = !value;
        state.dynamic = {VK_DYNAMIC_STATE_COLOR_BLEND_ENABLE_EXT};
        auto effective = first;
        effective.blendEnable = value;
        const colour want = blended(effective, blend_constants);
        output_case(value ? "dynamic-blend-enable-on" : "dynamic-blend-enable-off",
            pair_draw(output_pipeline(state), [=] {
                const VkBool32 other = !value;
                p_vkCmdSetColorBlendEnableEXT(command, 0, 1, &other);
                p_vkCmdSetColorBlendEnableEXT(command, 0, 1, &value); // The last one wins.
            }), pair_colours(want, want), {blend_packet(effective)});
    }
    {
        description state;
        state.blend = first;
        state.dynamic = {VK_DYNAMIC_STATE_COLOR_BLEND_EQUATION_EXT};
        const colour want = blended(second, blend_constants);
        const VkColorBlendEquationEXT equation = equation_of(second);
        output_case("dynamic-blend-equation", pair_draw(output_pipeline(state),
            [=] { p_vkCmdSetColorBlendEquationEXT(command, 0, 1, &equation); }),
            pair_colours(want, want), {blend_packet(second)});
    }
    for (uint32_t mask : {0u, 1u, 2u, 4u, 8u, 15u}) {
        description state;
        state.blend = opaque(15u ^ mask);
        state.dynamic = {VK_DYNAMIC_STATE_COLOR_WRITE_MASK_EXT};
        const colour want = blended(opaque(mask), blend_constants);
        output_case("dynamic-write-mask-" + std::to_string(mask),
            pair_draw(output_pipeline(state), [=] {
                const VkColorComponentFlags value = mask;
                p_vkCmdSetColorWriteMaskEXT(command, 0, 1, &value);
            }), pair_colours(want, want), {blend_packet(opaque(mask))});
    }
    {
        // vkCmdSetBlendConstants: the static constants would give another colour.
        const auto constant = blending(VK_BLEND_FACTOR_CONSTANT_COLOR,
            VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA, VK_BLEND_OP_ADD,
            VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR, VK_BLEND_FACTOR_ZERO, VK_BLEND_OP_ADD);
        description state;
        state.blend = constant;
        for (float &value : state.constants) value = 1;
        state.dynamic = {VK_DYNAMIC_STATE_BLEND_CONSTANTS};
        const VkPipeline pipeline = output_pipeline(state);
        const colour want = blended(constant, blend_constants);
        output_case("dynamic-blend-constants", pair_draw(pipeline, [] {
                const float zero[4] = {};
                p_vkCmdSetBlendConstants(command, zero);
                p_vkCmdSetBlendConstants(command, blend_constants);
            }), pair_colours(want, want), {blend_packet(constant, blend_constants)});
        const float other[4] = {0.2f, 1.0f, 0.0f, 0.2f};
        output_case("dynamic-blend-constants-per-draw", [&] {
                bind(pipeline);
                vertices_at(at_pair);
                p_vkCmdSetBlendConstants(command, blend_constants);
                draw(3, 0);
                p_vkCmdSetBlendConstants(command, other);
                draw(3, 3);
            }, pair_colours(want, blended(constant, other)),
            {blend_packet(constant, blend_constants), blend_packet(constant, other)});
        // A blend without constant factors does not need the constants set.
        state.blend = second;
        const colour unconstant = blended(second, blend_constants);
        output_case("dynamic-blend-constants-unused",
            pair_draw(output_pipeline(state)), pair_colours(unconstant, unconstant),
            {blend_packet(second)});
    }
    // All of them dynamic, changed between two draws.
    description state;
    state.blend = opaque(0);
    state.dynamic = {VK_DYNAMIC_STATE_COLOR_BLEND_ENABLE_EXT,
        VK_DYNAMIC_STATE_COLOR_BLEND_EQUATION_EXT, VK_DYNAMIC_STATE_COLOR_WRITE_MASK_EXT,
        VK_DYNAMIC_STATE_BLEND_CONSTANTS};
    const VkPipeline pipeline = output_pipeline(state);
    auto left = first;
    left.colorWriteMask = 7;
    output_case("dynamic-blend-per-draw", [&] {
            bind(pipeline);
            vertices_at(at_pair);
            VkBool32 enable = VK_TRUE;
            VkColorComponentFlags mask = 7;
            VkColorBlendEquationEXT equation = equation_of(first);
            p_vkCmdSetColorBlendEnableEXT(command, 0, 1, &enable);
            p_vkCmdSetColorBlendEquationEXT(command, 0, 1, &equation);
            p_vkCmdSetColorWriteMaskEXT(command, 0, 1, &mask);
            draw(3, 0);
            enable = VK_FALSE;
            mask = 10;
            p_vkCmdSetColorBlendEnableEXT(command, 0, 1, &enable);
            p_vkCmdSetColorWriteMaskEXT(command, 0, 1, &mask);
            draw(3, 3);
        }, pair_colours(blended(left, blend_constants), blended(opaque(10), blend_constants)),
        {blend_packet(left), blend_packet(opaque(10))});
}

static void polygon_cases()
{
    static const struct { const char *name; VkPolygonMode mode; shape want; uint32_t wire; }
        modes[] = {{"fill", VK_POLYGON_MODE_FILL, filled, 0},
            {"line", VK_POLYGON_MODE_LINE, lines, 1},
            {"point", VK_POLYGON_MODE_POINT, points, 2}};
    for (const auto &item : modes) {
        description state;
        state.polygon = item.mode;
        output_case(std::string("static-polygon-") + item.name,
            pair_draw(output_pipeline(state)), shapes(item.want, item.want),
            {polygon_packet(item.wire)});
        // Culling applies to polygons in every mode. The left triangle is the
        // counter-clockwise one.
        state.cull = VK_CULL_MODE_BACK_BIT;
        wire_draw culled = polygon_packet(item.wire);
        output_case(std::string("static-polygon-cull-back-") + item.name,
            pair_draw(output_pipeline(state)), shapes(item.want, none), {culled});
    }
    // The dynamic mode replaces a static mode that says something else.
    for (int i = 0; i < 3; ++i) {
        description state;
        state.polygon = modes[(i + 1) % 3].mode;
        state.dynamic = {VK_DYNAMIC_STATE_POLYGON_MODE_EXT};
        const VkPolygonMode mode = modes[i].mode;
        output_case(std::string("dynamic-polygon-") + modes[i].name,
            pair_draw(output_pipeline(state), [mode] {
                p_vkCmdSetPolygonModeEXT(command, VK_POLYGON_MODE_LINE);
                p_vkCmdSetPolygonModeEXT(command, mode);
            }), shapes(modes[i].want, modes[i].want), {polygon_packet(modes[i].wire)});
    }
    description state;
    state.dynamic = {VK_DYNAMIC_STATE_POLYGON_MODE_EXT, VK_DYNAMIC_STATE_LINE_WIDTH};
    state.line_width = 7; // Ignored: the width is dynamic.
    const VkPipeline pipeline = output_pipeline(state);
    output_case("dynamic-polygon-per-draw", [&] {
            bind(pipeline);
            vertices_at(at_pair);
            p_vkCmdSetLineWidth(command, 1.0f);
            p_vkCmdSetPolygonModeEXT(command, VK_POLYGON_MODE_LINE);
            draw(3, 0);
            p_vkCmdSetPolygonModeEXT(command, VK_POLYGON_MODE_FILL);
            draw(3, 3);
        }, shapes(lines, filled), {polygon_packet(1), plain_packet()});
    // In a strip the shared edge is drawn too.
    description strip;
    strip.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    strip.polygon = VK_POLYGON_MODE_LINE;
    wire_draw packet = polygon_packet(1);
    output_case("static-polygon-line-strip", [p = output_pipeline(strip)] {
            bind(p);
            vertices_at(at_strip);
            draw(4);
        }, [] {
            CHECK(drawn_near(32, 32)); // The diagonal between the two triangles.
            CHECK(drawn_near(6, 32) && drawn_near(32, 6) && drawn_near(57, 32) &&
                drawn_near(32, 57));
            CHECK(!drawn_near(20, 20) && !drawn_near(44, 44));
            std::printf("pixel %s drawn pixels %u\n", current_case, drawn_pixels());
        }, {packet});
}

// The index buffer of this suite, by byte offset.
static constexpr VkDeviceSize index_strip = 0, index_relative = 16, index_wide = 32,
    index_fan = 64;
static void fill_restart_indices()
{
    void *data;
    NEED(p_vkMapMemory(device, index_memory, 0, VK_WHOLE_SIZE, 0, &data) == VK_SUCCESS);
    unsigned char *bytes = static_cast<unsigned char *>(data);
    const uint16_t first = at_strip / 16, fan = at_fan / 16;
    // The strip's first three vertices, then all ones. Without restart that
    // index is vertex 65535, the quad's fourth corner.
    const uint16_t strip[4] = {first, uint16_t(first + 1), uint16_t(first + 2), 0xffff};
    const uint16_t relative[4] = {0, 1, 2, 0xffff};
    const uint32_t wide[4] = {first, uint32_t(first + 1), uint32_t(first + 2), 0xffffffffu};
    // Two fan triangles with a restart between them.
    const uint16_t fans[7] = {fan, uint16_t(fan + 1), uint16_t(fan + 2), 0xffff,
        uint16_t(fan + 1), uint16_t(fan + 2), uint16_t(fan + 3)};
    std::memcpy(bytes + index_strip, strip, sizeof(strip));
    std::memcpy(bytes + index_relative, relative, sizeof(relative));
    std::memcpy(bytes + index_wide, wide, sizeof(wide));
    std::memcpy(bytes + index_fan, fans, sizeof(fans));
    p_vkUnmapMemory(device, index_memory);
}

static const std::set<std::string> first_triangle{"a", "b", "T", "L"};

static std::function<void()> indexed_draw(VkPipeline pipeline, VkDeviceSize offset,
    VkIndexType type, uint32_t count, int32_t vertex_offset = 0,
    std::function<void()> state = [] {})
{
    return [=] {
        bind(pipeline);
        state();
        vertices_at(0);
        p_vkCmdBindIndexBuffer(command, indices, offset, type);
        p_vkCmdDrawIndexed(command, count, 1, 0, vertex_offset, 0);
    };
}

static void restart_cases()
{
    description strip;
    strip.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    const VkPipeline off = output_pipeline(strip);
    strip.restart = true;
    const VkPipeline on = output_pipeline(strip);
    output_case("restart-off-16", indexed_draw(off, index_strip, VK_INDEX_TYPE_UINT16, 4),
        covers(fan_quad), {plain_packet()});
    output_case("static-restart-16", indexed_draw(on, index_strip, VK_INDEX_TYPE_UINT16, 4),
        covers(first_triangle), {restart_packet()});
    output_case("static-restart-32", indexed_draw(on, index_wide, VK_INDEX_TYPE_UINT32, 4),
        covers(first_triangle), {restart_packet()});
    // The index is compared before vertexOffset is added.
    output_case("static-restart-vertex-offset",
        indexed_draw(on, index_relative, VK_INDEX_TYPE_UINT16, 4, at_strip / 16),
        covers(first_triangle), {restart_packet()});
    description fan;
    fan.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
    fan.restart = true;
    output_case("static-restart-fan",
        indexed_draw(output_pipeline(fan), index_fan, VK_INDEX_TYPE_UINT16, 7),
        covers({"a", "L", "B", "R"}), {restart_packet()});
    // Restart does not change a non-indexed draw.
    output_case("restart-non-indexed", [&] {
            bind(on);
            vertices_at(at_strip);
            draw(4);
        }, covers(fan_quad), {plain_packet()});
    for (VkBool32 value : {VK_TRUE, VK_FALSE}) {
        description state;
        state.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
        state.restart = !value;
        state.dynamic = {VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE};
        output_case(value ? "dynamic-restart-on" : "dynamic-restart-off",
            indexed_draw(output_pipeline(state), index_strip, VK_INDEX_TYPE_UINT16, 4, 0,
                [value] {
                    p_vkCmdSetPrimitiveRestartEnableEXT(command, !value);
                    p_vkCmdSetPrimitiveRestartEnableEXT(command, value);
                }),
            covers(value ? first_triangle : fan_quad),
            {value ? restart_packet() : plain_packet()});
    }
}

static void discard_cases()
{
    description state;
    state.discard = true;
    state.stages = 1;
    state.no_output_state = true;
    const VkPipeline vertex_only = output_pipeline(state);
    output_case("static-discard-vertex-only", pair_draw(vertex_only), covers({}), {});
    description full;
    full.discard = true;
    output_case("static-discard", pair_draw(output_pipeline(full)), covers({}), {});
    const VkPipeline plain = output_pipeline(description{});
    output_case("static-discard-then-draw", [&] {
            bind(vertex_only);
            vertices_at(at_pair);
            draw(6);
            bind(plain);
            vertices_at(at_pair);
            draw(3, 3);
        }, pair_colours(clear_colour, source_colour), {plain_packet()});
    for (VkBool32 value : {VK_TRUE, VK_FALSE}) {
        description dynamic;
        dynamic.discard = !value;
        dynamic.dynamic = {VK_DYNAMIC_STATE_RASTERIZER_DISCARD_ENABLE};
        output_case(value ? "dynamic-discard-on" : "dynamic-discard-off",
            pair_draw(output_pipeline(dynamic), [value] {
                p_vkCmdSetRasterizerDiscardEnableEXT(command, !value);
                p_vkCmdSetRasterizerDiscardEnableEXT(command, value);
            }), covers(value ? std::set<std::string>{} : pair_coverage(true, true)),
            value ? std::vector<wire_draw>{} : std::vector<wire_draw>{plain_packet()});
    }
    description dynamic;
    dynamic.dynamic = {VK_DYNAMIC_STATE_RASTERIZER_DISCARD_ENABLE};
    const VkPipeline pipeline = output_pipeline(dynamic);
    output_case("dynamic-discard-per-draw", [&] {
            bind(pipeline);
            vertices_at(at_pair);
            p_vkCmdSetRasterizerDiscardEnableEXT(command, VK_TRUE);
            draw(3, 0);
            p_vkCmdSetRasterizerDiscardEnableEXT(command, VK_FALSE);
            draw(3, 3);
        }, pair_colours(clear_colour, source_colour), {plain_packet()});
    // vkCmdSetDepthBiasEnableEXT: without a depth attachment the bias changes
    // nothing. A driver that ignored the command would pass this too.
    description bias;
    bias.dynamic = {VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE};
    const VkPipeline biased = output_pipeline(bias);
    for (VkBool32 value : {VK_TRUE, VK_FALSE})
        output_case(value ? "depth-bias-enable-no-attachment-on" :
            "depth-bias-enable-no-attachment-off", pair_draw(biased,
                [value] { p_vkCmdSetDepthBiasEnableEXT(command, value); }),
            covers(pair_coverage(true, true)), {plain_packet()});
}

// Binding a static-discard pipeline, whose viewport state is ignored, leaves
// the dynamic viewport and scissor of the command buffer as they were.
static void discard_binding_cases()
{
    description discard;
    discard.discard = true;
    discard.stages = 1;
    discard.no_output_state = true;
    description discard_dynamic = discard;
    discard_dynamic.dynamic = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    description state;
    state.dynamic = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    const VkPipeline drawing = output_pipeline(state);
    for (const auto &between : {output_pipeline(discard), output_pipeline(discard_dynamic)})
        output_case("discard-pipeline-keeps-viewport", [&] {
                p_vkCmdSetViewport(command, 0, 1, &full_viewport);
                p_vkCmdSetScissor(command, 0, 1, &full_scissor);
                bind(between);
                vertices_at(at_pair);
                draw(6);
                bind(drawing);
                draw(6);
            }, covers(pair_coverage(true, true)), {plain_packet()});
}

// With stride zero every vertex is the first one. In point mode such a triangle
// must not fetch the other corners.
static void stride_zero_point_case()
{
    description state;
    state.polygon = VK_POLYGON_MODE_POINT;
    state.dynamic = {VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE};
    wire_draw packet = polygon_packet(2);
    packet.stride = 0;
    output_case("polygon-point-stride-0", [p = output_pipeline(state)] {
            bind(p);
            const VkDeviceSize offset = at_pair, stride = 0;
            p_vkCmdBindVertexBuffers2EXT(command, 0, 1, &vertex, &offset, nullptr, &stride);
            draw(6);
        }, [] {
            const uint32_t count = drawn_pixels();
            CHECK(count <= 1 && (!count || drawn_near(3, 6)));
            CHECK(!drawn_near(3, 57) && !drawn_near(28, 6));
            std::printf("pixel %s drawn pixels %u\n", current_case, count);
        }, {packet});
}

// A pipeline whose refusal fails one check and leaves the other cases running.
static VkPipeline wanted_pipeline_of(const description &state)
{
    VkPipeline pipeline = VK_NULL_HANDLE;
    CHECK(make_output_pipeline(state, pipeline) == VK_SUCCESS && pipeline);
    if (pipeline) pipelines.push_back(pipeline);
    return pipeline;
}

// Legal combinations of static and dynamic state: each pipeline must be
// created and draw.
static void legal_combination_cases()
{
    // Static depth bias, with no depth attachment to bias.
    description biased;
    biased.depth_bias = true;
    biased.blend = blending(VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO, VK_BLEND_OP_ADD,
        VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO, VK_BLEND_OP_ADD);
    output_case("static-depth-bias-with-blend", pair_draw(output_pipeline(biased)),
        covers(pair_coverage(true, true)), {blend_packet(biased.blend)});
    // Every dynamic state of the three extensions and of Vulkan 1.0 that this
    // pipeline can have, in one pipeline.
    description every;
    every.dynamic = all_dynamic;
    every.dynamic.insert(every.dynamic.end(), core_states.begin(), core_states.end());
    for (VkDynamicState item : {VK_DYNAMIC_STATE_RASTERIZER_DISCARD_ENABLE,
            VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE,
            VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE, VK_DYNAMIC_STATE_POLYGON_MODE_EXT,
            VK_DYNAMIC_STATE_COLOR_BLEND_ENABLE_EXT,
            VK_DYNAMIC_STATE_COLOR_BLEND_EQUATION_EXT,
            VK_DYNAMIC_STATE_COLOR_WRITE_MASK_EXT})
        every.dynamic.push_back(item);
    const VkPipeline all = wanted_pipeline_of(every);
    if (all) output_case("every-dynamic-state", [=] {
            bind(all);
            set_core_states();
            vertices2_at(at_pair, VK_WHOLE_SIZE, 16);
            set_all(dynamic_values{});
            p_vkCmdSetRasterizerDiscardEnableEXT(command, VK_FALSE);
            p_vkCmdSetPrimitiveRestartEnableEXT(command, VK_FALSE);
            p_vkCmdSetDepthBiasEnableEXT(command, VK_TRUE);
            p_vkCmdSetPolygonModeEXT(command, VK_POLYGON_MODE_FILL);
            const VkBool32 no = VK_FALSE;
            const VkColorComponentFlags every_channel = 15;
            p_vkCmdSetColorBlendEnableEXT(command, 0, 1, &no);
            p_vkCmdSetColorWriteMaskEXT(command, 0, 1, &every_channel);
            draw(6);
        }, covers(pair_coverage(true, true)), {plain_packet()});
    // Blending with a depth range of its own.
    description ranged;
    ranged.blend = additive;
    ranged.dynamic = {VK_DYNAMIC_STATE_VIEWPORT};
    wire_draw packet = blend_packet(additive);
    packet.depth_low = 0.25f;
    packet.depth_high = 0.75f;
    const colour sum = blended(additive, blend_constants);
    output_case("blend-depth-range", pair_draw(output_pipeline(ranged), [] {
            VkViewport viewport = full_viewport;
            viewport.minDepth = 0.75f;
            viewport.maxDepth = 0.25f;
            p_vkCmdSetViewport(command, 0, 1, &viewport);
        }), pair_colours(sum, sum), {packet});
    // A static restart enable from the strip class restarts nothing once a
    // command has made the topology a list.
    description list;
    list.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    list.restart = true;
    list.dynamic = {VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY};
    output_case("static-restart-dynamic-list", pair_draw(output_pipeline(list), [] {
            p_vkCmdSetPrimitiveTopologyEXT(command, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
        }), covers(pair_coverage(true, true)), {plain_packet()});
}

// State of the other extension and of output state in one draw.
static void combined_cases()
{
    description state;
    state.blend = additive;
    state.polygon = VK_POLYGON_MODE_LINE;
    state.dynamic = {VK_DYNAMIC_STATE_CULL_MODE, VK_DYNAMIC_STATE_SCISSOR};
    const VkPipeline pipeline = output_pipeline(state);
    wire_draw packet = blend_packet(additive);
    packet.polygon = 1;
    output_case("blend-lines-cull-scissor", [&] {
            bind(pipeline);
            set_scissor_half(false);
            p_vkCmdSetCullModeEXT(command, VK_CULL_MODE_NONE);
            vertices_at(at_pair);
            draw(6);
        }, [] {
            CHECK(drawn_near(16, 32) && !drawn_near(11, 23) && !drawn_near(48, 32) &&
                !drawn_near(35, 32));
            std::printf("pixel %s drawn pixels %u\n", current_case, drawn_pixels());
        }, {packet});
    description masked;
    masked.blend = blending(VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO, VK_BLEND_OP_ADD,
        VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO, VK_BLEND_OP_ADD);
    masked.dynamic = {VK_DYNAMIC_STATE_SAMPLE_MASK_EXT, VK_DYNAMIC_STATE_COLOR_WRITE_MASK_EXT};
    const auto set_sample_mask = reinterpret_cast<PFN_vkCmdSetSampleMaskEXT>(
        p_vkGetDeviceProcAddr(device, "vkCmdSetSampleMaskEXT"));
    NEED(set_sample_mask);
    const VkPipeline mask_pipeline = output_pipeline(masked);
    const VkColorComponentFlags all = 15;
    for (VkSampleMask mask : {0u, 1u}) {
        output_case(mask ? "fragment-sample-mask-with-output" : "fragment-sample-mask-no-coverage",
            [&] {
                bind(mask_pipeline);
                set_sample_mask(command, VK_SAMPLE_COUNT_1_BIT, &mask);
                p_vkCmdSetColorWriteMaskEXT(command, 0, 1, &all);
                vertices_at(at_pair);
                draw(6);
            }, covers(pair_coverage(mask != 0, mask != 0)),
            mask ? std::vector<wire_draw>{blend_packet(masked.blend)} : std::vector<wire_draw>{});
    }

}

#ifdef OSVGPU_WDDM_FIXTURE
// -------------------------------------------- invalid usage and refusals --
static void refused_recording(const char *name, const std::function<void()> &record)
{
    current_case = name;
    begin_output_commands();
    record();
    CHECK(end_commands() != VK_SUCCESS);
    ++cases_run;
}

static void accepted_recording(const char *name, const std::function<void()> &record)
{
    current_case = name;
    begin_output_commands();
    record();
    CHECK(end_commands() == VK_SUCCESS);
    ++cases_run;
}

static void refused_pipeline(const description &state, int line)
{
    VkPipeline out;
    const VkResult result = make_output_pipeline(state, out);
    ++checks;
    if (result != VK_ERROR_FEATURE_NOT_PRESENT || out) {
        ++failures;
        std::printf("FAIL line %d: pipeline result %d\n", line, result);
    }
}
#define REFUSED_PIPELINE(state) refused_pipeline((state), __LINE__)

static void output_rejection_cases()
{
    const VkBool32 yes = VK_TRUE;
    const VkColorComponentFlags all = 15;
    const VkColorBlendEquationEXT equation{VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE,
        VK_BLEND_OP_ADD, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE, VK_BLEND_OP_ADD};
    const VkColorBlendEquationEXT constant{VK_BLEND_FACTOR_CONSTANT_COLOR,
        VK_BLEND_FACTOR_ONE, VK_BLEND_OP_ADD, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE,
        VK_BLEND_OP_ADD};
    description everything;
    everything.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    everything.dynamic = {VK_DYNAMIC_STATE_RASTERIZER_DISCARD_ENABLE,
        VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE, VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE,
        VK_DYNAMIC_STATE_POLYGON_MODE_EXT, VK_DYNAMIC_STATE_LINE_WIDTH,
        VK_DYNAMIC_STATE_COLOR_BLEND_ENABLE_EXT, VK_DYNAMIC_STATE_COLOR_WRITE_MASK_EXT,
        VK_DYNAMIC_STATE_COLOR_BLEND_EQUATION_EXT, VK_DYNAMIC_STATE_BLEND_CONSTANTS};
    const VkPipeline dynamic = output_pipeline(everything);
    // Sets all states except "missing".
    auto set_all_but = [&](int missing, const VkColorBlendEquationEXT &blend) {
        if (missing != 0) p_vkCmdSetRasterizerDiscardEnableEXT(command, VK_FALSE);
        if (missing != 1) p_vkCmdSetPrimitiveRestartEnableEXT(command, VK_FALSE);
        if (missing != 2) p_vkCmdSetDepthBiasEnableEXT(command, VK_FALSE);
        if (missing != 3) p_vkCmdSetPolygonModeEXT(command, VK_POLYGON_MODE_LINE);
        if (missing != 4) p_vkCmdSetLineWidth(command, 1);
        if (missing != 5) p_vkCmdSetColorBlendEnableEXT(command, 0, 1, &yes);
        if (missing != 6) p_vkCmdSetColorWriteMaskEXT(command, 0, 1, &all);
        if (missing != 7) p_vkCmdSetColorBlendEquationEXT(command, 0, 1, &blend);
        if (missing != 8) p_vkCmdSetBlendConstants(command, blend_constants);
    };
    auto use = [&](const std::function<void()> &state) {
        return [&, state] {
            bind(dynamic);
            state();
            vertices_at(at_strip);
            draw(4);
        };
    };
    accepted_recording("all-dynamic-set", use([&] { set_all_but(-1, constant); }));
    static const char *missing_names[9] = {"missing-discard", "missing-restart",
        "missing-depth-bias-enable", "missing-polygon-mode", "missing-line-width",
        "missing-blend-enable", "missing-write-mask", "missing-equation",
        "missing-constants"};
    for (int missing = 0; missing < 9; ++missing)
        refused_recording(missing_names[missing], use([&, missing] {
            set_all_but(missing, constant);
        }));
    // Constants are needed only by a constant factor, the equation only by an
    // enabled blend, and nothing of the output state by a discarded draw.
    accepted_recording("constants-not-needed", use([&] { set_all_but(8, equation); }));
    accepted_recording("equation-not-needed", use([&] {
        set_all_but(7, equation);
        const VkBool32 no = VK_FALSE;
        p_vkCmdSetColorBlendEnableEXT(command, 0, 1, &no);
    }));
    accepted_recording("discarded-needs-no-output-state", use([&] {
        p_vkCmdSetRasterizerDiscardEnableEXT(command, VK_TRUE);
        p_vkCmdSetPrimitiveRestartEnableEXT(command, VK_FALSE);
    }));
    refused_recording("line-width-2", use([&] {
        set_all_but(-1, equation);
        p_vkCmdSetLineWidth(command, 2);
    }));
    refused_recording("polygon-fill-rectangle", use([&] {
        set_all_but(-1, equation);
        p_vkCmdSetPolygonModeEXT(command, VK_POLYGON_MODE_FILL_RECTANGLE_NV);
    }));
    refused_recording("restart-with-dynamic-list", [&] {
        description list = everything;
        list.dynamic.push_back(VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY);
        bind(output_pipeline(list));
        set_all_but(1, equation);
        p_vkCmdSetPrimitiveRestartEnableEXT(command, VK_TRUE);
        p_vkCmdSetPrimitiveTopologyEXT(command, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
        vertices_at(at_strip);
        draw(4);
    });
    for (VkBlendFactor factor : {VK_BLEND_FACTOR_SRC1_COLOR,
            VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA})
        refused_recording("dynamic-dual-source", use([&, factor] {
            VkColorBlendEquationEXT bad = equation;
            bad.srcAlphaBlendFactor = factor;
            set_all_but(-1, bad);
        }));
    // Binding a pipeline with static state makes the dynamic values undefined.
    description plain_state;
    plain_state.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    const VkPipeline plain = output_pipeline(plain_state);
    static const VkDynamicState states[9] = {VK_DYNAMIC_STATE_RASTERIZER_DISCARD_ENABLE,
        VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE, VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE,
        VK_DYNAMIC_STATE_POLYGON_MODE_EXT, VK_DYNAMIC_STATE_LINE_WIDTH,
        VK_DYNAMIC_STATE_COLOR_BLEND_ENABLE_EXT, VK_DYNAMIC_STATE_COLOR_WRITE_MASK_EXT,
        VK_DYNAMIC_STATE_COLOR_BLEND_EQUATION_EXT, VK_DYNAMIC_STATE_BLEND_CONSTANTS};
    for (int keep = 0; keep < 9; ++keep) {
        // "other" leaves every state dynamic except one, which it makes static.
        description other = everything;
        other.dynamic.erase(std::find(other.dynamic.begin(), other.dynamic.end(),
            states[keep]));
        if (states[keep] == VK_DYNAMIC_STATE_COLOR_BLEND_ENABLE_EXT) other.blend = additive;
        if (states[keep] == VK_DYNAMIC_STATE_POLYGON_MODE_EXT)
            other.polygon = VK_POLYGON_MODE_LINE;
        const VkPipeline narrow = output_pipeline(other);
        refused_recording("static-bind-invalidates", [&, keep, narrow] {
            bind(dynamic);
            set_all_but(-1, constant);
            bind(narrow);
            bind(dynamic);
            // Everything except the one the narrow pipeline made static.
            vertices_at(at_strip);
            draw(4);
        });
        accepted_recording("dynamic-bind-keeps", [&, narrow] {
            bind(dynamic);
            set_all_but(-1, constant);
            bind(narrow);
            vertices_at(at_strip);
            draw(4);
        });
    }
    refused_recording("static-pipeline-invalidates-all", [&] {
        bind(dynamic);
        set_all_but(-1, constant);
        bind(plain);
        bind(dynamic);
        vertices_at(at_strip);
        draw(4);
    });
    // extendedDynamicState2PatchControlPoints is FALSE.
    refused_recording("patch-control-points",
        [] { p_vkCmdSetPatchControlPointsEXT(command, 3); });

    current_case = "pipeline-refusals";
    description bad;
    bad.restart = true; // A list topology.
    REFUSED_PIPELINE(bad);
    bad = {}; bad.line_width = 2; REFUSED_PIPELINE(bad);
    bad = {}; bad.logic_op = true; REFUSED_PIPELINE(bad);
    bad = {}; bad.polygon = VK_POLYGON_MODE_FILL_RECTANGLE_NV; REFUSED_PIPELINE(bad);
    bad = {}; bad.stages = 1; REFUSED_PIPELINE(bad);
    bad = {}; bad.stages = 1; bad.dynamic = {VK_DYNAMIC_STATE_RASTERIZER_DISCARD_ENABLE};
    bad.discard = true; REFUSED_PIPELINE(bad);
    bad = {}; bad.no_output_state = true; REFUSED_PIPELINE(bad);
    bad = {}; bad.null_attachments = true; REFUSED_PIPELINE(bad);
    bad = {}; bad.blend.colorWriteMask = 16; REFUSED_PIPELINE(bad);
    bad = {};
    bad.blend = additive;
    bad.blend.dstColorBlendFactor = VK_BLEND_FACTOR_SRC1_COLOR;
    REFUSED_PIPELINE(bad);
    bad.blend = additive;
    bad.blend.alphaBlendOp = VK_BLEND_OP_MULTIPLY_EXT;
    REFUSED_PIPELINE(bad);
    for (VkDynamicState state : {VK_DYNAMIC_STATE_LOGIC_OP_EXT,
            VK_DYNAMIC_STATE_PATCH_CONTROL_POINTS_EXT,
            VK_DYNAMIC_STATE_DEPTH_CLAMP_ENABLE_EXT,
            VK_DYNAMIC_STATE_LOGIC_OP_ENABLE_EXT, VK_DYNAMIC_STATE_COLOR_BLEND_ADVANCED_EXT}) {
        bad = {};
        bad.dynamic = {state};
        REFUSED_PIPELINE(bad);
    }
    // All three attachment states dynamic: the array may be absent.
    description absent_array;
    absent_array.null_attachments = true;
    absent_array.dynamic = {VK_DYNAMIC_STATE_COLOR_BLEND_ENABLE_EXT,
        VK_DYNAMIC_STATE_COLOR_BLEND_EQUATION_EXT, VK_DYNAMIC_STATE_COLOR_WRITE_MASK_EXT};
    output_pipeline(absent_array);
}

// A device with the extensions but without the features: their dynamic states
// and fill modes are refused.
static void feature_gate_cases()
{
    device_request request;
    request.fill = false;
    request.ds2 = VK_FALSE;
    request.ds3_enable = request.ds3_equation = request.ds3_mask = request.ds3_polygon =
        VK_FALSE;
    NEED(make_output_device(request) == VK_SUCCESS);
    load_device_functions();
    CHECK(extended_resolved() == 12 && resolve_output_functions() == 15);
    load_more_functions();
    create_resources();
    constant_shader = load_shader("constant-color.spv");
    current_case = "features-not-enabled";
    for (VkDynamicState state : {VK_DYNAMIC_STATE_RASTERIZER_DISCARD_ENABLE,
            VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE, VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE,
            VK_DYNAMIC_STATE_POLYGON_MODE_EXT, VK_DYNAMIC_STATE_COLOR_BLEND_ENABLE_EXT,
            VK_DYNAMIC_STATE_COLOR_BLEND_EQUATION_EXT,
            VK_DYNAMIC_STATE_COLOR_WRITE_MASK_EXT}) {
        description bad;
        bad.dynamic = {state};
        REFUSED_PIPELINE(bad);
    }
    for (VkPolygonMode mode : {VK_POLYGON_MODE_LINE, VK_POLYGON_MODE_POINT}) {
        description bad;
        bad.polygon = mode;
        REFUSED_PIPELINE(bad);
    }
    // Static blend and the core dynamic states need no feature.
    description fine;
    fine.blend = additive;
    fine.dynamic = {VK_DYNAMIC_STATE_BLEND_CONSTANTS, VK_DYNAMIC_STATE_LINE_WIDTH};
    output_pipeline(fine);
    for (VkPipeline pipeline : pipelines) p_vkDestroyPipeline(device, pipeline, nullptr);
    pipelines.clear();
    // Dynamic polygon mode without fillModeNonSolid can only be fill.
    p_vkDestroyShaderModule(device, constant_shader, nullptr);
    destroy_resources();
    p_vkDestroyDevice(device, nullptr);

    request = {};
    request.fill = false;
    NEED(make_output_device(request) == VK_SUCCESS);
    load_device_functions();
    resolve_output_functions();
    load_more_functions();
    create_resources();
    constant_shader = load_shader("constant-color.spv");
    description state;
    state.dynamic = {VK_DYNAMIC_STATE_POLYGON_MODE_EXT};
    const VkPipeline pipeline = output_pipeline(state);
    for (VkPolygonMode mode : {VK_POLYGON_MODE_LINE, VK_POLYGON_MODE_POINT})
        refused_recording("dynamic-polygon-without-feature", pair_draw(pipeline,
            [mode] { p_vkCmdSetPolygonModeEXT(command, mode); }));
    accepted_recording("dynamic-polygon-fill-without-feature", pair_draw(pipeline,
        [] { p_vkCmdSetPolygonModeEXT(command, VK_POLYGON_MODE_FILL); }));
    for (VkPipeline item : pipelines) p_vkDestroyPipeline(device, item, nullptr);
    pipelines.clear();
    p_vkDestroyShaderModule(device, constant_shader, nullptr);
    destroy_resources();
    p_vkDestroyDevice(device, nullptr);
}
#endif

// ------------------------------------------------------------------ queries --
static uint32_t listed(const char *name, uint32_t version)
{
    uint32_t count = 0;
    NEED(p_vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, nullptr) == VK_SUCCESS);
    std::vector<VkExtensionProperties> list(count);
    NEED(p_vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, list.data()) ==
        VK_SUCCESS);
    uint32_t found = 0;
    for (const auto &item : list)
        if (!std::strcmp(item.extensionName, name)) {
            CHECK(item.specVersion == version);
            ++found;
        }
    return found;
}

struct reported {
    VkPhysicalDeviceExtendedDynamicState2FeaturesEXT second;
    VkPhysicalDeviceExtendedDynamicState3FeaturesEXT third;
    VkPhysicalDeviceFeatures core, core2;
};

// The extension structures start with a pattern, so a member the driver does
// not write is visible.
static reported query_features()
{
    reported out;
    std::memset(&out, 0x5a, sizeof(out));
    out.second.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_2_FEATURES_EXT;
    out.third.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT;
    out.second.pNext = &out.third;
    out.third.pNext = nullptr;
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &out.second};
    p_vkGetPhysicalDeviceFeatures2KHR(physical, &features);
    out.core2 = features.features;
    p_vkGetPhysicalDeviceFeatures(physical, &out.core);
    CHECK(features.pNext == &out.second && out.second.pNext == &out.third &&
        !out.third.pNext);
    return out;
}

// Every VkBool32 after the header, with the offered ones cleared, is FALSE.
static bool nothing_else(VkPhysicalDeviceExtendedDynamicState3FeaturesEXT features)
{
    features.extendedDynamicState3SampleMask = VK_FALSE;
    features.extendedDynamicState3ColorBlendEnable = VK_FALSE;
    features.extendedDynamicState3ColorBlendEquation = VK_FALSE;
    features.extendedDynamicState3ColorWriteMask = VK_FALSE;
    features.extendedDynamicState3PolygonMode = VK_FALSE;
    const VkBool32 *word = &features.extendedDynamicState3TessellationDomainOrigin;
    const VkBool32 *last = &features.extendedDynamicState3ShadingRateImageEnable;
    bool clean = true;
    for (; word <= last; ++word) clean &= *word == VK_FALSE;
    return clean;
}

static void query_cases()
{
    current_case = "capability";
    CHECK(listed(VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME,
        VK_EXT_EXTENDED_DYNAMIC_STATE_SPEC_VERSION) == 1);
    CHECK(listed(VK_EXT_EXTENDED_DYNAMIC_STATE_2_EXTENSION_NAME,
        VK_EXT_EXTENDED_DYNAMIC_STATE_2_SPEC_VERSION) == 1);
    CHECK(listed(VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME,
        VK_EXT_EXTENDED_DYNAMIC_STATE_3_SPEC_VERSION) == 1);
    const reported r = query_features();
    CHECK(r.second.extendedDynamicState2 == VK_TRUE &&
        r.second.extendedDynamicState2LogicOp == VK_FALSE &&
        r.second.extendedDynamicState2PatchControlPoints == VK_FALSE);
    CHECK(r.third.extendedDynamicState3ColorBlendEnable == VK_TRUE &&
        r.third.extendedDynamicState3ColorBlendEquation == VK_TRUE &&
        r.third.extendedDynamicState3ColorWriteMask == VK_TRUE &&
        r.third.extendedDynamicState3PolygonMode == VK_TRUE);
    CHECK(r.third.extendedDynamicState3SampleMask == VK_TRUE);
    CHECK(nothing_else(r.third));
    // Every graphics device also reports the draw profile's multiDrawIndirect.
    VkPhysicalDeviceFeatures wanted{};
    wanted.fillModeNonSolid = VK_TRUE;
    wanted.multiDrawIndirect = VK_TRUE;
    CHECK(!std::memcmp(&r.core, &wanted, sizeof(wanted)));
    CHECK(!std::memcmp(&r.core2, &wanted, sizeof(wanted)));
    VkPhysicalDeviceExtendedDynamicState3PropertiesEXT third{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_PROPERTIES_EXT};
    third.dynamicPrimitiveTopologyUnrestricted = 0x5a;
    VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
        &third};
    p_vkGetPhysicalDeviceProperties2KHR(physical, &properties);
    CHECK(third.dynamicPrimitiveTopologyUnrestricted == VK_FALSE);
    VkFormatProperties format{};
    p_vkGetPhysicalDeviceFormatProperties(physical, VK_FORMAT_R8G8B8A8_UNORM, &format);
    CHECK(format.linearTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT);
    CHECK(!(format.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT));
#define NAMED(name) CHECK(gipa(instance, #name) != nullptr);
    EDS2_FUNCTIONS(NAMED)
    EDS3_FUNCTIONS(NAMED)
#undef NAMED
}

static void device_cases()
{
    current_case = "device-refusals";
    // A feature this device does not have must fail with FEATURE_NOT_PRESENT.
    const std::function<void(VkPhysicalDeviceExtendedDynamicState2FeaturesEXT &,
        VkPhysicalDeviceExtendedDynamicState3FeaturesEXT &, VkPhysicalDeviceFeatures &)>
        unsupported[] = {
            [](auto &second, auto &, auto &) { second.extendedDynamicState2LogicOp = 1; },
            [](auto &second, auto &, auto &) {
                second.extendedDynamicState2PatchControlPoints = 1; },
            [](auto &, auto &third, auto &) { third.extendedDynamicState3SampleMask = 2; },
            [](auto &, auto &third, auto &) {
                third.extendedDynamicState3TessellationDomainOrigin = 1; },
            [](auto &, auto &third, auto &) {
                third.extendedDynamicState3ShadingRateImageEnable = 1; },
            [](auto &, auto &third, auto &) {
                third.extendedDynamicState3RasterizationSamples = 1; },
            [](auto &, auto &, auto &core) { core.wideLines = 1; },
            [](auto &, auto &, auto &core) { core.logicOp = 1; },
            [](auto &, auto &, auto &core) { core.largePoints = 1; },
        };
    for (const auto &edit : unsupported)
        for (bool features2 : {false, true}) {
            device_request request;
            request.features2 = features2;
            request.edit = edit;
            CHECK(make_output_device(request) == VK_ERROR_FEATURE_NOT_PRESENT);
        }
    if (fixture_build) { // Invalid usage: a feature without its extension.
        for (int which = 0; which < 2; ++which) {
            device_request request;
            (which ? request.eds3 : request.eds2) = false;
            request.edit = [which](auto &second, auto &third, auto &) {
                if (which) third.extendedDynamicState3PolygonMode = 1;
                else second.extendedDynamicState2 = 1;
            };
            // The structure is chained although its extension is not enabled.
            const float priority = 1;
            VkDeviceQueueCreateInfo queue_info{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
            queue_info.queueCount = 1;
            queue_info.pQueuePriorities = &priority;
            VkPhysicalDeviceExtendedDynamicState2FeaturesEXT second{
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_2_FEATURES_EXT};
            VkPhysicalDeviceExtendedDynamicState3FeaturesEXT third{
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT};
            second.extendedDynamicState2 = which == 0;
            third.extendedDynamicState3PolygonMode = which == 1;
            VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
            info.pNext = which ? static_cast<void *>(&third) : static_cast<void *>(&second);
            info.queueCreateInfoCount = 1;
            info.pQueueCreateInfos = &queue_info;
            VkDevice none = VK_NULL_HANDLE;
            CHECK(p_vkCreateDevice(physical, &info, nullptr, &none) ==
                VK_ERROR_FEATURE_NOT_PRESENT);
        }
    }

    // Only the enabled extension's commands resolve.
    current_case = "extension-not-enabled";
    device_request only_second;
    only_second.eds1 = only_second.eds3 = false;
    NEED(make_output_device(only_second) == VK_SUCCESS);
#define PRESENT(name) CHECK(p_vkGetDeviceProcAddr(device, #name) != nullptr);
#define ABSENT(name) CHECK(p_vkGetDeviceProcAddr(device, #name) == nullptr);
    EDS2_FUNCTIONS(PRESENT)
    EDS3_FUNCTIONS(ABSENT)
    EXTENDED_FUNCTIONS(ABSENT)
    destroy_only_device();
    device_request only_third;
    only_third.eds1 = only_third.eds2 = false;
    only_third.features2 = true;
    NEED(make_output_device(only_third) == VK_SUCCESS);
    EDS2_FUNCTIONS(ABSENT)
    EDS3_FUNCTIONS(PRESENT)
    EXTENDED_FUNCTIONS(ABSENT)
    destroy_only_device();
    device_request nothing;
    nothing.eds1 = nothing.eds2 = nothing.eds3 = false;
    NEED(make_output_device(nothing) == VK_SUCCESS);
    EDS2_FUNCTIONS(ABSENT)
    EDS3_FUNCTIONS(ABSENT)
    destroy_only_device();
#undef PRESENT
#undef ABSENT
}

static void capable_output_suite()
{
    query_cases();
    device_cases();
    current_case = "device";
    device_request request;
    request.sample_mask = VK_TRUE;
    NEED(make_output_device(request) == VK_SUCCESS);
    load_device_functions();
    CHECK(extended_resolved() == 12);
    CHECK(resolve_output_functions() == 15);
    load_more_functions();
    // Commands of the third extension that need a further extension, and the
    // Vulkan 1.3 names.
    for (const char *name : {"vkCmdSetTessellationDomainOriginEXT",
            "vkCmdSetRasterizationStreamEXT", "vkCmdSetConservativeRasterizationModeEXT",
            "vkCmdSetExtraPrimitiveOverestimationSizeEXT", "vkCmdSetDepthClipEnableEXT",
            "vkCmdSetSampleLocationsEnableEXT", "vkCmdSetColorBlendAdvancedEXT",
            "vkCmdSetProvokingVertexModeEXT", "vkCmdSetLineRasterizationModeEXT",
            "vkCmdSetLineStippleEnableEXT", "vkCmdSetDepthClipNegativeOneToOneEXT",
            "vkCmdSetRasterizerDiscardEnable", "vkCmdSetDepthBiasEnable",
            "vkCmdSetPrimitiveRestartEnable", "vkCmdSetLogicOp"})
        CHECK(p_vkGetDeviceProcAddr(device, name) == nullptr);
    create_resources();
    fill_restart_indices();
    constant_shader = load_shader("constant-color.spv");
    static_blend_cases();
    blend_order_cases();
    dynamic_blend_cases();
    polygon_cases();
    restart_cases();
    discard_cases();
    discard_binding_cases();
    stride_zero_point_case();
    legal_combination_cases();
    combined_cases();
#ifdef OSVGPU_WDDM_FIXTURE
    output_rejection_cases();
#endif
    for (VkPipeline pipeline : pipelines) p_vkDestroyPipeline(device, pipeline, nullptr);
    pipelines.clear();
    p_vkDestroyShaderModule(device, constant_shader, nullptr);
    destroy_resources();
    p_vkDestroyDevice(device, nullptr);
#ifdef OSVGPU_WDDM_FIXTURE
    feature_gate_cases();
#endif
}

// A miniport without the capability.
static void absent_output_suite()
{
    current_case = "output-absent";
    CHECK(!listed(VK_EXT_EXTENDED_DYNAMIC_STATE_2_EXTENSION_NAME,
        VK_EXT_EXTENDED_DYNAMIC_STATE_2_SPEC_VERSION));
    const bool fragment_eds3 = listed(VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME,
        VK_EXT_EXTENDED_DYNAMIC_STATE_3_SPEC_VERSION) != 0;
    const reported r = query_features();
    // A driver that knows a structure writes FALSE; an older one leaves it.
    CHECK(r.second.extendedDynamicState2 != VK_TRUE);
    CHECK(r.third.extendedDynamicState3PolygonMode != VK_TRUE &&
        r.third.extendedDynamicState3ColorBlendEnable != VK_TRUE);
    // Only the draw profile's feature, which does not depend on this capability.
    VkPhysicalDeviceFeatures without_output{};
    without_output.multiDrawIndirect = VK_TRUE;
    CHECK(!std::memcmp(&r.core, &without_output, sizeof(without_output)));
    VkFormatProperties format{};
    p_vkGetPhysicalDeviceFormatProperties(physical, VK_FORMAT_R8G8B8A8_UNORM, &format);
    CHECK(!(format.linearTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT));
    device_request request;
    request.eds1 = request.eds3 = false;
    request.fill = false;
    CHECK(make_output_device(request) == VK_ERROR_EXTENSION_NOT_PRESENT);
    request = {};
    request.eds1 = request.eds2 = false;
    request.fill = false;
    CHECK(make_output_device(request) == (fragment_eds3 ? VK_ERROR_FEATURE_NOT_PRESENT :
        VK_ERROR_EXTENSION_NOT_PRESENT));
    for (bool features2 : {false, true}) {
        device_request fill;
        fill.eds1 = fill.eds2 = fill.eds3 = false;
        fill.features2 = features2;
        CHECK(make_output_device(fill) == VK_ERROR_FEATURE_NOT_PRESENT);
    }
    request = {};
    request.eds1 = request.eds2 = request.eds3 = false;
    request.fill = false;
    NEED(make_output_device(request) == VK_SUCCESS);
    CHECK(resolve_output_functions() == 0);
    uint32_t count = 1;
    VkQueueFamilyProperties family{};
    p_vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, &family);
    if (!(family.queueFlags & VK_QUEUE_GRAPHICS_BIT)) {
        std::printf("no graphics queue on this miniport: no draws to compare\n");
        destroy_only_device();
        return;
    }
    load_device_functions();
    load_more_functions();
    create_resources();
    constant_shader = load_shader("constant-color.spv");
    // The default pipeline draws with the packet it used before.
    output_case("absent-default", pair_draw(output_pipeline(description{})),
        covers(pair_coverage(true, true)), {plain_packet()});
#ifdef OSVGPU_WDDM_FIXTURE
    current_case = "absent-refusals";
    description bad;
    bad.blend = additive; REFUSED_PIPELINE(bad);
    if (!fragment_eds3) { bad = {}; bad.blend = opaque(7); REFUSED_PIPELINE(bad); }
    bad = {}; bad.discard = true; REFUSED_PIPELINE(bad);
    bad = {}; bad.polygon = VK_POLYGON_MODE_LINE; REFUSED_PIPELINE(bad);
    bad = {}; bad.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP; bad.restart = true;
    REFUSED_PIPELINE(bad);
    bad = {}; bad.dynamic = {VK_DYNAMIC_STATE_RASTERIZER_DISCARD_ENABLE};
    REFUSED_PIPELINE(bad);
#endif
    for (VkPipeline pipeline : pipelines) p_vkDestroyPipeline(device, pipeline, nullptr);
    pipelines.clear();
    p_vkDestroyShaderModule(device, constant_shader, nullptr);
    destroy_resources();
    p_vkDestroyDevice(device, nullptr);
}

#ifdef OSVGPU_WDDM_FIXTURE
// ------------------------------------------------- indirect and multi draws --
// The indirect, count and multi forms record through the direct draw path. With
// raster and output state in effect each must send what the same direct draws
// send: the same packet, state tails and encoded methods.
#define COMPAT_FUNCTIONS(X) X(vkCmdDrawIndirect) X(vkCmdDrawIndexedIndirect) \
    X(vkCmdDrawIndirectCountKHR) X(vkCmdDrawIndexedIndirectCountKHR) \
    X(vkCmdDrawMultiEXT) X(vkCmdDrawMultiIndexedEXT)
#define DECLARE(name) static PFN_##name p_##name;
COMPAT_FUNCTIONS(DECLARE)
#undef DECLARE

static VkBuffer arguments;
static VkDeviceMemory arguments_memory;
static unsigned char *argument_bytes;
static constexpr VkDeviceSize plain_at = 0, indexed_at = 128, count_at = 256;
static constexpr uint32_t record_stride = 32;

// One draw of a pair: its vertex or index count and its first vertex or index.
struct draw_range { uint32_t count, first; };

static VkResult make_compat_device()
{
    const float priority = 1;
    VkDeviceQueueCreateInfo queue_info{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &priority;
    VkPhysicalDeviceExtendedDynamicStateFeaturesEXT first{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT};
    first.extendedDynamicState = VK_TRUE;
    VkPhysicalDeviceExtendedDynamicState2FeaturesEXT second{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_2_FEATURES_EXT, &first};
    second.extendedDynamicState2 = VK_TRUE;
    VkPhysicalDeviceExtendedDynamicState3FeaturesEXT third{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT, &second};
    third.extendedDynamicState3ColorBlendEnable = VK_TRUE;
    third.extendedDynamicState3ColorBlendEquation = VK_TRUE;
    third.extendedDynamicState3ColorWriteMask = VK_TRUE;
    third.extendedDynamicState3PolygonMode = VK_TRUE;
    VkPhysicalDeviceMultiDrawFeaturesEXT multi{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTI_DRAW_FEATURES_EXT, &third};
    multi.multiDraw = VK_TRUE;
    VkPhysicalDeviceFeatures core{};
    core.fillModeNonSolid = VK_TRUE;
    core.multiDrawIndirect = VK_TRUE;
    const char *names[] = {VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME,
        VK_EXT_EXTENDED_DYNAMIC_STATE_2_EXTENSION_NAME,
        VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME,
        VK_KHR_DRAW_INDIRECT_COUNT_EXTENSION_NAME, VK_EXT_MULTI_DRAW_EXTENSION_NAME};
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    info.pNext = &multi;
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue_info;
    info.enabledExtensionCount = 5;
    info.ppEnabledExtensionNames = names;
    info.pEnabledFeatures = &core;
    device = VK_NULL_HANDLE;
    return p_vkCreateDevice(physical, &info, nullptr, &device);
}

static void write_arguments(const draw_range (&ranges)[2])
{
    std::memset(argument_bytes, 0, 512);
    for (uint32_t i = 0; i < 2; ++i) {
        const VkDrawIndirectCommand plain{ranges[i].count, 1, ranges[i].first, 0};
        const VkDrawIndexedIndirectCommand indexed{ranges[i].count, 1, ranges[i].first, 0, 0};
        std::memcpy(argument_bytes + plain_at + i * record_stride, &plain, sizeof(plain));
        std::memcpy(argument_bytes + indexed_at + i * record_stride, &indexed, sizeof(indexed));
    }
    const uint32_t two = 2;
    std::memcpy(argument_bytes + count_at, &two, sizeof(two));
}

// Records and submits; returns the drawing packets the miniport received.
static std::vector<fake::submission> capture(const std::function<void()> &record,
    VkResult wanted = VK_SUCCESS)
{
    begin_commands();
    record();
    const VkResult ended = end_commands();
    CHECK(ended == VK_SUCCESS);
    if (ended != VK_SUCCESS) return {};
    fake::draws.clear();
    NEED(p_vkResetFences(device, 1, &fence) == VK_SUCCESS);
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &command;
    const VkResult submitted = p_vkQueueSubmit(queue, 1, &submit, fence);
    CHECK(wanted == VK_SUCCESS ? submitted == VK_SUCCESS : submitted != VK_SUCCESS);
    if (submitted == VK_SUCCESS)
        NEED(p_vkWaitForFences(device, 1, &fence, VK_TRUE, 5000000000ull) == VK_SUCCESS);
    return fake::draws;
}

static bool same_wire(const std::vector<fake::submission> &a,
    const std::vector<fake::submission> &b)
{
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (a[i].bytes != b[i].bytes || a[i].count != b[i].count ||
            a[i].status != OSVGPU_OK || b[i].status != OSVGPU_OK || a[i].push != b[i].push ||
            std::memcmp(&a[i].packet, &b[i].packet, sizeof(a[i].packet)) ||
            std::memcmp(&a[i].output, &b[i].output, sizeof(a[i].output)))
            return false;
    return true;
}

static void finish_compat_case(int before)
{
    ++cases_run;
    std::printf("case %s %s\n", current_case, failures == before ? "ok" : "FAILED");
}

// "setup" binds and sets state, "change" alters dynamic state between the two
// draws of the forms that are two commands, and "shows" checks that the direct
// packets carry the state at all.
static void compare_forms(const std::string &name, bool indexed, const draw_range (&ranges)[2],
    const std::function<void()> &setup, const std::function<void()> &change,
    const std::function<bool(const std::vector<fake::submission> &)> &shows)
{
    write_arguments(ranges);
    auto direct_one = [&](uint32_t i) {
        if (indexed) p_vkCmdDrawIndexed(command, ranges[i].count, 1, ranges[i].first, 0, 0);
        else p_vkCmdDraw(command, ranges[i].count, 1, ranges[i].first, 0);
    };
    const std::string direct_name = name + "-direct";
    current_case = direct_name.c_str();
    int before = failures;
    const auto reference = capture([&] {
        setup();
        direct_one(0);
        if (change) change();
        direct_one(1);
    });
    CHECK(reference.size() == 2 && shows(reference));
    finish_compat_case(before);

    const VkDeviceSize at = indexed ? indexed_at : plain_at;
    auto indirect_one = [&](uint32_t i) {
        if (indexed)
            p_vkCmdDrawIndexedIndirect(command, arguments, at + i * record_stride, 1, 0);
        else p_vkCmdDrawIndirect(command, arguments, at + i * record_stride, 1, 0);
    };
    auto against = [&](const char *form, const std::function<void()> &record) {
        const std::string full = name + "-" + form;
        current_case = full.c_str();
        const int start = failures;
        const auto got = capture(record);
        CHECK(same_wire(reference, got));
        finish_compat_case(start);
        current_case = "indirect-compat";
    };
    against("indirect", [&] {
        setup();
        indirect_one(0);
        if (change) change();
        indirect_one(1);
    });
    if (change) return; // One command cannot change state between its draws.
    against("indirect-two", [&] {
        setup();
        if (indexed) p_vkCmdDrawIndexedIndirect(command, arguments, at, 2, record_stride);
        else p_vkCmdDrawIndirect(command, arguments, at, 2, record_stride);
    });
    against("indirect-count", [&] {
        setup();
        if (indexed)
            p_vkCmdDrawIndexedIndirectCountKHR(command, arguments, at, arguments, count_at,
                4, record_stride);
        else
            p_vkCmdDrawIndirectCountKHR(command, arguments, at, arguments, count_at, 4,
                record_stride);
    });
    against("multi", [&] {
        setup();
        if (indexed) {
            const VkMultiDrawIndexedInfoEXT draws[2] = {
                {ranges[0].first, ranges[0].count, 0}, {ranges[1].first, ranges[1].count, 0}};
            p_vkCmdDrawMultiIndexedEXT(command, 2, draws, 1, 0, sizeof(draws[0]), nullptr);
        } else {
            const VkMultiDrawInfoEXT draws[2] = {
                {ranges[0].first, ranges[0].count}, {ranges[1].first, ranges[1].count}};
            p_vkCmdDrawMultiEXT(command, 2, draws, 1, 0, sizeof(draws[0]));
        }
    });
}

static bool raster_shown(const std::vector<fake::submission> &packets)
{
    for (const auto &s : packets)
        if (s.packet.raster.flags !=
                (OSVGPU_SPIRV_RASTER_CULL_BACK | OSVGPU_SPIRV_RASTER_FRONT_CCW) ||
            s.packet.raster.topology != OSVGPU_SPIRV_TOPOLOGY_TRIANGLE_STRIP ||
            s.packet.raster.vertex_offset != at_strip || s.output.blend.enable)
            return false;
    return true;
}

static bool output_shown(const std::vector<fake::submission> &packets)
{
    for (const auto &s : packets)
        if (!s.output.blend.enable || s.output.blend.write_mask != 5 ||
            s.output.polygon_mode != OSVGPU_SPIRV_POLYGON_LINE ||
            s.bytes != sizeof(osvgpu_wddm_spirv_output_draw))
            return false;
    return true;
}

static void indirect_form_cases()
{
    description raster_state;
    raster_state.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    raster_state.cull = VK_CULL_MODE_BACK_BIT;
    const VkPipeline raster = output_pipeline(raster_state);
    description output_state;
    output_state.polygon = VK_POLYGON_MODE_LINE;
    output_state.blend = blending(VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE, VK_BLEND_OP_ADD,
        VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO, VK_BLEND_OP_ADD, 5);
    const VkPipeline output = output_pipeline(output_state);

    const draw_range strip[2] = {{4, 0}, {3, 0}};
    compare_forms("compat-raster", false, strip,
        [&] { bind(raster); vertices_at(at_strip); }, nullptr, raster_shown);
    const draw_range pair[2] = {{6, 0}, {3, 3}};
    compare_forms("compat-output", false, pair,
        [&] { bind(output); vertices_at(at_pair); }, nullptr, output_shown);
    const draw_range pair_indices[2] = {{3, 0}, {3, 4}};
    compare_forms("compat-output-indexed", true, pair_indices,
        [&] {
            bind(output);
            vertices_at(at_pair);
            p_vkCmdBindIndexBuffer(command, indices, 0, VK_INDEX_TYPE_UINT16);
        }, nullptr, output_shown);
    description restart_state = raster_state;
    restart_state.cull = VK_CULL_MODE_NONE;
    restart_state.restart = true;
    const VkPipeline restart = output_pipeline(restart_state);
    // Indices 0, 1, 2, restart, 0, 1, 2, 3.
    const draw_range restarted[2] = {{8, 0}, {4, 4}};
    compare_forms("compat-restart-indexed", true, restarted,
        [&] {
            bind(restart);
            vertices_at(at_strip);
            p_vkCmdBindIndexBuffer(command, indices, 0, VK_INDEX_TYPE_UINT16);
        }, nullptr, [](const std::vector<fake::submission> &packets) {
            for (const auto &s : packets)
                if (s.output.flags != OSVGPU_SPIRV_OUTPUT_PRIMITIVE_RESTART) return false;
            return true;
        });

    // Each deferred draw keeps the dynamic state of its own recording.
    description changing_state;
    changing_state.dynamic = {VK_DYNAMIC_STATE_COLOR_WRITE_MASK_EXT,
        VK_DYNAMIC_STATE_CULL_MODE_EXT};
    const VkPipeline changing = output_pipeline(changing_state);
    compare_forms("compat-per-draw-state", false, pair,
        [&] {
            bind(changing);
            vertices_at(at_pair);
            const VkColorComponentFlags mask = 5;
            p_vkCmdSetColorWriteMaskEXT(command, 0, 1, &mask);
            p_vkCmdSetCullModeEXT(command, VK_CULL_MODE_BACK_BIT);
        }, [] {
            const VkColorComponentFlags mask = 10;
            p_vkCmdSetColorWriteMaskEXT(command, 0, 1, &mask);
            p_vkCmdSetCullModeEXT(command, VK_CULL_MODE_FRONT_BIT);
        }, [](const std::vector<fake::submission> &packets) {
            return packets[0].output.blend.write_mask == 5 &&
                packets[1].output.blend.write_mask == 10 &&
                packets[0].packet.raster.flags != packets[1].packet.raster.flags;
        });
}

// A draw that produces nothing is still valid with any stride below the
// compiler's 16: its indirect parameters are checked against that stride.
static void indirect_empty_range_cases()
{
    const draw_range six[2] = {{6, 0}, {6, 0}};
    write_arguments(six);
    // Six vertices of stride 8 end at byte 5 * 8 + 16.
    constexpr VkDeviceSize narrow = 56;
    auto empty = [&](const char *name, const std::function<void()> &state) {
        for (bool indirect : {false, true}) {
            const std::string full = std::string(name) + (indirect ? "-indirect" : "-direct");
            current_case = full.c_str();
            const int before = failures;
            const auto got = capture([&] {
                state();
                if (indirect) p_vkCmdDrawIndirect(command, arguments, plain_at, 1, 0);
                else p_vkCmdDraw(command, 6, 1, 0, 0);
            });
            CHECK(got.empty());
            finish_compat_case(before);
        }
        current_case = "indirect-compat";
    };
    pipeline_state culled;
    culled.cull = VK_CULL_MODE_FRONT_AND_BACK;
    culled.stride = 8;
    const VkPipeline both_faces = need_pipeline(culled);
    empty("compat-empty-culled-stride8", [&] {
        bind(both_faces);
        vertices2_at(0, narrow, -1);
    });
    description discard_state;
    discard_state.dynamic = {VK_DYNAMIC_STATE_RASTERIZER_DISCARD_ENABLE,
        VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE_EXT};
    const VkPipeline discarding = output_pipeline(discard_state);
    empty("compat-empty-discard-stride8", [&] {
        bind(discarding);
        p_vkCmdSetRasterizerDiscardEnableEXT(command, VK_TRUE);
        vertices2_at(0, narrow, 8);
    });
    description zero_state;
    zero_state.dynamic = {VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE_EXT};
    const VkPipeline zero = output_pipeline(zero_state);
    empty("compat-empty-stride0", [&] {
        bind(zero);
        vertices2_at(0, 16, 0);
    });
    p_vkDestroyPipeline(device, both_faces, nullptr);

    // A draw with coverage is still refused when its range does not fit. The
    // failed submission is the last use of the device.
    current_case = "compat-out-of-range-indirect";
    const int before = failures;
    const auto got = capture([&] {
        bind(zero);
        vertices2_at(0, narrow, 16);
        p_vkCmdDrawIndirect(command, arguments, plain_at, 1, 0);
    }, VK_ERROR_DEVICE_LOST);
    CHECK(got.empty());
    finish_compat_case(before);
}

static void indirect_compat_suite()
{
    current_case = "indirect-compat";
    NEED(make_compat_device() == VK_SUCCESS);
    load_device_functions();
    load_more_functions();
    CHECK(extended_resolved() == 12);
    CHECK(resolve_output_functions() == 15);
#define LOAD(name) load_one(p_##name, #name);
    COMPAT_FUNCTIONS(LOAD)
#undef LOAD
    create_resources();
    constant_shader = load_shader("constant-color.spv");
    arguments = make_buffer(512, VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT, arguments_memory);
    void *mapped;
    NEED(p_vkMapMemory(device, arguments_memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
    argument_bytes = static_cast<unsigned char *>(mapped);
    indirect_form_cases();
    indirect_empty_range_cases();
    for (VkPipeline pipeline : pipelines) p_vkDestroyPipeline(device, pipeline, nullptr);
    pipelines.clear();
    p_vkUnmapMemory(device, arguments_memory);
    p_vkDestroyBuffer(device, arguments, nullptr);
    p_vkFreeMemory(device, arguments_memory, nullptr);
    p_vkDestroyShaderModule(device, constant_shader, nullptr);
    destroy_resources();
    p_vkDestroyDevice(device, nullptr);
}
#endif

#ifndef OSVGPU_WDDM_FIXTURE
static void core_dynamic_suite()
{
    VkPhysicalDeviceProperties properties;
    p_vkGetPhysicalDeviceProperties(physical, &properties);
    NEED(properties.apiVersion == VK_API_VERSION_1_0);
    const auto &limits = properties.limits;
    NEED(limits.maxMemoryAllocationCount >= 5 && limits.maxFramebufferWidth >= extent &&
        limits.maxFramebufferHeight >= extent && limits.maxFramebufferLayers >= 1 &&
        limits.maxColorAttachments >= 1 && limits.maxViewports >= 1 &&
        limits.maxImageDimension2D >= extent && limits.maxImageArrayLayers >= 1 &&
        limits.maxViewportDimensions[0] >= extent && limits.maxViewportDimensions[1] >= extent &&
        limits.viewportBoundsRange[0] <= 0 && limits.viewportBoundsRange[1] >= extent &&
        (limits.framebufferColorSampleCounts & VK_SAMPLE_COUNT_1_BIT));
    NEED(limits.maxVertexInputBindings >= 1 && limits.maxVertexInputAttributes >= 1 &&
        limits.maxVertexInputBindingStride >= 16 && limits.maxVertexOutputComponents >= 4 &&
        limits.maxFragmentOutputAttachments >= 1 && limits.maxFragmentCombinedOutputResources >= 1 &&
        limits.lineWidthRange[0] <= 1 && limits.lineWidthRange[1] >= 1);
    uint32_t count = 1;
    VkQueueFamilyProperties family{};
    p_vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, &family);
    NEED(count == 1 && family.queueCount >= 1 && (family.queueFlags & VK_QUEUE_GRAPHICS_BIT));

    VkPhysicalDeviceFeatures features{};
    p_vkGetPhysicalDeviceFeatures(physical, &features);
    NEED(features.fillModeNonSolid);
    std::printf("CORE_FEATURES wideLines=%u depthBounds=%u fillModeNonSolid=%u\n",
        features.wideLines, features.depthBounds, features.fillModeNonSolid);
    for (VkFormat stencil : {VK_FORMAT_S8_UINT, VK_FORMAT_D16_UNORM_S8_UINT,
            VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT_S8_UINT}) {
        VkFormatProperties format{};
        p_vkGetPhysicalDeviceFormatProperties(physical, stencil, &format);
        std::printf("STENCIL_FORMAT %u linear=0x%x optimal=0x%x\n", stencil,
            format.linearTilingFeatures, format.optimalTilingFeatures);
    }
    VkFormatProperties format{};
    p_vkGetPhysicalDeviceFormatProperties(physical, VK_FORMAT_R8G8B8A8_UNORM, &format);
    const auto required = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT |
        VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT;
    NEED((format.linearTilingFeatures & required) == required);
    p_vkGetPhysicalDeviceFormatProperties(physical, VK_FORMAT_R32G32B32A32_SFLOAT, &format);
    NEED(format.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT);
    const auto image_properties = reinterpret_cast<PFN_vkGetPhysicalDeviceImageFormatProperties>(
        gipa(instance, "vkGetPhysicalDeviceImageFormatProperties"));
    NEED(image_properties);
    VkImageFormatProperties image_limits{};
    NEED(image_properties(physical, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_TYPE_2D,
        VK_IMAGE_TILING_LINEAR, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
        VK_IMAGE_USAGE_TRANSFER_SRC_BIT, 0, &image_limits) == VK_SUCCESS);
    NEED(image_limits.maxExtent.width >= extent && image_limits.maxExtent.height >= extent &&
        image_limits.maxMipLevels >= 1 && image_limits.maxArrayLayers >= 1 &&
        (image_limits.sampleCounts & VK_SAMPLE_COUNT_1_BIT) &&
        image_limits.maxResourceSize >= extent * extent * 4);

    device_request request;
    request.eds1 = request.eds2 = request.eds3 = false;
    NEED(make_output_device(request) == VK_SUCCESS);
    load_device_functions();
    create_resources();
    constant_shader = load_shader("constant-color.spv");

    description line;
    line.polygon = VK_POLYGON_MODE_LINE;
    std::vector<unsigned char> static_line(extent * extent * 4);
    output_case("core-static-line-reference", pair_draw(output_pipeline(line)), [&] {
        shapes(lines, lines)();
        std::memcpy(static_line.data(), pixels, static_line.size());
    }, {});
    line.dynamic = {VK_DYNAMIC_STATE_LINE_WIDTH};
    output_case("core-dynamic-line-width", pair_draw(output_pipeline(line), [] {
        p_vkCmdSetLineWidth(command, 1.0f);
    }), [&] {
        CHECK(std::memcmp(static_line.data(), pixels, static_line.size()) == 0);
    }, {});

    description blend;
    blend.blend = blending(VK_BLEND_FACTOR_CONSTANT_COLOR, VK_BLEND_FACTOR_ZERO,
        VK_BLEND_OP_ADD, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO, VK_BLEND_OP_ADD);
    const colour first = blended(blend.blend, blend_constants);
    const float other[] = {0.2f, 1.0f, 0.0f, 0.2f};
    const colour second = blended(blend.blend, other);
    std::vector<unsigned char> static_blend(extent * extent * 4);
    std::memcpy(blend.constants, blend_constants, sizeof(blend.constants));
    const VkPipeline left = output_pipeline(blend);
    std::memcpy(blend.constants, other, sizeof(blend.constants));
    const VkPipeline right = output_pipeline(blend);
    output_case("core-static-blend-reference", [=] {
        bind(left);
        vertices_at(at_pair);
        draw(3);
        bind(right);
        draw(3, 3);
    }, [&] {
        pair_colours(first, second)();
        std::memcpy(static_blend.data(), pixels, static_blend.size());
    }, {});
    blend.dynamic = {VK_DYNAMIC_STATE_BLEND_CONSTANTS};
    const VkPipeline dynamic = output_pipeline(blend);
    output_case("core-dynamic-blend-constants", [=] {
        bind(dynamic);
        vertices_at(at_pair);
        p_vkCmdSetBlendConstants(command, blend_constants);
        draw(3);
        p_vkCmdSetBlendConstants(command, other);
        draw(3, 3);
    }, [&] {
        CHECK(std::memcmp(static_blend.data(), pixels, static_blend.size()) == 0);
    }, {});

    PFN_vkCreatePipelineCache create_cache;
    PFN_vkDestroyPipelineCache destroy_cache;
    PFN_vkGetPipelineCacheData cache_data;
    PFN_vkMergePipelineCaches merge_caches;
    load_one(create_cache, "vkCreatePipelineCache");
    load_one(destroy_cache, "vkDestroyPipelineCache");
    load_one(cache_data, "vkGetPipelineCacheData");
    load_one(merge_caches, "vkMergePipelineCaches");
    const VkPipelineCacheCreateInfo cache_info{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    VkPipelineCache source, destination;
    NEED(create_cache(device, &cache_info, nullptr, &source) == VK_SUCCESS);
    NEED(create_cache(device, &cache_info, nullptr, &destination) == VK_SUCCESS);
    VkPipeline cached;
    NEED(make_output_pipeline(line, cached, source) == VK_SUCCESS);
    p_vkDestroyPipeline(device, cached, nullptr);
    size_t size = 0;
    NEED(cache_data(device, source, &size, nullptr) == VK_SUCCESS);
    std::printf("PIPELINE_CACHE sourceBytes=%zu headerBytes=%zu\n",
        size, sizeof(VkPipelineCacheHeaderVersionOne));
    NEED(merge_caches(device, destination, 1, &source) == VK_SUCCESS);
    destroy_cache(device, source, nullptr);
    NEED(make_output_pipeline(line, cached, destination) == VK_SUCCESS);
    output_case("core-merged-cache-draw", pair_draw(cached, [] {
        p_vkCmdSetLineWidth(command, 1.0f);
    }), [&] {
        CHECK(std::memcmp(static_line.data(), pixels, static_line.size()) == 0);
    }, {});
    p_vkDestroyPipeline(device, cached, nullptr);
    destroy_cache(device, destination, nullptr);

    for (VkPipeline pipeline : pipelines) p_vkDestroyPipeline(device, pipeline, nullptr);
    pipelines.clear();
    p_vkDestroyShaderModule(device, constant_shader, nullptr);
    destroy_resources();
    p_vkDestroyDevice(device, nullptr);
}
#endif

#ifndef OSVGPU_WDDM_FIXTURE
static void point_clipping_suite()
{
    const auto properties2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
        gipa(instance, "vkGetPhysicalDeviceProperties2"));
    NEED(properties2);
    VkPhysicalDevicePointClippingProperties clipping{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_POINT_CLIPPING_PROPERTIES};
    VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    properties.pNext = &clipping;
    properties2(physical, &properties);
    NEED(properties.properties.apiVersion >= VK_API_VERSION_1_1);
    NEED(clipping.pointClippingBehavior == VK_POINT_CLIPPING_BEHAVIOR_ALL_CLIP_PLANES);
    const auto &limits = properties.properties.limits;
    NEED(limits.pointSizeRange[0] <= 1 && limits.pointSizeRange[1] >= 1);
    std::printf("POINT_PROFILE clipping=%u size=%g..%g\n",
        clipping.pointClippingBehavior, limits.pointSizeRange[0], limits.pointSizeRange[1]);
    NEED(limits.maxMemoryAllocationCount >= 5 && limits.maxFramebufferWidth >= extent &&
        limits.maxFramebufferHeight >= extent && limits.maxFramebufferLayers >= 1 &&
        limits.maxColorAttachments >= 1 && limits.maxViewports >= 1 &&
        limits.maxImageDimension2D >= extent && limits.maxImageArrayLayers >= 1 &&
        limits.maxViewportDimensions[0] >= 32 && limits.maxViewportDimensions[1] >= 32 &&
        limits.viewportBoundsRange[0] <= 16 && limits.viewportBoundsRange[1] >= 48 &&
        limits.maxVertexInputBindings >= 1 && limits.maxVertexInputAttributes >= 1 &&
        limits.maxVertexInputBindingStride >= 16 && limits.maxVertexOutputComponents >= 4 &&
        limits.maxFragmentOutputAttachments >= 1 && limits.maxFragmentCombinedOutputResources >= 1 &&
        (limits.framebufferColorSampleCounts & VK_SAMPLE_COUNT_1_BIT));
    uint32_t count = 1;
    VkQueueFamilyProperties family{};
    p_vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, &family);
    NEED(count == 1 && family.queueCount >= 1 && (family.queueFlags & VK_QUEUE_GRAPHICS_BIT));
    VkFormatProperties format{};
    p_vkGetPhysicalDeviceFormatProperties(physical, VK_FORMAT_R8G8B8A8_UNORM, &format);
    const auto required = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT;
    NEED((format.linearTilingFeatures & required) == required);
    p_vkGetPhysicalDeviceFormatProperties(physical, VK_FORMAT_R32G32B32A32_SFLOAT, &format);
    NEED(format.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT);
    const auto image_properties = reinterpret_cast<PFN_vkGetPhysicalDeviceImageFormatProperties>(
        gipa(instance, "vkGetPhysicalDeviceImageFormatProperties"));
    NEED(image_properties);
    VkImageFormatProperties image_limits{};
    NEED(image_properties(physical, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_TYPE_2D,
        VK_IMAGE_TILING_LINEAR, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
        VK_IMAGE_USAGE_TRANSFER_SRC_BIT, 0, &image_limits) == VK_SUCCESS);
    NEED(image_limits.maxExtent.width >= extent && image_limits.maxExtent.height >= extent &&
        image_limits.maxMipLevels >= 1 && image_limits.maxArrayLayers >= 1 &&
        (image_limits.sampleCounts & VK_SAMPLE_COUNT_1_BIT) &&
        image_limits.maxResourceSize >= extent * extent * 4);

    device_request request;
    request.eds1 = request.eds2 = request.eds3 = request.fill = false;
    NEED(make_output_device(request) == VK_SUCCESS);
    load_device_functions();
    create_resources();
    p_vkDestroyShaderModule(device, vertex_shader, nullptr);
    vertex_shader = load_shader("point-clipping-vertex.spv");
    constant_shader = load_shader("constant-color.spv");
    // Each outside XY center is a quarter pixel past the inset viewport.
    // The one-pixel square straddles the clip plane and can cover a pixel
    // in the surrounding framebuffer if the center is not clipped.
    const struct specimen { float x, y, z; bool visible; } points[] = {
        {16.25f, 20.5f, .5f, true}, {15.75f, 21.5f, .5f, false},
        {47.75f, 24.5f, .5f, true}, {48.25f, 25.5f, .5f, false},
        {26.5f, 16.25f, .5f, true}, {27.5f, 15.75f, .5f, false},
        {30.5f, 47.75f, .5f, true}, {31.5f, 48.25f, .5f, false},
        {34.5f, 28.5f, .125f, true}, {35.5f, 29.5f, -.125f, false},
        {38.5f, 32.5f, .875f, true}, {39.5f, 33.5f, 1.125f, false},
    };
    void *mapped = nullptr;
    NEED(p_vkMapMemory(device, vertex_memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
    auto *vertices = static_cast<float *>(mapped);
    for (const auto &point : points) {
        *vertices++ = (point.x - 32) / 16;
        *vertices++ = (point.y - 32) / 16;
        *vertices++ = point.z;
        *vertices++ = 1;
    }
    p_vkUnmapMemory(device, vertex_memory);
    description state;
    state.topology = VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    state.viewport = {16, 16, 32, 32, 0, 1};
    const VkPipeline pipeline = output_pipeline(state);
    output_case("point-list-all-clip-planes", [&] {
        bind(pipeline);
        vertices_at(0);
        draw(static_cast<uint32_t>(std::size(points)));
    }, [&] {
        uint32_t different = 0;
        for (uint32_t y = 0; y < extent; ++y)
            for (uint32_t x = 0; x < extent; ++x) {
                bool visible = false;
                for (const auto &point : points)
                    visible |= point.visible && x == static_cast<uint32_t>(point.x) &&
                        y == static_cast<uint32_t>(point.y);
                if (!pixel_is(x, y, visible ? source_colour : clear_colour, 0)) {
                    if (different < 12) std::printf("POINT_PIXEL_MISMATCH x=%u y=%u visible=%d\n", x, y, visible);
                    ++different;
                }
            }
        std::printf("POINT_PIXELS compared=%u mismatches=%u\n", extent * extent, different);
        CHECK(different == 0);
    }, {});
    p_vkDestroyPipeline(device, pipeline, nullptr);
    pipelines.clear();
    p_vkDestroyShaderModule(device, constant_shader, nullptr);
    destroy_resources();
    p_vkDestroyDevice(device, nullptr);
}
#endif

static double encode_srgb(double x)
{
    return x < 0.0031308 ? 12.92 * x : 1.055 * std::pow(x, 1.0 / 2.4) - 0.055;
}

static double decode_srgb(double x)
{
    return x <= 0.04045 ? x / 12.92 : std::pow((x + 0.055) / 1.055, 2.4);
}

static void optimal_rgba8_suite(bool enabled)
{
    current_case = "optimal-format-table";
    const auto format_properties = reinterpret_cast<PFN_vkGetPhysicalDeviceFormatProperties>(
        gipa(instance, "vkGetPhysicalDeviceFormatProperties"));
    const auto image_properties = reinterpret_cast<PFN_vkGetPhysicalDeviceImageFormatProperties>(
        gipa(instance, "vkGetPhysicalDeviceImageFormatProperties"));
    const auto image_properties2 = reinterpret_cast<PFN_vkGetPhysicalDeviceImageFormatProperties2KHR>(
        gipa(instance, "vkGetPhysicalDeviceImageFormatProperties2KHR"));
    NEED(format_properties && image_properties && image_properties2);
#ifdef OSVGPU_WDDM_FIXTURE
    for (int number = 1; !enabled && number <= 184; ++number) {
        VkFormatProperties features{};
        format_properties(physical, static_cast<VkFormat>(number), &features);
        std::printf("FORMAT,%d,%08x,%08x,%08x\n", number, features.linearTilingFeatures,
            features.optimalTilingFeatures, features.bufferFeatures);
    }
#endif
    constexpr VkImageUsageFlags usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
        VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    struct target_case { VkFormat format; bool srgb, bgra; uint32_t hardware; };
    const target_case targets[] = {
        {VK_FORMAT_R8G8B8A8_UNORM, false, false, 0xd5},
        {VK_FORMAT_R8G8B8A8_SRGB, true, false, 0xd6},
        {VK_FORMAT_B8G8R8A8_UNORM, false, true, 0xcf},
        {VK_FORMAT_B8G8R8A8_SRGB, true, true, 0xd0},
        {VK_FORMAT_A8B8G8R8_UNORM_PACK32, false, false, 0xd5},
        {VK_FORMAT_A8B8G8R8_SRGB_PACK32, true, false, 0xd6},
    };
    if (enabled) {
        device_request request{};
        request.eds1 = request.eds2 = request.eds3 = request.fill = false;
        NEED(make_output_device(request) == VK_SUCCESS);
        load_device_functions();
    }
    for (const auto &target : targets) {
        VkFormatProperties features{};
        format_properties(physical, target.format, &features);
        constexpr VkFormatFeatureFlags attachment = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT |
            VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT;
        CHECK((features.optimalTilingFeatures & attachment) == (enabled ? attachment : 0u));
        VkImageFormatProperties limits{};
        VkPhysicalDeviceImageFormatInfo2 info2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2};
        info2.format = target.format;
        info2.type = VK_IMAGE_TYPE_2D;
        info2.tiling = VK_IMAGE_TILING_OPTIMAL;
        info2.usage = usage;
        VkImageFormatProperties2 limits2{VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2};
        const VkResult expected = enabled ? VK_SUCCESS : VK_ERROR_FORMAT_NOT_SUPPORTED;
        NEED(image_properties(physical, target.format, info2.type, info2.tiling,
            usage, 0, &limits) == expected);
        NEED(image_properties2(physical, &info2, &limits2) == expected);
        if (!enabled) continue;
        NEED(limits.maxExtent.width >= extent && limits.maxExtent.height >= extent &&
            limits.maxExtent.depth >= 1 && limits.maxMipLevels >= 1 && limits.maxArrayLayers >= 1 &&
            (limits.sampleCounts & VK_SAMPLE_COUNT_1_BIT));
        NEED(limits.maxExtent.width == limits2.imageFormatProperties.maxExtent.width &&
            limits.maxExtent.height == limits2.imageFormatProperties.maxExtent.height &&
            limits.maxExtent.depth == limits2.imageFormatProperties.maxExtent.depth &&
            limits.maxMipLevels == limits2.imageFormatProperties.maxMipLevels &&
            limits.maxArrayLayers == limits2.imageFormatProperties.maxArrayLayers &&
            limits.sampleCounts == limits2.imageFormatProperties.sampleCounts &&
            limits.maxResourceSize == limits2.imageFormatProperties.maxResourceSize);
        create_resources(target.format, info2.tiling, limits.maxResourceSize);
        void *mapped = nullptr;
        NEED(p_vkMapMemory(device, vertex_memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
        constexpr float triangle[][4] = {{-1, -1, 0.5f, 1}, {3, -1, 0.5f, 1}, {-1, 3, 0.5f, 1}};
        std::memcpy(mapped, triangle, sizeof(triangle));
        p_vkUnmapMemory(device, vertex_memory);
        constant_shader = load_shader("constant-color.spv");
        for (int mode = 0; mode < 3; ++mode) {
            const std::string name = "optimal-rgba8-" + std::to_string(target.format) +
                (mode == 0 ? "-clear" : mode == 1 ? "-opaque" : "-blend");
            description desc{};
            if (mode == 2) {
                desc.blend = blending(VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
                    VK_BLEND_OP_ADD, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO, VK_BLEND_OP_ADD);
            }
            const VkPipeline pipeline = mode ? output_pipeline(desc) : VK_NULL_HANDLE;
            begin_output_commands();
            if (pipeline) {
                bind(pipeline);
                vertices_at(0);
                draw(3);
            }
            NEED(end_commands() == VK_SUCCESS);
#ifdef OSVGPU_WDDM_FIXTURE
            fake::draws.clear();
            fake::targets.clear();
#endif
            NEED(p_vkResetFences(device, 1, &fence) == VK_SUCCESS);
            VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
            submit.commandBufferCount = 1;
            submit.pCommandBuffers = &command;
            NEED(p_vkQueueSubmit(queue, 1, &submit, fence) == VK_SUCCESS);
            NEED(p_vkWaitForFences(device, 1, &fence, VK_TRUE, 5000000000ull) == VK_SUCCESS);
#ifdef OSVGPU_WDDM_FIXTURE
            NEED(fake::targets.size() == (mode ? 2u : 1u));
            if (pipeline) {
                NEED(fake::draws.size() == 1);
                const auto &packet = fake::draws[0];
                CHECK(fake::method_values(packet.push, 0x0810) == std::vector<uint32_t>{target.hardware});
                CHECK(fake::method_values(packet.push, 0x1360) == std::vector<uint32_t>{uint32_t(mode == 2)});
            }
#else
            int reference[4]{};
            for (unsigned c = 0; c < 4; ++c) {
                const bool srgb = target.srgb && c != 3;
                const double source = source_bytes[c] / 255.0;
                const double clear = clear_bytes[c] / 255.0;
                const double stored = std::round((srgb ? encode_srgb(clear) : clear) * 255.0) / 255.0;
                const double destination = srgb ? decode_srgb(stored) : stored;
                const double alpha = source_bytes[3] / 255.0;
                const double linear = mode == 0 ? clear :
                    mode == 1 || c == 3 ? source : source * alpha + destination * (1.0 - alpha);
                const unsigned channel = target.bgra && (c == 0 || c == 2) ? 2 - c : c;
                reference[channel] = int(std::round((srgb ? encode_srgb(linear) : linear) * 255.0));
            }
            bool all_match = true;
            for (unsigned i = 0; i < extent * extent * 4; ++i) {
                if (std::abs(int(pixels[i]) - reference[i % 4]) <= 2) continue;
                std::printf("pixel byte %u actual %u expected %d\n", i, pixels[i], reference[i % 4]);
                all_match = false;
                break;
            }
            CHECK(all_match);
#endif
            std::printf("OPTIMAL_TARGET %s tolerance=2\n", name.c_str());
        }
        for (const auto pipeline : pipelines) p_vkDestroyPipeline(device, pipeline, nullptr);
        pipelines.clear();
        p_vkDestroyShaderModule(device, constant_shader, nullptr);
        destroy_resources();
    }
    if (enabled) p_vkDestroyDevice(device, nullptr);
}


static const int32_t signed_source[] = {-800, -1000, 1000, 32000};
static const uint32_t unsigned_source[] = {40000, 43000, 50000, 60000};

static const int32_t signed_32_source[] = {-800000000, -1000000000, 1000000000, 2000000000};
static const uint32_t unsigned_32_source[] = {4000000000u, 3000000000u, 500000000u, 600000000u};

static const int32_t signed_small_source[] = {-91, -101, 33, 110};
static const uint32_t unsigned_small_source[] = {199, 91, 50, 2};
static constexpr double normalized_source[] = {0.5, 0.75, 0.125, 0.5};
static constexpr double normalized_clear[] = {0.25, 0.375, 0.625, 0.0};

static void optimal_typed_suite(bool enabled, bool wide, bool packed = false)
{
    const auto format_properties = reinterpret_cast<PFN_vkGetPhysicalDeviceFormatProperties>(
        gipa(instance, "vkGetPhysicalDeviceFormatProperties"));
    const auto image_properties = reinterpret_cast<PFN_vkGetPhysicalDeviceImageFormatProperties>(
        gipa(instance, "vkGetPhysicalDeviceImageFormatProperties"));
    const auto image_properties2 = reinterpret_cast<PFN_vkGetPhysicalDeviceImageFormatProperties2KHR>(
        gipa(instance, "vkGetPhysicalDeviceImageFormatProperties2KHR"));
    NEED(format_properties && image_properties && image_properties2);
    constexpr VkImageUsageFlags usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    enum numeric { floating, unsigned_int, signed_int, unorm };
    struct target_case { VkFormat format; numeric type; unsigned channels; uint32_t hardware; };
    const target_case narrow[] = {
        {VK_FORMAT_R16_SFLOAT, floating, 1, 0xf2}, {VK_FORMAT_R16_UINT, unsigned_int, 1, 0xf1},
        {VK_FORMAT_R16_SINT, signed_int, 1, 0xf0},
        {VK_FORMAT_R16G16_SFLOAT, floating, 2, 0xde}, {VK_FORMAT_R16G16_UINT, unsigned_int, 2, 0xdd},
        {VK_FORMAT_R16G16_SINT, signed_int, 2, 0xdc},
        {VK_FORMAT_R16G16B16A16_SFLOAT, floating, 4, 0xca},
        {VK_FORMAT_R16G16B16A16_UINT, unsigned_int, 4, 0xc9},
        {VK_FORMAT_R16G16B16A16_SINT, signed_int, 4, 0xc8},
    };
    const target_case wide_formats[] = {
        {VK_FORMAT_R32_SFLOAT, floating, 1, 0xe5}, {VK_FORMAT_R32_UINT, unsigned_int, 1, 0xe4},
        {VK_FORMAT_R32_SINT, signed_int, 1, 0xe3},
        {VK_FORMAT_R32G32_SFLOAT, floating, 2, 0xcb}, {VK_FORMAT_R32G32_UINT, unsigned_int, 2, 0xcd},
        {VK_FORMAT_R32G32_SINT, signed_int, 2, 0xcc},
        {VK_FORMAT_R32G32B32A32_SFLOAT, floating, 4, 0xc0},
        {VK_FORMAT_R32G32B32A32_UINT, unsigned_int, 4, 0xc2},
        {VK_FORMAT_R32G32B32A32_SINT, signed_int, 4, 0xc1},
    };
    const target_case packed_formats[] = {
        {VK_FORMAT_R5G6B5_UNORM_PACK16, unorm, 3, 0xe8},
        {VK_FORMAT_A1R5G5B5_UNORM_PACK16, unorm, 4, 0xe9},
        {VK_FORMAT_A2B10G10R10_UNORM_PACK32, unorm, 4, 0xd1},
        {VK_FORMAT_A2B10G10R10_UINT_PACK32, unsigned_int, 4, 0xd2},
        {VK_FORMAT_R8_UNORM, unorm, 1, 0xf3}, {VK_FORMAT_R8_UINT, unsigned_int, 1, 0xf6},
        {VK_FORMAT_R8_SINT, signed_int, 1, 0xf5},
        {VK_FORMAT_R8G8_UNORM, unorm, 2, 0xea}, {VK_FORMAT_R8G8_UINT, unsigned_int, 2, 0xed},
        {VK_FORMAT_R8G8_SINT, signed_int, 2, 0xec},
        {VK_FORMAT_R8G8B8A8_UINT, unsigned_int, 4, 0xd9},
        {VK_FORMAT_R8G8B8A8_SINT, signed_int, 4, 0xd8},
        {VK_FORMAT_A8B8G8R8_UINT_PACK32, unsigned_int, 4, 0xd9},
        {VK_FORMAT_A8B8G8R8_SINT_PACK32, signed_int, 4, 0xd8},
    };
    const target_case *targets = packed ? packed_formats : wide ? wide_formats : narrow;
    const size_t count = packed ? ARRAYSIZE(packed_formats) : ARRAYSIZE(narrow);
    const unsigned component_bytes = wide ? 4 : 2;
    if (enabled) {
        device_request request{};
        request.eds1 = request.eds2 = request.eds3 = request.fill = false;
        NEED(make_output_device(request) == VK_SUCCESS);
        load_device_functions();
    }
#ifdef OSVGPU_WDDM_FIXTURE
    if (!enabled) {
        for (int number = 1; number <= 184; ++number) {
            VkFormatProperties f{};
            format_properties(physical, static_cast<VkFormat>(number), &f);
            std::printf("FORMAT,%d,%08x,%08x,%08x\n", number, f.linearTilingFeatures,
                f.optimalTilingFeatures, f.bufferFeatures);
        }
    }
#endif
    for (size_t row = 0; row < count; ++row) {
        const auto &target = targets[row];
        const std::string name = (packed ? "optimal-packed-" : wide ? "optimal-32bit-" : "optimal-16bit-") +
            std::to_string(target.format);
        current_case = name.c_str();
        VkFormatProperties features{};
        format_properties(physical, target.format, &features);
        constexpr VkFormatFeatureFlags attachment = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT;
        constexpr VkFormatFeatureFlags blend = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT;
        const bool fp = target.type == floating || target.type == unorm;
        const bool blending_supported = fp && !wide;
        CHECK((features.optimalTilingFeatures & (attachment | blend)) ==
            (enabled ? attachment | (blending_supported ? blend : 0u) : 0u));
        VkImageFormatProperties limits{};
        VkPhysicalDeviceImageFormatInfo2 info{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2};
        info.format = target.format;
        info.type = VK_IMAGE_TYPE_2D;
        info.tiling = VK_IMAGE_TILING_OPTIMAL;
        info.usage = usage;
        VkImageFormatProperties2 limits2{VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2};
        const VkResult expected = enabled ? VK_SUCCESS : VK_ERROR_FORMAT_NOT_SUPPORTED;
        NEED(image_properties(physical, target.format, info.type, info.tiling, usage, 0, &limits) == expected);
        NEED(image_properties2(physical, &info, &limits2) == expected);
        if (!enabled) continue;
        const auto &v2 = limits2.imageFormatProperties;
        NEED(limits.maxExtent.width >= extent && limits.maxExtent.height >= extent &&
            limits.maxExtent.depth >= 1 && limits.maxMipLevels >= 1 && limits.maxArrayLayers >= 1 &&
            (limits.sampleCounts & VK_SAMPLE_COUNT_1_BIT));
        NEED(limits.maxExtent.width == v2.maxExtent.width &&
            limits.maxExtent.height == v2.maxExtent.height && limits.maxExtent.depth == v2.maxExtent.depth &&
            limits.maxMipLevels == v2.maxMipLevels && limits.maxArrayLayers == v2.maxArrayLayers &&
            limits.sampleCounts == v2.sampleCounts && limits.maxResourceSize == v2.maxResourceSize);
        unsigned texel_bytes = target.channels * (packed ? 1 : component_bytes);
        if (target.hardware == 0xe8 || target.hardware == 0xe9) texel_bytes = 2;
        create_resources(target.format, info.tiling, limits.maxResourceSize, texel_bytes);
        void *mapped = nullptr;
        NEED(p_vkMapMemory(device, vertex_memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
        constexpr float triangle[][4] = {{-1, -1, 0.5f, 1}, {3, -1, 0.5f, 1}, {-1, 3, 0.5f, 1}};
        std::memcpy(mapped, triangle, sizeof(triangle));
        p_vkUnmapMemory(device, vertex_memory);
        constant_shader = load_shader(fp ? (packed ? "target-norm.spv" : "target-float.spv") :
            target.type == unsigned_int ?
                (packed ? "target-uint8.spv" : wide ? "target-uint32.spv" : "target-uint.spv") :
                (packed ? "target-sint8.spv" : wide ? "target-sint32.spv" : "target-sint.spv"));
        VkClearValue clear{};
        [[maybe_unused]] uint32_t clear_bits[4]{};
        for (unsigned i = 0; i < 4; ++i) {
            if (fp) {
                clear.color.float32[i] = packed ? static_cast<float>(normalized_clear[i]) : 0.25f;
                clear_bits[i] = wide ? 0x3e800000u : 0x3400u;
            } else if (target.type == unsigned_int) {
                clear.color.uint32[i] = packed ? (i == 3 ? 1 : 5 + 7 * i) : 500 + 77 * i;
                clear_bits[i] = clear.color.uint32[i];
            } else {
                clear.color.int32[i] = packed ? -70 + 8 * int(i) : -700 + 85 * int(i);
                clear_bits[i] = static_cast<uint32_t>(clear.color.int32[i]);
            }
        }
        for (unsigned mode = 0; mode < (blending_supported ? 3u : 2u); ++mode) {
            description desc{};
            if (mode == 2) {
                desc.blend = blending(VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
                    VK_BLEND_OP_ADD, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO, VK_BLEND_OP_ADD);
            }
            const VkPipeline pipeline = mode ? output_pipeline(desc) : VK_NULL_HANDLE;
            begin_output_commands(&clear);
            if (pipeline) {
                bind(pipeline);
                vertices_at(0);
                draw(3);
            }
            NEED(end_commands() == VK_SUCCESS);
#ifdef OSVGPU_WDDM_FIXTURE
            fake::draws.clear();
            fake::targets.clear();
#endif
            NEED(p_vkResetFences(device, 1, &fence) == VK_SUCCESS);
            VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
            submit.commandBufferCount = 1;
            submit.pCommandBuffers = &command;
            NEED(p_vkQueueSubmit(queue, 1, &submit, fence) == VK_SUCCESS);
            NEED(p_vkWaitForFences(device, 1, &fence, VK_TRUE, 5000000000ull) == VK_SUCCESS);
#ifdef OSVGPU_WDDM_FIXTURE
            NEED(fake::targets.size() == (mode ? 2u : 1u));
            if (pipeline) {
                NEED(fake::draws.size() == 1);
                const auto &packet = fake::draws[0];
                CHECK(fake::method_values(packet.push, 0x0810) == std::vector<uint32_t>{target.hardware});
                CHECK(fake::method_values(packet.push, 0x1360) == std::vector<uint32_t>{uint32_t(mode == 2)});
            }
#else
            uint32_t model[4]{};
            if (packed) {
                unsigned bits[4] = {8, 8, 8, 8}, shift[4] = {0, 8, 16, 24};
                if (target.hardware == 0xe8) {
                    bits[0] = 5; bits[1] = 6; bits[2] = 5;
                    shift[0] = 11; shift[1] = 5; shift[2] = 0;
                } else if (target.hardware == 0xe9) {
                    bits[0] = bits[1] = bits[2] = 5; bits[3] = 1;
                    shift[0] = 10; shift[1] = 5; shift[2] = 0; shift[3] = 15;
                } else if (target.hardware == 0xd1 || target.hardware == 0xd2) {
                    bits[0] = bits[1] = bits[2] = 10; bits[3] = 2;
                    shift[0] = 0; shift[1] = 10; shift[2] = 20; shift[3] = 30;
                }
                for (unsigned c = 0; c < target.channels; ++c) {
                    const unsigned mask = (1u << bits[c]) - 1;
                    if (fp) {
                        const double stored_clear = std::round(normalized_clear[c] * mask) / mask;
                        const double value = mode == 0 ? normalized_clear[c] :
                            mode == 1 || c == 3 ? normalized_source[c] :
                            (normalized_source[c] + stored_clear) / 2;
                        model[c] = static_cast<uint32_t>(std::round(value * mask));
                    } else {
                        const uint32_t source = target.type == signed_int ?
                            static_cast<uint32_t>(signed_small_source[c]) : unsigned_small_source[c];
                        model[c] = (mode ? source : clear_bits[c]) & mask;
                    }
                }
                bool match = true;
                for (unsigned i = 0; i < extent * extent && match; ++i) {
                    uint32_t texel = 0;
                    std::memcpy(&texel, pixels + i * texel_bytes, texel_bytes);
                    for (unsigned c = 0; c < target.channels; ++c) {
                        const uint32_t actual = (texel >> shift[c]) & ((1u << bits[c]) - 1);
                        if (std::abs(int(actual) - int(model[c])) <= (fp && (bits[c] > 1 || mode) ? 1 : 0)) continue;
                        std::printf("mismatch %s mode=%u pixel=%u channel=%u got=%x expected=%x\n",
                            name.c_str(), mode, i, c, actual, model[c]);
                        match = false;
                        break;
                    }
                }
                CHECK(match);
            } else {
                for (unsigned c = 0; c < target.channels; ++c) {
                    if (!mode) model[c] = clear_bits[c];
                    else if (fp) model[c] = wide ? 0x3f000000u : mode == 2 && c < 3 ? 0x3600u : 0x3800u;
                    else if (target.type == signed_int)
                        model[c] = static_cast<uint32_t>(wide ? signed_32_source[c] : signed_source[c]);
                    else model[c] = wide ? unsigned_32_source[c] : unsigned_source[c];
                    if (!wide) model[c] &= 0xffffu;
                }
                bool match = true;
                for (unsigned i = 0; i < extent * extent * target.channels; ++i) {
                    uint32_t actual = 0;
                    std::memcpy(&actual, pixels + i * component_bytes, component_bytes);
                    if (actual == model[i % target.channels]) continue;
                    std::printf("mismatch %s mode=%u component=%u got=%04x expected=%04x\n",
                        name.c_str(), mode, i, actual, model[i % target.channels]);
                    match = false;
                    break;
                }
                CHECK(match);
            }
#endif
            std::printf("OPTIMAL_TARGET %s %s\n", name.c_str(),
                mode == 0 ? "clear" : mode == 1 ? "opaque" : "blend");
        }
        for (const auto pipeline : pipelines) p_vkDestroyPipeline(device, pipeline, nullptr);
        pipelines.clear();
        p_vkDestroyShaderModule(device, constant_shader, nullptr);
        destroy_resources();
    }
    if (enabled) p_vkDestroyDevice(device, nullptr);
}

int main(int argc, char **argv)
{
#ifndef OSVGPU_WDDM_FIXTURE
    vulkan_probe::Arguments args;
    if (!vulkan_probe::parse(argc, argv, {2, {}, false, false, true}, args))
        return vulkan_probe::finish("arguments", 2);
#endif
    setvbuf(stdout, nullptr, _IONBF, 0);
    const bool optimal = argc >= 2 && !std::strcmp(argv[1], "optimal-rgba8");
    const bool optimal_absent = argc >= 2 && !std::strcmp(argv[1], "no-optimal-rgba8");
    const bool typed = argc >= 2 && !std::strcmp(argv[1], "optimal-16bit");
    const bool typed_absent = argc >= 2 && !std::strcmp(argv[1], "no-optimal-16bit");
    const bool wide = argc >= 2 && !std::strcmp(argv[1], "optimal-32bit");
    const bool wide_absent = argc >= 2 && !std::strcmp(argv[1], "no-optimal-32bit");
    const bool packed = argc >= 2 && !std::strcmp(argv[1], "optimal-packed");
    const bool packed_absent = argc >= 2 && !std::strcmp(argv[1], "no-optimal-packed");
    if (optimal || optimal_absent || typed || typed_absent || wide || wide_absent || packed || packed_absent) {
#ifdef OSVGPU_WDDM_FIXTURE
        fake::raster_bit = fake::output_bit = fake::optimal_target_profile = true;
        fake::optimal_target_bit = optimal || typed || typed_absent || wide || wide_absent || packed || packed_absent;
        fake::optimal_target_16bit = typed || wide || wide_absent || packed || packed_absent;
        fake::optimal_target_32bit = wide || packed || packed_absent;
        fake::optimal_target_packed = packed;
        create_instance(nullptr, nullptr);
#else
        if (argc != 4) return vulkan_probe::finish("arguments", 2);
        create_instance(argv[2], argv[3]);
#endif
        if (packed || packed_absent) optimal_typed_suite(packed, false, true);
        else if (wide || wide_absent) optimal_typed_suite(wide, true);
        else if (typed || typed_absent) optimal_typed_suite(typed, false);
        else optimal_rgba8_suite(optimal);
        p_vkDestroyInstance(instance, nullptr);
        std::printf("RESULT %s checks=%d failures=%d\n", failures ? "fail" : "pass", checks, failures);
        return raster_finish(failures ? 1 : 0);
    }
#ifdef OSVGPU_WDDM_FIXTURE
    const bool no_raster = argc == 2 && !std::strcmp(argv[1], "no-raster-bit");
    const bool absent = no_raster || (argc == 2 && !std::strcmp(argv[1], "no-output-bit"));
    if (argc > (absent ? 2 : 1)) return 2;
    fake::raster_bit = !no_raster;
    fake::output_bit = !absent || no_raster; // Without raster the bit means nothing.
    create_instance(nullptr, nullptr);
#else
    if (argc < 3 || argc > 4 || (std::strcmp(argv[1], "output") &&
            std::strcmp(argv[1], "absent") && std::strcmp(argv[1], "core") &&
            std::strcmp(argv[1], "points"))) {
        std::fprintf(stderr, "usage: %s output|absent|core|points <vulkan-1.dll> [<icd.dll>]\n", argv[0]);
        return vulkan_probe::finish("arguments", 2);
    }
    const bool absent = !std::strcmp(argv[1], "absent");
    const bool points_mode = !std::strcmp(argv[1], "points");
    create_instance(argv[2], argc == 4 ? argv[3] : nullptr, true,
        points_mode ? VK_API_VERSION_1_1 : VK_API_VERSION_1_0);
    VkPhysicalDeviceProperties properties;
    p_vkGetPhysicalDeviceProperties(physical, &properties);
    std::printf("device '%s' vendor=0x%04x device=0x%04x api=%u.%u driver=%u\n",
        properties.deviceName, properties.vendorID, properties.deviceID,
        VK_API_VERSION_MAJOR(properties.apiVersion),
        VK_API_VERSION_MINOR(properties.apiVersion), properties.driverVersion);
    NEED(properties.vendorID == 0x10de && properties.deviceID == 0x26b1);
#endif
#define LOAD(name) p_##name = reinterpret_cast<PFN_##name>(gipa(instance, #name)); NEED(p_##name);
    LOAD(vkGetPhysicalDeviceFeatures)
    LOAD(vkGetPhysicalDeviceProperties2KHR)
#undef LOAD
#ifndef OSVGPU_WDDM_FIXTURE
    if (points_mode) {
        point_clipping_suite();
        p_vkDestroyInstance(instance, nullptr);
        std::printf("POINT_CLIPPING failures=%d cases=%d\n", failures, cases_run);
        return raster_finish(failures ? 1 : 0);
    }
    if (!std::strcmp(argv[1], "core")) {
        core_dynamic_suite();
        p_vkDestroyInstance(instance, nullptr);
        std::printf("CORE_DYNAMIC failures=%d cases=%d\n", failures, cases_run);
        return raster_finish(failures ? 1 : 0);
    }
#endif
    if (absent) absent_output_suite();
    else {
        capable_output_suite();
#ifdef OSVGPU_WDDM_FIXTURE
        indirect_compat_suite();
#endif
    }
#ifdef OSVGPU_WDDM_FIXTURE
    if (!absent) dependency_cases(nullptr, nullptr);
#else
    if (!absent) dependency_cases(argv[2], argc == 4 ? argv[3] : nullptr);
#endif
    p_vkDestroyInstance(instance, nullptr);
    std::printf("summary checks=%d failures=%d cases=%d mode=%s\n", checks, failures,
        cases_run, absent ? "absent" : "output");
    return raster_finish(failures ? 1 : 0);
}
