/* SPDX-License-Identifier: MIT */
#include "shader-bridge-test.h"
#include <ctype.h>

enum { MAX_TOKENS = 512, MAX_SIGNATURES = 32 };
enum field {
    BEGIN, END, RESULT, STAGE, DWORDS, INPUTS, OUTPUTS, TOKEN,
    INPUT_SYS, INPUT_REG, INPUT_MASK, OUTPUT_SYS, OUTPUT_REG, OUTPUT_MASK, FIELD_COUNT
};
static const char *const keys[] = {
    "begin", "end", "result", "stage", "dwords", "inputs", "outputs", "token",
    "input sys", "input reg", "input mask", "output sys", "output reg", "output mask",
};

typedef struct {
    uint32_t first[FIELD_COUNT];
    unsigned count[FIELD_COUNT];
    uint32_t tokens[MAX_TOKENS];
    uint32_t rows[6][MAX_SIGNATURES];
} capture;

static int read_field(char *line, uint32_t *value)
{
    char *start = strstr(line, "ShaderCapture ");
    if (!start)
        return -1;
    start += strlen("ShaderCapture ");
    for (unsigned field = 0; field < COUNT(keys); ++field) {
        size_t length = strlen(keys[field]);
        if (strncmp(start, keys[field], length) || !isspace((unsigned char)start[length]))
            continue;
        char *p = start + length;
        while (isspace((unsigned char)*p))
            ++p;
        if (strncmp(p, "0x", 2) || strspn(p + 2, "0123456789abcdefABCDEF") < 8)
            return -1;
        char hex[9] = "";
        memcpy(hex, p + 2, 8);
        *value = strtoul(hex, NULL, 16);
        return (int)field;
    }
    return -1;
}

static void record_field(capture *item, enum field field, uint32_t value)
{
    unsigned index = item->count[field]++;
    if (!index)
        item->first[field] = value;
    if (field == TOKEN && index < MAX_TOKENS)
        item->tokens[index] = value;
    if (field >= INPUT_SYS && index < MAX_SIGNATURES)
        item->rows[field - INPUT_SYS][index] = value;
}

static int complete(const capture *item)
{
    const uint32_t *first = item->first;
    const unsigned *count = item->count;
    if (first[BEGIN] != first[END] || !count[RESULT] || !count[STAGE] ||
        !count[DWORDS] || !count[INPUTS] || !count[OUTPUTS] ||
        first[DWORDS] < 2 || first[DWORDS] > MAX_TOKENS || first[STAGE] > 1 ||
        first[INPUTS] > MAX_SIGNATURES || first[OUTPUTS] > MAX_SIGNATURES ||
        count[TOKEN] != first[DWORDS] || item->tokens[1] != first[DWORDS] ||
        item->tokens[0] >> 16 != first[STAGE])
        return 0;
    for (size_t i = INPUT_SYS; i <= OUTPUT_MASK; ++i)
        if (count[i] != first[i < OUTPUT_SYS ? INPUTS : OUTPUTS])
            return 0;
    return 1;
}

static int same_shader(const capture *a, const capture *b)
{
    return a->first[STAGE] == b->first[STAGE] && a->first[DWORDS] == b->first[DWORDS] &&
           a->first[INPUTS] == b->first[INPUTS] && a->first[OUTPUTS] == b->first[OUTPUTS] &&
           !memcmp(a->tokens, b->tokens, sizeof(a->tokens)) &&
           !memcmp(a->rows, b->rows, sizeof(a->rows));
}

static size_t read_captures(char *text, capture *records, size_t capacity)
{
    capture current = {0};
    int active = 0;
    size_t count = 0;
    char *next;
    for (char *line = strtok_r(text, "\n", &next); line; line = strtok_r(NULL, "\n", &next)) {
        uint32_t value;
        const int field = read_field(line, &value);
        if (field < 0)
            continue;
        if (field == BEGIN) {
            memset(&current, 0, sizeof(current));
            active = 1;
        }
        if (!active)
            continue;
        record_field(&current, field, value);
        if (field != END)
            continue;
        active = 0;
        if (!complete(&current))
            continue;
        size_t i = 0;
        while (i < count && !same_shader(records + i, &current))
            ++i;
        if (i == count) {
            CHECK(count < capacity);
            records[count++] = current;
        }
    }
    return count;
}

static void load_colour(capture records[2])
{
    char *text = ctest_read_file(ctest_path("../tools/rounds/tests/fixtures/pt39-shader/colour.trace"), NULL);
    CHECK(read_captures(text, records, 2) == 2);
    free(text);
    CHECK(records[0].first[BEGIN] == 1 && records[0].first[STAGE] == 1);
    CHECK(records[1].first[BEGIN] == 2 && records[1].first[STAGE] == 0);
    CHECK(records[0].first[DWORDS] == 27 && records[1].first[DWORDS] == 15);
}

static void incomplete_and_deduplicated(void)
{
    char *one = ctest_read_file(ctest_path("../tools/rounds/tests/fixtures/pt39-shader/colour.trace"), NULL);
    char *end = strstr(one, "test ShaderCapture end ");
    CHECK(end);
    end = strchr(end, '\n') + 1;
    *end = 0;
    const char *target = "ShaderCapture dwords 0x0000001b";
    size_t bytes = strlen(one);
    char *text = malloc(4 * bytes + 1);
    CHECK(text);
    capture records[2];
    const struct {
        const char *find;
        const char *replacement;
    } invalid[] = {
        {target, "ShaderCapture dwords 0x00000201"},
        {target, "ShaderCapture dwords 0x00000001"},
        {target, "ShaderCapture dwords 0x0000001a"},
        {"ShaderCapture inputs 0x00000002", "ShaderCapture inputs 0x00000021"},
        {"ShaderCapture outputs 0x00000002", "ShaderCapture outputs 0x00000021"},
        {"ShaderCapture stage 0x00000001", "ShaderCapture stage 0x00000002"},
        {"ShaderCapture stage 0x00000001", "ShaderCapture stage 0x00000000"},
        {"ShaderCapture token 0x0000001b", "ShaderCapture token 0x0000001a"},
        {"ShaderCapture input mask", "ShaderCapture input XXXX"},
        {"ShaderCapture output reg", "ShaderCapture output XXX"},
        {"ShaderCapture result", "ShaderCapture XXXXXX"},
        {"ShaderCapture end 0x00000001", "ShaderCapture end 0x00000002"},
        {"ShaderCapture end", "ShaderCapture XXX"},
    };
    for (size_t i = 0; i < COUNT(invalid); ++i) {
        strcpy(text, one);
        char *at = strstr(text, invalid[i].find);
        CHECKF(at, "%s", invalid[i].find);
        CHECK(strlen(invalid[i].find) == strlen(invalid[i].replacement));
        memcpy(at, invalid[i].replacement, strlen(invalid[i].replacement));
        CHECKF(read_captures(text, records, 2) == 0, "%s", invalid[i].replacement);
    }
    snprintf(text, 4 * bytes + 1, "%s%s%s", one, one, one);
    CHECK(read_captures(text, records, 2) == 1);
    free(text);
    free(one);
}

static request capture_request(const capture *item, signature rows[2][MAX_SIGNATURES],
                               unsigned flags)
{
    for (size_t s = 0; s < 2; ++s)
        for (size_t i = 0; i < item->first[s ? OUTPUTS : INPUTS]; ++i)
            rows[s][i] = (signature){item->rows[3 * s][i], item->rows[3 * s + 1][i],
                                    item->rows[3 * s + 2][i]};
    return (request){sizeof(request), 3, item->first[STAGE], 89, item->first[DWORDS],
                     item->first[INPUTS], item->first[OUTPUTS], flags,
                     item->tokens, rows[0], rows[1]};
}

/* Public vkd3d_shader_serialize_dxbc ABI, mirrored by the legacy tool. */
typedef struct { const void *code; size_t size; } shader_code;
typedef struct { uint32_t tag; shader_code data; } section;
typedef int (*serialize_fn)(size_t, const section *, shader_code *, char **);

static void put_word(unsigned char *dst, uint32_t value)
{
    for (unsigned i = 0; i < 4; ++i)
        dst[i] = (unsigned char)(value >> (8 * i));
}

static size_t encode_signature(unsigned char *data, const signature *rows, unsigned count,
                               int pixel_output, int output)
{
    static const char *const names[] = {
        "TEXCOORD", "SV_Position", "SV_ClipDistance", "SV_CullDistance",
        "SV_RenderTargetArrayIndex", "SV_ViewportArrayIndex", "SV_VertexID",
        "SV_PrimitiveID", "SV_InstanceID", "SV_IsFrontFace", "SV_SampleIndex",
    };
    size_t end = 8 + 24 * count;
    put_word(data, count);
    put_word(data + 4, 8);
    for (size_t i = 0; i < count; ++i) {
        uint32_t sys = rows[i].system_value, reg = rows[i].reg, mask = rows[i].mask;
        if (sys >= COUNT(names))
            return 0;
        const char *name = pixel_output && !sys ? "SV_Target" : names[sys];
        uint32_t fields[] = {end, sys ? 0 : reg, sys, sys >= 4 ? 1u : 3u, reg,
                             mask | ((output ? ~mask & 15 : mask) << 8)};
        for (size_t j = 0; j < COUNT(fields); ++j)
            put_word(data + 8 + 24 * i + 4 * j, fields[j]);
        memcpy(data + end, name, strlen(name) + 1);
        end += strlen(name) + 1;
    }
    return end;
}

static void serialize_dxbc(void)
{
    capture records[2];
    load_colour(records);
    void *lib = dlopen(required_env("SHADER_VKD3D_LIBRARY"), RTLD_NOW | RTLD_LOCAL);
    CHECKF(lib, "%s", dlerror());
    serialize_fn serialize = dlsym(lib, "vkd3d_shader_serialize_dxbc");
    void (*free_messages)(char *) = dlsym(lib, "vkd3d_shader_free_messages");
    void (*free_code)(shader_code *) = dlsym(lib, "vkd3d_shader_free_shader_code");
    CHECK(serialize && free_messages && free_code);
    for (size_t i = 0; i < COUNT(records); ++i) {
        signature rows[2][MAX_SIGNATURES];
        request req = capture_request(records + i, rows, 3);
        unsigned char input[8 + 64 * MAX_SIGNATURES], output[sizeof(input)];
        unsigned char tokens[4 * MAX_TOKENS];
        for (size_t j = 0; j < req.dwords; ++j)
            put_word(tokens + 4 * j, req.code[j]);
        section sections[] = {
            {shader_word("ISGN"), {input, encode_signature(input, rows[0], req.input_count, 0, 0)}},
            {shader_word("OSGN"), {output, encode_signature(output, rows[1], req.output_count, !req.stage, 1)}},
            {shader_word("SHDR"), {tokens, 4 * req.dwords}},
        };
        CHECK(sections[0].data.size && sections[1].data.size);
        shader_code dxbc = {0};
        char *messages = NULL;
        int status = serialize(COUNT(sections), sections, &dxbc, &messages);
        CHECKF(status >= 0, "%s", messages ? messages : "serialization failed");
        free_messages(messages);
        char filename[96];
        snprintf(filename, sizeof(filename), "../tools/rounds/tests/fixtures/pt39-shader/capture-%zu.dxbc", i);
        match_file(ctest_path(filename), dxbc.code, dxbc.size);
        free_code(&dxbc);
        rows[0][0].system_value = UINT32_MAX;
        CHECK(encode_signature(input, rows[0], req.input_count, 0, 0) == 0);
    }
    CHECK(dlclose(lib) == 0);
}

static void match_native(const char *fixtures, const char *name, const program *out)
{
    char path[4096];
    shader_path(path, fixtures, name, "code");
    match_file(path, out->code, out->code_bytes);
    shader_path(path, fixtures, name, "sph");
    match_file(path, out->sph, sizeof(out->sph));
}

static void replay_colour(void)
{
    capture records[2];
    load_colour(records);
    bridge api = load_bridge();
    for (size_t i = 0; i < COUNT(records); ++i) {
        signature rows[2][MAX_SIGNATURES];
        request req = capture_request(records + i, rows, 3);
        program out = empty_program();
        char error[4096] = "";
        CHECK(api.compile(&req, &out, error, sizeof(error)) == 0 && !*error);
        CHECK(out.code && out.gprs == 24 && !out.local_bytes);
        char name[16], path[4096];
        snprintf(name, sizeof(name), "capture-%u", (unsigned)i);
        const char *fixtures = ctest_path("../tools/rounds/tests/fixtures/pt39-shader");
        shader_path(path, fixtures, name, "tokens");
        match_file(path, req.code, 4 * req.dwords);
        match_native(fixtures, name, &out);
        api.release(&out);
        CHECK(!out.code);
    }
    CHECK(dlclose(api.lib) == 0);
}

static void replay_opt_ins(unsigned flags, int vertex_status, int buffer_status)
{
    const char *fixtures = ctest_path("../tools/rounds/tests/fixtures/pt39-shader");
    char path[4096];
    shader_path(path, fixtures, "opt-ins", "trace");
    char *text = ctest_read_file(path, NULL);
    capture records[2];
    CHECK(read_captures(text, records, COUNT(records)) == COUNT(records));
    free(text);
    CHECK(records[0].first[BEGIN] == 3 && records[0].first[STAGE] == 1);
    CHECK(records[1].first[BEGIN] == 4 && records[1].first[STAGE] == 0);
    const int expected[] = {vertex_status, buffer_status};
    const char *const names[] = {"opt-ins-vertex", "opt-ins-buffer"};
    bridge api = load_bridge();
    for (size_t i = 0; i < COUNT(records); ++i) {
        signature rows[2][MAX_SIGNATURES];
        request req = capture_request(records + i, rows, flags);
        program out = empty_program();
        char error[4096] = "";
        int status = api.compile(&req, &out, error, sizeof(error));
        CHECKF(status == expected[i], "stage %u: status %d, expected %d: %.200s",
               req.stage, status, expected[i], error);
        CHECK(status ? (!out.code && *error) : (out.code && !*error));
        if (!status)
            match_native(fixtures, names[i], &out);
        api.release(&out);
        CHECK(!out.code);
    }
    CHECK(dlclose(api.lib) == 0);
}

static void replay_default(void) { replay_opt_ins(3, -2, -3); }
static void replay_zero_based_vertex_id(void) { replay_opt_ins(7, 0, -3); }
static void replay_buffer_loads(void) { replay_opt_ins(11, -2, 0); }
static void replay_both_opt_ins(void) { replay_opt_ins(15, 0, 0); }

int main(int argc, char **argv)
{
    const ctest_case cases[] = {CASE(incomplete_and_deduplicated), CASE(serialize_dxbc),
        CASE(replay_colour), CASE(replay_default), CASE(replay_zero_based_vertex_id), CASE(replay_buffer_loads),
        CASE(replay_both_opt_ins)};
    return ctest_main("replay_shader_capture", cases, COUNT(cases), argc, argv);
}
