// SPDX-License-Identifier: MIT

static int compile_wddm_compute_profile(HMODULE compiler, const osvgpu_spirv_request &request,
    osvgpu_spirv_compute &compiled, char (&error)[256], bool admit_grid, bool admit_static_store,
    bool &grid, bool &static_store)
{
    FARPROC proc = GetProcAddress(compiler, "osvgpu_compiler_compile_spirv_compute_profile");
    decltype(&osvgpu_compiler_compile_spirv_compute_profile) compile = nullptr;
    std::memcpy(&compile, &proc, sizeof(compile));
    if (!compile) return OSVGPU_COMPILE_UNSUPPORTED;

    osvgpu_spirv_compute_profile profile{};
    profile.size = sizeof(profile);
    profile.abi = OSVGPU_SPIRV_COMPUTE_PROFILE_ABI;
    profile.native.program.size = sizeof(profile.native.program);
    profile.native.program.abi = OSVGPU_COMPILER_ABI;
    const int status = compile(&request, &profile, error, sizeof(error));
    compiled = profile.native;
    if (status != 0) return status;

    const auto &program = compiled.program;
    if (profile.storage_count != 1 || profile.storage[0].set || profile.storage[0].binding ||
        compiled.local_size[1] != 1 || compiled.local_size[2] != 1 ||
        program.cb_mask != 1 || program.local_bytes || program.sampler_mask ||
        compiled.shared_bytes || compiled.call_stack_bytes_per_warp || compiled.control_barriers)
        return OSVGPU_COMPILE_UNSUPPORTED;
    const auto *code = static_cast<const uint8_t *>(program.code);
    if (admit_grid && compiled.local_size[0] == OSVGPU_COMPUTE_GRID_LOCAL_X &&
        osvgpu_wddm_compute_grid_code_matches(code, program.code_bytes, program.gprs)) {
        grid = true;
        return 0;
    }
    if (admit_static_store && compiled.local_size[0] == 1 && profile.access_count == 1 &&
        !profile.flags && !profile.reads_num_workgroups) {
        const auto &access = profile.accesses[0];
        uint32_t value;
        if (access.slot == 0 && access.access == OSVGPU_SPIRV_COMPUTE_WRITE &&
            access.bytes == 4 && !access.stride &&
            osvgpu_wddm_decode_static_store(code, program.code_bytes, program.gprs,
                access.offset, &value)) {
            compiled.storage_offset = access.offset;
            static_store = true;
            return 0;
        }
    }
    return OSVGPU_COMPILE_UNSUPPORTED;
}

static int compile_wddm_compute_tile(HMODULE compiler, const osvgpu_spirv_request &request,
    osvgpu_spirv_compute &compiled, char (&error)[256], bool allow_subgroup)
{
    FARPROC proc = GetProcAddress(compiler, "osvgpu_compiler_compile_spirv_compute_profile");
    decltype(&osvgpu_compiler_compile_spirv_compute_profile) compile = nullptr;
    std::memcpy(&compile, &proc, sizeof(compile));
    if (!compile) return OSVGPU_COMPILE_UNSUPPORTED;
    osvgpu_spirv_compute_profile profile{};
    profile.size = sizeof(profile);
    constexpr uint32_t spirv_capability_group_non_uniform = 61u;
    const bool subgroup = allow_subgroup && request.dwords > 8 &&
        request.code[8] == spirv_capability_group_non_uniform;
    profile.abi = subgroup ? OSVGPU_SPIRV_COMPUTE_PROFILE_ABI :
        OSVGPU_SPIRV_COMPUTE_TILED_PROFILE_ABI;
    profile.native.program.size = sizeof(profile.native.program);
    profile.native.program.abi = OSVGPU_COMPILER_ABI;
    const int status = compile(&request, &profile, error, sizeof(error));
    compiled = profile.native;
    if (status) return status;
    const auto &program = compiled.program;
    if (subgroup && profile.abi == OSVGPU_SPIRV_COMPUTE_PROFILE_ABI &&
        profile.storage_count == 1 && !profile.storage[0].set && !profile.storage[0].binding &&
        compiled.local_size[0] == osvgpu_compute_subgroup_local_x(program.code_bytes) &&
        compiled.local_size[1] == 1 && compiled.local_size[2] == 1 &&
        !compiled.shared_bytes && !compiled.control_barriers &&
        osvgpu_wddm_compute_subgroup_code_matches(static_cast<const uint8_t *>(program.code),
            program.code_bytes, program.gprs))
        return 0;
    if (profile.abi != OSVGPU_SPIRV_COMPUTE_TILED_PROFILE_ABI ||
        profile.storage_count != 1 || profile.storage[0].set || profile.storage[0].binding ||
        compiled.local_size[0] != 1 || compiled.local_size[1] != 1 ||
        compiled.local_size[2] != 1 || program.cb_mask != 1 || program.local_bytes ||
        program.sampler_mask || compiled.shared_bytes ||
        compiled.call_stack_bytes_per_warp || compiled.control_barriers ||
        !osvgpu_wddm_compute_tiled_code_matches(static_cast<const uint8_t *>(program.code),
            program.code_bytes, program.gprs))
        return OSVGPU_COMPILE_UNSUPPORTED;
    return 0;
}
