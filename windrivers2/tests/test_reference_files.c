// SPDX-License-Identifier: MIT
#include "native_harness/d3d.h"

#include <string.h>

static bool check_file(const char *directory, const char *name,
                       const unsigned char *expected, size_t size, bool write)
{
    char path[4096];
    unsigned char actual[16];
    if (!directory || size > sizeof(actual))
        return false;
    int length = snprintf(path, sizeof(path), "%s/%s", directory, name);
    if (length < 0 || (size_t)length >= sizeof(path))
        return false;

    if (write) {
        FILE *out = fopen(path, "wb");
        if (!out)
            return false;
        size_t written = fwrite(expected, 1, size, out);
        if (fclose(out) || written != size)
            return false;
    }

    FILE *in = fopen(path, "rb");
    if (!in)
        return false;
    size_t read = fread(actual, 1, sizeof(actual), in);
    bool matches = !ferror(in) && read == size && memcmp(actual, expected, size) == 0;
    return fclose(in) == 0 && matches;
}

int main(int argc, char **argv)
{
    static const unsigned char reference[] = {0x00, 0xff, 0x01};
    static const unsigned char sentinel[] = {0x52, 0x00, 0x0d, 0x0a};
    int identity = probe_reference_identity(argc, argv);
    if (identity >= 0)
        return identity;

    struct probe_options options;
    if (!probe_parse(argc, argv, NULL, NULL, &options) || options.adapter == PROBE_BASIC_RENDER)
        return probe_finish(stdout, 2);

    if (options.adapter == PROBE_WARP) {
        if (!check_file(options.out_dir, "reference.bin", reference, sizeof(reference), true)) {
            fputs("reference output write/readback failed\n", stderr);
            return probe_finish(stdout, 1);
        }
    } else {
        if (!check_file(options.reference_dir, "reference.bin", reference, sizeof(reference), false)) {
            fputs("restored reference readback failed\n", stderr);
            return probe_finish(stdout, 1);
        }
        if (!check_file(options.out_dir, "sentinel.bin", sentinel, sizeof(sentinel), true)) {
            fputs("primary output write/readback failed\n", stderr);
            return probe_finish(stdout, 1);
        }
    }
    probe_result(stdout, "reference files", true);
    return probe_finish(stdout, 0);
}
