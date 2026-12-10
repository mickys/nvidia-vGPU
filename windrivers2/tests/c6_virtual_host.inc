/* SPDX-License-Identifier: MIT */
/* A stand-in host for the virtual submission cases of the C6 replay (built with
 * OSVGPU_INTERNAL_GPUMMU). It keeps the objects and address-space mappings that
 * the driver's real RPC messages make, and it holds the driver to the host's
 * rules: a reservation lies in an address space, a mapping lies in a
 * reservation, or at or above the space's base through its virtual memory
 * object (and then in no reservation), and overlaps no other; unmap takes a
 * mapping's start, and
 * nothing is freed while something else uses it (a page's own alias aside). test_wddm_virtual_cases.inc
 * runs a stand-in GPU on it. */

enum { HOST_NONE, HOST_VAS, HOST_RANGE, HOST_VIRTUAL, HOST_MEMORY, HOST_TSG, HOST_SHARE,
       HOST_CHANNEL, HOST_CLASS, HOST_ROOT };
#define HOST_OBJECTS 192u
#define HOST_MAPS 128u
#ifdef OSVGPU_TEST_ALLOC_SCOPE
#define HOST_PAGES 80u
#else
#define HOST_PAGES 40u /* 8 channels of a CUDA context (#603) */
#endif
#if defined(OSVGPU_TEST_NVUMD_4G) || defined(OSVGPU_TEST_CHURN)
#define HOST_RAM_PAGES 256u
#else
#define HOST_RAM_PAGES 16u
#endif
/* Frames of the driver's own pages, and of the pages VidMm names. */
#define HOST_PAGE_FRAME 0x700u
#define HOST_RAM_FRAME 0x500u

static BOOLEAN virtual_host;
static DECLSPEC_ALIGN(4096) UCHAR host_message[PAGE_SIZE];
static DECLSPEC_ALIGN(4096) UCHAR host_pages[HOST_PAGES][PAGE_SIZE];
static BOOLEAN host_page_used[HOST_PAGES];
static DECLSPEC_ALIGN(4096) UCHAR host_ram[HOST_RAM_PAGES][PAGE_SIZE];
static struct {
    ULONG kind, handle, parent;
    ULONG vas;                    /* RANGE, VIRTUAL, TSG, SHARE */
    ULONG hclass;                 /* CLASS */
    ULONGLONG base, bytes;        /* VIRTUAL; base: VAS, RANGE */
    ULONGLONG frame[HOST_RAM_PAGES];          /* MEMORY */
    ULONGLONG gpfifo_va;          /* CHANNEL */
    ULONG userd, token;           /* CHANNEL */
    ULONG channel;                /* CLASS */
} host_objects[HOST_OBJECTS];
static struct { ULONG live, dma, memory; ULONGLONG at, bytes; }
    host_maps[HOST_MAPS];
static ULONGLONG host_next_va;
static ULONG host_next_token, host_calls, host_refuse_function;
/* Calls of host_refuse_function let through before the refused one. */
static ULONG host_refuse_skip;
/* Card #175's probe cases (test_wddm_virtual_probe_cases.inc) let this host
 * answer an overlap instead of failing the test on it, in one of the ways a
 * real host might. Every other case leaves host_overlap_rules FALSE. */
static BOOLEAN host_overlap_rules;
enum {
    HOST_TAKE_RESERVE_OVERLAP = 0x1, /* a fixed reservation over a mapping */
    HOST_TAKE_MAP_OVERLAP = 0x2,     /* a fixed map over a mapping or a
                                        reservation */
    HOST_PLACE_BLIND = 0x4,          /* placement ignores mappings */
};
static ULONG host_overlap_takes;
/* Fixed reservations and fixed maps starting below this are refused,
 * whatever is there (as card #182 saw below 1 MiB). */
static ULONGLONG host_refuse_fixed_below;
/* The free of the reservation at this address is refused. */
static ULONGLONG host_refuse_free_va;

/* While set, every ALLOC_OBJECT of this class is refused (card #264). */
static ULONG host_refuse_class;
/* Card #606: the copy-engine instance on the GR runlist, the one copy object
 * a channel can take (RM refuses any other: 535 kfifoRunlistSetId);
 * HOST_NO_GRCE refuses them all. And the copy objects asked for. */
#define HOST_NO_GRCE 0xffffffffu
static ULONG host_grce_instance, host_ce_asks;
/* Every message in order, for checking the order of a teardown. */
static struct { ULONG function, handle; } host_log[2048];

static ULONG host_find(ULONG handle)
{
    for (ULONG i = 0; i < HOST_OBJECTS; ++i)
        if (host_objects[i].kind != HOST_NONE &&
            host_objects[i].handle == handle)
            return i;
    return HOST_OBJECTS;
}

static ULONG host_expect(ULONG handle, ULONG kind)
{
    const ULONG i = host_find(handle);
    CHECK(i < HOST_OBJECTS && host_objects[i].kind == kind);
    return i;
}

static ULONG host_add(ULONG kind, ULONG handle, ULONG parent)
{
    CHECK(handle != 0 && host_find(handle) == HOST_OBJECTS);
    for (ULONG i = 0; i < HOST_OBJECTS; ++i)
        if (host_objects[i].kind == HOST_NONE) {
            memset(&host_objects[i], 0, sizeof(host_objects[i]));
            host_objects[i].kind = kind;
            host_objects[i].handle = handle;
            host_objects[i].parent = parent;
            return i;
        }
    CHECK(FALSE);
    return 0;
}

static ULONG host_count(ULONG kind)
{
    ULONG n = 0;
    for (ULONG i = 0; i < HOST_OBJECTS; ++i)
        n += host_objects[i].kind == kind;
    return n;
}

/* The object a mapping is made through: a reservation, or a space's virtual
 * memory object. */
static ULONG host_dma(ULONG handle)
{
    const ULONG i = host_find(handle);
    CHECK(i < HOST_OBJECTS && (host_objects[i].kind == HOST_VIRTUAL ||
                               host_objects[i].kind == HOST_RANGE));
    return i;
}

static ULONG host_maps_in(ULONG vas)
{
    ULONG n = 0;
    for (ULONG i = 0; i < HOST_MAPS; ++i)
        if (host_maps[i].live &&
            host_objects[host_dma(host_maps[i].dma)].vas == vas)
            ++n;
    return n;
}

static BOOLEAN host_in_use(ULONG handle)
{
    for (ULONG i = 0; i < HOST_MAPS; ++i)
        if (host_maps[i].live &&
            (host_maps[i].dma == handle || host_maps[i].memory == handle))
            return TRUE;
    for (ULONG i = 0; i < HOST_OBJECTS; ++i)
        if (host_objects[i].kind != HOST_NONE &&
            (host_objects[i].parent == handle ||
             host_objects[i].vas == handle))
            return TRUE;
    return FALSE;
}

/* A refusal with the host's result code, as the real host replies. */
static NTSTATUS host_refuse(UCHAR *message, ULONG result)
{
    memcpy(message + 16, &result, sizeof(result));
    return STATUS_UNSUCCESSFUL;
}

/* Whether [at, at + bytes) in `vas` meets a mapping or a reservation. */
static BOOLEAN host_occupied(ULONG vas, ULONGLONG at, ULONGLONG bytes,
    ULONG except)
{
    for (ULONG m = 0; m < HOST_MAPS; ++m) {
        if (!host_maps[m].live)
            continue;
        const ULONG r = host_find(host_maps[m].dma);
        if (r < HOST_OBJECTS && host_objects[r].vas == vas &&
            at < host_maps[m].at + host_maps[m].bytes &&
            host_maps[m].at < at + bytes)
            return TRUE;
    }
    for (ULONG o = 0; o < HOST_OBJECTS; ++o)
        if (o != except && host_objects[o].kind == HOST_VIRTUAL &&
            host_objects[o].vas == vas &&
            at < host_objects[o].base + host_objects[o].bytes &&
            host_objects[o].base < at + bytes)
            return TRUE;
    return FALSE;
}
/* The CPU address of a byte at `va` in address space `vas`, or NULL where
 * the GPU would fault. */
static PUCHAR host_translate(ULONG vas, ULONGLONG va)
{
    for (ULONG i = 0; i < HOST_MAPS; ++i) {
        if (!host_maps[i].live || va < host_maps[i].at ||
            va - host_maps[i].at >= host_maps[i].bytes)
            continue;
        if (host_objects[host_dma(host_maps[i].dma)].vas != vas)
            continue;
        const ULONG memory = host_expect(host_maps[i].memory, HOST_MEMORY);
        const ULONGLONG offset = va - host_maps[i].at;
        const ULONGLONG frame = host_objects[memory].frame[offset / PAGE_SIZE];
        if (frame >= HOST_PAGE_FRAME && frame - HOST_PAGE_FRAME < HOST_PAGES)
            return host_pages[frame - HOST_PAGE_FRAME] + offset % PAGE_SIZE;
        CHECK(frame >= HOST_RAM_FRAME &&
              frame - HOST_RAM_FRAME < HOST_RAM_PAGES);
        return host_ram[frame - HOST_RAM_FRAME] + offset % PAGE_SIZE;
    }
    return NULL;
}

static PVOID host_alloc_page(void)
{
    for (ULONG i = 0; i < HOST_PAGES; ++i)
        if (!host_page_used[i]) {
            host_page_used[i] = TRUE;
            memset(host_pages[i], 0, PAGE_SIZE);
            return host_pages[i];
        }
    return NULL;
}

static void host_free_page(PVOID page)
{
    const ULONG i = (ULONG)(((PUCHAR)page - host_pages[0]) / PAGE_SIZE);
    CHECK(i < HOST_PAGES && page == host_pages[i] && host_page_used[i]);
    /* The host released its object over the page first. */
    for (ULONG o = 0; o < HOST_OBJECTS; ++o)
        CHECK(host_objects[o].kind != HOST_MEMORY ||
              host_objects[o].frame[0] != HOST_PAGE_FRAME + i);
    host_page_used[i] = FALSE;
}

static ULONG host_u32(const UCHAR *p)
{
    ULONG value;
    memcpy(&value, p, sizeof(value));
    return value;
}

static ULONGLONG host_u64(const UCHAR *p)
{
    ULONGLONG value;
    memcpy(&value, p, sizeof(value));
    return value;
}

static NTSTATUS host_exchange(osvgpu_wddm_adapter *a, ULONG function,
    ULONG length, ULONG sequence)
{
    UCHAR *message = a->message_page;
    UCHAR *p = message + OSVGPU_RPC_HEADER_BYTES;

    CHECK(message == host_message && !locks && length &&
          host_u32(message + 24) == sequence &&
          host_u32(message + 12) == function);
    if (a->rpc_poisoned)
        return STATUS_DEVICE_NOT_READY;
    CHECK(host_calls < RTL_NUMBER_OF(host_log));
    host_log[host_calls].function = function;
    host_log[host_calls].handle = host_u32(p + (function ==
        OSVGPU_FN_ALLOC_VIRTMEM ? 0x0c : function ==
        OSVGPU_FN_MAP_MEMORY_DMA || function == OSVGPU_FN_UNMAP_MEMORY_DMA ?
        0x0c : 0x08));
    ++host_calls;
    if (host_refuse_function == function && host_refuse_skip != 0) {
        --host_refuse_skip;
    } else if (host_refuse_function == function) {
        host_refuse_function = 0;
        return STATUS_UNSUCCESSFUL;
    }
    if (function == OSVGPU_FN_ALLOC_OBJECT && host_refuse_class &&
        host_u32(p + 12) == host_refuse_class)
        return STATUS_UNSUCCESSFUL;
    if (function == OSVGPU_FN_ALLOC_OBJECT &&
        host_u32(p + 12) == OSVGPU_AMPERE_DMA_COPY_B) {
        /* NVB0B5_ALLOCATION_PARAMETERS, version 0: the instance. */
        CHECK(host_u32(p + 0x10) == OSVGPU_CE_COPY_PARAM_LEN &&
              host_u32(p + 0x18) == 0 && host_u32(p + 0x1c) < 10u);
        ++host_ce_asks;
        if (host_u32(p + 0x1c) != host_grce_instance)
            return STATUS_UNSUCCESSFUL;
    }
    switch (function) {
    case OSVGPU_FN_ALLOC_ROOT: {
        const ULONG client = host_u32(p);
        CHECK(length == OSVGPU_ALLOC_ROOT_MESSAGE && client &&
              client != 0xc1d00001u && !memcmp(p + 8, "nvml", sizeof("nvml")));
        host_add(HOST_ROOT, client, 0);
        host_log[host_calls - 1].handle = client;
        break;
    }
    case OSVGPU_FN_ALLOC_OBJECT: {
        const ULONG parent = host_u32(p + 4), handle = host_u32(p + 8);
        const ULONG hclass = host_u32(p + 12);
        if (hclass == OSVGPU_FERMI_VASPACE_A) {
            const ULONG i = host_add(HOST_VAS, handle, 0);
            host_objects[i].base = host_u64(p + 0x30);
        } else if (hclass == OSVGPU_NV01_MEMORY_VIRTUAL) {
            const ULONG vas = host_u32(p + 0x28);
            const ULONG space = host_expect(vas, HOST_VAS);
            CHECK(host_u32(p + 0x10) == OSVGPU_MEMORY_VIRTUAL_PARAM_LEN &&
                  !host_u64(p + 0x18) && !host_u64(p + 0x20));
            const ULONG i = host_add(HOST_RANGE, handle, 0);
            host_objects[i].vas = vas;
            host_objects[i].base = host_objects[space].base;
        } else if (hclass == OSVGPU_KEPLER_CHANNEL_GROUP_A) {
            const ULONG i = host_add(HOST_TSG, handle, 0);
            host_objects[i].vas = host_u32(p + 0x1c);
            (void)host_expect(host_objects[i].vas, HOST_VAS);
        } else if (hclass == OSVGPU_FERMI_CONTEXT_SHARE_A) {
            const ULONG tsg = host_expect(parent, HOST_TSG);
            const ULONG i = host_add(HOST_SHARE, handle, parent);
            host_objects[i].vas = host_u32(p + 0x18);
            CHECK(host_objects[i].vas == host_objects[tsg].vas);
        } else {
            (void)host_expect(parent, HOST_CHANNEL);
            /* FERMI_TWOD_A takes no parameters (card #264). */
            CHECK(hclass != OSVGPU_TWOD_CLASS || host_u32(p + 0x10) == 0);
            const ULONG i = host_add(HOST_CLASS, handle, 0);
            host_objects[i].hclass = hclass;
            /* A channel's classes go with it. */
            host_objects[i].channel = parent;
        }
        break;
    }
    case OSVGPU_FN_ALLOC_MEMORY: {
        const ULONG handle = host_u32(p + 8);
        const ULONGLONG bytes = host_u64(p + 0x20);
        const ULONG i = host_add(HOST_MEMORY, handle, 0);
#ifdef OSVGPU_TEST_ALLOC_SCOPE
        if (bytes == (64ull << 20)) {
            CHECK(host_u32(p + 0x28) == 16384 && host_u32(p + 0x30) == (32u << 16 | 1));
            break; /* residency only; the submit fetches from its existing command mapping */
        }
#endif
        CHECK(bytes && bytes % PAGE_SIZE == 0 && bytes / PAGE_SIZE <= RTL_NUMBER_OF(host_objects[i].frame));
        /* The mapping layer's objects list their frames after the message;
         * a channel's page names its one frame in it. */
        if ((handle & 0xffff0000u) == 0xc1d30000u) {
            for (ULONG f = 0; f < bytes / PAGE_SIZE; ++f)
                host_objects[i].frame[f] = host_u64(message +
                    OSVGPU_ALLOC_MEMORY_MESSAGE + f * sizeof(ULONGLONG));
        } else {
            CHECK(bytes == PAGE_SIZE);
            host_objects[i].frame[0] = host_u64(p + 0x38);
        }
        break;
    }
    case OSVGPU_FN_ALLOC_VIRTMEM: {
        const ULONG vas = host_u32(p + 8), handle = host_u32(p + 0x0c);
        const ULONGLONG bytes = host_u64(p + 0x30);
        ULONGLONG base = host_u64(p + 0x40);
        (void)host_expect(vas, HOST_VAS);
        if (host_overlap_rules) {
            if (base != 0 && base < host_refuse_fixed_below)
                return host_refuse(message, 0x1a);
            if (base != 0 && host_occupied(vas, base, bytes, HOST_OBJECTS) &&
                !(host_overlap_takes & HOST_TAKE_RESERVE_OVERLAP))
                return host_refuse(message, 0x1a);
            if (base == 0 && !(host_overlap_takes & HOST_PLACE_BLIND))
                while (host_occupied(vas, host_next_va, bytes, HOST_OBJECTS))
                    host_next_va += PAGE_SIZE;
            if (base == 0) {
                base = host_next_va;
                host_next_va += PAGE_SIZE;
                memcpy(p + 0x40, &base, sizeof(base));
            }
            const ULONG i = host_add(HOST_VIRTUAL, handle, 0);
            host_objects[i].vas = vas;
            host_objects[i].base = base;
            host_objects[i].bytes = bytes;
            break;
        }
        const ULONG i = host_add(HOST_VIRTUAL, handle, 0);
        if (base == 0) {
            /* The host's own choice. */
            base = host_next_va;
            host_next_va += PAGE_SIZE;
            memcpy(p + 0x40, &base, sizeof(base));
        }
        for (ULONG m = 0; m < HOST_MAPS; ++m)
            if (host_maps[m].live &&
                host_objects[host_dma(host_maps[m].dma)].kind == HOST_RANGE &&
                host_objects[host_dma(host_maps[m].dma)].vas == vas)
                CHECK(base >= host_maps[m].at + host_maps[m].bytes ||
                      host_maps[m].at >= base + bytes);
        for (ULONG o = 0; o < HOST_OBJECTS; ++o)
            CHECK(o == i || host_objects[o].kind != HOST_VIRTUAL ||
                  host_objects[o].vas != vas ||
                  base >= host_objects[o].base + host_objects[o].bytes ||
                  host_objects[o].base >= base + bytes);
        host_objects[i].vas = vas;
        host_objects[i].base = base;
        host_objects[i].bytes = bytes;
        break;
    }
    case OSVGPU_FN_MAP_MEMORY_DMA: {
        const ULONG dma = host_u32(p + 8), memory = host_u32(p + 0x0c);
        const ULONGLONG bytes = host_u64(p + 0x18), at = host_u64(p + 0x28);
        const ULONG r = host_dma(dma);
        (void)host_expect(memory, HOST_MEMORY);
        if (host_overlap_rules && host_objects[r].kind == HOST_RANGE) {
            if (at < host_refuse_fixed_below)
                return host_refuse(message, 0x1f);
            if (host_occupied(host_objects[r].vas, at, bytes, HOST_OBJECTS) &&
                !(host_overlap_takes & HOST_TAKE_MAP_OVERLAP))
                return host_refuse(message, 0x51);
        }
        CHECK(at >= host_objects[r].base);
        /* A space made without a base takes no mapping below 1 MiB (card
         * #182's trials on the real host). */
        const ULONG space = host_expect(host_objects[r].vas, HOST_VAS);
        CHECK(at >= (host_objects[space].base ? host_objects[space].base : 0x100000u));
        if (host_objects[r].kind == HOST_VIRTUAL) {
            CHECK(at + bytes <= host_objects[r].base + host_objects[r].bytes);
        } else if (host_overlap_rules) {
            goto map;
        } else {
            for (ULONG o = 0; o < HOST_OBJECTS; ++o)
                CHECK(host_objects[o].kind != HOST_VIRTUAL ||
                      host_objects[o].vas != host_objects[r].vas ||
                      at >= host_objects[o].base + host_objects[o].bytes ||
                      host_objects[o].base >= at + bytes);
        }
        for (ULONG b = 0; b < bytes; b += PAGE_SIZE)
            CHECK(host_translate(host_objects[r].vas, at + b) == NULL);
    map:;
        ULONG i = 0;
        while (i < HOST_MAPS && host_maps[i].live)
            ++i;
        CHECK(i < HOST_MAPS);
        host_maps[i].live = 1;
        host_maps[i].dma = dma;
        host_maps[i].memory = memory;
        host_maps[i].at = at;
        host_maps[i].bytes = bytes;
        break;
    }
    case OSVGPU_FN_UNMAP_MEMORY_DMA: {
        const ULONG dma = host_u32(p + 8), memory = host_u32(p + 0x0c);
        const ULONGLONG at = host_u64(p + 0x18);
        ULONG i = 0;
        while (i < HOST_MAPS && !(host_maps[i].live && host_maps[i].dma == dma &&
               host_maps[i].memory == memory && host_maps[i].at == at))
            ++i;
        CHECK(i < HOST_MAPS);
        host_maps[i].live = 0;
        break;
    }
    case OSVGPU_FN_ALLOC_CHANNEL_DMA: {
        const ULONG tsg = host_u32(p + 4), handle = host_u32(p + 8);
        const ULONG t = host_expect(tsg, HOST_TSG);
        const ULONG i = host_add(HOST_CHANNEL, handle, tsg);
        host_objects[i].gpfifo_va = host_u64(p + 0x20);
        host_objects[i].userd = host_u32(p + 0x38);
        (void)host_expect(host_objects[i].userd, HOST_MEMORY);
        CHECK(host_translate(host_objects[t].vas, host_objects[i].gpfifo_va));
        break;
    }
    case OSVGPU_FN_CTRL_GPFIFO_SCHEDULE:
        (void)host_expect(host_u32(p + 4), HOST_CHANNEL);
        break;
    case OSVGPU_FN_CTRL_GET_WORK_SUBMIT_TOKEN: {
        const ULONG i = host_expect(host_u32(p + 4), HOST_CHANNEL);
        const ULONG token = ++host_next_token;
        host_objects[i].token = token;
        memcpy(message + 0x28, &token, sizeof(token));
        break;
    }
    case OSVGPU_FN_FREE: {
        const ULONG handle = host_u32(p + 8);
        const ULONG i = host_find(handle);
        CHECK(i < HOST_OBJECTS);
        if (host_objects[i].kind == HOST_ROOT)
            CHECK(host_u32(p) == handle && host_u32(p + 4) == 0);
        host_log[host_calls - 1].handle = handle;
        if (host_overlap_rules && host_objects[i].kind == HOST_VIRTUAL &&
            host_refuse_free_va != 0 &&
            host_objects[i].base == host_refuse_free_va)
            return host_refuse(message, 0x1f);
        /* Memory still mapped through a reservation stays. */
        if (host_overlap_rules && host_objects[i].kind == HOST_MEMORY &&
            host_in_use(handle))
            return host_refuse(message, 0x1f);
        if (host_objects[i].kind == HOST_CHANNEL) {
            for (ULONG c = 0; c < HOST_OBJECTS; ++c)
                if (host_objects[c].kind == HOST_CLASS &&
                    host_objects[c].channel == handle)
                    host_objects[c].kind = HOST_NONE;
        } else {
            /* The alias of a channel's own page takes its mapping with it,
             * as the compute channel's teardown relies on. A reservation of
             * the mapping layer must be empty. */
            if (host_objects[i].kind == HOST_VIRTUAL &&
                ((handle & 0xffff0000u) != 0xc1d90000u ||
                 host_objects[i].vas == OSVGPU_VAS_H_OBJECT))
                for (ULONG m = 0; m < HOST_MAPS; ++m)
                    if (host_maps[m].live && host_maps[m].dma == handle)
                        host_maps[m].live = 0;
            CHECK(!host_in_use(handle));
        }
        host_objects[i].kind = HOST_NONE;
        break;
    }
    default:
        CHECK(FALSE);
    }
    return STATUS_SUCCESS;
}

static void host_reset(void)
{
    memset(host_objects, 0, sizeof(host_objects));
    memset(host_maps, 0, sizeof(host_maps));
    memset(host_page_used, 0, sizeof(host_page_used));
    memset(host_ram, 0, sizeof(host_ram));
    host_next_va = 0x2200000000ull;
    host_next_token = 0x30u;
    host_calls = 0;
    host_refuse_function = 0;
    host_refuse_skip = 0;
    host_overlap_rules = FALSE;
    host_overlap_takes = 0;
    host_refuse_fixed_below = 0;
    host_refuse_free_va = 0;
    host_refuse_class = 0;
    host_grce_instance = 0;
    host_ce_asks = 0;
}
