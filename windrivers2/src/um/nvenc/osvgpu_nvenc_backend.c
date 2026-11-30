/* Windows backend for the mickys/nvenc encoder sources: its rm.h and
 * channel.h interfaces implemented on the OSVGPU miniport's NVENC escapes.
 * The miniport owns the RM client, the NVENC0 channel and the GPU-mapped
 * buffers. Each buffer has a user-mode shadow here: changed ranges are
 * written to the miniport before a submit, and ranges the encoder may have
 * written are read back while waiting for it: all of them on every look, or,
 * once the caller has named its semaphore (osvgpu_nvenc_wait_on), only that
 * buffer until it changes, and then the others, or only those the caller named
 * (osvgpu_nvenc_read_results). */
#define WIN32_LEAN_AND_MEAN
#define WIN32_NO_STATUS
#include <windows.h>
#undef WIN32_NO_STATUS
#include <winternl.h>
#include <ntstatus.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <d3dkmthk.h>

#include "osvgpu/escape.h"
#include "osvgpu/umd_protocol.h"
#include "osvgpu_nvenc_backend.h"

#define SHADOW_CHUNK 0x10000u
#define PUSH_DWORDS OSVGPU_ESCAPE_NVENC_MAX_SUBMIT_DWORDS

typedef NTSTATUS (APIENTRY *enum_adapters_fn)(CONST D3DKMT_ENUMADAPTERS2 *);
typedef NTSTATUS (APIENTRY *open_adapter_fn)(D3DKMT_OPENADAPTERFROMLUID *);
typedef NTSTATUS (APIENTRY *close_adapter_fn)(CONST D3DKMT_CLOSEADAPTER *);
typedef NTSTATUS (APIENTRY *query_adapter_fn)(CONST D3DKMT_QUERYADAPTERINFO *);
typedef NTSTATUS (APIENTRY *escape_fn)(CONST D3DKMT_ESCAPE *);

typedef struct {
    RmMem *mem;            /* the caller's descriptor; cpu points at shadow */
    uint8_t *shadow;       /* what the caller reads and writes */
    uint8_t *synced;       /* contents last exchanged with the miniport */
    uint32_t buffer;       /* miniport buffer index */
    uint64_t skew;         /* bytes skipped at the buffer start for alignment */
    uint64_t size;
} Shadow;

static struct {
    escape_fn escape;
    close_adapter_fn close_adapter;
    D3DKMT_HANDLE adapter;
    Shadow shadows[OSVGPU_ESCAPE_NVENC_BUFFERS];
    unsigned count;
    const RmMem *wait;     /* the caller's semaphore, or NULL */
    osvgpu_nvenc_result results[OSVGPU_NVENC_MAX_RESULTS];
    unsigned result_count; /* 0: read every buffer after the semaphore */
    uint8_t seen[SHADOW_CHUNK]; /* its contents, while the rest is read */
    uint8_t *io;           /* request header plus the largest payload */
    uint32_t push[PUSH_DWORDS];
    uint32_t notifier[16];
    uint32_t last_error;
    unsigned long long escapes, written, read;
} g;

static NTSTATUS nvenc_escape(uint32_t operation, osvgpu_escape_nvenc *request, size_t data_bytes)
{
    D3DKMT_ESCAPE args;
    memset(&args, 0, sizeof args);
    request->magic = OSVGPU_ESCAPE_MAGIC;
    request->version = OSVGPU_ESCAPE_VERSION;
    request->operation = operation;
    request->status = 0;
    args.hAdapter = g.adapter;
    args.Type = D3DKMT_ESCAPE_DRIVERPRIVATE;
    args.pPrivateDriverData = request;
    args.PrivateDriverDataSize = (UINT)(sizeof *request + data_bytes);
    g.escapes++;
    return g.escape(&args);
}

static bool load_proc(HMODULE module, const char *name, void *target)
{
    FARPROC address = GetProcAddress(module, name);
    if (address == NULL)
        return false;
    memcpy(target, &address, sizeof address);
    return true;
}

int rm_open(Rm *rm)
{
    D3DKMT_ADAPTERINFO adapters[32];
    D3DKMT_ENUMADAPTERS2 enumerate = { 32, adapters };
    enum_adapters_fn enum_adapters = NULL;
    open_adapter_fn open_adapter = NULL;
    query_adapter_fn query_adapter = NULL;
    osvgpu_escape_nvenc request;
    HMODULE gdi = LoadLibraryW(L"gdi32.dll");
    const bool verbose = rm->verbose;

    memset(rm, 0, sizeof *rm);
    rm->verbose = verbose;
    memset(adapters, 0, sizeof adapters);
    if (gdi == NULL || !load_proc(gdi, "D3DKMTEnumAdapters2", &enum_adapters) ||
        !load_proc(gdi, "D3DKMTOpenAdapterFromLuid", &open_adapter) ||
        !load_proc(gdi, "D3DKMTCloseAdapter", &g.close_adapter) ||
        !load_proc(gdi, "D3DKMTQueryAdapterInfo", &query_adapter) ||
        !load_proc(gdi, "D3DKMTEscape", &g.escape)) {
        fprintf(stderr, "nvenc: D3DKMT entry points unavailable\n");
        return -1;
    }
    if (enum_adapters(&enumerate) < 0)
        return -1;
    g.adapter = 0;
    for (ULONG i = 0; i < enumerate.NumAdapters && g.adapter == 0; i++) {
        D3DKMT_OPENADAPTERFROMLUID open_args;
        D3DKMT_QUERYADAPTERINFO query;
        osvgpu_umd_adapter_info info;
        memset(&open_args, 0, sizeof open_args);
        memset(&query, 0, sizeof query);
        memset(&info, 0, sizeof info);
        open_args.AdapterLuid = adapters[i].AdapterLuid;
        if (open_adapter(&open_args) < 0)
            continue;
        query.hAdapter = open_args.hAdapter;
        query.Type = KMTQAITYPE_UMDRIVERPRIVATE;
        query.pPrivateDriverData = &info;
        query.PrivateDriverDataSize = sizeof info;
        if (query_adapter(&query) >= 0 && info.magic == OSVGPU_UMD_ADAPTER_INFO_MAGIC &&
            info.version == OSVGPU_UMD_ADAPTER_INFO_VERSION &&
            osvgpu_umd_adapter_info_check_size(&info) && info.device_id == 0x26b1u) {
            g.adapter = open_args.hAdapter;
        } else {
            D3DKMT_CLOSEADAPTER close_args = { open_args.hAdapter };
            (void)g.close_adapter(&close_args);
        }
    }
    if (g.adapter == 0) {
        fprintf(stderr, "nvenc: OSVGPU adapter not found\n");
        return -1;
    }
    memset(&request, 0, sizeof request);
    if (nvenc_escape(OSVGPU_ESCAPE_NVENC_INFO, &request, 0) < 0 || request.value == 0) {
        fprintf(stderr, "nvenc: encoder channel not ready (stage %u, class 0x%x)\n",
                request.count, request.value);
        return -1;
    }
    rm->cls[RM_CLS_NVENC] = request.value;
    rm->cls[RM_CLS_CHANNEL] = 0xc56f;
    rm->cls[RM_CLS_USERMODE] = 0xc561;
    rm->clsRead = true;
    rm->client = rm->device = rm->subdevice = 1;
    rm->nextHandle = 0x4e560000u;
    /* Drop buffers a previous session left behind. */
    memset(&request, 0, sizeof request);
    (void)nvenc_escape(OSVGPU_ESCAPE_NVENC_RESET, &request, 0);
    g.count = 0;
    g.io = malloc(sizeof(osvgpu_escape_nvenc) + OSVGPU_ESCAPE_NVENC_MAX_IO_BYTES);
    if (g.io == NULL)
        return -1;
    if (rm->verbose)
        fprintf(stderr, "nvenc: OSVGPU encoder class 0x%x ready\n", rm->cls[RM_CLS_NVENC]);
    return 0;
}

void rm_close(Rm *rm)
{
    osvgpu_escape_nvenc request;
    memset(&request, 0, sizeof request);
    if (g.adapter != 0) {
        D3DKMT_CLOSEADAPTER close_args = { g.adapter };
        (void)nvenc_escape(OSVGPU_ESCAPE_NVENC_RESET, &request, 0);
        if (rm->verbose)
            fprintf(stderr, "nvenc: %llu escapes, %llu bytes written, %llu bytes read\n",
                    g.escapes, g.written, g.read);
        (void)g.close_adapter(&close_args);
    }
    for (unsigned i = 0; i < g.count; i++) {
        free(g.shadows[i].shadow);
        free(g.shadows[i].synced);
    }
    free(g.io);
    memset(&g, 0, sizeof g);
    memset(rm, 0, sizeof *rm);
}

NvHandle rm_handle(Rm *rm) { return ++rm->nextHandle; }
NvU32 rm_class(Rm *rm, int kind) { return kind >= 0 && kind < 4 ? rm->cls[kind] : 0; }
NV_STATUS rm_va_init(Rm *rm) { rm->vaspace = 1; return NV_OK; }

/* The reference never calls these on Windows; they exist to satisfy its headers. */
NV_STATUS rm_alloc(Rm *rm, NvHandle parent, NvHandle obj, NvU32 cls, void *params)
{ (void)rm; (void)parent; (void)obj; (void)cls; (void)params; return NV_ERR_NOT_SUPPORTED; }
NV_STATUS rm_free(Rm *rm, NvHandle parent, NvHandle obj)
{ (void)rm; (void)parent; (void)obj; return NV_OK; }
NV_STATUS rm_ctrl(Rm *rm, NvHandle obj, NvU32 cmd, void *params, NvU32 size)
{ (void)rm; (void)obj; (void)cmd; (void)params; (void)size; return NV_ERR_NOT_SUPPORTED; }
NV_STATUS rm_event_open(Rm *rm, RmEvent *ev, NvU32 notifyIndex)
{ (void)rm; (void)notifyIndex; memset(ev, 0, sizeof *ev); return NV_ERR_NOT_SUPPORTED; }
int64_t rm_event_wait(RmEvent *ev, uint32_t seen, uint32_t timeout_us)
{ (void)ev; (void)seen; (void)timeout_us; return -1; }
void rm_event_close(Rm *rm, RmEvent *ev) { (void)rm; memset(ev, 0, sizeof *ev); }

NV_STATUS rm_mem_alloc(Rm *rm, RmMem *m, NvU64 size, NvU64 align, bool sysmem, bool cpuMap, bool gpuMap)
{
    osvgpu_escape_nvenc request;
    Shadow *shadow;
    const NvU64 rounded = (size + 0xfffu) & ~(NvU64)0xfffu;
    const NvU64 slack = align > 0x1000u ? align : 0;

    (void)gpuMap;
    memset(m, 0, sizeof *m);
    if (g.count == OSVGPU_ESCAPE_NVENC_BUFFERS || rounded == 0 ||
        rounded + slack > OSVGPU_ESCAPE_NVENC_MAX_BUFFER_BYTES)
        return NV_ERR_NO_MEMORY;
    memset(&request, 0, sizeof request);
    request.count = (uint32_t)(rounded + slack);
    if (nvenc_escape(OSVGPU_ESCAPE_NVENC_ALLOC, &request, 0) < 0) {
        fprintf(stderr, "nvenc: buffer of %llu bytes refused (0x%08x)\n",
                (unsigned long long)(rounded + slack), request.status);
        return NV_ERR_NO_MEMORY;
    }
    shadow = &g.shadows[g.count];
    memset(shadow, 0, sizeof *shadow);
    shadow->mem = m;
    shadow->buffer = request.buffer;
    shadow->size = rounded;
    /* Every buffer is system memory in the miniport and zero filled. */
    m->gpu = slack ? (request.offset + slack - 1) / slack * slack : request.offset;
    shadow->skew = m->gpu - request.offset;
    m->size = rounded;
    m->sysmem = sysmem;
    m->hPhys = rm_handle(rm);
    m->hVirt = rm_handle(rm);
    if (cpuMap) {
        shadow->shadow = calloc(1, (size_t)rounded);
        shadow->synced = calloc(1, (size_t)rounded);
        if (shadow->shadow == NULL || shadow->synced == NULL)
            return NV_ERR_NO_MEMORY;
        m->cpu = shadow->shadow;
    }
    g.count++;
    if (rm->verbose)
        fprintf(stderr, "nvenc: buffer %u, %llu bytes at GPU 0x%llx%s\n", shadow->buffer,
                (unsigned long long)rounded, (unsigned long long)m->gpu, cpuMap ? ", CPU shadow" : "");
    return NV_OK;
}

void rm_mem_free(Rm *rm, RmMem *m)
{
    /* Buffers are released together by rm_close; forget the descriptor. */
    (void)rm;
    for (unsigned i = 0; i < g.count; i++)
        if (g.shadows[i].mem == m)
            g.shadows[i].mem = NULL;
    m->hPhys = m->hVirt = 0;
}

/* Write every range the caller changed since the last exchange. */
static bool shadows_upload(void)
{
    osvgpu_escape_nvenc *request = (osvgpu_escape_nvenc *)g.io;
    for (unsigned i = 0; i < g.count; i++) {
        Shadow *s = &g.shadows[i];
        if (s->shadow == NULL)
            continue;
        for (uint64_t at = 0; at < s->size; ) {
            uint64_t end = at;
            if (memcmp(s->shadow + at, s->synced + at,
                       (size_t)(s->size - at < SHADOW_CHUNK ? s->size - at : SHADOW_CHUNK)) == 0) {
                at += SHADOW_CHUNK;
                continue;
            }
            /* Extend over the following changed chunks, up to one request. */
            while (end < s->size && end - at < OSVGPU_ESCAPE_NVENC_MAX_IO_BYTES) {
                const uint64_t n = s->size - end < SHADOW_CHUNK ? s->size - end : SHADOW_CHUNK;
                if (end != at && memcmp(s->shadow + end, s->synced + end, (size_t)n) == 0)
                    break;
                end += n;
            }
            memset(request, 0, sizeof *request);
            request->buffer = s->buffer;
            request->offset = s->skew + at;
            request->count = (uint32_t)(end - at);
            memcpy(request + 1, s->shadow + at, (size_t)(end - at));
            if (nvenc_escape(OSVGPU_ESCAPE_NVENC_WRITE, request, (size_t)(end - at)) < 0)
                return false;
            memcpy(s->synced + at, s->shadow + at, (size_t)(end - at));
            g.written += end - at;
            at = end;
        }
    }
    return true;
}

/* Takes `n` bytes the engine had at `at` of the buffer. A chunk the caller
 * changed since the last exchange is left alone; it is uploaded on the next
 * submit. */
static void shadow_take(Shadow *s, uint64_t at, const uint8_t *data, uint64_t n)
{
    for (uint64_t c = 0; c < n; c += SHADOW_CHUNK) {
        const size_t m = (size_t)(n - c < SHADOW_CHUNK ? n - c : SHADOW_CHUNK);
        if (memcmp(s->shadow + at + c, s->synced + at + c, m) == 0)
            memcpy(s->shadow + at + c, data + c, m);
        memcpy(s->synced + at + c, data + c, m);
    }
}

/* Reads back the first `bytes` of one buffer. */
static bool shadow_download(Shadow *s, uint64_t bytes)
{
    osvgpu_escape_nvenc *request = (osvgpu_escape_nvenc *)g.io;
    for (uint64_t at = 0; at < bytes; ) {
        const uint64_t n = bytes - at < OSVGPU_ESCAPE_NVENC_MAX_IO_BYTES ?
            bytes - at : OSVGPU_ESCAPE_NVENC_MAX_IO_BYTES;
        memset(request, 0, sizeof *request);
        request->buffer = s->buffer;
        request->offset = s->skew + at;
        request->count = (uint32_t)n;
        if (nvenc_escape(OSVGPU_ESCAPE_NVENC_READ, request, (size_t)n) < 0)
            return false;
        g.read += n;
        shadow_take(s, at, (const uint8_t *)(request + 1), n);
        at += n;
    }
    return true;
}

/* Read back what the encoder may have written, in every buffer but `skip`. */
static bool shadows_download(const Shadow *skip)
{
    /* Newest buffer first. Used while waiting only when no semaphore is named,
     * and then nothing guarantees that the semaphore is read before what the
     * engine wrote ahead of it: the encoder allocates more buffers after it for
     * two-pass and AV1. osvgpu_nvenc_wait_on is what orders the reads. */
    for (unsigned i = g.count; i-- > 0; ) {
        Shadow *s = &g.shadows[i];
        if (s->shadow == NULL || s == skip)
            continue;
        if (!shadow_download(s, s->size))
            return false;
    }
    return true;
}

void osvgpu_nvenc_wait_on(const RmMem *semaphore) { g.wait = semaphore; }

void osvgpu_nvenc_read_results(const osvgpu_nvenc_result *results, unsigned count)
{
    if (results == NULL || count > OSVGPU_NVENC_MAX_RESULTS)
        count = 0;
    if (count != 0)
        memcpy(g.results, results, count * sizeof *results);
    g.result_count = count;
}

static Shadow *shadow_of(const RmMem *mem)
{
    for (unsigned i = 0; i < g.count; i++)
        if (mem != NULL && g.shadows[i].mem == mem && g.shadows[i].shadow != NULL)
            return &g.shadows[i];
    return NULL;
}

/* What the caller reads after the semaphore `semaphore`: the buffers it named,
 * or every other one. */
static bool results_download(const Shadow *semaphore)
{
    Shadow *named[OSVGPU_NVENC_MAX_RESULTS];
    for (unsigned i = 0; i < g.result_count; i++) {
        named[i] = shadow_of(g.results[i].buffer);
        if (named[i] == NULL)
            return shadows_download(semaphore);
    }
    if (g.result_count == 0)
        return shadows_download(semaphore);
    for (unsigned i = 0; i < g.result_count; i++) {
        Shadow *s = named[i];
        if (s == semaphore)
            continue; /* shown last, as it was first seen */
        uint64_t bytes = g.results[i].bytes ?
            g.results[i].bytes(g.results[i].context) : s->size;
        if (bytes > s->size)
            bytes = s->size;
        if (!shadow_download(s, bytes))
            return false;
    }
    return true;
}

/* Reads the caller's semaphore alone. When it has changed, reads every other
 * buffer, or those the caller named, and only then shows the caller the value
 * seen first, so everything the caller reads after seeing it was read after it.
 * A release that lands during those reads is found by the next look. Without a
 * usable semaphore buffer, reads every buffer. */
static bool wait_download(void)
{
    osvgpu_escape_nvenc *request = (osvgpu_escape_nvenc *)g.io;
    Shadow *s = shadow_of(g.wait);
    if (s == NULL || s->size > sizeof g.seen)
        return shadows_download(NULL);
    memset(request, 0, sizeof *request);
    request->buffer = s->buffer;
    request->offset = s->skew;
    request->count = (uint32_t)s->size;
    if (nvenc_escape(OSVGPU_ESCAPE_NVENC_READ, request, (size_t)s->size) < 0)
        return false;
    g.read += s->size;
    if (memcmp(request + 1, s->synced, (size_t)s->size) == 0)
        return true;
    memcpy(g.seen, request + 1, (size_t)s->size);
    if (!results_download(s))
        return false;
    shadow_take(s, 0, g.seen, s->size);
    return true;
}

NV_STATUS chan_create(Rm *rm, Chan *c, NvU32 engineType, NvU32 objClass, void *objParams)
{
    (void)objParams;
    memset(c, 0, sizeof *c);
    if (engineType != 0x1b || objClass != rm->cls[RM_CLS_NVENC])
        return NV_ERR_NOT_SUPPORTED;
    c->rm = rm;
    c->push.cpu = g.push;
    c->push.size = sizeof g.push;
    c->notifier.cpu = g.notifier;
    c->notifier.size = sizeof g.notifier;
    c->cur = c->segStart = g.push;
    c->entries = 0x200;
    c->hChannel = c->hObject = 1;
    return NV_OK;
}

void chan_destroy(Chan *c) { memset(c, 0, sizeof *c); }

void chan_mthd(Chan *c, int subch, NvU32 mthd, int count, ...)
{
    va_list ap;
    if (c->cur + 1 + count > g.push + PUSH_DWORDS) {
        g.last_error = 1;
        return;
    }
    *c->cur++ = (1u << 29) | ((NvU32)count << 16) | ((NvU32)subch << 13) | (mthd >> 2);
    va_start(ap, count);
    for (int i = 0; i < count; i++)
        *c->cur++ = va_arg(ap, NvU32);
    va_end(ap);
}

NV_STATUS chan_submit(Chan *c)
{
    osvgpu_escape_nvenc *request = (osvgpu_escape_nvenc *)g.io;
    const NvU32 dwords = (NvU32)(c->cur - c->segStart);
    if (dwords == 0)
        return NV_OK;
    if (g.last_error || !shadows_upload())
        return NV_ERR_GENERIC;
    memset(request, 0, sizeof *request);
    request->count = dwords;
    memcpy(request + 1, c->segStart, dwords * sizeof(NvU32));
    /* The miniport copies the segment to its push page, so ours restarts. */
    c->cur = c->segStart = g.push;
    if (nvenc_escape(OSVGPU_ESCAPE_NVENC_SUBMIT, request, dwords * sizeof(NvU32)) < 0) {
        fprintf(stderr, "nvenc: submit of %u dwords failed (0x%08x)\n", dwords, request->status);
        g.last_error = request->status ? request->status : 1;
        return NV_ERR_GENERIC;
    }
    return NV_OK;
}

NvU32 chan_gpget(Chan *c) { (void)c; return 0; }
bool chan_rewind(Chan *c) { c->cur = c->segStart = g.push; return true; }
size_t chan_push_used(Chan *c) { return (size_t)((uint8_t *)c->cur - (uint8_t *)g.push); }

/* The encoder polls this while it waits: refresh the shadows so its
 * semaphore, status and bitstream reads see what the engine wrote. */
NvU32 chan_error(Chan *c)
{
    (void)c;
    if (g.last_error)
        return g.last_error;
    if (!(g.wait != NULL ? wait_download() : shadows_download(NULL)))
        g.last_error = 1;
    return g.last_error;
}

NV_STATUS chan_fault(Chan *c, NvU64 *addr, NvU32 *type, char str[32])
{
    (void)c;
    *addr = 0;
    *type = 0;
    memset(str, 0, 32);
    return NV_ERR_NOT_SUPPORTED;
}
