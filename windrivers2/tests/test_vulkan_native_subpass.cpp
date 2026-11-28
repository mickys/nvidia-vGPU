// SPDX-License-Identifier: MIT
// vkCmdNextSubpass and vkCmdSetDepthBias on the WDDM graphics path. The harness
// (fake KMT, device, geometry, pipelines) is test_vulkan_raster_state.cpp.
//
// Native (pixels, through a Vulkan loader; vertex.spv and fragment.spv in the
// current directory):
//   test_vulkan_native_subpass.exe <vulkan-1.dll> [<icd.dll>]
// Every image of a pass with several subpasses is compared byte for byte with a
// reference that ordinary one-subpass passes render. The depth bias group reads
// the effect of each offset from which fragments pass a D16 depth test.
//
// Fixture (the ICD linked with a fake KMT): the color target and vertex count of
// every packet, and the recordings the driver refuses. The fake GPU has no depth
// buffer, so the depth bias group is native only.
//   test_vulkan_native_subpass_fixture.exe
#define OSVGPU_OUTPUT_STATE_TEST // The harness has no main of its own here.
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-variable"
#include "test_vulkan_raster_state.cpp"

#include <algorithm>

#define SUBPASS_FUNCTIONS(X) X(vkCmdNextSubpass) X(vkCmdClearAttachments)
#define DECLARE(name) static PFN_##name p_##name;
SUBPASS_FUNCTIONS(DECLARE)
#undef DECLARE

static constexpr uint32_t image_bytes = extent * extent * 4;
static constexpr unsigned max_targets = 3;

struct target {
    VkImage image;
    VkImageView view;
    VkDeviceMemory memory;
};
static target targets_[max_targets];
static VkBuffer all_readback;
static VkDeviceMemory all_readback_memory;
static const unsigned char *all_pixels;
typedef std::vector<unsigned char> picture;

static void create_targets(bool input_attachment = false)
{
    for (auto &item : targets_) {
        VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        info.imageType = VK_IMAGE_TYPE_2D;
        info.format = VK_FORMAT_R8G8B8A8_UNORM;
        info.extent = {extent, extent, 1};
        info.mipLevels = info.arrayLayers = 1;
        info.samples = VK_SAMPLE_COUNT_1_BIT;
        info.tiling = VK_IMAGE_TILING_LINEAR;
        info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        if (input_attachment && &item == &targets_[0]) {
            info.usage |= VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
            const auto query = reinterpret_cast<PFN_vkGetPhysicalDeviceImageFormatProperties>(
                gipa(instance, "vkGetPhysicalDeviceImageFormatProperties"));
            VkImageFormatProperties limits{};
            NEED(query && query(physical, info.format, info.imageType, info.tiling,
                info.usage, info.flags, &limits) == VK_SUCCESS);
            NEED(limits.maxArrayLayers >= info.arrayLayers &&
                limits.maxExtent.width >= extent && limits.maxExtent.height >= extent &&
                limits.maxExtent.depth >= info.extent.depth &&
                limits.maxMipLevels >= info.mipLevels && (limits.sampleCounts & info.samples) &&
                limits.maxResourceSize >= image_bytes);
            std::printf("input image limits %ux%ux%u layers=%u mips=%u samples=0x%x bytes=%llu\n",
                limits.maxExtent.width, limits.maxExtent.height, limits.maxExtent.depth,
                limits.maxArrayLayers, limits.maxMipLevels, limits.sampleCounts,
                static_cast<unsigned long long>(limits.maxResourceSize));
        }
        NEED(p_vkCreateImage(device, &info, nullptr, &item.image) == VK_SUCCESS);
        VkMemoryRequirements requirements;
        p_vkGetImageMemoryRequirements(device, item.image, &requirements);
        item.memory = allocate(requirements);
        NEED(p_vkBindImageMemory(device, item.image, item.memory, 0) == VK_SUCCESS);
        VkImageViewCreateInfo view_info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        view_info.image = item.image;
        view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view_info.format = info.format;
        view_info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        NEED(p_vkCreateImageView(device, &view_info, nullptr, &item.view) == VK_SUCCESS);
    }
    all_readback = make_buffer(max_targets * image_bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        all_readback_memory);
    void *mapped;
    NEED(p_vkMapMemory(device, all_readback_memory, 0, VK_WHOLE_SIZE, 0, &mapped) ==
        VK_SUCCESS);
    all_pixels = static_cast<const unsigned char *>(mapped);
}

static void destroy_targets()
{
    p_vkUnmapMemory(device, all_readback_memory);
    p_vkDestroyBuffer(device, all_readback, nullptr);
    p_vkFreeMemory(device, all_readback_memory, nullptr);
    for (auto &item : targets_) {
        p_vkDestroyImageView(device, item.view, nullptr);
        p_vkDestroyImage(device, item.image, nullptr);
        p_vkFreeMemory(device, item.memory, nullptr);
    }
}

// ------------------------------------------------------------ passes -----------
struct attachment_use {
    VkAttachmentLoadOp load = VK_ATTACHMENT_LOAD_OP_CLEAR;
    VkImageLayout initial = VK_IMAGE_LAYOUT_UNDEFINED;
};

struct multi_pass {
    VkRenderPass pass = VK_NULL_HANDLE;
    VkFramebuffer framebuffer = VK_NULL_HANDLE;
    std::vector<uint32_t> colors; // The attachment of each subpass.
    uint32_t attachments = 0;
    std::vector<VkPipeline> pipelines; // One for each subpass.
};

// Color writes of "subpass", and the final layout transition after it, happen
// before a later transfer reads the image.
static VkSubpassDependency readback_dependency(uint32_t subpass)
{
    return {subpass, VK_SUBPASS_EXTERNAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
        VK_ACCESS_TRANSFER_READ_BIT, 0};
}

static multi_pass make_multi_pass(const std::vector<uint32_t> &colors, uint32_t count,
    const std::vector<attachment_use> &uses, VkPipelineLayout input_layout = VK_NULL_HANDLE)
{
    multi_pass out;
    out.colors = colors;
    out.attachments = count;
    std::vector<VkAttachmentDescription> descriptions(count);
    for (uint32_t i = 0; i < count; ++i) {
        auto &item = descriptions[i];
        item = {};
        item.format = VK_FORMAT_R8G8B8A8_UNORM;
        item.samples = VK_SAMPLE_COUNT_1_BIT;
        item.loadOp = uses[i].load;
        item.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        item.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        item.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        item.initialLayout = uses[i].initial;
        item.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    }
    const uint32_t subpass_count = static_cast<uint32_t>(colors.size());
    std::vector<VkAttachmentReference> references(subpass_count);
    std::vector<VkSubpassDescription> subpasses(subpass_count);
    std::vector<std::vector<uint32_t>> preserves(subpass_count);
    for (uint32_t i = 0; i < subpass_count; ++i) {
        references[i] = {colors[i], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        subpasses[i] = {};
        subpasses[i].pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpasses[i].colorAttachmentCount = 1;
        subpasses[i].pColorAttachments = &references[i];
        // Contents that an earlier subpass wrote and a later one uses.
        for (uint32_t a = 0; a < count; ++a) {
            if (a == colors[i]) continue;
            bool before = false, after = false;
            for (uint32_t s = 0; s < subpass_count; ++s)
                if (colors[s] == a) (s < i ? before : after) = true;
            if (before && after) preserves[i].push_back(a);
        }
        subpasses[i].preserveAttachmentCount = static_cast<uint32_t>(preserves[i].size());
        subpasses[i].pPreserveAttachments = preserves[i].data();
    }
    const VkAttachmentReference input{0, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    if (input_layout) {
        NEED(subpass_count == 2 && count == 2 && colors[0] == 0 && colors[1] == 1);
        subpasses[1].inputAttachmentCount = 1;
        subpasses[1].pInputAttachments = &input;
    }
    std::vector<VkSubpassDependency> dependencies;
    for (uint32_t i = 1; i < subpass_count; ++i)
        dependencies.push_back({i - 1, i, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            VK_DEPENDENCY_BY_REGION_BIT});
    // The readback copies every attachment. Each one's writes and its final
    // layout transition must be visible to that copy, so the last subpass that
    // uses it needs a dependency to the transfer stage. An attachment that the
    // final subpass does not use is not covered by that subpass's dependency.
    std::set<uint32_t> last_uses;
    for (uint32_t a = 0; a < count; ++a)
        for (uint32_t s = subpass_count; s-- > 0;)
            if (colors[s] == a) {
                last_uses.insert(s);
                break;
            }
    for (uint32_t last : last_uses) dependencies.push_back(readback_dependency(last));
    if (input_layout) {
        dependencies[0].dstStageMask |= VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        dependencies[0].dstAccessMask |= VK_ACCESS_INPUT_ATTACHMENT_READ_BIT;
        dependencies.back().srcStageMask |= VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        dependencies.back().srcAccessMask |= VK_ACCESS_INPUT_ATTACHMENT_READ_BIT;
    }
    VkRenderPassCreateInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    info.attachmentCount = count;
    info.pAttachments = descriptions.data();
    info.subpassCount = subpass_count;
    info.pSubpasses = subpasses.data();
    info.dependencyCount = static_cast<uint32_t>(dependencies.size());
    info.pDependencies = dependencies.data();
    NEED(p_vkCreateRenderPass(device, &info, nullptr, &out.pass) == VK_SUCCESS);
    std::vector<VkImageView> views;
    for (uint32_t i = 0; i < count; ++i) views.push_back(targets_[i].view);
    VkFramebufferCreateInfo framebuffer_info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    framebuffer_info.renderPass = out.pass;
    framebuffer_info.attachmentCount = count;
    framebuffer_info.pAttachments = views.data();
    framebuffer_info.width = framebuffer_info.height = extent;
    framebuffer_info.layers = 1;
    NEED(p_vkCreateFramebuffer(device, &framebuffer_info, nullptr, &out.framebuffer) ==
        VK_SUCCESS);
    const VkRenderPass saved = pass;
    pass = out.pass;
    for (uint32_t i = 0; i < subpass_count; ++i) {
        pipeline_state state;
        state.subpass = i;
        const auto saved_layout = layout;
        const auto saved_fragment = fragment_shader;
        if (input_layout && i == 1) {
            layout = input_layout;
            fragment_shader = load_shader("input-attachment-fragment.spv");
        }
        out.pipelines.push_back(need_pipeline(state));
        if (fragment_shader != saved_fragment)
            p_vkDestroyShaderModule(device, fragment_shader, nullptr);
        fragment_shader = saved_fragment;
        layout = saved_layout;
    }
    pass = saved;
    return out;
}

static void destroy_multi_pass(multi_pass &item)
{
    for (VkPipeline pipeline : item.pipelines) p_vkDestroyPipeline(device, pipeline, nullptr);
    p_vkDestroyFramebuffer(device, item.framebuffer, nullptr);
    p_vkDestroyRenderPass(device, item.pass, nullptr);
}

static VkClearValue clear_of(float r, float g, float b)
{
    VkClearValue value{};
    value.color.float32[0] = r;
    value.color.float32[1] = g;
    value.color.float32[2] = b;
    value.color.float32[3] = 1;
    return value;
}
static const VkClearValue clears[max_targets] = {clear_of(1, 0, 1), clear_of(0, 1, 1),
    clear_of(1, 1, 0)};

static void begin_recording()
{
    NEED(p_vkResetCommandBuffer(command, 0) == VK_SUCCESS);
    VkCommandBufferBeginInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    NEED(p_vkBeginCommandBuffer(command, &info) == VK_SUCCESS);
}

static void begin_multi(const multi_pass &item, const VkClearValue *values)
{
    VkRenderPassBeginInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    info.renderPass = item.pass;
    info.framebuffer = item.framebuffer;
    info.renderArea = full_scissor;
    info.clearValueCount = item.attachments;
    info.pClearValues = values;
    p_vkCmdBeginRenderPass(command, &info, VK_SUBPASS_CONTENTS_INLINE);
}

static void next_subpass() { p_vkCmdNextSubpass(command, VK_SUBPASS_CONTENTS_INLINE); }

static void copy_targets(uint32_t count)
{
    if (fixture_build) return;
    for (uint32_t i = 0; i < count; ++i) {
        VkBufferImageCopy region{};
        region.bufferOffset = i * image_bytes;
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {extent, extent, 1};
        p_vkCmdCopyImageToBuffer(command, targets_[i].image,
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, all_readback, 1, &region);
    }
    VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    p_vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);
}

static void submit_commands()
{
    NEED(p_vkResetFences(device, 1, &fence) == VK_SUCCESS);
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &command;
    NEED(p_vkQueueSubmit(queue, 1, &submit, fence) == VK_SUCCESS);
    NEED(p_vkWaitForFences(device, 1, &fence, VK_TRUE, 5000000000ull) == VK_SUCCESS);
}

// The whole of an ordinary one-subpass pass into the harness image.
struct vertex_run { uint32_t first, count; };
static picture reference(const VkClearValue &clear, const std::vector<vertex_run> &runs,
    VkPipeline pipeline, const VkClearRect *clear_rect = nullptr,
    const VkClearColorValue *clear_color = nullptr)
{
    begin_recording();
    VkRenderPassBeginInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    info.renderPass = pass;
    info.framebuffer = framebuffer;
    info.renderArea = full_scissor;
    info.clearValueCount = 1;
    info.pClearValues = &clear;
    p_vkCmdBeginRenderPass(command, &info, VK_SUBPASS_CONTENTS_INLINE);
    bind(pipeline);
    vertices_at(at_pair);
    for (const auto &run : runs) draw(run.count, run.first);
    if (clear_rect) {
        VkClearAttachment attachment{VK_IMAGE_ASPECT_COLOR_BIT, 0, {}};
        attachment.clearValue.color = *clear_color;
        p_vkCmdClearAttachments(command, 1, &attachment, 1, clear_rect);
    }
    NEED(end_commands() == VK_SUCCESS);
    submit_commands();
    if (fixture_build) return {};
    return picture(pixels, pixels + image_bytes);
}

static void check_picture(const char *what, uint32_t index, const picture &want)
{
    const unsigned char *actual = all_pixels + index * image_bytes;
    uint32_t different = 0, first = 0;
    for (uint32_t i = 0; i < extent * extent; ++i)
        if (std::memcmp(actual + i * 4, want.data() + i * 4, 4)) {
            if (!different++) first = i;
        }
    CHECK(!different);
    std::printf("image %s attachment %u: %u of %u texels differ", what, index, different,
        extent * extent);
    if (different)
        std::printf(" first (%u,%u) = %u %u %u %u want %u %u %u %u", first % extent,
            first / extent, actual[first * 4], actual[first * 4 + 1], actual[first * 4 + 2],
            actual[first * 4 + 3], want[first * 4], want[first * 4 + 1],
            want[first * 4 + 2], want[first * 4 + 3]);
    std::printf("\n");
}

static bool texel_is(const picture &image_data, uint32_t x, uint32_t y, int r, int g, int b)
{
    const unsigned char *texel = image_data.data() + (y * extent + x) * 4;
    return std::abs(texel[0] - r) <= 1 && std::abs(texel[1] - g) <= 1 &&
        std::abs(texel[2] - b) <= 1;
}

// The expected packets of one submission: attachment and vertex count, where
// zero is a clear. Distinct attachments must reach distinct allocations.
typedef std::vector<std::pair<uint32_t, uint32_t>> packet_list;
static void check_targets(const packet_list &want)
{
#ifdef OSVGPU_WDDM_FIXTURE
    CHECK(fake::targets.size() == want.size());
    if (fake::targets.size() != want.size()) {
        std::printf("packets %u, expected %u\n", unsigned(fake::targets.size()),
            unsigned(want.size()));
        return;
    }
    D3DKMT_HANDLE seen[max_targets]{};
    for (size_t i = 0; i < want.size(); ++i) {
        const uint32_t index = want[i].first;
        if (!seen[index]) {
            for (const D3DKMT_HANDLE other : seen) CHECK(other != fake::targets[i].first);
            seen[index] = fake::targets[i].first;
        }
        CHECK(fake::targets[i].first == seen[index]);
        CHECK(fake::targets[i].second == want[i].second);
    }
#else
    (void)want;
#endif
}

struct subpass_case {
    const char *name;
    multi_pass *passes;
    std::function<void(const multi_pass &)> record;
    std::vector<picture> want; // One for each attachment.
    packet_list packets;
    int submissions = 1;
};

static void run_subpass_case(const subpass_case &item)
{
    current_case = item.name;
    const int before = failures;
    begin_recording();
    begin_multi(*item.passes, clears);
    item.record(*item.passes);
    p_vkCmdEndRenderPass(command);
    copy_targets(item.passes->attachments);
    NEED(p_vkEndCommandBuffer(command) == VK_SUCCESS);
    for (int i = 0; i < item.submissions; ++i) {
#ifdef OSVGPU_WDDM_FIXTURE
        fake::targets.clear();
#endif
        submit_commands();
        check_targets(item.packets);
        if (!fixture_build)
            for (uint32_t a = 0; a < item.passes->attachments; ++a)
                check_picture(item.name, a, item.want[a]);
    }
    ++cases_run;
    std::printf("case %s %s\n", item.name, failures == before ? "ok" : "FAILED");
}

static void subpass_draw(const multi_pass &item, uint32_t subpass, vertex_run run)
{
    bind(item.pipelines[subpass]);
    vertices_at(at_pair);
    draw(run.count, run.first);
}

static const vertex_run left_run{0, 3}, right_run{3, 3}, both_run{0, 6};

#if defined(OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS) && !defined(OSVGPU_WDDM_FIXTURE)
static void check_input_attachment_limits(const VkPhysicalDeviceLimits &limits)
{
    current_case = "input-attachment-limits";
    std::printf("input descriptor limits per-stage=%u pipeline=%u sets=%u stage-resources=%u\n",
        limits.maxPerStageDescriptorInputAttachments, limits.maxDescriptorSetInputAttachments,
        limits.maxBoundDescriptorSets, limits.maxPerStageResources);
    NEED(limits.maxPerStageDescriptorInputAttachments == 1);
    NEED(limits.maxDescriptorSetInputAttachments == 1);
    NEED(limits.maxBoundDescriptorSets >= 1 && limits.maxPerStageResources >= 2);
    NEED(limits.maxColorAttachments >= 1 && limits.maxFragmentOutputAttachments >= 1);
    NEED(limits.maxFramebufferWidth >= extent && limits.maxFramebufferHeight >= extent);
    NEED(limits.maxFramebufferLayers >= 1 && (limits.framebufferColorSampleCounts & VK_SAMPLE_COUNT_1_BIT));
    NEED(limits.maxViewports >= 1 && limits.maxViewportDimensions[0] >= extent &&
        limits.maxViewportDimensions[1] >= extent && limits.viewportBoundsRange[0] <= 0 &&
        limits.viewportBoundsRange[1] >= extent);
    NEED(limits.maxVertexInputBindings >= 1 && limits.maxVertexInputAttributes >= 1 &&
        limits.maxVertexInputBindingStride >= pipeline_state{}.stride);
}

static void input_attachment_case()
{
    current_case = "input-attachment";
    const VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT,
        1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    const VkDescriptorSetLayoutCreateInfo set_info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        nullptr, 0, 1, &binding};
    VkDescriptorSetLayout set_layout{};
    NEED(p_vkCreateDescriptorSetLayout(device, &set_info, nullptr, &set_layout) == VK_SUCCESS);
    const VkPipelineLayoutCreateInfo layout_info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        nullptr, 0, 1, &set_layout, 0, nullptr};
    VkPipelineLayout input_layout{};
    NEED(p_vkCreatePipelineLayout(device, &layout_info, nullptr, &input_layout) == VK_SUCCESS);
    const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, 1};
    const VkDescriptorPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        nullptr, 0, 1, 1, &size};
    VkDescriptorPool pool{};
    NEED(p_vkCreateDescriptorPool(device, &pool_info, nullptr, &pool) == VK_SUCCESS);
    const VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        nullptr, pool, 1, &set_layout};
    VkDescriptorSet set{};
    NEED(p_vkAllocateDescriptorSets(device, &allocate, &set) == VK_SUCCESS);
    const VkDescriptorImageInfo source{VK_NULL_HANDLE, targets_[0].view,
        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    const VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set,
        0, 0, 1, VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, &source, nullptr, nullptr};
    p_vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);

    const VkPipeline plain = need_pipeline(pipeline_state{});
    const auto producer = reference(clears[0], {left_run}, plain);
    const auto backdrop = reference(clears[1], {}, plain);
    const auto covered = reference(clears[1], {both_run}, plain);
    auto expected = backdrop;
    for (uint32_t i = 0; i < image_bytes; i += 4)
        if (std::memcmp(covered.data() + i, backdrop.data() + i, 4))
            std::memcpy(expected.data() + i, producer.data() + i, 4);
    NEED(expected != backdrop && expected != producer);
    NEED(texel_is(expected, 41, 16, 255, 0, 255));
    auto passes = make_multi_pass({0, 1}, 2, std::vector<attachment_use>(2), input_layout);
    run_subpass_case({"input-attachment-previous-color", &passes,
        [&](const multi_pass &item) {
            subpass_draw(item, 0, left_run);
            next_subpass();
            p_vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_GRAPHICS,
                input_layout, 0, 1, &set, 0, nullptr);
            subpass_draw(item, 1, both_run);
        }, {producer, expected}, {}});
    destroy_multi_pass(passes);
    p_vkDestroyPipeline(device, plain, nullptr);
    p_vkDestroyDescriptorPool(device, pool, nullptr);
    p_vkDestroyPipelineLayout(device, input_layout, nullptr);
    p_vkDestroyDescriptorSetLayout(device, set_layout, nullptr);
}
#endif

static void next_subpass_cases()
{
    const VkPipeline plain = need_pipeline(pipeline_state{});
    // References. Each differs from every other, so an image that a subpass did
    // not reach, or reached twice, cannot pass.
    picture left[max_targets], right[max_targets], both[max_targets], empty[max_targets];
    for (uint32_t a = 0; a < max_targets; ++a) {
        left[a] = reference(clears[a], {left_run}, plain);
        right[a] = reference(clears[a], {right_run}, plain);
        both[a] = reference(clears[a], {both_run}, plain);
        empty[a] = reference(clears[a], {}, plain);
    }
    if (!fixture_build) {
        current_case = "references";
        for (uint32_t a = 0; a < max_targets; ++a) {
            const auto &value = clears[a].color.float32;
            const int r = int(value[0] * 255), g = int(value[1] * 255),
                b = int(value[2] * 255);
            // "a" (9,16) is in the left triangle, "b" (41,16) in the right one.
            CHECK(texel_is(empty[a], 9, 16, r, g, b) && texel_is(empty[a], 41, 16, r, g, b));
            CHECK(!texel_is(left[a], 9, 16, r, g, b) && texel_is(left[a], 41, 16, r, g, b));
            CHECK(texel_is(right[a], 9, 16, r, g, b) && !texel_is(right[a], 41, 16, r, g, b));
            CHECK(!texel_is(both[a], 9, 16, r, g, b) && !texel_is(both[a], 41, 16, r, g, b));
        }
    }
    const std::vector<attachment_use> cleared(max_targets);

    multi_pass three = make_multi_pass({0, 1, 2}, 3, cleared);
    auto draw_three = [](const multi_pass &item) {
        subpass_draw(item, 0, left_run);
        next_subpass();
        subpass_draw(item, 1, right_run);
        next_subpass();
        subpass_draw(item, 2, both_run);
    };
    const packet_list three_packets{{0, 0}, {0, 3}, {1, 0}, {1, 3}, {2, 0}, {2, 6}};
    run_subpass_case({"next-three-targets", &three, draw_three,
        {left[0], right[1], both[2]}, three_packets, 2});

    // The middle subpass draws nothing: its load operation still runs.
    run_subpass_case({"next-empty-subpass", &three, [](const multi_pass &item) {
            subpass_draw(item, 0, right_run);
            next_subpass();
            next_subpass();
            subpass_draw(item, 2, left_run);
        }, {right[0], empty[1], left[2]}, {{0, 0}, {0, 3}, {1, 0}, {2, 0}, {2, 3}}});

    // Subpasses 0 and 2 share attachment 0: the second use keeps the first.
    multi_pass shared = make_multi_pass({0, 1, 0}, 2, cleared);
    run_subpass_case({"next-shared-attachment", &shared, [](const multi_pass &item) {
            subpass_draw(item, 0, left_run);
            next_subpass();
            subpass_draw(item, 1, both_run);
            next_subpass();
            subpass_draw(item, 2, right_run);
        }, {both[0], both[1]}, {{0, 0}, {0, 3}, {1, 0}, {1, 6}, {0, 3}}});

    // vkCmdClearAttachments names the color attachment of the current subpass.
    const VkClearRect rect{{{4, 40}, {24, 12}}, 0, 1};
    VkClearColorValue grey{};
    grey.float32[0] = grey.float32[1] = grey.float32[2] = 0.2f;
    grey.float32[3] = 1;
    const picture cleared_rect = reference(clears[1], {right_run}, plain, &rect, &grey);
    if (!fixture_build) {
        current_case = "references";
        CHECK(cleared_rect != right[1] && texel_is(cleared_rect, 10, 45, 51, 51, 51));
    }
    run_subpass_case({"next-clear-attachments", &three, [&](const multi_pass &item) {
            subpass_draw(item, 0, left_run);
            next_subpass();
            subpass_draw(item, 1, right_run);
            VkClearAttachment attachment{VK_IMAGE_ASPECT_COLOR_BIT, 0, {}};
            attachment.clearValue.color = grey;
            p_vkCmdClearAttachments(command, 1, &attachment, 1, &rect);
            next_subpass();
            subpass_draw(item, 2, left_run);
        }, {left[0], cleared_rect, left[2]},
        {{0, 0}, {0, 3}, {1, 0}, {1, 3}, {1, 0}, {2, 0}, {2, 3}}});

    // Eight subpasses that alternate between two attachments.
    multi_pass eight = make_multi_pass({0, 1, 0, 1, 0, 1, 0, 1}, 2, cleared);
    run_subpass_case({"next-eight-subpasses", &eight, [](const multi_pass &item) {
            for (uint32_t i = 0; i < 8; ++i) {
                if (i) next_subpass();
                if (i == 6) subpass_draw(item, i, left_run);
                if (i == 7) subpass_draw(item, i, right_run);
            }
        }, {left[0], right[1]}, {{0, 0}, {1, 0}, {0, 3}, {1, 3}}});

    // LOAD on an attachment that a later subpass uses: the first pass leaves the
    // left triangle, the second one adds the right one in its second subpass.
    std::vector<attachment_use> keep(max_targets);
    keep[1] = {VK_ATTACHMENT_LOAD_OP_LOAD, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL};
    multi_pass loading = make_multi_pass({0, 1}, 2, keep);
    multi_pass writing = make_multi_pass({0, 1}, 2, cleared);
    run_subpass_case({"next-load-prepare", &writing, [](const multi_pass &item) {
            next_subpass();
            subpass_draw(item, 1, left_run);
        }, {empty[0], left[1]}, {{0, 0}, {1, 0}, {1, 3}}});
    run_subpass_case({"next-load-op", &loading, [](const multi_pass &item) {
            subpass_draw(item, 0, right_run);
            next_subpass();
            subpass_draw(item, 1, right_run);
        }, {right[0], both[1]}, {{0, 0}, {0, 3}, {1, 3}}});

#ifdef OSVGPU_WDDM_FIXTURE
    // Invalid usage that must not reach the GPU.
    auto refused = [&](const char *name, const std::function<void()> &record) {
        current_case = name;
        const int before = failures;
        begin_recording();
        record();
        CHECK(p_vkEndCommandBuffer(command) != VK_SUCCESS);
        ++cases_run;
        std::printf("case %s %s\n", name, failures == before ? "ok" : "FAILED");
    };
    refused("refused-next-outside-pass", [] { next_subpass(); });
    refused("refused-next-past-last", [&] {
        begin_multi(writing, clears);
        next_subpass();
        next_subpass();
        p_vkCmdEndRenderPass(command);
    });
    refused("refused-end-before-last", [&] {
        begin_multi(three, clears);
        next_subpass();
        p_vkCmdEndRenderPass(command);
    });
    refused("refused-pipeline-of-other-subpass", [&] {
        begin_multi(three, clears);
        next_subpass();
        subpass_draw(three, 0, left_run);
        next_subpass();
        p_vkCmdEndRenderPass(command);
    });
    refused("refused-pipeline-of-other-pass", [&] {
        begin_multi(three, clears);
        subpass_draw(writing, 0, left_run);
        next_subpass();
        next_subpass();
        p_vkCmdEndRenderPass(command);
    });
    refused("refused-secondary-contents", [&] {
        begin_multi(writing, clears);
        p_vkCmdNextSubpass(command, VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS);
        p_vkCmdEndRenderPass(command);
    });
    refused("refused-next-in-one-subpass-pass", [&] {
        VkRenderPassBeginInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        info.renderPass = pass;
        info.framebuffer = framebuffer;
        info.renderArea = full_scissor;
        info.clearValueCount = 1;
        info.pClearValues = clears;
        p_vkCmdBeginRenderPass(command, &info, VK_SUBPASS_CONTENTS_INLINE);
        next_subpass();
        p_vkCmdEndRenderPass(command);
    });
    // A pipeline for a subpass that the pass does not have.
    {
        current_case = "refused-pipeline-subpass-range";
        const VkRenderPass saved = pass;
        pass = writing.pass;
        pipeline_state state;
        state.subpass = 2;
        VkPipeline out;
        CHECK(make_pipeline(state, out) == VK_ERROR_FEATURE_NOT_PRESENT && !out);
        pass = saved;
        ++cases_run;
    }
#endif
    for (multi_pass *item : {&three, &shared, &eight, &loading, &writing})
        destroy_multi_pass(*item);
    p_vkDestroyPipeline(device, plain, nullptr);
}

// ----------------------------------------------------------- depth bias --------
#ifndef OSVGPU_WDDM_FIXTURE
struct depth_scene {
    VkImage image;
    VkImageView view;
    VkDeviceMemory memory;
    VkRenderPass pass;
    VkFramebuffer framebuffer;
};

static depth_scene make_depth_scene()
{
    depth_scene out{};
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = VK_FORMAT_D16_UNORM;
    info.extent = {extent, extent, 1};
    info.mipLevels = info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    NEED(p_vkCreateImage(device, &info, nullptr, &out.image) == VK_SUCCESS);
    VkMemoryRequirements requirements;
    p_vkGetImageMemoryRequirements(device, out.image, &requirements);
    out.memory = allocate(requirements);
    NEED(p_vkBindImageMemory(device, out.image, out.memory, 0) == VK_SUCCESS);
    VkImageViewCreateInfo view_info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view_info.image = out.image;
    view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view_info.format = info.format;
    view_info.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
    NEED(p_vkCreateImageView(device, &view_info, nullptr, &out.view) == VK_SUCCESS);
    VkAttachmentDescription attachments[2]{};
    for (auto &item : attachments) {
        item.samples = VK_SAMPLE_COUNT_1_BIT;
        item.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        item.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        item.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        item.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    }
    attachments[0].format = VK_FORMAT_R8G8B8A8_UNORM;
    attachments[0].finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    attachments[1].format = VK_FORMAT_D16_UNORM;
    attachments[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    const VkAttachmentReference color{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    const VkAttachmentReference depth{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &color;
    subpass.pDepthStencilAttachment = &depth;
    VkRenderPassCreateInfo pass_info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    pass_info.attachmentCount = 2;
    pass_info.pAttachments = attachments;
    pass_info.subpassCount = 1;
    pass_info.pSubpasses = &subpass;
    // The readback copies the color attachment after the pass.
    const VkSubpassDependency readback_after = readback_dependency(0);
    pass_info.dependencyCount = 1;
    pass_info.pDependencies = &readback_after;
    NEED(p_vkCreateRenderPass(device, &pass_info, nullptr, &out.pass) == VK_SUCCESS);
    const VkImageView views[2] = {targets_[0].view, out.view};
    VkFramebufferCreateInfo framebuffer_info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    framebuffer_info.renderPass = out.pass;
    framebuffer_info.attachmentCount = 2;
    framebuffer_info.pAttachments = views;
    framebuffer_info.width = framebuffer_info.height = extent;
    framebuffer_info.layers = 1;
    NEED(p_vkCreateFramebuffer(device, &framebuffer_info, nullptr, &out.framebuffer) ==
        VK_SUCCESS);
    return out;
}

static void destroy_depth_scene(depth_scene &item)
{
    p_vkDestroyFramebuffer(device, item.framebuffer, nullptr);
    p_vkDestroyRenderPass(device, item.pass, nullptr);
    p_vkDestroyImageView(device, item.view, nullptr);
    p_vkDestroyImage(device, item.image, nullptr);
    p_vkFreeMemory(device, item.memory, nullptr);
}

// A triangle whose depth rises from 0.2 at its left edge to 0.8 at its right
// one, behind the other vertex sets in the vertex buffer.
static constexpr uint32_t sloped_first = 64; // Vertex index.
static void write_sloped_triangle()
{
    void *data;
    NEED(p_vkMapMemory(device, vertex_memory, 0, VK_WHOLE_SIZE, 0, &data) == VK_SUCCESS);
    const float values[3][4] = {{-0.75f, -0.75f, 0.2f, 1}, {-0.75f, 0.75f, 0.2f, 1},
        {0.75f, -0.75f, 0.8f, 1}};
    std::memcpy(static_cast<unsigned char *>(data) + sloped_first * 16, values,
        sizeof(values));
    p_vkUnmapMemory(device, vertex_memory);
}

struct depth_probe {
    const char *name;
    uint32_t x, y;
    bool drawn;
};

static VkPipeline depth_pipeline(const depth_scene &scene, VkCompareOp compare,
    bool dynamic_bias, VkBool32 enable, float static_constant)
{
    VkPipelineDepthStencilStateCreateInfo depth{
        VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    depth.depthTestEnable = VK_TRUE;
    depth.depthCompareOp = compare;
    pipeline_state state;
    state.depth_stencil = &depth;
    state.depth_bias = enable;
    state.depth_bias_constant = static_constant;
    if (dynamic_bias) state.dynamic = {VK_DYNAMIC_STATE_DEPTH_BIAS};
    const VkRenderPass saved = pass;
    pass = scene.pass;
    const VkPipeline pipeline = need_pipeline(state);
    pass = saved;
    return pipeline;
}

// One D16 pass that clears the depth to "depth". A fragment of z passes when z
// plus its offset compares with that value. Each probe says whether the draw
// reached its texel; the color there is half the position, blue half the depth.
static void run_depth_case(const char *name, const depth_scene &scene, float depth,
    const std::function<void()> &record, const std::vector<depth_probe> &probes,
    bool sloped = false)
{
    current_case = name;
    const int before = failures;
    begin_recording();
    VkClearValue values[2]{};
    values[0] = clears[0];
    values[1].depthStencil.depth = depth;
    VkRenderPassBeginInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    info.renderPass = scene.pass;
    info.framebuffer = scene.framebuffer;
    info.renderArea = full_scissor;
    info.clearValueCount = 2;
    info.pClearValues = values;
    p_vkCmdBeginRenderPass(command, &info, VK_SUBPASS_CONTENTS_INLINE);
    record();
    p_vkCmdEndRenderPass(command);
    copy_targets(1);
    NEED(p_vkEndCommandBuffer(command) == VK_SUCCESS);
    submit_commands();
    for (const auto &probe : probes) {
        const unsigned char *actual = all_pixels + (probe.y * extent + probe.x) * 4;
        int want[4] = {255, 0, 255, 255}, tolerance = 0;
        if (probe.drawn) {
            const double x = (probe.x + 0.5) / extent * 2 - 1;
            const double y = (probe.y + 0.5) / extent * 2 - 1;
            const double z = sloped ? 0.2 + (x + 0.75) / 1.5 * 0.6 : 0.5;
            want[0] = x > 0 ? static_cast<int>(x * 127.5 + 0.5) : 0;
            want[1] = y > 0 ? static_cast<int>(y * 127.5 + 0.5) : 0;
            want[2] = static_cast<int>(z * 127.5 + 0.5);
            tolerance = 1;
        }
        bool matches = true;
        for (int c = 0; c < 4; ++c) matches &= std::abs(actual[c] - want[c]) <= tolerance;
        CHECK(matches);
        std::printf("%s %s %s (%u,%u) = %u %u %u %u want %d %d %d %d\n",
            matches ? "pixel" : "BADPIXEL", name, probe.name, probe.x, probe.y, actual[0],
            actual[1], actual[2], actual[3], want[0], want[1], want[2], want[3]);
    }
    ++cases_run;
    std::printf("case %s %s\n", name, failures == before ? "ok" : "FAILED");
}

static void depth_bias_cases()
{
    VkFormatProperties format{};
    p_vkGetPhysicalDeviceFormatProperties(physical, VK_FORMAT_D16_UNORM, &format);
    current_case = "depth-format";
    NEED(format.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT);
    write_sloped_triangle();
    depth_scene scene = make_depth_scene();
    const VkPipeline less = depth_pipeline(scene, VK_COMPARE_OP_LESS, true, VK_TRUE, 0);
    const VkPipeline greater = depth_pipeline(scene, VK_COMPARE_OP_GREATER, true, VK_TRUE, 0);
    // Static factors that would hide every fragment, ignored: they are dynamic.
    const VkPipeline stale = depth_pipeline(scene, VK_COMPARE_OP_LESS, true, VK_TRUE, 100000);
    const VkPipeline unbiased = depth_pipeline(scene, VK_COMPARE_OP_LESS, true, VK_FALSE, 0);
    // "a" (9,16) is in the left triangle, "b" (41,16) in the right one. Their
    // fragments have depth 0.5. One unit of a D16 offset is about 1/65536.
    const depth_probe a_on{"a", 9, 16, true}, a_off{"a", 9, 16, false},
        b_on{"b", 41, 16, true}, b_off{"b", 41, 16, false};
    auto biased = [](VkPipeline pipeline, float constant, float slope, vertex_run run) {
        bind(pipeline);
        vertices_at(at_pair);
        p_vkCmdSetDepthBias(command, constant, 0, slope);
        draw(run.count, run.first);
    };
    // The sign: only an offset towards the viewer passes LESS against 0.5.
    run_depth_case("bias-negative-passes-less", scene, 0.5f,
        [&] { biased(less, -200, 0, both_run); }, {a_on, b_on});
    run_depth_case("bias-positive-fails-less", scene, 0.5f,
        [&] { biased(less, 200, 0, both_run); }, {a_off, b_off});
    run_depth_case("bias-positive-passes-greater", scene, 0.5f,
        [&] { biased(greater, 200, 0, both_run); }, {a_on, b_on});
    run_depth_case("bias-negative-fails-greater", scene, 0.5f,
        [&] { biased(greater, -200, 0, both_run); }, {a_off, b_off});
    // The size: 0.504 is about 262 units behind the fragments, 0.499 about 65 in
    // front of them.
    run_depth_case("bias-small-passes", scene, 0.504f,
        [&] { biased(less, 40, 0, both_run); }, {a_on, b_on});
    run_depth_case("bias-large-fails", scene, 0.504f,
        [&] { biased(less, 1000, 0, both_run); }, {a_off, b_off});
    run_depth_case("bias-zero-fails", scene, 0.499f,
        [&] { biased(less, 0, 0, both_run); }, {a_off, b_off});
    run_depth_case("bias-short-fails", scene, 0.499f,
        [&] { biased(less, -20, 0, both_run); }, {a_off, b_off});
    run_depth_case("bias-long-passes", scene, 0.499f,
        [&] { biased(less, -200, 0, both_run); }, {a_on, b_on});
    // Each draw keeps the value set before it.
    run_depth_case("bias-per-draw-left", scene, 0.5f, [&] {
        biased(less, -200, 0, left_run);
        biased(less, 200, 0, right_run);
    }, {a_on, b_off});
    run_depth_case("bias-per-draw-right", scene, 0.5f, [&] {
        biased(less, 200, 0, left_run);
        biased(less, -200, 0, right_run);
    }, {a_off, b_on});
    run_depth_case("bias-last-setter-wins", scene, 0.5f, [&] {
        bind(less);
        vertices_at(at_pair);
        p_vkCmdSetDepthBias(command, 200, 0, 0);
        p_vkCmdSetDepthBias(command, -200, 0, 0);
        draw(6);
    }, {a_on, b_on});
    run_depth_case("bias-set-before-bind", scene, 0.5f, [&] {
        p_vkCmdSetDepthBias(command, -200, 0, 0);
        bind(less);
        vertices_at(at_pair);
        draw(6);
    }, {a_on, b_on});
    run_depth_case("bias-replaces-static", scene, 0.5f,
        [&] { biased(stale, -200, 0, both_run); }, {a_on, b_on});
    // depthBiasEnable is static and false: the values change nothing.
    run_depth_case("bias-disabled-ignores", scene, 0.499f,
        [&] { biased(unbiased, -200, 0, both_run); }, {a_off, b_off});
    // The slope factor. The sloped triangle's depth changes by 0.6 over 48
    // texels, so m = 0.0125. Against 0.5 the unbiased crossing is at x = 32. A
    // slope factor of -16 moves every depth by -0.2 and the crossing to x = 48;
    // +16 moves it to x = 16.
    const depth_probe at12_on{"x12", 12, 12, true}, at12_off{"x12", 12, 12, false},
        at24_on{"x24", 24, 12, true}, at24_off{"x24", 24, 12, false},
        at40_on{"x40", 40, 12, true}, at40_off{"x40", 40, 12, false},
        at52_off{"x52", 52, 9, false};
    auto sloped = [&](float slope) {
        bind(less);
        vertices_at(at_pair);
        p_vkCmdSetDepthBias(command, 0, 0, slope);
        draw(3, sloped_first);
    };
    run_depth_case("bias-slope-zero", scene, 0.5f, [&] { sloped(0); },
        {at12_on, at24_on, at40_off, at52_off}, true);
    run_depth_case("bias-slope-negative", scene, 0.5f, [&] { sloped(-16); },
        {at12_on, at24_on, at40_on, at52_off}, true);
    run_depth_case("bias-slope-positive", scene, 0.5f, [&] { sloped(16); },
        {at12_on, at24_off, at40_off, at52_off}, true);
    for (VkPipeline pipeline : {less, greater, stale, unbiased})
        p_vkDestroyPipeline(device, pipeline, nullptr);
    destroy_depth_scene(scene);
}
#endif

int main(int argc, char **argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
#ifdef OSVGPU_WDDM_FIXTURE
    (void)argv;
    if (argc != 1) return 2;
    create_instance(nullptr, nullptr);
#else
    if (argc < 2 || argc > 3) {
        std::printf("usage: %s <vulkan-1.dll> [<icd.dll>]\n", argv[0]);
        return 2;
    }
    bool input_case = false;
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
    input_case = argc == 3 && !std::strcmp(argv[2], "--input-attachment");
#endif
    create_instance(argv[1], argc == 3 && !input_case ? argv[2] : nullptr);
    VkPhysicalDeviceProperties properties;
    p_vkGetPhysicalDeviceProperties(physical, &properties);
    std::printf("device '%s' vendor=0x%04x device=0x%04x api=%u.%u driver=%u\n",
        properties.deviceName, properties.vendorID, properties.deviceID,
        VK_API_VERSION_MAJOR(properties.apiVersion),
        VK_API_VERSION_MINOR(properties.apiVersion), properties.driverVersion);
    NEED(properties.vendorID == 0x10de && properties.deviceID == 0x26b1);
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
    if (input_case) check_input_attachment_limits(properties.limits);
#endif
#endif
    NEED(make_device(false, -1) == VK_SUCCESS);
    load_device_functions();
#define LOAD(name) load_one(p_##name, #name);
    SUBPASS_FUNCTIONS(LOAD)
#undef LOAD
    create_resources();
#if defined(OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS) && !defined(OSVGPU_WDDM_FIXTURE)
    if (input_case) {
        create_targets(true);
        input_attachment_case();
        destroy_targets();
        destroy_resources();
        p_vkDestroyDevice(device, nullptr);
        p_vkDestroyInstance(instance, nullptr);
        std::printf("GROUP input-attachment %s checks=%d failures=%d\n",
            failures ? "FAIL" : "PASS", checks, failures);
        return failures ? 1 : 0;
    }
#endif
    create_targets();
    next_subpass_cases();
    const int subpass_checks = checks, subpass_failures = failures, subpass_run = cases_run;
    std::printf("GROUP next-subpass %s cases=%d checks=%d\n",
        subpass_failures ? "FAIL" : "PASS", subpass_run, subpass_checks);
#ifndef OSVGPU_WDDM_FIXTURE
    depth_bias_cases();
    std::printf("GROUP depth-bias %s cases=%d checks=%d\n",
        failures != subpass_failures ? "FAIL" : "PASS", cases_run - subpass_run,
        checks - subpass_checks);
#endif
    destroy_targets();
    destroy_resources();
    p_vkDestroyDevice(device, nullptr);
    p_vkDestroyInstance(instance, nullptr);
    std::printf("summary checks=%d failures=%d cases=%d\n", checks, failures, cases_run);
    return failures ? 1 : 0;
}
