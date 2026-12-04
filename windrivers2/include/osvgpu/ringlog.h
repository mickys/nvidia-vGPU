#ifndef OSVGPU_RINGLOG_H
#define OSVGPU_RINGLOG_H

#include <stdint.h>

#define OSVGPU_ESCAPE_RINGLOG 15u
#define OSVGPU_RINGLOG_VERSION 1u
#define OSVGPU_RINGLOG_CAPACITY 64u

enum osvgpu_ringlog_event {
    OSVGPU_RINGLOG_START_PHASE = 1,
    OSVGPU_RINGLOG_STOP_ENTER = 2,
    OSVGPU_RINGLOG_STOP_RETURN = 3,
    OSVGPU_RINGLOG_SUBMIT = 4,
    OSVGPU_RINGLOG_FAULT = 5,
    OSVGPU_RINGLOG_RESET = 6,
};

typedef struct osvgpu_ringlog_header {
    uint8_t magic[8];
    uint32_t version, header_size, record_size, count;
    uint64_t last_sequence;
} osvgpu_ringlog_header;

typedef struct osvgpu_ringlog_record {
    uint64_t sequence, time_100ns;
    uint32_t event, a, b, reserved;
} osvgpu_ringlog_record;

typedef struct osvgpu_ringlog_escape {
    uint32_t magic, version, operation, reserved;
    osvgpu_ringlog_header header;
    osvgpu_ringlog_record records[OSVGPU_RINGLOG_CAPACITY];
} osvgpu_ringlog_escape;

#endif
