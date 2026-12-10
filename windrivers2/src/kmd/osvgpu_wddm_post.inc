/* SPDX-License-Identifier: MIT */
#ifndef OSVGPU_WDDM_POST_INC
#define OSVGPU_WDDM_POST_INC

/* The boot framebuffer (POST display). osvgpu_wddm_ramfb.inc asks for a
 * larger one where the framebuffer turns out to be QEMU's ramfb.
 *
 * With an emulated VGA card in the guest, Windows leaves the POST display to
 * that card: DxgkCbAcquirePostDisplayOwnership gives us zeros and nothing in
 * this file does anything. When the vGPU is the only display (libvirt video
 * model "none", mdev display='on' ramfb='on'), it gives us QEMU's ramfb, which
 * is ordinary guest memory. The driver gives the vGPU host no plane for its
 * output, so VNC keeps showing that buffer: copying the scanned primary into
 * it is how VNC gets the desktop. There is no other switch.
 *
 * Reading a primary is expensive: VidMm's pages are not cached for the
 * processor. Where the last Present left a primary equal to a cached surface,
 * the copy reads that surface instead (osvgpu_wddm_post_frame). */

/* What a Present leaves on a primary. `source`, when set, holds the same
 * picture in cached pages: the Present copied all of it, 1:1, over all of the
 * primary. Both are osvgpu_wddm_allocation pointers. */
typedef struct osvgpu_wddm_post_frame {
    PVOID destination; /* NULL: the packet is no Present to a primary */
    PVOID source;      /* NULL: only the primary has the picture */
} osvgpu_wddm_post_frame;

/* What one copy changed in the framebuffer's picture, in framebuffer pixels:
 * how many differ, the box around them (right and bottom are in it), and the
 * first of them in row order, as the framebuffer showed it and as the copy
 * wrote it. */
typedef struct osvgpu_wddm_post_diff {
    ULONG pixels, left, top, right, bottom, shown, wrote;
} osvgpu_wddm_post_diff;

#define OSVGPU_WDDM_POST_MISMATCHES 16u

/* The last idle checks that differed (PostDisplayCheckDiffTrace, card #290).
 * Mismatch number n, from 1, is in entry (n - 1) % 16. `check` is its number
 * among the checks, `frame` its number among the copies, and since_cached_us
 * the time from the end of the cached copy it follows to its own start. */
typedef struct osvgpu_wddm_post_mismatch_log {
    ULONG version, entry_bytes, capacity, mismatches;
    struct {
        ULONG check, frame, since_cached_us;
        osvgpu_wddm_post_diff diff;
    } entry[OSVGPU_WDDM_POST_MISMATCHES];
} osvgpu_wddm_post_mismatch_log;
C_ASSERT(sizeof(osvgpu_wddm_post_mismatch_log) ==
         16u + OSVGPU_WDDM_POST_MISMATCHES * 40u);

typedef struct osvgpu_wddm_post_display {
    /* The framebuffer being shown; Width is 0 when we own no POST display. */
    DXGK_DISPLAY_INFORMATION info;
    /* What Windows handed over. info differs while ramfb shows our buffer. */
    DXGK_DISPLAY_INFORMATION firmware;
    PUCHAR view;      /* info's pixels; NULL if unmapped */
    /* firmware lies in memory Windows manages (osvgpu_wddm_post_in_ram), so it
     * is never mapped as I/O space. view_kept: view is the mapping an earlier
     * start of this driver image made of it (osvgpu_wddm_post_kept), which
     * stays. */
    BOOLEAN firmware_ram, view_kept;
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
    BOOLEAN use_gamma;
    UCHAR gamma[3][256]; /* B, G, R in scanout order. */
    volatile LONG presents;       /* Presents to a primary the GPU finished */
    /* The last of them: graphics_submit_lock. */
    osvgpu_wddm_post_frame latest;
    /* What the last look saw, and whether the framebuffer now shows a picture
     * read from a cached surface: the copy thread. */
    LONG copied_presents, copied_flips;
    BOOLEAN copied_cached;
    /* Of the frames below, those read from a cached surface. A check is a read
     * of the primary that follows such a copy with nothing new on the screen;
     * a mismatch is one that changed the picture. */
    ULONG cached_frames, checks, check_mismatches;
    LONGLONG cached_end; /* performance counter, after the last cached copy */
    osvgpu_wddm_post_mismatch_log mismatch_log;
    ULONGLONG cached_total_us;
    volatile LONG bugcheck_owner; /* SystemDisplayEnable took the buffer */
    BOOLEAN drawn;                /* it holds a desktop picture of ours */
    ULONG frames, source_width, source_height, last_us, max_us;
    ULONGLONG total_us;
} osvgpu_wddm_post_display;

/* A framebuffer of ours that ramfb would not give up: it stays allocated and
 * mapped, and Windows hands it to a later start. Kept in the driver image, so
 * it outlives the adapter but not an unload of the image. */
typedef struct osvgpu_wddm_post_kept_buffer {
    PHYSICAL_ADDRESS physical;
    PUCHAR view;
    SIZE_T bytes;
} osvgpu_wddm_post_kept_buffer;
static osvgpu_wddm_post_kept_buffer osvgpu_wddm_post_kept;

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

/* Caller holds graphics_submit_lock: the GPU finished a packet. */
static VOID osvgpu_wddm_post_retired(osvgpu_wddm_post_display *post,
    const osvgpu_wddm_post_frame *frame)
{
    if (frame->destination == NULL)
        return;
    post->latest = *frame;
    (void)InterlockedIncrement(&post->presents);
}

/* Caller holds graphics_submit_lock: `allocation` is going away. */
static VOID osvgpu_wddm_post_forget(osvgpu_wddm_post_frame *frame,
    const VOID *allocation)
{
    if (frame->destination == allocation)
        frame->destination = frame->source = NULL;
    if (frame->source == allocation)
        frame->source = NULL;
}

/* Before the copy thread starts: nothing of an earlier start is left. */
static VOID osvgpu_wddm_post_reset_frames(osvgpu_wddm_post_display *post)
{
    post->latest.destination = post->latest.source = NULL;
    post->copied_presents = post->copied_flips = 0;
    post->copied_cached = FALSE;
    post->cached_frames = post->checks = post->check_mismatches = 0;
    post->cached_total_us = 0;
    post->cached_end = 0;
    RtlZeroMemory(&post->mismatch_log, sizeof(post->mismatch_log));
    post->mismatch_log.version = 1;
    post->mismatch_log.entry_bytes = sizeof(post->mismatch_log.entry[0]);
    post->mismatch_log.capacity = OSVGPU_WDDM_POST_MISMATCHES;
}

static VOID osvgpu_wddm_post_black(const osvgpu_wddm_post_display *post)
{
    ULONG row;
    for (row = 0; row < post->info.Height; ++row)
        RtlZeroMemory(post->view + (SIZE_T)row * post->info.Pitch,
                      (SIZE_T)post->info.Width * 4u);
    KeMemoryBarrier();
}

/* osvgpu_wddm_stretch.c, built with optimisation. */
unsigned int osvgpu_wddm_stretch_position(unsigned int output,
    unsigned int step, unsigned int source);
void osvgpu_wddm_stretch_row(unsigned int *line, const unsigned int *top,
    const unsigned int *bottom, unsigned int out_width, unsigned int width,
    unsigned int step_x, unsigned int weight_y);
int osvgpu_wddm_rows_differ(const unsigned int *first,
    const unsigned int *second, unsigned int count);
unsigned int osvgpu_wddm_row_difference(const unsigned int *first,
    const unsigned int *second, unsigned int count, unsigned int *left,
    unsigned int *right);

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

/* Adds one differing row to what a copy changed. Rows come in order. */
static VOID osvgpu_wddm_post_diff_row(osvgpu_wddm_post_diff *diff, ULONG row,
    const ULONG *shown, const ULONG *wrote, ULONG width)
{
    unsigned int left = 0, right = 0;
    const ULONG pixels = osvgpu_wddm_row_difference(
        (const unsigned int *)shown, (const unsigned int *)wrote, width,
        &left, &right);
    if (!diff->pixels) {
        diff->left = left;
        diff->right = right;
        diff->top = row;
        diff->shown = shown[left] & 0x00ffffffu;
        diff->wrote = wrote[left] & 0x00ffffffu;
    }
    if (left < diff->left)
        diff->left = left;
    if (right > diff->right)
        diff->right = right;
    diff->bottom = row;
    diff->pixels += pixels;
}

/* One finished row into the framebuffer. With `diff`, says whether it
 * differs from what the framebuffer showed (the unused top byte does not
 * count), and adds what differs to it. Only for a buffer of ours, which is
 * cached: reading the firmware's write-combined mapping back would be slow. */
static __forceinline BOOLEAN osvgpu_wddm_post_put_row(
    const osvgpu_wddm_post_display *post, ULONG row, ULONG *pixels,
    osvgpu_wddm_post_diff *diff)
{
    if (post->use_gamma) {
        for (ULONG x=0;x<post->info.Width;++x) {
            ULONG pixel=pixels[x];
            pixels[x]=(pixel&0xff000000u) | post->gamma[0][pixel&255u] |
                ((ULONG)post->gamma[1][(pixel>>8)&255u]<<8) |
                ((ULONG)post->gamma[2][(pixel>>16)&255u]<<16);
        }
    }
    PUCHAR target = post->view + (SIZE_T)row * post->info.Pitch;
    const BOOLEAN differs = diff != NULL &&
        osvgpu_wddm_rows_differ((const unsigned int *)target,
            (const unsigned int *)pixels, post->info.Width);
    if (differs)
        osvgpu_wddm_post_diff_row(diff, row, (const ULONG *)target, pixels,
                                  post->info.Width);
    RtlCopyMemory(target, pixels, (SIZE_T)post->info.Width * 4u);
    return differs;
}

/* A 32-bit BGRX picture, stretched over the whole framebuffer: a pointer
 * position on VNC is then the same relative position on the desktop. Equal
 * sizes are a plain row copy; other sizes are filtered bilinearly. The caller
 * has checked that the source covers height rows of width pixels, both at most
 * OSVGPU_WDDM_POST_MAX_DIMENSION, and that a row fits in pitch bytes.
 * With `diff`, which the caller has zeroed, returns whether the framebuffer's
 * picture changed and fills diff with what did. */
static BOOLEAN osvgpu_wddm_post_blit(const osvgpu_wddm_post_display *post,
    const UCHAR *source, ULONG width, ULONG height, ULONG pitch,
    osvgpu_wddm_post_diff *diff)
{
    BOOLEAN altered = FALSE;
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
            altered |= osvgpu_wddm_post_put_row(post, row, rows[0], diff);
        }
        KeMemoryBarrier();
        return altered;
    }
    const ULONG step_x = (ULONG)(((ULONGLONG)width << 16) / out_width);
    const ULONG step_y = (ULONG)(((ULONGLONG)height << 16) / out_height);
    for (row = 0; row < out_height; ++row) {
        const ULONG y = osvgpu_wddm_stretch_position(row, step_y, height);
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
        osvgpu_wddm_stretch_row((unsigned int *)post->line,
            (const unsigned int *)rows[wanted[0] & 1u],
            (const unsigned int *)rows[wanted[1] & 1u],
            out_width, width, step_x, weight_y);
        altered |= osvgpu_wddm_post_put_row(post, row, post->line, diff);
    }
    KeMemoryBarrier();
    return altered;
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

#endif
