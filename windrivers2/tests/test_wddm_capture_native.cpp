// SPDX-License-Identifier: MIT
// The screen stream's colour pass on the GPU (card #186). Both programs of
// capture_program.h are compiled by the given compiler and launched through the
// miniport's general compute command (47) on a private physical-mode WDDM
// context, and the picture the GPU wrote is compared with nvenc_in_tile_bgra of
// the same input, byte for byte, at 1280x800 and 1920x1080. Both pictures start
// filled with 0xa5, since neither side writes the padding.
//
// Needs a miniport built with OSVGPU_INTERNAL_SPIRV_COMPUTE=1 and
// OSVGPU_INTERNAL_PROCESS_COMPUTE=1.
//
// Usage: test_wddm_capture_native <osvgpu-shader-compiler.dll> [--compile-only]
// Exit 0: every byte equal at both sizes (or both programs compiled).
#define WIN32_NO_STATUS
#include "native_harness/harness.h"
#include <dxgi1_4.h>
#undef WIN32_NO_STATUS
#include <winternl.h>
#include <ntstatus.h>
#include <cstdio>
#include <cstring>
#include <vector>
#include "osvgpu_vulkan_wddm.hpp"
#include "osvgpu/wddm_compute_general_protocol.h"
extern "C" {
#include "osvgpu/capture_program.h"
void nvenc_in_tile_bgra(uint8_t *, uint8_t *, const uint8_t *, size_t, size_t, size_t, size_t);
size_t nvenc_in_plane_size(size_t, size_t);
}

using compile_fn = int (*)(const osvgpu_spirv_request *, osvgpu_spirv_compute_profile *,
    char *, uint32_t);

static bool failed(const char *what, unsigned long detail = 0)
{
    std::printf("CAPTURE_NATIVE_FAILED %s detail=0x%08lx\n", what, detail);
    return false;
}

static bool find_adapter(LUID &luid)
{
    IDXGIFactory1 *factory = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void **>(&factory))))
        return failed("dxgi-create-factory");
    bool found = false;
    for (UINT i = 0; !found; ++i) {
        IDXGIAdapter1 *adapter = nullptr;
        if (FAILED(factory->EnumAdapters1(i, &adapter))) break;
        DXGI_ADAPTER_DESC1 desc{};
        if (SUCCEEDED(adapter->GetDesc1(&desc)) && probe_adapter_matches(PROBE_OURS, desc.Description,
                desc.VendorId, desc.DeviceId, (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0)) {
            luid = desc.AdapterLuid;
            found = true;
        }
        adapter->Release();
    }
    factory->Release();
    return found || failed("dxgi-find-vgpu");
}

static bool compile_plane(int plane, compile_fn compile, osvgpu_spirv_compute_profile &compiled)
{
    static uint32_t words[OSVGPU_CAPTURE_SPIRV_WORDS];
    const size_t count = osvgpu_capture_spirv(static_cast<osvgpu_capture_plane>(plane), words,
        OSVGPU_CAPTURE_SPIRV_WORDS);
    if (!count) return failed("assemble");
    osvgpu_spirv_request request{};
    request.size = sizeof(request);
    request.abi = OSVGPU_SPIRV_ABI;
    request.stage = OSVGPU_SPIRV_COMPUTE;
    request.sm = 89;
    request.code = words;
    request.dwords = static_cast<uint32_t>(count);
    request.entry = "main";
    request.entry_bytes = 4;
    compiled.size = sizeof(compiled);
    compiled.abi = OSVGPU_SPIRV_COMPUTE_GENERAL_PROFILE_ABI;
    compiled.native.program.size = sizeof(compiled.native.program);
    compiled.native.program.abi = OSVGPU_COMPILER_ABI;
    char error[256]{};
    const int status = compile(&request, &compiled, error, sizeof(error));
    if (status) {
        std::printf("compiler: %s\n", error);
        return failed("compile", static_cast<unsigned long>(status));
    }
    const auto &native = compiled.native;
    std::printf("%s: %zu code bytes, %u GPRs, local %u,%u,%u, slots:", plane ? "chroma" : "luma",
        static_cast<size_t>(native.program.code_bytes), native.program.gprs,
        native.local_size[0], native.local_size[1], native.local_size[2]);
    for (uint32_t s = 0; s < compiled.storage_count; ++s)
        std::printf(" %u=binding%u", s, compiled.storage[s].binding);
    std::printf("\n");
    if (!native.program.code || !native.program.code_bytes ||
        native.program.code_bytes > OSVGPU_COMPUTE_GENERAL_MAX_CODE_BYTES ||
        compiled.storage_count != 3 || native.shared_bytes || native.control_barriers ||
        native.program.local_bytes)
        return failed("program-shape");
    return true;
}

// The offline test's input: noise, with blocks of the colour cube's corners.
static void fill_source(uint32_t *source, size_t pitch_words, uint32_t width, uint32_t rows)
{
    static const uint32_t corners[] = {0x000000, 0xffffff, 0xff0000, 0x00ff00, 0x0000ff,
                                       0x00ffff, 0xff00ff, 0xffff00};
    uint32_t random = 0x12345678u;
    for (uint32_t y = 0; y < rows; ++y)
        for (uint32_t x = 0; x < pitch_words; ++x) {
            random = random * 1664525u + 1013904223u;
            uint32_t pixel = random;
            if (x < width && ((x / 8u + y / 8u) % 3u) == 0)
                pixel = (pixel & 0xff000000u) | corners[(x / 8u + 5u * (y / 8u)) % 8u];
            source[y * pitch_words + x] = pixel;
        }
}

enum { CODE_LUMA, CODE_CHROMA, PARAMETERS, SOURCE, PICTURE, BUFFERS };

static bool run_size(LUID luid, const osvgpu_spirv_compute_profile *programs, uint32_t width,
    uint32_t rows)
{
    const size_t source_pitch = width + 5u; // the surface's pitch need not be the width
    const size_t pitch = (width + 63u) & ~63u;
    const size_t luma = nvenc_in_plane_size(pitch, rows);
    const size_t picture_bytes = luma + nvenc_in_plane_size(pitch, rows / 2u);
    const size_t source_bytes = source_pitch * rows * 4u;
    // The shaders check no bounds: the pitches are checked here.
    if (pitch % 64 || pitch < width || source_pitch < width || luma % 4)
        return failed("pitches");

    const osvgpu_wddm_calls calls{
        D3DKMTOpenAdapterFromLuid, D3DKMTQueryAdapterInfo, D3DKMTCreateDevice, D3DKMTCreateContext,
        osvgpu_kmt_create_allocation, osvgpu_kmt_destroy_allocation, D3DKMTDestroyContext,
        osvgpu_kmt_destroy_device, D3DKMTCloseAdapter, D3DKMTRender,
        D3DKMTSignalSynchronizationObjectFromGpu2, D3DKMTLock, D3DKMTUnlock, D3DKMTEscape,
    };
    osvgpu_wddm_probe_state state{};
    D3DKMT_CREATECONTEXT context{};
    void *memory[BUFFERS]{};
    D3DKMT_HANDLE allocation[BUFFERS]{};
    bool owned[BUFFERS]{};
    const size_t sizes[BUFFERS] = {4096, 4096, 4096, (source_bytes + 4095) & ~size_t{4095},
        (picture_bytes + 4095) & ~size_t{4095}};

    const bool passed = [&] {
        NTSTATUS status = osvgpu_open_wddm_transfer_queue(luid, state, context, calls);
        if (status != STATUS_SUCCESS) return failed("open-queue", status);
        if (!state.process_bound) return failed("no-process-compute-binding");
        for (int i = 0; i < BUFFERS; ++i) {
            memory[i] = VirtualAlloc(nullptr, sizes[i], MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
            if (!memory[i]) return failed("host-memory", GetLastError());
            if (i == CODE_LUMA || i == CODE_CHROMA) {
                const auto &program = programs[i].native.program;
                std::memcpy(memory[i], program.code, program.code_bytes);
            } else if (i == PARAMETERS) {
                const osvgpu_capture_parameters parameters = {
                    static_cast<uint32_t>(source_pitch), static_cast<uint32_t>(pitch),
                    static_cast<uint32_t>(luma / 4u)};
                std::memcpy(memory[i], &parameters, sizeof(parameters));
            } else if (i == SOURCE) {
                fill_source(static_cast<uint32_t *>(memory[i]), source_pitch, width, rows);
            } else {
                std::memset(memory[i], 0xa5, sizes[i]);
            }
            status = osvgpu_create_wddm_buffer(state.device, memory[i],
                static_cast<UINT>(sizes[i]), allocation[i], owned[i], calls);
            if (status != STATUS_SUCCESS) return failed("create-buffer", status);
        }
        // The reference, from the same input bytes.
        std::vector<uint8_t> reference(picture_bytes, 0xa5);
        nvenc_in_tile_bgra(reference.data(), reference.data() + luma,
            static_cast<const uint8_t *>(memory[SOURCE]), source_pitch * 4u, width, rows, pitch);

        for (int plane = 0; plane < 2; ++plane) {
            const auto &compiled = programs[plane];
            const auto &native = compiled.native;
            osvgpu_wddm_compute_general packet{};
            packet.magic = OSVGPU_WDDM_COMMAND_MAGIC;
            packet.version = OSVGPU_WDDM_COMMAND_VERSION;
            packet.size = OSVGPU_WDDM_COMPUTE_GENERAL_BASE_BYTES;
            packet.operation = OSVGPU_WDDM_COMMAND_COMPUTE_GENERAL;
            packet.code_bytes = static_cast<uint32_t>(native.program.code_bytes);
            packet.gprs = native.program.gprs;
            std::memcpy(packet.local, native.local_size, sizeof(packet.local));
            if (!osvgpu_capture_groups(static_cast<osvgpu_capture_plane>(plane), width, rows,
                    packet.grid))
                return failed("groups");
            packet.bindings = compiled.storage_count;
            D3DKMT_HANDLE handles[1 + 3] = {allocation[plane]};
            uint64_t write_mask = 0;
            for (uint32_t slot = 0; slot < compiled.storage_count; ++slot) {
                const uint32_t binding = compiled.storage[slot].binding;
                const int which = binding == 0 ? SOURCE : binding == 1 ? PICTURE : PARAMETERS;
                const size_t bytes = which == SOURCE ? source_bytes :
                    which == PICTURE ? picture_bytes : sizeof(osvgpu_capture_parameters);
                uint32_t access = 0;
                for (uint32_t a = 0; a < compiled.access_count; ++a)
                    if (compiled.accesses[a].slot == slot) access |= compiled.accesses[a].access;
                if (binding > 2 || !access) return failed("binding", binding);
                packet.buffer[slot] = {0, static_cast<uint32_t>(bytes), access};
                handles[1 + slot] = allocation[which];
                if (access & OSVGPU_SPIRV_COMPUTE_WRITE) {
                    if (which != PICTURE) return failed("writes-an-input", binding);
                    write_mask |= uint64_t{1} << (1 + slot);
                }
            }
            if (osvgpu_validate_wddm_compute_general(&packet, packet.size) != OSVGPU_OK)
                return failed("packet-limits", plane);
            status = osvgpu_submit_wddm_packet_mask(state, calls, &packet, packet.size, handles,
                1 + compiled.storage_count, write_mask);
            if (status != STATUS_SUCCESS) return failed("submit", status);
            std::printf("%ux%u %s: submitted %u x %u x %u groups\n", width, rows,
                plane ? "chroma" : "luma", packet.grid[0], packet.grid[1], packet.grid[2]);
        }

        D3DKMT_LOCK lock{};
        lock.hDevice = state.device;
        lock.hAllocation = allocation[PICTURE];
        lock.Flags.ReadOnly = 1;
        lock.Flags.LockEntire = 1;
        status = calls.lock(&lock); // waits for the GPU
        if (status != STATUS_SUCCESS || !lock.pData) return failed("lock-picture", status);
        if (lock.hAllocation) allocation[PICTURE] = lock.hAllocation;
        const auto *picture = static_cast<const uint8_t *>(lock.pData);
        size_t wrong = 0, first = 0, written = 0, wrong_luma = 0;
        for (size_t i = 0; i < picture_bytes; ++i) {
            written += picture[i] != 0xa5;
            if (picture[i] != reference[i]) {
                if (!wrong) first = i;
                ++wrong;
                wrong_luma += i < luma;
            }
        }
        std::printf("CAPTURE_NATIVE %ux%u source_pitch=%zu picture_pitch=%zu bytes=%zu "
            "changed_from_fill=%zu mismatching=%zu (luma %zu, chroma %zu)\n", width, rows,
            source_pitch * 4u, pitch, picture_bytes, written, wrong, wrong_luma,
            wrong - wrong_luma);
        if (wrong)
            std::printf("first mismatch at %zu: got %02x, want %02x\n", first, picture[first],
                reference[first]);
        const D3DKMT_UNLOCK unlock{state.device, 1, &allocation[PICTURE]};
        status = calls.unlock(&unlock);
        if (status != STATUS_SUCCESS) return failed("unlock", status);
        return wrong == 0 && written != 0;
    }();

    bool released = true;
    for (int i = 0; i < BUFFERS; ++i) {
        if (owned[i] && allocation[i]) {
            D3DKMT_DESTROYALLOCATION2 destroy{};
            destroy.hDevice = state.device;
            destroy.phAllocationList = &allocation[i];
            destroy.AllocationCount = 1;
            destroy.Flags.SynchronousDestroy = 1;
            if (calls.destroy_allocation(&destroy) != STATUS_SUCCESS) {
                released = failed("destroy-buffer", i);
                continue; // its pages stay committed
            }
        }
        if (memory[i]) VirtualFree(memory[i], 0, MEM_RELEASE);
    }
    const NTSTATUS cleanup = osvgpu_cleanup_wddm_probe(state, calls);
    if (cleanup != STATUS_SUCCESS) released = failed("cleanup", cleanup);
    return passed && released;
}

static int finish(const char *label, int status)
{
    probe_result(stdout, label, status == 0);
    return probe_finish(stdout, status);
}

struct capture_args {
    const char *compiler = nullptr;
    bool compile_only = false;
};

static int parse_mode(int, char *const argv[], void *data)
{
    auto &args = *static_cast<capture_args *>(data);
    if (!std::strcmp(argv[0], "--compile-only") && !args.compile_only) {
        args.compile_only = true;
        return 1;
    }
    if (!args.compiler && argv[0][0] && argv[0][0] != '-') {
        args.compiler = argv[0];
        return 1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    probe_options options{};
    capture_args mode;
    if (!probe_parse(argc, argv, parse_mode, &mode, &options) ||
        options.adapter != PROBE_OURS || !mode.compiler)
        return finish("arguments", 2);
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    char path[MAX_PATH];
    const DWORD length = GetFullPathNameA(mode.compiler, MAX_PATH, path, nullptr);
    if (!length || length >= MAX_PATH) return finish("compiler path", 2);
    HMODULE module = LoadLibraryExA(path, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!module) return failed("load-compiler", GetLastError()), finish("compiler setup", 2);
    const auto compile = reinterpret_cast<compile_fn>(reinterpret_cast<void *>(
        GetProcAddress(module, "osvgpu_compiler_compile_spirv_compute_profile")));
    const auto release = reinterpret_cast<osvgpu_compiler_free_fn>(reinterpret_cast<void *>(
        GetProcAddress(module, "osvgpu_compiler_free")));
    if (!compile || !release) return failed("compiler-exports"), finish("compiler setup", 2);
    static osvgpu_spirv_compute_profile programs[2];
    for (int plane = 0; plane < 2; ++plane)
        if (!compile_plane(plane, compile, programs[plane])) return finish("compiler checks", 1);
    bool passed = true;
    if (!mode.compile_only) {
        LUID luid{};
        if (!find_adapter(luid)) return finish("adapter setup", 2);
        const uint32_t sizes[][2] = {{1280, 800}, {1920, 1080}};
        for (const auto &size : sizes)
            if (!run_size(luid, programs, size[0], size[1])) {
                passed = false;
                break; // a refused or hung launch: do not send more
            }
    }
    for (int plane = 0; plane < 2; ++plane)
        release(&programs[plane].native.program);
    std::printf("%s colour pass %s\n", passed ? "PASS" : "FAIL",
        mode.compile_only ? "compile" : "on the GPU");
    return finish("capture native", passed ? 0 : 1);
}
