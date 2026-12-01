/* SPDX-License-Identifier: MIT */
/* The mapping layer (osvgpu_wddm_gpuva.inc) against a fake host, with official
 * WDK types. The fake keeps the host's rules: a mapping lies in a reservation
 * and over no other, an unmap names a mapping's start, and nothing is freed
 * while it is in use. No kernel service or GPU is used. */
#include <ntddk.h>
#include <dispmprt.h>
#include "../src/kmd/osvgpu_wddm_gpuva.inc"
#include <stdio.h>
__declspec(dllimport) void __stdcall ExitProcess(unsigned int);
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); \
    ExitProcess(1); } } while (0)

#define MAX_OBJECTS 4096u
enum { OP_RESERVE = 1, OP_REGISTER, OP_MAP, OP_UNMAP, OP_RELEASE, OP_COUNT };

typedef struct {
    ULONG handle;
    BOOLEAN reservation, mapped;
    ULONGLONG address, bytes;        /* reservation, or the live mapping */
    ULONG within;                    /* the reservation a mapping lies in */
    ULONGLONG frame[OSVGPU_GPUVA_UNIT_PAGES];
    ULONG frames;
} object;

static object objects[MAX_OBJECTS];
static ULONG next_handle, live_objects;

typedef struct { int op; ULONGLONG a, b, c; ULONG count; ULONGLONG frame[16]; } call;
static call calls[512];
static ULONG call_count;
static BOOLEAN recording = TRUE;

static int refuse_op;      /* the operation to refuse, 0 none */
static ULONG refuse_after; /* after this many successful ones */
static unsigned allocations;
static BOOLEAN refuse_allocation;
static osvgpu_gpuva_region pool[16];
static BOOLEAN pool_used[16];

/* What VidMm's tables hold, for the checks against the model. */
#define WINDOW_BASE 0x40000000ull
#define WINDOW_PAGES (3u * OSVGPU_GPUVA_REGION_PAGES)
static ULONGLONG model[WINDOW_PAGES];
static BOOLEAN check_model_unmaps;

static call *record(int op, ULONGLONG a, ULONGLONG b, ULONGLONG c)
{
    static call unused;
    if (!recording)
        return &unused;
    CHECK(call_count < RTL_NUMBER_OF(calls));
    calls[call_count] = (call){.op = op, .a = a, .b = b, .c = c};
    return &calls[call_count++];
}

static BOOLEAN refused(int op)
{
    if (refuse_op != op)
        return FALSE;
    if (refuse_after) {
        --refuse_after;
        return FALSE;
    }
    refuse_op = 0;
    return TRUE;
}

static object *find(ULONG handle)
{
    for (ULONG i = 0; i < MAX_OBJECTS; ++i)
        if (objects[i].handle == handle)
            return &objects[i];
    return NULL;
}

static object *create(void)
{
    object *o = find(0);
    CHECK(o != NULL);
    RtlZeroMemory(o, sizeof(*o));
    o->handle = ++next_handle;
    ++live_objects;
    return o;
}

/* Segment 0 is system memory; the aperture (1) is a table; others fail. */
static NTSTATUS fake_resolve(void *context, UINT segment, ULONGLONG page,
    ULONGLONG *frame)
{
    CHECK(context == objects);
    if (segment == 0)
        *frame = page;
    else if (segment == 1 && page < 65536)
        *frame = 0x900000 + page;
    else
        return STATUS_NOT_SUPPORTED;
    return STATUS_SUCCESS;
}

static NTSTATUS fake_reserve(void *context, ULONGLONG address, ULONGLONG bytes,
    ULONG *reservation)
{
    CHECK(context == objects && address && bytes && !(address & 0xfff) &&
          !(bytes & 0xfff));
    if (refused(OP_RESERVE))
        return STATUS_UNSUCCESSFUL;
    for (ULONG i = 0; i < MAX_OBJECTS; ++i)
        CHECK(!objects[i].handle || !objects[i].reservation ||
              address >= objects[i].address + objects[i].bytes ||
              objects[i].address >= address + bytes);
    object *o = create();
    o->reservation = TRUE;
    o->address = address;
    o->bytes = bytes;
    *reservation = o->handle;
    record(OP_RESERVE, address, bytes, o->handle);
    return STATUS_SUCCESS;
}

static NTSTATUS fake_register(void *context, const ULONGLONG *frames,
    ULONG count, ULONG *memory)
{
    CHECK(context == objects && count && count <= OSVGPU_GPUVA_UNIT_PAGES);
    if (refused(OP_REGISTER))
        return STATUS_UNSUCCESSFUL;
    object *o = create();
    o->frames = count;
    call *c = record(OP_REGISTER, o->handle, 0, 0);
    c->count = count;
    for (ULONG i = 0; i < count; ++i) {
        CHECK(frames[i] != 0);
        o->frame[i] = c->frame[i] = frames[i];
    }
    *memory = o->handle;
    return STATUS_SUCCESS;
}

static NTSTATUS fake_map(void *context, ULONG reservation, ULONG memory,
    ULONGLONG address, ULONGLONG bytes)
{
    object *r = find(reservation), *m = find(memory);
    CHECK(context == objects && r && r->reservation && m && !m->reservation);
    CHECK(!m->mapped && bytes == m->frames * 0x1000ull);
    CHECK(address >= r->address && address + bytes <= r->address + r->bytes);
    /* Never across a 64 KiB boundary. */
    CHECK((address >> 16) == ((address + bytes - 1) >> 16));
    for (ULONG i = 0; i < MAX_OBJECTS; ++i)
        CHECK(!objects[i].handle || !objects[i].mapped ||
              address >= objects[i].address + objects[i].bytes ||
              objects[i].address >= address + bytes);
    if (refused(OP_MAP))
        return STATUS_UNSUCCESSFUL;
    m->mapped = TRUE;
    m->address = address;
    m->bytes = bytes;
    m->within = reservation;
    record(OP_MAP, memory, address, bytes);
    return STATUS_SUCCESS;
}

/* Whether the model has, as a run of its own, exactly what `m` maps. */
static BOOLEAN model_has(const object *m)
{
    const ULONG first = (ULONG)((m->address - WINDOW_BASE) >> 12);
    if (first % 16 && model[first - 1])
        return FALSE;
    for (ULONG i = 0; i < m->frames; ++i)
        if (model[first + i] != m->frame[i])
            return FALSE;
    return (first + m->frames) % 16 == 0 || !model[first + m->frames];
}

static NTSTATUS fake_unmap(void *context, ULONG reservation, ULONG memory,
    ULONGLONG address)
{
    object *m = find(memory);
    CHECK(context == objects && m && m->mapped && m->within == reservation &&
          m->address == address);
    /* An update leaves a run it does not change alone. */
    if (check_model_unmaps)
        CHECK(!model_has(m));
    if (refused(OP_UNMAP))
        return STATUS_UNSUCCESSFUL;
    m->mapped = FALSE;
    record(OP_UNMAP, memory, address, reservation);
    return STATUS_SUCCESS;
}

static NTSTATUS fake_release(void *context, ULONG handle)
{
    object *o = find(handle);
    CHECK(context == objects && handle && o && !o->mapped);
    if (o->reservation)
        for (ULONG i = 0; i < MAX_OBJECTS; ++i)
            CHECK(!objects[i].handle || !objects[i].mapped ||
                  objects[i].within != handle);
    if (refused(OP_RELEASE))
        return STATUS_UNSUCCESSFUL;
    record(OP_RELEASE, handle, 0, 0);
    o->handle = 0;
    --live_objects;
    return STATUS_SUCCESS;
}

static void *fake_allocate(void *context, SIZE_T bytes)
{
    CHECK(context == objects && bytes == sizeof(osvgpu_gpuva_region));
    if (refuse_allocation)
        return NULL;
    for (ULONG i = 0; i < RTL_NUMBER_OF(pool); ++i)
        if (!pool_used[i]) {
            pool_used[i] = TRUE;
            ++allocations;
            RtlZeroMemory(&pool[i], sizeof(pool[i]));
            return &pool[i];
        }
    CHECK(!"region pool exhausted");
    return NULL;
}

static void fake_deallocate(void *context, void *memory)
{
    const ULONG i = (ULONG)((osvgpu_gpuva_region *)memory - pool);
    CHECK(context == objects && i < RTL_NUMBER_OF(pool) && pool_used[i]);
    pool_used[i] = FALSE;
    --allocations;
}

static const osvgpu_gpuva_ops fake_ops = {
    fake_resolve, fake_reserve, fake_register, fake_map, fake_unmap,
    fake_release, fake_allocate, fake_deallocate,
};

static osvgpu_gpuva_space space;

static void fresh(void)
{
    RtlZeroMemory(objects, sizeof(objects));
    RtlZeroMemory(pool_used, sizeof(pool_used));
    next_handle = live_objects = call_count = 0;
    allocations = 0;
    refuse_op = 0;
    refuse_allocation = FALSE;
    check_model_unmaps = FALSE;
    recording = TRUE;
    osvgpu_gpuva_init(&space, &fake_ops, objects);
}

static DXGK_PTE page_in(UINT segment, ULONGLONG page)
{
    DXGK_PTE pte;
    RtlZeroMemory(&pte, sizeof(pte));
    pte.Valid = 1;
    pte.Segment = segment;
    pte.PageAddress = page;
    return pte;
}

/* Entries for `frames` in system memory; 0 is an invalid entry. */
static NTSTATUS update(ULONGLONG address, const ULONGLONG *frames, ULONG count)
{
    static DXGK_PTE entries[1536];
    for (ULONG i = 0; i < count; ++i) {
        if (frames[i])
            entries[i] = page_in(0, frames[i]);
        else
            RtlZeroMemory(&entries[i], sizeof(entries[i]));
    }
    call_count = 0;
    return osvgpu_gpuva_update(&space, address, entries, count, FALSE);
}

#define EXPECT(index, kind, x, y, z) CHECK((index) < call_count && \
    calls[index].op == (kind) && calls[index].a == (ULONGLONG)(x) && \
    calls[index].b == (ULONGLONG)(y) && calls[index].c == (ULONGLONG)(z))

static void expect_register(ULONG index, ULONG handle, ULONG count,
    const ULONGLONG *frames)
{
    CHECK(index < call_count && calls[index].op == OP_REGISTER &&
          calls[index].a == handle && calls[index].count == count);
    for (ULONG i = 0; i < count; ++i)
        CHECK(calls[index].frame[i] == frames[i]);
}

/* The exact host call stream of update, change, invalidate and overlap. */
static void check_stream(void)
{
    fresh();
    const ULONGLONG four[4] = {100, 101, 102, 103};
    CHECK(update(0x200000, four, 4) == STATUS_SUCCESS);
    CHECK(call_count == 3);
    EXPECT(0, OP_RESERVE, 0x200000, 0x200000, 1);
    expect_register(1, 2, 4, four);
    EXPECT(2, OP_MAP, 2, 0x200000, 0x4000);
    CHECK(space.regions == 1 && space.runs == 1);
    CHECK(osvgpu_gpuva_is_mapped(&space, 0x200000, 0x4000));
    CHECK(osvgpu_gpuva_is_mapped(&space, 0x200ffc, 0x2000));
    CHECK(!osvgpu_gpuva_is_mapped(&space, 0x200000, 0));
    CHECK(!osvgpu_gpuva_is_mapped(&space, 0x1ff000, 0x2000));
    CHECK(!osvgpu_gpuva_is_mapped(&space, 0x203000, 0x1001));
    {
        osvgpu_gpuva_space other;
        osvgpu_gpuva_init(&other, &fake_ops, objects);
        CHECK(!osvgpu_gpuva_is_mapped(&other, 0x200000, 0x4000));
    }

    /* The same update again changes nothing. */
    CHECK(update(0x200000, four, 4) == STATUS_SUCCESS && call_count == 0);
    CHECK(update(0x201000, four + 1, 2) == STATUS_SUCCESS && call_count == 0);

    /* One page changes: its run is unmapped and mapped again. */
    const ULONGLONG moved[4] = {100, 200, 102, 103};
    CHECK(update(0x201000, moved + 1, 1) == STATUS_SUCCESS);
    CHECK(call_count == 4);
    EXPECT(0, OP_UNMAP, 2, 0x200000, 1);
    EXPECT(1, OP_RELEASE, 2, 0, 0);
    expect_register(2, 3, 4, moved);
    EXPECT(3, OP_MAP, 3, 0x200000, 0x4000);

    /* An invalidation in the middle leaves two runs. */
    const ULONGLONG none[1] = {0};
    CHECK(update(0x202000, none, 1) == STATUS_SUCCESS);
    CHECK(call_count == 6);
    EXPECT(0, OP_UNMAP, 3, 0x200000, 1);
    EXPECT(1, OP_RELEASE, 3, 0, 0);
    expect_register(2, 4, 2, moved);
    EXPECT(3, OP_MAP, 4, 0x200000, 0x2000);
    expect_register(4, 5, 1, moved + 3);
    EXPECT(5, OP_MAP, 5, 0x203000, 0x1000);
    CHECK(space.runs == 2);
    CHECK(osvgpu_gpuva_is_mapped(&space, 0x200000, 0x2000));
    CHECK(osvgpu_gpuva_is_mapped(&space, 0x203000, 0x1000));
    CHECK(!osvgpu_gpuva_is_mapped(&space, 0x202000, 0x1000));
    CHECK(!osvgpu_gpuva_is_mapped(&space, 0x200000, 0x4000));

    /* A run in another 64 KiB unit disturbs nothing. */
    CHECK(update(0x220000, four, 4) == STATUS_SUCCESS);
    CHECK(call_count == 2);
    expect_register(0, 6, 4, four);
    EXPECT(1, OP_MAP, 6, 0x220000, 0x4000);

    /* A range over a unit boundary becomes a run on each side of it. */
    const ULONGLONG across[4] = {300, 301, 302, 303};
    CHECK(update(0x23e000, across, 4) == STATUS_SUCCESS);
    CHECK(call_count == 4);
    expect_register(0, 7, 2, across);
    EXPECT(1, OP_MAP, 7, 0x23e000, 0x2000);
    expect_register(2, 8, 2, across + 2);
    EXPECT(3, OP_MAP, 8, 0x240000, 0x2000);

    /* An overlapping update: it keeps the run it repeats (0x240000), and
     * changes the one it overlaps in part. */
    const ULONGLONG overlap[3] = {999, 302, 303};
    CHECK(update(0x23f000, overlap, 3) == STATUS_SUCCESS);
    CHECK(call_count == 4);
    EXPECT(0, OP_UNMAP, 7, 0x23e000, 1);
    EXPECT(1, OP_RELEASE, 7, 0, 0);
    {
        const ULONGLONG grown[2] = {300, 999};
        expect_register(2, 9, 2, grown);
    }
    EXPECT(3, OP_MAP, 9, 0x23e000, 0x2000);

    /* A repeated invalid entry over the whole span unmaps every run in
     * address order, then releases the reservation. */
    DXGK_PTE invalid;
    RtlZeroMemory(&invalid, sizeof(invalid));
    call_count = 0;
    CHECK(osvgpu_gpuva_update(&space, 0x200000, &invalid, 512, TRUE) ==
          STATUS_SUCCESS);
    CHECK(call_count == 11);
    {
        const ULONG memory[5] = {4, 5, 6, 9, 8};
        const ULONGLONG at[5] = {0x200000, 0x203000, 0x220000, 0x23e000,
                                 0x240000};
        for (ULONG i = 0; i < 5; ++i) {
            EXPECT(2 * i, OP_UNMAP, memory[i], at[i], 1);
            EXPECT(2 * i + 1, OP_RELEASE, memory[i], 0, 0);
        }
    }
    EXPECT(10, OP_RELEASE, 1, 0, 0);
    CHECK(!space.regions && !space.runs && !live_objects && !allocations);
    CHECK(space.maps == 8 && space.unmaps == 8);
    /* Invalidating what was never mapped asks the host for nothing. */
    call_count = 0;
    CHECK(osvgpu_gpuva_update(&space, 0x200000, &invalid, 512, TRUE) ==
          STATUS_SUCCESS && !call_count && !allocations);
}

static void check_spans(void)
{
    /* Two leaf tables' spans have a reservation each. */
    fresh();
    const ULONGLONG two[2] = {10, 11};
    CHECK(update(0x5ff000, two, 2) == STATUS_SUCCESS);
    CHECK(call_count == 6 && space.regions == 2);
    EXPECT(0, OP_RESERVE, 0x400000, 0x200000, 1);
    EXPECT(2, OP_MAP, 2, 0x5ff000, 0x1000);
    EXPECT(3, OP_RESERVE, 0x600000, 0x200000, 3);
    EXPECT(5, OP_MAP, 4, 0x600000, 0x1000);
    CHECK(osvgpu_gpuva_destroy(&space) == STATUS_SUCCESS);
    CHECK(!live_objects && !allocations && !space.regions);

    /* The first span's reservation starts at 64 KiB, and nothing may be
     * mapped below it. */
    fresh();
    CHECK(update(0x10000, two, 2) == STATUS_SUCCESS);
    EXPECT(0, OP_RESERVE, 0x10000, 0x1f0000, 1);
    CHECK(osvgpu_gpuva_destroy(&space) == STATUS_SUCCESS && !live_objects);
    fresh();
    const ULONGLONG none[2] = {0, 0};
    CHECK(update(0, none, 2) == STATUS_SUCCESS && !call_count);
    CHECK(update(0xf000, two, 1) == STATUS_INVALID_PARAMETER && !call_count &&
          space.failure == STATUS_INVALID_PARAMETER && !allocations);

    /* Spans that share a bucket stay apart. */
    fresh();
    const ULONGLONG far_apart =
        0x400000 + (ULONGLONG)OSVGPU_GPUVA_BUCKETS * 0x200000;
    CHECK(update(0x400000, two, 2) == STATUS_SUCCESS);
    CHECK(update(far_apart, two, 2) == STATUS_SUCCESS && space.regions == 2);
    CHECK(update(0x400000, none, 2) == STATUS_SUCCESS && space.regions == 1);
    CHECK(update(far_apart, two, 2) == STATUS_SUCCESS && !call_count);
    CHECK(osvgpu_gpuva_destroy(&space) == STATUS_SUCCESS);
    CHECK(!live_objects && !allocations);
}

static void check_entries(void)
{
    /* The aperture is resolved to its frames; a zero-page entry stays
     * unmapped; read-only maps as any other. */
    fresh();
    DXGK_PTE entries[3] = {page_in(1, 7), page_in(0, 5), page_in(1, 8)};
    entries[1].Zero = 1;
    entries[2].ReadOnly = 1;
    CHECK(osvgpu_gpuva_update(&space, 0x200000, entries, 3, FALSE) ==
          STATUS_SUCCESS);
    CHECK(call_count == 5);
    CHECK(calls[1].op == OP_REGISTER && calls[1].count == 1 &&
          calls[1].frame[0] == 0x900007);
    CHECK(calls[3].op == OP_REGISTER && calls[3].count == 1 &&
          calls[3].frame[0] == 0x900008);
    CHECK(osvgpu_gpuva_destroy(&space) == STATUS_SUCCESS && !live_objects);

    for (int bad = 0; bad < 5; ++bad) {
        fresh();
        DXGK_PTE pte = page_in(0, 5);
        if (bad == 0) pte.LargePage = 1;
        if (bad == 1) pte.PageTablePageSize = 1;
        if (bad == 2) pte.PhysicalAdapterIndex = 1;
        if (bad == 3) pte.Segment = 5;
        if (bad == 4) pte.PageAddress = 0; /* no frame */
        const NTSTATUS status = osvgpu_gpuva_update(&space, 0x200000, &pte, 1,
                                                    FALSE);
        CHECK(!NT_SUCCESS(status) && space.failure == status && !call_count &&
              !allocations);
    }
    const DXGK_PTE one = page_in(0, 5);
    for (int bad = 0; bad < 4; ++bad) {
        fresh();
        const ULONGLONG address = bad == 0 ? 0x200800 :
            bad == 1 ? OSVGPU_GPUVA_LIMIT :
            bad == 2 ? OSVGPU_GPUVA_LIMIT - 0x1000 : 0x200000;
        CHECK(osvgpu_gpuva_update(&space, address, bad == 3 ? NULL : &one,
                  bad == 2 ? 2 : 1, TRUE) == STATUS_INVALID_PARAMETER &&
              !call_count);
    }
    fresh();
    CHECK(osvgpu_gpuva_update(&space, OSVGPU_GPUVA_LIMIT - 0x1000, &one, 1,
                              FALSE) == STATUS_SUCCESS);
    CHECK(osvgpu_gpuva_destroy(&space) == STATUS_SUCCESS && !live_objects);
}

/* After any refusal the space refuses further updates without a host call, and
 * its record still matches the host. */
static void check_refusals(void)
{
    const ULONGLONG four[4] = {100, 101, 102, 103};
    const ULONGLONG moved[4] = {100, 200, 102, 103};

    for (int op = OP_RESERVE; op <= OP_MAP; ++op) {
        fresh();
        refuse_op = op;
        CHECK(update(0x200000, four, 4) == STATUS_UNSUCCESSFUL);
        CHECK(space.failure == STATUS_UNSUCCESSFUL && !space.runs);
        CHECK(update(0x200000, four, 4) == STATUS_UNSUCCESSFUL && !call_count);
        CHECK(osvgpu_gpuva_destroy(&space) == STATUS_SUCCESS);
        CHECK(!live_objects && !allocations);
    }

    /* A refused map after another run was mapped: destroy unmaps that one. */
    fresh();
    const ULONGLONG gap[3] = {100, 0, 102};
    refuse_op = OP_MAP;
    refuse_after = 1;
    CHECK(update(0x200000, gap, 3) == STATUS_UNSUCCESSFUL && space.runs == 1);
    call_count = 0;
    CHECK(osvgpu_gpuva_destroy(&space) == STATUS_SUCCESS && call_count == 3);
    CHECK(calls[0].op == OP_UNMAP && calls[1].op == OP_RELEASE &&
          calls[2].op == OP_RELEASE && !live_objects && !allocations);

    /* A refused unmap keeps the run recorded: destroy tries it once more, and
     * stops at a second refusal, leaving the host what it holds. */
    fresh();
    CHECK(update(0x200000, four, 4) == STATUS_SUCCESS);
    refuse_op = OP_UNMAP;
    CHECK(update(0x200000, moved, 4) == STATUS_UNSUCCESSFUL && !call_count &&
          space.runs == 1);
    refuse_op = OP_UNMAP;
    CHECK(osvgpu_gpuva_destroy(&space) == STATUS_UNSUCCESSFUL);
    CHECK(!call_count && live_objects == 2 && !allocations && !space.regions);
    /* The run is still mapped and no longer recorded, so a later destroy
     * calls nothing and does not report success (card #247). */
    CHECK(osvgpu_gpuva_destroy(&space) == STATUS_UNSUCCESSFUL && !call_count &&
          live_objects == 2);

    /* A refused free after an unmap: the run is gone from the record. */
    fresh();
    CHECK(update(0x200000, four, 4) == STATUS_SUCCESS);
    refuse_op = OP_RELEASE;
    CHECK(update(0x200000, moved, 4) == STATUS_UNSUCCESSFUL && !space.runs);
    CHECK(osvgpu_gpuva_destroy(&space) == STATUS_SUCCESS);
    CHECK(live_objects == 1 && !allocations); /* the object it would not free */

    fresh();
    refuse_allocation = TRUE;
    CHECK(update(0x200000, four, 4) == STATUS_INSUFFICIENT_RESOURCES &&
          !call_count && !live_objects);

    /* Discarding makes no host call. */
    fresh();
    CHECK(update(0x200000, four, 4) == STATUS_SUCCESS);
    call_count = 0;
    osvgpu_gpuva_discard(&space);
    CHECK(!call_count && !allocations && !space.regions && !space.runs &&
          live_objects == 2);
}

static ULONG random_state = 12345;
static ULONG random_below(ULONG limit)
{
    random_state = random_state * 1103515245u + 12345u;
    return (random_state >> 8) % limit;
}

/* What the host translates each page of the window to equals what the entries
 * said, after every update. */
static void check_translation(void)
{
    static ULONGLONG host[WINDOW_PAGES];
    ULONG mapped = 0;
    RtlZeroMemory(host, sizeof(host));
    for (ULONG i = 0; i < MAX_OBJECTS; ++i) {
        const object *o = &objects[i];
        if (!o->handle || !o->mapped)
            continue;
        ++mapped;
        for (ULONG page = 0; page < o->frames; ++page)
            host[((o->address - WINDOW_BASE) >> 12) + page] = o->frame[page];
    }
    CHECK(mapped == space.runs);
    ULONG runs = 0;
    for (ULONG page = 0; page < WINDOW_PAGES; ++page) {
        CHECK(host[page] == model[page]);
        if (model[page] && (page % 16 == 0 || !model[page - 1]))
            ++runs;
    }
    /* One mapping for each run of valid pages inside a 64 KiB unit. */
    CHECK(runs == space.runs);
}

static void check_random(void)
{
    static ULONGLONG frames[1536];
    fresh();
    RtlZeroMemory(model, sizeof(model));
    recording = FALSE;
    check_model_unmaps = TRUE;
    for (ULONG round = 0; round < 6000; ++round) {
        const ULONG start = random_below(WINDOW_PAGES);
        ULONG count = 1 + random_below(random_below(8) ? 48 : 700);
        if (count > WINDOW_PAGES - start)
            count = WINDOW_PAGES - start;
        const ULONG kind = random_below(4);
        for (ULONG i = 0; i < count; ++i) {
            if (kind == 0)
                frames[i] = 0;                       /* invalidate */
            else if (kind == 1)
                frames[i] = model[start + i];        /* rewrite as it is */
            else if (kind == 2)
                frames[i] = 1 + (start + i) % 3;     /* often unchanged */
            else
                frames[i] = random_below(5) ? 1 + random_below(1000) : 0;
        }
        for (ULONG i = 0; i < count; ++i)
            model[start + i] = frames[i];
        CHECK(update(WINDOW_BASE + start * 0x1000ull, frames, count) ==
              STATUS_SUCCESS);
        check_translation();
    }
    CHECK(space.maps > 1000 && space.unmaps > 1000);
    check_model_unmaps = FALSE;
    CHECK(osvgpu_gpuva_destroy(&space) == STATUS_SUCCESS);
    CHECK(!live_objects && !allocations && space.maps == space.unmaps);
}

void mainCRTStartup(void)
{
    check_stream();
    puts("GPU VA mapping layer: update, change, invalidate and overlap call streams passed");
    check_spans();
    check_entries();
    check_refusals();
    puts("GPU VA mapping layer: spans, entry kinds, bad arguments and host refusals passed");
    check_random();
    puts("GPU VA mapping layer: 6000 random updates match the entries after each one");
    ExitProcess(0);
}
