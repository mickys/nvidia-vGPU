/* SPDX-License-Identifier: MIT */
/* Model the Windows side of the x64 KMT capture. Guest output supplies handle
 * identities and the fence epoch only. The miniport supplies section sizes. */
struct replay_section {
    ULONG handle, resource;
    ULONGLONG size;
    BOOLEAN cpu_visible, resident, locked;
    UCHAR *backing;
    ULONG queue_handle;
};
static struct replay_section sections[RTL_NUMBER_OF(trace_calls)];
static ULONG section_count;
struct trace_queue {
    ULONG handle, sync;
    ULONGLONG submitted, completed;
    BOOLEAN calibrated;
};
static struct trace_queue queues[RTL_NUMBER_OF(trace_calls)];
static ULONG queue_count;
static ULONG fences[RTL_NUMBER_OF(trace_calls)], fence_count;

static struct trace_queue *find_queue(ULONG handle, BOOLEAN by_sync)
{
    for (ULONG i = 0; i < queue_count; ++i)
        if (handle && handle == (by_sync ? queues[i].sync : queues[i].handle))
            return &queues[i];
    return NULL;
}

static const char *replay_source;
static struct { ULONGLONG base, size; } reservations[RTL_NUMBER_OF(trace_calls)];
static ULONG reservation_count;

static ULONGLONG read64(const UCHAR *p, ULONG off)
{
    ULONGLONG value;
    memcpy(&value, p + off, sizeof(value));
    return value;
}

static const char *replay_paging(const struct trace_call *c, NTSTATUS *status)
{
    const UCHAR *p = c->kmt_input;
    if (!p || c->kmt_bytes < 24)
        return "short KMT input";
    *status = STATUS_INVALID_PARAMETER;
    if (!strcmp(c->kind, "QueryAdapterInfo")) {
        ULONG type = osvgpu_nvesc_get32(p, 4);
        if (type == 13 || type == 31 || type == 48) {
            /* The KMT front end serves these queries. Supply its recorded reply
             * as a fixture dependency; the resulting status is not a test. */
            if (!c->packet || !c->query_reply || c->captured != c->size ||
                c->query_bytes != c->size)
                return "missing Windows query reply";
            memcpy(c->packet, c->query_reply, c->size);
            replay_source = "recorded-Windows";
            *status = (NTSTATUS)c->guest_status;
            return NULL;
        }
        if (type != 0)
            return "unsupported Windows adapter query";
        if (!c->packet || c->captured != c->size)
            return "incomplete query buffer";
        DXGKARG_QUERYADAPTERINFO query = {.Type = DXGKQAITYPE_UMDRIVERPRIVATE,
            .pOutputData = c->packet, .OutputDataSize = c->size};
        *status = osvgpu_wddm_query_adapter_info(&adapter, &query);
        return NULL;
    }
    replay_source = "paging-model";
    if (!strcmp(c->kind, "DestroyAllocation2")) {
        ULONG resource = osvgpu_nvesc_get32(p, 4);
        if (!resource || osvgpu_nvesc_get32(p, 16))
            return "requires resource-wide destroy";
        BOOLEAN found = FALSE;
        for (ULONG i = 0; i < section_count; ++i)
            if (sections[i].resource == resource) {
                sections[i].handle = sections[i].resource = 0;
                found = TRUE;
            }
        if (!found)
            return "resource creation unavailable";
        *status = STATUS_SUCCESS;
        return NULL;
    }
    if (!strcmp(c->kind, "ReserveGpuVirtualAddress")) {
        if (c->kmt_bytes < 40 || c->out_bytes < 64)
            return "incomplete reservation";
        ULONGLONG base = read64(p, 8), size = read64(p, 32);
        if (!base)
            base = read64(c->out, 56); /* translate the OS-selected address */
        if (!base || !size || base + size < base)
            return NULL;
        for (ULONG i = 0; i < reservation_count; ++i)
            if (reservations[i].size && reservations[i].base < base + size &&
                base < reservations[i].base + reservations[i].size)
                return NULL;
        reservations[reservation_count].base = base;
        reservations[reservation_count++].size = size;
        *status = STATUS_SUCCESS;
        return NULL;
    }
    if (!strcmp(c->kind, "FreeGpuVirtualAddress")) {
        for (ULONG i = 0; i < reservation_count; ++i) {
            if (reservations[i].base == read64(p, 8) &&
                reservations[i].size == read64(p, 16)) {
                reservations[i].size = 0;
                *status = STATUS_SUCCESS;
                return NULL;
            }
        }
        return "range was not reserved by replay";
    }
    if (!strcmp(c->kind, "CreateSynchronizationObject")) {
        if (c->kmt_bytes < 12 || c->out_bytes < 92 || osvgpu_nvesc_get32(p, 8) != 5)
            return "requires captured monitored fence";
        ULONG handle = osvgpu_nvesc_get32(c->out, 88);
        if (!handle)
            return "missing fence handle translation";
        fences[fence_count++] = handle;
        *status = STATUS_SUCCESS;
        return NULL;
    }
    if (!strcmp(c->kind, "DestroySynchronizationObject")) {
        ULONG handle = osvgpu_nvesc_get32(p, 0);
        for (ULONG i = 0; i < fence_count; ++i)
            if (handle && fences[i] == handle) {
                fences[i] = 0;
                *status = STATUS_SUCCESS;
                return NULL;
            }
        return "fence creation unavailable";
    }
    if (!strcmp(c->kind, "DestroyPagingQueue")) {
        struct trace_queue *q = find_queue(osvgpu_nvesc_get32(p, 0), FALSE);
        if (!q)
            return "queue not tracked";
        q->handle = q->sync = 0;
        *status = STATUS_SUCCESS;
        return NULL;
    }
    if (!strcmp(c->kind, "CreatePagingQueue")) {
        if (!c->out || c->out_bytes < 24)
            return "missing queue handle translation";
        struct trace_queue *q = &queues[queue_count++];
        q->handle = osvgpu_nvesc_get32(c->out, 8);
        q->sync = osvgpu_nvesc_get32(c->out, 12);
        if (q->handle && q->sync)
            *status = STATUS_SUCCESS;
        return NULL;
    }
    BOOLEAN cpu_wait = !strcmp(c->kind, "WaitForSynchronizationObjectFromCpu");
    if (cpu_wait || !strcmp(c->kind, "WaitForSynchronizationObjectFromGpu")) {
        struct trace_queue *q = find_queue(c->sync, TRUE);
        if (!q || osvgpu_nvesc_get32(p, 4) != 1)
            return "requires one captured paging fence";
        /* A GPU wait queues a dependency and does not drain the queue. */
        if (!cpu_wait) {
            *status = STATUS_SUCCESS;
        } else if (q->calibrated && c->wait_value <= q->submitted) {
            q->completed = q->submitted;
            *status = STATUS_SUCCESS;
        } else {
            return "fence producer outside replay";
        }
        return NULL;
    }
    BOOLEAN map = !strcmp(c->kind, "MapGpuVirtualAddress");
    BOOLEAN resident = !strcmp(c->kind, "MakeResident");
    BOOLEAN lock = !strcmp(c->kind, "Lock2");
    BOOLEAN unlock = !strcmp(c->kind, "Unlock2");
    if (!map && !resident && !lock && !unlock)
        return "KMT operation has no replay adapter";
    if (map && c->kmt_bytes < 56)
        return "short map input";
    if (resident && osvgpu_nvesc_get32(p, 4) != 1)
        return "requires a single captured residency handle";
    ULONG handle = resident ? c->allocation : osvgpu_nvesc_get32(p, map ? 32 : 4);
    struct replay_section *s = NULL;
    for (ULONG i = 0; i < section_count; ++i)
        if (sections[i].handle == handle)
            s = &sections[i];
    if (!s)
        return "allocation outside replay window";
    if (resident || map) {
        struct trace_queue *q = find_queue(osvgpu_nvesc_get32(p, 0), FALSE);
        if (!q)
            return "paging queue outside replay window";
        if (resident) {
            s->resident = TRUE;
            s->queue_handle = q->handle;
            if (!q->calibrated && c->guest_fence) {
                q->submitted = c->guest_fence - 1;
                q->calibrated = TRUE;
            }
        } else {
            ULONGLONG offset = read64(p, 40), pages = read64(p, 48);
            ULONGLONG total = s->size / PAGE_SIZE;
            if (!s->resident || offset > total || pages > total - offset)
                return NULL;
            printf("map #%lu requested_pages=%llu allocation_pages=%llu "
                   "guest_va=0x%llx pte_coverage=unobserved\n", c->number,
                   pages, total, c->out_bytes >= 96 ? read64(c->out, 88) : 0);
        }
        ++q->submitted;
        *status = STATUS_PENDING;
    } else if (lock) {
        struct trace_queue *q = find_queue(s->queue_handle, FALSE);
        if (!q || !s->cpu_visible || !s->resident || q->completed != q->submitted)
            return NULL;
        if (!s->backing)
            s->backing = calloc(1, s->size);
        if (!s->backing) {
            *status = STATUS_INSUFFICIENT_RESOURCES;
            return NULL;
        }
        s->locked = TRUE;
        printf("lock #%lu guest_ptr=0x%llx model_ptr=%p miniport_size=0x%llx\n",
               c->number, c->out_bytes >= 24 ? read64(c->out, 16) : 0, s->backing, s->size);
        *status = STATUS_SUCCESS;
    } else if (s->locked) {
        s->locked = FALSE;
        *status = STATUS_SUCCESS;
    }
    return NULL;
}
