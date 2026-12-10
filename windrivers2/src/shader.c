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

/* A triangle GS can use the existing VS/PS packet when every vertex passes
 * through in order. Only accept declarations, register-identical MOVs, three
 * EMITs and RET. Component selectors outside a write mask do not matter. */
int osvgpu_triangle_passthrough(const uint32_t *code, size_t count,
    const uint8_t expected[32])
{
    uint32_t stage, words;
    uint8_t inputs[32] = {0}, outputs[32] = {0}, written[32] = {0};
    unsigned vertex = 0, declarations = 0;
    int position_in = -1, position_out = -1;
    if (!expected || osvgpu_shader_validate(code, count, &stage, &words) ||
        stage != OSVGPU_SHADER_GEOMETRY)
        return 0;
    for (unsigned i = 2; i < words; i += (code[i] >> 24) & 127) {
        const uint32_t *p = code + i;
        switch (*p) {
        case 0x0100185d: declarations |= 1; break; /* triangle input */
        case 0x0100285c: declarations |= 2; break; /* triangle strip output */
        case 0x0200005e: /* max output vertices */
            if (p[1] != 3) return 0;
            declarations |= 4;
            break;
        case 0x05000061: case 0x0400005f: { /* input SGV or ordinary input */
            const unsigned reg = p[3], mask = (p[1] >> 4) & 15;
            if ((p[1] & ~0xf0u) != 0x201002 || p[2] != 3 || reg >= 32 || !mask || inputs[reg]) return 0;
            if (*p == 0x05000061) {
                if (position_in >= 0 || p[4] != 1 || mask != 15) return 0;
                position_in = (int)reg;
            }
            inputs[reg] = mask;
            break;
        }
        case 0x04000067: case 0x03000065: { /* output SIV or ordinary output */
            const unsigned reg = p[2], mask = (p[1] >> 4) & 15;
            if ((p[1] & ~0xf0u) != 0x102002 || reg >= 32 || !mask || outputs[reg]) return 0;
            if (*p == 0x04000067) {
                if (position_out >= 0 || p[3] != 1 || mask != 15) return 0;
                position_out = (int)reg;
            }
            outputs[reg] = mask;
            break;
        }
        case 0x06000036: { /* mov oN.mask, v[vertex][N].swizzle */
            const unsigned reg = p[2], mask = (p[1] >> 4) & 15;
            if ((p[1] & ~0xf0u) != 0x102002 || (p[3] & ~0xff0u) != 0x201006 ||
                vertex >= 3 || p[4] != vertex || p[5] != reg || reg >= 32 ||
                !mask || mask != outputs[reg] || mask != inputs[reg]) return 0;
            for (unsigned c = 0; c < 4; ++c)
                if ((mask & (1u << c)) && ((p[3] >> (4 + 2*c)) & 3) != c) return 0;
            written[reg] = mask;
            break;
        }
        case 0x01000013: /* emit */
            if (vertex >= 3 || memcmp(written, expected, 32)) return 0;
            ++vertex;
            memset(written, 0, sizeof(written));
            break;
        case 0x0100003e: /* ret */
            return i + 1 == words && vertex == 3 && declarations == 7 &&
                position_in >= 0 && position_in == position_out &&
                !memcmp(inputs, expected, 32) && !memcmp(outputs, expected, 32);
        default: return 0;
        }
    }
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
