/* SPDX-License-Identifier: MIT */
/* What the NVENC backend reads back while the encoder waits (card #181). The
 * real backend runs against a fake escape that stands for the miniport and the
 * engine. Build: make nvenc-backend-wait-test (needs the reference encoder's
 * headers); run the .exe under Wine or on Windows.
 *
 * Checked: without a named semaphore every look reads every buffer; with one,
 * a look reads that buffer alone until it changes; after the change every other
 * buffer is read before the caller sees the new value; a release that lands
 * during those reads is not shown early and is found by the next look; a range
 * the caller changed is left alone; a failed read is an error.
 *
 * With results named (card #220): after the change only those are read, in the
 * order given and the second only as far as asked after the first was read;
 * and everything is read as before for a list that cannot be used. */
#include "../src/um/nvenc/osvgpu_nvenc_backend.c"

#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

enum { PICTURE, STATUS, SEMAPHORE, LATE, BUFFERS };
static const uint32_t sizes[BUFFERS] = {0x30000, 0x10000, 0x1000, 0x10000};

static uint8_t *memory[BUFFERS];  /* what the miniport's buffers hold */
static unsigned allocations, reads[BUFFERS], order[64], order_count;
static uint64_t read_bytes[BUFFERS];
static int fail_read_of = -1;
/* When the status buffer is next read, the engine releases this value. */
static uint32_t release_during_status_read;

static uint32_t *word(unsigned buffer) { return (uint32_t *)memory[buffer]; }

static NTSTATUS APIENTRY fake_escape(CONST D3DKMT_ESCAPE *args)
{
    osvgpu_escape_nvenc *request = args->pPrivateDriverData;
    if (request->operation == OSVGPU_ESCAPE_NVENC_ALLOC) {
        CHECK(allocations < BUFFERS && request->count >= sizes[allocations]);
        memory[allocations] = calloc(1, request->count);
        request->buffer = allocations;
        request->offset = 0x1000000ull * (allocations + 1);
        ++allocations;
        return STATUS_SUCCESS;
    }
    if (request->operation == OSVGPU_ESCAPE_NVENC_RESET)
        return STATUS_SUCCESS;
    CHECK(request->buffer < allocations &&
          request->offset + request->count <= sizes[request->buffer]);
    if (request->operation == OSVGPU_ESCAPE_NVENC_WRITE) {
        memcpy(memory[request->buffer] + request->offset, request + 1, request->count);
        return STATUS_SUCCESS;
    }
    CHECK(request->operation == OSVGPU_ESCAPE_NVENC_READ);
    if ((int)request->buffer == fail_read_of)
        return STATUS_UNSUCCESSFUL;
    ++reads[request->buffer];
    read_bytes[request->buffer] += request->count;
    CHECK(order_count < sizeof order / sizeof order[0]);
    order[order_count++] = request->buffer;
    memcpy(request + 1, memory[request->buffer] + request->offset, request->count);
    if (request->buffer == STATUS && release_during_status_read) {
        word(STATUS)[0] = 0x5000 + release_during_status_read;
        word(LATE)[0] = 0x6000 + release_during_status_read;
        word(SEMAPHORE)[0] = release_during_status_read;
        release_during_status_read = 0;
    }
    return STATUS_SUCCESS;
}

static void counted(void)
{
    memset(reads, 0, sizeof reads);
    memset(read_bytes, 0, sizeof read_bytes);
    order_count = 0;
}

static bool read_once_each(void)
{
    return reads[PICTURE] == 1 && reads[STATUS] == 1 && reads[SEMAPHORE] == 1 &&
        reads[LATE] == 1;
}

/* The bytes of the second result, from the first one's contents as the backend
 * has them when it asks. */
static uint64_t asked;
static uint64_t extent_in_status(void *context)
{
    ++asked;
    return ((const uint32_t *)((const RmMem *)context)->cpu)[1];
}

/* One release of the semaphore with the given extent for LATE. */
static bool release(Chan *chan, uint32_t value, uint32_t extent)
{
    word(STATUS)[0] = 0x5000 + value;
    word(STATUS)[1] = extent;
    word(LATE)[0] = 0x6000 + value;
    word(LATE)[0x1000 / 4] = 0x1000 + value;
    word(LATE)[0x2000 / 4] = 0x2000 + value;
    word(SEMAPHORE)[0] = value;
    counted();
    return !chan_error(chan);
}

static void check_results(Chan *chan, RmMem *mem)
{
    volatile uint32_t *semaphore = mem[SEMAPHORE].cpu;
    const uint32_t *status = mem[STATUS].cpu, *late = mem[LATE].cpu;
    /* As a submit would: the range the caller changed above reaches the
     * miniport, so that reads update it again. */
    CHECK(shadows_upload());
    osvgpu_nvenc_result results[OSVGPU_NVENC_MAX_RESULTS + 1] = {
        {.buffer = &mem[STATUS]},
        {.buffer = &mem[LATE], .bytes = extent_in_status, .context = &mem[STATUS]},
    };
    osvgpu_nvenc_read_results(results, 2);
    /* The list was copied: the caller's is cleared until the first release
     * below has been read. */
    memset(results, 0, sizeof results);

    /* While the semaphore holds, nothing else is read or asked. */
    asked = 0;
    counted();
    CHECK(!chan_error(chan) && order_count == 1 && !asked);

    /* The extent is asked after the status holding it was read, and only that
     * much of LATE arrives; the picture is not read. */
    CHECK(release(chan, 6, 0x1004) && *semaphore == 6 && asked == 1);
    CHECK(order_count == 3 && order[0] == SEMAPHORE && order[1] == STATUS &&
          order[2] == LATE && !reads[PICTURE]);
    CHECK(read_bytes[STATUS] == sizes[STATUS] && read_bytes[LATE] == 0x1004);
    results[0] = (osvgpu_nvenc_result){.buffer = &mem[STATUS]};
    results[1] = (osvgpu_nvenc_result){.buffer = &mem[LATE], .bytes = extent_in_status,
        .context = &mem[STATUS]};
    CHECK(status[0] == 0x5006 && late[0] == 0x6006 && late[0x1000 / 4] == 0x1006 &&
          late[0x2000 / 4] != 0x2006);
    /* More than the buffer holds is all of it; nothing is nothing. */
    CHECK(release(chan, 7, 0xffffffffu) && *semaphore == 7);
    CHECK(read_bytes[LATE] == sizes[LATE] && late[0x2000 / 4] == 0x2007 && !reads[PICTURE]);
    CHECK(release(chan, 8, 0) && *semaphore == 8 && !reads[LATE] && reads[STATUS] == 1 &&
          late[0] == 0x6007);

    /* The semaphore among the results is still shown last, from its first read. */
    results[2] = (osvgpu_nvenc_result){.buffer = &mem[SEMAPHORE]};
    osvgpu_nvenc_read_results(results, 3);
    CHECK(release(chan, 9, 8) && *semaphore == 9 && reads[SEMAPHORE] == 1);

    /* A failed read of a result is an error, and the value is not shown. */
    fail_read_of = LATE;
    CHECK(!release(chan, 10, 8) && *semaphore == 9);
    g.last_error = 0;
    fail_read_of = -1;
    CHECK(!chan_error(chan) && *semaphore == 10);

    /* An entry that names nothing the caller can read, too many entries, none
     * and no list: everything is read, as without results. */
    static RmMem unknown;
    results[2] = (osvgpu_nvenc_result){.buffer = &unknown};
    osvgpu_nvenc_read_results(results, 3);
    CHECK(release(chan, 11, 8) && *semaphore == 11 && read_once_each() &&
          read_bytes[LATE] == sizes[LATE]);
    for (unsigned i = 0; i <= OSVGPU_NVENC_MAX_RESULTS; ++i)
        results[i] = (osvgpu_nvenc_result){.buffer = &mem[STATUS]};
    osvgpu_nvenc_read_results(results, OSVGPU_NVENC_MAX_RESULTS + 1);
    CHECK(release(chan, 12, 8) && *semaphore == 12 && read_once_each());
    osvgpu_nvenc_read_results(results, 1);
    CHECK(release(chan, 13, 8) && order_count == 2 && reads[STATUS] == 1);
    osvgpu_nvenc_read_results(results, 0);
    CHECK(release(chan, 14, 8) && read_once_each());
    osvgpu_nvenc_read_results(results, 1);
    osvgpu_nvenc_read_results(NULL, 1);
    CHECK(release(chan, 15, 8) && read_once_each());
    /* Leave results named for the checks without a usable semaphore. */
    osvgpu_nvenc_read_results(results, 1);
}

int main(void)
{
    static Rm rm;
    static Chan chan;
    static RmMem mem[BUFFERS];
    g.escape = fake_escape;
    g.adapter = 1;
    g.io = malloc(sizeof(osvgpu_escape_nvenc) + OSVGPU_ESCAPE_NVENC_MAX_IO_BYTES);
    CHECK(g.io);
    /* As the encoder does: the semaphore is not the last buffer. */
    for (unsigned i = 0; i < BUFFERS; ++i)
        CHECK(rm_mem_alloc(&rm, &mem[i], sizes[i], 0x1000, true, true, true) == NV_OK &&
              mem[i].cpu);
    volatile uint32_t *semaphore = mem[SEMAPHORE].cpu;
    const uint32_t *status = mem[STATUS].cpu, *late = mem[LATE].cpu;

    /* No semaphore named: every look reads everything. */
    counted();
    CHECK(!chan_error(&chan) && read_once_each());
    CHECK(!chan_error(&chan) && reads[PICTURE] == 2 && reads[SEMAPHORE] == 2);

    osvgpu_nvenc_wait_on(&mem[SEMAPHORE]);
    counted();
    for (unsigned i = 0; i < 5; ++i)
        CHECK(!chan_error(&chan));
    CHECK(reads[SEMAPHORE] == 5 && !reads[PICTURE] && !reads[STATUS] && !reads[LATE]);
    /* The engine writes its results and only then the semaphore; nothing but the
     * semaphore is looked at until that one changes. */
    word(STATUS)[0] = 0x5001;
    CHECK(!chan_error(&chan) && !reads[STATUS] && !status[0] && !*semaphore);
    word(LATE)[0] = 0x6001;
    word(SEMAPHORE)[0] = 1;
    counted();
    CHECK(!chan_error(&chan) && read_once_each());
    CHECK(order[0] == SEMAPHORE); /* seen before anything else is read */
    CHECK(*semaphore == 1 && status[0] == 0x5001 && late[0] == 0x6001);
    counted();
    CHECK(!chan_error(&chan) && reads[SEMAPHORE] == 1 && order_count == 1);

    /* Frame 2 is released, and frame 3 while the others are being read: after
     * LATE (read first, newest buffer first) and during STATUS. The caller is
     * shown 2, not 3, since LATE was read before 3 landed. */
    word(STATUS)[0] = 0x5002;
    word(LATE)[0] = 0x6002;
    word(SEMAPHORE)[0] = 2;
    release_during_status_read = 3;
    counted();
    CHECK(!chan_error(&chan) && read_once_each());
    CHECK(*semaphore == 2 && late[0] == 0x6002);
    counted();
    CHECK(!chan_error(&chan) && read_once_each());
    CHECK(*semaphore == 3 && status[0] == 0x5003 && late[0] == 0x6003);

    /* A range the caller changed since the last exchange stays the caller's. */
    ((uint32_t *)mem[STATUS].cpu)[0] = 0xca11e4;
    word(SEMAPHORE)[0] = 4;
    CHECK(!chan_error(&chan) && *semaphore == 4 && status[0] == 0xca11e4);

    /* A failed read, of the semaphore or of what follows, is an error and the
     * new value is not shown without the rest. */
    word(SEMAPHORE)[0] = 5;
    fail_read_of = STATUS;
    CHECK(chan_error(&chan) && *semaphore == 4);
    g.last_error = 0;
    fail_read_of = SEMAPHORE;
    CHECK(chan_error(&chan) && *semaphore == 4);
    g.last_error = 0;
    fail_read_of = -1;
    CHECK(!chan_error(&chan) && *semaphore == 5);

    check_results(&chan, mem);

    /* A forgotten or unnamed semaphore: back to reading everything, whatever
     * results are named. */
    rm_mem_free(&rm, &mem[SEMAPHORE]);
    counted();
    CHECK(!chan_error(&chan) && read_once_each());
    osvgpu_nvenc_wait_on(NULL);
    counted();
    CHECK(!chan_error(&chan) && read_once_each());
    puts("NVENC_BACKEND_RESULTS=PASS");
    puts("NVENC_BACKEND_WAIT=PASS");
    return 0;
}
