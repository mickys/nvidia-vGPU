/* SPDX-License-Identifier: MIT */
#include <assert.h>
#include "osvgpu/nvumd_escape.h"
#include "mgmt_escape_inputs.h"

int main(void)
{
    uint8_t nvml[sizeof(nvml664_input)], expected[sizeof(nvml)], gfx[sizeof(gfx665_input)];
    memcpy(nvml, nvml664_input, sizeof(nvml));
    memcpy(expected, nvml, sizeof(expected));
    assert(osvgpu_nvesc_root_alloc_matches(nvml, sizeof(nvml)) ==
           OSVGPU_INTERNAL_NV_MGMT_ESCAPES);
    if (OSVGPU_INTERNAL_NV_MGMT_ESCAPES) {
        const uint32_t client = 0xc1f00001u;
        osvgpu_nvesc_root_alloc_reply(nvml, client);
        expected[0x38] = 0x01;
        expected[0x3a] = 0xf0;
        expected[0x3b] = 0xc1;
        assert(osvgpu_nvesc_get32(nvml, 0x38) == client);
        assert(osvgpu_nvesc_get32(nvml, 0x44) == 0);
    }
    assert(!memcmp(nvml, expected, sizeof(nvml)));
    memcpy(nvml, nvml664_input, sizeof(nvml));
    nvml[0x34] = 1; /* Same numeric class under a different parent. */
    assert(!osvgpu_nvesc_root_alloc_matches(nvml, sizeof(nvml)));
    assert(osvgpu_nvesc_reply(nvml, sizeof(nvml), 0, 0, NULL) == OSVGPU_NVESC_UNSUPPORTED);
    memcpy(gfx, gfx665_input, sizeof(gfx));
    assert(osvgpu_nvesc_reply(gfx, sizeof(gfx), 0, 0, NULL) ==
           (OSVGPU_INTERNAL_NV_MGMT_ESCAPES ? OSVGPU_NVESC_PRIVATE_NOT_SUPPORTED : OSVGPU_NVESC_UNSUPPORTED));
    assert(!memcmp(gfx, gfx665_input, sizeof(gfx)));
    gfx[sizeof(gfx) - 1] = 1;
    assert(osvgpu_nvesc_reply(gfx, sizeof(gfx), 0, 0, NULL) == OSVGPU_NVESC_UNSUPPORTED);
    return 0;
}
