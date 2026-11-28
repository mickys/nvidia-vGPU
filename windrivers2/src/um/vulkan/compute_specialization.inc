// SPDX-License-Identifier: MIT

static bool compute_specialization_supported(const uint32_t *words, size_t count,
    const VkSpecializationInfo *specialization)
{
    if (!specialization || !specialization->mapEntryCount) return true;
    if (!specialization->pMapEntries || count < 5) return false;

    // SPIR-V OpDecorate instruction with the SpecId literal decoration.
    constexpr uint32_t op_decorate = 71;
    constexpr uint32_t decoration_spec_id = 1;
    for (size_t i = 5; i < count;) {
        const uint32_t length = words[i] >> 16;
        if (!length || length > count - i) return false;
        if (length == 4 && (words[i] & 0xffffu) == op_decorate &&
            words[i + 2] == decoration_spec_id) {
            const uint32_t id = words[i + 3];
            for (uint32_t n = 0; n < specialization->mapEntryCount; ++n)
                if (specialization->pMapEntries[n].constantID == id) return false;
        }
        i += length;
    }
    return true;
}
