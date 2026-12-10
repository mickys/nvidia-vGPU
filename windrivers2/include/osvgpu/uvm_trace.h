#ifndef OSVGPU_UVM_TRACE_H
#define OSVGPU_UVM_TRACE_H
#include <stdint.h>
#include <string.h>

#define OSVGPU_UVM_VERSION 2u
#define OSVGPU_UVM_PREFIX 256u
#define OSVGPU_UVM_SLOTS 64u

typedef struct {
    uint32_t code, input_bytes, output_bytes, captured;
    uint8_t input[OSVGPU_UVM_PREFIX];
} osvgpu_uvm_record;

typedef struct {
    uint32_t version, next;
    uint64_t count;
    osvgpu_uvm_record records[OSVGPU_UVM_SLOTS];
} osvgpu_uvm_ring;

/* Call with the ring locked. Only copied bytes are meaningful in the export. */
static inline void osvgpu_uvm_append(osvgpu_uvm_ring *ring, uint32_t code,
    uint32_t input_bytes, uint32_t output_bytes, const uint8_t *input, size_t copied)
{
    osvgpu_uvm_record *record = &ring->records[ring->next];
    memset(record, 0, sizeof(*record));
    record->code = code;
    record->input_bytes = input_bytes;
    record->output_bytes = output_bytes;
    if (copied > input_bytes)
        copied = input_bytes;
    if (copied > sizeof(record->input))
        copied = sizeof(record->input);
    if (copied && input) {
        memcpy(record->input, input, copied);
        record->captured = (uint32_t)copied;
    }
    ring->count++;
    ring->next = (ring->next + 1) % OSVGPU_UVM_SLOTS;
}
#endif
