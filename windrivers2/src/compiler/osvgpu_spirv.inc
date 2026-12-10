/* MIT. The direct input profile is a closed SPIR-V 1.0 grammar. Validate
 * every function, including unselected entries, before handing words to Mesa.
 * Each entry is a single straight-line block with float32/vec4 constants,
 * input loads, FAdd/FSub/FMul, and output stores. IO consists of standalone
 * vec4 variables: vertex position, generic locations 0..15, fragment color 0.
 * Fragment interpolation is smooth at pixel center, with OriginUpperLeft.
 * Resource-aware pairs also admit statically addressed blocks and, with
 * sampled descriptor metadata, fragment 2D float textures and, with the
 * SampledBuffer capability, float, signed and unsigned uniform texel buffers
 * read by OpImageFetch. */
#include "compiler/spirv/spirv.h"
#include "osvgpu/wddm_compute_storage_image.h"

enum {
    SPV_MAX_WORDS = 4096, SPV_MAX_IDS = 1024, SPV_MAX_ENTRIES = 16,
    SPV_MAX_NAME = 63, SPV_POSITION = 17,
    SPV_VERTEX_INDEX = 18, SPV_INSTANCE_INDEX = 19,
    SPV_BASE_VERTEX = 20, SPV_BASE_INSTANCE = 21, SPV_DRAW_INDEX = 22,
    SPV_DEVICE_INDEX = 23, SPV_POINT_SIZE = 24,
    SPV_OUTPUT_START = 17, SPV_POINT_SIZE_SLOT = 34, SPV_DRAW_ID_START = 35,
    SPV_DEVICE_INDEX_SLOT = 40,
#ifdef OSVGPU_INTERNAL_VULKAN_MULTIVIEW
    /* The next free decoration and I/O slot after every one above: draw-ID
     * decorations are 18..22 (slots 35..39), DeviceIndex 23 (slot 40),
     * PointSize 24 (slot 34). */
    SPV_VIEW_INDEX = 25, SPV_VIEW_INDEX_SLOT = 41,
#endif
};

enum spv_kind {
    SPV_UNDEFINED, SPV_VOID, SPV_FLOAT, SPV_VEC4, SPV_FUNCTION_TYPE,
    SPV_INPUT_PTR, SPV_OUTPUT_PTR, SPV_INPUT, SPV_OUTPUT, SPV_VALUE,
    SPV_FUNCTION, SPV_LABEL, SPV_INT, SPV_VEC2, SPV_VEC3, SPV_MATRIX,
    SPV_STRUCT, SPV_RESOURCE_PTR, SPV_RESOURCE, SPV_ADDRESS, SPV_INT_VECTOR,
    SPV_IMAGE, SPV_SAMPLER, SPV_SAMPLED_IMAGE, SPV_BUFFER_IMAGE, SPV_TEXTURE_PTR,
    SPV_TEXTURE, SPV_OPAQUE_VALUE, SPV_RUNTIME_ARRAY, SPV_BOOL,
    SPV_SHARED_ARRAY, SPV_SHARED_PTR, SPV_SHARED,
    SPV_IMAGE_TEXEL_PTR, SPV_IMAGE_TEXEL,
};

struct spv_id {
    enum spv_kind kind;
    uint16_t type, owner;
    uint8_t decoration, slot, components, storage;
    bool block, has_set, has_binding, buffer_block, storage_buffer;
    uint16_t root;
    uint32_t set, binding, literal, offset, stride;
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
    bool subpass_data, has_input_attachment_index;
#endif
    const uint32_t *declaration;
};

struct spv_varyings {
    uint8_t components[16];
};

struct spv_entry {
    char name[SPV_MAX_NAME + 1];
    uint32_t function;
    uint64_t interface;
    unsigned interface_start;
    bool has_execution_mode;
    uint32_t local_size[3];
};

static int spv_read_entry(const uint32_t *words, unsigned length, uint32_t stage,
    unsigned bound, struct spv_entry *entry)
{
    if (length < 4 || !words[2] || words[2] >= bound)
        return OSVGPU_COMPILE_INVALID;
    if (words[1] != stage)
        return OSVGPU_COMPILE_UNSUPPORTED;
    entry->function = words[2];
    unsigned name_bytes = 0;
    for (unsigned i = 3; i < length; i++) {
        for (unsigned shift = 0; shift < 32; shift += 8) {
            unsigned ch = (words[i] >> shift) & 255;
            if (!ch) {
                if (!name_bytes || (words[i] >> shift))
                    return OSVGPU_COMPILE_INVALID;
                entry->interface_start = i + 1;
                return 0;
            }
            if (ch < 0x21 || ch > 0x7e || name_bytes == SPV_MAX_NAME)
                return OSVGPU_COMPILE_UNSUPPORTED;
            entry->name[name_bytes++] = (char)ch;
        }
    }
    return OSVGPU_COMPILE_INVALID;
}

static bool spv_id_is(const struct spv_id *ids, unsigned bound, uint32_t id,
    enum spv_kind kind)
{
    return id && id < bound && ids[id].kind == kind;
}

static bool spv_value_is(const struct spv_id *ids, unsigned bound, uint32_t id,
    uint32_t type, uint32_t owner)
{
    return spv_id_is(ids, bound, id, SPV_VALUE) && ids[id].type == type &&
        (!ids[id].owner || ids[id].owner == owner);
}

/* Constant operands are limited to 32-bit integers. Negative indices
 * become large unsigned values and fail the same bounds checks. */
static bool spv_index(const struct spv_id *ids, unsigned bound, uint32_t id,
    unsigned limit)
{
    return spv_value_is(ids, bound, id, id < bound ? ids[id].type : 0, 0) &&
        spv_id_is(ids, bound, ids[id].type, SPV_INT) && ids[id].literal < limit;
}

static bool spv_float_value(const struct spv_id *type)
{
    return type->kind == SPV_FLOAT || type->kind == SPV_VEC2 ||
        type->kind == SPV_VEC3 || type->kind == SPV_VEC4;
}

static bool spv_integer_value(const struct spv_id *type)
{
    return type->kind == SPV_INT || type->kind == SPV_INT_VECTOR;
}

struct spv_member {
    uint32_t offset, stride;
    bool has_offset, column_major;
};

static unsigned spv_resource_limit(unsigned storage)
{
    return storage == SpvStorageClassPushConstant ? 256 : 65536;
}

static unsigned spv_member_bytes(const struct spv_id *ids, unsigned type, unsigned stride)
{
    const struct spv_id *value = &ids[type];
    if (value->kind != SPV_MATRIX)
        return value->components * 4;
    return (value->components - 1) * stride + ids[value->type].components * 4;
}

static unsigned spv_alignment(unsigned components)
{
    return (components == 3 ? 4 : components) * 4;
}

static int spv_block_layout(const uint32_t *annotations, const uint32_t *end,
    const struct spv_id *ids, unsigned id, unsigned storage,
    struct spv_member members[32], bool relaxed)
{
    const uint32_t *block = ids[id].declaration;
    const unsigned count = (block[0] >> 16) - 2;
    const unsigned limit = spv_resource_limit(storage);
    for (const uint32_t *w = annotations; w != end; w += w[0] >> 16) {
        if ((w[0] & 65535) != SpvOpMemberDecorate || w[1] != id)
            continue;
        if (w[2] >= count) return OSVGPU_COMPILE_INVALID;
        struct spv_member *member = &members[w[2]];
        switch (w[3]) {
        case SpvDecorationOffset:
            if (member->has_offset) return OSVGPU_COMPILE_INVALID;
            member->has_offset = true;
            member->offset = w[4];
            break;
        case SpvDecorationMatrixStride:
            if (member->stride || !w[4]) return OSVGPU_COMPILE_INVALID;
            member->stride = w[4];
            break;
        case SpvDecorationColMajor:
            if (member->column_major) return OSVGPU_COMPILE_INVALID;
            member->column_major = true;
            break;
        }
    }
    for (unsigned i = 0; i < count; i++) {
        const struct spv_member *member = &members[i];
        const unsigned type = block[2 + i];
        const bool matrix = ids[type].kind == SPV_MATRIX;
        const bool runtime = ids[type].kind == SPV_RUNTIME_ARRAY;
        if (matrix && (storage == SpvStorageClassStorageBuffer || ids[id].buffer_block))
            return OSVGPU_COMPILE_UNSUPPORTED;
        if (runtime && (i + 1 != count || (storage != SpvStorageClassStorageBuffer &&
                                           storage != SpvStorageClassMax)))
            return OSVGPU_COMPILE_INVALID;
        unsigned alignment = spv_alignment(ids[matrix || runtime ? ids[type].type : type].components);
        if (matrix && storage == SpvStorageClassUniform) alignment = 16;
        if (matrix) {
            if (!member->column_major || member->stride < alignment ||
                member->stride > limit || member->stride % alignment)
                return OSVGPU_COMPILE_INVALID;
        } else if (member->stride || member->column_major) {
            return OSVGPU_COMPILE_INVALID;
        }
        const unsigned bytes = matrix ? ids[type].components * member->stride :
            spv_member_bytes(ids, type, 0);
        const bool vector = !matrix && !runtime && ids[type].components > 1;
        if (relaxed && vector && member->offset % 16 + bytes <= 16)
            alignment = 4;
        if (!member->has_offset || member->offset % alignment ||
            member->offset > limit || bytes > limit - member->offset)
            return OSVGPU_COMPILE_INVALID;
        for (unsigned j = 0; j < i; j++) {
            const unsigned other_type = block[2 + j];
            const unsigned other_bytes = ids[other_type].kind == SPV_MATRIX ?
                ids[other_type].components * members[j].stride :
                spv_member_bytes(ids, other_type, 0);
            if (member->offset < members[j].offset + other_bytes &&
                (runtime || members[j].offset < member->offset + bytes))
                return OSVGPU_COMPILE_INVALID;
        }
    }
    return 0;
}

static bool spv_record_load(struct osvgpu_spirv_resources *resources,
    const struct spv_id *root, unsigned offset, unsigned bytes, unsigned first_slot)
{
    const bool push = root->storage == SpvStorageClassPushConstant;
    unsigned slot = osvgpu_cbuf_slot(resources, push, root->set, root->binding);
    if (slot == OSVGPU_SPIRV_GRAPHICS_CBUFS) {
        const unsigned limit = OSVGPU_SPIRV_GRAPHICS_CBUFS - !!resources->draw_ids;
        for (slot = first_slot; slot < limit; slot++)
            if (!resources->slot[slot].bytes) break;
        if (slot == limit) return false;
        resources->slot[slot] = (struct osvgpu_spirv_cbuf){
            .set = root->set, .binding = root->binding, .offset = offset,
            .bytes = bytes, .push_constant = push,
        };
    } else {
        struct osvgpu_spirv_cbuf *range = &resources->slot[slot];
        unsigned end = range->offset + range->bytes;
        if (offset + bytes > end) end = offset + bytes;
        if (offset < range->offset) range->offset = offset;
        range->bytes = end - range->offset;
    }
    return true;
}

static bool spv_record_storage(struct osvgpu_spirv_compute_profile *profile,
    const struct spv_id *root, const struct spv_id *addr, unsigned bytes, unsigned access)
{
    unsigned slot = 0;
    for (; slot < profile->storage_count; ++slot)
        if (profile->storage[slot].set == root->set &&
            profile->storage[slot].binding == root->binding)
            break;
    if (slot == OSVGPU_SPIRV_COMPUTE_STORAGE_SLOTS ||
        profile->access_count == OSVGPU_SPIRV_COMPUTE_ACCESSES)
        return false;
    if (slot == profile->storage_count) {
        profile->storage[slot] = (struct osvgpu_spirv_descriptor){root->set, root->binding};
        ++profile->storage_count;
    }
    profile->accesses[profile->access_count++] = (struct osvgpu_spirv_storage_access){
        slot, access, addr->offset, bytes, addr->stride,
    };
    if (addr->stride) profile->flags |= OSVGPU_SPIRV_COMPUTE_DYNAMIC_ADDRESS;
    return true;
}

static unsigned spv_compute_builtin(unsigned builtin)
{
    switch (builtin) {
    case SpvBuiltInGlobalInvocationId: return 1;
    case SpvBuiltInLocalInvocationId: return 2;
    case SpvBuiltInWorkgroupId: return 3;
    case SpvBuiltInNumWorkgroups: return 4;
    case SpvBuiltInSubgroupSize: return 5;
    case SpvBuiltInNumSubgroups: return 6;
    case SpvBuiltInSubgroupId: return 7;
    case SpvBuiltInSubgroupLocalInvocationId: return 8;
    default: return 0;
    }
}

#include "osvgpu_spirv_non_semantic.inc"

static int validate_direct_spirv(const struct osvgpu_spirv_request *in, const char *name,
    uint32_t *inputs, uint32_t *outputs, struct osvgpu_spirv_resources *resources,
    bool sampled, struct spv_varyings *varyings, struct osvgpu_spirv_compute_profile *compute)
{
    const uint32_t *code = in->code;
    const unsigned bound = code[3];
    if (code[0] != SpvMagicNumber || !bound || code[4])
        return OSVGPU_COMPILE_INVALID;

    const bool images = compute && compute->abi == OSVGPU_SPIRV_COMPUTE_IMAGE_PROFILE_ABI;
    const bool general = images || (compute && compute->abi == OSVGPU_SPIRV_COMPUTE_GENERAL_PROFILE_ABI);
    const uint32_t version = code[1];
    if ((version != 0x00010000 && !(compute && version == 0x00010300) &&
            !(general && (version == 0x00010100 || version == 0x00010200))) ||
        bound > SPV_MAX_IDS)
        return OSVGPU_COMPILE_UNSUPPORTED;

    const bool fragment = in->stage == OSVGPU_SPIRV_FRAGMENT;
    const bool relaxed = general || version == 0x00010300;
    unsigned shared_bytes = 0;
    struct spv_id ids[SPV_MAX_IDS] = {0};
    struct spv_entry entries[SPV_MAX_ENTRIES] = {0};
    const uint32_t *entry_words[SPV_MAX_ENTRIES];
    unsigned entry_count = 0, function_count = 0;
    uint32_t types[SPV_SAMPLED_IMAGE + 1] = {0};
    uint32_t owner = 0;
    uint64_t io_slots = 0, used = 0, written = 0;
    bool in_block = false, returned = false, function_section = false;
    bool found = false;
    const uint32_t *annotations = NULL, *annotation_end = NULL;
    struct osvgpu_spirv_resources reads = {0};

    /* Validate instruction bounds before inspecting the module preamble. */
    for (unsigned at = 5; at < in->dwords;) {
        const unsigned length = code[at] >> 16;
        if (!length || length > in->dwords - at)
            return OSVGPU_COMPILE_INVALID;
        at += length;
    }
    if (in->dwords < 10)
        return OSVGPU_COMPILE_INVALID;
    /* The sampled profile may also declare SampledBuffer, after Shader. */
    const bool sampled_buffer = sampled && in->dwords >= 12 &&
        code[7] == ((2u << 16) | SpvOpCapability) &&
        code[8] == SpvCapabilitySampledBuffer;
    if (code[5] != ((2u << 16) | SpvOpCapability) ||
        code[6] != SpvCapabilityShader)
        return OSVGPU_COMPILE_UNSUPPORTED;
    unsigned preamble = sampled_buffer ? 9 : 7;
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
    bool input_attachment = false;
#endif
#ifdef OSVGPU_INTERNAL_VULKAN_MULTIVIEW
    bool multiview = false;
#endif
#if defined(OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS) || defined(OSVGPU_INTERNAL_VULKAN_MULTIVIEW)
    /* The two optional capabilities may follow in either order. */
    for (; in->dwords - preamble >= 2 &&
           code[preamble] == ((2u << 16) | SpvOpCapability); preamble += 2) {
        const unsigned capability = code[preamble + 1];
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
        if (capability == SpvCapabilityInputAttachment && sampled && fragment && !input_attachment) {
            input_attachment = true;
            continue;
        }
#endif
#ifdef OSVGPU_INTERNAL_VULKAN_MULTIVIEW
        if (capability == SpvCapabilityMultiView && resources && !compute && !multiview &&
            in->size == sizeof(struct osvgpu_spirv_view_request)) {
            multiview = true;
            continue;
        }
#endif
        break;
    }
#endif
#ifdef OSVGPU_INTERNAL_VULKAN_MULTIVIEW
    if (multiview) {
        static const char extension[] = "SPV_KHR_multiview";
        const unsigned length = 1 + (sizeof(extension) + 3) / 4;
        if (in->dwords - preamble >= length &&
            code[preamble] == ((length << 16) | SpvOpExtension) &&
            !memcmp(code + preamble + 1, extension, sizeof(extension)))
            preamble += length;
    }
#endif
    const bool subgroup = compute && code[1] == 0x00010300 &&
        code[7] == ((2u << 16) | SpvOpCapability) && code[8] == SpvCapabilityGroupNonUniform;
    if (subgroup) preamble += 2;
    if (images && !subgroup && in->dwords - preamble >= 5 &&
        code[preamble] == ((2u << 16) | SpvOpCapability) &&
        code[preamble + 1] == SpvCapabilityStorageImageExtendedFormats)
        preamble += 2;
    static const char storage_extension[] = "SPV_KHR_storage_buffer_storage_class";
    const unsigned extension_words = (sizeof(storage_extension) + 3u) / 4u;
    const bool storage_extension_declared = general && in->dwords >= preamble + extension_words + 4 &&
        code[preamble] == (((1u + extension_words) << 16) | SpvOpExtension) &&
        !memcmp(code + preamble + 1, storage_extension, sizeof(storage_extension));
    if (storage_extension_declared) {
        const unsigned padding = extension_words * 4u - sizeof(storage_extension);
        const char *end = (const char *)(code + preamble + 1) + sizeof(storage_extension);
        for (unsigned i = 0; i < padding; ++i)
            if (end[i]) return OSVGPU_COMPILE_INVALID;
        preamble += extension_words + 1;
    }
    const bool storage_buffer_class = compute && (version == 0x00010300 || storage_extension_declared);
    bool draw_parameters = false;
    if (resources && !fragment && !compute && in->dwords - preamble >= 2 &&
        code[preamble] == ((2u << 16) | SpvOpCapability) &&
        code[preamble + 1] == SpvCapabilityDrawParameters) {
        static const char extension[] = "SPV_KHR_shader_draw_parameters";
        const unsigned words = (sizeof(extension) + 3) / 4;
        preamble += 2;
        if (in->dwords - preamble < words + 1 ||
            code[preamble] != (((words + 1) << 16) | SpvOpExtension) ||
            memcmp(code + preamble + 1, extension, sizeof(extension)))
            return OSVGPU_COMPILE_UNSUPPORTED;
        preamble += words + 1;
        draw_parameters = true;
    }
    bool device_group = false;
    if (!draw_parameters && in->dwords - preamble >= 2 &&
        code[preamble] == ((2u << 16) | SpvOpCapability) &&
        code[preamble + 1] == SpvCapabilityDeviceGroup) {
        static const char extension[] = "SPV_KHR_device_group";
        const unsigned words = (sizeof(extension) + 3) / 4;
        preamble += 2;
        if (in->dwords - preamble < words + 1 ||
            code[preamble] != (((words + 1) << 16) | SpvOpExtension) ||
            memcmp(code + preamble + 1, extension, sizeof(extension)))
            return OSVGPU_COMPILE_UNSUPPORTED;
        preamble += words + 1;
        device_group = true;
    }
    if (in->dwords - preamble < 3 ||
        code[preamble] != ((3u << 16) | SpvOpMemoryModel) ||
        code[preamble + 1] != SpvAddressingModelLogical ||
        code[preamble + 2] != SpvMemoryModelGLSL450)
        return OSVGPU_COMPILE_UNSUPPORTED;

    enum { ENTRY_POINTS, MODES, DECORATIONS, GLOBALS, FUNCTIONS } section = ENTRY_POINTS;
    for (unsigned at = preamble + 3; at < in->dwords;) {
        const uint32_t *w = code + at;
        const unsigned n = w[0] >> 16;
        const unsigned op = w[0] & 65535;
        at += n;

#define REQUIRE(test) do { if (!(test)) return OSVGPU_COMPILE_INVALID; } while (0)
#define IS(id, kind) spv_id_is(ids, bound, id, kind)
#define VALUE(id, type) spv_value_is(ids, bound, id, type, owner)
        if (op == SpvOpEntryPoint) {
            REQUIRE(section == ENTRY_POINTS);
            if (entry_count == (compute ? 1 : SPV_MAX_ENTRIES))
                return OSVGPU_COMPILE_UNSUPPORTED;
            struct spv_entry *entry = &entries[entry_count];
            int status = spv_read_entry(w, n, in->stage, bound, entry);
            if (status) return status;
            for (unsigned i = 0; i < entry_count; i++) {
                REQUIRE(entries[i].function != entry->function);
                REQUIRE(strcmp(entries[i].name, entry->name));
            }
            found |= !strcmp(entry->name, name);
            entry_words[entry_count++] = w;
            continue;
        }
        if (op == SpvOpExecutionMode) {
            REQUIRE(n >= 3 && section <= MODES);
            if (compute) {
                REQUIRE(n == 6 && w[2] == SpvExecutionModeLocalSize);
                REQUIRE(w[3] && w[3] <= 1024 && w[4] && w[4] <= 1024 &&
                    w[5] && w[5] <= 64 && w[3] * w[4] * w[5] <= 1024);
            } else {
                if (!fragment || w[2] != SpvExecutionModeOriginUpperLeft)
                    return OSVGPU_COMPILE_UNSUPPORTED;
                REQUIRE(n == 3);
            }
            unsigned i = 0;
            while (i < entry_count && entries[i].function != w[1]) i++;
            REQUIRE(i < entry_count && !entries[i].has_execution_mode);
            entries[i].has_execution_mode = true;
            if (compute) memcpy(entries[i].local_size, w + 3, sizeof(entries[i].local_size));
            section = MODES;
            continue;
        }
        if (op == SpvOpDecorate || op == SpvOpMemberDecorate) {
            REQUIRE(n >= 3 && section <= DECORATIONS && w[1] && w[1] < bound);
            section = DECORATIONS;
            if (!annotations) annotations = w;
            annotation_end = w + n;
            struct spv_id *target = &ids[w[1]];
            if (op == SpvOpMemberDecorate) {
                if (!resources) return OSVGPU_COMPILE_UNSUPPORTED;
                REQUIRE(n >= 4);
                switch (w[3]) {
                case SpvDecorationOffset:
                case SpvDecorationMatrixStride: REQUIRE(n == 5); break;
                case SpvDecorationColMajor: REQUIRE(n == 4); break;
                default: return OSVGPU_COMPILE_UNSUPPORTED;
                }
            } else if (w[2] == SpvDecorationLocation || w[2] == SpvDecorationBuiltIn) {
                REQUIRE(n == 4 && !target->decoration);
                if (device_group && w[2] == SpvDecorationBuiltIn && w[3] == SpvBuiltInDeviceIndex)
                    target->decoration = SPV_DEVICE_INDEX;
                else if (compute) {
                    REQUIRE(w[2] == SpvDecorationBuiltIn);
                    REQUIRE((target->decoration = spv_compute_builtin(w[3])) != 0);
                } else if (w[2] == SpvDecorationLocation && w[3] < 16)
                    target->decoration = w[3] + 1;
                else if (w[2] == SpvDecorationBuiltIn && w[3] == SpvBuiltInPosition)
                    target->decoration = SPV_POSITION;
                else if (!fragment && w[2] == SpvDecorationBuiltIn && w[3] == SpvBuiltInPointSize)
                    target->decoration = SPV_POINT_SIZE;
                else if (resources && w[2] == SpvDecorationBuiltIn && w[3] == SpvBuiltInVertexIndex)
                    target->decoration = SPV_VERTEX_INDEX;
                else if (resources && w[2] == SpvDecorationBuiltIn && w[3] == SpvBuiltInInstanceIndex)
                    target->decoration = SPV_INSTANCE_INDEX;
                else if (draw_parameters && w[2] == SpvDecorationBuiltIn && w[3] == SpvBuiltInBaseVertex)
                    target->decoration = SPV_BASE_VERTEX;
                else if (draw_parameters && w[2] == SpvDecorationBuiltIn && w[3] == SpvBuiltInBaseInstance)
                    target->decoration = SPV_BASE_INSTANCE;
                else if (draw_parameters && w[2] == SpvDecorationBuiltIn && w[3] == SpvBuiltInDrawIndex)
                    target->decoration = SPV_DRAW_INDEX;
#ifdef OSVGPU_INTERNAL_VULKAN_MULTIVIEW
                else if (multiview && w[2] == SpvDecorationBuiltIn && w[3] == SpvBuiltInViewIndex)
                    target->decoration = SPV_VIEW_INDEX;
#endif
                else
                    return OSVGPU_COMPILE_UNSUPPORTED;
            } else {
                if (!resources) return OSVGPU_COMPILE_UNSUPPORTED;
                switch (w[2]) {
#ifdef OSVGPU_INTERNAL_VULKAN_MULTIVIEW
                case SpvDecorationFlat:
                    REQUIRE(multiview && fragment && n == 3 &&
                        target->decoration == SPV_VIEW_INDEX);
                    break;
#endif
                case SpvDecorationArrayStride:
                    REQUIRE(compute && n == 4 && !target->stride && w[3] && w[3] <= 65536);
                    target->stride = w[3];
                    break;
                case SpvDecorationBufferBlock:
                    REQUIRE(compute && n == 3 && !target->block);
                    target->buffer_block = true;
                    /* fall through */
                case SpvDecorationBlock:
                    REQUIRE(n == 3 && !target->block);
                    target->block = true;
                    break;
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
                case SpvDecorationInputAttachmentIndex:
                    REQUIRE(input_attachment && n == 4 && !target->has_input_attachment_index &&
                        w[3] < OSVGPU_SPIRV_INPUT_ATTACHMENT_SLOTS);
                    target->has_input_attachment_index = true;
                    break;
#endif
                case SpvDecorationDescriptorSet:
                    REQUIRE(n == 4 && !target->has_set);
                    target->has_set = true;
                    target->set = w[3];
                    break;
                case SpvDecorationBinding:
                    REQUIRE(n == 4 && !target->has_binding);
                    target->has_binding = true;
                    target->binding = w[3];
                    break;
                default: return OSVGPU_COMPILE_UNSUPPORTED;
                }
            }
            continue;
        }

        if (op == SpvOpFunction && !function_section) {
            REQUIRE(entry_count);
            for (unsigned id = 1; id < bound; id++) {
                REQUIRE(!ids[id].decoration || IS(id, SPV_INPUT) || IS(id, SPV_OUTPUT));
                REQUIRE(!ids[id].block || IS(id, SPV_STRUCT));
                REQUIRE(!ids[id].stride || IS(id, SPV_RUNTIME_ARRAY));
                REQUIRE(!(ids[id].has_set || ids[id].has_binding) ||
                    IS(id, SPV_RESOURCE) || IS(id, SPV_TEXTURE));
            }
            for (const uint32_t *d = annotations; d != annotation_end; d += d[0] >> 16) {
                if ((d[0] & 65535) != SpvOpMemberDecorate) continue;
                REQUIRE(IS(d[1], SPV_STRUCT));
                REQUIRE(d[2] < (ids[d[1]].declaration[0] >> 16) - 2);
            }
            for (unsigned i = 0; i < entry_count; i++) {
                struct spv_entry *entry = &entries[i];
                const uint32_t *header = entry_words[i];
                REQUIRE(entry->has_execution_mode == (fragment || compute != NULL));
                for (unsigned j = entry->interface_start; j < (header[0] >> 16); j++) {
                    uint32_t id = header[j];
                    REQUIRE(IS(id, SPV_INPUT) || IS(id, SPV_OUTPUT));
                    uint64_t slot = UINT64_C(1) << ids[id].slot;
                    REQUIRE(!(entry->interface & slot));
                    entry->interface |= slot;
                }
            }
            function_section = true;
            section = FUNCTIONS;
        } else if (!function_section) {
            section = GLOBALS;
        }

        enum spv_kind kind;
        uint32_t result, type = 0;
        switch (op) {
        case SpvOpTypeVoid:
            REQUIRE(n == 2); kind = SPV_VOID; result = w[1]; break;
        case SpvOpTypeBool:
            REQUIRE(subgroup && n == 2 && !function_section);
            kind = SPV_BOOL; result = w[1]; break;
        case SpvOpTypeFloat:
            REQUIRE(n == 3);
            if (w[2] != 32) return OSVGPU_COMPILE_UNSUPPORTED;
            REQUIRE(IS(w[1], SPV_UNDEFINED));
            ids[w[1]].components = 1;
            kind = SPV_FLOAT; result = w[1]; break;
        case SpvOpTypeInt:
            if (!resources && !fragment) return OSVGPU_COMPILE_UNSUPPORTED;
            REQUIRE(n == 4 && w[3] <= 1 && !function_section);
            if (w[2] != 32) return OSVGPU_COMPILE_UNSUPPORTED;
            REQUIRE(IS(w[1], SPV_UNDEFINED));
            ids[w[1]].components = 1;
            ids[w[1]].literal = w[3];
            kind = SPV_INT; result = w[1]; break;
        case SpvOpTypeVector:
            REQUIRE(n == 4);
            if ((!IS(w[2], SPV_FLOAT) && !((resources || fragment) && IS(w[2], SPV_INT))) ||
                w[3] < 2 || w[3] > 4 || (!resources && w[3] != 4))
                return OSVGPU_COMPILE_UNSUPPORTED;
            REQUIRE(IS(w[1], SPV_UNDEFINED) && !function_section);
            ids[w[1]].components = w[3];
            kind = IS(w[2], SPV_INT) ? SPV_INT_VECTOR :
                w[3] == 4 ? SPV_VEC4 : w[3] == 3 ? SPV_VEC3 : SPV_VEC2;
            result = w[1]; type = w[2]; break;
        case SpvOpTypeMatrix:
            if (!resources) return OSVGPU_COMPILE_UNSUPPORTED;
            REQUIRE(n == 4 && IS(w[1], SPV_UNDEFINED) && !function_section);
            REQUIRE(IS(w[2], SPV_VEC2) || IS(w[2], SPV_VEC3) || IS(w[2], SPV_VEC4));
            REQUIRE(w[3] >= 2 && w[3] <= 4);
            ids[w[1]].components = w[3];
            kind = SPV_MATRIX; type = w[2]; result = w[1]; break;
        case SpvOpTypeArray: {
            REQUIRE(general && n == 4 && !function_section && IS(w[1], SPV_UNDEFINED));
            REQUIRE(IS(w[2], SPV_INT) || IS(w[2], SPV_FLOAT));
            REQUIRE(IS(w[3], SPV_VALUE) && IS(ids[w[3]].type, SPV_INT) &&
                ids[w[3]].literal > 0 && ids[w[3]].literal <= 48 * 1024 / 4);
            ids[w[1]].literal = ids[w[3]].literal;
            kind = SPV_SHARED_ARRAY; result = w[1]; type = w[2]; break;
        }
        case SpvOpTypeRuntimeArray: {
            REQUIRE(compute && n == 3 && !function_section && IS(w[1], SPV_UNDEFINED));
            REQUIRE(w[2] < bound && (spv_float_value(&ids[w[2]]) || spv_integer_value(&ids[w[2]])));
            const unsigned alignment = spv_alignment(ids[w[2]].components);
            REQUIRE(ids[w[1]].stride && ids[w[1]].stride % alignment == 0);
            kind = SPV_RUNTIME_ARRAY; result = w[1]; type = w[2]; break;
        }
        case SpvOpTypeStruct: {
            if (!resources || n < 3 || n > 34) return OSVGPU_COMPILE_UNSUPPORTED;
            REQUIRE(IS(w[1], SPV_UNDEFINED) && !function_section);
            if (!ids[w[1]].block) return OSVGPU_COMPILE_UNSUPPORTED;
            for (unsigned i = 2; i < n; i++) {
                REQUIRE(w[i] && w[i] < bound);
                if (!spv_float_value(&ids[w[i]]) && !IS(w[i], SPV_MATRIX) &&
                    !(compute && (spv_integer_value(&ids[w[i]]) || IS(w[i], SPV_RUNTIME_ARRAY))))
                    return OSVGPU_COMPILE_UNSUPPORTED;
            }
            ids[w[1]].declaration = w;
            struct spv_member layout[32] = {0};
            /* Validate even unused types. Variables apply their storage
             * class's stricter alignment or range below. */
            int status = spv_block_layout(annotations, annotation_end,
                ids, w[1], SpvStorageClassMax, layout, relaxed);
            if (status) return status;
            kind = SPV_STRUCT; result = w[1]; break;
        }
        case SpvOpTypeFunction:
            if (n != 3) return OSVGPU_COMPILE_UNSUPPORTED;
            REQUIRE(IS(w[2], SPV_VOID));
            kind = SPV_FUNCTION_TYPE; result = w[1]; break;
        case SpvOpTypeImage: {
            if (!sampled && !images) return OSVGPU_COMPILE_UNSUPPORTED;
            REQUIRE(!function_section && n == 9 && IS(w[1], SPV_UNDEFINED));
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
            if (sampled && w[3] == SpvDimSubpassData) {
                REQUIRE(IS(w[2], SPV_FLOAT) && input_attachment && !w[4] && !w[5] && !w[6] &&
                    w[7] == 2 && w[8] == SpvImageFormatUnknown);
                ids[w[1]].subpass_data = true;
                kind = SPV_IMAGE; result = w[1]; type = w[2]; break;
            }
#endif
            if (images) {
                /* Compute storage images (image profile): 2D, nonsampled, one of the storage formats. */
                if (w[3] != SpvDim2D || w[4] != 0 || w[5] || w[6])
                    return OSVGPU_COMPILE_UNSUPPORTED;
                const struct osvgpu_storage_image_format format = osvgpu_storage_image_format(w[8]);
                REQUIRE(w[7] == 2 && format.bytes);
                if (format.type_code == 3 || format.type_code == 4) {
                    REQUIRE(IS(w[2], SPV_INT) && ids[w[2]].literal == (format.type_code == 3));
                } else {
                    REQUIRE(IS(w[2], SPV_FLOAT));
                }
                ids[w[1]].literal = w[8];
                kind = SPV_IMAGE; result = w[1]; type = w[2]; break;
            }
            /* A texel buffer or a sampled 2D image may also hold signed or unsigned integers. */
            REQUIRE(IS(w[2], SPV_FLOAT) || (sampled && IS(w[2], SPV_INT)) ||
                (sampled_buffer && w[3] == SpvDimBuffer && IS(w[2], SPV_INT)));
            if (((w[3] != SpvDim2D && (IS(w[2], SPV_INT) || (w[3] != SpvDim3D && w[3] != SpvDimCube))) &&
                 !(sampled_buffer && w[3] == SpvDimBuffer)) ||
                w[4] != 0 || w[5] || w[6] ||
                w[7] != 1 || w[8] != SpvImageFormatUnknown)
                return OSVGPU_COMPILE_UNSUPPORTED;
            ids[w[1]].declaration = w;
            kind = w[3] == SpvDimBuffer ? SPV_BUFFER_IMAGE : SPV_IMAGE;
            result = w[1]; type = w[2]; break;
        }
        case SpvOpTypeSampler:
            if (!sampled) return OSVGPU_COMPILE_UNSUPPORTED;
            REQUIRE(!function_section && n == 2);
            kind = SPV_SAMPLER; result = w[1]; break;
        case SpvOpTypeSampledImage:
            if (!sampled) return OSVGPU_COMPILE_UNSUPPORTED;
            REQUIRE(!function_section && n == 3 && IS(w[2], SPV_IMAGE));
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
            REQUIRE(!ids[w[2]].subpass_data);
#endif
            kind = SPV_SAMPLED_IMAGE; result = w[1]; type = w[2]; break;

        case SpvOpTypePointer:
            REQUIRE(n == 4 && !function_section);
            if (images && w[2] == SpvStorageClassImage) {
                REQUIRE(IS(w[3], SPV_INT));
                kind = SPV_IMAGE_TEXEL_PTR; result = w[1]; type = w[3]; break;
            }
            if (general && w[2] == SpvStorageClassWorkgroup) {
                REQUIRE(IS(w[3], SPV_SHARED_ARRAY) || IS(w[3], SPV_INT) || IS(w[3], SPV_FLOAT));
                kind = SPV_SHARED_PTR; result = w[1]; type = w[3]; break;
            }
            if (resources && (w[2] == SpvStorageClassUniform ||
                              w[2] == SpvStorageClassPushConstant ||
                              (storage_buffer_class && w[2] == SpvStorageClassStorageBuffer))) {
                REQUIRE(IS(w[1], SPV_UNDEFINED) && w[3] && w[3] < bound);
                REQUIRE(spv_float_value(&ids[w[3]]) || IS(w[3], SPV_MATRIX) || IS(w[3], SPV_STRUCT) ||
                    (compute && (spv_integer_value(&ids[w[3]]) || IS(w[3], SPV_RUNTIME_ARRAY))));
                ids[w[1]].storage = w[2];
                kind = SPV_RESOURCE_PTR; result = w[1]; type = w[3]; break;
            }
            if ((sampled || images) && w[2] == SpvStorageClassUniformConstant) {
                REQUIRE(IS(w[3], SPV_IMAGE) || IS(w[3], SPV_SAMPLER) ||
                    IS(w[3], SPV_SAMPLED_IMAGE) || IS(w[3], SPV_BUFFER_IMAGE));
                kind = SPV_TEXTURE_PTR; result = w[1]; type = w[3]; break;
            }
            if (compute) {
                REQUIRE(w[2] == SpvStorageClassInput &&
                    (IS(w[3], SPV_INT) || (IS(w[3], SPV_INT_VECTOR) &&
                     ids[w[3]].components == 3 && !ids[ids[w[3]].type].literal)));
                kind = SPV_INPUT_PTR; result = w[1]; type = w[3]; break;
            }
            if (w[2] != SpvStorageClassInput && w[2] != SpvStorageClassOutput)
                return OSVGPU_COMPILE_UNSUPPORTED;
            REQUIRE(w[3] && w[3] < bound);
            const bool generic_varying = varyings &&
                (fragment ? w[2] == SpvStorageClassInput : w[2] == SpvStorageClassOutput) &&
                (IS(w[3], SPV_VEC2) || IS(w[3], SPV_VEC3));
            const bool device_index_type = device_group && w[2] == SpvStorageClassInput && IS(w[3], SPV_INT);
            const bool point_size_ptr = !fragment && w[2] == SpvStorageClassOutput &&
                IS(w[3], SPV_FLOAT);
            bool view_input = false;
#ifdef OSVGPU_INTERNAL_VULKAN_MULTIVIEW
            view_input = multiview && w[2] == SpvStorageClassInput && IS(w[3], SPV_INT);
#endif
            const bool integer_color = fragment && w[2] == SpvStorageClassOutput &&
                (IS(w[3], SPV_INT) || IS(w[3], SPV_INT_VECTOR));
            if (!device_index_type && !IS(w[3], SPV_VEC4) && !generic_varying && !point_size_ptr && !view_input &&
                !integer_color &&
                (!resources || fragment || w[2] != SpvStorageClassInput ||
                 !(IS(w[3], SPV_VEC2) || IS(w[3], SPV_VEC3) || spv_integer_value(&ids[w[3]]))))
                return OSVGPU_COMPILE_UNSUPPORTED;
            kind = w[2] == SpvStorageClassInput ? SPV_INPUT_PTR : SPV_OUTPUT_PTR;
            result = w[1]; type = w[3]; break;
        case SpvOpConstant:
            REQUIRE(n == 4 && !function_section && IS(w[2], SPV_UNDEFINED));
            REQUIRE(IS(w[1], SPV_FLOAT) || ((resources || fragment) && IS(w[1], SPV_INT)));
            ids[w[2]].literal = w[3];
            kind = SPV_VALUE; result = w[2]; type = w[1]; break;
        case SpvOpConstantComposite:
            if (compute || ((fragment || sampled) && IS(w[1], SPV_INT_VECTOR))) {
                REQUIRE(!function_section && n >= 5 && w[1] < bound && ids[w[1]].type &&
                    (spv_float_value(&ids[w[1]]) || IS(w[1], SPV_INT_VECTOR)) &&
                    ids[w[1]].components == n - 3);
                for (unsigned j = 3; j < n; ++j) REQUIRE(VALUE(w[j], ids[w[1]].type));
                kind = SPV_VALUE; result = w[2]; type = w[1]; break;
            }
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
            if (input_attachment && IS(w[1], SPV_INT_VECTOR)) {
                REQUIRE(!function_section && n == 5 && ids[w[1]].components == 2);
                for (unsigned i = 3; i < n; i++)
                    REQUIRE(VALUE(w[i], ids[w[1]].type));
                kind = SPV_VALUE; result = w[2]; type = w[1]; break;
            }
#endif
            REQUIRE(!function_section &&
                ((n == 7 && IS(w[1], SPV_VEC4)) ||
                 (sampled && n == 5 && IS(w[1], SPV_VEC2))));
            for (unsigned i = 3; i < n; i++) REQUIRE(VALUE(w[i], types[SPV_FLOAT]));
            kind = SPV_VALUE; result = w[2]; type = w[1]; break;
        case SpvOpVariable: {
            REQUIRE(n >= 4 && !function_section);
            if (general && w[3] == SpvStorageClassWorkgroup) {
                REQUIRE(n == 4 && IS(w[1], SPV_SHARED_PTR) && IS(w[2], SPV_UNDEFINED));
                const uint32_t array = ids[w[1]].type;
                REQUIRE(IS(array, SPV_SHARED_ARRAY));
                REQUIRE(ids[array].literal * 4 <= 48 * 1024 - shared_bytes);
                shared_bytes += ids[array].literal * 4;
                kind = SPV_SHARED; result = w[2]; type = array; break;
            }
            if ((sampled || images) && w[3] == SpvStorageClassUniformConstant) {
                REQUIRE(n == 4 && IS(w[1], SPV_TEXTURE_PTR) && IS(w[2], SPV_UNDEFINED));
                const struct spv_id *var = &ids[w[2]];
                REQUIRE(var->has_set && var->has_binding);
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
                REQUIRE(var->has_input_attachment_index == ids[ids[w[1]].type].subpass_data);
#endif
                if (var->set >= 32 || var->binding >= 65536)
                    return OSVGPU_COMPILE_UNSUPPORTED;
                for (unsigned id = 1; id < bound; id++)
                    if (IS(id, SPV_TEXTURE) || (IS(id, SPV_RESOURCE) && ids[id].has_set))
                        REQUIRE(ids[id].set != var->set || ids[id].binding != var->binding);
                kind = SPV_TEXTURE; result = w[2]; type = ids[w[1]].type; break;
            }
            if (resources && n == 4 && (w[3] == SpvStorageClassUniform ||
                                      w[3] == SpvStorageClassPushConstant ||
                                      (compute && w[3] == SpvStorageClassStorageBuffer))) {
                REQUIRE(IS(w[1], SPV_RESOURCE_PTR) && IS(w[2], SPV_UNDEFINED));
                const unsigned block = ids[w[1]].type;
                REQUIRE(ids[w[1]].storage == w[3] && IS(block, SPV_STRUCT));
                const bool uniform = w[3] != SpvStorageClassPushConstant;
                const bool storage_buffer = w[3] == SpvStorageClassStorageBuffer ||
                    ids[block].buffer_block;
                REQUIRE(!ids[block].buffer_block || w[3] == SpvStorageClassUniform);
                if (compute && uniform) REQUIRE(ids[w[2]].set < 32 && ids[w[2]].binding < 65536);
                struct spv_id *var = &ids[w[2]];
                REQUIRE(var->has_set == uniform && var->has_binding == uniform);
                for (unsigned id = 1; id < bound; id++) {
                    if (!IS(id, SPV_RESOURCE) || ids[id].has_set != uniform) continue;
                    REQUIRE(uniform && (ids[id].set != var->set || ids[id].binding != var->binding));
                }
                if (uniform) {
                    for (unsigned id = 1; id < bound; id++)
                        if (IS(id, SPV_TEXTURE))
                            REQUIRE(ids[id].set != var->set || ids[id].binding != var->binding);
                }
                struct spv_member layout[32] = {0};
                int status = spv_block_layout(annotations, annotation_end, ids, block, storage_buffer ? SpvStorageClassStorageBuffer : w[3], layout, relaxed);
                if (status) return status;
                var->storage = w[3];
                var->storage_buffer = storage_buffer;
                kind = SPV_RESOURCE; result = w[2]; type = block; break;
            }
            if (n != 4 || (w[3] != SpvStorageClassInput && w[3] != SpvStorageClassOutput))
                return OSVGPU_COMPILE_UNSUPPORTED;
            kind = w[3] == SpvStorageClassInput ? SPV_INPUT : SPV_OUTPUT;
            REQUIRE(IS(w[1], kind == SPV_INPUT ? SPV_INPUT_PTR : SPV_OUTPUT_PTR));
            result = w[2];
            REQUIRE(IS(result, SPV_UNDEFINED) && ids[result].decoration);
            type = ids[w[1]].type;
            unsigned decoration = ids[result].decoration;
            if (decoration == SPV_DEVICE_INDEX) {
                REQUIRE(kind == SPV_INPUT && IS(type, SPV_INT));
                ids[result].slot = SPV_DEVICE_INDEX_SLOT;
            } else if (compute) {
                REQUIRE(kind == SPV_INPUT);
                if (decoration > 4) {
                    REQUIRE(subgroup && IS(type, SPV_INT) && !ids[type].literal);
                } else {
                    REQUIRE(IS(type, SPV_INT_VECTOR));
                }
                ids[result].slot = decoration - 1;
#ifdef OSVGPU_INTERNAL_VULKAN_MULTIVIEW
            } else if (decoration == SPV_VIEW_INDEX) {
                REQUIRE(kind == SPV_INPUT && IS(type, SPV_INT));
                ids[result].slot = SPV_VIEW_INDEX_SLOT;
#endif
            } else if (decoration >= SPV_VERTEX_INDEX && decoration <= SPV_DRAW_INDEX) {
                if (fragment || kind != SPV_INPUT || !IS(type, SPV_INT))
                    return OSVGPU_COMPILE_UNSUPPORTED;
                ids[result].slot = SPV_DRAW_ID_START + decoration - SPV_VERTEX_INDEX;
            } else if (decoration == SPV_POINT_SIZE) {
                REQUIRE(kind == SPV_OUTPUT && IS(type, SPV_FLOAT));
                ids[result].slot = SPV_POINT_SIZE_SLOT;
            } else {
                if ((kind == SPV_OUTPUT && IS(type, SPV_FLOAT)) ||
                    (decoration == SPV_POSITION &&
                    (fragment || kind == SPV_INPUT || !IS(type, SPV_VEC4))) ||
                    (fragment && kind == SPV_OUTPUT &&
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
                     decoration > OSVGPU_SPIRV_INPUT_ATTACHMENT_SLOTS
#else
                     decoration != 1
#endif
                    ))
                    return OSVGPU_COMPILE_UNSUPPORTED;
                ids[result].slot = decoration - 1 + (kind == SPV_OUTPUT ? SPV_OUTPUT_START : 0);
            }
            uint64_t slot = UINT64_C(1) << ids[result].slot;
            REQUIRE(!(io_slots & slot));
            io_slots |= slot;
            break;
        }
        case SpvOpFunction:
            REQUIRE(n == 5 && !owner && IS(w[1], SPV_VOID) && IS(w[4], SPV_FUNCTION_TYPE));
            if (w[3] != SpvFunctionControlMaskNone) return OSVGPU_COMPILE_UNSUPPORTED;
            result = w[2]; kind = SPV_FUNCTION;
            owner = result;
            in_block = returned = false;
            used = written = 0;
            memset(&reads, 0, sizeof(reads));
            break;
        case SpvOpLabel:
            REQUIRE(n == 2 && owner && !in_block);
            kind = SPV_LABEL; result = w[1];
            in_block = true;
            break;
        case SpvOpAccessChain:
        case SpvOpInBoundsAccessChain: {
            if (!resources) return OSVGPU_COMPILE_UNSUPPORTED;
            REQUIRE(n >= 5 && in_block && !returned && IS(w[2], SPV_UNDEFINED));
            if (general && IS(w[3], SPV_SHARED)) {
                const unsigned array = ids[w[3]].type;
                REQUIRE(n == 5 && IS(w[1], SPV_SHARED_PTR) && ids[w[1]].type == ids[array].type &&
                    IS(w[4], SPV_VALUE) && IS(ids[w[4]].type, SPV_INT) && VALUE(w[4], ids[w[4]].type));
                if (!ids[w[4]].owner)
                    REQUIRE(ids[w[4]].literal < ids[array].literal);
                ids[w[2]].root = w[3];
                kind = SPV_ADDRESS; result = w[2]; type = ids[array].type; break;
            }
            if (compute && IS(w[3], SPV_INPUT)) {
                const unsigned vector = ids[w[3]].type;
                REQUIRE(n == 5 && IS(w[1], SPV_INPUT_PTR) &&
                    ids[w[1]].type == ids[vector].type &&
                    spv_index(ids, bound, w[4], ids[vector].components));
                ids[w[2]].root = w[3];
                kind = SPV_ADDRESS; result = w[2]; type = ids[vector].type; break;
            }
            REQUIRE(IS(w[1], SPV_RESOURCE_PTR));
            REQUIRE(IS(w[3], SPV_RESOURCE) || IS(w[3], SPV_ADDRESS));
            const struct spv_id *base = &ids[w[3]];
            REQUIRE(!base->owner || base->owner == owner);
            const unsigned root = base->root ? base->root : w[3];
            REQUIRE(IS(root, SPV_RESOURCE) && ids[w[1]].storage == ids[root].storage);
            unsigned offset = base->offset, stride = base->stride;
            type = base->type;
            for (unsigned j = 4; j < n; j++) {
                if (IS(type, SPV_STRUCT)) {
                    const uint32_t *decl = ids[type].declaration;
                    REQUIRE(spv_index(ids, bound, w[j], (decl[0] >> 16) - 2));
                    const unsigned index = ids[w[j]].literal;
                    struct spv_member layout[32] = {0};
                    int status = spv_block_layout(annotations, annotation_end,
                        ids, type, ids[root].storage_buffer ? SpvStorageClassStorageBuffer : ids[root].storage, layout, relaxed);
                    if (status) return status;
                    offset += layout[index].offset;
                    stride = layout[index].stride;
                    type = decl[2 + index];
                } else if (IS(type, SPV_RUNTIME_ARRAY)) {
                    REQUIRE(ids[root].storage_buffer && !stride && IS(w[j], SPV_VALUE) &&
                        IS(ids[w[j]].type, SPV_INT) && VALUE(w[j], ids[w[j]].type));
                    const unsigned step = ids[type].stride;
                    if (ids[w[j]].owner)
                        stride = step;
                    else {
                        REQUIRE(ids[w[j]].literal <= (UINT32_MAX - offset) / step);
                        offset += ids[w[j]].literal * step;
                    }
                    type = ids[type].type;
                } else {
                    REQUIRE(IS(type, SPV_INT_VECTOR) ||
                        IS(type, SPV_MATRIX) ||
                        (spv_float_value(&ids[type]) && ids[type].components > 1));
                    REQUIRE(spv_index(ids, bound, w[j], ids[type].components));
                    const unsigned delta = ids[w[j]].literal * (IS(type, SPV_MATRIX) ? stride : 4);
                    REQUIRE(delta <= UINT32_MAX - offset);
                    offset += delta;
                    type = ids[type].type;
                    if (!ids[root].storage_buffer) stride = 0;
                }
            }
            REQUIRE(type == ids[w[1]].type);
            ids[w[2]].root = root;
            ids[w[2]].offset = offset;
            ids[w[2]].stride = stride;
            kind = SPV_ADDRESS; result = w[2]; break;
        }
        case SpvOpLoad:
            REQUIRE(n == 4 && in_block && !returned);
            if (IS(w[3], SPV_TEXTURE)) {
                REQUIRE((sampled || images) && ids[w[3]].type == w[1] && IS(w[2], SPV_UNDEFINED));
                ids[w[2]].root = w[3];
                kind = SPV_OPAQUE_VALUE; result = w[2]; type = w[1]; break;
            }
            unsigned input = w[3];
            if (compute && IS(input, SPV_ADDRESS) && IS(ids[input].root, SPV_INPUT)) {
                REQUIRE(ids[input].owner == owner && ids[input].type == w[1]);
                input = ids[input].root;
            }
            if (IS(w[3], SPV_ADDRESS) && input == w[3]) {
                REQUIRE(resources && ids[w[3]].owner == owner && ids[w[3]].type == w[1]);
                const struct spv_id *addr = &ids[w[3]];
                const struct spv_id *root = &ids[addr->root];
                if (general && root->kind == SPV_SHARED) {
                    kind = SPV_VALUE; result = w[2]; type = w[1]; break;
                }
                unsigned bytes = spv_member_bytes(ids, w[1], addr->stride);
                unsigned limit = root->storage_buffer ? UINT32_MAX : spv_resource_limit(root->storage);
                REQUIRE(bytes && addr->offset <= limit && bytes <= limit - addr->offset);
                if (root->storage_buffer) {
                    REQUIRE(compute && ids[w[1]].kind != SPV_MATRIX);
                    if (!spv_record_storage(compute, root, addr, bytes, OSVGPU_SPIRV_COMPUTE_READ))
                        return OSVGPU_COMPILE_UNSUPPORTED;
                } else if (!spv_record_load(&reads, root, addr->offset, bytes, compute ? 1 : 0)) {
                    return OSVGPU_COMPILE_UNSUPPORTED;
                }
            } else {
                REQUIRE(IS(input, SPV_INPUT) && (input != w[3] || ids[input].type == w[1]));
                unsigned slot = ids[input].slot;
                used |= UINT64_C(1) << slot;
                if (slot == SPV_DEVICE_INDEX_SLOT) {
                    // The singleton device index is lowered independently of user I/O.
                } else if (compute) {
                    compute->reads_num_workgroups |= slot == spv_compute_builtin(SpvBuiltInNumWorkgroups) - 1;
#ifdef OSVGPU_INTERNAL_VULKAN_MULTIVIEW
                } else if (slot == SPV_VIEW_INDEX_SLOT) {
                    REQUIRE(multiview);
#endif
                } else if (resources && slot >= SPV_DRAW_ID_START) {
                    if (reads.slot[OSVGPU_SPIRV_DRAW_CBUF].bytes)
                        return OSVGPU_COMPILE_UNSUPPORTED;
                    reads.draw_ids |= 1u << (slot - SPV_DRAW_ID_START);
                } else if (resources) {
                    const struct spv_id *input = &ids[w[1]];
                    unsigned format = OSVGPU_SPIRV_INPUT_FLOAT;
                    if (spv_integer_value(input)) {
                        const struct spv_id *scalar = input->type ? &ids[input->type] : input;
                        format = scalar->literal ? OSVGPU_SPIRV_INPUT_SINT : OSVGPU_SPIRV_INPUT_UINT;
                    }
                    reads.inputs[slot] = (struct osvgpu_spirv_input){input->components, format};
                }
            }
            kind = SPV_VALUE; result = w[2]; type = w[1]; break;
        case SpvOpSampledImage:
            if (!sampled) return OSVGPU_COMPILE_UNSUPPORTED;
            REQUIRE(n == 5 && in_block && !returned && IS(w[1], SPV_SAMPLED_IMAGE));
            REQUIRE(IS(w[3], SPV_OPAQUE_VALUE) && ids[w[3]].owner == owner &&
                ids[w[3]].type == ids[w[1]].type);
            REQUIRE(IS(w[4], SPV_OPAQUE_VALUE) && ids[w[4]].owner == owner &&
                IS(ids[w[4]].type, SPV_SAMPLER));
            kind = SPV_OPAQUE_VALUE; result = w[2]; type = w[1]; break;
        case SpvOpImageTexelPointer: {
            REQUIRE(images && n == 6 && in_block && !returned &&
                IS(w[1], SPV_IMAGE_TEXEL_PTR) && IS(w[2], SPV_UNDEFINED) &&
                IS(w[3], SPV_TEXTURE) && IS(ids[w[3]].type, SPV_IMAGE));
            const struct spv_id *image = &ids[ids[w[3]].type];
            REQUIRE((image->literal == SpvImageFormatR32i || image->literal == SpvImageFormatR32ui) &&
                ids[w[1]].type == image->type &&
                IS(w[4], SPV_VALUE) && IS(ids[w[4]].type, SPV_INT_VECTOR) &&
                ids[ids[w[4]].type].components == 2 && VALUE(w[4], ids[w[4]].type) &&
                spv_index(ids, bound, w[5], 1));
            ids[w[2]].root = w[3];
            kind = SPV_IMAGE_TEXEL; result = w[2]; type = image->type; break;
        }
        case SpvOpAtomicIAdd: {
            /* One case for both profiles: image texel pointers (storage-image atomics) here,
             * storage-buffer addresses (subgroup BASIC preview) below. */
            if (n == 7 && IS(w[3], SPV_IMAGE_TEXEL)) {
                REQUIRE(images && n == 7 && in_block && !returned && IS(w[1], SPV_INT) &&
                    IS(w[3], SPV_IMAGE_TEXEL) && ids[w[3]].type == w[1] &&
                    spv_index(ids, bound, w[4], SpvScopeDevice + 1) &&
                    ids[w[4]].literal == SpvScopeDevice && spv_index(ids, bound, w[5], 1) &&
                    VALUE(w[6], w[1]));
                const struct spv_id *image = &ids[ids[w[3]].root];
                const unsigned format = ids[image->type].literal;
                if (!spv_record_storage(compute, image, image, format, OSVGPU_SPIRV_COMPUTE_IMAGE |
                        OSVGPU_SPIRV_COMPUTE_IMAGE_ATOMIC | OSVGPU_SPIRV_COMPUTE_READ | OSVGPU_SPIRV_COMPUTE_WRITE))
                    return OSVGPU_COMPILE_UNSUPPORTED;
                kind = SPV_VALUE; result = w[2]; type = w[1]; break;
            }
            REQUIRE(subgroup && n == 7 && in_block && !returned && IS(w[1], SPV_INT) &&
                IS(w[3], SPV_ADDRESS) && VALUE(w[6], w[1]));
            const struct spv_id *addr = &ids[w[3]];
            const struct spv_id *root = &ids[addr->root];
            REQUIRE(addr->type == w[1] && addr->owner == owner && root->storage_buffer &&
                !(addr->offset % 4) && !(addr->stride % 4));
            REQUIRE(spv_index(ids, bound, w[4], SpvScopeSubgroup + 1) &&
                ids[w[4]].literal == SpvScopeSubgroup &&
                spv_index(ids, bound, w[5], 1));
            if (!spv_record_storage(compute, root, addr, 4,
                    OSVGPU_SPIRV_COMPUTE_READ | OSVGPU_SPIRV_COMPUTE_WRITE))
                return OSVGPU_COMPILE_UNSUPPORTED;
            kind = SPV_VALUE; result = w[2]; type = w[1]; break;
        }
        case SpvOpImageRead:
        case SpvOpImageWrite: {
            const bool read = op == SpvOpImageRead;
#ifdef OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
            if (read && input_attachment) {
                REQUIRE(in_block && !returned && n == 5);
                REQUIRE(IS(w[1], SPV_VEC4) && IS(w[3], SPV_OPAQUE_VALUE) &&
                    ids[w[3]].owner == owner && ids[ids[w[3]].type].subpass_data);
                REQUIRE(IS(w[4], SPV_VALUE) && IS(ids[w[4]].type, SPV_INT_VECTOR) &&
                    ids[ids[w[4]].type].components == 2 &&
                    VALUE(w[4], ids[w[4]].type));
                kind = SPV_VALUE; result = w[2]; type = w[1]; break;
            }
#endif
            REQUIRE(images && in_block && !returned && n == (read ? 5u : 4u));
            const unsigned handle = w[read ? 3 : 1];
            const unsigned coord = w[read ? 4 : 2];
            REQUIRE(IS(handle, SPV_OPAQUE_VALUE) && ids[handle].owner == owner &&
                IS(ids[handle].type, SPV_IMAGE) && IS(ids[handle].root, SPV_TEXTURE));
            REQUIRE(IS(coord, SPV_VALUE) && IS(ids[coord].type, SPV_INT_VECTOR) &&
                ids[ids[coord].type].components == 2 && VALUE(coord, ids[coord].type));
            REQUIRE(read || IS(w[3], SPV_VALUE));
            const unsigned texel = read ? w[1] : ids[w[3]].type;
            REQUIRE((IS(texel, SPV_VEC4) || IS(texel, SPV_INT_VECTOR)) &&
                ids[texel].components == 4 && ids[texel].type == ids[ids[handle].type].type &&
                (read || VALUE(w[3], texel)));
            const unsigned format = ids[ids[handle].type].literal;
            const struct spv_id *image = &ids[ids[handle].root];
            if (!spv_record_storage(compute, image, image, format,
                    OSVGPU_SPIRV_COMPUTE_IMAGE | (read ? OSVGPU_SPIRV_COMPUTE_READ : OSVGPU_SPIRV_COMPUTE_WRITE)))
                return OSVGPU_COMPILE_UNSUPPORTED;
            if (!read) continue;
            kind = SPV_VALUE; result = w[2]; type = texel; break;
        }
        case SpvOpImageSampleImplicitLod:
        case SpvOpImageSampleExplicitLod: {
            if (!sampled) return OSVGPU_COMPILE_UNSUPPORTED;
            REQUIRE(in_block && !returned &&
                n == (op == SpvOpImageSampleImplicitLod ? 5 : 7));
            REQUIRE(IS(w[3], SPV_OPAQUE_VALUE) && ids[w[3]].owner == owner &&
                IS(ids[w[3]].type, SPV_SAMPLED_IMAGE));
            const unsigned image = ids[ids[w[3]].type].type;
            REQUIRE((IS(w[1], SPV_VEC4) || IS(w[1], SPV_INT_VECTOR)) &&
                ids[w[1]].components == 4 && ids[w[1]].type == ids[image].type);
            const unsigned coord = ids[image].declaration[3] == SpvDim2D ? SPV_VEC2 : SPV_VEC3;
            REQUIRE(IS(w[4], SPV_VALUE) && IS(ids[w[4]].type, coord) &&
                VALUE(w[4], ids[w[4]].type));
            if (n == 7 && w[5] != SpvImageOperandsLodMask)
                return OSVGPU_COMPILE_UNSUPPORTED;
            REQUIRE(n == 5 || VALUE(w[6], types[SPV_FLOAT]));
            kind = SPV_VALUE; result = w[2]; type = w[1]; break;
        }
        case SpvOpImageFetch: {
            /* One texel of a uniform texel buffer, no image operands: four
             * components of the image's sampled type. */
            if (!sampled_buffer) return OSVGPU_COMPILE_UNSUPPORTED;
            REQUIRE(in_block && !returned && n == 5);
            REQUIRE(IS(w[3], SPV_OPAQUE_VALUE) &&
                ids[w[3]].owner == owner && IS(ids[w[3]].type, SPV_BUFFER_IMAGE));
            const unsigned texel = ids[ids[w[3]].type].type;
            REQUIRE(IS(texel, SPV_FLOAT) ? IS(w[1], SPV_VEC4) :
                IS(w[1], SPV_INT_VECTOR) && ids[w[1]].components == 4 &&
                ids[w[1]].type == texel);
            REQUIRE(IS(w[4], SPV_VALUE) && IS(ids[w[4]].type, SPV_INT) &&
                VALUE(w[4], ids[w[4]].type));
            kind = SPV_VALUE; result = w[2]; type = w[1]; break;
        }
        case SpvOpConvertFToS:
        case SpvOpConvertFToU: {
            if (!resources) return OSVGPU_COMPILE_UNSUPPORTED;
            REQUIRE(n == 4 && in_block && !returned && IS(w[3], SPV_VALUE));
            const unsigned source = ids[w[3]].type;
            REQUIRE(VALUE(w[3], source) && IS(source, SPV_FLOAT));
            REQUIRE(IS(w[1], SPV_INT));
            kind = SPV_VALUE; result = w[2]; type = w[1]; break;
        }
        case SpvOpBitcast: {
            if (!sampled) return OSVGPU_COMPILE_UNSUPPORTED;
            REQUIRE(n == 4 && in_block && !returned && IS(w[3], SPV_VALUE));
            const unsigned source = ids[w[3]].type;
            REQUIRE(w[1] && w[1] < bound && spv_integer_value(&ids[w[1]]) &&
                spv_integer_value(&ids[source]) && VALUE(w[3], source) &&
                ids[w[1]].components == ids[source].components);
            kind = SPV_VALUE; result = w[2]; type = w[1]; break;
        }
        case SpvOpBitwiseAnd:
            if (!sampled && !general) return OSVGPU_COMPILE_UNSUPPORTED;
            REQUIRE(n == 5 && in_block && !returned && w[1] && w[1] < bound &&
                spv_integer_value(&ids[w[1]]) && VALUE(w[3], w[1]) && VALUE(w[4], w[1]));
            kind = SPV_VALUE; result = w[2]; type = w[1]; break;
        case SpvOpCompositeExtract: {
            if (!resources) return OSVGPU_COMPILE_UNSUPPORTED;
            REQUIRE(n >= 5 && in_block && !returned && IS(w[3], SPV_VALUE));
            unsigned element = ids[w[3]].type;
            REQUIRE(VALUE(w[3], element));
            for (unsigned i = 4; i < n; i++) {
                REQUIRE(IS(element, SPV_MATRIX) || IS(element, SPV_INT_VECTOR) ||
                    (spv_float_value(&ids[element]) && ids[element].components > 1));
                REQUIRE(w[i] < ids[element].components);
                element = ids[element].type;
            }
            REQUIRE(w[1] == element);
            kind = SPV_VALUE; result = w[2]; type = w[1]; break;
        }
        case SpvOpCompositeConstruct:
            if (!resources) return OSVGPU_COMPILE_UNSUPPORTED;
            REQUIRE(n >= 5 && in_block && !returned && w[1] && w[1] < bound);
            REQUIRE((spv_float_value(&ids[w[1]]) || (compute && IS(w[1], SPV_INT_VECTOR))) &&
                ids[w[1]].components == n - 3);
            for (unsigned i = 3; i < n; i++) REQUIRE(VALUE(w[i], ids[w[1]].type));
            kind = SPV_VALUE; result = w[2]; type = w[1]; break;
        case SpvOpConvertSToF:
        case SpvOpConvertUToF: {
            if (!resources) return OSVGPU_COMPILE_UNSUPPORTED;
            REQUIRE(n == 4 && in_block && !returned && IS(w[3], SPV_VALUE));
            const unsigned source = ids[w[3]].type;
            REQUIRE(VALUE(w[3], source) && spv_integer_value(&ids[source]));
            REQUIRE(w[1] && w[1] < bound && spv_float_value(&ids[w[1]]) &&
                ids[w[1]].components == ids[source].components);
            kind = SPV_VALUE; result = w[2]; type = w[1]; break;
        }
        case SpvOpMatrixTimesVector:
            if (!resources) return OSVGPU_COMPILE_UNSUPPORTED;
            REQUIRE(n == 5 && in_block && !returned && IS(w[3], SPV_VALUE) && IS(w[4], SPV_VALUE));
            REQUIRE(VALUE(w[3], ids[w[3]].type) && VALUE(w[4], ids[w[4]].type));
            REQUIRE(IS(ids[w[3]].type, SPV_MATRIX) && ids[ids[w[3]].type].type == w[1]);
            REQUIRE(spv_float_value(&ids[ids[w[4]].type]) &&
                ids[ids[w[4]].type].components == ids[ids[w[3]].type].components);
            kind = SPV_VALUE; result = w[2]; type = w[1]; break;
        case SpvOpGroupNonUniformElect:
            REQUIRE(subgroup && n == 4 && in_block && !returned && IS(w[1], SPV_BOOL) &&
                IS(w[3], SPV_VALUE) && !ids[w[3]].owner &&
                IS(ids[w[3]].type, SPV_INT) && ids[w[3]].literal == SpvScopeSubgroup);
            kind = SPV_VALUE; result = w[2]; type = w[1]; break;
        case SpvOpSelect:
            REQUIRE(subgroup && n == 6 && in_block && !returned && IS(w[1], SPV_INT) &&
                IS(w[3], SPV_VALUE) && IS(ids[w[3]].type, SPV_BOOL) &&
                ids[w[3]].owner == owner && VALUE(w[4], w[1]) && VALUE(w[5], w[1]));
            kind = SPV_VALUE; result = w[2]; type = w[1]; break;
        case SpvOpControlBarrier:
        case SpvOpMemoryBarrier: {
            const bool execution = op == SpvOpControlBarrier;
            REQUIRE((subgroup || general) && in_block && !returned && n == (execution ? 4u : 3u));
            for (unsigned i = 1; i < n; ++i)
                REQUIRE(IS(w[i], SPV_VALUE) && !ids[w[i]].owner && IS(ids[w[i]].type, SPV_INT));
            if (general && execution &&
                ids[w[1]].literal == SpvScopeWorkgroup && ids[w[2]].literal == SpvScopeWorkgroup &&
                ids[w[3]].literal == (SpvMemorySemanticsAcquireReleaseMask |
                    SpvMemorySemanticsWorkgroupMemoryMask))
                continue;
            REQUIRE(subgroup);
            for (unsigned i = 1; i + 1 < n; ++i)
                REQUIRE(ids[w[i]].literal == SpvScopeSubgroup);
            const uint32_t semantics = ids[w[n-1]].literal;
            const uint32_t acquire_release = SpvMemorySemanticsAcquireReleaseMask;
            const uint32_t memory = SpvMemorySemanticsUniformMemoryMask |
                SpvMemorySemanticsWorkgroupMemoryMask;
            REQUIRE((execution && semantics == 0) ||
                ((semantics & acquire_release) && (semantics & memory) &&
                    !(semantics & ~(acquire_release | memory))));
            continue;
        }
        case SpvOpShiftRightLogical:
            /* Integer sampling takes any integer value; the subgroup and general
             * compute paths keep their constant shift count. */
            if (sampled) {
                REQUIRE(n == 5 && in_block && !returned && w[1] && w[1] < bound &&
                    spv_integer_value(&ids[w[1]]) && VALUE(w[3], w[1]) && VALUE(w[4], w[1]));
            } else {
                REQUIRE((subgroup || general) && n == 5 && in_block && !returned &&
                    IS(w[1], SPV_INT) && VALUE(w[3], w[1]) && spv_index(ids, bound, w[4], 32));
            }
            kind = SPV_VALUE; result = w[2]; type = w[1]; break;
        case SpvOpIAdd:
        case SpvOpISub:
        case SpvOpIMul:
        case SpvOpBitwiseXor:
            REQUIRE(n == 5 && in_block && !returned && w[1] < bound &&
                spv_integer_value(&ids[w[1]]) && VALUE(w[3], w[1]) && VALUE(w[4], w[1]));
            REQUIRE((sampled && op == SpvOpBitwiseXor) ||
                ((op != SpvOpBitwiseXor || general) &&
                 (compute || (resources && !fragment &&
                    op == SpvOpISub && ids[w[1]].components == 1))));
            kind = SPV_VALUE; result = w[2]; type = w[1]; break;
        case SpvOpFAdd:
        case SpvOpFSub:
        case SpvOpFMul:
            REQUIRE(n == 5 && in_block && !returned);
            REQUIRE(w[1] && w[1] < bound && spv_float_value(&ids[w[1]]) &&
                VALUE(w[3], w[1]) && VALUE(w[4], w[1]));
            kind = SPV_VALUE; result = w[2]; type = w[1]; break;
        case SpvOpStore: {
            if (compute) {
                REQUIRE(n == 3 && in_block && !returned && IS(w[1], SPV_ADDRESS));
                const struct spv_id *addr = &ids[w[1]];
                const struct spv_id *root = &ids[addr->root];
                const struct spv_id *value = &ids[addr->type];
                REQUIRE(addr->owner == owner && VALUE(w[2], addr->type) &&
                    (spv_float_value(value) || spv_integer_value(value)));
                if (general && root->kind == SPV_SHARED)
                    continue;
                REQUIRE(root->storage_buffer);
                const unsigned bytes = value->components * 4;
                REQUIRE(bytes <= UINT32_MAX - addr->offset);
                if (!spv_record_storage(compute, root, addr, bytes, OSVGPU_SPIRV_COMPUTE_WRITE))
                    return OSVGPU_COMPILE_UNSUPPORTED;
                continue;
            }
            REQUIRE(n == 3 && in_block && !returned && IS(w[1], SPV_OUTPUT));
            REQUIRE(VALUE(w[2], ids[w[1]].type));
            // The point profile programs a fixed hardware point size of 1.
            if (ids[w[1]].decoration == SPV_POINT_SIZE)
                REQUIRE(ids[w[2]].literal == UINT32_C(0x3f800000));
            uint64_t slot = UINT64_C(1) << ids[w[1]].slot;
            used |= slot;
            written |= slot;
            continue;
        }
        case SpvOpReturn:
            REQUIRE(n == 1 && in_block && !returned);
            returned = true;
            continue;
        case SpvOpFunctionEnd: {
            REQUIRE(n == 1 && owner && returned);
            unsigned i = 0;
            while (i < entry_count && entries[i].function != owner) i++;
            REQUIRE(i < entry_count && !(used & ~entries[i].interface));
            const uint64_t output_slots = ((UINT64_C(1) << SPV_DRAW_ID_START) - 1) &
                ~((UINT64_C(1) << SPV_OUTPUT_START) - 1);
            const uint64_t declared_outputs = entries[i].interface & output_slots;
            const unsigned required_slot = fragment ? SPV_OUTPUT_START : SPV_OUTPUT_START + SPV_POSITION - 1;
            if (!compute && (!(written & (UINT64_C(1) << required_slot)) || declared_outputs != written))
                return OSVGPU_COMPILE_UNSUPPORTED;
            if (compute)
                memcpy(compute->native.local_size, entries[i].local_size, sizeof(entries[i].local_size));
            if (!strcmp(entries[i].name, name)) {
                *inputs = used & UINT32_C(0xffff);
                *outputs = (written >> SPV_OUTPUT_START) & UINT32_C(0xffff);
                if (resources) *resources = reads;
                if (varyings) {
                    for (unsigned id = 1; id < bound; id++) {
                        if (!IS(id, fragment ? SPV_INPUT : SPV_OUTPUT)) continue;
                        const unsigned slot = ids[id].slot - (fragment ? 0 : SPV_OUTPUT_START);
                        if (slot < 16 && ((fragment ? *inputs : *outputs) & (1u << slot)))
                            varyings->components[slot] = ids[ids[id].type].components;
                    }
                }
            }
            function_count++;
            in_block = returned = false;
            owner = 0;
            continue;
        }
        default:
            return OSVGPU_COMPILE_UNSUPPORTED;
        }

        REQUIRE(IS(result, SPV_UNDEFINED));
        /* The sampled profile admits one image shape and one sampled-image
         * operand type. Both are unique, as is the operandless sampler. Texel
         * buffer image types differ only in their sampled type. */
        if ((kind <= SPV_OUTPUT_PTR && (!resources || kind <= SPV_FUNCTION_TYPE) &&
                !(kind == SPV_OUTPUT_PTR && IS(type, SPV_FLOAT))) ||
            kind == SPV_VEC2 || kind == SPV_VEC3 || (kind == SPV_IMAGE && !images) ||
            kind == SPV_SAMPLER || kind == SPV_SAMPLED_IMAGE) {
            REQUIRE(!function_section && !types[kind]);
            types[kind] = result;
        }
        if (kind == SPV_BUFFER_IMAGE) {
            for (unsigned id = 1; id < bound; id++)
                REQUIRE(!IS(id, kind) || ids[id].type != type);
        }
        if (kind == SPV_INT) {
            for (unsigned id = 1; id < bound; id++)
                REQUIRE(!IS(id, kind) || ids[id].literal != ids[result].literal);
        }
        if (kind == SPV_INT_VECTOR || kind == SPV_MATRIX) {
            for (unsigned id = 1; id < bound; id++)
                REQUIRE(!IS(id, kind) || ids[id].type != type ||
                    ids[id].components != ids[result].components);
        }
        ids[result].kind = kind;
        ids[result].type = type;
        ids[result].owner = owner;
    }
    REQUIRE(!owner && entry_count && function_count == entry_count);
#undef VALUE
#undef IS
#undef REQUIRE
    return found ? 0 : OSVGPU_COMPILE_INVALID;
}

static int compile_spirv_stage(const struct osvgpu_spirv_request *in,
    struct osvgpu_compiled_program *out, char *error, uint32_t error_bytes,
    uint32_t *inputs, uint32_t *outputs, struct osvgpu_spirv_resources *resources,
    struct osvgpu_spirv_sampled_resources *sampled, struct spv_varyings *varyings)
{
    uint32_t flags = 0;
    bool valid_size = in && in->size == sizeof(*in);
#ifdef OSVGPU_INTERNAL_VULKAN_MULTIVIEW
    if (in && resources && in->size == sizeof(struct osvgpu_spirv_view_request)) {
        const struct osvgpu_spirv_view_request *view = (const void *)in;
        valid_size = view->view_index < OSVGPU_SPIRV_VIEW_COUNT;
        if (valid_size) flags = (view->view_index + 1) << OSVGPU_COMPILE_VIEW_SHIFT;
    }
#endif
    if (!in || !out || !valid_size || in->abi != OSVGPU_SPIRV_ABI ||
        out->size != sizeof(*out) || out->abi != OSVGPU_COMPILER_ABI || out->code ||
        !in->code || (uintptr_t)in->code % sizeof(*in->code) || in->dwords < 5 ||
        !in->entry || !in->entry_bytes || in->entry_bytes > SPV_MAX_NAME ||
        memchr(in->entry, 0, in->entry_bytes))
        return fail(error, error_bytes, OSVGPU_COMPILE_INVALID, "Invalid SPIR-V compiler request");
    memset(out, 0, sizeof(*out));
    out->size = sizeof(*out);
    out->abi = OSVGPU_COMPILER_ABI;
    if (in->sm != 89 || in->dwords > SPV_MAX_WORDS ||
        (in->stage != OSVGPU_SPIRV_VERTEX && in->stage != OSVGPU_SPIRV_FRAGMENT))
        return fail(error, error_bytes, OSVGPU_COMPILE_UNSUPPORTED, "Unsupported SPIR-V stage, target or size");

    char name[SPV_MAX_NAME + 1] = {0};
    memcpy(name, in->entry, in->entry_bytes);
    struct spv_plain_module plain;
    int status = spv_strip_non_semantic(in, &plain, &in);
    if (!status)
        status = validate_direct_spirv(in, name, inputs, outputs, resources, sampled != NULL, varyings, NULL);
    if (status)
        return fail(error, error_bytes, status, status == OSVGPU_COMPILE_INVALID ?
            "Malformed SPIR-V or entry point missing" : "SPIR-V outside the supported graphics profile");
    const uint32_t stage = in->stage == OSVGPU_SPIRV_VERTEX ? OSVGPU_SHADER_VERTEX : OSVGPU_SHADER_PIXEL;
    const char *reason = NULL;
    status = compile_native(in->code, in->dwords, name, stage, flags, false, NULL,
        out, NULL, NULL, NULL, &reason, NULL, false, resources, sampled, NULL, NULL);
    if (status)
        return fail(error, error_bytes, status, reason ? reason : "SPIR-V native compilation failed");
    if (out->local_bytes) {
        osvgpu_compiler_free(out);
        return fail(error, error_bytes, OSVGPU_COMPILE_UNSUPPORTED, "SPIR-V native program requires local memory");
    }
    if (error && error_bytes) error[0] = 0;
    return 0;
}

OSVGPU_COMPILER_API int osvgpu_compiler_compile_spirv(const struct osvgpu_spirv_request *in,
    struct osvgpu_compiled_program *out, char *error, uint32_t error_bytes)
{
    uint32_t inputs, outputs;
    return compile_spirv_stage(in, out, error, error_bytes, &inputs, &outputs, NULL, NULL, NULL);
}

static int compile_spirv_graphics(
    const struct osvgpu_spirv_request *vertex, const struct osvgpu_spirv_request *fragment,
    struct osvgpu_spirv_graphics *out, char *error, uint32_t error_bytes,
    struct osvgpu_spirv_resources *vertex_resources,
    struct osvgpu_spirv_resources *fragment_resources,
    struct osvgpu_spirv_sampled_resources *sampled)
{
    if (!out || out->vertex.size != sizeof(out->vertex) ||
        out->fragment.size != sizeof(out->fragment) ||
        out->vertex.abi != OSVGPU_COMPILER_ABI || out->fragment.abi != OSVGPU_COMPILER_ABI ||
        out->vertex.code || out->fragment.code)
        return fail(error, error_bytes, OSVGPU_COMPILE_INVALID, "Invalid graphics pipeline output");

    out->vertex_inputs = out->vertex_outputs = out->fragment_inputs = 0;
    if (!vertex || !fragment || vertex->stage != OSVGPU_SPIRV_VERTEX ||
        fragment->stage != OSVGPU_SPIRV_FRAGMENT)
        return fail(error, error_bytes, OSVGPU_COMPILE_INVALID, "Expected vertex and fragment stages");

    struct osvgpu_spirv_graphics linked = {
        .vertex = { .size = sizeof(linked.vertex), .abi = OSVGPU_COMPILER_ABI },
        .fragment = { .size = sizeof(linked.fragment), .abi = OSVGPU_COMPILER_ABI },
    };
    struct spv_varyings vs = {0}, fs = {0};
    uint32_t color;
    int status = compile_spirv_stage(vertex, &linked.vertex, error, error_bytes,
        &linked.vertex_inputs, &linked.vertex_outputs, vertex_resources, NULL, sampled ? &vs : NULL);
    if (status) return status;

    status = compile_spirv_stage(fragment, &linked.fragment, error, error_bytes,
        &linked.fragment_inputs, &color, fragment_resources, sampled, sampled ? &fs : NULL);
    if (!status && (linked.fragment_inputs & ~linked.vertex_outputs))
        status = fail(error, error_bytes, OSVGPU_COMPILE_UNSUPPORTED,
            "Fragment input location missing from vertex outputs");
    for (unsigned i = 0; !status && sampled && i < 16; i++)
        if (fs.components[i] && fs.components[i] != vs.components[i])
            status = fail(error, error_bytes, OSVGPU_COMPILE_UNSUPPORTED,
                "Fragment input width differs from vertex output");
    if (status) {
        osvgpu_compiler_free(&linked.fragment);
        osvgpu_compiler_free(&linked.vertex);
        return status;
    }
    *out = linked;
    return 0;
}

OSVGPU_COMPILER_API int osvgpu_compiler_compile_spirv_graphics(
    const struct osvgpu_spirv_request *vertex, const struct osvgpu_spirv_request *fragment,
    struct osvgpu_spirv_graphics *out, char *error, uint32_t error_bytes)
{
    return compile_spirv_graphics(vertex, fragment, out, error, error_bytes, NULL, NULL, NULL);
}

OSVGPU_COMPILER_API int osvgpu_compiler_compile_spirv_graphics_resources(
    const struct osvgpu_spirv_request *vertex, const struct osvgpu_spirv_request *fragment,
    struct osvgpu_spirv_graphics_resources *out, char *error, uint32_t error_bytes)
{
    if (!out)
        return fail(error, error_bytes, OSVGPU_COMPILE_INVALID, "Invalid graphics resource output");
    struct osvgpu_spirv_resources vs = {0}, fs = {0};
    int status = compile_spirv_graphics(vertex, fragment, &out->graphics,
        error, error_bytes, &vs, &fs, NULL);
    if (!status) {
        out->vertex = vs;
        out->fragment = fs;
    }
    return status;
}

OSVGPU_COMPILER_API int osvgpu_compiler_compile_spirv_graphics_sampled(
    const struct osvgpu_spirv_request *vertex, const struct osvgpu_spirv_request *fragment,
    struct osvgpu_spirv_graphics_sampled *out, char *error, uint32_t error_bytes)
{
    if (!out)
        return fail(error, error_bytes, OSVGPU_COMPILE_INVALID, "Invalid graphics sampled output");
    struct osvgpu_spirv_resources vs = {0}, fs = {0};
    struct osvgpu_spirv_sampled_resources sampled = {0};
    int status = compile_spirv_graphics(vertex, fragment, &out->resources.graphics,
        error, error_bytes, &vs, &fs, &sampled);
    if (!status) {
        out->resources.vertex = vs;
        out->resources.fragment = fs;
        out->fragment = sampled;
    }
    return status;
}
