// SPDX-License-Identifier: MIT
// Stand-in for osvgpu-shader-compiler.dll in test_vulkan_debug_chains. It
// compiles nothing: each request is logged, so the test can require that a
// debug name leaves the compiler's input unchanged, and the "programs" are
// zero-filled blocks of the size the ICD's shader upload accepts.
#define OSVGPU_COMPILER_BUILD
#include "../include/osvgpu/compiler.h"
#include "../include/osvgpu/spirv_graphics.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

static char stub_log[8192];
static size_t stub_log_bytes;
static unsigned stub_live_programs;

static void log_request(const osvgpu_spirv_request &request)
{
    uint32_t sum = 0;
    for (uint32_t i = 0; i < request.dwords; ++i) sum = sum * 31u + request.code[i];
    const int written = std::snprintf(stub_log + stub_log_bytes,
        sizeof(stub_log) - stub_log_bytes, "stage=%u sm=%u dwords=%u sum=%08x entry=%.*s;",
        request.stage, request.sm, request.dwords, sum,
        static_cast<int>(request.entry_bytes), request.entry);
    if (written > 0 && stub_log_bytes + written < sizeof(stub_log)) stub_log_bytes += written;
}

static bool make_program(osvgpu_compiled_program &program)
{
    program.code_bytes = 64;
    program.gprs = 4;
    program.code = std::calloc(1, program.code_bytes);
    if (program.code) ++stub_live_programs;
    return program.code != nullptr;
}

extern "C" {
__declspec(dllexport) const char *stub_compiler_log(void) { return stub_log; }
__declspec(dllexport) void stub_compiler_clear_log(void) { stub_log[0] = 0; stub_log_bytes = 0; }
__declspec(dllexport) unsigned stub_compiler_live_programs(void) { return stub_live_programs; }

OSVGPU_COMPILER_API int osvgpu_compiler_compile_spirv_graphics(
    const osvgpu_spirv_request *vertex, const osvgpu_spirv_request *fragment,
    osvgpu_spirv_graphics *out, char *, uint32_t)
{
    log_request(*vertex);
    log_request(*fragment);
    if (!make_program(out->vertex) || !make_program(out->fragment)) return OSVGPU_COMPILE_NOMEM;
    out->vertex_inputs = 1;
    return 0;
}

OSVGPU_COMPILER_API int osvgpu_compiler_compile_spirv_compute(
    const osvgpu_spirv_request *request, osvgpu_spirv_compute *out, char *, uint32_t)
{
    log_request(*request);
    return make_program(out->program) ? 0 : OSVGPU_COMPILE_NOMEM;
}

OSVGPU_COMPILER_API void osvgpu_compiler_free(osvgpu_compiled_program *program)
{
    if (!program || !program->code) return;
    std::free(program->code);
    program->code = nullptr;
    --stub_live_programs;
}
}
