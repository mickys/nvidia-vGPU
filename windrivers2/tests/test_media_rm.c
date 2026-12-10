/* SPDX-License-Identifier: MIT */
#include <assert.h>
#include "osvgpu/nvumd_escape.h"

int main(void)
{
    const uint32_t classes[] = {0xc9b0, 0xc9b7, 0xc9d1, 0xc9fa, 0xa06c, 0xc56f};
    uint8_t packet[0x54] = {0};
    osvgpu_nvesc_put32(packet, 0, OSVGPU_NVESC_MAGIC);
    osvgpu_nvesc_put32(packet, 4, OSVGPU_NVESC_VERSION);
    osvgpu_nvesc_put32(packet, 0xc, OSVGPU_NVESC_TAG);
    osvgpu_nvesc_put32(packet, 0x10, OSVGPU_NVESC_RM_ALLOC);
    for (unsigned i = 0; i < sizeof(classes)/sizeof(classes[0]); ++i) {
        uint32_t bytes = classes[i] == 0xc9fa ? 0x50 : 0x54;
        osvgpu_nvesc_put32(packet, 8, bytes);
        osvgpu_nvesc_put32(packet, 0x3c, classes[i]);
        osvgpu_nvesc_put32(packet, 0x40, bytes - 0x48);
        assert(osvgpu_nvesc_media_alloc_class(packet, bytes) == classes[i]);
        assert(!osvgpu_nvesc_media_alloc_class(packet, bytes - 1));
    }
    osvgpu_nvesc_put32(packet, 0x3c, 0x83de);
    assert(!osvgpu_nvesc_media_alloc_class(packet, sizeof(packet)));
    return 0;
}
