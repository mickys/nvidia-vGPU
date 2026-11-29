// SPDX-License-Identifier: MIT

/* The queue supplies a pinned, coherent scratch allocation of at least
 * 8 * width * height bytes. CE readback linearizes the 2x2 sample grid.
 * Both submits wait for scheduler completion before reusing scratch. */
static inline NTSTATUS osvgpu_submit_wddm_d16_sample_zero(
    osvgpu_wddm_probe_state &state, const osvgpu_wddm_calls &calls,
    D3DKMT_HANDLE source, D3DKMT_HANDLE destination, D3DKMT_HANDLE scratch,
    void *scratch_bytes, size_t scratch_size, uint32_t x, uint32_t y,
    uint32_t width, uint32_t height)
{
    if (!state.d16_msaa4) return STATUS_NOT_SUPPORTED;
    if (!source || !destination || !scratch || source == destination ||
        source == scratch || destination == scratch || !scratch_bytes)
        return STATUS_INVALID_PARAMETER;
    if (!width || !height || width > OSVGPU_SPIRV_RENDER_PASS_MAX_DIMENSION ||
        height > OSVGPU_SPIRV_RENDER_PASS_MAX_DIMENSION || x > UINT32_MAX / 2u ||
        y > UINT32_MAX / 2u || uint64_t{8} * width * height > scratch_size)
        return STATUS_INVALID_PARAMETER;
    osvgpu_wddm_d16_upload readback{0, 0, 0, 0, 0, width * 4u,
        x * 2u, y * 2u, width * 2u, height * 2u};
    NTSTATUS status = osvgpu_submit_wddm_d16_transfer(state, calls, readback,
        source, scratch, true, true);
    if (status != STATUS_SUCCESS) return status;

    MemoryBarrier();
    auto *bytes = static_cast<unsigned char *>(scratch_bytes);
    for (uint32_t row = 0; row < height; ++row) {
        for (uint32_t col = 0; col < width; ++col) {
            // Sample index zero is at (0,0) in the 2x2 storage grid.
            const size_t src = size_t{row} * width * 8u + size_t{col} * 4u;
            const size_t dst = (size_t{row} * width + col) * 2u;
            bytes[dst] = bytes[src];
            bytes[dst + 1] = bytes[src + 1];
        }
    }
    MemoryBarrier();
    osvgpu_wddm_d16_upload upload{0, 0, 0, 0, 0, width * 2u, x, y, width, height};
    return osvgpu_submit_wddm_d16_transfer(state, calls, upload,
        scratch, destination, false, true);
}
