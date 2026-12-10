#ifndef OSVGPU_INTEROP_BACKING_H
#define OSVGPU_INTEROP_BACKING_H

#ifndef OSVGPU_INTERNAL_INTEROP_BACKING
#define OSVGPU_INTERNAL_INTEROP_BACKING 0
#endif

/* A single pitch-linear BGRA capture texture can use the same VidMm section
 * as a shared texture without publishing a handle or changing access rights. */
static inline int osvgpu_interop_section_candidate(int default_bgra_srv,
    unsigned misc, unsigned mips, unsigned layers, unsigned samples, int primary)
{
    return OSVGPU_INTERNAL_INTEROP_BACKING && default_bgra_srv && !misc &&
        mips == 1 && layers == 1 && samples == 1 && !primary;
}

/* Only the per-allocation copy can have a KMD-populated GPU address.
 * The open result supplies the allocation handle in the opener's process. */
#include "umd_protocol.h"
#include <string.h>
static inline int osvgpu_interop_open_layout(const void *resource_data, unsigned resource_size,
    const void *allocation_data, unsigned allocation_size, osvgpu_umd_resource_desc *out)
{
    osvgpu_umd_resource_desc resource, allocation;
    if (!OSVGPU_INTERNAL_INTEROP_BACKING || !resource_data || !allocation_data ||
        resource_size != sizeof(resource) || allocation_size != sizeof(allocation))
        return 0;
    memcpy(&resource, resource_data, sizeof(resource));
    memcpy(&allocation, allocation_data, sizeof(allocation));
    allocation.gpu_virtual_address = 0;
    if (memcmp(&resource, &allocation, sizeof(resource)) ||
        resource.magic != OSVGPU_UMD_RESOURCE_MAGIC || resource.size != sizeof(resource) ||
        resource.version != OSVGPU_UMD_RESOURCE_VERSION || resource.flags || resource.shared_format ||
        resource.format != OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM ||
        resource.user_address || resource.gpu_virtual_address || !resource.width || !resource.height ||
        resource.width > OSVGPU_UMD_MAX_TEXTURE_DIMENSION || resource.height > OSVGPU_UMD_MAX_TEXTURE_DIMENSION ||
        resource.pitch < 4u * resource.width || (resource.pitch % OSVGPU_UMD_ROW_ALIGNMENT) ||
        (uint64_t)resource.pitch * resource.height > resource.allocation_bytes)
        return 0;
    *out = resource;
    return 1;
}
#endif
