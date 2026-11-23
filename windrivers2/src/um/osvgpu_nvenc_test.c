/* Encode H.264 frames of a moving synthetic NV12 picture on the vGPU's
 * NVENC engine through the OSVGPU miniport, using the mickys/nvenc encoder
 * sources on the Windows backend.
 *   osvgpu-nvenc-test [-v] W H QP FRAMES out.h264
 * Writes an Annex B stream: SPS + PPS, then the slice NALs of each frame. */
#include "enc.h"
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

int main(int argc, char **argv)
{
    int ai = 1;
    bool verbose = false;
    if (argc > 1 && !strcmp(argv[1], "-v")) { verbose = true; ai++; }
    if (argc - ai < 5) {
        fprintf(stderr, "usage: osvgpu-nvenc-test [-v] W H QP FRAMES out.h264\n");
        return 2;
    }
    const int W = atoi(argv[ai]), H = atoi(argv[ai + 1]), QP = atoi(argv[ai + 2]);
    const int frames = atoi(argv[ai + 3]), CH = (H + 1) / 2;
    uint8_t *y = malloc((size_t)W * H), *uv = malloc((size_t)W * CH);
    uint8_t hdr[256];
    size_t total = 0;
    double ms = 0;
    int failed = 0;
    FILE *f;
    Enc e;
    EncConfig cfg = { .codec = ENC_H264, .width = W, .height = H, .qp_i = QP, .qp_p = QP,
                      .num_refs = 1, .spin = true, .verbose = verbose };

    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    if (y == NULL || uv == NULL || W < 64 || H < 64 || frames < 1)
        return 2;
    if (enc_open(&e, &cfg)) {
        printf("NVENC=FAIL enc_open\n");
        return 1;
    }
    f = fopen(argv[ai + 4], "wb");
    if (f == NULL) {
        enc_close(&e);
        return 2;
    }
    total = enc_headers(&e, hdr);
    fwrite(hdr, 1, total, f);
    for (int t = 0; t < frames && !failed; t++) {
        EncFrame fr;
        pattern(y, uv, W, H, t);
        enc_load_nv12(&e, y, W, uv, W);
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
        total += fr.size;
        ms += fr.ms;
    }
    fclose(f);
    enc_close(&e);
    printf("NVENC=%s %dx%d QP %d frames %d bytes %zu avg_ms %.2f\n", failed ? "FAIL" : "PASS",
           W, H, QP, frames, total, frames ? ms / frames : 0.0);
    return failed;
}
