/* SPDX-License-Identifier: MIT */
/* The adapter record that NVIDIA's 535-branch user-mode libraries ask the
 * miniport for (card #594).
 *
 * Those libraries send D3DKMTQueryAdapterInfo(KMTQAITYPE_UMDRIVERPRIVATE) with
 * a buffer of OSVGPU_NVUMD_RECORD_BYTES that starts with a 16-byte request
 * header, and expect the miniport to fill the buffer. The miniport tells the
 * request by its size alone: its own record is 24 or 28 bytes. The offsets below were
 * found by tracing which bytes nvcuda64.dll 539.72 reads from a record this
 * project filled itself; the record is packed, so fields are not aligned.
 * Only the fields that library needs before it creates a device context are
 * written. Everything else is zero.
 *
 * The values describe the one adapter this miniport drives (AD102, as the
 * GpuArchitecture answer and OSVGPU_PCI_DEVICE_W11_04 already do). */
#ifndef OSVGPU_NVUMD_RECORD_H
#define OSVGPU_NVUMD_RECORD_H

#include <stdint.h>
#include <string.h>

#include "osvgpu/nvumd_geometry.h"

#define OSVGPU_NVUMD_RECORD_BYTES 0xac67u

#define OSVGPU_NVUMD_MAGIC 0x4e564441u         /* "ADVN" in memory */
#define OSVGPU_NVUMD_RECORD_VERSION 0x00010004u
#define OSVGPU_NVUMD_REQUEST_TAG 0x4e562a2au   /* header word 3 in a request */
#define OSVGPU_NVUMD_REPLY_TAG 0x4e564b4du     /* header word 3 in a reply */

/* Header words. */
#define OSVGPU_NVUMD_OFF_MAGIC 0x0000u
#define OSVGPU_NVUMD_OFF_VERSION 0x0004u
#define OSVGPU_NVUMD_OFF_SIZE 0x0008u
#define OSVGPU_NVUMD_OFF_TAG 0x000cu
#define OSVGPU_NVUMD_OFF_STATUS 0x0010u        /* reply: 1 */

/* Chip architecture and implementation, looked up by the library in its own
 * chip table. */
#define OSVGPU_NVUMD_OFF_ARCHITECTURE 0x00e8u
#define OSVGPU_NVUMD_OFF_IMPLEMENTATION 0x00ecu
#define OSVGPU_NVUMD_ARCHITECTURE_ADA 0x190u
#define OSVGPU_NVUMD_IMPLEMENTATION_AD102 0x2u

/* Engine nodes: up to 31 entries of 0x1c bytes and a count, and one flags
 * word per node in entries of 0x110 bytes. The library wants a node of type 1
 * whose flags have bit 0x20 and not bit 0x04. The word at +0x14 of a node
 * entry asks for hardware queues (D3DDDI_CREATECONTEXTFLAGS::HwQueueSupported),
 * which this miniport does not have, so it stays zero. */
#define OSVGPU_NVUMD_OFF_NODE_FLAGS 0x150cu
#define OSVGPU_NVUMD_NODE_FLAGS_STRIDE 0x110u
#define OSVGPU_NVUMD_OFF_NODES 0x5545u
#define OSVGPU_NVUMD_NODE_STRIDE 0x1cu
#define OSVGPU_NVUMD_NODE_OFF_TYPE 0x0cu
#define OSVGPU_NVUMD_NODE_OFF_HW_QUEUE 0x14u
#define OSVGPU_NVUMD_OFF_NODE_COUNT 0x58b5u
#define OSVGPU_NVUMD_NODE_TYPE_RENDER 1u
#define OSVGPU_NVUMD_NODE_FLAGS_RENDER 0x60u

#define OSVGPU_NVUMD_OFF_GPU_COUNT 0x35fcu

/* GR geometry (card #601, nvcuda64 539.72 parser at +0x430760). The TPC
 * count sizes the context: the library sends roundup(TPCs * 2, 2) / 2 as
 * the data word of method 0x2ec, which the host rejects when it is 0. A
 * nonzero GPC count makes the library ask GPU_GET_FERMI_GPC_INFO and, per
 * GPC, GPU_GET_FERMI_TPC_INFO (nvumd_escape.h). Both come from the host
 * (osvgpu_nvumd_record_set_geometry()). */
#define OSVGPU_NVUMD_OFF_GPC_COUNT 0x024du
#define OSVGPU_NVUMD_OFF_TPC_COUNT 0x025du

/* The classes the adapter offers: a count and that many class numbers. The
 * library refuses an adapter without a compute class it knows, and then
 * without a GPFIFO channel class (card #600: cuInit returns 100 without
 * either; the other ids do not change its path up to cuCtxCreate). The list
 * names the classes this host gives us. */
#define OSVGPU_NVUMD_OFF_CLASS_COUNT 0x9955u
#define OSVGPU_NVUMD_OFF_CLASSES 0x9959u

/* Read by cuDeviceGetName and cuDeviceTotalMem (card #595, measured with
 * marker values on c01); osvgpu_nvumd_record_set_device() writes them.
 * Device name: UTF-16, NUL-terminated, at most 63 characters (the library
 * returns 63 of a longer string). Total memory: u64, in bytes. */
#define OSVGPU_NVUMD_OFF_DEVICE_NAME 0xab77u
#define OSVGPU_NVUMD_DEVICE_NAME_CHARS 64u
#define OSVGPU_NVUMD_OFF_TOTAL_MEMORY 0x9925u
/* The host sends this miniport no name string, so the record names the vGPU
 * type the miniport is built for. */
#define OSVGPU_NVUMD_DEVICE_NAME_FALLBACK "NVIDIA RTX 6000 Ada-6Q"

static const uint32_t osvgpu_nvumd_classes[] = {
    0x0080u, /* device */
    0x2080u, /* subdevice */
    0x90f1u, /* address space */
    0xc56fu, /* GPFIFO channel (AMPERE_CHANNEL_GPFIFO_A, as the host allocates) */
    0xc7b5u, /* copy (AMPERE_DMA_COPY_B, as the host allocates) */
    0xc997u, /* 3D */
    0xc9c0u, /* compute */
    0xc9b7u, /* video encode */
};
#define OSVGPU_NVUMD_CLASS_COUNT \
    ((uint32_t)(sizeof(osvgpu_nvumd_classes) / sizeof(osvgpu_nvumd_classes[0])))

static inline uint32_t osvgpu_nvumd_get32(const uint8_t *record, uint32_t offset)
{
    uint32_t value;
    memcpy(&value, record + offset, sizeof(value));
    return value;
}

static inline void osvgpu_nvumd_put32(uint8_t *record, uint32_t offset,
                                      uint32_t value)
{
    memcpy(record + offset, &value, sizeof(value));
}

/* Fills all OSVGPU_NVUMD_RECORD_BYTES bytes of `record`. */
static inline void osvgpu_nvumd_record_fill(uint8_t *record)
{
    uint32_t i;
    memset(record, 0, OSVGPU_NVUMD_RECORD_BYTES);
    osvgpu_nvumd_put32(record, OSVGPU_NVUMD_OFF_MAGIC, OSVGPU_NVUMD_MAGIC);
    osvgpu_nvumd_put32(record, OSVGPU_NVUMD_OFF_VERSION,
                       OSVGPU_NVUMD_RECORD_VERSION);
    osvgpu_nvumd_put32(record, OSVGPU_NVUMD_OFF_SIZE, OSVGPU_NVUMD_RECORD_BYTES);
    osvgpu_nvumd_put32(record, OSVGPU_NVUMD_OFF_TAG, OSVGPU_NVUMD_REPLY_TAG);
    osvgpu_nvumd_put32(record, OSVGPU_NVUMD_OFF_STATUS, 1u);
    osvgpu_nvumd_put32(record, OSVGPU_NVUMD_OFF_ARCHITECTURE,
                       OSVGPU_NVUMD_ARCHITECTURE_ADA);
    osvgpu_nvumd_put32(record, OSVGPU_NVUMD_OFF_IMPLEMENTATION,
                       OSVGPU_NVUMD_IMPLEMENTATION_AD102);
    osvgpu_nvumd_put32(record, OSVGPU_NVUMD_OFF_NODE_FLAGS,
                       OSVGPU_NVUMD_NODE_FLAGS_RENDER);
    osvgpu_nvumd_put32(record, OSVGPU_NVUMD_OFF_GPU_COUNT, 1u);
    osvgpu_nvumd_put32(record,
                       OSVGPU_NVUMD_OFF_NODES + OSVGPU_NVUMD_NODE_OFF_TYPE,
                       OSVGPU_NVUMD_NODE_TYPE_RENDER);
    osvgpu_nvumd_put32(record, OSVGPU_NVUMD_OFF_NODE_COUNT, 1u);
    osvgpu_nvumd_put32(record, OSVGPU_NVUMD_OFF_CLASS_COUNT,
                       OSVGPU_NVUMD_CLASS_COUNT);
    for (i = 0; i < OSVGPU_NVUMD_CLASS_COUNT; ++i)
        osvgpu_nvumd_put32(record, OSVGPU_NVUMD_OFF_CLASSES + i * 4u,
                           osvgpu_nvumd_classes[i]);
}

/* Writes the device name (ASCII, widened to UTF-16, cut to 63 characters)
 * and the total memory in bytes into a record osvgpu_nvumd_record_fill()
 * made. */
static inline void osvgpu_nvumd_record_set_device(uint8_t *record,
    const char *name, uint64_t total_memory_bytes)
{
    uint8_t *out = record + OSVGPU_NVUMD_OFF_DEVICE_NAME;
    uint32_t i;
    for (i = 0; name[i] != '\0' && i + 1u < OSVGPU_NVUMD_DEVICE_NAME_CHARS; ++i) {
        out[i * 2u] = (uint8_t)name[i];
        out[i * 2u + 1u] = 0;
    }
    out[i * 2u] = 0;
    out[i * 2u + 1u] = 0;
    memcpy(record + OSVGPU_NVUMD_OFF_TOTAL_MEMORY, &total_memory_bytes,
           sizeof(total_memory_bytes));
}

/* Writes the host's GR geometry into a record osvgpu_nvumd_record_fill()
 * made. The miniport refuses the record when it has no geometry, so these
 * fields are never sent as zero. */
static inline void osvgpu_nvumd_record_set_geometry(uint8_t *record,
    const osvgpu_nvumd_geometry *geometry)
{
    osvgpu_nvumd_put32(record, OSVGPU_NVUMD_OFF_GPC_COUNT, geometry->gpc_count);
    osvgpu_nvumd_put32(record, OSVGPU_NVUMD_OFF_TPC_COUNT, geometry->num_tpc);
}

#endif
