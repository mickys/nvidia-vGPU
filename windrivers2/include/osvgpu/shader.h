#ifndef OSVGPU_SHADER_H
#define OSVGPU_SHADER_H
#include <stddef.h>
#include <stdint.h>
#define OSVGPU_SHADER_MAX_DWORDS 65536u
#define OSVGPU_SHADER_PIXEL 0u
#define OSVGPU_SHADER_VERTEX 1u
#define OSVGPU_SHADER_GEOMETRY 2u
/* Validate instruction framing of a SM4.0 tokenized program. This does not
 * validate operands or imply that an opcode has a native-code lowering. */
int osvgpu_shader_validate(const uint32_t *code, size_t available_dwords,
    uint32_t *stage, uint32_t *dwords);
#define OSVGPU_SHADER_HEADER_BYTES 128u
/* Turing/Ada image: 128-byte SPH then 128-bit instructions, page padded. */
static inline int osvgpu_shader_code_is_framed(uint32_t code_bytes)
{
    return code_bytes != 0 && code_bytes % 16u == 0;
}

int osvgpu_shader_image_size(uint32_t code_bytes, size_t allocation_limit,
    size_t *allocation_bytes);
int osvgpu_shader_image_pack(const uint32_t sph[32], const void *code,
    uint32_t code_bytes, void *image, size_t image_bytes, size_t *used_bytes);
#endif
