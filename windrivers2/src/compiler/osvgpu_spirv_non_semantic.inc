/* MIT. SPV_KHR_non_semantic_info. The instructions of a NonSemantic.* set have
 * no effect on the program, so a module that declares the extension is checked
 * here and compiled without them: every profile validator below, and Mesa, see
 * the plain module. Included by osvgpu_spirv.inc. */
struct spv_plain_module {
    struct osvgpu_spirv_request request;
    uint32_t words[SPV_MAX_WORDS];
};

/* Whether the literal string in words[0..count) is terminated, with zero
 * padding, and begins with "prefix" (exact: equals it). */
static bool spv_literal(const uint32_t *words, unsigned count, const char *prefix, bool exact)
{
    const size_t want = strlen(prefix);
    size_t length = 0;
    for (unsigned i = 0; i < count; i++) {
        for (unsigned shift = 0; shift < 32; shift += 8) {
            const unsigned ch = (words[i] >> shift) & 255;
            if (!ch)
                return i == count - 1 && !(words[i] >> shift) &&
                    (exact ? length == want : length >= want);
            if (length < want && ch != (unsigned char)prefix[length])
                return false;
            length++;
        }
    }
    return false;
}

static bool spv_declares_non_semantic(const uint32_t *w)
{
    return (w[0] & 65535) == SpvOpExtension && (w[0] >> 16) >= 2 &&
        spv_literal(w + 1, (w[0] >> 16) - 1, "SPV_KHR_non_semantic_info", true);
}

/* Sets *out to the request to compile: "in" itself, or "plain" with the module
 * minus the extension, its NonSemantic.* imports, their instructions and, with
 * such an import, the OpString debug instructions those name. Everything else
 * stays for the profile validators, which refuse other extensions and
 * instruction sets, and any use of an id that was removed. */
static int spv_strip_non_semantic(const struct osvgpu_spirv_request *in,
    struct spv_plain_module *plain, const struct osvgpu_spirv_request **out)
{
    *out = in;
    const uint32_t *code = in->code;
    /* Anything unusual is the profile validators' to refuse. */
    if (in->dwords < 7 || in->dwords > SPV_MAX_WORDS || code[0] != SpvMagicNumber ||
        !code[3] || code[3] > SPV_MAX_IDS)
        return 0;
    const uint32_t bound = code[3];
    unsigned declarations = 0;
    for (uint32_t at = 5; at < in->dwords; at += code[at] >> 16) {
        const uint32_t n = code[at] >> 16;
        if (!n || n > in->dwords - at)
            return 0;
        declarations += spv_declares_non_semantic(code + at);
    }
    if (!declarations)
        return 0;
    if (declarations != 1)
        return OSVGPU_COMPILE_INVALID;

    enum { SPV_REMOVED_NOT, SPV_REMOVED_SET, SPV_REMOVED_STRING, SPV_REMOVED_RESULT };
    uint8_t removed[SPV_MAX_IDS] = {0};
    uint32_t void_type = 0, written = 5;
    bool has_set = false;
    memcpy(plain->words, code, 5 * sizeof(*code));
    for (uint32_t at = 5; at < in->dwords; at += code[at] >> 16) {
        const uint32_t *w = code + at;
        const uint32_t n = w[0] >> 16, op = w[0] & 65535;
        if (spv_declares_non_semantic(w))
            continue;
        if (op == SpvOpExtInstImport && n >= 3 &&
            spv_literal(w + 2, n - 2, "NonSemantic.", false)) {
            if (!w[1] || w[1] >= bound || removed[w[1]])
                return OSVGPU_COMPILE_INVALID;
            removed[w[1]] = SPV_REMOVED_SET;
            has_set = true;
            continue;
        }
        if (op == SpvOpString && has_set) {
            if (n < 3 || !w[1] || w[1] >= bound || removed[w[1]] || (w[n - 1] >> 24))
                return OSVGPU_COMPILE_INVALID;
            removed[w[1]] = SPV_REMOVED_STRING;
            continue;
        }
        if (op == SpvOpTypeVoid && n == 2)
            void_type = w[1];
        if (op == SpvOpExtInst && n >= 5 && w[3] < bound &&
            removed[w[3]] == SPV_REMOVED_SET) {
            if (!void_type || w[1] != void_type || !w[2] || w[2] >= bound || removed[w[2]])
                return OSVGPU_COMPILE_INVALID;
            for (uint32_t i = 5; i < n; i++)
                if (!w[i] || w[i] >= bound)
                    return OSVGPU_COMPILE_INVALID;
            removed[w[2]] = SPV_REMOVED_RESULT;
            continue;
        }
        memcpy(plain->words + written, w, n * sizeof(*w));
        written += n;
    }
    plain->request = *in;
    plain->request.code = plain->words;
    plain->request.dwords = written;
    *out = &plain->request;
    return 0;
}
