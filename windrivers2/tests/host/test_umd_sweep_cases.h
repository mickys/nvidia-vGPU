/* SPDX-License-Identifier: MIT */
#define UMD_PLAIN(X) \
    X(test_umd_draw) \
    X(test_umd_d3d12_adapter) \
    X(test_umd_d3d12_device) \
    X(test_umd_d3d9_caps) \
    X(test_umd_probe_record) \
    X(test_umd_adapter_record) \
    X(test_umd_d3d9_context) \
    X(test_umd_counters) \
    X(test_umd_format_query) \
    X(test_umd_multisample_query) \
    X(test_umd_compiler_reload) \
    X(test_umd_opened_trace) \
    X(test_umd_d3d11_table)

#define UMD_SPECIAL(X) \
    X(test_umd_shader_ownership) \
    X(test_umd_shader_ownership_geometry) \
    X(test_umd_tessellation) \
    X(test_umd_spirv)

#define UMD_CAPTURE(X) \
    X(test_capture_program_compile)

#define UMD_MODES(X) \
    X(stream_output, "--stream-output", plain) \
    X(queries, "--queries", plain) \
    X(shared_format_parity, "--shared-format-parity", plain) \
    X(texture1d, "--texture1d", plain) \
    X(dxgi_flip_table, "--dxgi-flip-table", dll) \
    X(rgba8_4x_off, "--rgba8-4x-off", dll) \
    X(rgba8_4x_off_10_1, "--rgba8-4x-off-10.1", dll) \
    X(rgba8_4x_release, "--rgba8-4x-release", rgba8_4x_off) \
    X(rgba8_4x_release_10_1, "--rgba8-4x-release-10.1", rgba8_4x_off) \
    X(rgba8_production, "--rgba8-production", rgba8_4x_off) \
    X(rgba8_production_10_0, "--rgba8-production-10.0", rgba8_4x_off) \
    X(staging_busy_10_1, "--staging-busy-10.1", dll) \
    X(staging_subresources_10_0, "--staging-subresources-10.0", dll) \
    X(staging_subresources_10_1, "--staging-subresources-10.1", dll) \
    X(array_sample_10_0, "--array-sample-10.0", array) \
    X(array_sample_10_1, "--array-sample-10.1", array) \
    X(d3d11_uav_clear, "--d3d11-uav-clear", dll) \
    X(d3d11_uav_create, "--d3d11-uav-create", dll) \
    X(rgba8_4x_on, "--rgba8-4x-on", dll) \
    X(rgba8_4x_compiled, "--rgba8-4x-compiled", dll) \
    X(rgba8_4x_compiled_10_0, "--rgba8-4x-compiled-10.0", dll) \
    X(bgra8_4x_compiled, "--bgra8-4x-compiled", dll) \
    X(bgra8_4x_compiled_10_0, "--bgra8-4x-compiled-10.0", dll) \
    X(geometry_mode, "--geometry", geometry)
