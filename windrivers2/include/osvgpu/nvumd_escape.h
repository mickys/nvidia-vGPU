/* SPDX-License-Identifier: MIT */
#ifndef OSVGPU_NVUMD_ESCAPE_H
#define OSVGPU_NVUMD_ESCAPE_H

#include <stdint.h>
#include <string.h>

#include "osvgpu/nvumd_geometry.h"

/* NVIDIA 539.72 D3DKMT driver-private escapes (card #595). */
#define OSVGPU_NVESC_MAGIC 0x4e564441u
#define OSVGPU_NVESC_TAG 0x4e562a2au
#define OSVGPU_NVESC_VERSION 0x00010002u
#define OSVGPU_NVESC_HEADER_BYTES 0x30u
#define OSVGPU_NVESC_ID_OFFSET 0x10u

#define OSVGPU_NVESC_RM_ALLOC 0x0500002au
#define OSVGPU_NVESC_ALLOC_CLASS_OFFSET 0x3cu
#define OSVGPU_NVESC_ALLOC_SIZE_OFFSET 0x40u
#define OSVGPU_NVESC_ALLOC_STATUS_OFFSET 0x44u
#define OSVGPU_NVESC_DEBUGGER_BYTES 0x54u
#define OSVGPU_NVESC_RM_CONTROL 0x0500002bu
#define OSVGPU_NVESC_UVA_RANGE 0x01000113u
#define OSVGPU_NVESC_CONTEXT_CHANNEL 0x02000002u
#define OSVGPU_NVESC_PROCESS_ADAPTER 0x02000026u
#define OSVGPU_NVESC_CONTEXT_PROPERTY 0x01000090u

/* PROVISIONAL, behaviour-derived (card #605); their meaning is unknown.
 * After a real submit on c03 the library sent 0x0200001E once (right after
 * the first accepted submit: +0x1C = 0xC8, +0x30 = 0x32, +0x34 = 5) and
 * 0x01000021 twice (after the second: +0x1C = 1), each 0x38 bytes with its
 * context handle set. Both were refused and cuCtxCreate returned 999. The
 * GPU-MMU miniport accepts exactly that form for a live virtual context of
 * the caller and leaves the buffer as received: no reply field is invented.
 * Everything else is refused as before. */
#define OSVGPU_NVESC_PROVISIONAL_0200001E 0x0200001eu
#define OSVGPU_NVESC_PROVISIONAL_01000021 0x01000021u
#define OSVGPU_NVESC_PROVISIONAL_BYTES 0x38u
/* Card #610, same rule: every cuCtxDestroy sends 0x01000140, 0x36 bytes, with
 * its context handle set and +0x30 = 1, the rest zero after the id (c01 run 1
 * #749, c04 run 1 #259, measured). It was refused, and the next cuCtxCreate
 * returned 999 without a kernel call. */
#define OSVGPU_NVESC_PROVISIONAL_01000140 0x01000140u
#define OSVGPU_NVESC_PROVISIONAL_01000140_BYTES 0x36u
#ifndef OSVGPU_NVESC_PROVISIONAL_605
#define OSVGPU_NVESC_PROVISIONAL_605 1 /* 0 only in the revert control */
#endif

#define OSVGPU_NVESC_RM_SM_ORDER 0x2080121bu
#define OSVGPU_NVESC_RM_FB_INFO 0x20808159u
/* NV2080_CTRL_CMD_GPU_GET_FERMI_GPC_INFO {u32 gpcMask} and
 * NV2080_CTRL_CMD_GPU_GET_FERMI_TPC_INFO {u32 gpcId, u32 tpcMask}: the
 * library sends them once the record names a GPC count (card #601). */
#define OSVGPU_NVESC_RM_GPC_INFO 0x20800137u
#define OSVGPU_NVESC_RM_TPC_INFO 0x20800138u
#define OSVGPU_NVESC_GPC_INFO_BYTES 4u
#define OSVGPU_NVESC_TPC_INFO_BYTES 8u
#define OSVGPU_NVESC_RM_INVALID_ARGUMENT 0x1fu
#define OSVGPU_NVESC_SM_ORDER_ENTRIES 512u
#define OSVGPU_NVESC_RM_NOT_SUPPORTED 0x56u
#define OSVGPU_NVESC_RM_CMD_OFFSET 0x38u
#define OSVGPU_NVESC_RM_SIZE_OFFSET 0x3cu
#define OSVGPU_NVESC_RM_STATUS_OFFSET 0x40u
#define OSVGPU_NVESC_RM_PARAMS_OFFSET 0x44u
#define OSVGPU_NVESC_SM_ORDER_BYTES 0x1818u
#define OSVGPU_NVESC_FB_INFO_BYTES 0x14cu
/* Where the 539.72 RM_CONTROL packets carry their object handles. Inferred
 * from behaviour: +0x34 is 0xFF030000 on every accepted class-2080 control
 * and 0xFF020010 on the class-0080 one below. */
#define OSVGPU_NVESC_RM_CLIENT_OFFSET 0x30u
#define OSVGPU_NVESC_RM_OBJECT_OFFSET 0x34u

/* Card #607, c02 partd607-run2 escape #204: RM_CONTROL, 0x45 bytes, command
 * 0x00809909 on the device handle (+0x34 = 0xFF020010), one parameter byte
 * of 1, sent with no context. The public 535 headers give class 0x0080
 * (NV01_DEVICE_0), category 0x99 = NV0080_CTRL_PERF_LEGACY_NON_PRIVILEGED
 * (ctrl0080base.h) and message 0x9 =
 * NV0080_CTRL_PERF_CUDA_LIMIT_CONTROL_PARAMS_MESSAGE_ID with
 * NV0080_CTRL_PERF_CUDA_LIMIT_CONTROL_PARAMS {NvBool bCudaLimit}
 * (ctrl0080perf.h); they define no CMD macro with this value. The host has
 * no path for RM controls.
 * Reply: RM status 0 (NV_OK), the parameter byte left as received.
 * - Run 3 (c02 partd607-run3, measured): with NOT_SUPPORTED (0x56) at +0x40
 *   the library's very next call was teardown and cuCtxCreate returned 801
 *   (run 2, refused: 999). 539.72's library requires success here.
 * - Public open-gpu-kernel-modules 535.98: the set handler
 *   deviceCtrlCmdKPerfCudaLimitSetControl_IMPL (kern_cuda_limit.c:89) marks
 *   pParams [In] (:77), only reads pParams->bCudaLimit (:106) and writes no
 *   field back; the params struct has no other field. It forwards pParams to
 *   the internal control 0x802009 (:115-119), whose body is not public. So
 *   success carries no output field and none is invented.
 * - Our driver applies no limit and keeps no state for it; the reply holds
 *   nothing the library could read back. */
#define OSVGPU_NVESC_RM_CUDA_LIMIT 0x00809909u
#define OSVGPU_NVESC_CUDA_LIMIT_BYTES 0x45u
#ifndef OSVGPU_NVESC_CUDA_LIMIT_607
#define OSVGPU_NVESC_CUDA_LIMIT_607 1 /* 0 only in the revert control */
#endif

typedef enum osvgpu_nvesc_result {
    OSVGPU_NVESC_REPLIED,
    OSVGPU_NVESC_MALFORMED,
    OSVGPU_NVESC_UNSUPPORTED,
    OSVGPU_NVESC_PRIVATE_NOT_SUPPORTED
} osvgpu_nvesc_result;

static inline uint32_t osvgpu_nvesc_get32(const uint8_t *packet, uint32_t offset)
{
    uint32_t value;
    memcpy(&value, packet + offset, sizeof(value));
    return value;
}

static inline void osvgpu_nvesc_put32(uint8_t *packet, uint32_t offset,
                                      uint32_t value)
{
    memcpy(packet + offset, &value, sizeof(value));
}

static inline int osvgpu_nvesc_matches(const uint8_t *packet, uint32_t bytes)
{
    return packet != NULL && bytes >= 0x10u &&
           osvgpu_nvesc_get32(packet, 0) == OSVGPU_NVESC_MAGIC &&
           osvgpu_nvesc_get32(packet, 0x0c) == OSVGPU_NVESC_TAG;
}

/* The inline RM_ALLOC envelope seen for class 83de. Only inspect the
 * bounded KMD copy. No parameter pointer or caller handle is dereferenced. */
static inline uint32_t osvgpu_nvesc_media_alloc_class(const uint8_t *packet, uint32_t bytes)
{
    if (bytes < 0x48 || !osvgpu_nvesc_matches(packet, bytes) ||
        osvgpu_nvesc_get32(packet, 4) != OSVGPU_NVESC_VERSION ||
        osvgpu_nvesc_get32(packet, 8) != bytes ||
        osvgpu_nvesc_get32(packet, OSVGPU_NVESC_ID_OFFSET) != OSVGPU_NVESC_RM_ALLOC ||
        osvgpu_nvesc_get32(packet, OSVGPU_NVESC_ALLOC_SIZE_OFFSET) != bytes - 0x48)
        return 0;
    const uint32_t cls = osvgpu_nvesc_get32(packet, OSVGPU_NVESC_ALLOC_CLASS_OFFSET);
    switch (cls) {
    case 0xc9b0: case 0xc9b7: case 0xc9d1: case 0xc9fa: /* Ada video engines */
    case 0xa06c: case 0xc56f: /* channel group and GPFIFO */
        return cls;
    default:
        return 0;
    }
}

/* c03 partb605-m1/run-1/trace.log, escape #115: 539.72 asks to allocate GT200_DEBUGGER with the 12-byte
 * NV83DE_ALLOC_PARAMETERS. Report the RM operation status separately from
 * successful delivery of the escape. No debugger object is allocated. */
static inline int osvgpu_nvesc_refuse_debugger(uint8_t *packet, uint32_t bytes)
{
    if (bytes != OSVGPU_NVESC_DEBUGGER_BYTES || !osvgpu_nvesc_matches(packet, bytes) ||
        osvgpu_nvesc_get32(packet, 4) != OSVGPU_NVESC_VERSION ||
        osvgpu_nvesc_get32(packet, 8) != bytes ||
        osvgpu_nvesc_get32(packet, OSVGPU_NVESC_ID_OFFSET) != OSVGPU_NVESC_RM_ALLOC ||
        osvgpu_nvesc_get32(packet, OSVGPU_NVESC_ALLOC_CLASS_OFFSET) != 0x83deu ||
        osvgpu_nvesc_get32(packet, OSVGPU_NVESC_ALLOC_SIZE_OFFSET) != 12u)
        return 0;
    osvgpu_nvesc_put32(packet, OSVGPU_NVESC_ALLOC_STATUS_OFFSET, OSVGPU_NVESC_RM_NOT_SUPPORTED);
    return 1;
}

/* The CUDA limit control above, in exactly the form escape #204 had: RM
 * status 0 goes into the packet and nothing else changes. */
static inline int osvgpu_nvesc_answer_cuda_limit(uint8_t *packet, uint32_t bytes)
{
    if (bytes != OSVGPU_NVESC_CUDA_LIMIT_BYTES || !osvgpu_nvesc_matches(packet, bytes) ||
        osvgpu_nvesc_get32(packet, 4) != OSVGPU_NVESC_VERSION ||
        osvgpu_nvesc_get32(packet, 8) != bytes ||
        osvgpu_nvesc_get32(packet, OSVGPU_NVESC_ID_OFFSET) != OSVGPU_NVESC_RM_CONTROL ||
        osvgpu_nvesc_get32(packet, OSVGPU_NVESC_RM_CMD_OFFSET) != OSVGPU_NVESC_RM_CUDA_LIMIT ||
        osvgpu_nvesc_get32(packet, OSVGPU_NVESC_RM_SIZE_OFFSET) != 1u)
        return 0;
    osvgpu_nvesc_put32(packet, OSVGPU_NVESC_RM_STATUS_OFFSET, 0);
    return 1;
}

/* Card #607 discovery build (OSVGPU_DIAGNOSTIC_NVESC_DISCOVER, off in every
 * profile but nvumd-discover). A diagnostic, not a reply table: an RM control
 * we have no entry for is answered RM status 0 with its parameters left as
 * received, so that one native run shows many of the library's controls
 * instead of stopping at the first. Its results are not answers; each control
 * it finds still needs its own reply with a stated basis.
 * Bound: the parameter size the packet states must account for the whole
 * packet (bytes == 0x44 + size) and be at most 0x40. The controls answered so
 * far carry 1 (CUDA limit), 4 (GPC info) and 8 (TPC info) bytes; the larger
 * ones are tables the library reads back (FB info 0x14C, SM order 0x1818),
 * where success over an unchanged buffer would hand it made-up data. */
#ifndef OSVGPU_DIAGNOSTIC_NVESC_DISCOVER
#define OSVGPU_DIAGNOSTIC_NVESC_DISCOVER 0
#endif
#define OSVGPU_NVESC_DISCOVER_PARAMS_MAX 0x40u
#define OSVGPU_NVESC_DISCOVER_ENTRIES 32u

/* The RM controls with an entry of our own, answered or refused on purpose. */
static inline int osvgpu_nvesc_rm_known(uint32_t command)
{
    return command == OSVGPU_NVESC_RM_FB_INFO || command == OSVGPU_NVESC_RM_SM_ORDER ||
           command == OSVGPU_NVESC_RM_GPC_INFO || command == OSVGPU_NVESC_RM_TPC_INFO ||
           command == OSVGPU_NVESC_RM_CUDA_LIMIT;
}

/* A well-formed RM control without an entry, within the bound above. */
static inline int osvgpu_nvesc_discoverable(const uint8_t *packet, uint32_t bytes)
{
    uint32_t params_bytes;

    if (!osvgpu_nvesc_matches(packet, bytes) || bytes < OSVGPU_NVESC_RM_PARAMS_OFFSET ||
        osvgpu_nvesc_get32(packet, 4) != OSVGPU_NVESC_VERSION ||
        osvgpu_nvesc_get32(packet, 8) != bytes ||
        osvgpu_nvesc_get32(packet, OSVGPU_NVESC_ID_OFFSET) != OSVGPU_NVESC_RM_CONTROL ||
        osvgpu_nvesc_rm_known(osvgpu_nvesc_get32(packet, OSVGPU_NVESC_RM_CMD_OFFSET)))
        return 0;
    params_bytes = osvgpu_nvesc_get32(packet, OSVGPU_NVESC_RM_SIZE_OFFSET);
    return params_bytes == bytes - OSVGPU_NVESC_RM_PARAMS_OFFSET &&
           params_bytes <= OSVGPU_NVESC_DISCOVER_PARAMS_MAX;
}

/* Registry layout (REG_BINARY, little-endian):
 * NvUmdDiscoveredRmControlsTrace, version 3 (v1 and v2 captured 8 and 16
 * parameter bytes respectively) = header + 32 records of 48 bytes,
 * in the order first seen; a control is the triple (command, object, size),
 * with the first call's first 32 parameter bytes. Both RM control forms
 * (inline 0x0500002B and, card #609, pointer 0x05000024) are logged here.
 * NvUmdRefusedEscapesTrace, version 2 (card #609; version 1 had 12-byte
 * records without status and flags) = header + 32 records of 20 bytes for
 * NVDA escapes whose id is not RM_CONTROL and that were refused, or answered
 * blind: an escape is (id, size, NTSTATUS returned, flags). Flag
 * OSVGPU_NVESC_ANSWERED_BLIND marks an escape answered success with no known
 * layout (0x0100000F below); its status is 0.
 * Header: version, record_bytes, total (every escape logged, also those past
 * the 32nd distinct one), used (records filled). */
#define OSVGPU_NVESC_ANSWERED_BLIND 1u
typedef struct osvgpu_nvesc_discovered {
    uint32_t command;      /* +0x38 */
    uint32_t object;       /* +0x34 */
    uint32_t params_bytes; /* +0x3C */
    uint32_t count;
    uint8_t first[32];     /* the first call's first 32 parameter bytes, 0-padded */
} osvgpu_nvesc_discovered;

typedef struct osvgpu_nvesc_discovered_log {
    uint32_t version, record_bytes, total, used;
    osvgpu_nvesc_discovered records[OSVGPU_NVESC_DISCOVER_ENTRIES];
} osvgpu_nvesc_discovered_log;

typedef struct osvgpu_nvesc_refused {
    uint32_t id, bytes, count;
    uint32_t status; /* the NTSTATUS the escape returned */
    uint32_t flags;  /* OSVGPU_NVESC_ANSWERED_BLIND or 0 */
} osvgpu_nvesc_refused;

typedef struct osvgpu_nvesc_refused_log {
    uint32_t version, record_bytes, total, used;
    osvgpu_nvesc_refused records[OSVGPU_NVESC_DISCOVER_ENTRIES];
} osvgpu_nvesc_refused_log;

#ifdef __cplusplus
#define OSVGPU_NVESC_STATIC_ASSERT static_assert
#else
#define OSVGPU_NVESC_STATIC_ASSERT _Static_assert
#endif
OSVGPU_NVESC_STATIC_ASSERT(sizeof(osvgpu_nvesc_discovered) == 48 &&
                               sizeof(osvgpu_nvesc_discovered_log) == 16 + 32 * 48,
                           "discovered RM control log layout");
OSVGPU_NVESC_STATIC_ASSERT(sizeof(osvgpu_nvesc_refused) == 20 &&
                               sizeof(osvgpu_nvesc_refused_log) == 16 + 32 * 20,
                           "refused escape log layout");

/* Count a packet osvgpu_nvesc_discoverable accepted. */
static inline void osvgpu_nvesc_log_discovered(osvgpu_nvesc_discovered_log *log,
                                               const uint8_t *packet, uint32_t bytes)
{
    const uint32_t command = osvgpu_nvesc_get32(packet, OSVGPU_NVESC_RM_CMD_OFFSET);
    const uint32_t object = osvgpu_nvesc_get32(packet, OSVGPU_NVESC_RM_OBJECT_OFFSET);
    const uint32_t params_bytes = bytes - OSVGPU_NVESC_RM_PARAMS_OFFSET;
    uint32_t i;

    log->version = 3;
    log->record_bytes = sizeof(log->records[0]);
    ++log->total;
    for (i = 0; i < log->used; ++i)
        if (log->records[i].command == command && log->records[i].object == object &&
            log->records[i].params_bytes == params_bytes) {
            ++log->records[i].count;
            return;
        }
    if (log->used == OSVGPU_NVESC_DISCOVER_ENTRIES)
        return;
    log->records[i].command = command;
    log->records[i].object = object;
    log->records[i].params_bytes = params_bytes;
    log->records[i].count = 1;
    memset(log->records[i].first, 0, sizeof(log->records[i].first));
    memcpy(log->records[i].first, packet + OSVGPU_NVESC_RM_PARAMS_OFFSET,
           params_bytes < sizeof(log->records[i].first) ? params_bytes
                                                         : sizeof(log->records[i].first));
    ++log->used;
}

/* Count an NVDA escape that is not an RM control and was refused with
 * `status`, or answered blind (`flags`). */
static inline void osvgpu_nvesc_log_refused(osvgpu_nvesc_refused_log *log,
                                            uint32_t id, uint32_t bytes,
                                            uint32_t status, uint32_t flags)
{
    uint32_t i;

    log->version = 2;
    log->record_bytes = sizeof(log->records[0]);
    ++log->total;
    for (i = 0; i < log->used; ++i)
        if (log->records[i].id == id && log->records[i].bytes == bytes &&
            log->records[i].status == status && log->records[i].flags == flags) {
            ++log->records[i].count;
            return;
        }
    if (log->used == OSVGPU_NVESC_DISCOVER_ENTRIES)
        return;
    log->records[i].id = id;
    log->records[i].bytes = bytes;
    log->records[i].count = 1;
    log->records[i].status = status;
    log->records[i].flags = flags;
    ++log->used;
}

/* Card #609, discovery build only (OSVGPU_DIAGNOSTIC_NVESC_DISCOVER). Run 8
 * on c02 (partd-v2-run8-nvenc, escapes #213 and #214): inside
 * nvEncOpenEncodeSessionEx the library sent the two escapes below, both were
 * refused with STATUS_INVALID_PARAMETER, and its next call was teardown
 * (DestroyPagingQueue); the call returned 2. OSVGPU_NVESC_DISCOVER_609 = 0
 * is the revert control: the discovery build of card #607 for both. */
#ifndef OSVGPU_NVESC_DISCOVER_609
#define OSVGPU_NVESC_DISCOVER_609 1 /* 0 only in the revert control */
#endif

/* 0x05000024, the RM control with a parameter POINTER. Layout from the public
 * NVIDIA open-gpu-kernel-modules 535.98 header
 * src/common/sdk/nvidia/inc/nvos.h, NVOS54_PARAMETERS (function
 * OS54, NV04_CONTROL): {NvHandle hClient; NvHandle hObject; NvV32 cmd;
 * NvU32 flags; NvP64 params NV_ALIGN_BYTES(8); NvU32 paramsSize; NvV32
 * status}, 0x20 bytes, here after the 0x30-byte NVDA header (packet 0x50).
 * The inline form 0x0500002B is NVOS63_PARAMETERS (the same
 * handles, cmd, paramsSize and status, the parameters following it), whose
 * offsets OSVGPU_NVESC_RM_* above give. Escape #214 (measured,
 * 00214-esc-in.bin): hClient 0xFF029000, hObject 0xFF020000, cmd 0x00809908,
 * flags 0, params = a user stack address right after the escape buffer,
 * paramsSize 0x10, status 0.
 * Bounds: flags must be NVOS54_FLAGS_NONE (0; IRQL_RAISED and
 * LOCK_BYPASS are not for user callers); paramsSize at most
 * OSVGPU_NVESC_RM_PTR_PARAMS_MAX; size 0 only with a NULL pointer, a
 * non-zero size only with a non-NULL pointer whose whole range lies at or
 * below the highest user address. The parameters are copied into a kernel
 * buffer and answered there as an inline control, so the handlers and the
 * discovery bound of the inline form apply unchanged. */
#define OSVGPU_NVESC_RM_CONTROL_PTR 0x05000024u
#define OSVGPU_NVESC_RM_PTR_BYTES 0x50u
#define OSVGPU_NVESC_RM_PTR_FLAGS_OFFSET 0x3cu
#define OSVGPU_NVESC_RM_PTR_PARAMS_OFFSET 0x40u
#define OSVGPU_NVESC_RM_PTR_SIZE_OFFSET 0x48u
#define OSVGPU_NVESC_RM_PTR_STATUS_OFFSET 0x4cu
/* Covers FB info (0x14C) and every smaller control; SM order (0x1818) is
 * refused in this form. The kernel buffer lives on the stack. */
#define OSVGPU_NVESC_RM_PTR_PARAMS_MAX 0x200u

typedef struct osvgpu_nvesc_rm_ptr {
    uint32_t client, object, command, params_bytes;
    uint64_t params; /* the caller's user address */
} osvgpu_nvesc_rm_ptr;

/* Decode a pointer-form packet into `out` (each field read once from the
 * packet); 0 when anything above is out of bounds. `user_highest` is the
 * highest user-mode address. */
static inline int osvgpu_nvesc_rm_ptr_decode(const uint8_t *packet, uint32_t bytes,
                                             uint64_t user_highest,
                                             osvgpu_nvesc_rm_ptr *out)
{
    uint64_t params;
    uint32_t params_bytes;

    if (bytes != OSVGPU_NVESC_RM_PTR_BYTES || !osvgpu_nvesc_matches(packet, bytes) ||
        osvgpu_nvesc_get32(packet, 4) != OSVGPU_NVESC_VERSION ||
        osvgpu_nvesc_get32(packet, 8) != bytes ||
        osvgpu_nvesc_get32(packet, OSVGPU_NVESC_ID_OFFSET) != OSVGPU_NVESC_RM_CONTROL_PTR ||
        osvgpu_nvesc_get32(packet, OSVGPU_NVESC_RM_PTR_FLAGS_OFFSET) != 0)
        return 0;
    memcpy(&params, packet + OSVGPU_NVESC_RM_PTR_PARAMS_OFFSET, sizeof(params));
    params_bytes = osvgpu_nvesc_get32(packet, OSVGPU_NVESC_RM_PTR_SIZE_OFFSET);
    if (params_bytes > OSVGPU_NVESC_RM_PTR_PARAMS_MAX)
        return 0;
    if (params_bytes == 0 ? params != 0
                          : params == 0 || params > user_highest ||
                                params_bytes - 1u > user_highest - params)
        return 0;
    out->client = osvgpu_nvesc_get32(packet, OSVGPU_NVESC_RM_CLIENT_OFFSET);
    out->object = osvgpu_nvesc_get32(packet, OSVGPU_NVESC_RM_OBJECT_OFFSET);
    out->command = osvgpu_nvesc_get32(packet, OSVGPU_NVESC_RM_CMD_OFFSET);
    out->params_bytes = params_bytes;
    out->params = params;
    return 1;
}

/* The inline (NVOS63) packet for a decoded pointer-form control: the NVDA
 * header of `packet` with size 0x44 + params_bytes and id RM_CONTROL, the
 * handles, command and size, RM status 0xFFFFFFFF until a handler writes it.
 * The caller copies the parameters to +0x44. */
static inline void osvgpu_nvesc_rm_ptr_inline(const uint8_t *packet,
                                              const osvgpu_nvesc_rm_ptr *rm,
                                              uint8_t *inline_packet)
{
    memcpy(inline_packet, packet, OSVGPU_NVESC_HEADER_BYTES);
    osvgpu_nvesc_put32(inline_packet, 8, OSVGPU_NVESC_RM_PARAMS_OFFSET + rm->params_bytes);
    osvgpu_nvesc_put32(inline_packet, OSVGPU_NVESC_ID_OFFSET, OSVGPU_NVESC_RM_CONTROL);
    osvgpu_nvesc_put32(inline_packet, OSVGPU_NVESC_RM_CLIENT_OFFSET, rm->client);
    osvgpu_nvesc_put32(inline_packet, OSVGPU_NVESC_RM_OBJECT_OFFSET, rm->object);
    osvgpu_nvesc_put32(inline_packet, OSVGPU_NVESC_RM_CMD_OFFSET, rm->command);
    osvgpu_nvesc_put32(inline_packet, OSVGPU_NVESC_RM_SIZE_OFFSET, rm->params_bytes);
    osvgpu_nvesc_put32(inline_packet, OSVGPU_NVESC_RM_STATUS_OFFSET, 0xffffffffu);
}

/* 0x0100000F, 0x31C bytes, adapter-level (no device, no context): ANSWERED
 * BLIND. Its layout is unknown: neither our source, our notes nor the public
 * headers name it, and escape #213 (measured, 00213-esc-in.bin) is all zero
 * after the id. The discovery build answers exactly that size with NT success
 * and +0x30..end zeroed (the +0x14..+0x2F header words left as received; they
 * were zero), and logs it with OSVGPU_NVESC_ANSWERED_BLIND. The zeros are not
 * a value we know to be right. */
#define OSVGPU_NVESC_BLIND_0100000F 0x0100000fu
#define OSVGPU_NVESC_BLIND_0100000F_BYTES 0x31cu

static inline int osvgpu_nvesc_answer_blind(uint8_t *packet, uint32_t bytes)
{
    if (bytes != OSVGPU_NVESC_BLIND_0100000F_BYTES || !osvgpu_nvesc_matches(packet, bytes) ||
        osvgpu_nvesc_get32(packet, 4) != OSVGPU_NVESC_VERSION ||
        osvgpu_nvesc_get32(packet, 8) != bytes ||
        osvgpu_nvesc_get32(packet, OSVGPU_NVESC_ID_OFFSET) != OSVGPU_NVESC_BLIND_0100000F)
        return 0;
    memset(packet + OSVGPU_NVESC_HEADER_BYTES, 0, bytes - OSVGPU_NVESC_HEADER_BYTES);
    return 1;
}

/* The PROVISIONAL escape a well-formed packet carries (card #605): its id,
 * or 0 for any other packet, a wrong size or a bad header. Whether the
 * caller may have it accepted (a live virtual context) is the miniport's
 * check. */
static inline uint32_t osvgpu_nvesc_provisional(const uint8_t *packet,
                                                uint32_t bytes)
{
    uint32_t id;

    if ((bytes != OSVGPU_NVESC_PROVISIONAL_01000140_BYTES &&
         bytes != OSVGPU_NVESC_PROVISIONAL_BYTES) ||
        !osvgpu_nvesc_matches(packet, bytes) ||
        osvgpu_nvesc_get32(packet, 4) != OSVGPU_NVESC_VERSION ||
        osvgpu_nvesc_get32(packet, 8) != bytes)
        return 0;
    id = osvgpu_nvesc_get32(packet, OSVGPU_NVESC_ID_OFFSET);
    if (bytes == OSVGPU_NVESC_PROVISIONAL_01000140_BYTES)
        return id == OSVGPU_NVESC_PROVISIONAL_01000140 ? id : 0;
    return id == OSVGPU_NVESC_PROVISIONAL_0200001E ||
                   id == OSVGPU_NVESC_PROVISIONAL_01000021
               ? id
               : 0;
}

/* `geometry` is the host's GR geometry, or NULL when the miniport has none:
 * the GR controls are then refused rather than answered with made-up
 * values. */
static inline osvgpu_nvesc_result osvgpu_nvesc_rm_reply(uint8_t *packet,
    uint32_t bytes, const osvgpu_nvumd_geometry *geometry)
{
    uint32_t command, params_bytes, i, f;
    uint8_t *params;

    if (bytes < OSVGPU_NVESC_RM_PARAMS_OFFSET)
        return OSVGPU_NVESC_MALFORMED;

    command = osvgpu_nvesc_get32(packet, OSVGPU_NVESC_RM_CMD_OFFSET);
    params_bytes = osvgpu_nvesc_get32(packet, OSVGPU_NVESC_RM_SIZE_OFFSET);
    if (params_bytes != bytes - OSVGPU_NVESC_RM_PARAMS_OFFSET)
        return OSVGPU_NVESC_MALFORMED;
    params = packet + OSVGPU_NVESC_RM_PARAMS_OFFSET;

    switch (command) {
    case OSVGPU_NVESC_RM_FB_INFO:
        if (params_bytes != OSVGPU_NVESC_FB_INFO_BYTES)
            return OSVGPU_NVESC_MALFORMED;
        osvgpu_nvesc_put32(packet, OSVGPU_NVESC_RM_STATUS_OFFSET,
                           OSVGPU_NVESC_RM_NOT_SUPPORTED);
        return OSVGPU_NVESC_REPLIED;
    case OSVGPU_NVESC_RM_SM_ORDER:
        if (params_bytes != OSVGPU_NVESC_SM_ORDER_BYTES)
            return OSVGPU_NVESC_MALFORMED;
        if (geometry == NULL)
            return OSVGPU_NVESC_UNSUPPORTED;
        /* The host's global SM order (function 156), entry for entry:
         * {gpcId, localTpcId, localSmId, globalTpcId, virtualGpcId,
         * migratableTpcId} u16 each; then numSm and numTpc. */
        memset(params, 0, OSVGPU_NVESC_SM_ORDER_BYTES);
        for (i = 0; i < geometry->num_sm; ++i)
            for (f = 0; f < 6u; ++f)
                memcpy(params + i * 12u + f * 2u, &geometry->sm[i][f], 2);
        memcpy(params + OSVGPU_NVESC_SM_ORDER_ENTRIES * 12u, &geometry->num_sm, 2);
        memcpy(params + OSVGPU_NVESC_SM_ORDER_ENTRIES * 12u + 2u,
               &geometry->num_tpc, 2);
        break;
    case OSVGPU_NVESC_RM_GPC_INFO:
        if (params_bytes != OSVGPU_NVESC_GPC_INFO_BYTES)
            return OSVGPU_NVESC_MALFORMED;
        if (geometry == NULL)
            return OSVGPU_NVESC_UNSUPPORTED;
        osvgpu_nvesc_put32(params, 0, geometry->gpc_mask);
        break;
    case OSVGPU_NVESC_RM_TPC_INFO:
        if (params_bytes != OSVGPU_NVESC_TPC_INFO_BYTES)
            return OSVGPU_NVESC_MALFORMED;
        if (geometry == NULL)
            return OSVGPU_NVESC_UNSUPPORTED;
        i = osvgpu_nvesc_get32(params, 0);
        if (i >= OSVGPU_GR_MAX_GPC || !(geometry->gpc_mask & (1u << i))) {
            osvgpu_nvesc_put32(packet, OSVGPU_NVESC_RM_STATUS_OFFSET,
                               OSVGPU_NVESC_RM_INVALID_ARGUMENT);
            return OSVGPU_NVESC_REPLIED;
        }
        osvgpu_nvesc_put32(params, 4, geometry->tpc_mask[i]);
        break;
    default:
        return OSVGPU_NVESC_UNSUPPORTED;
    }
    osvgpu_nvesc_put32(packet, OSVGPU_NVESC_RM_STATUS_OFFSET, 0);
    return OSVGPU_NVESC_REPLIED;
}

#ifndef OSVGPU_INTERNAL_NV_MGMT_ESCAPES
#define OSVGPU_INTERNAL_NV_MGMT_ESCAPES 0
#endif
#if OSVGPU_INTERNAL_NV_MGMT_ESCAPES
static inline int osvgpu_nvesc_all_zero(const uint8_t *data, size_t bytes)
{
    for (size_t i = 0; i < bytes; ++i)
        if (data[i])
            return 0;
    return 1;
}
#endif

#define OSVGPU_NVESC_ROOT_ALLOC_BYTES 0x4cu
#define OSVGPU_NVESC_ROOT_OBJECT_OFFSET 0x38u
#define OSVGPU_NVESC_NV01_ROOT_CLIENT 0x41u

static inline int osvgpu_nvesc_root_alloc_matches(const uint8_t *packet,
    uint32_t bytes)
{
#if OSVGPU_INTERNAL_NV_MGMT_ESCAPES
    /* Capture nvml664 #7: the NVDA envelope, then R535 NVOS62_PARAMETERS
     * with zero root, parent and requested object, then a null NvHandle. */
    return bytes == OSVGPU_NVESC_ROOT_ALLOC_BYTES &&
        osvgpu_nvesc_matches(packet, bytes) &&
        osvgpu_nvesc_get32(packet, 4) == OSVGPU_NVESC_VERSION &&
        osvgpu_nvesc_get32(packet, 8) == bytes &&
        osvgpu_nvesc_get32(packet, OSVGPU_NVESC_ID_OFFSET) == OSVGPU_NVESC_RM_ALLOC &&
        osvgpu_nvesc_all_zero(packet + 0x14, OSVGPU_NVESC_ALLOC_CLASS_OFFSET - 0x14) &&
        osvgpu_nvesc_get32(packet, OSVGPU_NVESC_ALLOC_CLASS_OFFSET) == OSVGPU_NVESC_NV01_ROOT_CLIENT &&
        osvgpu_nvesc_get32(packet, OSVGPU_NVESC_ALLOC_SIZE_OFFSET) == sizeof(uint32_t) &&
        osvgpu_nvesc_all_zero(packet + OSVGPU_NVESC_ALLOC_STATUS_OFFSET, 8);
#else
    (void)packet;
    (void)bytes;
    return 0;
#endif
}

static inline void osvgpu_nvesc_root_alloc_reply(uint8_t *packet, uint32_t client)
{
    osvgpu_nvesc_put32(packet, OSVGPU_NVESC_ROOT_OBJECT_OFFSET, client);
    osvgpu_nvesc_put32(packet, OSVGPU_NVESC_ALLOC_STATUS_OFFSET, 0);
}

static inline osvgpu_nvesc_result osvgpu_nvesc_reply(uint8_t *packet,
    uint32_t bytes, uint64_t gpuva_floor, uint64_t gpuva_limit,
    const osvgpu_nvumd_geometry *geometry)
{
    if (!osvgpu_nvesc_matches(packet, bytes) ||
        bytes < OSVGPU_NVESC_HEADER_BYTES ||
        osvgpu_nvesc_get32(packet, 4) != OSVGPU_NVESC_VERSION ||
        osvgpu_nvesc_get32(packet, 8) != bytes)
        return OSVGPU_NVESC_MALFORMED;

    switch (osvgpu_nvesc_get32(packet, OSVGPU_NVESC_ID_OFFSET)) {
#if OSVGPU_INTERNAL_NV_MGMT_ESCAPES
    case 0x07000002u:
        /* c01 gfx665 #7: no documented reply field in this private packet. */
        if (bytes == 0x238 && osvgpu_nvesc_all_zero(packet + 0x14, bytes - 0x14))
            return OSVGPU_NVESC_PRIVATE_NOT_SUPPORTED;
        return OSVGPU_NVESC_UNSUPPORTED;
#endif
    case OSVGPU_NVESC_RM_CONTROL:
        return osvgpu_nvesc_rm_reply(packet, bytes, geometry);
    case OSVGPU_NVESC_UVA_RANGE:
        if (bytes != 0x45u)
            return OSVGPU_NVESC_MALFORMED;
        memset(packet + 0x30, 0, 0x15);
        if (gpuva_floor < gpuva_limit) {
            packet[0x30] = 1;
            memcpy(packet + 0x35, &gpuva_floor, sizeof(gpuva_floor));
            memcpy(packet + 0x3d, &gpuva_limit, sizeof(gpuva_limit));
        }
        break;
    case OSVGPU_NVESC_CONTEXT_CHANNEL:
        if (bytes != 0x65u)
            return OSVGPU_NVESC_MALFORMED;
        /* +0x30 carries the library's input (0xF5 in the 539.72 trace);
         * keep it, as the probe did when cuInit returned 0. */
        memset(packet + 0x40, 0, 4);
        memset(packet + 0x4c, 0, 8);
        break;
    case OSVGPU_NVESC_PROCESS_ADAPTER:
        if (bytes != 0xdcu)
            return OSVGPU_NVESC_MALFORMED;
        /* Keep the library's 8-byte input at +0x30; zero the rest. */
        memset(packet + 0x38, 0, 0xa4);
        break;
    case OSVGPU_NVESC_CONTEXT_PROPERTY:
        if (bytes != 0x3cu)
            return OSVGPU_NVESC_MALFORMED;
        osvgpu_nvesc_put32(packet, 0x2c, 1);
        break;
    default:
        return OSVGPU_NVESC_UNSUPPORTED;
    }
    return OSVGPU_NVESC_REPLIED;
}

#endif
