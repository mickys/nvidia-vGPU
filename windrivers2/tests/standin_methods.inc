/* SPDX-License-Identifier: MIT */
/* A stand-in for the GPU's method stream (card #264), shared by the miniport's
 * virtual submission cases and the D3D12 user-mode tests. It runs incrementing
 * method packets of two kinds and faults on anything else:
 *
 * - subchannel 0, host methods SEMAPHOREA to SEMAPHORED (0x10 to 0x1c): a four
 *   byte release, only one that waits for the engine to be idle first;
 * - subchannel 3, NV902D (FERMI_TWOD_A): SET_OBJECT only with class 0x902d and
 *   only when the channel has that object (`twod_bound`, the host's answer),
 *   as a SET_OBJECT of a missing class is a channel error; the 1:1 Y8 copy
 *   osvgpu_encode_twod_bytes writes, launched by its last method (0x8dc).
 *
 * Each address goes through `translate`, one byte at a time, so a copy across
 * pages works and an unmapped byte faults. A copy faults unless both whole
 * surfaces (pitch times height from their base) are mapped, both pitches are
 * multiples of 128 (Ada raises Xid 69 for others) and the rectangle lies in
 * both. Methods run in order: what a release follows is done before it, which
 * is all the stand-in can show about ordering. It is not the GPU. */

typedef unsigned char *(*standin_translate_fn)(void *context, uint64_t address);

struct standin_run {
    int twod_bound;              /* in: the channel has a FERMI_TWOD_A object */
    void (*before_last_release)(void *context); /* optional */
    unsigned copies, copied_bytes, releases;
    int fault;                   /* out: nonzero at the first fault */
    unsigned fault_word;         /* the word it was at */
};

static int standin_mapped(standin_translate_fn translate, void *context,
    uint64_t base, uint64_t bytes)
{
    for (uint64_t at = 0; at < bytes; at += 4096u - ((base + at) & 4095u))
        if (!translate(context, base + at))
            return 0;
    return bytes == 0 || translate(context, base + bytes - 1u) != NULL;
}

/* NV902D state by method byte offset, 0 to 0xffc. */
static int standin_twod_copy(const uint32_t *state, standin_translate_fn translate,
    void *context, struct standin_run *run)
{
#define ST(method) state[(method) / 4u]
    const uint64_t dst = ((uint64_t)(ST(0x220) & 0xffu) << 32) | ST(0x224);
    const uint64_t src = ((uint64_t)(ST(0x250) & 0xffu) << 32) | ST(0x254);
    const uint32_t dst_pitch = ST(0x214), dst_width = ST(0x218), dst_height = ST(0x21c);
    const uint32_t src_pitch = ST(0x244), src_width = ST(0x248), src_height = ST(0x24c);
    const uint32_t dx = ST(0x8b0), dy = ST(0x8b4), width = ST(0x8b8), height = ST(0x8bc);
    const uint32_t sx = ST(0x8d4), sy = ST(0x8dc);
    if (ST(0x200) != 0xf3u || ST(0x204) != 1u || ST(0x230) != 0xf3u || ST(0x234) != 1u ||
        ST(0x2ac) != 3u || ST(0x8c0) || ST(0x8c4) != 1u || ST(0x8c8) || ST(0x8cc) != 1u ||
        ST(0x8d0) || ST(0x8d8))
        return 0;
    if (!dst_pitch || dst_pitch % 128u || !src_pitch || src_pitch % 128u ||
        dst_width > dst_pitch || src_width > src_pitch || !width || !height ||
        dx > dst_width || width > dst_width - dx || dy > dst_height ||
        height > dst_height - dy || sx > src_width || width > src_width - sx ||
        sy > src_height || height > src_height - sy)
        return 0;
    if (!standin_mapped(translate, context, dst, (uint64_t)dst_pitch * dst_height) ||
        !standin_mapped(translate, context, src, (uint64_t)src_pitch * src_height))
        return 0;
    for (uint32_t row = 0; row < height; ++row)
        for (uint32_t x = 0; x < width; ++x) {
            const unsigned char *from = translate(context,
                src + (uint64_t)(sy + row) * src_pitch + sx + x);
            unsigned char *to = translate(context,
                dst + (uint64_t)(dy + row) * dst_pitch + dx + x);
            *to = *from;
        }
    ++run->copies;
    run->copied_bytes += width * height;
    return 1;
#undef ST
}

static void standin_execute(const uint32_t *words, unsigned count,
    standin_translate_fn translate, void *context, struct standin_run *run)
{
    uint32_t host[8] = {0};
    static uint32_t twod[1024];
    int bound = 0;
    memset(twod, 0, sizeof(twod));
    for (unsigned at = 0; at < count && !run->fault;) {
        const uint32_t header = words[at];
        const uint32_t n = (header >> 16) & 0x1fffu, subchannel = (header >> 13) & 7u;
        const uint32_t method = (header & 0xfffu) << 2;
        if ((header >> 29) != 1u || !n || n > count - at - 1u ||
            method + 4u * n > 0x1000u || (subchannel != 0 && subchannel != 3)) {
            run->fault = 1;
            run->fault_word = at;
            return;
        }
        for (uint32_t i = 0; i < n && !run->fault; ++i) {
            const uint32_t m = method + 4u * i, value = words[at + 1u + i];
            if (subchannel == 3) {
                if (m == 0 && (value != 0x902du || !run->twod_bound))
                    run->fault = 2;
                else if (m != 0 && !bound)
                    run->fault = 3;
                twod[m / 4u] = value;
                bound |= m == 0 && !run->fault;
                if (m == 0x8dcu && !run->fault &&
                    !standin_twod_copy(twod, translate, context, run))
                    run->fault = 4;
                continue;
            }
            if (m < 0x10u || m > 0x1cu) {
                run->fault = 5;
                continue;
            }
            host[(m - 0x10u) / 4u] = value;
            if (m != 0x1cu)
                continue;
            /* A release that waits for idle (SEMAPHORED bit 20 clear). */
            if (value != (OSVGPU_HOST_SEMA_D & ~(1u << 20))) {
                run->fault = 6;
                continue;
            }
            unsigned char *to = translate(context,
                ((uint64_t)(host[0] & 0xffu) << 32) | host[1]);
            if (!to || ((uintptr_t)to & 3u)) {
                run->fault = 7;
                continue;
            }
            if (at + 1u + n == count && i + 1u == n && run->before_last_release)
                run->before_last_release(context);
            ++run->releases;
            *(volatile uint32_t *)to = host[2];
        }
        if (run->fault)
            run->fault_word = at;
        at += 1u + n;
    }
}
