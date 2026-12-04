// SPDX-License-Identifier: MIT
// vkCmdNextSubpass, vkCmdSetDepthBias and secondary command buffers inside a
// render pass on the WDDM graphics path. The harness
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

#define SUBPASS_FUNCTIONS(X) X(vkCmdNextSubpass) X(vkCmdClearAttachments) \
    X(vkCmdDrawIndirect)
#define DECLARE(name) static PFN_##name p_##name;
SUBPASS_FUNCTIONS(DECLARE)
#undef DECLARE

static constexpr uint32_t image_bytes = extent * extent * 4;
static constexpr unsigned max_targets = 3;

struct target {
    VkImage image;
    VkImageView view;
    VkDeviceMemory memory;
    uint32_t layer;
};
static target targets_[5];
static VkBuffer all_readback;
static VkDeviceMemory all_readback_memory;
static const unsigned char *all_pixels;
typedef std::vector<unsigned char> picture;

static void create_targets(uint32_t inputs = 0, bool layered_input = false)
{
    const uint32_t count = std::max(max_targets, inputs + 1);
    for (uint32_t i = 0; i < count; ++i) {
        auto &item = targets_[i];
        VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        info.imageType = VK_IMAGE_TYPE_2D;
        info.format = VK_FORMAT_R8G8B8A8_UNORM;
        info.extent = {extent, extent, 1};
        info.mipLevels = info.arrayLayers = 1;
        if (layered_input) {
            item.layer = &item == &targets_[0] ? 2 : 4;
            info.arrayLayers = 6;
        }
        info.samples = VK_SAMPLE_COUNT_1_BIT;
        info.tiling = VK_IMAGE_TILING_LINEAR;
        info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        if (i < inputs)
            info.usage |= VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
        if ((info.usage & VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT) || layered_input) {
            const auto query = reinterpret_cast<PFN_vkGetPhysicalDeviceImageFormatProperties>(
                gipa(instance, "vkGetPhysicalDeviceImageFormatProperties"));
            VkImageFormatProperties limits{};
            NEED(query && query(physical, info.format, info.imageType, info.tiling,
                info.usage, info.flags, &limits) == VK_SUCCESS);
            NEED(limits.maxArrayLayers >= info.arrayLayers &&
                limits.maxExtent.width >= extent && limits.maxExtent.height >= extent &&
                limits.maxExtent.depth >= info.extent.depth &&
                limits.maxMipLevels >= info.mipLevels && (limits.sampleCounts & info.samples) &&
                limits.maxResourceSize >= static_cast<VkDeviceSize>(image_bytes) * info.arrayLayers);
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
        view_info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, item.layer, 1};
        NEED(p_vkCreateImageView(device, &view_info, nullptr, &item.view) == VK_SUCCESS);
    }
    all_readback = make_buffer(count * image_bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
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
    const std::vector<attachment_use> &uses, VkPipelineLayout input_layout = VK_NULL_HANDLE,
    uint32_t input_count = 1, bool maintenance2 = false)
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
            if (before && (after || (input_layout && a < input_count && i < subpass_count - 1)))
                preserves[i].push_back(a);
        }
        subpasses[i].preserveAttachmentCount = static_cast<uint32_t>(preserves[i].size());
        subpasses[i].pPreserveAttachments = preserves[i].data();
    }
    std::vector<VkAttachmentReference> inputs;
    if (input_layout) {
        NEED(subpass_count == input_count + 1 && count == subpass_count);
        for (uint32_t i = 0; i < input_count; ++i)
            inputs.push_back({i, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL});
        subpasses.back().inputAttachmentCount = input_count;
        subpasses.back().pInputAttachments = inputs.data();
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
        dependencies.back().srcStageMask |= VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        dependencies.back().srcAccessMask |= VK_ACCESS_INPUT_ATTACHMENT_READ_BIT;
        for (uint32_t i = 0; i < input_count; ++i)
            dependencies.push_back({i, subpass_count - 1,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_INPUT_ATTACHMENT_READ_BIT,
                VK_DEPENDENCY_BY_REGION_BIT});
    }
    // A LOAD reads what an earlier pass wrote and moved out of the attachment
    // layout: its first subpass waits for that write and chains behind the
    // earlier pass's dependency to the transfer stage.
    for (uint32_t a = 0; a < count; ++a) {
        if (uses[a].load != VK_ATTACHMENT_LOAD_OP_LOAD) continue;
        for (uint32_t s = 0; s < subpass_count; ++s)
            if (colors[s] == a) {
                dependencies.push_back({VK_SUBPASS_EXTERNAL, s,
                    VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                        VK_PIPELINE_STAGE_TRANSFER_BIT,
                    VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                    VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                    VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                        VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0});
                break;
            }
    }
    VkRenderPassCreateInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    std::vector<VkInputAttachmentAspectReference> aspects;
    VkRenderPassInputAttachmentAspectCreateInfo aspect_info{
        VK_STRUCTURE_TYPE_RENDER_PASS_INPUT_ATTACHMENT_ASPECT_CREATE_INFO};
    if (maintenance2) {
        for (uint32_t slot = 0; slot < input_count; ++slot)
            aspects.push_back({subpass_count - 1, slot, VK_IMAGE_ASPECT_COLOR_BIT});
        aspect_info.aspectReferenceCount = input_count;
        aspect_info.pAspectReferences = aspects.data();
        info.pNext = &aspect_info;
    }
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
        if (input_layout && i == subpass_count - 1) {
            layout = input_layout;
            fragment_shader = load_shader(input_count == 4 ? "four-input-fragment.spv" : "input-attachment-fragment.spv");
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

static void begin_pass(VkRenderPass pass_handle, VkFramebuffer target_framebuffer,
    uint32_t clear_count, const VkClearValue *values, const VkRect2D &area,
    VkSubpassContents contents)
{
    VkRenderPassBeginInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    info.renderPass = pass_handle;
    info.framebuffer = target_framebuffer;
    info.renderArea = area;
    info.clearValueCount = clear_count;
    info.pClearValues = values;
    p_vkCmdBeginRenderPass(command, &info, contents);
}

static void begin_multi(const multi_pass &item, const VkClearValue *values,
    VkSubpassContents contents = VK_SUBPASS_CONTENTS_INLINE)
{
    begin_pass(item.pass, item.framebuffer, item.attachments, values, full_scissor,
        contents);
}

static void next_subpass(VkSubpassContents contents = VK_SUBPASS_CONTENTS_INLINE)
{ p_vkCmdNextSubpass(command, contents); }

static void copy_targets(uint32_t count)
{
    if (fixture_build) return;
    for (uint32_t i = 0; i < count; ++i) {
        VkBufferImageCopy region{};
        region.bufferOffset = i * image_bytes;
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, targets_[i].layer, 1};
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
    const VkClearColorValue *clear_color = nullptr, bool clear_first = false)
{
    begin_recording();
    VkRenderPassBeginInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    info.renderPass = pass;
    info.framebuffer = framebuffer;
    info.renderArea = full_scissor;
    info.clearValueCount = 1;
    info.pClearValues = &clear;
    p_vkCmdBeginRenderPass(command, &info, VK_SUBPASS_CONTENTS_INLINE);
    auto clear_now = [&] {
        VkClearAttachment attachment{VK_IMAGE_ASPECT_COLOR_BIT, 0, {}};
        attachment.clearValue.color = *clear_color;
        p_vkCmdClearAttachments(command, 1, &attachment, 1, clear_rect);
    };
    if (clear_rect && clear_first) clear_now();
    bind(pipeline);
    vertices_at(at_pair);
    for (const auto &run : runs) draw(run.count, run.first);
    if (clear_rect && !clear_first) clear_now();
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
    VkSubpassContents first = VK_SUBPASS_CONTENTS_INLINE;
    const VkClearValue *clear_values = clears;
};

static void run_subpass_case(const subpass_case &item)
{
    current_case = item.name;
    const int before = failures;
    begin_recording();
    begin_multi(*item.passes, item.clear_values, item.first);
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
    NEED(limits.maxPerStageDescriptorInputAttachments >= 4);
    NEED(limits.maxDescriptorSetInputAttachments >= 4);
    NEED(limits.maxBoundDescriptorSets >= 1 && limits.maxPerStageResources >= 5);
    NEED(limits.maxColorAttachments >= 1 && limits.maxFragmentOutputAttachments >= 1);
    NEED(limits.maxFramebufferWidth >= extent && limits.maxFramebufferHeight >= extent);
    NEED(limits.maxFramebufferLayers >= 1 && (limits.framebufferColorSampleCounts & VK_SAMPLE_COUNT_1_BIT));
    NEED(limits.maxViewports >= 1 && limits.maxViewportDimensions[0] >= extent &&
        limits.maxViewportDimensions[1] >= extent && limits.viewportBoundsRange[0] <= 0 &&
        limits.viewportBoundsRange[1] >= extent);
    NEED(limits.maxVertexInputBindings >= 1 && limits.maxVertexInputAttributes >= 1 &&
        limits.maxVertexInputBindingStride >= pipeline_state{}.stride);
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
    refused("refused-next-contents-value", [&] {
        begin_multi(writing, clears);
        next_subpass(static_cast<VkSubpassContents>(2));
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

// ------------------------------------------- secondary buffers in a pass ------
// Records a new secondary that continues "pass_handle". The harness helpers
// write to "command", which names the secondary while "record" runs. The pool
// frees it. With "ended" the caller judges vkEndCommandBuffer.
static VkCommandBuffer continue_pass(VkRenderPass pass_handle, uint32_t subpass,
    VkFramebuffer inherited, const std::function<void()> &record,
    VkCommandBufferUsageFlags usage = 0, VkResult *ended = nullptr,
    bool continues = true)
{
    VkCommandBufferAllocateInfo allocate_info{
        VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocate_info.commandPool = pool;
    allocate_info.level = VK_COMMAND_BUFFER_LEVEL_SECONDARY;
    allocate_info.commandBufferCount = 1;
    VkCommandBuffer out = VK_NULL_HANDLE;
    NEED(p_vkAllocateCommandBuffers(device, &allocate_info, &out) == VK_SUCCESS);
    VkCommandBufferInheritanceInfo inherit{
        VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO};
    inherit.renderPass = pass_handle;
    inherit.subpass = subpass;
    inherit.framebuffer = inherited;
    VkCommandBufferBeginInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    info.flags = usage |
        (continues ? VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT : 0);
    info.pInheritanceInfo = &inherit;
    NEED(p_vkBeginCommandBuffer(out, &info) == VK_SUCCESS);
    const VkCommandBuffer primary = command;
    command = out;
    record();
    command = primary;
    const VkResult result = p_vkEndCommandBuffer(out);
    if (ended) *ended = result;
    else NEED(result == VK_SUCCESS);
    return out;
}

static void execute(const std::vector<VkCommandBuffer> &list)
{ p_vkCmdExecuteCommands(command, static_cast<uint32_t>(list.size()), list.data()); }

#if defined(OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS) && !defined(OSVGPU_WDDM_FIXTURE)
static void input_attachment_case(bool secondary, uint32_t input_count, bool maintenance2)
{
    current_case = "input-attachment";
    VkDescriptorSetLayoutBinding bindings[4]{};
    for (uint32_t i = 0; i < input_count; ++i)
        bindings[i] = {input_count - 1 - i, VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT,
            1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    const VkDescriptorSetLayoutCreateInfo set_info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        nullptr, 0, input_count, bindings};
    VkDescriptorSetLayout set_layout{};
    NEED(p_vkCreateDescriptorSetLayout(device, &set_info, nullptr, &set_layout) == VK_SUCCESS);
    const VkPipelineLayoutCreateInfo layout_info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        nullptr, 0, 1, &set_layout, 0, nullptr};
    VkPipelineLayout input_layout{};
    NEED(p_vkCreatePipelineLayout(device, &layout_info, nullptr, &input_layout) == VK_SUCCESS);
    const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, input_count};
    const VkDescriptorPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        nullptr, 0, 1, 1, &size};
    VkDescriptorPool pool{};
    NEED(p_vkCreateDescriptorPool(device, &pool_info, nullptr, &pool) == VK_SUCCESS);
    const VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        nullptr, pool, 1, &set_layout};
    VkDescriptorSet set{};
    NEED(p_vkAllocateDescriptorSets(device, &allocate, &set) == VK_SUCCESS);
    VkDescriptorImageInfo sources[4]{};
    VkImageView restricted_views[4]{};
    VkWriteDescriptorSet writes[4]{};
    for (uint32_t i = 0; i < input_count; ++i) {
        VkImageView view = targets_[i].view;
        if (maintenance2) {
            const VkImageViewUsageCreateInfo usage{VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO,
                nullptr, VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT};
            VkImageViewCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, &usage};
            info.image = targets_[i].image;
            info.viewType = VK_IMAGE_VIEW_TYPE_2D;
            info.format = VK_FORMAT_R8G8B8A8_UNORM;
            info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, targets_[i].layer, 1};
            NEED(p_vkCreateImageView(device, &info, nullptr, &restricted_views[i]) == VK_SUCCESS);
            view = restricted_views[i];
        }
        sources[i] = {VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        writes[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set,
            bindings[i].binding, 0, 1, VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, &sources[i], nullptr, nullptr};
    }
    p_vkUpdateDescriptorSets(device, input_count, writes, 0, nullptr);

    const VkPipeline plain = need_pipeline(pipeline_state{});
    const VkClearValue four_clears[] = {clear_of(0.2f, 0, 0), clear_of(0.4f, 0, 0),
        clear_of(0.6f, 0, 0), clear_of(0.8f, 0, 0), clear_of(0, 1, 1)};
    const VkClearValue *values = input_count == 4 ? four_clears : clears;
    std::vector<picture> pictures;
    std::vector<uint32_t> colors;
    for (uint32_t i = 0; i < input_count; ++i) {
        pictures.push_back(reference(values[i], {left_run}, plain));
        colors.push_back(i);
    }
    colors.push_back(input_count);
    const auto backdrop = reference(values[input_count], {}, plain);
    const auto covered = reference(values[input_count], {both_run}, plain);
    auto expected = backdrop;
    for (uint32_t i = 0; i < image_bytes; i += 4) {
        if (!std::memcmp(covered.data() + i, backdrop.data() + i, 4)) continue;
        if (input_count == 4)
            for (uint32_t slot = 0; slot < input_count; ++slot)
                expected[i + slot] = pictures[slot][i];
        else
            std::memcpy(expected.data() + i, pictures[0].data() + i, 4);
    }
    NEED(expected != backdrop && expected != pictures[0]);
    if (input_count == 4) {
        const auto *sample = expected.data() + (16 * extent + 41) * 4;
        NEED(sample[0] == 51 && sample[1] == 102 && sample[2] == 153 && sample[3] == 204);
    } else {
        NEED(texel_is(expected, 41, 16, 255, 0, 255));
    }
    pictures.push_back(expected);
    auto passes = make_multi_pass(colors, input_count + 1,
        std::vector<attachment_use>(input_count + 1), input_layout, input_count, maintenance2);
    run_subpass_case({input_count == 4 ? "four-input-attachments" : "input-attachment-previous-color", &passes,
        [&](const multi_pass &item) {
            for (uint32_t i = 0; i < input_count; ++i) {
                if (i) next_subpass();
                subpass_draw(item, i, left_run);
            }
            const auto draw_input = [&] {
                p_vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_GRAPHICS,
                    input_layout, 0, 1, &set, 0, nullptr);
                subpass_draw(item, input_count, both_run);
            };
            if (secondary) {
                next_subpass(VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS);
                execute({continue_pass(item.pass, input_count, item.framebuffer, draw_input)});
            } else {
                next_subpass();
                draw_input();
            }
        }, pictures, {}, 1, VK_SUBPASS_CONTENTS_INLINE, values});
    destroy_multi_pass(passes);
    p_vkDestroyPipeline(device, plain, nullptr);
    p_vkDestroyDescriptorPool(device, pool, nullptr);
    for (auto view : restricted_views)
        if (view) p_vkDestroyImageView(device, view, nullptr);
    p_vkDestroyPipelineLayout(device, input_layout, nullptr);
    p_vkDestroyDescriptorSetLayout(device, set_layout, nullptr);
}
static void four_color_case()
{
    current_case = "four-color-attachments";
    constexpr uint32_t count = 4;
    multi_pass item{};
    item.colors = {0};
    item.attachments = count;
    VkAttachmentDescription descriptions[count]{};
    VkAttachmentReference references[count]{};
    VkImageView views[count]{};
    for (uint32_t i = 0; i < count; ++i) {
        descriptions[i] = {0, VK_FORMAT_R8G8B8A8_UNORM, VK_SAMPLE_COUNT_1_BIT,
            VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE,
            VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE,
            VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL};
        references[i] = {i, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        views[i] = targets_[i].view;
    }
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = count;
    subpass.pColorAttachments = references;
    const auto dependency = readback_dependency(0);
    const VkRenderPassCreateInfo pass_info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, nullptr,
        0, count, descriptions, 1, &subpass, 1, &dependency};
    NEED(p_vkCreateRenderPass(device, &pass_info, nullptr, &item.pass) == VK_SUCCESS);
    const VkFramebufferCreateInfo framebuffer_info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
        nullptr, 0, item.pass, count, views, extent, extent, 1};
    NEED(p_vkCreateFramebuffer(device, &framebuffer_info, nullptr, &item.framebuffer) == VK_SUCCESS);

    const auto saved_pass = pass;
    const auto saved_fragment = fragment_shader;
    pass = item.pass;
    fragment_shader = load_shader("four-color-fragment.spv");
    pipeline_state state{};
    state.color_attachments = count;
    item.pipelines.push_back(need_pipeline(state));
    p_vkDestroyShaderModule(device, fragment_shader, nullptr);
    fragment_shader = saved_fragment;
    pass = saved_pass;

    const VkClearValue background = clear_of(0, 0, 0);
    const VkClearValue values[count] = {background, background, background, background};
    const unsigned char colors[count][4] = {
        {255, 0, 0, 255}, {0, 255, 0, 255}, {0, 0, 255, 255}, {255, 255, 0, 255}};
    const auto plain = need_pipeline(pipeline_state{});
    const auto coverage = reference(background, {left_run}, plain);
    const auto empty = reference(background, {}, plain);
    NEED(coverage != empty);
    std::vector<picture> expected(count, empty);
    for (uint32_t i = 0; i < image_bytes; i += 4)
        if (std::memcmp(coverage.data() + i, empty.data() + i, 4))
            for (uint32_t a = 0; a < count; ++a)
                std::memcpy(expected[a].data() + i, colors[a], 4);
    run_subpass_case({"four-color-attachments", &item,
        [](const multi_pass &targets) { subpass_draw(targets, 0, left_run); },
        expected, {}, 1, VK_SUBPASS_CONTENTS_INLINE, values});
    p_vkDestroyPipeline(device, plain, nullptr);
    destroy_multi_pass(item);
}

#endif

// A secondary that draws "run" in subpass "subpass" of "item".
static VkCommandBuffer secondary_draw(const multi_pass &item, uint32_t subpass,
    vertex_run run, bool named_framebuffer, VkCommandBufferUsageFlags usage = 0)
{
    return continue_pass(item.pass, subpass,
        named_framebuffer ? item.framebuffer : VK_NULL_HANDLE,
        [&] { subpass_draw(item, subpass, run); }, usage);
}

// A whole recording with its own render passes: record, submit, check packets
// and compare the first want.size() targets.
static void run_recorded(const char *name, const std::function<void()> &record,
    const std::vector<picture> &want, const packet_list &packets, int submissions = 1)
{
    current_case = name;
    const int before = failures;
    begin_recording();
    record();
    copy_targets(static_cast<uint32_t>(want.size()));
    NEED(p_vkEndCommandBuffer(command) == VK_SUCCESS);
    for (int i = 0; i < submissions; ++i) {
#ifdef OSVGPU_WDDM_FIXTURE
        fake::targets.clear();
#endif
        submit_commands();
        check_targets(packets);
        if (!fixture_build)
            for (uint32_t a = 0; a < want.size(); ++a) check_picture(name, a, want[a]);
    }
    ++cases_run;
    std::printf("case %s %s\n", name, failures == before ? "ok" : "FAILED");
}

static void secondary_cases()
{
    const VkPipeline plain = need_pipeline(pipeline_state{});
    picture left[max_targets], right[max_targets], both[max_targets], empty[max_targets];
    for (uint32_t a = 0; a < max_targets; ++a) {
        left[a] = reference(clears[a], {left_run}, plain);
        right[a] = reference(clears[a], {right_run}, plain);
        both[a] = reference(clears[a], {both_run}, plain);
        empty[a] = reference(clears[a], {}, plain);
    }
    const std::vector<attachment_use> cleared(max_targets);
    multi_pass three = make_multi_pass({0, 1, 2}, 3, cleared);
    multi_pass writing = make_multi_pass({0, 1}, 2, cleared);
    const VkSubpassContents buffers = VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS;
    const packet_list three_packets{{0, 0}, {0, 3}, {1, 0}, {1, 3}, {2, 0}, {2, 6}};

    // One secondary per subpass, with and without the framebuffer named.
    subpass_case every{"secondary-three-targets", &three, [](const multi_pass &item) {
            execute({secondary_draw(item, 0, left_run, true)});
            next_subpass(VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS);
            execute({secondary_draw(item, 1, right_run, false)});
            next_subpass(VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS);
            execute({secondary_draw(item, 2, both_run, true)});
        }, {left[0], right[1], both[2]}, three_packets, 2, buffers};
    run_subpass_case(every);

    // Inline and secondary subpasses in one pass, both ways round. The inline
    // draws bind again after vkCmdExecuteCommands.
    run_subpass_case({"secondary-inline-secondary-inline", &three,
        [](const multi_pass &item) {
            subpass_draw(item, 0, left_run);
            next_subpass(VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS);
            execute({secondary_draw(item, 1, right_run, false)});
            next_subpass();
            subpass_draw(item, 2, both_run);
        }, {left[0], right[1], both[2]}, three_packets});
    subpass_case outer{"secondary-secondary-inline-secondary", &three,
        [](const multi_pass &item) {
            execute({secondary_draw(item, 0, left_run, false)});
            next_subpass();
            subpass_draw(item, 1, right_run);
            next_subpass(VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS);
            execute({secondary_draw(item, 2, both_run, true)});
        }, {left[0], right[1], both[2]}, three_packets, 1, buffers};
    run_subpass_case(outer);

    // A subpass of secondary contents that executes nothing.
    subpass_case nothing{"secondary-empty-subpass", &writing, [](const multi_pass &item) {
            execute({secondary_draw(item, 0, left_run, false)});
            next_subpass(VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS);
        }, {left[0], empty[1]}, {{0, 0}, {0, 3}, {1, 0}}, 1, buffers};
    run_subpass_case(nothing);

    // Two secondaries of one subpass run in the order given, in one call or two:
    // a draw and an attachment clear over part of it.
    // The rectangle holds "a" (9,16), outside the right triangle, and "b" (41,16),
    // inside it.
    const VkClearRect rect{{{4, 8}, {48, 16}}, 0, 1};
    VkClearColorValue grey{};
    grey.float32[0] = grey.float32[1] = grey.float32[2] = 0.2f;
    grey.float32[3] = 1;
    const picture draw_then_clear =
        reference(clears[1], {right_run}, plain, &rect, &grey);
    const picture clear_then_draw =
        reference(clears[1], {right_run}, plain, &rect, &grey, true);
    if (!fixture_build) {
        current_case = "references";
        // Cleared last, both texels are grey. Cleared first, only "a" stays
        // grey: the draw covers "b".
        CHECK(texel_is(draw_then_clear, 9, 16, 51, 51, 51) &&
            texel_is(draw_then_clear, 41, 16, 51, 51, 51));
        CHECK(texel_is(clear_then_draw, 9, 16, 51, 51, 51) &&
            !texel_is(clear_then_draw, 41, 16, 51, 51, 51));
        CHECK(draw_then_clear != clear_then_draw && draw_then_clear != right[1] &&
            clear_then_draw != right[1]);
    }
    auto clearer = [&](const multi_pass &item, uint32_t subpass) {
        return continue_pass(item.pass, subpass, VK_NULL_HANDLE, [&] {
            VkClearAttachment attachment{VK_IMAGE_ASPECT_COLOR_BIT, 0, {}};
            attachment.clearValue.color = grey;
            p_vkCmdClearAttachments(command, 1, &attachment, 1, &rect);
        });
    };
    run_subpass_case({"secondary-order-draw-clear", &writing, [&](const multi_pass &item) {
            subpass_draw(item, 0, left_run);
            next_subpass(VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS);
            execute({secondary_draw(item, 1, right_run, false), clearer(item, 1)});
        }, {left[0], draw_then_clear}, {{0, 0}, {0, 3}, {1, 0}, {1, 3}, {1, 0}}});
    run_subpass_case({"secondary-order-clear-draw", &writing, [&](const multi_pass &item) {
            subpass_draw(item, 0, left_run);
            next_subpass(VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS);
            const VkCommandBuffer first = clearer(item, 1);
            const VkCommandBuffer second = secondary_draw(item, 1, right_run, true);
            execute({first});
            execute({second});
        }, {left[0], clear_then_draw}, {{0, 0}, {0, 3}, {1, 0}, {1, 0}, {1, 3}}});

    // One recording with a null framebuffer, executed in two framebuffers.
    multi_pass one = make_multi_pass({0}, 1, std::vector<attachment_use>(1));
    VkFramebufferCreateInfo second_info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    second_info.renderPass = one.pass;
    second_info.attachmentCount = 1;
    second_info.pAttachments = &targets_[1].view;
    second_info.width = second_info.height = extent;
    second_info.layers = 1;
    VkFramebuffer second_framebuffer = VK_NULL_HANDLE;
    NEED(p_vkCreateFramebuffer(device, &second_info, nullptr, &second_framebuffer) ==
        VK_SUCCESS);
    const VkCommandBuffer shared_draw = secondary_draw(one, 0, both_run, false,
        VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT);
    run_recorded("secondary-two-framebuffers", [&] {
            begin_pass(one.pass, one.framebuffer, 1, &clears[0], full_scissor, buffers);
            execute({shared_draw});
            p_vkCmdEndRenderPass(command);
            begin_pass(one.pass, second_framebuffer, 1, &clears[1], full_scissor, buffers);
            execute({shared_draw});
            p_vkCmdEndRenderPass(command);
        }, {both[0], both[1]}, {{0, 0}, {0, 6}, {1, 0}, {1, 6}}, 2);

    // The primary's render area clips what a secondary draws. A first pass
    // clears the whole image; a LOAD pass with a small area then draws.
    std::vector<attachment_use> keep(1);
    keep[0] = {VK_ATTACHMENT_LOAD_OP_LOAD, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL};
    multi_pass loading = make_multi_pass({0}, 1, keep);
    const VkRect2D small{{6, 10}, {30, 17}};
    auto clipped = [&](VkSubpassContents contents) {
        begin_multi(one, clears);
        p_vkCmdEndRenderPass(command);
        begin_pass(loading.pass, loading.framebuffer, 0, nullptr, small, contents);
        if (contents == VK_SUBPASS_CONTENTS_INLINE) subpass_draw(loading, 0, both_run);
        else execute({secondary_draw(loading, 0, both_run, false)});
        p_vkCmdEndRenderPass(command);
    };
    const packet_list clip_packets{{0, 0}, {0, 6}};
    picture inline_clip(image_bytes);
    if (!fixture_build) {
        // The inline pass again, with its image read back as the reference.
        begin_recording();
        clipped(VK_SUBPASS_CONTENTS_INLINE);
        copy_targets(1);
        NEED(p_vkEndCommandBuffer(command) == VK_SUCCESS);
        submit_commands();
        inline_clip.assign(all_pixels, all_pixels + image_bytes);
        current_case = "references";
        uint32_t outside_changed = 0, inside_changed = 0;
        for (uint32_t y = 0; y < extent; ++y)
            for (uint32_t x = 0; x < extent; ++x) {
                const bool inside = x >= 6 && x < 36 && y >= 10 && y < 27;
                const bool changed = std::memcmp(&inline_clip[(y * extent + x) * 4],
                    &empty[0][(y * extent + x) * 4], 4) != 0;
                (inside ? inside_changed : outside_changed) += changed;
            }
        CHECK(!outside_changed && inside_changed && inline_clip != both[0]);
        std::printf("render area: %u texels changed inside, %u outside\n", inside_changed,
            outside_changed);
    }
    run_recorded("secondary-area-clips", [&] { clipped(buffers); }, {inline_clip},
        clip_packets);

    // vkCmdDrawIndirect in a secondary: execution reads the parameters.
    VkDeviceMemory arguments_memory = VK_NULL_HANDLE;
    const VkBuffer arguments = make_buffer(sizeof(VkDrawIndirectCommand),
        VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT, arguments_memory);
    {
        void *data;
        NEED(p_vkMapMemory(device, arguments_memory, 0, VK_WHOLE_SIZE, 0, &data) ==
            VK_SUCCESS);
        const VkDrawIndirectCommand values{3, 1, 3, 0}; // The right triangle.
        std::memcpy(data, &values, sizeof(values));
        p_vkUnmapMemory(device, arguments_memory);
    }
    run_recorded("secondary-indirect-draw", [&] {
            const VkCommandBuffer indirect = continue_pass(one.pass, 0, VK_NULL_HANDLE, [&] {
                bind(one.pipelines[0]);
                vertices_at(at_pair);
                p_vkCmdDrawIndirect(command, arguments, 0, 1,
                    sizeof(VkDrawIndirectCommand));
            });
            begin_pass(one.pass, one.framebuffer, 1, &clears[0], full_scissor, buffers);
            execute({indirect});
            p_vkCmdEndRenderPass(command);
        }, {right[0]}, {{0, 0}, {0, 3}});

#ifdef OSVGPU_WDDM_FIXTURE
    auto refused = [&](const char *name, const std::function<void()> &record) {
        current_case = name;
        const int before = failures;
        begin_recording();
        record();
        CHECK(p_vkEndCommandBuffer(command) != VK_SUCCESS);
        ++cases_run;
        std::printf("case %s %s\n", name, failures == before ? "ok" : "FAILED");
    };
    // Two subpasses of "writing", with "body" in the first.
    auto in_writing = [&](VkSubpassContents contents, const std::function<void()> &body) {
        begin_multi(writing, clears, contents);
        body();
        next_subpass();
        p_vkCmdEndRenderPass(command);
    };
    const VkCommandBuffer fits = secondary_draw(writing, 0, left_run, true);
    // The valid form of the refusals below.
    {
        begin_recording();
        in_writing(buffers, [&] { execute({fits}); });
        current_case = "secondary-refusal-baseline";
        CHECK(p_vkEndCommandBuffer(command) == VK_SUCCESS);
        ++cases_run;
    }
    refused("refused-continue-outside-pass", [&] { execute({fits}); });
    refused("refused-execute-in-inline-subpass", [&] {
        in_writing(VK_SUBPASS_CONTENTS_INLINE, [&] { execute({fits}); });
    });
    const VkCommandBuffer plain_secondary = continue_pass(VK_NULL_HANDLE, 0,
        VK_NULL_HANDLE, [] {}, 0, nullptr, false);
    refused("refused-plain-secondary-in-pass", [&] {
        in_writing(buffers, [&] { execute({plain_secondary}); });
    });
    refused("refused-inline-draw-in-secondary-subpass", [&] {
        in_writing(buffers, [&] { subpass_draw(writing, 0, left_run); });
    });
    refused("refused-inline-clear-in-secondary-subpass", [&] {
        in_writing(buffers, [&] {
            VkClearAttachment attachment{VK_IMAGE_ASPECT_COLOR_BIT, 0, {}};
            p_vkCmdClearAttachments(command, 1, &attachment, 1, &rect);
        });
    });
    const VkCommandBuffer later = secondary_draw(writing, 1, left_run, false);
    refused("refused-secondary-of-other-subpass", [&] {
        in_writing(buffers, [&] { execute({later}); });
    });
    const VkCommandBuffer foreign = secondary_draw(three, 0, left_run, false);
    refused("refused-secondary-of-other-pass", [&] {
        in_writing(buffers, [&] { execute({foreign}); });
    });
    // A framebuffer that fits the pass but is not the one in use.
    multi_pass twin = make_multi_pass({0, 1}, 2, cleared);
    const VkCommandBuffer other_framebuffer = continue_pass(writing.pass, 0,
        twin.framebuffer, [&] { subpass_draw(writing, 0, left_run); });
    refused("refused-other-framebuffer", [&] {
        in_writing(buffers, [&] { execute({other_framebuffer}); });
    });
    const VkCommandBuffer wide_clear = continue_pass(one.pass, 0, VK_NULL_HANDLE, [&] {
        VkClearAttachment attachment{VK_IMAGE_ASPECT_COLOR_BIT, 0, {}};
        const VkClearRect whole{full_scissor, 0, 1};
        p_vkCmdClearAttachments(command, 1, &attachment, 1, &whole);
    });
    refused("refused-clear-outside-render-area", [&] {
        begin_pass(one.pass, one.framebuffer, 1, &clears[0], small, buffers);
        execute({wide_clear});
        p_vkCmdEndRenderPass(command);
    });
    // Secondaries that may not end: each records something a continuation
    // cannot hold.
    auto unendable = [&](const char *name, const std::function<void()> &record) {
        current_case = name;
        const int before = failures;
        VkResult ended = VK_SUCCESS;
        continue_pass(writing.pass, 0, VK_NULL_HANDLE, record, 0, &ended);
        CHECK(ended != VK_SUCCESS);
        ++cases_run;
        std::printf("case %s %s\n", name, failures == before ? "ok" : "FAILED");
    };
    unendable("refused-next-in-secondary", [] { next_subpass(); });
    unendable("refused-end-pass-in-secondary", [] { p_vkCmdEndRenderPass(command); });
    unendable("refused-begin-pass-in-secondary", [&] { begin_multi(writing, clears); });
    unendable("refused-barrier-in-secondary", [] {
        p_vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 0, nullptr);
    });
    // vkBeginCommandBuffer refuses a subpass the pass does not have.
    {
        current_case = "refused-inherited-subpass-range";
        VkCommandBufferInheritanceInfo inherit{
            VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO};
        inherit.renderPass = writing.pass;
        inherit.subpass = 2;
        VkCommandBufferBeginInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        info.flags = VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT;
        info.pInheritanceInfo = &inherit;
        CHECK(p_vkBeginCommandBuffer(secondary, &info) != VK_SUCCESS);
        ++cases_run;
    }
    destroy_multi_pass(twin);
#endif
    p_vkDestroyBuffer(device, arguments, nullptr);
    p_vkFreeMemory(device, arguments_memory, nullptr);
    p_vkDestroyFramebuffer(device, second_framebuffer, nullptr);
    for (multi_pass *item : {&three, &writing, &one, &loading}) destroy_multi_pass(*item);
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

// How run_depth_case records its draws.
enum class depth_contents { inline_pass, secondary_named, secondary_unnamed };

// One D16 pass that clears the depth to "depth". A fragment of z passes when z
// plus its offset compares with that value. Each probe says whether the draw
// reached its texel; the color there is half the position, blue half the depth.
static void run_depth_case(const char *name, const depth_scene &scene, float depth,
    const std::function<void()> &record, const std::vector<depth_probe> &probes,
    bool sloped = false, depth_contents how = depth_contents::inline_pass)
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
    if (how == depth_contents::inline_pass) {
        p_vkCmdBeginRenderPass(command, &info, VK_SUBPASS_CONTENTS_INLINE);
        record();
    } else {
        const VkCommandBuffer inside = continue_pass(scene.pass, 0,
            how == depth_contents::secondary_named ? scene.framebuffer : VK_NULL_HANDLE,
            record);
        p_vkCmdBeginRenderPass(command, &info,
            VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS);
        execute({inside});
    }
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
    // The same depth test through a secondary: it inherits the depth
    // attachment, with and without the framebuffer named. The bias recorded in
    // the secondary decides which fragments pass.
    run_depth_case("secondary-depth-passes", scene, 0.5f,
        [&] { biased(less, -200, 0, both_run); }, {a_on, b_on}, false,
        depth_contents::secondary_named);
    run_depth_case("secondary-depth-fails", scene, 0.5f,
        [&] { biased(less, 200, 0, both_run); }, {a_off, b_off}, false,
        depth_contents::secondary_unnamed);
    // A depth clear in the secondary: depth 0 over the left half hides the draw
    // there only.
    run_depth_case("secondary-depth-clear-attachments", scene, 0.504f, [&] {
        VkClearAttachment attachment{VK_IMAGE_ASPECT_DEPTH_BIT, 0, {}};
        attachment.clearValue.depthStencil.depth = 0;
        const VkClearRect half{{{0, 0}, {extent / 2, extent}}, 0, 1};
        p_vkCmdClearAttachments(command, 1, &attachment, 1, &half);
        biased(less, 0, 0, both_run);
    }, {a_off, b_on}, false, depth_contents::secondary_unnamed);
    for (VkPipeline pipeline : {less, greater, stale, unbiased})
        p_vkDestroyPipeline(device, pipeline, nullptr);
    destroy_depth_scene(scene);
}
#endif

// One image the runner creates: the implementation must support this exact
// format, type, tiling and usage at the runner's size.
static void check_image_tuple(const char *name, VkFormat format, VkImageTiling tiling,
    VkImageUsageFlags usage)
{
    const auto query = reinterpret_cast<PFN_vkGetPhysicalDeviceImageFormatProperties>(
        gipa(instance, "vkGetPhysicalDeviceImageFormatProperties"));
    NEED(query);
    VkImageFormatProperties image_limits{};
    NEED(query(physical, format, VK_IMAGE_TYPE_2D, tiling, usage, 0, &image_limits) ==
        VK_SUCCESS);
    NEED(image_limits.maxExtent.width >= extent && image_limits.maxExtent.height >= extent &&
        image_limits.maxExtent.depth >= 1);
    NEED(image_limits.maxMipLevels >= 1 && image_limits.maxArrayLayers >= 1);
    NEED(image_limits.sampleCounts & VK_SAMPLE_COUNT_1_BIT);
    std::printf("image tuple %s: max %ux%u, sample counts 0x%x\n", name,
        image_limits.maxExtent.width, image_limits.maxExtent.height,
        image_limits.sampleCounts);
}

// What the cases rely on: the device must report it. Runs before the runner
// creates any resource.
static void check_limits()
{
    current_case = "limits";
    VkPhysicalDeviceProperties properties;
    p_vkGetPhysicalDeviceProperties(physical, &properties);
    const auto &limits = properties.limits;
    NEED(limits.maxImageDimension2D >= extent);
    NEED(limits.maxFramebufferWidth >= extent && limits.maxFramebufferHeight >= extent);
    NEED(limits.maxFramebufferLayers >= 1);
    NEED(limits.maxColorAttachments >= 1);
    NEED(limits.framebufferColorSampleCounts & VK_SAMPLE_COUNT_1_BIT);
    NEED(limits.maxViewports >= 1);
    NEED(limits.maxViewportDimensions[0] >= extent &&
        limits.maxViewportDimensions[1] >= extent);
    NEED(limits.viewportBoundsRange[0] <= 0.0f &&
        limits.viewportBoundsRange[1] >= static_cast<float>(extent));
    // One binding of stride 16 with one attribute at offset zero.
    NEED(limits.maxVertexInputBindings >= 1 && limits.maxVertexInputAttributes >= 1);
    NEED(limits.maxVertexInputBindingStride >= 16);
    NEED(limits.maxDrawIndirectCount >= 1);
    // The most allocations live at once, in the secondary cases.
    NEED(limits.maxMemoryAllocationCount >= 11);
    VkFormatProperties format;
    p_vkGetPhysicalDeviceFormatProperties(physical, VK_FORMAT_R32G32B32A32_SFLOAT, &format);
    NEED(format.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT);
    p_vkGetPhysicalDeviceFormatProperties(physical, VK_FORMAT_R8G8B8A8_UNORM, &format);
    NEED(format.linearTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT);
    // The harness image and the three targets.
    check_image_tuple("RGBA8 linear color-attachment|transfer-src", VK_FORMAT_R8G8B8A8_UNORM,
        VK_IMAGE_TILING_LINEAR,
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
#ifndef OSVGPU_WDDM_FIXTURE
    // The depth scene (the fixture has no depth buffer and runs no depth case).
    NEED(limits.framebufferDepthSampleCounts & VK_SAMPLE_COUNT_1_BIT);
    p_vkGetPhysicalDeviceFormatProperties(physical, VK_FORMAT_D16_UNORM, &format);
    NEED(format.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT);
    check_image_tuple("D16 optimal depth-stencil-attachment", VK_FORMAT_D16_UNORM,
        VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
#endif
    std::printf("limits framebuffer=%ux%u viewport=%ux%u color attachments=%u vertex "
        "stride=%u draw indirect count=%u color samples=0x%x depth samples=0x%x\n",
        limits.maxFramebufferWidth, limits.maxFramebufferHeight,
        limits.maxViewportDimensions[0], limits.maxViewportDimensions[1],
        limits.maxColorAttachments, limits.maxVertexInputBindingStride,
        limits.maxDrawIndirectCount, limits.framebufferColorSampleCounts,
        limits.framebufferDepthSampleCounts);
}

int main(int argc, char **argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
#ifdef OSVGPU_WDDM_FIXTURE
    (void)argv;
    if (argc != 1) return 2;
    create_instance(nullptr, nullptr);
#else
    vulkan_probe::Arguments args;
    const vulkan_probe::Syntax syntax{1, {}, false, false, true, false, {
#if defined(OSVGPU_INTERNAL_VULKAN_MAINTENANCE2) && defined(OSVGPU_INTERNAL_VULKAN_MULTIVIEW)
        "--maintenance2-input",
#endif
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
        "--input-attachment", "--layered-input-attachment", "--four-input-attachments",
#endif
    }};
    if (!vulkan_probe::parse(argc, argv, syntax, args))
        return vulkan_probe::finish("arguments", 2);
    bool input_case = false;
#if defined(OSVGPU_INTERNAL_VULKAN_MAINTENANCE2) && defined(OSVGPU_INTERNAL_VULKAN_MULTIVIEW)
    const bool maintenance2 = argc == 3 && !std::strcmp(argv[2], "--maintenance2-input");
#else
    [[maybe_unused]] constexpr bool maintenance2 = false;
#endif
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
    const bool layered_input = argc == 3 && !std::strcmp(argv[2], "--layered-input-attachment");
    const bool four_inputs = argc == 3 && !std::strcmp(argv[2], "--four-input-attachments");
    input_case = maintenance2 || four_inputs || layered_input || (argc == 3 && !std::strcmp(argv[2], "--input-attachment"));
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
    if (four_inputs) {
        NEED(properties.limits.maxColorAttachments >= 4);
        NEED(properties.limits.maxFragmentOutputAttachments >= 4);
        NEED(properties.limits.maxFragmentCombinedOutputResources >= 4);
    }
    if (layered_input) NEED(properties.limits.maxImageArrayLayers >= 6);
#endif
#endif
#if defined(OSVGPU_INTERNAL_VULKAN_MAINTENANCE2) && defined(OSVGPU_INTERNAL_VULKAN_MULTIVIEW)
    if (maintenance2) {
        auto properties2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2KHR>(
            gipa(instance, "vkGetPhysicalDeviceProperties2KHR"));
        NEED(properties2);
        VkPhysicalDevicePointClippingProperties clipping{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_POINT_CLIPPING_PROPERTIES};
        clipping.pointClippingBehavior = VK_POINT_CLIPPING_BEHAVIOR_USER_CLIP_PLANES_ONLY;
        VkPhysicalDeviceProperties2 queried{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &clipping};
        properties2(physical, &queried);
        NEED(clipping.pointClippingBehavior == VK_POINT_CLIPPING_BEHAVIOR_ALL_CLIP_PLANES);
    }
    NEED(make_device(false, -1, false, maintenance2) == VK_SUCCESS);
#else
    NEED(make_device(false, -1) == VK_SUCCESS);
#endif
    load_device_functions();
#define LOAD(name) load_one(p_##name, #name);
    SUBPASS_FUNCTIONS(LOAD)
#undef LOAD
    check_limits();
    create_resources();
#if defined(OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS) && !defined(OSVGPU_WDDM_FIXTURE)
    if (input_case) {
        const uint32_t input_count = four_inputs ? 4 : 1;
        create_targets(input_count, layered_input);
        if (layered_input) std::printf("input base layer=%u output base layer=%u\n",
            targets_[0].layer, targets_[1].layer);
        input_attachment_case(layered_input, input_count, maintenance2);
        if (four_inputs) four_color_case();
        destroy_targets();
        destroy_resources();
        p_vkDestroyDevice(device, nullptr);
        p_vkDestroyInstance(instance, nullptr);
        std::printf("GROUP input-attachment %s checks=%d failures=%d\n",
            failures ? "FAIL" : "PASS", checks, failures);
        return raster_finish(failures ? 1 : 0);
    }
#endif
    create_targets();
    next_subpass_cases();
    const int subpass_checks = checks, subpass_failures = failures, subpass_run = cases_run;
    std::printf("GROUP next-subpass %s cases=%d checks=%d\n",
        subpass_failures ? "FAIL" : "PASS", subpass_run, subpass_checks);
    secondary_cases();
    const int secondary_checks = checks, secondary_failures = failures,
        secondary_run = cases_run;
    std::printf("GROUP secondary-in-pass %s cases=%d checks=%d\n",
        secondary_failures != subpass_failures ? "FAIL" : "PASS",
        secondary_run - subpass_run, secondary_checks - subpass_checks);
#ifndef OSVGPU_WDDM_FIXTURE
    // Includes the depth cases that draw through secondaries.
    depth_bias_cases();
    std::printf("GROUP depth-bias %s cases=%d checks=%d\n",
        failures != secondary_failures ? "FAIL" : "PASS", cases_run - secondary_run,
        checks - secondary_checks);
#endif
    destroy_targets();
    destroy_resources();
    p_vkDestroyDevice(device, nullptr);
    p_vkDestroyInstance(instance, nullptr);
    std::printf("summary checks=%d failures=%d cases=%d\n", checks, failures, cases_run);
    return raster_finish(failures ? 1 : 0);
}
