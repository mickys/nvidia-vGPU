#include "osvgpu/wire.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static unsigned char input[131072], actual[131072], expected[131072];
static unsigned cases;

/* Decode documented methods independently of the encoder's surface helpers.
 * The CPU byte oracle checks addresses, extents and guards, not GPU execution. */
static void decode(const uint32_t *push, size_t words, uint32_t *r)
{
    static const unsigned methods[] = {0,0x200,0x290,0x29c,0x2dc,0x2ac,0x230,0x244,0x888,0x88c,0x8b0};
    static const unsigned counts[] = {1,10,1,1,1,1,4,5,1,1,12};
    size_t pos = 0;
    memset(r, 0, 0x900);
    for (size_t i = 0; i < sizeof(methods)/sizeof(methods[0]); ++i) {
        assert(pos < words);
        const uint32_t h = push[pos++];
        assert((h & 0xe0000000u) == 0x20000000u);
        assert(((h >> 13) & 7u) == 3u);
        assert((h & 0x1fffu) * 4u == methods[i]);
        assert(((h >> 16) & 0x1fffu) == counts[i]);
        assert(counts[i] <= words - pos);
        memcpy(r + methods[i]/4, push + pos, counts[i]*4u);
        pos += counts[i];
    }
    assert(pos == words && words == 49);
    assert(r[0] == 0x902d && r[0x200/4] == 0xf3 && r[0x230/4] == 0xf3);
    assert(r[0x204/4] == 1 && r[0x234/4] == 1);
    assert(!r[0x208/4] && !r[0x238/4]);
    assert(r[0x20c/4] == 1 && r[0x23c/4] == 1);
    assert(!r[0x210/4] && !r[0x290/4] && !r[0x29c/4]);
    assert(r[0x2dc/4] == 1 && r[0x2ac/4] == 3);
    assert(r[0x888/4] == 1 && r[0x88c/4] == 1);
    assert(!r[0x8b4/4] && r[0x8bc/4] == 1);
    assert(!r[0x8c0/4] && r[0x8c4/4] == 1 && !r[0x8c8/4] && r[0x8cc/4] == 1);
    assert(!r[0x8d0/4] && !r[0x8d8/4] && !r[0x8dc/4]);
}

static void copy_case(osvgpu_twod_buffer src, osvgpu_twod_buffer dst,
    uint64_t so, uint64_t d, uint32_t bytes, int same)
{
    uint32_t push[50], regs[0x900/4]; size_t words = 123;
    memset(push, 0xa5, sizeof(push));
    assert(osvgpu_encode_twod_bytes(&src, &dst, so, d, bytes, push, 49, &words) == OSVGPU_OK);
    assert(push[49] == 0xa5a5a5a5u);
    decode(push, words, regs);
    const uint64_t sa = ((uint64_t)regs[0x250/4] << 32) | regs[0x254/4];
    const uint64_t da = ((uint64_t)regs[0x220/4] << 32) | regs[0x224/4];
    const unsigned sx = regs[0x8d4/4], dx = regs[0x8b0/4], n = regs[0x8b8/4];
    assert(sa + sx == src.gpu_va + so && da + dx == dst.gpu_va + d && n == bytes);
    assert(!(sa & 63) && !(da & 63));
    assert(regs[0x248/4] == sx + n && regs[0x218/4] == dx + n);
    assert(regs[0x244/4] == ((sx+n+63)&~63u) && regs[0x214/4] == ((dx+n+63)&~63u));
    assert(regs[0x24c/4] == 1 && regs[0x21c/4] == 1);
    if (so + n <= sizeof(input) && d + n <= sizeof(actual)) {
        memset(actual, 0x69, sizeof(actual));
        if (same) memcpy(actual, input, sizeof(actual));
        memcpy(expected, actual, sizeof(actual));
        memcpy(expected + d, input + so, n);
        const unsigned char *source = same ? actual : input;
        memcpy(actual + (size_t)(da + dx - dst.gpu_va), source + (size_t)(sa + sx - src.gpu_va), n);
        assert(!memcmp(actual, expected, sizeof(actual)));
    }
    ++cases;
}

static void reject(osvgpu_twod_buffer src, osvgpu_twod_buffer dst,
    uint64_t so, uint64_t d, uint32_t bytes, size_t capacity)
{
    uint32_t push[49], before[49]; size_t words = 123;
    memset(push, 0xa5, sizeof(push)); memcpy(before, push, sizeof(push));
    assert(osvgpu_encode_twod_bytes(&src, &dst, so, d, bytes, push, capacity, &words) == OSVGPU_ERR_RANGE);
    assert(!words && !memcmp(push, before, sizeof(push)));
}

int main(void)
{
    const osvgpu_twod_buffer src = {0x3200000000ull, sizeof(input)}, dst = {0x3300000000ull, sizeof(actual)};
    static const uint32_t lengths[] = {1,3,63,64,65,4097,OSVGPU_TWOD_BYTE_COPY_MAX};
    for (size_t i=0; i<sizeof(input); ++i) input[i]=(unsigned char)(i^(i>>7)^(i>>13));
    for (unsigned s=0;s<64;++s) for(unsigned d=0;d<64;++d)
        for(size_t n=0;n<sizeof(lengths)/sizeof(lengths[0]);++n)
            copy_case(src,dst,4096+s,8192+d,lengths[n],0);
    copy_case(src,src,0,3,3,1); copy_case(src,src,64,0,3,1);
    copy_case(src,dst,sizeof(input)-1,sizeof(actual)-1,1,0);
    copy_case((osvgpu_twod_buffer){0x100000000ull,0x200000000ull},
        (osvgpu_twod_buffer){0x500000000ull,0x200000000ull},0x100001001ull,0x100002005ull,3,0);
    const osvgpu_twod_buffer top = {0xffffffffc0ull,64};
    copy_case(top,dst,63,0,1,0); copy_case(src,top,0,63,1,0);
    copy_case(top,dst,0,0,64,0); copy_case(src,top,0,0,64,0);
    const osvgpu_twod_surface legacy_src = {.gpu_va=src.gpu_va,.pitch=64,
        .width=16,.height=1,.rgba_order=1,.tiled=0,.backing_bytes=64};
    osvgpu_twod_surface legacy_dst=legacy_src;legacy_dst.gpu_va=top.gpu_va;
    uint32_t legacy_push[49];size_t legacy_words=0;
    assert(osvgpu_encode_twod_rect(&legacy_src,&legacy_dst,0,0,0,0,16,1,0,
        legacy_push,49,&legacy_words)==OSVGPU_OK && legacy_words==49);
    assert(legacy_push[3]==0xd5 && legacy_push[22]==0xd5);
    assert(legacy_push[11]==0xff && legacy_push[12]==0xffffffc0u);
    reject(src,src,0,1,3,49); reject(src,src,1,0,3,49); reject(src,src,0,0,1,49);
    reject(src,dst,0,0,0,49); reject(src,dst,0,0,OSVGPU_TWOD_BYTE_COPY_MAX+1,49);
    reject(src,dst,0,0,1,48); reject(src,dst,UINT64_MAX,0,1,49); reject(src,dst,0,UINT64_MAX,1,49);
    reject(src,dst,sizeof(input),0,1,49); reject(src,dst,0,sizeof(actual),1,49);
    reject((osvgpu_twod_buffer){src.gpu_va+1,src.allocation_bytes},dst,0,0,1,49);
    reject((osvgpu_twod_buffer){src.gpu_va,src.allocation_bytes-1},dst,0,0,1,49);
    reject((osvgpu_twod_buffer){0,128},dst,0,0,1,49);
    reject((osvgpu_twod_buffer){1ull<<40,128},dst,0,0,1,49);
    reject((osvgpu_twod_buffer){0xffffffffc0ull,128},dst,0,0,1,49);
    reject((osvgpu_twod_buffer){src.gpu_va,UINT64_MAX},dst,0,0,1,49);
    uint32_t push[49];memset(push,0xa5,sizeof(push));size_t words=123;
    assert(osvgpu_encode_twod_bytes(NULL,&dst,0,0,1,push,49,&words)==OSVGPU_ERR_ARGUMENT && !words);
    assert(osvgpu_encode_twod_bytes(&src,NULL,0,0,1,push,49,&words)==OSVGPU_ERR_ARGUMENT);
    assert(osvgpu_encode_twod_bytes(&src,&dst,0,0,1,NULL,49,&words)==OSVGPU_ERR_ARGUMENT);
    assert(osvgpu_encode_twod_bytes(&src,&dst,0,0,1,push,49,NULL)==OSVGPU_ERR_ARGUMENT);
    for(size_t i=0;i<49;++i)assert(push[i]==0xa5a5a5a5u);
    printf("PASS Y8 byte-copy command geometry and guarded CPU oracle: %u cases; no hardware claim\n",cases);
    return 0;
}
