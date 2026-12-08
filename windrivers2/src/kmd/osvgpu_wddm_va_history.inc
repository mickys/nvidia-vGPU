/* SPDX-License-Identifier: MIT */
#ifndef OSVGPU_WDDM_VA_HISTORY_INC
#define OSVGPU_WDDM_VA_HISTORY_INC

/* GPU virtual address history (card #158). A host MMU fault names only an
 * address. The history tells which allocation held it, and what the miniport
 * still had queued when the address was given up. The ring is exported as
 * VaHistoryTrace with a terminal head timeout (the va_history collector reads it).
 * A free is recorded when it is requested. The recorder does not delay or refuse
 * any; the wait before a free is osvgpu_wddm_drain_va_users (card #201). */
#define OSVGPU_VA_HISTORY_RECORDS 256u
#define OSVGPU_VA_MAPPED 1u
#define OSVGPU_VA_FREE 2u /* recorded before the host is asked */
typedef struct osvgpu_wddm_va_record {
    ULONGLONG va;
    ULONGLONG bytes;
    ULONGLONG time_100ns;
    ULONGLONG serial;   /* a new one for every mapping */
    ULONG operation;    /* OSVGPU_VA_MAPPED or OSVGPU_VA_FREE */
    ULONG queued;       /* packets in the miniport's queue, naming it or not */
    ULONG oldest_fence; /* of the queued packets; 0 when none */
    ULONG newest_fence;
    ULONG flags;        /* 1 standard, 2 section-backed, 4 primary */
    ULONG reserved;
} osvgpu_wddm_va_record;

typedef struct osvgpu_wddm_va_history {
    ULONG version;
    ULONG capacity;
    ULONG record_bytes;
    ULONG reserved;
    ULONGLONG total; /* the next record goes to total % capacity */
    /* Free requests made with packets queued: counted before the host answers,
     * so a refused one counts, and its retry counts again. */
    ULONGLONG frees_while_queued;
    osvgpu_wddm_va_record last_free_while_queued;
    osvgpu_wddm_va_record records[OSVGPU_VA_HISTORY_RECORDS];
} osvgpu_wddm_va_history;
/* The va_history collector reads this layout. */
C_ASSERT(sizeof(osvgpu_wddm_va_record) == 56);
C_ASSERT(FIELD_OFFSET(osvgpu_wddm_va_record, operation) == 32);
C_ASSERT(FIELD_OFFSET(osvgpu_wddm_va_history, total) == 16);
C_ASSERT(FIELD_OFFSET(osvgpu_wddm_va_history, last_free_while_queued) == 32);
C_ASSERT(FIELD_OFFSET(osvgpu_wddm_va_history, records) == 88);

#endif
