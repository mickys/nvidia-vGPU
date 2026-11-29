// SPDX-License-Identifier: MIT
// Private physical-mode WDDM fixture. Uses no public Vulkan limit overrides.
#define WIN32_NO_STATUS
#include <dxgi1_4.h>
#undef WIN32_NO_STATUS
#include <winternl.h>
#include <ntstatus.h>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cerrno>
#include "osvgpu_vulkan_wddm.hpp"
#include "osvgpu/wddm_compute_general_protocol.h"

using compile_profile_fn = int (*)(const osvgpu_spirv_request *,
    osvgpu_spirv_compute_profile *, char *, uint32_t);

static bool rejected(const char *phase, unsigned long detail = 0)
{
    std::fprintf(stderr, "GENERAL_EARLY_EXIT phase=%s detail=0x%08lx\n", phase, detail);
    return false;
}

static bool status_ok(const char *operation, NTSTATUS status)
{
    if (status == STATUS_SUCCESS) return true;
    return rejected(operation, static_cast<unsigned long>(status));
}

[[maybe_unused]] static bool find_adapter(LUID &luid)
{
    IDXGIFactory1 *factory = nullptr;
    const HRESULT factory_status = CreateDXGIFactory1(__uuidof(IDXGIFactory1),
        reinterpret_cast<void **>(&factory));
    if (FAILED(factory_status))
        return rejected("dxgi-create-factory", static_cast<unsigned long>(factory_status));
    bool found = false;
    for (UINT i = 0; !found; ++i) {
        IDXGIAdapter1 *adapter = nullptr;
        if (FAILED(factory->EnumAdapters1(i, &adapter))) break;
        DXGI_ADAPTER_DESC1 desc{};
        if (SUCCEEDED(adapter->GetDesc1(&desc)) && desc.VendorId == 0x10de && desc.DeviceId == 0x26b1) {
            luid = desc.AdapterLuid;
            found = true;
        }
        adapter->Release();
    }
    factory->Release();
    return found || rejected("dxgi-find-vgpu");
}

struct scene {
    const char *name, *shader;
    std::array<uint32_t, 3> grid, local;
    uint32_t words, shared, barriers;
};

static const scene scenes[] = {
    {"workgroup", "general-workgroup.spv", {1,1,1}, {128,1,1}, 128, 16384, 1},
    {"grid-x", "general-grid-x.spv", {65535,1,1}, {1,1,1}, 65535, 0, 0},
    {"grid-y", "general-grid-y.spv", {1,65535,1}, {1,1,1}, 65535, 0, 0},
    {"grid-z", "general-grid-z.spv", {1,1,65535}, {1,1,1}, 65535, 0, 0},
};

static bool compile_scene(const scene &spec, compile_profile_fn compile,
    osvgpu_spirv_compute_profile &compiled, uint32_t abi)
{
    FILE *shader = std::fopen(spec.shader, "rb");
    if (!shader) return rejected("open-shader", errno);
    uint32_t words[4096];
    const size_t count = std::fread(words, sizeof(words[0]), std::size(words), shader);
    const bool read = !std::ferror(shader) && std::feof(shader) && count >= 5;
    std::fclose(shader);
    if (!read) return rejected("read-shader", static_cast<unsigned long>(count));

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
    compiled.abi = abi;
    compiled.native.program.size = sizeof(compiled.native.program);
    compiled.native.program.abi = OSVGPU_COMPILER_ABI;
    char error[256]{};
    const int status = compile(&request, &compiled, error, sizeof(error));
    if (abi == OSVGPU_SPIRV_COMPUTE_PROFILE_ABI) {
        if ((status != OSVGPU_COMPILE_UNSUPPORTED && status != OSVGPU_COMPILE_INVALID) ||
            compiled.native.program.code)
            return rejected("legacy-compiler-control", static_cast<unsigned long>(status));
        std::puts("GENERAL_LEGACY_COMPILER_CONTROL=PASS");
        return true;
    }
    if (status) {
        std::fprintf(stderr, "%s compiler result %d (%s)\n", spec.name, status, error);
        return rejected("compile-private-shader", static_cast<unsigned long>(status));
    }
    const auto &native = compiled.native;
    if (std::memcmp(native.local_size, spec.local.data(), sizeof(native.local_size)) ||
        native.shared_bytes != spec.shared || native.control_barriers != spec.barriers ||
        !native.program.code || !native.program.code_bytes ||
        native.program.code_bytes > OSVGPU_COMPUTE_GENERAL_MAX_CODE_BYTES ||
        compiled.storage_count != 1 || compiled.access_count != 1 ||
        compiled.accesses[0].slot || compiled.accesses[0].offset ||
        compiled.accesses[0].access != OSVGPU_SPIRV_COMPUTE_WRITE || compiled.accesses[0].stride != 4)
        return rejected("validate-compiler-result");
    std::printf("GENERAL_COMPILED %s local=%u,%u,%u shared=%u barriers=%u gprs=%u bytes=%zu\n",
        spec.name, native.local_size[0], native.local_size[1], native.local_size[2],
        native.shared_bytes, native.control_barriers, native.program.gprs,
        static_cast<size_t>(native.program.code_bytes));
    return true;
}

static constexpr uint32_t sentinel = 0xa5b9c7d3u;


static bool run_scene(LUID luid, const scene &spec, const osvgpu_spirv_compute &native, bool bind)
{
    const osvgpu_wddm_calls calls{
        D3DKMTOpenAdapterFromLuid, D3DKMTQueryAdapterInfo, D3DKMTCreateDevice, D3DKMTCreateContext,
        osvgpu_kmt_create_allocation, osvgpu_kmt_destroy_allocation, D3DKMTDestroyContext,
        osvgpu_kmt_destroy_device, D3DKMTCloseAdapter, D3DKMTRender,
        D3DKMTSignalSynchronizationObjectFromGpu2, D3DKMTLock, D3DKMTUnlock,
        bind ? D3DKMTEscape : nullptr,
    };
    osvgpu_wddm_probe_state state{};
    D3DKMT_CREATECONTEXT context{};
    const bool passed = [&] {
        if (!status_ok("open WDDM queue", osvgpu_open_wddm_transfer_queue(luid, state, context, calls)))
            return false;
        const UINT output_bytes = (spec.words * 4 + 4 + 4095) & ~4095u;
        const UINT sizes[] = {4096, output_bytes};
        for (UINT i = 0; i < 2; ++i) {
            auto &buffer = state.buffers[i];
            buffer.backing = VirtualAlloc(nullptr, sizes[i], MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
            if (!buffer.backing) return rejected("allocate-host-backing", GetLastError());
            if (!i) {
                std::memcpy(buffer.backing, native.program.code, native.program.code_bytes);
            } else {
                auto *words = static_cast<uint32_t *>(buffer.backing);
                for (UINT j = 0; j < output_bytes / 4; ++j)
                    words[j] = sentinel;
            }
            if (!status_ok("create WDDM buffer", osvgpu_create_wddm_buffer(state.device, buffer.backing,
                    sizes[i], buffer.allocation, buffer.owned, calls)))
                return false;
        }

        osvgpu_wddm_compute_general packet{};
        packet.magic = OSVGPU_WDDM_COMMAND_MAGIC;
        packet.version = OSVGPU_WDDM_COMMAND_VERSION;
        packet.size = OSVGPU_WDDM_COMPUTE_GENERAL_BASE_BYTES;
        packet.operation = OSVGPU_WDDM_COMMAND_COMPUTE_GENERAL;
        packet.code_bytes = static_cast<uint32_t>(native.program.code_bytes);
        packet.gprs = native.program.gprs;
        packet.shared_bytes = native.shared_bytes;
        packet.local_bytes = native.program.local_bytes;
        packet.barriers = native.control_barriers;
        std::memcpy(packet.grid, spec.grid.data(), sizeof(packet.grid));
        std::memcpy(packet.local, native.local_size, sizeof(packet.local));
        packet.bindings = 1;
        packet.buffer[0] = {0, spec.words * 4, OSVGPU_SPIRV_COMPUTE_WRITE};
        const D3DKMT_HANDLE handles[] = {state.buffers[0].allocation, state.buffers[1].allocation};
        const NTSTATUS status = osvgpu_submit_wddm_packet(state, calls, &packet, packet.size, handles, 2, 1);
        if (bind ? !status_ok("submit command 47", status) : status != STATUS_NOT_SUPPORTED) {
            std::fprintf(stderr, "unexpected command 47 result 0x%08lx (bound=%d)\n",
                static_cast<unsigned long>(status), bind);
            return rejected(bind ? "submit-bound-command" : "refuse-unbound-command",
                static_cast<unsigned long>(status));
        }

        auto &output = state.buffers[1];
        D3DKMT_LOCK lock{};
        lock.hDevice = state.device;
        lock.hAllocation = output.allocation;
        lock.Flags.ReadOnly = 1;
        lock.Flags.LockEntire = 1;
        if (!status_ok("lock output after retirement", calls.lock(&lock))) return false;
        state.destination_locked = true;
        if (lock.hAllocation) output.allocation = lock.hAllocation;
        if (!lock.pData) return rejected("validate-lock-address");
        const auto *words = static_cast<const uint32_t *>(lock.pData);
        for (UINT i = 0; i < output_bytes / 4; ++i) {
            const uint32_t expected = !bind || i >= spec.words ? sentinel :
                spec.shared ? 3968u + (i ^ 1u) : i + 123u;
            if (words[i] != expected) {
                std::fprintf(stderr, "%s offset %u got 0x%08x expected 0x%08x\n",
                    spec.name, i * 4, words[i], expected);
                return rejected("verify-full-readback", i * 4);
            }
        }
        if (bind)
            std::printf("GENERAL_READBACK=PASS %s groups=%u,%u,%u bytes=%u\n",
                spec.name, spec.grid[0], spec.grid[1], spec.grid[2], output_bytes);
        else
            std::puts("GENERAL_UNBOUND_COMMAND=REFUSED");
        return true;
    }();
    return status_ok("release WDDM queue", osvgpu_cleanup_wddm_probe(state, calls)) && passed;
}

int main(int argc, char **argv)
{
    if (argc < 2 || argc > 3 || (argc == 3 && std::strcmp(argv[2], "--compile-only")))
        return rejected("arguments", argc), 1;
    const bool compile_only = argc == 3;
    char path[MAX_PATH];
    const DWORD length = GetFullPathNameA(argv[1], MAX_PATH, path, nullptr);
    if (!length) return rejected("compiler-full-path", GetLastError()), 1;
    if (length >= MAX_PATH) return rejected("compiler-path-too-long", length), 1;
    HMODULE module = LoadLibraryExA(path, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!module) return rejected("load-compiler-dll", GetLastError()), 1;
    std::puts("GENERAL_RUNNER_STAGE=COMPILER_LOADED");
    const auto compile = reinterpret_cast<compile_profile_fn>(
        GetProcAddress(module, "osvgpu_compiler_compile_spirv_compute_profile"));
    const auto release = reinterpret_cast<osvgpu_compiler_free_fn>(
        GetProcAddress(module, "osvgpu_compiler_free"));
    LUID luid{};
    if (!compile || !release) return rejected("resolve-compiler-exports", ERROR_PROC_NOT_FOUND), 1;
    if (!compile_only && !find_adapter(luid)) return 1;

    osvgpu_spirv_compute_profile legacy{};
    if (!compile_scene(scenes[0], compile, legacy, OSVGPU_SPIRV_COMPUTE_PROFILE_ABI)) return 1;
    for (const auto &spec : scenes) {
        osvgpu_spirv_compute_profile compiled{};
        bool passed = compile_scene(spec, compile, compiled, OSVGPU_SPIRV_COMPUTE_GENERAL_PROFILE_ABI);
        if (passed && !compile_only)
            passed = (!spec.shared || run_scene(luid, spec, compiled.native, false)) &&
                run_scene(luid, spec, compiled.native, true);
        if (compiled.native.program.code) release(&compiled.native.program);
        if (!passed) return 1;
    }
    FreeLibrary(module);
    return 0;
}
