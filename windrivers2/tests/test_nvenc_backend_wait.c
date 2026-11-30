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
 * the caller changed is left alone; a failed read is an error. */
#include "../src/um/nvenc/osvgpu_nvenc_backend.c"

#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

enum { PICTURE, STATUS, SEMAPHORE, LATE, BUFFERS };
static const uint32_t sizes[BUFFERS] = {0x30000, 0x10000, 0x1000, 0x10000};

static uint8_t *memory[BUFFERS];  /* what the miniport's buffers hold */
static unsigned allocations, reads[BUFFERS], order[64], order_count;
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
    order_count = 0;
}

static bool read_once_each(void)
{
    return reads[PICTURE] == 1 && reads[STATUS] == 1 && reads[SEMAPHORE] == 1 &&
        reads[LATE] == 1;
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

    /* A forgotten or unnamed semaphore: back to reading everything. */
    rm_mem_free(&rm, &mem[SEMAPHORE]);
    counted();
    CHECK(!chan_error(&chan) && read_once_each());
    osvgpu_nvenc_wait_on(NULL);
    counted();
    CHECK(!chan_error(&chan) && read_once_each());
    puts("NVENC_BACKEND_WAIT=PASS");
    return 0;
}
