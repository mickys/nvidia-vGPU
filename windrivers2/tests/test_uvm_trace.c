#include "osvgpu/uvm_trace.h"
#include <assert.h>

int main(void)
{
    osvgpu_uvm_ring ring = { .version = OSVGPU_UVM_VERSION };
    uint8_t data[300];
    memset(data, 0xab, sizeof(data));
    for (unsigned i = 0; i < 64; ++i)
        osvgpu_uvm_append(&ring, i, 300, 4, data, 300);
    assert(ring.next == 0 && ring.count == 64 && ring.records[63].captured == 256);
    assert(!memcmp(ring.records[63].input, data, 256));
    osvgpu_uvm_append(&ring, 99, 2, 8, data, 300);
    assert(ring.records[0].code == 99 && ring.records[0].input_bytes == 2);
    assert(ring.records[0].output_bytes == 8 && ring.records[0].captured == 2);
    assert(ring.records[0].input[2] == 0 && ring.count == 65 && ring.next == 1);
    osvgpu_uvm_append(&ring, 100, 8, 0, NULL, 0);
    assert(ring.records[1].captured == 0 && ring.records[1].input[0] == 0);
    assert(sizeof(ring) == 17424 && sizeof(ring.records[0]) == 272);
    return 0;
}
