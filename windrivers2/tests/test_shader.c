#include "osvgpu/shader.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
int main(void)
{
    /* Microsoft compiler output for the suite's position, color and UV GS. */
    uint32_t gs[] = {
        0x20040, 0x57, 0x5000061, 0x2010f2, 0x3, 0x0, 0x1,
        0x400005f, 0x2010f2, 0x3, 0x1, 0x400005f, 0x201032, 0x3,
        0x2, 0x100185d, 0x100285c, 0x4000067, 0x1020f2, 0x0, 0x1,
        0x3000065, 0x1020f2, 0x1, 0x3000065, 0x102032, 0x2, 0x200005e,
        0x3, 0x6000036, 0x1020f2, 0x0, 0x201e46, 0x0, 0x0,
        0x6000036, 0x1020f2, 0x1, 0x201e46, 0x0, 0x1, 0x6000036,
        0x102032, 0x2, 0x201046, 0x0, 0x2, 0x1000013, 0x6000036,
        0x1020f2, 0x0, 0x201e46, 0x1, 0x0, 0x6000036, 0x1020f2,
        0x1, 0x201e46, 0x1, 0x1, 0x6000036, 0x102032, 0x2,
        0x201046, 0x1, 0x2, 0x1000013, 0x6000036, 0x1020f2, 0x0,
        0x201e46, 0x2, 0x0, 0x6000036, 0x1020f2, 0x1, 0x201e46,
        0x2, 0x1, 0x6000036, 0x102032, 0x2, 0x201046, 0x2,
        0x2, 0x1000013, 0x100003e,
    };
    const uint8_t masks[32] = {15, 15, 3};
    assert(osvgpu_triangle_passthrough(gs, sizeof(gs)/sizeof(*gs), masks));
    gs[sizeof(gs)/sizeof(*gs)-4] = 0; /* source vertex two changed to zero */
    assert(!osvgpu_triangle_passthrough(gs, sizeof(gs)/sizeof(*gs), masks));
    uint32_t stage, count;
    const uint32_t vs[] = {0x10040, 3, 0x0100003e}; /* vs_4_0; ret */
    const uint32_t vs_4_1[] = {0x10041, 3, 0x0100003e};
    const uint32_t custom[] = {0x40, 6, 53, 3, 0xdeadbeef, 0x0100003e};
    uint32_t bad[] = {0x40, 3, 0x0100003e};
    assert(!osvgpu_shader_validate(vs, 3, &stage, &count));
    assert(stage == OSVGPU_SHADER_VERTEX && count == 3);
    assert(!osvgpu_shader_validate(vs_4_1, 3, &stage, &count));
    assert(stage == OSVGPU_SHADER_VERTEX && count == 3);
    assert(!osvgpu_shader_validate(custom, 6, &stage, &count));
    assert(stage == OSVGPU_SHADER_PIXEL && count == 6);
    assert(osvgpu_shader_validate(vs, 2, &stage, &count));
    bad[1] = 0xffffffff;
    assert(osvgpu_shader_validate(bad, 3, &stage, &count));
    bad[1] = 3; bad[2] = 0; /* zero length must not loop forever */
    assert(osvgpu_shader_validate(bad, 3, &stage, &count));
    bad[2] = 0x0200003e; /* instruction crosses end */
    assert(osvgpu_shader_validate(bad, 3, &stage, &count));
    bad[2] = 53; /* truncated custom-data count */
    assert(osvgpu_shader_validate(bad, 3, &stage, &count));
    bad[0] = 0x30040; bad[2] = 0x0100003e;
    assert(osvgpu_shader_validate(bad, 3, &stage, &count));
    bad[0] = 0x42;
    assert(osvgpu_shader_validate(bad, 3, &stage, &count));
    bad[0] = 0x50;
    assert(!osvgpu_shader_validate(bad, 3, &stage, &count));
    assert(stage == OSVGPU_SHADER_PIXEL && count == 3);
    bad[0] = 0x10050;
    assert(!osvgpu_shader_validate(bad, 3, &stage, &count));
    assert(stage == OSVGPU_SHADER_VERTEX && count == 3);
    assert(osvgpu_shader_validate(bad, 2, &stage, &count));
    bad[0] = 0x20050;
    assert(!osvgpu_shader_validate(bad, 3, &stage, &count));
    assert(stage == OSVGPU_SHADER_GEOMETRY && count == 3);
    for (uint32_t type = 3; type <= 5; ++type) {
        bad[0] = (type << 16) | 0x50;
        assert(osvgpu_shader_validate(bad, 3, &stage, &count));
    }
    bad[0] = 0x51;
    assert(osvgpu_shader_validate(bad, 3, &stage, &count));
    uint32_t sph[32]; unsigned char code[112], image[8192];
    size_t size, used;
    for (unsigned i=0;i<32;i++) sph[i]=0xa5000000u+i;
    memset(code,0x3c,sizeof(code)); memset(image,0xcc,sizeof(image));
    assert(!osvgpu_shader_image_size(sizeof(code),sizeof(image),&size) && size==4096);
    assert(!osvgpu_shader_image_pack(sph,code,sizeof(code),image,size,&used) && used==240);
    assert(!memcmp(image,sph,128) && !memcmp(image+128,code,sizeof(code)));
    for (size_t i=used;i<size;i++) assert(image[i]==0);
    for (size_t i=size;i<sizeof(image);i++) assert(image[i]==0xcc);
    assert(osvgpu_shader_image_size(0,4096,&size));
    assert(osvgpu_shader_image_size(15,4096,&size));
    assert(osvgpu_shader_image_size(112,4095,&size));
    assert(osvgpu_shader_image_size(UINT32_MAX-15u,4096,&size));
    assert(osvgpu_shader_image_pack(sph,code,sizeof(code),image,128,&used) && used==0);
    puts("shader framing/image layout ok");
    return 0;
}
