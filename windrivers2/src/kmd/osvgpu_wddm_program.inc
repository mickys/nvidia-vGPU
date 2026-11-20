/* Offline callback configuration. Shipping registration uses the regular
 * resource callbacks until a CPU-only VidMm allocation contract is proven. */
#include "osvgpu/program_upload.h"
#include "osvgpu/shader.h"

#define OSVGPU_PROGRAM_POOL_TAG 0x5047534fu

struct osvgpu_wddm_program {
    LIST_ENTRY link;
    struct osvgpu_program_upload header;
    unsigned char image[OSVGPU_PROGRAM_IMAGE_LIMIT];
};

static NTSTATUS APIENTRY osvgpu_wddm_create_program_allocation(
    HANDLE adapter_handle, INOUT_PDXGKARG_CREATEALLOCATION args)
{
    osvgpu_wddm_adapter *adapter = adapter_handle;
    struct osvgpu_program_upload header;
    struct osvgpu_wddm_program *program;
    DXGK_ALLOCATIONINFO *info;

    if (!adapter || !args || args->Flags.Value || args->hResource ||
        args->PrivateDriverDataSize || args->NumAllocations != 1 ||
        !args->pAllocationInfo)
        return STATUS_INVALID_PARAMETER;

    info = args->pAllocationInfo;
    if (!info->pPrivateDriverData || info->PrivateDriverDataSize < sizeof(header))
        return STATUS_INVALID_PARAMETER;

    RtlCopyMemory(&header, info->pPrivateDriverData, sizeof(header));
    if (header.tag != OSVGPU_PROGRAM_UPLOAD_TAG ||
        header.version != OSVGPU_PROGRAM_UPLOAD_VERSION ||
        header.header_bytes != sizeof(header) || header.reserved ||
        (header.stage != OSVGPU_SHADER_VERTEX &&
         header.stage != OSVGPU_SHADER_GEOMETRY &&
         header.stage != OSVGPU_SHADER_PIXEL) ||
        !header.gprs || header.gprs > 255 ||
        header.image_bytes <= OSVGPU_SHADER_HEADER_BYTES ||
        header.image_bytes > OSVGPU_PROGRAM_IMAGE_LIMIT ||
        info->PrivateDriverDataSize - sizeof(header) != header.image_bytes)
        return STATUS_INVALID_PARAMETER;

    program = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*program),
                              OSVGPU_PROGRAM_POOL_TAG);
    if (!program)
        return STATUS_INSUFFICIENT_RESOURCES;

    program->header = header;
    RtlZeroMemory(program->image, sizeof(program->image));
    RtlCopyMemory(program->image,
                  (const unsigned char *)info->pPrivateDriverData + sizeof(header),
                  header.image_bytes);

    /* Shared image framing rule. Native instruction semantics and linkage
     * are outside this CPU-only path. */
    if (!osvgpu_shader_code_is_framed(program->header.image_bytes -
                                     OSVGPU_SHADER_HEADER_BYTES)) {
        ExFreePoolWithTag(program, OSVGPU_PROGRAM_POOL_TAG);
        return STATUS_INVALID_PARAMETER;
    }

    ExAcquireFastMutex(&adapter->escape_mutex);
    InsertTailList(&adapter->program_allocations, &program->link);
    ExReleaseFastMutex(&adapter->escape_mutex);
    info->hAllocation = program;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY osvgpu_wddm_destroy_program_allocation(
    HANDLE adapter_handle, IN_CONST_PDXGKARG_DESTROYALLOCATION args)
{
    osvgpu_wddm_adapter *adapter = adapter_handle;
    LIST_ENTRY *head;

    if (!adapter || !args || args->Flags.DestroyResource || args->hResource ||
        args->NumAllocations != 1 || !args->pAllocationList ||
        !args->pAllocationList[0])
        return STATUS_INVALID_PARAMETER;

    head = &adapter->program_allocations;
    ExAcquireFastMutex(&adapter->escape_mutex);
    for (LIST_ENTRY *entry = head->Flink; entry != head; entry = entry->Flink) {
        struct osvgpu_wddm_program *program =
            CONTAINING_RECORD(entry, struct osvgpu_wddm_program, link);
        if (program == args->pAllocationList[0]) {
            RemoveEntryList(entry);
            ExReleaseFastMutex(&adapter->escape_mutex);
            ExFreePoolWithTag(program, OSVGPU_PROGRAM_POOL_TAG);
            return STATUS_SUCCESS;
        }
    }
    ExReleaseFastMutex(&adapter->escape_mutex);
    return STATUS_INVALID_PARAMETER;
}
