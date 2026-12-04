/* Image lifetime, independent of adapter allocation and restart. */
static KSPIN_LOCK osvgpu_ringlog_lock;
static uint64_t osvgpu_ringlog_last;
static osvgpu_ringlog_record osvgpu_ringlog_records[OSVGPU_RINGLOG_CAPACITY];

_Static_assert(sizeof(osvgpu_ringlog_header) == 32, "ringlog header ABI");
_Static_assert(sizeof(osvgpu_ringlog_record) == 32, "ringlog record ABI");
_Static_assert(FIELD_OFFSET(osvgpu_ringlog_escape, header) == 16 &&
               sizeof(osvgpu_ringlog_escape) == 2096, "ringlog escape ABI");

static void osvgpu_ringlog_append(uint32_t event, uint32_t a, uint32_t b)
{
    KIRQL old_irql;
    ULONGLONG qpc;

    KeAcquireSpinLock(&osvgpu_ringlog_lock, &old_irql);
    if (osvgpu_ringlog_last == UINT64_MAX)
        osvgpu_ringlog_last = 0;
    const uint64_t index = osvgpu_ringlog_last++ % OSVGPU_RINGLOG_CAPACITY;
    osvgpu_ringlog_records[index] = (osvgpu_ringlog_record){
        .sequence = osvgpu_ringlog_last,
        .time_100ns = KeQueryInterruptTimePrecise(&qpc),
        .event = event,
        .a = a,
        .b = b,
    };
    KeReleaseSpinLock(&osvgpu_ringlog_lock, old_irql);
}

static NTSTATUS osvgpu_ringlog_export(const DXGKARG_ESCAPE *escape)
{
    KIRQL old_irql;
    if (escape->PrivateDriverDataSize != sizeof(osvgpu_ringlog_escape) ||
        escape->Flags.Value != 0)
        return STATUS_INVALID_PARAMETER;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL ||
        !SeSinglePrivilegeCheck(RtlConvertLongToLuid(SE_TCB_PRIVILEGE), UserMode))
        return STATUS_ACCESS_DENIED;

    osvgpu_ringlog_escape *packet = ExAllocatePool2(POOL_FLAG_NON_PAGED,
        sizeof(*packet), OSVGPU_WDDM_TAG);
    if (packet == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    packet->magic = OSVGPU_ESCAPE_MAGIC;
    packet->version = OSVGPU_ESCAPE_VERSION;
    packet->operation = OSVGPU_ESCAPE_RINGLOG;
    packet->header = (osvgpu_ringlog_header){
        .magic = {'O', 'S', 'V', 'G', 'R', 'I', 'N', 'G'},
        .version = OSVGPU_RINGLOG_VERSION,
        .header_size = sizeof(packet->header),
        .record_size = sizeof(packet->records[0]),
    };

    KeAcquireSpinLock(&osvgpu_ringlog_lock, &old_irql);
    const uint64_t last = osvgpu_ringlog_last;
    const uint32_t count = last < OSVGPU_RINGLOG_CAPACITY ?
        (uint32_t)last : OSVGPU_RINGLOG_CAPACITY;
    const uint32_t start = (last - count) % OSVGPU_RINGLOG_CAPACITY;
    const uint32_t tail = OSVGPU_RINGLOG_CAPACITY - start;
    const uint32_t first = count < tail ? count : tail;
    packet->header.last_sequence = last;
    packet->header.count = count;
    RtlCopyMemory(packet->records, osvgpu_ringlog_records + start,
                  first * sizeof(packet->records[0]));
    RtlCopyMemory(packet->records + first, osvgpu_ringlog_records,
                  (count - first) * sizeof(packet->records[0]));
    KeReleaseSpinLock(&osvgpu_ringlog_lock, old_irql);

    RtlCopyMemory(escape->pPrivateDriverData, packet, sizeof(*packet));
    ExFreePoolWithTag(packet, OSVGPU_WDDM_TAG);
    return STATUS_SUCCESS;
}
