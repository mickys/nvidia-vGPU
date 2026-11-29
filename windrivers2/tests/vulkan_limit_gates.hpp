// SPDX-License-Identifier: MIT
// Asserts, for a native runner, the reported limits and format support that
// each of its calls depends on, from the call's own arguments, before the call
// reaches the driver.
//
// begin() once a physical device is chosen, and use get_device_proc_addr()
// wherever the runner uses vkGetDeviceProcAddr: every device command obtained
// that way, however and wherever it is loaded, then goes through the gate. A
// failed gate prints what was needed and ends the run with a failing result.
// summary() prints each limit the run relied on, the largest value it needed
// and the reported one, and how many calls were gated.
//
// Gated: shader modules (compute local size, vertex and fragment interface),
// buffers, images (the exact format tuple), memory (live allocations), set and
// pipeline layouts (descriptor and push-constant limits), descriptor writes
// (ranges and offset alignment), render passes, framebuffers, graphics
// pipelines (vertex input, static viewports, samples, colour outputs),
// compute pipelines, dispatches and dynamic viewports, push constants.
// Indirect group counts live in memory, so the runner declares each value it
// writes with indirect_counts().
#pragma once
#include <windows.h>
#include <vulkan/vulkan.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace limit_gates {

#define LIMIT_GATE_COMMANDS(X) \
    X(CreateShaderModule) X(CreateBuffer) X(CreateImage) X(GetImageMemoryRequirements) \
    X(AllocateMemory) X(FreeMemory) X(DestroyDevice) X(CreateDescriptorSetLayout) \
    X(CreatePipelineLayout) X(UpdateDescriptorSets) X(CreateRenderPass) X(CreateFramebuffer) \
    X(CreateGraphicsPipelines) X(CreateComputePipelines) X(CmdDispatch) X(CmdDispatchIndirect) \
    X(CmdSetViewport) X(CmdPushConstants)

struct EntryPoint {
    uint32_t model;
    std::string name;
    uint32_t local[3];
    uint32_t inputs, outputs, output_locations;
};
struct Binding { VkDescriptorType type; uint32_t count; VkShaderStageFlags stages; };
struct Subpass { uint32_t colors; };

struct State {
    // Runners create modules from several threads at once.
    SRWLOCK lock = SRWLOCK_INIT;
    PFN_vkGetDeviceProcAddr real_gdpa = nullptr;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkPhysicalDeviceLimits limits{};
    VkPhysicalDeviceMemoryProperties memory{};
    PFN_vkGetPhysicalDeviceFormatProperties format_properties = nullptr;
    PFN_vkGetPhysicalDeviceImageFormatProperties image_format_properties = nullptr;
    struct Real {
#define LIMIT_GATE_DECLARE(name) PFN_vk##name name = nullptr;
        LIMIT_GATE_COMMANDS(LIMIT_GATE_DECLARE)
#undef LIMIT_GATE_DECLARE
    } real;
    std::map<uint64_t, std::vector<EntryPoint>> modules;
    std::map<uint64_t, VkDeviceSize> buffers;
    std::map<uint64_t, VkDeviceSize> image_resource_limit;
    std::map<uint64_t, std::vector<Binding>> set_layouts;
    std::map<uint64_t, std::vector<std::vector<Binding>>> pipeline_layouts;
    std::map<uint64_t, std::vector<Subpass>> passes;
    uint32_t live_allocations = 0;
    bool indirect_declared = false;
    uint32_t indirect[3] = {0, 0, 0};
    // limit -> (largest value needed, reported value)
    std::map<std::string, std::pair<double, double>> used;
    std::map<std::string, unsigned> calls;
};

inline State &state()
{
    static State value;
    return value;
}

struct Locked {
    Locked() { AcquireSRWLockExclusive(&state().lock); }
    ~Locked() { ReleaseSRWLockExclusive(&state().lock); }
    Locked(const Locked &) = delete;
};

[[noreturn]] inline void fail(const std::string &what)
{
    std::printf("LIMIT GATE FAIL: %s\nRESULT FAIL\n", what.c_str());
    std::fflush(stdout);
    // A queue worker thread may be inside the driver, so no exit handlers.
    TerminateProcess(GetCurrentProcess(), 1);
    for (;;) {}
}

// "needed <= reported"
inline void at_most(const char *limit, double needed, double reported)
{
    {
        const Locked locked;
        auto &entry = state().used[limit];
        entry.first = std::max(entry.first, needed);
        entry.second = reported;
    }
    if (!(needed <= reported)) {
        char text[256];
        std::snprintf(text, sizeof(text), "%s: need %g, reported %g", limit, needed, reported);
        fail(text);
    }
}

inline void require(bool ok, const std::string &what)
{
    if (!ok) fail(what);
}

inline void count_call(const char *name)
{
    const Locked locked;
    ++state().calls[name];
}

// Remembers what a created object was made from.
template <class Map, class Value> inline void remember(Map &map, uint64_t handle, Value &&value)
{
    const Locked locked;
    map[handle] = static_cast<Value &&>(value);
}

template <class T> inline uint64_t key(T handle)
{
    uint64_t out = 0;
    std::memcpy(&out, &handle, sizeof(handle));
    return out;
}

// ----------------------------------------------------------------- shaders --
inline std::vector<EntryPoint> parse_spirv(const uint32_t *words, size_t count)
{
    require(count > 5 && words[0] == 0x07230203u, "shader module: not SPIR-V");
    struct Type { uint32_t op, a, b; std::vector<uint32_t> members; };
    std::map<uint32_t, Type> types;
    std::map<uint32_t, uint32_t> constants, location;
    struct Variable { uint32_t type, storage; };
    std::map<uint32_t, Variable> variables;
    std::vector<std::pair<EntryPoint, std::vector<uint32_t>>> entries;
    std::map<uint32_t, size_t> by_id;
    for (size_t at = 5; at < count;) {
        const uint32_t op = words[at] & 0xffffu, length = words[at] >> 16;
        require(length && at + length <= count, "shader module: bad instruction");
        const uint32_t *w = words + at;
        if (op == 15) { // OpEntryPoint
            EntryPoint entry{w[1], reinterpret_cast<const char *>(w + 3), {0, 0, 0}, 0, 0, 0};
            const size_t name_words = entry.name.size() / 4 + 1;
            std::vector<uint32_t> ids(w + 3 + name_words, w + length);
            by_id[w[2]] = entries.size();
            entries.push_back({entry, ids});
        } else if (op == 16 && length >= 6 && w[2] == 17) { // LocalSize
            require(by_id.count(w[1]) != 0, "shader module: LocalSize of no entry point");
            for (int i = 0; i < 3; ++i) entries[by_id[w[1]]].first.local[i] = w[3 + i];
        } else if (op == 20 || op == 21 || op == 22) {
            types[w[1]] = {op, 0, 0, {}};
        } else if (op == 23 || op == 24 || op == 28) {
            types[w[1]] = {op, w[2], w[3], {}};
        } else if (op == 30) {
            types[w[1]] = {op, 0, 0, std::vector<uint32_t>(w + 2, w + length)};
        } else if (op == 32) {
            types[w[1]] = {op, w[3], 0, {}};
        } else if (op == 43 && length >= 4) {
            constants[w[2]] = w[3];
        } else if (op == 59) {
            variables[w[2]] = {w[1], w[3]};
        } else if (op == 71 && length >= 4) { // OpDecorate
            if (w[2] == 30) location[w[1]] = w[3];
            require(!(w[2] == 11 && w[3] == 25), "shader module: WorkgroupSize constant not gated");
        }
        at += length;
    }
    struct Size {
        const std::map<uint32_t, Type> &types;
        const std::map<uint32_t, uint32_t> &constants;
        uint32_t components(uint32_t id) const
        {
            const auto found = types.find(id);
            if (found == types.end()) return 0;
            const Type &type = found->second;
            if (type.op == 20 || type.op == 21 || type.op == 22) return 1;
            if (type.op == 23 || type.op == 24) return type.b * components(type.a);
            if (type.op == 28) {
                const auto length = constants.find(type.b);
                return (length == constants.end() ? 0 : length->second) * components(type.a);
            }
            if (type.op == 30) {
                uint32_t sum = 0;
                for (uint32_t member : type.members) sum += components(member);
                return sum;
            }
            return 0;
        }
    } size{types, constants};
    std::vector<EntryPoint> out;
    for (auto &item : entries) {
        for (uint32_t id : item.second) {
            const auto variable = variables.find(id);
            if (variable == variables.end()) continue;
            const auto pointer = types.find(variable->second.type);
            if (pointer == types.end() || pointer->second.op != 32) continue;
            const uint32_t n = size.components(pointer->second.a);
            if (variable->second.storage == 1) item.first.inputs += n;
            if (variable->second.storage == 3) {
                item.first.outputs += n;
                if (location.count(id))
                    item.first.output_locations =
                        std::max(item.first.output_locations, location[id] + 1);
            }
        }
        out.push_back(item.first);
    }
    return out;
}

inline const EntryPoint &entry_point(const VkPipelineShaderStageCreateInfo &stage)
{
    const Locked locked;
    const auto found = state().modules.find(key(stage.module));
    if (found == state().modules.end()) {
        std::printf("LIMIT GATE FAIL: pipeline: unknown shader module\nRESULT FAIL\n");
        std::fflush(stdout);
        TerminateProcess(GetCurrentProcess(), 1);
    }
    for (const EntryPoint &entry : found->second)
        if (entry.name == stage.pName) return entry;
    fail(std::string("pipeline: no entry point ") + stage.pName);
}

inline VKAPI_ATTR VkResult VKAPI_CALL CreateShaderModule(VkDevice device,
    const VkShaderModuleCreateInfo *info, const VkAllocationCallbacks *allocator,
    VkShaderModule *out)
{
    count_call("vkCreateShaderModule");
    const auto entries = parse_spirv(info->pCode, info->codeSize / 4);
    const VkResult result = state().real.CreateShaderModule(device, info, allocator, out);
    if (result == VK_SUCCESS) remember(state().modules, key(*out), std::vector<EntryPoint>(entries));
    return result;
}

// --------------------------------------------------------------- resources --
inline VKAPI_ATTR VkResult VKAPI_CALL CreateBuffer(VkDevice device,
    const VkBufferCreateInfo *info, const VkAllocationCallbacks *allocator, VkBuffer *out)
{
    count_call("vkCreateBuffer");
    require(info->size > 0 && info->usage, "buffer: empty size or usage");
    const VkResult result = state().real.CreateBuffer(device, info, allocator, out);
    if (result == VK_SUCCESS) remember(state().buffers, key(*out), VkDeviceSize(info->size));
    return result;
}

inline VKAPI_ATTR VkResult VKAPI_CALL CreateImage(VkDevice device,
    const VkImageCreateInfo *info, const VkAllocationCallbacks *allocator, VkImage *out)
{
    count_call("vkCreateImage");
    State &s = state();
    VkImageFormatProperties properties{};
    const VkResult query = s.image_format_properties(s.physical, info->format, info->imageType,
        info->tiling, info->usage, info->flags, &properties);
    require(query == VK_SUCCESS, "image: the format tuple is not supported (format " +
        std::to_string(info->format) + ", usage " + std::to_string(info->usage) + ")");
    at_most("image maxExtent.width", info->extent.width, properties.maxExtent.width);
    at_most("image maxExtent.height", info->extent.height, properties.maxExtent.height);
    at_most("image maxExtent.depth", info->extent.depth, properties.maxExtent.depth);
    at_most("image maxMipLevels", info->mipLevels, properties.maxMipLevels);
    at_most("image maxArrayLayers", info->arrayLayers, properties.maxArrayLayers);
    require((properties.sampleCounts & info->samples) != 0, "image: sample count unsupported");
    VkFormatProperties format{};
    s.format_properties(s.physical, info->format, &format);
    const VkFormatFeatureFlags features = info->tiling == VK_IMAGE_TILING_LINEAR ?
        format.linearTilingFeatures : format.optimalTilingFeatures;
    const std::pair<VkImageUsageFlags, VkFormatFeatureFlags> needs[] = {
        {VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_FORMAT_FEATURE_TRANSFER_SRC_BIT},
        {VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_FORMAT_FEATURE_TRANSFER_DST_BIT},
        {VK_IMAGE_USAGE_SAMPLED_BIT, VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT},
        {VK_IMAGE_USAGE_STORAGE_BIT, VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT},
        {VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT},
        {VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
            VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT}};
    for (const auto &need : needs)
        require(!(info->usage & need.first) || (features & need.second) != 0,
            "image: format lacks the feature for usage bit " + std::to_string(need.first));
    const VkResult result = s.real.CreateImage(device, info, allocator, out);
    if (result == VK_SUCCESS)
        remember(s.image_resource_limit, key(*out), VkDeviceSize(properties.maxResourceSize));
    return result;
}

inline VKAPI_ATTR void VKAPI_CALL GetImageMemoryRequirements(VkDevice device, VkImage image,
    VkMemoryRequirements *out)
{
    count_call("vkGetImageMemoryRequirements");
    state().real.GetImageMemoryRequirements(device, image, out);
    const auto found = state().image_resource_limit.find(key(image));
    if (found != state().image_resource_limit.end())
        at_most("image maxResourceSize", double(out->size), double(found->second));
}

inline VKAPI_ATTR VkResult VKAPI_CALL AllocateMemory(VkDevice device,
    const VkMemoryAllocateInfo *info, const VkAllocationCallbacks *allocator, VkDeviceMemory *out)
{
    count_call("vkAllocateMemory");
    State &s = state();
    require(info->memoryTypeIndex < s.memory.memoryTypeCount, "memory: type index");
    at_most("memory heap size", double(info->allocationSize),
        double(s.memory.memoryHeaps[s.memory.memoryTypes[info->memoryTypeIndex].heapIndex].size));
    at_most("maxMemoryAllocationCount (live)", s.live_allocations + 1,
        s.limits.maxMemoryAllocationCount);
    const VkResult result = s.real.AllocateMemory(device, info, allocator, out);
    if (result == VK_SUCCESS) ++s.live_allocations;
    return result;
}

inline VKAPI_ATTR void VKAPI_CALL FreeMemory(VkDevice device, VkDeviceMemory memory,
    const VkAllocationCallbacks *allocator)
{
    count_call("vkFreeMemory");
    if (memory && state().live_allocations) --state().live_allocations;
    state().real.FreeMemory(device, memory, allocator);
}

inline VKAPI_ATTR void VKAPI_CALL DestroyDevice(VkDevice device,
    const VkAllocationCallbacks *allocator)
{
    count_call("vkDestroyDevice");
    state().live_allocations = 0;
    state().indirect_declared = false;
    state().indirect[0] = state().indirect[1] = state().indirect[2] = 0;
    state().real.DestroyDevice(device, allocator);
}

// ----------------------------------------------------------------- layouts --
inline VKAPI_ATTR VkResult VKAPI_CALL CreateDescriptorSetLayout(VkDevice device,
    const VkDescriptorSetLayoutCreateInfo *info, const VkAllocationCallbacks *allocator,
    VkDescriptorSetLayout *out)
{
    count_call("vkCreateDescriptorSetLayout");
    std::vector<Binding> bindings;
    for (uint32_t i = 0; i < info->bindingCount; ++i)
        bindings.push_back({info->pBindings[i].descriptorType,
            info->pBindings[i].descriptorCount, info->pBindings[i].stageFlags});
    const VkResult result = state().real.CreateDescriptorSetLayout(device, info, allocator, out);
    if (result == VK_SUCCESS) remember(state().set_layouts, key(*out), std::vector<Binding>(bindings));
    return result;
}

struct Counts {
    uint32_t samplers = 0, uniform = 0, uniform_dynamic = 0, storage = 0, storage_dynamic = 0,
        sampled = 0, storage_image = 0, input = 0;
    void add(const Binding &b)
    {
        const uint32_t n = b.count;
        switch (b.type) {
        case VK_DESCRIPTOR_TYPE_SAMPLER: samplers += n; break;
        case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER: samplers += n; sampled += n; break;
        case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
        case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER: sampled += n; break;
        case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:
        case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER: storage_image += n; break;
        case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC: uniform_dynamic += n; uniform += n; break;
        case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER: uniform += n; break;
        case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC: storage_dynamic += n; storage += n; break;
        case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER: storage += n; break;
        case VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT: input += n; break;
        default: fail("descriptor type not gated");
        }
    }
    uint32_t resources() const { return uniform + storage + sampled + storage_image + input; }
};

inline Counts stage_counts(const std::vector<std::vector<Binding>> &sets, VkShaderStageFlags stage)
{
    Counts counts;
    for (const auto &set : sets)
        for (const Binding &binding : set)
            if (binding.stages & stage) counts.add(binding);
    return counts;
}

inline VKAPI_ATTR VkResult VKAPI_CALL CreatePipelineLayout(VkDevice device,
    const VkPipelineLayoutCreateInfo *info, const VkAllocationCallbacks *allocator,
    VkPipelineLayout *out)
{
    count_call("vkCreatePipelineLayout");
    State &s = state();
    const VkPhysicalDeviceLimits &l = s.limits;
    std::vector<std::vector<Binding>> sets;
    if (info->setLayoutCount)
        at_most("maxBoundDescriptorSets", info->setLayoutCount, l.maxBoundDescriptorSets);
    Counts total;
    for (uint32_t i = 0; i < info->setLayoutCount; ++i) {
        const auto found = s.set_layouts.find(key(info->pSetLayouts[i]));
        require(found != s.set_layouts.end(), "pipeline layout: unknown set layout");
        sets.push_back(found->second);
        for (const Binding &binding : found->second) total.add(binding);
    }
    const std::pair<const char *, std::pair<uint32_t, uint32_t>> totals[] = {
        {"maxDescriptorSetSamplers", {total.samplers, l.maxDescriptorSetSamplers}},
        {"maxDescriptorSetUniformBuffers", {total.uniform, l.maxDescriptorSetUniformBuffers}},
        {"maxDescriptorSetUniformBuffersDynamic",
            {total.uniform_dynamic, l.maxDescriptorSetUniformBuffersDynamic}},
        {"maxDescriptorSetStorageBuffers", {total.storage, l.maxDescriptorSetStorageBuffers}},
        {"maxDescriptorSetStorageBuffersDynamic",
            {total.storage_dynamic, l.maxDescriptorSetStorageBuffersDynamic}},
        {"maxDescriptorSetSampledImages", {total.sampled, l.maxDescriptorSetSampledImages}},
        {"maxDescriptorSetStorageImages",
            {total.storage_image, l.maxDescriptorSetStorageImages}},
        {"maxDescriptorSetInputAttachments",
            {total.input, l.maxDescriptorSetInputAttachments}}};
    for (const auto &item : totals)
        if (item.second.first) at_most(item.first, item.second.first, item.second.second);
    for (VkShaderStageFlags stage : {VK_SHADER_STAGE_VERTEX_BIT, VK_SHADER_STAGE_FRAGMENT_BIT,
             VK_SHADER_STAGE_COMPUTE_BIT}) {
        const Counts c = stage_counts(sets, stage);
        const std::pair<const char *, std::pair<uint32_t, uint32_t>> per_stage[] = {
            {"maxPerStageDescriptorSamplers", {c.samplers, l.maxPerStageDescriptorSamplers}},
            {"maxPerStageDescriptorUniformBuffers",
                {c.uniform, l.maxPerStageDescriptorUniformBuffers}},
            {"maxPerStageDescriptorStorageBuffers",
                {c.storage, l.maxPerStageDescriptorStorageBuffers}},
            {"maxPerStageDescriptorSampledImages",
                {c.sampled, l.maxPerStageDescriptorSampledImages}},
            {"maxPerStageDescriptorStorageImages",
                {c.storage_image, l.maxPerStageDescriptorStorageImages}},
            {"maxPerStageDescriptorInputAttachments",
                {c.input, l.maxPerStageDescriptorInputAttachments}},
            {"maxPerStageResources", {c.resources(), l.maxPerStageResources}}};
        for (const auto &item : per_stage)
            if (item.second.first) at_most(item.first, item.second.first, item.second.second);
    }
    for (uint32_t i = 0; i < info->pushConstantRangeCount; ++i)
        at_most("maxPushConstantsSize",
            info->pPushConstantRanges[i].offset + info->pPushConstantRanges[i].size,
            l.maxPushConstantsSize);
    const VkResult result = s.real.CreatePipelineLayout(device, info, allocator, out);
    if (result == VK_SUCCESS) remember(s.pipeline_layouts, key(*out), std::move(sets));
    return result;
}

inline VKAPI_ATTR void VKAPI_CALL UpdateDescriptorSets(VkDevice device, uint32_t write_count,
    const VkWriteDescriptorSet *writes, uint32_t copy_count, const VkCopyDescriptorSet *copies)
{
    count_call("vkUpdateDescriptorSets");
    State &s = state();
    for (uint32_t i = 0; i < write_count; ++i) {
        const VkWriteDescriptorSet &write = writes[i];
        const bool uniform = write.descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER ||
            write.descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
        const bool storage = write.descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER ||
            write.descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC;
        if (!uniform && !storage) continue;
        for (uint32_t n = 0; n < write.descriptorCount; ++n) {
            const VkDescriptorBufferInfo &info = write.pBufferInfo[n];
            const auto buffer = s.buffers.find(key(info.buffer));
            require(buffer != s.buffers.end() && info.offset < buffer->second,
                "descriptor: unknown buffer or offset");
            const VkDeviceSize range = info.range == VK_WHOLE_SIZE ?
                buffer->second - info.offset : info.range;
            require(range > 0 && range <= buffer->second - info.offset, "descriptor: range");
            at_most(uniform ? "maxUniformBufferRange" : "maxStorageBufferRange", double(range),
                uniform ? s.limits.maxUniformBufferRange : s.limits.maxStorageBufferRange);
            const VkDeviceSize alignment = uniform ? s.limits.minUniformBufferOffsetAlignment :
                s.limits.minStorageBufferOffsetAlignment;
            require(alignment && info.offset % alignment == 0, uniform ?
                "minUniformBufferOffsetAlignment" : "minStorageBufferOffsetAlignment");
        }
    }
    s.real.UpdateDescriptorSets(device, write_count, writes, copy_count, copies);
}

// ---------------------------------------------------------------- graphics --
inline bool depth_format(VkFormat format)
{
    return format == VK_FORMAT_D16_UNORM || format == VK_FORMAT_D32_SFLOAT ||
        format == VK_FORMAT_D24_UNORM_S8_UINT || format == VK_FORMAT_D32_SFLOAT_S8_UINT ||
        format == VK_FORMAT_X8_D24_UNORM_PACK32 || format == VK_FORMAT_S8_UINT ||
        format == VK_FORMAT_D16_UNORM_S8_UINT;
}

inline VKAPI_ATTR VkResult VKAPI_CALL CreateRenderPass(VkDevice device,
    const VkRenderPassCreateInfo *info, const VkAllocationCallbacks *allocator, VkRenderPass *out)
{
    count_call("vkCreateRenderPass");
    State &s = state();
    for (uint32_t i = 0; i < info->attachmentCount; ++i) {
        const VkAttachmentDescription &a = info->pAttachments[i];
        VkFormatProperties format{};
        s.format_properties(s.physical, a.format, &format);
        const VkFormatFeatureFlags need = depth_format(a.format) ?
            VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT :
            VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT;
        require(((format.linearTilingFeatures | format.optimalTilingFeatures) & need) != 0,
            "render pass: attachment format " + std::to_string(a.format) + " unsupported");
        require(((depth_format(a.format) ? s.limits.framebufferDepthSampleCounts :
            s.limits.framebufferColorSampleCounts) & a.samples) != 0,
            "render pass: framebuffer sample count");
    }
    std::vector<Subpass> subpasses;
    for (uint32_t i = 0; i < info->subpassCount; ++i) {
        const uint32_t colors = info->pSubpasses[i].colorAttachmentCount;
        if (colors) at_most("maxColorAttachments", colors, s.limits.maxColorAttachments);
        subpasses.push_back({colors});
    }
    const VkResult result = s.real.CreateRenderPass(device, info, allocator, out);
    if (result == VK_SUCCESS) remember(s.passes, key(*out), std::move(subpasses));
    return result;
}

inline VKAPI_ATTR VkResult VKAPI_CALL CreateFramebuffer(VkDevice device,
    const VkFramebufferCreateInfo *info, const VkAllocationCallbacks *allocator,
    VkFramebuffer *out)
{
    count_call("vkCreateFramebuffer");
    const VkPhysicalDeviceLimits &l = state().limits;
    at_most("maxFramebufferWidth", info->width, l.maxFramebufferWidth);
    at_most("maxFramebufferHeight", info->height, l.maxFramebufferHeight);
    at_most("maxFramebufferLayers", info->layers, l.maxFramebufferLayers);
    return state().real.CreateFramebuffer(device, info, allocator, out);
}

inline void gate_viewport(const VkViewport &v)
{
    const VkPhysicalDeviceLimits &l = state().limits;
    at_most("maxViewportDimensions[0]", v.width, l.maxViewportDimensions[0]);
    at_most("maxViewportDimensions[1]", std::fabs(v.height), l.maxViewportDimensions[1]);
    const float low = std::min({v.x, v.y, v.y + v.height});
    const float high = std::max({v.x + v.width, v.y, v.y + v.height});
    require(l.viewportBoundsRange[0] <= low && high <= l.viewportBoundsRange[1],
        "viewportBoundsRange");
    at_most("viewportBoundsRange upper", high, l.viewportBoundsRange[1]);
}

inline VKAPI_ATTR void VKAPI_CALL CmdSetViewport(VkCommandBuffer command, uint32_t first,
    uint32_t count, const VkViewport *viewports)
{
    count_call("vkCmdSetViewport");
    at_most("maxViewports", first + count, state().limits.maxViewports);
    for (uint32_t i = 0; i < count; ++i) gate_viewport(viewports[i]);
    state().real.CmdSetViewport(command, first, count, viewports);
}

inline VKAPI_ATTR VkResult VKAPI_CALL CreateGraphicsPipelines(VkDevice device,
    VkPipelineCache cache, uint32_t count, const VkGraphicsPipelineCreateInfo *infos,
    const VkAllocationCallbacks *allocator, VkPipeline *out)
{
    count_call("vkCreateGraphicsPipelines");
    State &s = state();
    const VkPhysicalDeviceLimits &l = s.limits;
    for (uint32_t p = 0; p < count; ++p) {
        const VkGraphicsPipelineCreateInfo &info = infos[p];
        const auto layout = s.pipeline_layouts.find(key(info.layout));
        require(layout != s.pipeline_layouts.end(), "graphics pipeline: unknown layout");
        const auto pass = s.passes.find(key(info.renderPass));
        require(pass != s.passes.end() && info.subpass < pass->second.size(),
            "graphics pipeline: unknown render pass");
        const uint32_t colors = pass->second[info.subpass].colors;
        uint32_t fragment_locations = 0;
        for (uint32_t i = 0; i < info.stageCount; ++i) {
            const EntryPoint &entry = entry_point(info.pStages[i]);
            if (info.pStages[i].stage == VK_SHADER_STAGE_VERTEX_BIT) {
                at_most("maxVertexOutputComponents", entry.outputs, l.maxVertexOutputComponents);
            } else if (info.pStages[i].stage == VK_SHADER_STAGE_FRAGMENT_BIT) {
                at_most("maxFragmentInputComponents", entry.inputs, l.maxFragmentInputComponents);
                fragment_locations = entry.output_locations;
            } else {
                fail("graphics pipeline: stage not gated");
            }
        }
        const VkPipelineVertexInputStateCreateInfo &vertex = *info.pVertexInputState;
        if (vertex.vertexBindingDescriptionCount)
            at_most("maxVertexInputBindings (count)", vertex.vertexBindingDescriptionCount,
                l.maxVertexInputBindings);
        for (uint32_t i = 0; i < vertex.vertexBindingDescriptionCount; ++i) {
            const auto &b = vertex.pVertexBindingDescriptions[i];
            at_most("maxVertexInputBindings (binding number)", b.binding + 1,
                l.maxVertexInputBindings);
            at_most("maxVertexInputBindingStride", b.stride, l.maxVertexInputBindingStride);
        }
        if (vertex.vertexAttributeDescriptionCount)
            at_most("maxVertexInputAttributes (count)", vertex.vertexAttributeDescriptionCount,
                l.maxVertexInputAttributes);
        for (uint32_t i = 0; i < vertex.vertexAttributeDescriptionCount; ++i) {
            const auto &a = vertex.pVertexAttributeDescriptions[i];
            at_most("maxVertexInputAttributes (location)", a.location + 1,
                l.maxVertexInputAttributes);
            at_most("maxVertexInputBindings (attribute binding)", a.binding + 1,
                l.maxVertexInputBindings);
            at_most("maxVertexInputAttributeOffset", a.offset, l.maxVertexInputAttributeOffset);
            VkFormatProperties format{};
            s.format_properties(s.physical, a.format, &format);
            require((format.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT) != 0,
                "vertex format " + std::to_string(a.format) + " unsupported");
        }
        bool dynamic_viewport = false;
        if (info.pDynamicState)
            for (uint32_t i = 0; i < info.pDynamicState->dynamicStateCount; ++i)
                dynamic_viewport |=
                    info.pDynamicState->pDynamicStates[i] == VK_DYNAMIC_STATE_VIEWPORT;
        require(info.pRasterizationState != nullptr, "graphics pipeline: rasterization");
        require(info.pRasterizationState->lineWidth >= l.lineWidthRange[0] &&
            info.pRasterizationState->lineWidth <= l.lineWidthRange[1], "lineWidthRange");
        if (!info.pRasterizationState->rasterizerDiscardEnable) {
            const VkPipelineViewportStateCreateInfo &viewport = *info.pViewportState;
            at_most("maxViewports", viewport.viewportCount, l.maxViewports);
            if (!dynamic_viewport)
                for (uint32_t i = 0; i < viewport.viewportCount; ++i)
                    gate_viewport(viewport.pViewports[i]);
            if (colors)
                require((l.framebufferColorSampleCounts &
                    info.pMultisampleState->rasterizationSamples) != 0,
                    "framebufferColorSampleCounts");
        }
        if (colors) {
            at_most("maxFragmentOutputAttachments", colors, l.maxFragmentOutputAttachments);
            const Counts fragment = stage_counts(layout->second, VK_SHADER_STAGE_FRAGMENT_BIT);
            at_most("maxPerStageResources (fragment, with colour attachments)",
                fragment.resources() + colors, l.maxPerStageResources);
            at_most("maxFragmentCombinedOutputResources",
                colors + fragment.storage + fragment.storage_image,
                l.maxFragmentCombinedOutputResources);
        }
        if (fragment_locations)
            at_most("maxFragmentOutputAttachments (locations)", fragment_locations,
                l.maxFragmentOutputAttachments);
    }
    return s.real.CreateGraphicsPipelines(device, cache, count, infos, allocator, out);
}

// ----------------------------------------------------------------- compute --
inline VKAPI_ATTR VkResult VKAPI_CALL CreateComputePipelines(VkDevice device,
    VkPipelineCache cache, uint32_t count, const VkComputePipelineCreateInfo *infos,
    const VkAllocationCallbacks *allocator, VkPipeline *out)
{
    count_call("vkCreateComputePipelines");
    const VkPhysicalDeviceLimits &l = state().limits;
    for (uint32_t p = 0; p < count; ++p) {
        const EntryPoint &entry = entry_point(infos[p].stage);
        require(entry.local[0] && entry.local[1] && entry.local[2],
            "compute pipeline: no LocalSize");
        at_most("maxComputeWorkGroupSize[0]", entry.local[0], l.maxComputeWorkGroupSize[0]);
        at_most("maxComputeWorkGroupSize[1]", entry.local[1], l.maxComputeWorkGroupSize[1]);
        at_most("maxComputeWorkGroupSize[2]", entry.local[2], l.maxComputeWorkGroupSize[2]);
        at_most("maxComputeWorkGroupInvocations",
            double(entry.local[0]) * entry.local[1] * entry.local[2],
            l.maxComputeWorkGroupInvocations);
        require(state().pipeline_layouts.count(key(infos[p].layout)) != 0,
            "compute pipeline: unknown layout");
    }
    return state().real.CreateComputePipelines(device, cache, count, infos, allocator, out);
}

inline void group_counts(uint32_t x, uint32_t y, uint32_t z)
{
    const VkPhysicalDeviceLimits &l = state().limits;
    at_most("maxComputeWorkGroupCount[0]", x, l.maxComputeWorkGroupCount[0]);
    at_most("maxComputeWorkGroupCount[1]", y, l.maxComputeWorkGroupCount[1]);
    at_most("maxComputeWorkGroupCount[2]", z, l.maxComputeWorkGroupCount[2]);
}

// A group count the runner writes to memory for vkCmdDispatchIndirect.
inline void indirect_counts(uint32_t x, uint32_t y, uint32_t z)
{
    group_counts(x, y, z);
    state().indirect_declared = true;
    state().indirect[0] = std::max(state().indirect[0], x);
    state().indirect[1] = std::max(state().indirect[1], y);
    state().indirect[2] = std::max(state().indirect[2], z);
}

inline VKAPI_ATTR void VKAPI_CALL CmdDispatch(VkCommandBuffer command, uint32_t x, uint32_t y,
    uint32_t z)
{
    count_call("vkCmdDispatch");
    group_counts(x, y, z);
    state().real.CmdDispatch(command, x, y, z);
}

inline VKAPI_ATTR void VKAPI_CALL CmdDispatchIndirect(VkCommandBuffer command, VkBuffer buffer,
    VkDeviceSize offset)
{
    count_call("vkCmdDispatchIndirect");
    require(state().indirect_declared, "indirect dispatch: no group counts declared");
    group_counts(state().indirect[0], state().indirect[1], state().indirect[2]);
    require(!(offset % 4) && state().buffers.count(key(buffer)) &&
        offset + 12 <= state().buffers[key(buffer)], "indirect dispatch: offset");
    state().real.CmdDispatchIndirect(command, buffer, offset);
}

inline VKAPI_ATTR void VKAPI_CALL CmdPushConstants(VkCommandBuffer command,
    VkPipelineLayout layout, VkShaderStageFlags stages, uint32_t offset, uint32_t size,
    const void *values)
{
    count_call("vkCmdPushConstants");
    at_most("maxPushConstantsSize", offset + size, state().limits.maxPushConstantsSize);
    state().real.CmdPushConstants(command, layout, stages, offset, size, values);
}

// -------------------------------------------------------------------- entry --
inline VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL get_device_proc_addr(VkDevice device,
    const char *name)
{
    const PFN_vkVoidFunction real = state().real_gdpa(device, name);
    if (!real) return real;
#define LIMIT_GATE_HOOK(command) \
    if (!std::strcmp(name, "vk" #command)) { \
        std::memcpy(&state().real.command, &real, sizeof(real)); \
        return reinterpret_cast<PFN_vkVoidFunction>( \
            static_cast<PFN_vk##command>(&limit_gates::command)); \
    }
    LIMIT_GATE_COMMANDS(LIMIT_GATE_HOOK)
#undef LIMIT_GATE_HOOK
    return real;
}

// For the physical device the next vkCreateDevice uses. "real" is the loader's
// (or ICD's) vkGetDeviceProcAddr; use get_device_proc_addr in its place.
inline void begin(VkInstance instance, VkPhysicalDevice physical, PFN_vkGetInstanceProcAddr gipa,
    PFN_vkGetDeviceProcAddr real)
{
    State &s = state();
    require(real && real != &get_device_proc_addr, "gate: vkGetDeviceProcAddr");
    s.real_gdpa = real;
    s.physical = physical;
    const auto properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
        gipa(instance, "vkGetPhysicalDeviceProperties"));
    const auto memory = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(
        gipa(instance, "vkGetPhysicalDeviceMemoryProperties"));
    s.format_properties = reinterpret_cast<PFN_vkGetPhysicalDeviceFormatProperties>(
        gipa(instance, "vkGetPhysicalDeviceFormatProperties"));
    s.image_format_properties = reinterpret_cast<PFN_vkGetPhysicalDeviceImageFormatProperties>(
        gipa(instance, "vkGetPhysicalDeviceImageFormatProperties"));
    require(properties && memory && s.format_properties && s.image_format_properties,
        "gate: instance functions");
    VkPhysicalDeviceProperties out{};
    properties(physical, &out);
    s.limits = out.limits;
    memory(physical, &s.memory);
}

inline void summary()
{
    unsigned total = 0;
    std::printf("limit gates: calls gated:");
    for (const auto &item : state().calls) {
        std::printf(" %s=%u", item.first.c_str(), item.second);
        total += item.second;
    }
    std::printf(" (total %u)\n", total);
    for (const auto &item : state().used)
        std::printf("limit gate %-58s needed %-12g reported %g\n", item.first.c_str(),
            item.second.first, item.second.second);
}

} // namespace limit_gates
