#include "osvgpu/shader.h"
#include <string.h>

int osvgpu_shader_validate_framing(const uint32_t *code, size_t available_dwords)
{
    uint32_t count, offset;
    if (!code || available_dwords < 2) return -1;
    count = code[1];
    if (count < 3 || count > OSVGPU_SHADER_MAX_DWORDS || count > available_dwords)
        return -1;
    for (offset = 2; offset < count;) {
        uint32_t length;
        /* CUSTOMDATA (53) has a full-width count in its second token. */
        if ((code[offset] & 0x7ffu) == 53u) {
            if (count - offset < 2) return -1;
            length = code[offset + 1];
            if (length < 2) return -1;
        } else {
            length = (code[offset] >> 24) & 0x7fu;
            if (!length) return -1;
        }
        if (length > count - offset) return -1;
        offset += length;
    }
    return 0;
}

int osvgpu_shader_validate(const uint32_t *code, size_t available_dwords,
    uint32_t *stage, uint32_t *dwords)
{
    uint32_t type, version;
    if (!code || !stage || !dwords || available_dwords < 2) return -1;
    *stage = *dwords = 0;
    type = code[0] >> 16;
    version = code[0] & 0xffffu;
    if (type > OSVGPU_SHADER_GEOMETRY ||
        (version != 0x40u && version != 0x41u &&
         version != 0x50u))
        return -1;
    if (osvgpu_shader_validate_framing(code, available_dwords) != 0)
        return -1;
    *stage = type;
    *dwords = code[1];
    return 0;
}

int osvgpu_shader_image_size(uint32_t code_bytes, size_t allocation_limit,
    size_t *allocation_bytes)
{
    uint64_t size;
    if (!allocation_bytes) return -1;
    *allocation_bytes = 0;
    if (!osvgpu_shader_code_is_framed(code_bytes)) return -1;
    size = ((uint64_t)code_bytes + OSVGPU_SHADER_HEADER_BYTES + 4095u) & ~UINT64_C(4095);
    if (size > SIZE_MAX || size > allocation_limit) return -1;
    *allocation_bytes = (size_t)size;
    return 0;
}

int osvgpu_shader_image_pack(const uint32_t sph[32], const void *code,
    uint32_t code_bytes, void *image, size_t image_bytes, size_t *used_bytes)
{
    size_t size;
    if (!used_bytes) return -1;
    *used_bytes = 0;
    if (!sph || !code || !image ||
        osvgpu_shader_image_size(code_bytes, image_bytes, &size)) return -1;
    memset(image, 0, size);
    memcpy(image, sph, OSVGPU_SHADER_HEADER_BYTES);
    memcpy((unsigned char *)image + OSVGPU_SHADER_HEADER_BYTES, code, code_bytes);
    *used_bytes = OSVGPU_SHADER_HEADER_BYTES + (size_t)code_bytes;
    return 0;
}
