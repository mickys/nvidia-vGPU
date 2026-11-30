/* SPDX-License-Identifier: MIT */
/* The screen stream's colour pass (card #133): SPIR-V compute programs that turn
 * a linear BGRA or BGRX surface into NV12 in NVENC's input layout, with the
 * bytes of nvenc_in_tile_bgra (src/um/nvenc/osvgpu_nvenc_blocklinear.c): BT.709
 * video range, each chroma pair from the 2x2 average.
 *
 * One program writes the luma plane and one the chroma plane. An invocation
 * writes one 32-bit word: four luma bytes, or two U,V pairs. The programs fit
 * the miniport's general compute profile (notes/screen-stream-capture-20261130.md).
 *
 * Interface, the same for both: three storage buffers at set 0, each an array of
 * 32-bit words: binding 0 the source pixels (read), binding 1 the NVENC picture
 * (written), binding 2 struct osvgpu_capture_parameters (read). The parameters
 * are a storage buffer, not push constants, because the general launch gives a
 * program constant buffer 0 alone, which holds the buffers' addresses. */
#ifndef OSVGPU_CAPTURE_PROGRAM_H
#define OSVGPU_CAPTURE_PROGRAM_H

#include <stddef.h>
#include <stdint.h>

#define OSVGPU_CAPTURE_LOCAL_SIZE 4u
/* Either program is shorter. */
#define OSVGPU_CAPTURE_SPIRV_WORDS 1024u

enum osvgpu_capture_plane {
    OSVGPU_CAPTURE_LUMA = 0,
    OSVGPU_CAPTURE_CHROMA = 1,
};

struct osvgpu_capture_parameters {
    uint32_t source_pitch_words; /* the source surface's pitch / 4 */
    uint32_t picture_pitch;      /* NVENC's input pitch in bytes, a multiple of 64 */
    uint32_t chroma_word;        /* where the chroma plane starts, in words */
};

/* Writes the module for one plane. Returns its length in words, or 0 when
 * `capacity` is too small or the plane is unknown. */
size_t osvgpu_capture_spirv(enum osvgpu_capture_plane plane, uint32_t *words,
                            size_t capacity);

/* The dispatch's workgroup counts for a width x rows picture. The pass takes
 * widths that are a multiple of 16 and an even number of rows, within the
 * general profile's limit of 262144 workgroups (1920x1080 fits; 3840x2160 does
 * not). Returns 0, and leaves `groups` alone, for any other size. */
int osvgpu_capture_groups(enum osvgpu_capture_plane plane, uint32_t width, uint32_t rows,
                          uint32_t groups[3]);

#endif
