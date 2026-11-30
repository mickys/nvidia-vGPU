// SPDX-License-Identifier: MIT
/* What each device does with the shader compiler: load it from beside the UMD,
 * compile, and release it when the device is destroyed. A process that keeps
 * creating devices must not run out of thread-local storage. Needs the compiler
 * and its runtime DLLs in this program's directory. */
#include "../src/um/osvgpu_umd_stub.c"
#include <stdio.h>
#include <stdlib.h>

#define CYCLES 1500u

static int free_tls_slots(void)
{
    static DWORD held[2048];
    int count = 0;
    while (count < 2048 && (held[count] = TlsAlloc()) != TLS_OUT_OF_INDEXES) ++count;
    for (int i = 0; i < count; ++i) TlsFree(held[i]);
    return count;
}

static void require(int value, unsigned cycle, const char *what)
{
    if (value) return;
    fprintf(stderr, "FAIL cycle %u: %s (error %lu, free TLS slots %d)\n", cycle, what,
        (unsigned long)GetLastError(), free_tls_slots());
    exit(3);
}

int main(void)
{
    /* ps_4_0 containing only "ret". */
    static const UINT code[] = {0x00000040, 3, 0x0100003e};
    HMODULE first_module = NULL;
    int after_first = 0;
    for (unsigned cycle = 1; cycle <= CYCLES; ++cycle) {
        osvgpu_umd_device device = {.magic = OSVGPU_UMD_DEVICE_HANDLE_MAGIC};
        require(osvgpu_load_compiler(&device) == S_OK, cycle, "load the compiler");
        struct osvgpu_compile_request request = {.size = sizeof(request), .abi = OSVGPU_COMPILER_ABI,
            .stage = OSVGPU_SHADER_PIXEL, .sm = 89, .code = code, .dwords = ARRAYSIZE(code)};
        struct osvgpu_compiled_program program = {.size = sizeof(program), .abi = OSVGPU_COMPILER_ABI};
        char error[256] = {0};
        const int result = device.compile_native(&request, &program, error, sizeof(error));
        if (result) fprintf(stderr, "compiler: %d %s\n", result, error);
        require(!result && program.code && program.code_bytes, cycle, "compile");
        device.free_native(&program);
        const HMODULE module = device.compiler_module;
        osvgpu_destroy_shader_compiler(&device);
        require(!device.compiler_module && !device.compile_native, cycle, "release the compiler");
        if (cycle == 1) {
            first_module = module;
            after_first = free_tls_slots();
        }
        require(module == first_module, cycle, "the same compiler module as the first device");
        if (cycle % 250 == 0)
            printf("cycle %u: free TLS slots %d\n", cycle, free_tls_slots());
        require(cycle % 50 || free_tls_slots() == after_first, cycle, "free TLS slots unchanged");
    }
    require(free_tls_slots() == after_first, CYCLES, "free TLS slots unchanged");
    printf("PASS compiler reload: %u load, compile and release cycles, free TLS slots %d after the first and the last\n",
        CYCLES, after_first);
    return 0;
}
