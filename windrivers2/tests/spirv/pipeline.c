/* MIT. Exercise the real compiler and the C997 encoding boundary in Wine. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "osvgpu/shader.h"
#include "osvgpu/spirv_graphics.h"

#define CHECK(test) do { if (!(test)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #test); exit(1); \
} } while (0)

typedef int (*link_fn)(const struct osvgpu_spirv_request *,
    const struct osvgpu_spirv_request *, struct osvgpu_spirv_graphics *, char *, uint32_t);

static struct osvgpu_spirv_request load(const char *path, uint32_t stage,
    const char *entry, uint32_t words[4096])
{
    FILE *file = fopen(path, "rb");
    CHECK(file);
    size_t bytes = fread(words, 1, 4096 * sizeof(*words), file);
    CHECK(!ferror(file) && feof(file) && bytes && bytes % 4 == 0);
    CHECK(!fclose(file));
    return (struct osvgpu_spirv_request){sizeof(struct osvgpu_spirv_request),
        OSVGPU_SPIRV_ABI, stage, 89, (uint32_t)(bytes / 4),
        (uint32_t)strlen(entry), words, entry};
}

static void check_methods(const uint32_t *push, size_t count,
    const struct osvgpu_spirv_graphics *pipeline)
{
    unsigned seen = 0;
    for (size_t i = 0; i < count;) {
        const uint32_t head = push[i++];
        const unsigned method = (head & 0x1fff) * 4, opcode = head >> 29;
        if (opcode == 4) continue; /* inline CB unbind */
        const unsigned words = (head >> 16) & 0x1fff;
        CHECK(opcode == 1 && words && words <= count - i);
        const uint32_t *value = push + i;
        switch (method) {
        case 0x0800:
            CHECK(words == 2 && !value[0] && value[1] == 0x10000);
            seen |= 1; break;
        case 0x0808:
            CHECK(words == 2 && value[0] == 128 && value[1] == 24);
            seen |= 256; break;
        case 0x0810:
            CHECK(words == 2 && value[0] == 0xd5 && value[1] == 0x1000);
            seen |= 2; break;
        case 0x0a00:
            CHECK(words == 8 && value[0] == 0x41400000 && value[1] == 0x41000000 &&
                  value[3] == 0x41600000 && value[4] == 0x41300000);
            seen |= 4; break;
        case 0x0c00:
            CHECK(words == 4 && value[0] == (32u << 16) && value[1] == (24u << 16) &&
                  !value[2] && value[3] == 0x3f800000);
            seen |= 512; break;
        case 0x1c00:
            CHECK(words == 4 && value[0] == 0x1010 && !value[1] &&
                  value[2] == 0x40000 && !value[3]);
            seen |= 1024; break;
        case 0x1160:
            CHECK(words == 32 && value[0] == (1u << 21 | 7u << 27) && (value[1] & 64u));
            seen |= 2048; break;
        case 0x0e00:
            CHECK(words == 3 && value[0] == 1 && value[1] == (25u << 16 | 3) &&
                  value[2] == (18u << 16 | 4));
            seen |= 8; break;
        case 0x2054:
        case 0x2154: {
            const int vertex = method == 0x2054;
            const uint32_t bytes = vertex ? pipeline->vertex.code_bytes : pipeline->fragment.code_bytes;
            CHECK(words == 3 && !value[0] && value[1] == (vertex ? 0x20000u : 0x30000u));
            CHECK(value[2] == (128u + bytes + 255u) / 256u);
            seen |= vertex ? 16u : 32u;
            break;
        }
        case 0x0260:
            CHECK(words == 2 && value[0] == (4u | 1u << 9) && value[1] == 1);
            seen |= 64; break;
        case 0x0270:
            CHECK(words == 2 && !value[0] && value[1] == 3 && i + words == count);
            seen |= 128; break;
        default:
            break;
        }
        i += words;
    }
    CHECK(seen == 4095);
}

int main(void)
{
    HMODULE compiler = LoadLibraryA("osvgpu-shader-compiler.dll");
    CHECK(compiler);
    link_fn link;
    osvgpu_compiler_free_fn release;
    FARPROC symbol = GetProcAddress(compiler, "osvgpu_compiler_compile_spirv_graphics");
    CHECK(symbol && symbol == GetProcAddress(compiler, MAKEINTRESOURCEA(6)));
    memcpy(&link, &symbol, sizeof(link));
    symbol = GetProcAddress(compiler, "osvgpu_compiler_free");
    CHECK(symbol);
    memcpy(&release, &symbol, sizeof(release));

    uint32_t vs[4096], fs[4096];
    struct osvgpu_spirv_request vertex = load("vertex.spv", OSVGPU_SPIRV_VERTEX, "copyPosition", vs);
    struct osvgpu_spirv_request fragment = load("mismatch.spv", OSVGPU_SPIRV_FRAGMENT, "shade", fs);
    struct osvgpu_spirv_graphics pipeline = {
        .vertex = { .size = sizeof(pipeline.vertex), .abi = OSVGPU_COMPILER_ABI },
        .fragment = { .size = sizeof(pipeline.fragment), .abi = OSVGPU_COMPILER_ABI },
    };
    char error[256];
    CHECK(link(&vertex, &fragment, &pipeline, error, sizeof(error)) == OSVGPU_COMPILE_UNSUPPORTED);
    CHECK(strstr(error, "missing from vertex outputs") && !pipeline.vertex.code && !pipeline.fragment.code);
    fragment = load("fragment.spv", OSVGPU_SPIRV_FRAGMENT, "shade", fs);
    CHECK(!link(&vertex, &fragment, &pipeline, error, sizeof(error)));
    CHECK(!error[0] && pipeline.vertex_inputs == 1 && pipeline.vertex_outputs == 1 &&
          pipeline.fragment_inputs == 1);
    CHECK(link(&vertex, &fragment, &pipeline, error, sizeof(error)) == OSVGPU_COMPILE_INVALID);
    CHECK(pipeline.vertex.code && pipeline.fragment.code);
    const struct osvgpu_compiled_program *stages[] = {&pipeline.vertex, &pipeline.fragment};
    struct osvgpu_draw_allocation alloc[] = {
        {0x10000, 4096, 0, 32, 24, 128, OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM},
        {0x20000, 4096, OSVGPU_UMD_RESOURCE_BUFFER, 0, 1, 4096, 0},
        {0x30000, 4096, OSVGPU_UMD_RESOURCE_BUFFER, 0, 1, 4096, 0},
        {0x40000, 4096, OSVGPU_UMD_RESOURCE_BUFFER, 48, 1, 48, 0},
    };
    for (unsigned i = 0; i < 2; i++) {
        const struct osvgpu_compiled_program *stage = stages[i];
        uint8_t image[4096];
        size_t used;
        CHECK(!osvgpu_shader_image_pack(stage->sph, stage->code, stage->code_bytes,
            image, sizeof(image), &used));
        CHECK(used == sizeof(stage->sph) + stage->code_bytes);
        CHECK(!memcmp(image, stage->sph, sizeof(stage->sph)));
        CHECK(!memcmp(image + sizeof(stage->sph), stage->code, stage->code_bytes));
        alloc[i + 1].width = (uint32_t)used;
    }

    struct osvgpu_spirv_draw state = {
        .scale = {0x41400000, 0x41000000, 0x3f800000}, /* 24 x 16 */
        .offset = {0x41600000, 0x41300000}, /* x=2, y=3 */
        .scissor = {3, 4, 25, 18}, .vertex_count = 3, .stride = 16,
    };
    uint32_t push[OSVGPU_C997_DRAW_MAX_DWORDS];
    size_t count;
    CHECK(!osvgpu_encode_c997_spirv_draw(&pipeline, &state, alloc, 4, push, ARRAYSIZE(push), &count));
    check_methods(push, count, &pipeline);
    const struct osvgpu_wddm_spirv_draw packet = {
        .magic = OSVGPU_WDDM_COMMAND_MAGIC, .version = OSVGPU_WDDM_COMMAND_VERSION,
        .size = sizeof(packet), .operation = OSVGPU_WDDM_COMMAND_SPIRV_DRAW,
        .vertex_bytes = pipeline.vertex.code_bytes, .fragment_bytes = pipeline.fragment.code_bytes,
        .vertex_gprs = pipeline.vertex.gprs, .fragment_gprs = pipeline.fragment.gprs,
        .vertex_inputs = pipeline.vertex_inputs, .vertex_outputs = pipeline.vertex_outputs,
        .fragment_inputs = pipeline.fragment_inputs, .state = state,
    };
    uint32_t submission[OSVGPU_C997_DRAW_MAX_DWORDS + OSVGPU_NV9097_CLEAR_DWORDS];
    size_t submitted;
    CHECK(!osvgpu_encode_c997_spirv_submission(&packet, sizeof(packet), alloc, 4, 1,
        submission, ARRAYSIZE(submission), &submitted));
    CHECK(submitted == count + OSVGPU_NV9097_CLEAR_DWORDS);
    CHECK(!memcmp(submission + OSVGPU_NV9097_CLEAR_DWORDS, push, count * sizeof(*push)));
    printf("VS %u bytes, FS %u bytes, %zu C997 dwords\n",
        pipeline.vertex.code_bytes, pipeline.fragment.code_bytes, count);

    uint32_t reference[ARRAYSIZE(push)];
    memcpy(reference, push, sizeof(push));
    state.scale[1] ^= 0x80000000u;
    CHECK(osvgpu_encode_c997_spirv_draw(&pipeline, &state, alloc, 4, push, ARRAYSIZE(push), &count));
    CHECK(!count && !memcmp(reference, push, sizeof(push)));
    state.scale[1] ^= 0x80000000u;
    state.scissor[2] = 33;
    CHECK(osvgpu_encode_c997_spirv_draw(&pipeline, &state, alloc, 4, push, ARRAYSIZE(push), &count));
    CHECK(!count && !memcmp(reference, push, sizeof(push)));
    state.scissor[2] = 25;
    alloc[0].pitch = 124;
    CHECK(osvgpu_encode_c997_spirv_draw(&pipeline, &state, alloc, 4, push, ARRAYSIZE(push), &count));
    CHECK(!count && !memcmp(reference, push, sizeof(push)));
    alloc[0].pitch = 128;
    alloc[3].width = 47;
    CHECK(osvgpu_encode_c997_spirv_draw(&pipeline, &state, alloc, 4, push, ARRAYSIZE(push), &count));
    CHECK(!count && !memcmp(reference, push, sizeof(push)));
    puts("Missing varying, negative viewport, scissor, target pitch, vertex range and allocation overlap rejected");
    alloc[3].width = 48;
    alloc[3].gpu_va = alloc[0].gpu_va;
    CHECK(osvgpu_encode_c997_spirv_draw(&pipeline, &state, alloc, 4, push, ARRAYSIZE(push), &count));
    CHECK(!count && !memcmp(reference, push, sizeof(push)));
    release(&pipeline.fragment);
    release(&pipeline.vertex);
    FreeLibrary(compiler);
    return 0;
}
