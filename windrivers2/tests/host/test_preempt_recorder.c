/* SPDX-License-Identifier: MIT */
#include <pthread.h>

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "../../src/kmd/wddm.c"
#pragma GCC diagnostic pop

#include "ctest.h"

static void *produce(void *context)
{
    for (unsigned i = 1; i <= 512; ++i)
        osvgpu_wddm_preempt_event(context, OSVGPU_PRE_ACCEPT, i, i, 77, 0, 0);
    return NULL;
}

static void concurrent_publication(void)
{
    static osvgpu_wddm_adapter adapter;
    osvgpu_preempt_capture *capture = &adapter.preempt_capture;
    pthread_t workers[4];

    capture->enabled = 1;
    for (size_t i = 0; i < RTL_NUMBER_OF(workers); ++i)
        CHECK(pthread_create(&workers[i], NULL, produce, &adapter) == 0);
    for (size_t i = 0; i < RTL_NUMBER_OF(workers); ++i)
        CHECK(pthread_join(workers[i], NULL) == 0);

    CHECK(capture->next_index == 256);
    CHECK(capture->overflow == 1);
    CHECK(capture->enabled == 0);
    for (unsigned i = 0; i < 256; ++i) {
        const osvgpu_preempt_record *record = &capture->records[i];
        CHECK(record->state == 2);
        CHECK(record->sequence == i + 1 && record->completed_fence == 77);
        CHECK(record->request_fence == record->request_generation);
    }
}

/* Values and offsets are from the legacy decoder's little-endian wire ABI. */
enum { HEADER_BYTES = 48, RECORD_BYTES = 64, RECORD_COUNT = 256 };

static uint64_t read_le(const unsigned char *bytes, unsigned size)
{
    uint64_t value = 0;
    for (unsigned i = 0; i < size; ++i)
        value |= (uint64_t)bytes[i] << (8 * i);
    return value;
}

static const unsigned char *check_capture(const osvgpu_preempt_capture *capture, unsigned count)
{
    const unsigned char *bytes = (const unsigned char *)capture;
    CHECK(sizeof(*capture) == HEADER_BYTES + RECORD_COUNT * RECORD_BYTES);
    CHECK(read_le(bytes, 4) == 1 && read_le(bytes + 4, 4) == RECORD_COUNT);
    CHECK(read_le(bytes + 16, 4) == count);
    CHECK(read_le(bytes + 20, 4) <= 1 && read_le(bytes + 24, 4) <= 1);
    CHECK(read_le(bytes + 28, 4) == 0 && read_le(bytes + 32, 4) == 0);
    CHECK(read_le(bytes + 36, 4) == 0 && read_le(bytes + 40, 8) == 0);
    for (unsigned i = 0; i < RECORD_COUNT; ++i) {
        const unsigned char *record = bytes + HEADER_BYTES + i * RECORD_BYTES;
        CHECK(read_le(record, 4) == (i < count ? 2 : 0));
        if (i < count)
            CHECK(read_le(record + 8, 8) == i + 1);
    }
    return bytes + HEADER_BYTES;
}

static void check_request(const unsigned char *record, unsigned event,
                          unsigned generation, unsigned fence, unsigned completed)
{
    CHECK(read_le(record + 4, 4) == event);
    CHECK(read_le(record + 32, 8) == generation);
    CHECK(read_le(record + 48, 4) == fence);
    CHECK(read_le(record + 40, 8) == completed);
}

static void overlap(void)
{
    static osvgpu_wddm_adapter adapter;
    adapter.preempt_capture.version = 1;
    adapter.preempt_capture.record_count = RECORD_COUNT;
    adapter.preempt_capture.enabled = 1;
    osvgpu_wddm_preempt_event(&adapter, OSVGPU_PRE_ACCEPT, 1, 20, 0, 0, 0);
    osvgpu_wddm_preempt_event(&adapter, OSVGPU_PRE_ACCEPT, 2, 21, 0, 0, 0);
    osvgpu_wddm_preempt_event(&adapter, OSVGPU_PRE_SELECT, 2, 21, 0, 0, 0);
    const unsigned char *records = check_capture(&adapter.preempt_capture, 3);
    check_request(records, 1, 1, 20, 0);
    check_request(records + RECORD_BYTES, 1, 2, 21, 0);
    check_request(records + 2 * RECORD_BYTES, 2, 2, 21, 0);
}

static void sustained_arrival(void)
{
    static osvgpu_wddm_adapter adapter;
    adapter.preempt_capture.version = 1;
    adapter.preempt_capture.record_count = RECORD_COUNT;
    adapter.preempt_capture.enabled = 1;
    osvgpu_wddm_preempt_event(&adapter, OSVGPU_PRE_ACCEPT, 1, 20, 0, 0, 0);
    for (unsigned i = 8; i < 72; ++i)
        osvgpu_wddm_preempt_event(&adapter, OSVGPU_PRE_DMA_SAMPLE, 0, 0, i, 0, 0);
    osvgpu_wddm_preempt_event(&adapter, OSVGPU_PRE_SELECT, 1, 20, 0, 0, 0);
    const unsigned char *records = check_capture(&adapter.preempt_capture, 66);
    check_request(records, 1, 1, 20, 0);
    for (unsigned i = 0; i < 64; ++i)
        check_request(records + (i + 1) * RECORD_BYTES, 4, 0, 0, i + 8);
    check_request(records + 65 * RECORD_BYTES, 2, 1, 20, 0);
}

int main(int argc, char **argv)
{
    const ctest_case cases[] = {
        {"concurrent_publication", concurrent_publication, 0},
        {"overlap", overlap, 0},
        {"sustained_arrival", sustained_arrival, 0},
    };
    return ctest_main("test_preempt_recorder", cases, RTL_NUMBER_OF(cases), argc, argv);
}
