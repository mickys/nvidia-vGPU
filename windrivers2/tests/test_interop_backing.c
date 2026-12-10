#include <assert.h>
#include "osvgpu/interop_backing.h"
int main(void)
{
    assert(osvgpu_interop_section_candidate(1,0,1,1,1,0) == EXPECT_BACKING);
    assert(!osvgpu_interop_section_candidate(0,0,1,1,1,0));
    assert(!osvgpu_interop_section_candidate(1,1,1,1,1,0));
    assert(!osvgpu_interop_section_candidate(1,0,2,1,1,0));
    assert(!osvgpu_interop_section_candidate(1,0,1,2,1,0));
    assert(!osvgpu_interop_section_candidate(1,0,1,1,4,0));
    assert(!osvgpu_interop_section_candidate(1,0,1,1,1,1));
    osvgpu_umd_resource_desc resource = {
        .magic = OSVGPU_UMD_RESOURCE_MAGIC, .version = OSVGPU_UMD_RESOURCE_VERSION,
        .size = sizeof(resource), .width = 65, .height = 17, .pitch = 512,
        .format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM, .allocation_bytes = 65536,
    };
    osvgpu_umd_resource_desc allocation = resource, out = {0};
    allocation.gpu_virtual_address = 0x12340000;
    assert(osvgpu_interop_open_layout(&resource, sizeof(resource), &allocation,
        sizeof(allocation), &out) == EXPECT_BACKING);
    if (EXPECT_BACKING)
        assert(!memcmp(&resource, &out, sizeof(out)));
    assert(!osvgpu_interop_open_layout(&resource, 0, &allocation, sizeof(allocation), &out));
    allocation.pitch = 256;
    assert(!osvgpu_interop_open_layout(&resource, sizeof(resource), &allocation, sizeof(allocation), &out));
    resource.pitch = allocation.pitch;
    assert(!osvgpu_interop_open_layout(&resource, sizeof(resource), &allocation, sizeof(allocation), &out));
}
