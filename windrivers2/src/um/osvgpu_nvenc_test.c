/* Encode H.264 frames of a moving synthetic NV12 picture on the vGPU's
 * NVENC engine through the OSVGPU miniport, using the mickys/nvenc encoder
 * sources on the Windows backend.
 *   osvgpu-nvenc-test [-v] [-a] [-x] W H QP FRAMES out.h264
 * -a reads every buffer back after each frame, instead of its status and
 * bitstream alone (card #220).
 * -x puts each picture into a buffer the client allocates itself, laid out as
 * the encoder's input, and has the encoder read it through Enc.extInput (card
 * #261). No picture then goes into the encoder's own input buffer: its CPU copy
 * stays as enc_open zeroed it. The CPU still writes every picture.
 * Writes an Annex B stream: SPS + PPS, then the slice NALs of each frame,
 * then decodes it with the Windows H.264 decoder and reports the luma PSNR
 * of every frame against its source. */
#include "enc.h"
#include "nvenc_drv.h"
#include "nvenc/osvgpu_nvenc_backend.h"
#include "osvgpu/video_layout.h"
#include "nvenc/osvgpu_h264_verify.h"
#include "blocklinear.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void pattern(uint8_t *y, uint8_t *uv, int W, int H, int t)
{
    for (int r = 0; r < H; r++)
        for (int c = 0; c < W; c++) {
            int v = ((c + r + 4 * t) & 255) / 2 + ((((c >> 6) ^ (r >> 6)) & 1) ? 90 : 0);
            if (abs(c - (W / 3 + 8 * t) % W) < 16) v = 235;
            y[r * W + c] = (uint8_t)(16 + v * 219 / 255);
        }
    for (int r = 0; r < (H + 1) / 2; r++)
        for (int c = 0; c < W / 2; c++) {
            uv[r * W + 2 * c] = (uint8_t)(128 + ((c * 3) % 120) - 60);
            uv[r * W + 2 * c + 1] = (uint8_t)(128 + ((r * 2) % 120) - 60);
        }
}

/* How far into a frame's bitstream buffer enc_wait reads: to the end of what
 * its H.264 status names. `context` is that frame's status buffer. */
static uint64_t bitstream_bytes(void *context)
{
    const nvenc_pic_stat_s *status = ((const RmMem *)context)->cpu;
    return (uint64_t)status->bitstream_start_pos + status->total_bit_count / 8;
}

int main(int argc, char **argv)
{
    int ai = 1;
    bool verbose = false, everything = false, external = false;
    if (argc > ai && !strcmp(argv[ai], "-v")) { verbose = true; ai++; }
    if (argc > ai && !strcmp(argv[ai], "-a")) { everything = true; ai++; }
    if (argc > ai && !strcmp(argv[ai], "-x")) { external = true; ai++; }
    if (argc - ai < 5) {
        fprintf(stderr, "usage: osvgpu-nvenc-test [-v] [-a] [-x] W H QP FRAMES out.h264\n");
        return 2;
    }
    const int W = atoi(argv[ai]), H = atoi(argv[ai + 1]), QP = atoi(argv[ai + 2]);
    const int frames = atoi(argv[ai + 3]);
    struct osvgpu_video_layout layout;
    if (W < 64 || H < 64 || frames < 1 ||
        !osvgpu_video_layout_init(&layout, OSVGPU_VIDEO_NV12, W, H, 0))
        return 2;
    uint8_t *surface = malloc(layout.size);
    if (surface == NULL)
        return 2;
    uint8_t *y = surface, *uv = surface + layout.chroma_offset;
    uint8_t hdr[256];
    uint8_t *stream = NULL, *luma = NULL;
    size_t *frame_end = NULL, capacity = 0;
    double worst = 0;
    int decoded = 0;
    size_t total = 0;
    double ms = 0;
    int failed = 0;
    FILE *f;
    Enc e;
    EncConfig cfg = { .codec = ENC_H264, .width = W, .height = H, .qp_i = QP, .qp_p = QP,
                      .num_refs = 1, .spin = true, .verbose = verbose };

    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    if (enc_open(&e, &cfg)) {
        free(surface);
        printf("NVENC=FAIL enc_open\n");
        return 1;
    }
    /* -x: one buffer of the client's own, as large as one of the encoder's
     * inputs, slack included (the engine reads past the chroma plane). One
     * frame is in flight, so one is enough. */
    RmMem own = {0};
    if (external) {
        if (e.cfg.depth != 1 || e.bps != 1 ||
            rm_mem_alloc(&e.rm, &own, e.lumaSz + e.chromaSz + (64 << 10), 0x1000,
                         true, true, true)) {
            free(surface);
            enc_close(&e);
            printf("NVENC=FAIL external input buffer\n");
            return 1;
        }
        memset(own.cpu, 0, own.size);
        e.extInput = own.gpu;
        printf("external input: %zu bytes at GPU address 0x%llx, chroma at +0x%zx\n",
               (size_t)own.size, (unsigned long long)own.gpu, e.lumaSz);
    }
    /* enc_wait looks at the semaphore and nothing else until it is released,
     * and after it at the frame's status and the bytes of its bitstream the
     * status names. With -a every buffer is read back then, as before. */
    osvgpu_nvenc_wait_on(&e.sem);
    if (!everything) {
        osvgpu_nvenc_result results[2 * ENC_MAX_DEPTH];
        unsigned named = 0;
        for (int d = 0; d < e.cfg.depth; d++) {
            results[named++] = (osvgpu_nvenc_result){ .buffer = &e.status[d] };
            results[named++] = (osvgpu_nvenc_result){ .buffer = &e.bs[d],
                .bytes = bitstream_bytes, .context = &e.status[d] };
        }
        osvgpu_nvenc_read_results(results, named);
    }
    f = fopen(argv[ai + 4], "wb");
    if (f == NULL) {
        free(surface);
        enc_close(&e);
        return 2;
    }
    total = enc_headers(&e, hdr);
    fwrite(hdr, 1, total, f);
    capacity = total + (size_t)frames * ((size_t)W * H * 3 / 2 + 4096);
    stream = malloc(capacity);
    luma = malloc((size_t)frames * W * H);
    frame_end = calloc((size_t)frames, sizeof *frame_end);
    if (stream == NULL || luma == NULL || frame_end == NULL) {
        free(surface);
        free(stream);
        free(luma);
        free(frame_end);
        fclose(f);
        enc_close(&e);
        return 2;
    }
    memcpy(stream, hdr, total);
    for (int t = 0; t < frames && !failed; t++) {
        EncFrame fr;
        pattern(y, uv, W, H, t);
        if (external) {
            /* What enc_load_nv12 does, into the client's buffer. */
            nvenc_in_tile_plane(own.cpu, y, layout.row_pitch, (size_t)W,
                                (size_t)H, e.pitch);
            nvenc_in_tile_plane((uint8_t *)own.cpu + e.lumaSz, uv, layout.row_pitch,
                                (size_t)W, (size_t)(H + 1) / 2, e.pitch);
        } else {
            enc_load_nv12(&e, y, layout.row_pitch, uv, layout.row_pitch);
        }
        const int rc = enc_encode(&e, t == 0, &fr);
        printf("frame %d: %s %s, %.2f ms, %u bits, ucode error %u, avgQP %u, intra MBs %u, inter MBs %u\n",
               t, fr.idr ? "IDR" : "P", rc ? "FAILED" : "ok", fr.ms, fr.bits, fr.ucode_error,
               fr.avg_qp, fr.intra_mbs, fr.inter_mbs);
        if (rc) {
            failed = 1;
            break;
        }
        if (fr.size >= 5)
            printf("  first bytes %02x %02x %02x %02x %02x, %zu bytes\n", fr.data[0], fr.data[1],
                   fr.data[2], fr.data[3], fr.data[4], fr.size);
        fwrite(fr.data, 1, fr.size, f);
        if (total + fr.size > capacity) {
            failed = 1;
            break;
        }
        memcpy(stream + total, fr.data, fr.size);
        memcpy(luma + (size_t)t * W * H, y, (size_t)W * H);
        total += fr.size;
        frame_end[t] = total;
        ms += fr.ms;
    }
    free(surface);
    fclose(f);
    if (external)
        rm_mem_free(&e.rm, &own);
    enc_close(&e);
    printf("NVENC=%s %dx%d QP %d frames %d bytes %zu avg_ms %.2f\n", failed ? "FAIL" : "PASS",
           W, H, QP, frames, total, frames ? ms / frames : 0.0);
    if (!failed) {
        decoded = osvgpu_h264_verify(stream, frame_end, frames, luma, W, H, &worst);
        /* Constant QP 28 on this pattern decodes well above 30 dB when the
         * stream and the input layout are right, and near 10 dB when not. */
        printf("DECODE=%s frames %d of %d worst_luma_psnr %.2f dB\n",
               decoded == frames && worst >= 30.0 ? "PASS" : "FAIL", decoded, frames, worst);
        if (decoded != frames || worst < 30.0)
            failed = 1;
    }
    free(stream);
    free(luma);
    free(frame_end);
    return failed;
}
