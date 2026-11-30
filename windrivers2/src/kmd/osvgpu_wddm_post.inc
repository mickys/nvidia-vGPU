/* SPDX-License-Identifier: MIT */
/* The boot framebuffer (POST display). osvgpu_wddm_ramfb.inc asks for a
 * larger one where the framebuffer turns out to be QEMU's ramfb.
 *
 * With an emulated VGA card in the guest, Windows leaves the POST display to
 * that card: DxgkCbAcquirePostDisplayOwnership gives us zeros and nothing in
 * this file does anything. When the vGPU is the only display (libvirt video
 * model "none", mdev display='on' ramfb='on'), it gives us QEMU's ramfb, which
 * is ordinary guest memory. The driver gives the vGPU host no plane for its
 * output, so VNC keeps showing that buffer: copying the scanned primary into
 * it is how VNC gets the desktop. There is no other switch. */
typedef struct osvgpu_wddm_post_display {
    /* The framebuffer being shown; Width is 0 when we own no POST display. */
    DXGK_DISPLAY_INFORMATION info;
    /* What Windows handed over. info differs while ramfb shows our buffer. */
    DXGK_DISPLAY_INFORMATION firmware;
    PUCHAR view;      /* info's pixels; NULL if unmapped */
    PUCHAR surface;   /* our own larger framebuffer, cached, or NULL */
    PVOID scratch;    /* the fw_cfg DMA page, kept with surface */
    ULONGLONG scratch_physical;
    USHORT ramfb_item;
    /* Cached scratch: one scaled output row of info.Width pixels, then two
     * source rows of OSVGPU_WDDM_POST_MAX_DIMENSION pixels. */
    PULONG line;
    BOOLEAN streaming; /* the processor has MOVNTDQA (SSE4.1) */
    PVOID thread;     /* the copy thread's ETHREAD, referenced */
    KEVENT stop;
    /* Held while a primary is read. Whoever releases the backing of an
     * allocation that may be the primary takes it too. */
    FAST_MUTEX mutex;
    volatile LONG presents;       /* present DMA buffers accepted */
    volatile LONG bugcheck_owner; /* SystemDisplayEnable took the buffer */
    BOOLEAN drawn;                /* it holds a desktop picture of ours */
    ULONG frames, source_width, source_height, last_us, max_us;
    ULONGLONG total_us;
} osvgpu_wddm_post_display;

#define OSVGPU_WDDM_POST_MAX_DIMENSION 8192u

static __forceinline SIZE_T osvgpu_wddm_post_scratch_bytes(ULONG width)
{
    /* The source rows start on a 16-byte boundary. */
    return (((SIZE_T)width + 3u) / 4u * 4u +
            2u * OSVGPU_WDDM_POST_MAX_DIMENSION) * 4u;
}

static BOOLEAN osvgpu_wddm_post_usable(const DXGK_DISPLAY_INFORMATION *info)
{
    return info->Width != 0 && info->Width <= OSVGPU_WDDM_POST_MAX_DIMENSION &&
        info->Height != 0 && info->Height <= OSVGPU_WDDM_POST_MAX_DIMENSION &&
        info->Pitch >= info->Width * 4u &&
        info->Pitch <= OSVGPU_WDDM_POST_MAX_DIMENSION * 4u &&
        (info->Pitch & 3u) == 0 && info->PhysicAddress.QuadPart > 0 &&
        (info->ColorFormat == D3DDDIFMT_X8R8G8B8 ||
         info->ColorFormat == D3DDDIFMT_A8R8G8B8);
}

/* Waits for a copy in progress. The caller has already made sure that no later
 * copy can find the allocation. */
static VOID osvgpu_wddm_post_barrier(osvgpu_wddm_post_display *post)
{
    ExAcquireFastMutex(&post->mutex);
    ExReleaseFastMutex(&post->mutex);
}

static VOID osvgpu_wddm_post_black(const osvgpu_wddm_post_display *post)
{
    ULONG row;
    for (row = 0; row < post->info.Height; ++row)
        RtlZeroMemory(post->view + (SIZE_T)row * post->info.Pitch,
                      (SIZE_T)post->info.Width * 4u);
    KeMemoryBarrier();
}

/* Two 8-bit-per-channel BGRX pixels, weight 0..256 towards the second. */
static __forceinline ULONG osvgpu_wddm_post_mix(ULONG first, ULONG second,
                                                ULONG weight)
{
    const ULONG outer = ((first & 0x00ff00ffu) * (256u - weight) +
                         (second & 0x00ff00ffu) * weight) >> 8;
    const ULONG green = ((first & 0x0000ff00u) * (256u - weight) +
                         (second & 0x0000ff00u) * weight) >> 8;
    return (outer & 0x00ff00ffu) | (green & 0x0000ff00u);
}

/* The source position, 16.16, of an output pixel's centre. */
static __forceinline ULONG osvgpu_wddm_post_position(ULONG output,
                                                     ULONG step, ULONG source)
{
    LONG64 position = (LONG64)step * output + step / 2u - 0x8000;
    const LONG64 last = (LONG64)(source - 1u) << 16;
    if (position < 0)
        position = 0;
    if (position > last)
        position = last;
    return (ULONG)position;
}

/* One source row into cached memory. A primary's pages are not cached for the
 * processor: natively, a copy that loaded them one pixel at a time took over
 * 200 ms for 1024x768. So each row is read once, 64 bytes at a time. MOVNTDQA
 * fetches a whole line from write-combined memory at once. It reads up to the
 * next multiple of 64 bytes, which has to stay inside the row's pitch; both
 * kinds of memory work without it, only slower. */
static VOID osvgpu_wddm_post_read_row(BOOLEAN streaming, ULONG *row,
    const UCHAR *source, SIZE_T bytes, SIZE_T pitch)
{
    SIZE_T left = (bytes + 63u) & ~(SIZE_T)63u;
    if (!streaming || ((ULONG_PTR)source & 15u) != 0 || left > pitch) {
        RtlCopyMemory(row, source, bytes);
        return;
    }
    __asm__ volatile(
        "1:\n\t"
        "movntdqa (%1), %%xmm0\n\t"
        "movntdqa 16(%1), %%xmm1\n\t"
        "movntdqa 32(%1), %%xmm2\n\t"
        "movntdqa 48(%1), %%xmm3\n\t"
        "movdqu %%xmm0, (%0)\n\t"
        "movdqu %%xmm1, 16(%0)\n\t"
        "movdqu %%xmm2, 32(%0)\n\t"
        "movdqu %%xmm3, 48(%0)\n\t"
        "add $64, %0\n\t"
        "add $64, %1\n\t"
        "sub $64, %2\n\t"
        "jnz 1b"
        : "+r"(row), "+r"(source), "+r"(left)
        : : "xmm0", "xmm1", "xmm2", "xmm3", "memory", "cc");
}

/* A 32-bit BGRX picture, stretched over the whole framebuffer: a pointer
 * position on VNC is then the same relative position on the desktop. Equal
 * sizes are a plain row copy; other sizes are filtered bilinearly. The caller
 * has checked that the source covers height rows of width pixels, both at most
 * OSVGPU_WDDM_POST_MAX_DIMENSION, and that a row fits in pitch bytes. */
static VOID osvgpu_wddm_post_blit(const osvgpu_wddm_post_display *post,
    const UCHAR *source, ULONG width, ULONG height, ULONG pitch)
{
    const ULONG out_width = post->info.Width, out_height = post->info.Height;
    ULONG *const first = post->line + ((out_width + 3u) / 4u * 4u);
    ULONG *const rows[2] = {first, first + OSVGPU_WDDM_POST_MAX_DIMENSION};
    ULONG held[2] = {MAXULONG, MAXULONG};
    ULONG row, column;

    /* Streaming loads must not return what a buffer held before this frame. */
    KeMemoryBarrier();
    if (width == out_width && height == out_height) {
        for (row = 0; row < height; ++row) {
            osvgpu_wddm_post_read_row(post->streaming, rows[0],
                source + (SIZE_T)row * pitch, (SIZE_T)width * 4u, pitch);
            RtlCopyMemory(post->view + (SIZE_T)row * post->info.Pitch,
                          rows[0], (SIZE_T)width * 4u);
        }
        KeMemoryBarrier();
        return;
    }
    const ULONG step_x = (ULONG)(((ULONGLONG)width << 16) / out_width);
    const ULONG step_y = (ULONG)(((ULONGLONG)height << 16) / out_height);
    for (row = 0; row < out_height; ++row) {
        const ULONG y = osvgpu_wddm_post_position(row, step_y, height);
        const ULONG weight_y = (y >> 8) & 0xffu;
        const ULONG wanted[2] = {y >> 16,
            (y >> 16) + 1u < height ? (y >> 16) + 1u : y >> 16};
        /* Neighbouring rows differ in parity, so each keeps its own slot. */
        for (column = 0; column < 2u; ++column) {
            const ULONG slot = wanted[column] & 1u;
            if (held[slot] != wanted[column]) {
                osvgpu_wddm_post_read_row(post->streaming, rows[slot],
                    source + (SIZE_T)wanted[column] * pitch,
                    (SIZE_T)width * 4u, pitch);
                held[slot] = wanted[column];
            }
        }
        const ULONG *top = rows[wanted[0] & 1u];
        const ULONG *bottom = rows[wanted[1] & 1u];
        for (column = 0; column < out_width; ++column) {
            const ULONG x = osvgpu_wddm_post_position(column, step_x, width);
            const ULONG left = x >> 16;
            const ULONG right = left + 1u < width ? left + 1u : left;
            const ULONG weight_x = (x >> 8) & 0xffu;
            post->line[column] = osvgpu_wddm_post_mix(
                osvgpu_wddm_post_mix(top[left], top[right], weight_x),
                osvgpu_wddm_post_mix(bottom[left], bottom[right], weight_x),
                weight_y);
        }
        RtlCopyMemory(post->view + (SIZE_T)row * post->info.Pitch, post->line,
                      (SIZE_T)out_width * 4u);
    }
    KeMemoryBarrier();
}

/* DxgkDdiSystemDisplayWrite for the framebuffer: any IRQL, no locks. The
 * source is 32 bits per pixel and starts at its first pixel; position selects
 * the destination. */
static VOID osvgpu_wddm_post_system_write(
    const osvgpu_wddm_post_display *post, const UCHAR *source,
    ULONG width, ULONG height, ULONG stride, ULONG x, ULONG y)
{
    ULONG row, copy_width, copy_height;
    if (x >= post->info.Width || y >= post->info.Height)
        return;
    copy_width = width < post->info.Width - x ? width : post->info.Width - x;
    copy_height = height < post->info.Height - y ?
        height : post->info.Height - y;
    for (row = 0; row < copy_height; ++row)
        RtlCopyMemory(post->view + (SIZE_T)(row + y) * post->info.Pitch +
                          (SIZE_T)x * 4u,
                      source + (SIZE_T)row * stride, (SIZE_T)copy_width * 4u);
    KeMemoryBarrier();
}
