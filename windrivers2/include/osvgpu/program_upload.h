#ifndef OSVGPU_PROGRAM_UPLOAD_H
#define OSVGPU_PROGRAM_UPLOAD_H

#include <stdint.h>

#define OSVGPU_PROGRAM_UPLOAD_TAG UINT32_C(0x5047524d)
#define OSVGPU_PROGRAM_UPLOAD_VERSION 1u
#define OSVGPU_PROGRAM_IMAGE_LIMIT 4096u

/* Inline per-allocation private data. The packed shader image follows. */
struct osvgpu_program_upload {
    uint32_t tag;
    uint32_t version;
    uint32_t header_bytes;
    uint32_t stage;
    uint32_t gprs;
    uint32_t image_bytes;
    uint32_t reserved;
};

#endif
