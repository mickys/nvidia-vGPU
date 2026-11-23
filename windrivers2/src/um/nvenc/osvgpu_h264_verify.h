#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Decodes `frames` access units (frame_end[i] is the stream offset after
 * unit i) and compares each luma plane with source_luma (frames x width x
 * height bytes). Returns the number of frames decoded, or -1 if the decoder
 * could not be created; *worst_psnr is the lowest luma PSNR in dB. */
int osvgpu_h264_verify(const uint8_t *stream, const size_t *frame_end, int frames,
                       const uint8_t *source_luma, int width, int height, double *worst_psnr);
