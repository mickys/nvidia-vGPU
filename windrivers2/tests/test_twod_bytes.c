#include "osvgpu/umd_protocol.h"
#include "osvgpu/wire.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static unsigned char input[131072], actual[131072], expected[131072];
static unsigned cases, footprints;

/* Decode documented methods independently of the encoder's surface helpers.
 * The CPU byte oracle checks addresses, extents and guards, not GPU execution. */
static void decode_methods(const uint32_t *push, size_t words, uint32_t *r)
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
}

static void decode(const uint32_t *push, size_t words, uint32_t *r)
{
    decode_methods(push, words, r);
    assert(r[0] == 0x902d && r[0x200/4] == 0xf3 && r[0x230/4] == 0xf3);
    assert(r[0x204/4] == 1 && r[0x234/4] == 1);
    assert(!r[0x208/4] && !r[0x238/4]);
    assert(r[0x20c/4] == 1 && r[0x23c/4] == 1);
    assert(!r[0x210/4] && !r[0x290/4] && !r[0x29c/4]);
    assert(r[0x2dc/4] == 1 && r[0x2ac/4] == 3);
    assert(r[0x888/4] == 1 && r[0x88c/4] == 1);
    assert(!r[0x8c0/4] && r[0x8c4/4] == 1 && !r[0x8c8/4] && r[0x8cc/4] == 1);
    assert(!r[0x8d0/4] && !r[0x8d8/4]);
}

/* The surface the engine is told about, base to base + pitch, must lie inside
 * the view the encoder was given. */
static void inside(uint64_t base, uint32_t pitch, osvgpu_twod_buffer view)
{
    assert(base >= view.gpu_va);
    assert(pitch <= view.allocation_bytes);
    assert(base - view.gpu_va <= view.allocation_bytes - pitch);
    ++footprints;
}

static void copy_case(osvgpu_twod_buffer src, osvgpu_twod_buffer dst,
    uint64_t so, uint64_t d, uint32_t bytes, int same)
{
    uint32_t push[OSVGPU_TWOD_BYTE_COPY_DWORDS + 1], regs[0x900/4]; size_t words = 123;
    const uint32_t rects = bytes > OSVGPU_TWOD_BYTE_RECT_MAX ? 2u : 1u;
    const size_t need = rects * OSVGPU_TWOD_COPY_DWORDS;
    assert(osvgpu_twod_bytes_dwords(bytes) == need);
    memset(push, 0xa5, sizeof(push));
    assert(osvgpu_encode_twod_bytes(&src, &dst, so, d, bytes, push, need, &words) == OSVGPU_OK);
    assert(words == need && push[need] == 0xa5a5a5a5u);
    const int bytewise = so + bytes <= sizeof(input) && d + bytes <= sizeof(actual);
    if (bytewise) {
        memset(actual, 0x69, sizeof(actual));
        if (same) memcpy(actual, input, sizeof(actual));
        memcpy(expected, actual, sizeof(actual));
        memcpy(expected + d, input + so, bytes);
    }
    uint32_t done = 0;
    for (uint32_t r = 0; r < rects; ++r) {
        decode(push + r * OSVGPU_TWOD_COPY_DWORDS, OSVGPU_TWOD_COPY_DWORDS, regs);
        const uint64_t sa = ((uint64_t)regs[0x250/4] << 32) | regs[0x254/4];
        const uint64_t da = ((uint64_t)regs[0x220/4] << 32) | regs[0x224/4];
        const unsigned sx = regs[0x8d4/4], dx = regs[0x8b0/4], n = regs[0x8b8/4];
        assert(!regs[0x8b4/4] && regs[0x8bc/4] == 1 && !regs[0x8dc/4]);
        assert(n && n <= OSVGPU_TWOD_BYTE_RECT_MAX && n <= bytes - done);
        assert(sa + sx == src.gpu_va + so + done && da + dx == dst.gpu_va + d + done);
        assert(!(sa & 127) && !(da & 127) && sx < 128 && dx < 128);
        assert(regs[0x248/4] == sx + n && regs[0x218/4] == dx + n);
        assert(regs[0x244/4] == ((sx+n+127)&~127u) && regs[0x214/4] == ((dx+n+127)&~127u));
        /* A 64-byte pitch faults the engine on Ada; 65408 is the widest proven. */
        assert(regs[0x244/4] >= 128 && regs[0x214/4] >= 128);
        assert(regs[0x244/4] <= 65408 && regs[0x214/4] <= 65408);
        assert(regs[0x24c/4] == 1 && regs[0x21c/4] == 1);
        inside(sa, regs[0x244/4], src);
        inside(da, regs[0x214/4], dst);
        if (bytewise) {
            const unsigned char *source = same ? actual : input;
            memcpy(actual + (size_t)(da + dx - dst.gpu_va),
                source + (size_t)(sa + sx - src.gpu_va), n);
        }
        done += n;
    }
    assert(done == bytes);
    if (bytewise) assert(!memcmp(actual, expected, sizeof(actual)));
    ++cases;
}

/* The surface boundary cases: the smallest view, the last page of a longer
 * view, and copies that end exactly at the end of an allocation, for every
 * start alignment on either side. */
static unsigned boundary_cases(void)
{
    const unsigned before = cases;
    const osvgpu_twod_buffer small_src = {0x3200000080ull, 128}, small_dst = {0x3300000080ull, 128};
    for (uint32_t offset = 0; offset < 128; ++offset)
        for (uint32_t bytes = 1; bytes <= 128 - offset; ++bytes) {
            copy_case(small_src, small_dst, offset, 128 - offset - bytes, bytes, 0);
            copy_case(small_src, small_dst, 128 - offset - bytes, offset, bytes, 0);
        }
    const osvgpu_twod_buffer two_src = {0x3200000000ull, 8192}, two_dst = {0x3300000000ull, 8192};
    /* Every length that ends exactly at the end, so every start alignment of
     * the last page, with the other side at its own start or exact end. */
    for (uint32_t bytes = 1; bytes <= 4096; ++bytes) {
        copy_case(two_src, two_dst, 8192 - bytes, 0, bytes, 0);
        copy_case(two_src, two_dst, 0, 8192 - bytes, bytes, 0);
        copy_case(two_src, two_dst, 8192 - bytes, 8192 - bytes, bytes, 0);
    }
    /* Every pair of start alignments in the last page, ending at or before
     * the end. */
    static const uint32_t tails[] = {1, 63, 64, 65, 127, 128, 129, 192, 4096 - 127};
    for (uint32_t s = 0; s < 128; ++s)
        for (uint32_t d = 0; d < 128; ++d)
            for (size_t n = 0; n < sizeof(tails)/sizeof(tails[0]); ++n) {
                copy_case(two_src, two_dst, 4096 + s, 4096 + d, tails[n], 0);
                const uint32_t longest = 4096 - (s > d ? s : d);
                if (tails[n] <= longest)
                    copy_case(two_src, two_dst, 8192 - longest, 4096 + d, tails[n], 0);
            }
    /* Packets above one rectangle (older user mode sends up to 65472) ending
     * exactly at the end, and starting at every alignment. */
    const osvgpu_twod_buffer long_src = {0x3200000000ull, 20 * 4096},
        long_dst = {0x3300000000ull, 20 * 4096};
    for (uint32_t bytes = OSVGPU_TWOD_BYTE_RECT_MAX - 1; bytes <= OSVGPU_TWOD_BYTE_COPY_MAX; ++bytes) {
        copy_case(long_src, long_dst, 20 * 4096 - bytes, 20 * 4096 - bytes, bytes, 0);
        copy_case(long_src, long_dst, 0, 20 * 4096 - bytes, bytes, 0);
    }
    for (uint32_t s = 0; s < 128; ++s)
        for (uint32_t d = 0; d < 128; ++d) {
            copy_case(long_src, long_dst, s, d, OSVGPU_TWOD_BYTE_COPY_MAX, 0);
            copy_case(long_src, long_dst, s, d, OSVGPU_TWOD_BYTE_RECT_MAX + 1, 0);
        }
    return cases - before;
}

static void reject(osvgpu_twod_buffer src, osvgpu_twod_buffer dst,
    uint64_t so, uint64_t d, uint32_t bytes, size_t capacity)
{
    uint32_t push[OSVGPU_TWOD_BYTE_COPY_DWORDS], before[OSVGPU_TWOD_BYTE_COPY_DWORDS];
    size_t words = 123;
    memset(push, 0xa5, sizeof(push)); memcpy(before, push, sizeof(push));
    assert(osvgpu_encode_twod_bytes(&src, &dst, so, d, bytes, push, capacity, &words) == OSVGPU_ERR_RANGE);
    assert(!words && !memcmp(push, before, sizeof(push)));
}

/* Both pitches are independent. The final method launches one rectangle,
 * including for 1080p where a byte-copy loop would need many commands. */
static void readback_packets(void)
{
    for (unsigned order = 0; order < 2; ++order) {
        for (unsigned tiled = 0; tiled < 2; ++tiled) {
            osvgpu_twod_surface src = {.gpu_va=0x1000000, .width=1920, .height=1080,
                .pitch=7680, .backing_bytes=7680*1080, .rgba_order=order, .tiled=tiled};
            osvgpu_twod_surface dst = {.gpu_va=0x2000000, .width=1920, .height=1080,
                .pitch=7808, .backing_bytes=7808*1080, .rgba_order=order};
            for (unsigned box = 0; box < 2; ++box) {
                unsigned sx=box*7, sy=box*5, dx=box*13, dy=box*2;
                unsigned w=box?151:1920, h=box?37:1080;
                uint32_t push[OSVGPU_TWOD_COPY_DWORDS], r[0x900/4];
                size_t words;
                assert(osvgpu_encode_twod_rect(&src,&dst,sx,sy,dx,dy,w,h,0,push,
                    OSVGPU_TWOD_COPY_DWORDS,&words)==OSVGPU_OK);
                decode_methods(push,words,r);
                assert(r[0x200/4]==(order?0xd5u:0xcfu) && r[0x230/4]==r[0x200/4]);
                assert(r[0x204/4]==1 && r[0x234/4]==!tiled);
                assert(r[0x214/4]==dst.pitch && r[0x244/4]==src.pitch);
                assert(r[0x8b0/4]==dx && r[0x8b4/4]==dy && r[0x8b8/4]==w && r[0x8bc/4]==h);
                assert(r[0x8d4/4]==sx && r[0x8dc/4]==sy);
                assert(words*4==196);
            }
        }
    }
    puts("1080p readback encoder: one 196-byte rectangle, 8294400 pixel bytes");
}

int main(void)
{
    readback_packets();
    const osvgpu_twod_buffer src = {0x3200000000ull, sizeof(input)}, dst = {0x3300000000ull, sizeof(actual)};
    static const uint32_t lengths[] = {1,3,63,64,65,4097,OSVGPU_TWOD_BYTE_RECT_MAX,
        OSVGPU_TWOD_BYTE_RECT_MAX + 1,OSVGPU_TWOD_BYTE_COPY_MAX};
    /* The protocol limit is the one older user mode was built against. */
    assert(OSVGPU_TWOD_BYTE_COPY_MAX == 65472u && OSVGPU_TWOD_BYTE_RECT_MAX == 65280u);
    assert(OSVGPU_VULKAN_COPY_CHUNK_BYTES == OSVGPU_TWOD_BYTE_RECT_MAX);
    for (size_t i=0; i<sizeof(input); ++i) input[i]=(unsigned char)(i^(i>>7)^(i>>13));
    for (unsigned s=0;s<128;++s) for(unsigned d=0;d<128;++d)
        for(size_t n=0;n<sizeof(lengths)/sizeof(lengths[0]);++n)
            copy_case(src,dst,4096+s,8192+d,lengths[n],0);
    copy_case(src,src,0,3,3,1); copy_case(src,src,64,0,3,1);
    copy_case(src,dst,sizeof(input)-1,sizeof(actual)-1,1,0);
    copy_case((osvgpu_twod_buffer){0x100000000ull,0x200000000ull},
        (osvgpu_twod_buffer){0x500000000ull,0x200000000ull},0x100001001ull,0x100002005ull,3,0);
    const osvgpu_twod_buffer top = {0xffffffff80ull,128};
    copy_case(top,dst,127,0,1,0); copy_case(src,top,0,127,1,0);
    copy_case(top,dst,0,0,128,0); copy_case(src,top,0,0,128,0);
    const unsigned boundaries = boundary_cases();
    const osvgpu_twod_surface legacy_src = {.gpu_va=src.gpu_va,.pitch=128,
        .width=16,.height=1,.rgba_order=1,.tiled=0,.backing_bytes=128};
    osvgpu_twod_surface legacy_dst=legacy_src;legacy_dst.gpu_va=0xffffffff80ull;
    uint32_t legacy_push[49];size_t legacy_words=0;
    assert(osvgpu_encode_twod_rect(&legacy_src,&legacy_dst,0,0,0,0,16,1,0,
        legacy_push,49,&legacy_words)==OSVGPU_OK && legacy_words==49);
    assert(legacy_push[3]==0xd5 && legacy_push[22]==0xd5);
    assert(legacy_push[11]==0xff && legacy_push[12]==0xffffff80u);
    /* A multi-row Y8 rectangle keeps byte pitches and integer coordinates. */
    const osvgpu_twod_surface ysrc = {.gpu_va=src.gpu_va,.pitch=512,
        .width=512,.height=256,.tiled=0,.backing_bytes=512*256};
    const osvgpu_twod_surface ydst = {.gpu_va=dst.gpu_va,.pitch=640,
        .width=640,.height=320,.tiled=0,.backing_bytes=640*320};
    uint32_t ypush[OSVGPU_TWOD_COPY_DWORDS+1], regs[0x900/4];
    memset(ypush,0xa5,sizeof(ypush));
    size_t ywords=0;
    assert(osvgpu_encode_twod_rect_y8(&ysrc,&ydst,3,7,1,8,33,3,
        ypush,OSVGPU_TWOD_COPY_DWORDS,&ywords)==OSVGPU_OK && ywords==OSVGPU_TWOD_COPY_DWORDS);
    assert(ypush[OSVGPU_TWOD_COPY_DWORDS]==0xa5a5a5a5u);
    decode(ypush,ywords,regs);
    assert(regs[0x214/4]==640 && regs[0x218/4]==640 && regs[0x21c/4]==320);
    assert(regs[0x244/4]==512 && regs[0x248/4]==512 && regs[0x24c/4]==256);
    assert(regs[0x8b0/4]==1 && regs[0x8b4/4]==8 && regs[0x8b8/4]==33 && regs[0x8bc/4]==3);
    assert(regs[0x8d4/4]==3 && regs[0x8dc/4]==7);
    osvgpu_twod_surface bad=ysrc;bad.tiled=1;ywords=123;
    assert(osvgpu_encode_twod_rect_y8(&bad,&ydst,0,0,0,0,1,1,
        ypush,OSVGPU_TWOD_COPY_DWORDS,&ywords)==OSVGPU_ERR_RANGE && !ywords);
    bad=ysrc;bad.pitch=64;
    assert(osvgpu_encode_twod_rect_y8(&bad,&ydst,0,0,0,0,1,1,
        ypush,OSVGPU_TWOD_COPY_DWORDS,&ywords)==OSVGPU_ERR_RANGE && !ywords);
    reject(src,src,0,1,3,49); reject(src,src,1,0,3,49); reject(src,src,0,0,1,49);
    reject(src,dst,0,0,0,49);
    reject(src,dst,0,0,OSVGPU_TWOD_BYTE_COPY_MAX+1,OSVGPU_TWOD_BYTE_COPY_DWORDS);
    reject(src,dst,0,0,OSVGPU_TWOD_BYTE_RECT_MAX+1,OSVGPU_TWOD_BYTE_COPY_DWORDS-1);
    /* Views that are only 64-byte aligned or sized cannot back a 128-byte
     * pitch: the surface would start before them or end past them. */
    reject((osvgpu_twod_buffer){src.gpu_va+64,128},dst,0,0,1,49);
    reject((osvgpu_twod_buffer){src.gpu_va,64},dst,0,0,64,49);
    reject((osvgpu_twod_buffer){src.gpu_va,192},dst,128,0,64,49);
    reject((osvgpu_twod_buffer){0xffffffffc0ull,64},dst,0,0,64,49);
    reject(src,(osvgpu_twod_buffer){dst.gpu_va+64,128},0,0,1,49);
    reject(src,(osvgpu_twod_buffer){dst.gpu_va,64},0,0,64,49);
    reject(src,(osvgpu_twod_buffer){dst.gpu_va,192},0,128,64,49);
    reject(src,dst,0,0,1,48); reject(src,dst,UINT64_MAX,0,1,49); reject(src,dst,0,UINT64_MAX,1,49);
    reject(src,dst,sizeof(input),0,1,49); reject(src,dst,0,sizeof(actual),1,49);
    reject((osvgpu_twod_buffer){src.gpu_va+1,src.allocation_bytes},dst,0,0,1,49);
    reject((osvgpu_twod_buffer){src.gpu_va,src.allocation_bytes-1},dst,0,0,1,49);
    reject((osvgpu_twod_buffer){0,128},dst,0,0,1,49);
    reject((osvgpu_twod_buffer){1ull<<40,128},dst,0,0,1,49);
    reject((osvgpu_twod_buffer){0xffffffff80ull,256},dst,0,0,1,49);
    reject((osvgpu_twod_buffer){src.gpu_va,UINT64_MAX},dst,0,0,1,49);
    uint32_t push[49];memset(push,0xa5,sizeof(push));size_t words=123;
    assert(osvgpu_encode_twod_bytes(NULL,&dst,0,0,1,push,49,&words)==OSVGPU_ERR_ARGUMENT && !words);
    assert(osvgpu_encode_twod_bytes(&src,NULL,0,0,1,push,49,&words)==OSVGPU_ERR_ARGUMENT);
    assert(osvgpu_encode_twod_bytes(&src,&dst,0,0,1,NULL,49,&words)==OSVGPU_ERR_ARGUMENT);
    assert(osvgpu_encode_twod_bytes(&src,&dst,0,0,1,push,49,NULL)==OSVGPU_ERR_ARGUMENT);
    for(size_t i=0;i<49;++i)assert(push[i]==0xa5a5a5a5u);
    printf("PASS Y8 byte-copy command geometry and guarded CPU oracle: %u cases (%u boundary), %u surface footprints inside their views; no hardware claim\n",
        cases,boundaries,footprints);
    return 0;
}
