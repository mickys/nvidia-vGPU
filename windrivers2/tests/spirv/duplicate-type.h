/* MIT. Copy a fixture and insert an unused type with a fresh result ID. */
static struct osvgpu_spirv_request duplicate_type(struct osvgpu_spirv_request req,
    unsigned opcode, unsigned ordinal, uint32_t *words, size_t capacity)
{
    const uint32_t *type = instruction(req, opcode, ordinal);
    const size_t offset = type - req.code;
    const unsigned count = type[0] >> 16;
    CHECK(count >= 2 && req.dwords + count <= capacity);
    memcpy(words, req.code, (offset + count) * sizeof(*words));
    memcpy(words + offset + count, type, count * sizeof(*words));
    words[offset + count + 1] = words[3]++;
    memcpy(words + offset + 2 * count, type + count,
        (req.dwords - offset - count) * sizeof(*words));
    req.code = words;
    req.dwords += count;
    printf("duplicate type opcode=%u ordinal=%u\n", opcode, ordinal);
    return req;
}
