// SPDX-License-Identifier: MIT
// Pipeline introspection and identification. See pipeline_introspection.hpp.

// SHA-256 (FIPS 180-4). Used for the shader module and pipeline identifiers,
// which must depend only on their inputs and be equal across processes.
struct osvgpu_sha256 {
    uint32_t state[8] = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
    uint8_t block[64] = {};
    uint64_t length = 0;

    static uint32_t rotate(uint32_t v, unsigned n) { return (v >> n) | (v << (32 - n)); }

    void compress()
    {
        static constexpr uint32_t k[64] = {
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
            0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
            0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
            0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
            0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
            0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
            0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
            0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
        uint32_t w[64];
        for (unsigned i = 0; i < 16; ++i)
            w[i] = uint32_t(block[4 * i]) << 24 | uint32_t(block[4 * i + 1]) << 16 |
                uint32_t(block[4 * i + 2]) << 8 | uint32_t(block[4 * i + 3]);
        for (unsigned i = 16; i < 64; ++i)
            w[i] = w[i - 16] + (rotate(w[i - 15], 7) ^ rotate(w[i - 15], 18) ^ (w[i - 15] >> 3)) +
                w[i - 7] + (rotate(w[i - 2], 17) ^ rotate(w[i - 2], 19) ^ (w[i - 2] >> 10));
        uint32_t v[8];
        std::memcpy(v, state, sizeof(v));
        for (unsigned i = 0; i < 64; ++i) {
            const uint32_t t1 = v[7] + (rotate(v[4], 6) ^ rotate(v[4], 11) ^ rotate(v[4], 25)) +
                ((v[4] & v[5]) ^ (~v[4] & v[6])) + k[i] + w[i];
            const uint32_t t2 = (rotate(v[0], 2) ^ rotate(v[0], 13) ^ rotate(v[0], 22)) +
                ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
            for (unsigned j = 7; j > 0; --j) v[j] = v[j - 1];
            v[4] += t1;
            v[0] = t1 + t2;
        }
        for (unsigned i = 0; i < 8; ++i) state[i] += v[i];
    }

    void add(const void *data, size_t bytes)
    {
        const auto *from = static_cast<const uint8_t *>(data);
        while (bytes) {
            const size_t used = static_cast<size_t>(length % 64);
            const size_t take = bytes < 64 - used ? bytes : 64 - used;
            std::memcpy(block + used, from, take);
            length += take;
            from += take;
            bytes -= take;
            if (length % 64 == 0) compress();
        }
    }
    void add32(uint32_t value) { add(&value, sizeof(value)); }

    void finish(uint8_t (&out)[32])
    {
        const uint64_t bits = length * 8;
        const uint8_t one = 0x80, zero = 0;
        add(&one, 1);
        while (length % 64 != 56) add(&zero, 1);
        uint8_t big[8];
        for (unsigned i = 0; i < 8; ++i) big[i] = static_cast<uint8_t>(bits >> (56 - 8 * i));
        add(big, sizeof(big));
        for (unsigned i = 0; i < 32; ++i)
            out[i] = static_cast<uint8_t>(state[i / 4] >> (24 - 8 * (i % 4)));
    }
};

// VkPhysicalDeviceShaderModuleIdentifierPropertiesEXT. Change it whenever
// shader_module_identifier_of() changes.
static constexpr uint8_t osvgpu_module_identifier_algorithm[VK_UUID_SIZE] = {
    0x6f, 0x73, 0x76, 0x67, 0x70, 0x75, 0x2d, 0x73, 0x6d, 0x69, 0x64, 0x2d, 0x31, 0x4c, 0x19, 0xa7};
static constexpr uint32_t osvgpu_module_identifier_bytes = 32;
static_assert(osvgpu_module_identifier_bytes <= VK_MAX_SHADER_MODULE_IDENTIFIER_SIZE_EXT,
    "identifier does not fit");

static void shader_module_identifier_of(const uint32_t *code, size_t code_size,
    VkShaderModuleIdentifierEXT &out)
{
    osvgpu_sha256 hash;
    static const char domain[] = "osvgpu shader module 1";
    hash.add(domain, sizeof(domain));
    const uint64_t size = code_size;
    hash.add(&size, sizeof(size));
    hash.add(code, code_size);
    uint8_t digest[32];
    hash.finish(digest);
    out.identifierSize = osvgpu_module_identifier_bytes;
    std::memset(out.identifier, 0, sizeof(out.identifier));
    std::memcpy(out.identifier, digest, sizeof(digest));
}

static void hash_shader_request(osvgpu_sha256 &hash, const osvgpu_spirv_request &request)
{
    hash.add32(request.stage);
    hash.add32(request.entry_bytes);
    hash.add(request.entry, request.entry_bytes);
    hash.add32(request.dwords);
    hash.add(request.code, size_t{request.dwords} * 4);
}

static void hash_binding(osvgpu_sha256 &hash, const VkDescriptorSetLayoutBinding &binding)
{
    hash.add32(binding.binding);
    hash.add32(binding.descriptorType);
    hash.add32(binding.descriptorCount);
    hash.add32(binding.stageFlags);
}

static void hash_push_range(osvgpu_sha256 &hash, const VkPushConstantRange &range)
{
    hash.add32(range.stageFlags);
    hash.add32(range.offset);
    hash.add32(range.size);
}

static void finish_pipeline_identifier(osvgpu_sha256 &hash, uint8_t (&out)[VK_UUID_SIZE])
{
    uint8_t digest[32];
    hash.finish(digest);
    std::memcpy(out, digest, VK_UUID_SIZE);
}

// All supported dynamic topologies are in the triangle class. Baked values
// for dynamic state do not participate in the identifier.
static void hash_graphics_input(osvgpu_sha256 &hash, const osvgpu_pipeline_raster &fixed)
{
    hash.add32(fixed.is_dynamic(OSVGPU_DYN_PRIMITIVE_TOPOLOGY) ? 0 : fixed.topology);
    hash.add32(fixed.is_dynamic(osvgpu_raster_binding_stride) ? 0 : fixed.stride);
    hash.add32(fixed.output.restart);
}

static void hash_graphics_output(osvgpu_sha256 &hash, const osvgpu_pipeline_raster &fixed)
{
    const auto &output = fixed.output;
    const auto &blend = output.blend;
    hash.add32(fixed.cull_mode);
    hash.add32(fixed.front_face);
    hash.add32(output.polygon_mode);
    hash.add32(blend.colorWriteMask);
    hash.add32(blend.blendEnable);

    const bool can_blend = blend.blendEnable || fixed.is_dynamic(osvgpu_raster_color_blend_enable);
    const bool dynamic_equation = fixed.is_dynamic(osvgpu_raster_color_blend_equation);
    bool constants = false;
    if (can_blend && !dynamic_equation) {
        uint32_t equation[6]{};
        output_blend_equation(blend.colorBlendOp, blend.srcColorBlendFactor,
            blend.dstColorBlendFactor, false, equation[0], equation[1], equation[2], constants);
        output_blend_equation(blend.alphaBlendOp, blend.srcAlphaBlendFactor,
            blend.dstAlphaBlendFactor, true, equation[3], equation[4], equation[5], constants);
        for (uint32_t value : equation) hash.add32(value);
    }
    if ((constants || (can_blend && dynamic_equation)) &&
        !fixed.is_dynamic(OSVGPU_DYN_BLEND_CONSTANTS))
        for (float value : output.constants) hash.add32(output_constant_bits(value));
}

// Bias is read only when the draw can run a depth test. Dynamic
// declarations are already part of fixed.dynamic, including when binding
// the pipeline changes which previously recorded values remain defined.
static void hash_graphics_depth_bias(osvgpu_sha256 &hash, const osvgpu_pipeline_raster &fixed)
{
    const bool dynamic_enable = fixed.is_dynamic(OSVGPU_DYN_DEPTH_BIAS_ENABLE);
    const bool dynamic_factors = fixed.is_dynamic(OSVGPU_DYN_DEPTH_BIAS);
    const bool nonzero = fixed.depth_bias_constant != 0.0f || fixed.depth_bias_slope != 0.0f ||
        fixed.depth_bias_clamp != 0.0f;
    const bool active = dynamic_enable || (fixed.depth_bias_enable && (dynamic_factors || nonzero));
    hash.add32(active);
    if (active && !dynamic_factors) {
        for (float value : {fixed.depth_bias_constant, fixed.depth_bias_slope, fixed.depth_bias_clamp}) {
            uint32_t bits;
            std::memcpy(&bits, &value, sizeof(bits));
            hash.add32(value == 0.0f ? 0 : bits);
        }
    }
}

// The caller holds sync_lock, so the modules behind requests are stable.
static void identify_graphics_pipeline(const osvgpu_spirv_request (&requests)[2],
    const VkDescriptorSetLayoutBinding (&uniforms)[2], uint32_t uniform_count,
    const osvgpu_graphics_push_layout &push_layout, const osvgpu_wddm_spirv_draw &packet,
    bool dynamic_viewport, bool dynamic_scissor, bool depth_attachment,
    uint32_t depth_compare, bool depth_write, bool depth_test, bool dynamic_depth_test, bool dynamic_depth_write,
    bool dynamic_depth_compare, const osvgpu_pipeline_raster &fixed,
    const osvgpu_pipeline_fragment_state &fragment,
    uint8_t (&out)[VK_UUID_SIZE])
{
    osvgpu_sha256 hash;
    static const char domain[] = "osvgpu graphics pipeline 7";
    hash.add(domain, sizeof(domain));
    for (const auto &request : requests) hash_shader_request(hash, request);
    hash.add32(uniform_count);
    for (uint32_t i = 0; i < uniform_count; ++i) hash_binding(hash, uniforms[i]);
    hash.add32(push_layout.count);
    for (uint32_t i = 0; i < push_layout.count; ++i)
        hash_push_range(hash, push_layout.ranges[i]);
    for (uint32_t value : packet.state.scale) hash.add32(value);
    for (uint32_t value : packet.state.offset) hash.add32(value);
    for (uint32_t value : packet.state.scissor) hash.add32(value);
    hash.add32(static_cast<uint32_t>(fixed.dynamic));
    hash.add32(static_cast<uint32_t>(fixed.dynamic >> 32));
    hash_graphics_input(hash, fixed);
    hash.add32(fixed.depth.low);
    hash.add32(fixed.depth.high);
    hash_graphics_output(hash, fixed);
    hash.add32(dynamic_viewport);
    hash.add32(dynamic_scissor);
    hash.add32(depth_attachment);
    hash.add32(depth_compare);
    hash.add32(depth_write);
    hash.add32(depth_test);
    hash.add32(dynamic_depth_test);
    hash.add32(dynamic_depth_write);
    hash.add32(dynamic_depth_compare);
    if (depth_test || dynamic_depth_test) hash_graphics_depth_bias(hash, fixed);
    hash.add32(fragment.dynamic_discard_rectangles);
    hash.add32(fragment.dynamic_discard_enable);
    hash.add32(fragment.dynamic_discard_mode);
    hash.add32(fragment.dynamic_color_write);
    hash.add32(fragment.dynamic_sample_mask);
    hash.add32(fragment.discard_enable);
    hash.add32(fragment.color_write);
    hash.add32(fragment.color_write_mask);
    hash.add32(fragment.sample_mask);
    hash.add32(fragment.discard_count);
    hash.add32(fragment.discard_mode);
    if (!fragment.dynamic_discard_rectangles)
        for (uint32_t i = 0; i < fragment.discard_count; ++i) {
            const auto &rect = fragment.discard_rectangles[i];
            hash.add32(static_cast<uint32_t>(rect.offset.x));
            hash.add32(static_cast<uint32_t>(rect.offset.y));
            hash.add32(rect.extent.width);
            hash.add32(rect.extent.height);
        }
    finish_pipeline_identifier(hash, out);
}

static void hash_pipeline_layout(osvgpu_sha256 &hash, const VkPipelineLayout_T &layout)
{
    hash.add32(layout.set_layout_count);
    for (uint32_t i = 0; i < layout.set_layout_count; ++i) {
        const auto &set = layout.set_layouts[i];
        hash.add32(set.flags);
        hash.add32(set.binding_count);
        for (uint32_t j = 0; j < set.binding_count; ++j) hash_binding(hash, set.bindings[j]);
    }
    hash.add32(layout.push_constant_range_count);
    for (uint32_t i = 0; i < layout.push_constant_range_count; ++i)
        hash_push_range(hash, layout.push_constant_ranges[i]);
}

static void identify_discard_pipeline(const VkPipelineLayout_T &layout,
    const osvgpu_spirv_request &vertex, const osvgpu_pipeline_raster &fixed,
    uint8_t (&out)[VK_UUID_SIZE])
{
    osvgpu_sha256 hash;
    static const char domain[] = "osvgpu graphics discard pipeline 1";
    hash.add(domain, sizeof(domain));
    hash_shader_request(hash, vertex);
    hash.add32(layout.flags);
    hash_pipeline_layout(hash, layout);
    hash.add32(fixed.is_dynamic(OSVGPU_DYN_PRIMITIVE_TOPOLOGY));
    hash.add32(fixed.is_dynamic(osvgpu_raster_binding_stride));
    hash.add32(fixed.is_dynamic(OSVGPU_DYN_PRIMITIVE_RESTART_ENABLE));
    hash_graphics_input(hash, fixed);
    finish_pipeline_identifier(hash, out);
}

// The application keeps the layout and the module alive during creation.
static void identify_compute_pipeline(const VkPipelineLayout_T &layout,
    const osvgpu_spirv_request &request, uint8_t (&out)[VK_UUID_SIZE])
{
    osvgpu_sha256 hash;
    static const char domain[] = "osvgpu compute pipeline 1";
    hash.add(domain, sizeof(domain));
    hash_shader_request(hash, request);
    hash_pipeline_layout(hash, layout);
    finish_pipeline_identifier(hash, out);
}

// ---------------------------------------------------------------------------
// Pipeline creation.

// Records what the queries report for one stage. `pipeline` is not published
// yet. release_pipeline() frees the copy, also after a partial failure.
static VkResult capture_executable(VkPipeline pipeline, uint32_t index,
    VkPipelineCreateFlags flags, const osvgpu_compiled_program &program)
{
    auto &executable = pipeline->introspection.executables[index];
    executable.gprs = program.gprs;
    executable.code_bytes = program.code_bytes;
    executable.local_bytes = program.local_bytes;
    if (!(flags & VK_PIPELINE_CREATE_CAPTURE_INTERNAL_REPRESENTATIONS_BIT_KHR))
        return VK_SUCCESS;
    const auto &allocator = pipeline->allocator;
    executable.code = allocator.pfnAllocation ?
        allocator.pfnAllocation(allocator.pUserData, program.code_bytes, 16,
            VK_SYSTEM_ALLOCATION_SCOPE_OBJECT) :
        std::malloc(program.code_bytes);
    if (!executable.code) return VK_ERROR_OUT_OF_HOST_MEMORY;
    std::memcpy(executable.code, program.code, program.code_bytes);
    return VK_SUCCESS;
}

static VkResult capture_graphics_introspection(VkPipeline pipeline,
    VkPipelineCreateFlags flags, const uint8_t (&identifier)[VK_UUID_SIZE],
    const osvgpu_spirv_graphics &pair)
{
    auto &info = pipeline->introspection;
    info.flags = flags;
    std::memcpy(info.identifier, identifier, VK_UUID_SIZE);
    VkResult result = capture_executable(pipeline, 0, flags, pair.vertex);
    if (result == VK_SUCCESS) result = capture_executable(pipeline, 1, flags, pair.fragment);
    if (result == VK_SUCCESS) info.executable_count = 2;
    return result;
}

static VkResult capture_compute_introspection(VkPipeline pipeline,
    VkPipelineCreateFlags flags, const VkPipelineLayout_T &layout,
    const osvgpu_spirv_request &request, const osvgpu_compiled_program &program)
{
    auto &info = pipeline->introspection;
    info.flags = flags;
    identify_compute_pipeline(layout, request, info.identifier);
    const VkResult result = capture_executable(pipeline, 0, flags, program);
    if (result == VK_SUCCESS) info.executable_count = 1;
    return result;
}

// ---------------------------------------------------------------------------
// Queries.

// Caller holds sync_lock.
static VkPipeline find_queryable_pipeline(VkDevice device, VkPipeline pipeline)
{
    const VkPipeline found = find_pipeline(device, pipeline);
    return found && !found->destroy_requested ? found : VK_NULL_HANDLE;
}

template <size_t N>
static void copy_description(char (&out)[N], const char *text)
{
    std::memset(out, 0, N);
    std::strncpy(out, text, N - 1);
}

static VKAPI_ATTR VkResult VKAPI_CALL get_pipeline_executable_properties(VkDevice device,
    const VkPipelineInfoKHR *info, uint32_t *count, VkPipelineExecutablePropertiesKHR *out)
{
    if (!device || !info || !count) return VK_ERROR_UNKNOWN;
    AcquireSRWLockShared(&device->sync_lock);
    const VkPipeline pipeline = find_queryable_pipeline(device, info->pipeline);
    const uint32_t available = pipeline ? pipeline->introspection.executable_count : 0;
    const bool graphics = pipeline && pipeline->graphics;
    ReleaseSRWLockShared(&device->sync_lock);
    if (!pipeline) return VK_ERROR_UNKNOWN;
    if (!out) {
        *count = available;
        return VK_SUCCESS;
    }
    const uint32_t written = *count < available ? *count : available;
    for (uint32_t i = 0; i < written; ++i) {
        // sType and pNext belong to the caller.
        const uint32_t kind = !graphics ? 2 : i;
        static constexpr VkShaderStageFlagBits stages[] = {VK_SHADER_STAGE_VERTEX_BIT,
            VK_SHADER_STAGE_FRAGMENT_BIT, VK_SHADER_STAGE_COMPUTE_BIT};
        static constexpr const char *names[] = {"Vertex shader", "Fragment shader",
            "Compute shader"};
        static constexpr const char *descriptions[] = {
            "SM89 vertex program from the osvgpu shader compiler",
            "SM89 fragment program from the osvgpu shader compiler",
            "SM89 compute program from the osvgpu shader compiler"};
        out[i].stages = stages[kind];
        copy_description(out[i].name, names[kind]);
        copy_description(out[i].description, descriptions[kind]);
        out[i].subgroupSize = 32; // NVIDIA warp size.
    }
    *count = written;
    return written < available ? VK_INCOMPLETE : VK_SUCCESS;
}

static bool read_executable(VkDevice device, const VkPipelineExecutableInfoKHR &info,
    VkPipelineCreateFlags &flags, osvgpu_pipeline_executable &out, bool &exists)
{
    AcquireSRWLockShared(&device->sync_lock);
    const VkPipeline pipeline = find_queryable_pipeline(device, info.pipeline);
    exists = pipeline && info.executableIndex < pipeline->introspection.executable_count;
    if (exists) {
        flags = pipeline->introspection.flags;
        out = pipeline->introspection.executables[info.executableIndex];
    }
    ReleaseSRWLockShared(&device->sync_lock);
    return pipeline != VK_NULL_HANDLE;
}

static VKAPI_ATTR VkResult VKAPI_CALL get_pipeline_executable_statistics(VkDevice device,
    const VkPipelineExecutableInfoKHR *info, uint32_t *count,
    VkPipelineExecutableStatisticKHR *out)
{
    if (!device || !info || !count) return VK_ERROR_UNKNOWN;
    VkPipelineCreateFlags flags = 0;
    osvgpu_pipeline_executable executable{};
    bool exists = false;
    if (!read_executable(device, *info, flags, executable, exists) || !exists)
        return VK_ERROR_UNKNOWN;
    const struct { const char *name, *description; uint64_t value; } statistics[] = {
        {"Register count", "General purpose registers used by one invocation", executable.gprs},
        {"Code size", "Bytes of SM89 machine code, without the program header",
            executable.code_bytes},
        {"Local memory size", "Bytes of local memory used by one invocation",
            executable.local_bytes},
    };
    // Asking without the capture flag is invalid; report nothing.
    const uint32_t available = (flags & VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR) ?
        static_cast<uint32_t>(sizeof(statistics) / sizeof(statistics[0])) : 0;
    if (!out) {
        *count = available;
        return VK_SUCCESS;
    }
    const uint32_t written = *count < available ? *count : available;
    for (uint32_t i = 0; i < written; ++i) {
        copy_description(out[i].name, statistics[i].name);
        copy_description(out[i].description, statistics[i].description);
        out[i].format = VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_UINT64_KHR;
        out[i].value = {};
        out[i].value.u64 = statistics[i].value;
    }
    *count = written;
    return written < available ? VK_INCOMPLETE : VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL get_pipeline_executable_internal_representations(
    VkDevice device, const VkPipelineExecutableInfoKHR *info, uint32_t *count,
    VkPipelineExecutableInternalRepresentationKHR *out)
{
    if (!device || !info || !count) return VK_ERROR_UNKNOWN;
    // The copy of the code belongs to the pipeline, so hold the lock while
    // writing it out.
    AcquireSRWLockShared(&device->sync_lock);
    const VkPipeline pipeline = find_queryable_pipeline(device, info->pipeline);
    if (!pipeline || info->executableIndex >= pipeline->introspection.executable_count) {
        ReleaseSRWLockShared(&device->sync_lock);
        return VK_ERROR_UNKNOWN;
    }
    const auto &executable = pipeline->introspection.executables[info->executableIndex];
    const uint32_t available = executable.code ? 1 : 0;
    VkResult result = VK_SUCCESS;
    if (!out) {
        *count = available;
    } else {
        const uint32_t written = *count < available ? *count : available;
        if (written < available) result = VK_INCOMPLETE;
        if (written) {
            copy_description(out->name, "Machine code");
            copy_description(out->description,
                "SM89 instructions of this executable, without the program header");
            out->isText = VK_FALSE;
            const size_t bytes = executable.code_bytes;
            if (!out->pData) {
                out->dataSize = bytes;
            } else {
                if (out->dataSize < bytes) result = VK_INCOMPLETE;
                else out->dataSize = bytes;
                std::memcpy(out->pData, executable.code, out->dataSize);
            }
        }
        *count = written;
    }
    ReleaseSRWLockShared(&device->sync_lock);
    return result;
}

static VKAPI_ATTR VkResult VKAPI_CALL get_pipeline_properties(VkDevice device,
    const VkPipelineInfoEXT *info, VkBaseOutStructure *out)
{
    if (!device || !info || !out ||
        out->sType != VK_STRUCTURE_TYPE_PIPELINE_PROPERTIES_IDENTIFIER_EXT)
        return VK_ERROR_UNKNOWN;
    auto *properties = reinterpret_cast<VkPipelinePropertiesIdentifierEXT *>(out);
    VkResult result = VK_ERROR_UNKNOWN;
    AcquireSRWLockShared(&device->sync_lock);
    const VkPipeline pipeline = find_queryable_pipeline(device, info->pipeline);
    // Static discard has an identifier even though it has no executables.
    if (pipeline) {
        std::memcpy(properties->pipelineIdentifier, pipeline->introspection.identifier,
            VK_UUID_SIZE);
        result = VK_SUCCESS;
    }
    ReleaseSRWLockShared(&device->sync_lock);
    return result;
}

static VKAPI_ATTR void VKAPI_CALL get_shader_module_identifier(VkDevice device,
    VkShaderModule module, VkShaderModuleIdentifierEXT *out)
{
    if (!out) return;
    out->identifierSize = 0;
    if (!device) return;
    AcquireSRWLockShared(&device->sync_lock);
    const VkShaderModule found = find_shader_module(device, module);
    if (found) shader_module_identifier_of(found->code, found->code_size, *out);
    ReleaseSRWLockShared(&device->sync_lock);
}

static VKAPI_ATTR void VKAPI_CALL get_shader_module_create_info_identifier(VkDevice device,
    const VkShaderModuleCreateInfo *info, VkShaderModuleIdentifierEXT *out)
{
    if (!out) return;
    out->identifierSize = 0;
    if (!device || !info || !info->pCode) return;
    shader_module_identifier_of(info->pCode, info->codeSize, *out);
}

// ---------------------------------------------------------------------------
// Dispatch, device creation and physical device queries.

enum osvgpu_introspection_group { introspection_executables, introspection_properties,
    introspection_identifiers };

static PFN_vkVoidFunction introspection_command(const char *name,
    osvgpu_introspection_group &group)
{
#define INTROSPECTION_PROC(vk_name, function, owner) \
    if (!std::strcmp(name, #vk_name)) { \
        group = owner; \
        return reinterpret_cast<PFN_vkVoidFunction>(function); \
    }
    INTROSPECTION_PROC(vkGetPipelineExecutablePropertiesKHR,
        get_pipeline_executable_properties, introspection_executables)
    INTROSPECTION_PROC(vkGetPipelineExecutableStatisticsKHR,
        get_pipeline_executable_statistics, introspection_executables)
    INTROSPECTION_PROC(vkGetPipelineExecutableInternalRepresentationsKHR,
        get_pipeline_executable_internal_representations, introspection_executables)
    INTROSPECTION_PROC(vkGetPipelinePropertiesEXT,
        get_pipeline_properties, introspection_properties)
    INTROSPECTION_PROC(vkGetShaderModuleIdentifierEXT,
        get_shader_module_identifier, introspection_identifiers)
    INTROSPECTION_PROC(vkGetShaderModuleCreateInfoIdentifierEXT,
        get_shader_module_create_info_identifier, introspection_identifiers)
#undef INTROSPECTION_PROC
    return nullptr;
}

// vkGetDeviceProcAddr: only for an enabled extension.
static PFN_vkVoidFunction introspection_device_proc_addr(VkDevice device, const char *name)
{
    osvgpu_introspection_group group{};
    const PFN_vkVoidFunction command = introspection_command(name, group);
    if (!command) return nullptr;
    const auto &enabled = device->introspection;
    return (group == introspection_executables ? enabled.executable_extension :
        group == introspection_properties ? enabled.properties_extension :
        enabled.identifier_extension) ? command : nullptr;
}

static bool *introspection_extension_flag(osvgpu_introspection_device &out, const char *name)
{
    if (!std::strcmp(name, VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME))
        return &out.executable_extension;
    if (!std::strcmp(name, VK_EXT_PIPELINE_PROPERTIES_EXTENSION_NAME))
        return &out.properties_extension;
    if (!std::strcmp(name, VK_EXT_SHADER_MODULE_IDENTIFIER_EXTENSION_NAME))
        return &out.identifier_extension;
    if (!std::strcmp(name, VK_EXT_PIPELINE_CREATION_CACHE_CONTROL_EXTENSION_NAME))
        return &out.cache_control_extension;
    return nullptr;
}

static bool introspection_feature_struct(VkStructureType type)
{
    return type == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR ||
        type == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_PROPERTIES_FEATURES_EXT ||
        type == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_MODULE_IDENTIFIER_FEATURES_EXT ||
        type == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_CREATION_CACHE_CONTROL_FEATURES;
}

// Called by the visitor of create_device's chain walk for every structure that
// introspection_feature_struct() names: records what the application asked for.
static void read_introspection_feature(const VkBaseInStructure &node,
    osvgpu_introspection_device &requested)
{
    switch (node.sType) {
    case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR:
        if (reinterpret_cast<const VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR &>(
                node).pipelineExecutableInfo)
            requested.executable_feature = true;
        break;
    case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_PROPERTIES_FEATURES_EXT:
        if (reinterpret_cast<const VkPhysicalDevicePipelinePropertiesFeaturesEXT &>(
                node).pipelinePropertiesIdentifier)
            requested.properties_feature = true;
        break;
    case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_MODULE_IDENTIFIER_FEATURES_EXT:
        if (reinterpret_cast<const VkPhysicalDeviceShaderModuleIdentifierFeaturesEXT &>(
                node).shaderModuleIdentifier)
            requested.identifier_feature = true;
        break;
    case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_CREATION_CACHE_CONTROL_FEATURES:
        if (reinterpret_cast<const VkPhysicalDevicePipelineCreationCacheControlFeatures &>(
                node).pipelineCreationCacheControl)
            requested.cache_control_feature = true;
        break;
    default:
        break;
    }
}

// The extensions in `out` are already marked from the enabled extension names
// and the features from the chain walk. Checks their requirements.
static VkResult resolve_introspection_device(VkPhysicalDevice physical,
    const osvgpu_introspection_device &out)
{
    const bool any_extension = out.executable_extension || out.properties_extension ||
        out.identifier_extension || out.cache_control_extension;
    if (any_extension && (!physical->instance->properties2_enabled ||
            !physical_graphics_enabled(physical)))
        return VK_ERROR_EXTENSION_NOT_PRESENT;
    if (out.identifier_extension && !out.cache_control_extension)
        return VK_ERROR_EXTENSION_NOT_PRESENT;
    if ((out.executable_feature && !out.executable_extension) ||
        (out.properties_feature && !out.properties_extension) ||
        (out.identifier_feature && !out.identifier_extension) ||
        (out.cache_control_feature && !out.cache_control_extension))
        return VK_ERROR_FEATURE_NOT_PRESENT;
    return VK_SUCCESS;
}

static void get_introspection_features(VkPhysicalDevice physical, void *chain_head)
{
    bool queried = false, graphics = false;
    for (auto *chain = static_cast<VkBaseOutStructure *>(chain_head); chain; chain = chain->pNext) {
        if (!introspection_feature_struct(chain->sType)) continue;
        if (!queried) {
            graphics = physical_graphics_enabled(physical);
            queried = true;
        }
        const VkBool32 supported = graphics ? VK_TRUE : VK_FALSE;
        if (chain->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR)
            reinterpret_cast<VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR *>(
                chain)->pipelineExecutableInfo = supported;
        else if (chain->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_PROPERTIES_FEATURES_EXT)
            reinterpret_cast<VkPhysicalDevicePipelinePropertiesFeaturesEXT *>(
                chain)->pipelinePropertiesIdentifier = supported;
        else if (chain->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_MODULE_IDENTIFIER_FEATURES_EXT)
            reinterpret_cast<VkPhysicalDeviceShaderModuleIdentifierFeaturesEXT *>(
                chain)->shaderModuleIdentifier = supported;
        else
            reinterpret_cast<VkPhysicalDevicePipelineCreationCacheControlFeatures *>(
                chain)->pipelineCreationCacheControl = supported;
    }
}

static void get_introspection_properties(void *chain_head)
{
    for (auto *chain = static_cast<VkBaseOutStructure *>(chain_head); chain; chain = chain->pNext) {
        if (chain->sType != VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_MODULE_IDENTIFIER_PROPERTIES_EXT)
            continue;
        std::memcpy(reinterpret_cast<VkPhysicalDeviceShaderModuleIdentifierPropertiesEXT *>(
            chain)->shaderModuleIdentifierAlgorithmUUID, osvgpu_module_identifier_algorithm,
            VK_UUID_SIZE);
    }
}

// vkGetInstanceProcAddr resolves a device extension command when some adapter
// of the instance offers the extension.
static PFN_vkVoidFunction introspection_instance_proc_addr(VkInstance instance,
    const char *name)
{
    osvgpu_introspection_group group{};
    const PFN_vkVoidFunction command = introspection_command(name, group);
    if (!command || !instance->properties2_enabled) return nullptr;
#if defined(OSVGPU_WDDM_FIXTURE) || defined(OSVGPU_ENABLE_PUBLIC_WDDM_DISCOVERY)
    discovery_lock_guard guard(instance->discovery_lock);
    if (discover_instance_adapters(instance) == VK_SUCCESS)
        for (uint32_t i = 0; i < instance->physical_count; ++i) {
            auto *physical = instance->physical_devices[i];
            if (physical->seen_generation == instance->adapter_generation &&
                physical_graphics_enabled(physical))
                return command;
        }
#else
    (void)instance;
#endif
    return nullptr;
}
