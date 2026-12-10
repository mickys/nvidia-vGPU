/* WDDM 2.9 miniport and the first bounded RPC exchange. */
#include <ntifs.h>
#include <dispmprt.h>
#include "osvgpu/escape.h"
#include "osvgpu/nvumd_escape.h"
#include "osvgpu/ringlog.h"
#include "osvgpu/umd_protocol.h"
#include "osvgpu/nvumd_record.h"
#include "osvgpu/wire.h"
#include "osvgpu/rpc_poll.h"
#include "osvgpu/draw.h"
#include "osvgpu/spirv_graphics.h"
#include "osvgpu/wddm_compute_general.h"
#include "osvgpu/wddm_compute_store_profile.h"
#include "osvgpu/texture.h"
#include "osvgpu/nvumd_alloc.h"
#include "../osvgpu_rgba8_4x_resolve.h"
#if OSVGPU_INTERNAL_TESSELLATION_DRAW
#include "../osvgpu_tessellation_draw.h"
#endif

#if OSVGPU_WDDM_COMMAND_COMPUTE_TILE == OSVGPU_WDDM_COMMAND_READBACK_D16
#error "Compute tiles and D16 readback require distinct WDDM commands"
#endif

#ifndef OSVGPU_INTERNAL_SAME_BOOT_ADOPT
#define OSVGPU_INTERNAL_SAME_BOOT_ADOPT 1
#endif
#if defined(OSVGPU_INTERNAL_SAME_BOOT_KEEP_SESSION) && OSVGPU_INTERNAL_SAME_BOOT_KEEP_SESSION
#error "Card #393 arms A and B are retired: OSVGPU_INTERNAL_SAME_BOOT_ADOPT=1 is arm C"
#endif

#define OSVGPU_ROOT_CLIENT 0xc1d00001u
#if OSVGPU_INTERNAL_NV_MGMT_ESCAPES
#define OSVGPU_NVML_CLIENT_BASE 0xc1f00000u
static volatile LONG64 osvgpu_wddm_nvml_client_sequence;
#endif

#if OSVGPU_INTERNAL_SAME_BOOT_ADOPT
/* Card #393: a driver restart in the same Windows boot adopts the RPC rings
 * the previous driver instance published (notes/driver-restart-same-boot-
 * 20261130.md). The host keeps the old ring descriptors after an unload and
 * ignores new ones (#197), so the next start reuses the old pages as they are.
 * The descriptors carry IN_PAGE: the live ring positions are in the pages
 * (put at +8, get at +12), which stay allocated for the rest of the boot.
 * Windows will not map RAM as I/O space (an earlier build got 0xc000009a from
 * MmMapIoSpace on these PFNs), so the record keeps the old kernel mappings,
 * which outlive the driver image, and the new start checks each one against
 * its PFN before use.
 *
 * Arm C. The host refuses any RPC on the old rings once function 47 has been
 * accepted ("RPC RINGs are not valid", G03 arm A), so StopDevice sends no
 * function 47. Without it the host keeps processing the adopted rings, but the
 * old RM session is still alive: guest info is answered 0x40 ("already
 * initialized", accepted as before) and a second ALLOC_ROOT of 0xc1d00001 is a
 * duplicate, 0xff100004 (G03 arm B). StopDevice therefore frees the root
 * client, which frees every RM object below it, and the next start frees it
 * again if StopDevice could not, before it allocates the root afresh. */
typedef struct {
    ULONGLONG send, recv;
} osvgpu_wddm_ring_pair;

/* Accept only a format this reader implements. Bump when the record or
 * retained transport changes incompatibly. Package versions may share a format. */
#define OSVGPU_ADOPT_RECORD_VERSION 4u
#define OSVGPU_ADOPT_MODE 3u /* Arm C: no function 47; the root client freed or not. */

typedef struct {
    ULONG page_bytes, ring_bytes, entry_bytes;
    ULONG send_pages, recv_pages, message_pages;
    ULONG message_lo_offset, message_hi_offset, put_offset, get_offset;
    ULONG desc_valid, desc_in_page;
    ULONG rpc_version, rpc_header_bytes, rpc_signature, rpc_free, rpc_free_bytes;
    ULONG root_client, vgx_major, vgx_minor;
} osvgpu_wddm_adopt_layout;

static const osvgpu_wddm_adopt_layout osvgpu_wddm_adopt_layout_v4 = {
    PAGE_SIZE, OSVGPU_RING_BYTES, OSVGPU_RING_ENTRY_BYTES,
    1, 1, 1, 0, 4, 8, 12, OSVGPU_DESC_VALID, OSVGPU_DESC_IN_PAGE,
    OSVGPU_RPC_VERSION_V03_00, OSVGPU_RPC_HEADER_BYTES, OSVGPU_RPC_SIGNATURE,
    OSVGPU_FN_FREE, OSVGPU_FREE_MESSAGE, OSVGPU_ROOT_CLIENT,
    OSVGPU_VGX_MAJOR_535, OSVGPU_VGX_MINOR_535,
};

typedef struct {
    ULONG version, flags;
    uint64_t send_pfn, recv_pfn, message_pfn;
    uint64_t send_va, recv_va, message_va;
    ULONG send_put, recv_put; /* At rest when written: put == get on both. */
    ULONG rpc_sequence; /* Runtime counter before the 0x1000 wire bias. */
    ULONG session_state; /* 0: StopDevice freed the root client; else RM's refusal. */
    osvgpu_wddm_adopt_layout layout;
} osvgpu_wddm_adopt_record;
_Static_assert(sizeof(osvgpu_wddm_adopt_layout) == 80, "Adopt transport layout");
_Static_assert(offsetof(osvgpu_wddm_adopt_record, layout) == 72, "Adopt layout offset");
_Static_assert(sizeof(osvgpu_wddm_adopt_record) == 152, "Adopt record layout");

/* RingAdoptTrace: what the last start decided about inherited rings. */
enum {
    OSVGPU_ADOPT_NONE = 0,           /* No valid descriptors: cold ring setup. */
    OSVGPU_ADOPT_DONE = 1,           /* The old rings were adopted. */
    OSVGPU_ADOPT_NO_RECORD = 2,      /* No record, or it could not be read and deleted. */
    OSVGPU_ADOPT_BAD_RECORD = 3,     /* Wrong size, type, version, mode or PFNs. */
    OSVGPU_ADOPT_DESCRIPTORS = 4,    /* BAR0 descriptors do not name the record's pages. */
    OSVGPU_ADOPT_MAPPING = 5,        /* A kept mapping no longer maps its PFN. */
    OSVGPU_ADOPT_POSITIONS = 6,      /* Ring positions out of range or not at rest. */
    OSVGPU_ADOPT_CONTEXT = 7,        /* Not at PASSIVE_LEVEL, or no instance ID. */
    OSVGPU_ADOPT_MESSAGE_ENTRY = 8,  /* Retained send entry names a different message. */
    OSVGPU_ADOPT_FREE_REPLY = 9,     /* Record does not match the retained FREE reply. */
};

/* SessionResumeTrace bits 32..39: how the start re-created the root client. */
enum {
    OSVGPU_RESUME_DIRECT = 1,        /* StopDevice had freed it: ALLOC_ROOT only. */
    OSVGPU_RESUME_FREED_AT_START = 2, /* StopDevice had not: free, then ALLOC_ROOT. */
    OSVGPU_RESUME_RETRIED = 3,       /* ALLOC_ROOT refused after all: free, retry once. */
};

/* Serialize read/delete and invalidate/RPC/write across adapter contexts.
 * A kernel mutex keeps the registry calls at PASSIVE_LEVEL. */
static KMUTEX osvgpu_wddm_unload_mutex;
#endif

#define OSVGPU_WDDM_TAG '2gvO'
#define OSVGPU_PREEMPT_RECORDS 256u
/* Version 1 is a pointer-free, append-only snapshot. state: empty, writing,
 * published, reader-pinned. No slot is ever reused during an adapter life. */
typedef struct {
    volatile LONG state;
    ULONG event;
    ULONGLONG sequence;
    ULONGLONG time_ticks;
    ULONGLONG call_id;
    ULONGLONG request_generation;
    ULONGLONG completed_fence;
    ULONG request_fence;
    ULONG status;
    ULONG irql;
    ULONG reserved;
} osvgpu_preempt_record;

typedef struct {
    ULONG version, record_count;
    ULONGLONG instance_id;
    volatile LONG next_index, enabled, stopped, lost;
    volatile LONG overflow, inflight;
    DECLSPEC_ALIGN(8) volatile LONG64 next_call_id;
    osvgpu_preempt_record records[OSVGPU_PREEMPT_RECORDS];
} osvgpu_preempt_capture;

enum { OSVGPU_PRE_ACCEPT = 1, OSVGPU_PRE_SELECT,
    OSVGPU_PRE_SYNC_RETURN, OSVGPU_PRE_DMA_SAMPLE,
    OSVGPU_PRE_DMA_NOTIFY_BEFORE, OSVGPU_PRE_DMA_NOTIFY_AFTER,
    OSVGPU_PRE_DMA_QUEUE_DPC, OSVGPU_PRE_NOTIFY_BEFORE,
    OSVGPU_PRE_NOTIFY_AFTER, OSVGPU_PRE_QUEUE_DPC,
    OSVGPU_PRE_DPC_ENTRY, OSVGPU_PRE_DPC_MISSING,
    OSVGPU_PRE_NOTIFY_DPC_BEFORE, OSVGPU_PRE_NOTIFY_DPC_AFTER };
#define OSVGPU_WDDM_DEVICE_TAG 'dvgO'
#define OSVGPU_WDDM_CONTEXT_TAG 'cvgO'
#define OSVGPU_WDDM_RESOURCE_TAG 'rvgO'
#define OSVGPU_WDDM_ALLOCATION_TAG 'avgO'
#define OSVGPU_WDDM_PROCESS_TAG 'pvgO'
#define OSVGPU_WDDM_ALLOCATION_LIST_SIZE 64u
#define OSVGPU_WDDM_PATCH_LIST_SIZE      128u
#define OSVGPU_WDDM_DEVICE_MAGIC 0x4456474fu
#define OSVGPU_WDDM_CONTEXT_MAGIC 0x4356474fu
#define OSVGPU_WDDM_PROCESS_MAGIC 0x5056474fu
#define OSVGPU_WDDM_DMA_PRIVATE_MAGIC 0x4d445647u
#define OSVGPU_RPC_PAGE_COUNT 3u
#define OSVGPU_VSYNC_PERIOD_100NS 166667ll
/* EDID detailed timing uses a 40 MHz pixel clock over 800x600's 1056 x 628. */
#define OSVGPU_EDID_PIXEL_RATE 40000000u
#define OSVGPU_EDID_VSYNC_PERIOD_100NS 165792ll
#include "osvgpu_wddm_modes.inc"
/* The frame buffer the miniport reports: the local-memory segment and the
 * total memory in NVIDIA's adapter record (card #595). */
#define OSVGPU_WDDM_FRAMEBUFFER_BYTES (6ull * 1024 * 1024 * 1024)
/* The framebuffer asked of ramfb (osvgpu_wddm_ramfb.inc). */
#define OSVGPU_WDDM_POST_TARGET_WIDTH 1280u
#define OSVGPU_WDDM_POST_TARGET_HEIGHT 800u
/* Card #597: let a parsed NVIDIA (NVDA) GPFIFO list reach the channel. Off
 * until the channel has NVIDIA's engine objects (card #598). */
#ifndef OSVGPU_INTERNAL_NVUMD_SUBMIT
#define OSVGPU_INTERNAL_NVUMD_SUBMIT 0
#endif
/* Claim GPU virtual addressing and GPU-MMU (D3D12 step 1, card #26). */
#ifndef OSVGPU_INTERNAL_GPUMMU
#define OSVGPU_INTERNAL_GPUMMU 0
#endif
#ifndef OSVGPU_INTERNAL_GPUVA_OVERLAP_PROBE
#define OSVGPU_INTERNAL_GPUVA_OVERLAP_PROBE 0
#endif
#if OSVGPU_INTERNAL_GPUMMU && OSVGPU_NVUMD_ALLOC_MAX_PAGES > OSVGPU_TRANSPORT_MAX_PAGES
#error OSVGPU_TRANSPORT_MAX_PAGES must cover OSVGPU_NVUMD_ALLOC_MAX_PAGES (card 602)
#endif
#if OSVGPU_INTERNAL_GPUVA_OVERLAP_PROBE && !OSVGPU_INTERNAL_GPUMMU
#error OSVGPU_INTERNAL_GPUVA_OVERLAP_PROBE needs OSVGPU_INTERNAL_GPUMMU
#endif
/* Card #600: a process's virtual channel binds its compute object on
 * subchannel 1 before any context runs on it (osvgpu_wddm_bind_virtual_compute).
 * NVIDIA's CUDA library sends compute methods there without a SET_OBJECT. */
#ifndef OSVGPU_INTERNAL_COMPUTE_BIND
#define OSVGPU_INTERNAL_COMPUTE_BIND 0
#endif
#if OSVGPU_INTERNAL_COMPUTE_BIND && !OSVGPU_INTERNAL_GPUMMU
#error OSVGPU_INTERNAL_COMPUTE_BIND needs OSVGPU_INTERNAL_GPUMMU
#endif
/* Card #606: with the compute bind, a virtual channel also gets an
 * AMPERE_DMA_COPY_B object bound on subchannel 4, where NVIDIA's CUDA library
 * sends copy-engine methods without a SET_OBJECT (osvgpu_wddm_alloc_virtual_ce).
 * On by default with OSVGPU_INTERNAL_COMPUTE_BIND; 0 only for the replay's
 * revert control. */
#ifndef OSVGPU_INTERNAL_VIRTUAL_CE
#define OSVGPU_INTERNAL_VIRTUAL_CE OSVGPU_INTERNAL_COMPUTE_BIND
#endif
#if OSVGPU_INTERNAL_VIRTUAL_CE && !OSVGPU_INTERNAL_COMPUTE_BIND
#error OSVGPU_INTERNAL_VIRTUAL_CE needs OSVGPU_INTERNAL_COMPUTE_BIND
#endif
/* Card #603: a CUDA context's other connections each get a channel of their
 * own in the process's TSG, and an NVDA packet's entry k goes to channel k.
 * Off: a packet of more than one connection is refused (card #597). */
#ifndef OSVGPU_INTERNAL_NVUMD_CONNECTIONS
#define OSVGPU_INTERNAL_NVUMD_CONNECTIONS 0
#endif
#if OSVGPU_INTERNAL_NVUMD_CONNECTIONS && \
    (!OSVGPU_INTERNAL_GPUMMU || !OSVGPU_INTERNAL_COMPUTE_BIND || \
     !OSVGPU_INTERNAL_NVUMD_SUBMIT)
#error OSVGPU_INTERNAL_NVUMD_CONNECTIONS needs GPUMMU, COMPUTE_BIND and NVUMD_SUBMIT
#endif
/* Card #604: a virtual packet whose channel the host faulted. On: the RC error
 * notification the host writes in our notifier page while a virtual packet is
 * the head is reported as DMA_FAULTED at once, not as an engine timeout at the
 * head deadline, and a context whose channel a reset took is lost for good.
 * Off: the deadline alone, and a context runs again once its process's channel
 * is made again. */
#ifndef OSVGPU_INTERNAL_VIRTUAL_FAULTS
#define OSVGPU_INTERNAL_VIRTUAL_FAULTS 0
#endif
#if OSVGPU_INTERNAL_VIRTUAL_FAULTS && !OSVGPU_INTERNAL_GPUMMU
#error OSVGPU_INTERNAL_VIRTUAL_FAULTS needs GPUMMU
#endif
#if OSVGPU_INTERNAL_GPUMMU
#include "osvgpu_wddm_gpummu.inc"
#if OSVGPU_INTERNAL_NVUMD_SUBMIT
enum osvgpu_mapping_event { OsGpuMap = 1, OsGpuUnmap, OsGpuRelease };
typedef struct osvgpu_mapping_record {
    ULONGLONG ordinal, address, last_submit;
    ULONG pages, vas, reservation, memory, fence, operation;
    NTSTATUS status;
    ULONG reserved;
} osvgpu_mapping_record;

typedef struct osvgpu_submit_trace {
    ULONGLONG ordinal, fence_address;
    ULONG fence_id, fence_value, vas, channel, work_token;
    ULONG ce_object, ce_instance, ce_state;
} osvgpu_submit_trace;

/* Host RM owns the page directory. The context share is the handle
 * supplied in the channel allocation request that selects its address space. */
typedef struct osvgpu_channel_binding {
    ULONGLONG ordinal;
    ULONG channel, work_token, vas, context_share, tsg, reserved;
} osvgpu_channel_binding;

typedef struct osvgpu_binding_history {
    ULONG version, record_bytes;
    ULONGLONG count;
    osvgpu_channel_binding records[256];
} osvgpu_binding_history;

typedef struct osvgpu_submit_history {
    ULONG version, record_bytes;
    ULONGLONG count;
    osvgpu_submit_trace records[256];
} osvgpu_submit_history;

#define OSVGPU_WATCH_VA_START 0x500c00000ULL
#define OSVGPU_WATCH_VA_END   0x500e00000ULL
#define OSVGPU_MAPPING_FIRST_RECORDS 64u
#define OSVGPU_MAPPING_RECENT_RECORDS 192u

typedef struct osvgpu_mapping_history {
    ULONG version, record_bytes;
    ULONGLONG count;
    osvgpu_mapping_record records[OSVGPU_MAPPING_FIRST_RECORDS + OSVGPU_MAPPING_RECENT_RECORDS];
} osvgpu_mapping_history;

/* Card #607: unmaps and releases made while a virtual packet is the started,
 * unretired head on the same process's channel, and the first time of each
 * event around them. Every time is osvgpu_wddm_head_time's clock (interrupt
 * time, 100 ns); the export adds that clock and system time (UTC, 100 ns) read
 * together, so a decoder can place the events against host times. Written
 * under graphics_submit_lock. Trace only: nothing reads it back. */
enum osvgpu_busy_event {
    OsBusyOverdue = 0,     /* a virtual head's first escalation (deadline) */
    OsBusyChannelError,    /* the notifier showed a channel error (#604) */
    OsBusyReset,           /* a scheduler reset found a virtual head active */
    OsBusyResetFree,       /* a reset freed a virtual packet's channel */
    OsBusyDestroyContext,  /* a virtual context was destroyed */
    OsBusyDestroyProcess,  /* DestroyProcess unlisted a process */
    OsBusySpaceClose,      /* a space was closed (last process reference) */
    OsBusySpaceFailed,     /* a failed update dropped a space */
    OsBusySpaceForget,     /* the device forgot every space */
    OsBusyWatchedUnmap,    /* an unmap or release in [WATCH_VA_START, END) */
    OsBusyEventCount
};

typedef struct osvgpu_busy_event_record {
    ULONGLONG first_time; /* 0: never */
    ULONGLONG detail;     /* per event; see the decoder notes */
    ULONGLONG aux;
    ULONG count;
    ULONG head_ordinal;   /* the head packet's accept ordinal, 0 if none */
} osvgpu_busy_event_record;

/* Where an unmap or release came from (osvgpu_busy_trace.first_origin). */
enum {
    OsBusyOriginNone = 0,
    OsBusyOriginLeaf,      /* a VidMm leaf update */
    OsBusyOriginFailure,   /* the space dropped after a failed update */
    OsBusyOriginClose,     /* the space closed */
};

typedef struct osvgpu_busy_trace {
    ULONG version, record_bytes;     /* record_bytes: one events[] entry */
    ULONGLONG anchor_time, anchor_utc;
    ULONGLONG unmaps, releases;      /* while busy */
    ULONGLONG first_time, first_address;
    ULONG first_pages, first_operation;
    ULONG head_fence, head_ordinal;  /* the head at the first busy operation */
    ULONG first_origin, first_vas;
    ULONGLONG first_mapping_ordinal; /* its GpuVaMappingHistoryTrace ordinal */
    ULONGLONG last_time, last_address;
    ULONGLONG watched_busy;          /* busy operations in the watched range */
    osvgpu_busy_event_record events[OsBusyEventCount];
} osvgpu_busy_trace;

/* The first virtual packets SubmitCommandVirtual accepted, by accept ordinal. */
#define OSVGPU_PACKET_TIMING_RECORDS 16u
enum { OsPacketStartRefused = 1u };
typedef struct osvgpu_packet_timing {
    ULONGLONG accept_time, start_time, retire_time; /* 0: not (yet) */
    ULONGLONG mapping_ordinal; /* mapping_history.count at accept */
    ULONG ordinal, fence_id;   /* accept ordinal (from 1), SubmissionFenceId */
    ULONG start_ordinal, flags; /* GpuVaFenceHistoryTrace ordinal at start */
} osvgpu_packet_timing;

typedef struct osvgpu_packet_timings {
    ULONG version, record_bytes;
    ULONGLONG count; /* virtual packets accepted, all of them */
    ULONGLONG anchor_time, anchor_utc;
    osvgpu_packet_timing records[OSVGPU_PACKET_TIMING_RECORDS];
} osvgpu_packet_timings;

C_ASSERT(sizeof(osvgpu_busy_event_record) == 32);
C_ASSERT(FIELD_OFFSET(osvgpu_busy_trace, events) == 112);
C_ASSERT(sizeof(osvgpu_busy_trace) == 112 + 32 * OsBusyEventCount);
C_ASSERT(sizeof(osvgpu_packet_timing) == 48);
C_ASSERT(FIELD_OFFSET(osvgpu_packet_timings, records) == 32);
C_ASSERT(sizeof(osvgpu_packet_timings) == 32 + 48 * OSVGPU_PACKET_TIMING_RECORDS);
static ULONGLONG osvgpu_wddm_head_time(void);

static void osvgpu_wddm_trace_mapping(void *context, ULONG operation,
    ULONGLONG address, ULONG pages, ULONG reservation, ULONG memory,
    NTSTATUS status);
#define OSVGPU_TRACE_MAPPING osvgpu_wddm_trace_mapping
#endif
#include "osvgpu_wddm_gpuva.inc"
#endif
#define OSVGPU_DXGK_DRIVERCAPS_WDDM1_2_BYTES 0x220u

/* Preserve the known driver-capability ABI offsets across interface versions. */
#if DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_6
C_ASSERT(FIELD_OFFSET(DXGK_DRIVERCAPS, HybridDiscrete) == 0x21f);
#if DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_9
C_ASSERT(sizeof(DXGK_DRIVERCAPS) == 0x250);
#else
C_ASSERT(sizeof(DXGK_DRIVERCAPS) == 0x248);
#endif
#endif

static volatile LONG osvgpu_wddm_start_attempt_id;
static volatile LONG osvgpu_wddm_mode_failure_count;
static volatile LONG osvgpu_wddm_qai_sequence;
static volatile LONG osvgpu_wddm_query_interface_sequence;
static volatile LONG osvgpu_wddm_display_commit_count;
static volatile LONG osvgpu_wddm_source_address_count;
static volatile LONG osvgpu_wddm_adapter_trace_sequence;
static DECLSPEC_ALIGN(8) volatile LONG64 osvgpu_wddm_identity_start_sequence;
static volatile LONG osvgpu_wddm_source_visibility_count;
static volatile LONG osvgpu_wddm_update_active_path_count;
static volatile LONG osvgpu_wddm_recommend_functional_vidpn_count;
static volatile LONG osvgpu_wddm_enum_vidpn_cofunc_count;
static volatile LONG osvgpu_wddm_is_supported_vidpn_count;
static volatile LONG osvgpu_wddm_present_call_count;
static volatile LONG osvgpu_wddm_informational_etw_enabled;
static DECLSPEC_ALIGN(8) volatile LONG64 osvgpu_wddm_allocation_trace_sequence;
static volatile LONG osvgpu_wddm_recommend_monitor_modes_count;
static volatile LONG osvgpu_wddm_update_monitor_link_info_count;
static volatile LONG osvgpu_wddm_scanline_call_count;
static volatile LONG osvgpu_wddm_control_interrupt_call_count;
static volatile LONG osvgpu_wddm_power_callback_count;
static volatile LONG osvgpu_wddm_standard_allocation_call_count;
static volatile LONG osvgpu_wddm_create_allocation_call_count;
static volatile LONG osvgpu_wddm_destroy_allocation_call_count;
static volatile LONG osvgpu_wddm_open_allocation_call_count;
static volatile LONG osvgpu_wddm_allocation_callback_sequence;
static volatile LONG osvgpu_wddm_child_callback_count;
static volatile LONG osvgpu_wddm_device_descriptor_sequence;
static volatile LONG osvgpu_wddm_node_metadata_call_count;
static volatile LONG osvgpu_wddm_engine_group_call_count;
static volatile LONG osvgpu_wddm_engine_status_call_count;
static volatile LONG osvgpu_wddm_dsi_caps_call_count;
static volatile LONG osvgpu_wddm_dsi_transmission_call_count;
static volatile LONG osvgpu_wddm_dsi_reset_call_count;

static void osvgpu_wddm_record_qword(PCWSTR value, ULONGLONG data);

#define OSVGPU_WDDM_SUBMIT_QUEUE_SIZE 128u
/* In the guest the completion timer fires about 2 ms after a 1 ms request,
 * while a small packet completes within tens of microseconds. After each
 * publication a DPC waits briefly for it; the timer remains the fallback. A
 * run of such DPCs is cut off after a few milliseconds, so the processor
 * leaves DISPATCH_LEVEL until the next timer tick. */
#define OSVGPU_KICK_SPIN_100NS 600ull
#define OSVGPU_KICK_IDLE_100NS 5000ull
#define OSVGPU_KICK_BURST_100NS 200000ull
/* Processors with a completion DPC of their own; more share these. */
#define OSVGPU_KICK_PROCESSORS 64u
#define OSVGPU_HEAD_TIMEOUT_100NS 50000000ull
#define OSVGPU_HEAD_ESCALATION_ATTEMPTS 3u
typedef enum osvgpu_wddm_completion_state {
    OSVGPU_COMPLETION_POLLING,
    OSVGPU_COMPLETION_MARKERS_MATCHED,
    OSVGPU_COMPLETION_QUERY_REPORTED,
    OSVGPU_COMPLETION_WAITING_FOR_REPORT,
    OSVGPU_COMPLETION_RETIRE_ARMED,
    OSVGPU_COMPLETION_HARDWARE_TIMEOUT,
    OSVGPU_COMPLETION_PREEMPT_ARMED,
    OSVGPU_COMPLETION_TERMINAL,
    OSVGPU_COMPLETION_RESETTING
} osvgpu_wddm_completion_state;

/* Guest observations only. Posting a doorbell does not acknowledge receipt. */
typedef enum osvgpu_wddm_publication_state {
    OSVGPU_PUBLICATION_NOT_ATTEMPTED,
    OSVGPU_PUBLICATION_UNCERTAIN,
    OSVGPU_PUBLICATION_POSTED
} osvgpu_wddm_publication_state;

typedef struct osvgpu_wddm_publication {
    ULONGLONG attempt;
    osvgpu_wddm_publication_state state;
    ULONG fence, expected_gpget;
    ULONG semaphore, gpget;
    BOOLEAN sampled, matched;
} osvgpu_wddm_publication;

/* Allocations are committed to the aperture only (local memory has no commit
 * limit), so this bounds what all processes together keep resident. The shell
 * needs about 80 MiB at 1024x768; with 64 MiB, application starts stalled for
 * 40 to 60 s (card #58). The table costs one PFN per page of nonpaged pool.
 * GPU-MMU builds run NVIDIA's CUDA library, whose context alone keeps 406 MiB
 * resident; at 256 MiB the device went to ERROR_OUTOFMEMORY (card #607). They
 * get 1 GiB by default or 4 GiB with big allocations. The combined CUDA profiles select 2 GiB. One resident
 * aperture page plus its placeholder can pin two guest pages: a full 2 GiB
 * aperture can pin about 4 GiB, plus the 4 MiB x64 PFN table. */
#ifndef OSVGPU_APERTURE_PAGE_COUNT
#define OSVGPU_APERTURE_PAGE_COUNT (OSVGPU_INTERNAL_GPUMMU ? (OSVGPU_INTERNAL_APERTURE_2G ? 524288u : (OSVGPU_INTERNAL_NVUMD_BIG_ALLOC ? 1048576u : 262144u)) : \
    OSVGPU_INTERNAL_FULL_CUBE_BACKING ? 131072u : 65536u)
#endif

/* Fixed one-store qualification program from tests/spirv/compute.spvasm.
 * Keep the executable in kernel-owned backing throughout GPU execution. */
#define OSVGPU_COMPUTE_CONTROL_OFFSET 256u
#ifndef OSVGPU_INTERNAL_D3D11_COMPUTE
#define OSVGPU_INTERNAL_D3D11_COMPUTE 0
#endif
#ifndef OSVGPU_INTERNAL_PROCESS_COMPUTE
#define OSVGPU_INTERNAL_PROCESS_COMPUTE 0
#endif
#ifndef OSVGPU_INTERNAL_GENERAL_DISPATCH_BASE
#define OSVGPU_INTERNAL_GENERAL_DISPATCH_BASE 0
#endif
#ifndef OSVGPU_INTERNAL_COMPUTE_STORAGE_IMAGE
#define OSVGPU_INTERNAL_COMPUTE_STORAGE_IMAGE 0
#endif
#ifndef OSVGPU_INTERNAL_COMPUTE_IMAGE_ATOMICS
#define OSVGPU_INTERNAL_COMPUTE_IMAGE_ATOMICS 0
#endif
#define OSVGPU_COMPUTE_PROGRAM_OFFSET 768u
#define OSVGPU_COMPUTE_IMAGE_POOL_OFFSET 3072u
#ifndef OSVGPU_INTERNAL_D3D12
#define OSVGPU_INTERNAL_D3D12 0
#endif
#define OSVGPU_WDDM_REDIRECTED_KIND 9u
#define OSVGPU_WDDM_COMPUTE_KIND 4u
#define OSVGPU_WDDM_COMPUTE_GENERAL_KIND 7u
#define OSVGPU_WDDM_D16_KIND 6u
#if OSVGPU_INTERNAL_GPUMMU
#define OSVGPU_WDDM_VIRTUAL_KIND 8u
/* A process's virtual channel has a 3D object after its compute object. */
#define OSVGPU_WDDM_VIRTUAL_CHANNEL_STAGE 10u
#endif
#define OSVGPU_WDDM_D16_PATCH_ID 2u
#define OSVGPU_WDDM_D16_RELEASE 0xd1600001u
#define OSVGPU_WDDM_D16_SEMA_OFF OSVGPU_CE_DMA_SEMA_CPU
#define OSVGPU_WDDM_D16_PUSH_OFF OSVGPU_CE_DMA_OFF
C_ASSERT(OSVGPU_WDDM_D16_PUSH_OFF + OSVGPU_CE_D16_BATCH_DWORDS *
    sizeof(ULONG) <= OSVGPU_WDDM_D16_SEMA_OFF);
C_ASSERT(OSVGPU_WDDM_D16_SEMA_OFF + 16u <= PAGE_SIZE);

typedef struct osvgpu_wddm_d16_batch {
    struct osvgpu_wddm_allocation *source, *destination;
    uint32_t push[OSVGPU_CE_D16_BATCH_DWORDS];
    uint32_t entry[2];
    /* DxgkDdiPatch refused this record. The batch uses fixed host addresses
     * and DxgkDdiRender has checked it, so a record that Windows never patches
     * is complete: Windows did not call Patch for D16 submissions on the
     * RTX 6000 Ada guest (bugcheck 0x119 while submission required it). */
    BOOLEAN patch_rejected;
} osvgpu_wddm_d16_batch;
C_ASSERT(sizeof(osvgpu_wddm_d16_batch) % sizeof(ULONG) == 0);
#define OSVGPU_COMPUTE_RELEASE_VALUE 1u
/* The highest suffix a fixed handle has in the 0xc1d30000 (memory) and
 * 0xc1d90000 (reservation) families: the legacy compute push page. */
#define OSVGPU_RUNTIME_RESOURCE_HANDLE_BASE 0x22u
/* Resource objects use the 16-bit suffixes above the base. */
#define OSVGPU_RUNTIME_RESOURCE_HANDLES (0xffffu - OSVGPU_RUNTIME_RESOURCE_HANDLE_BASE)

typedef struct osvgpu_wddm_resource_handles {
    volatile LONG used[0x10000u / 32u]; /* One bit for each suffix. */
    volatile LONG cursor;
} osvgpu_wddm_resource_handles;

/* A fixed handle above the base would also be some resource's handle (#339).
 * Every fixed handle of the two families in wire.h is listed here;
 * tests/test_wddm_resource_handles.py checks that none is missing. */
#define OSVGPU_ASSERT_FIXED_HANDLE(handle) \
    C_ASSERT(((handle) & 0xffffu) <= OSVGPU_RUNTIME_RESOURCE_HANDLE_BASE)
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_SYSTEM_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_USERD_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_GPFIFO_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_PUSH_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_CE_USERD_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_CE_GPFIFO_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_CE_PUSH_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_CE_DST_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_CE_DST2_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_CE_PUSH2_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_CE_PUSH3_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_CE_PUSH4_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_CE_PUSH5_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_CE_PUSH6_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_CE_PUSH7_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_CE_PUSH8_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_CE_PUSH9_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_CE_PUSH10_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_CE_PUSH11_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_CE_PUSH12_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_CE_PUSH13_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_CE_PUSH14_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_CE_PUSH15_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_CE_PUSH16_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_CE_PUSH17_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_CE_PUSH18_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_CE_PUSH19_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_GRAPHICS_TARGET_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_COMPUTE_USERD_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_COMPUTE_GPFIFO_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_COMPUTE_PUSH_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_COMPUTE_LEGACY_USERD_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_COMPUTE_LEGACY_GPFIFO_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_COMPUTE_LEGACY_PUSH_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_VIRT_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_PUSH_VIRT_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_CE_VIRT_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_CE_PUSH_VIRT_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_CE_DST_VIRT_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_CE_DST2_VIRT_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_CE_PUSH2_VIRT_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_CE_PUSH3_VIRT_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_CE_PUSH4_VIRT_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_CE_PUSH5_VIRT_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_CE_PUSH6_VIRT_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_CE_PUSH7_VIRT_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_CE_PUSH8_VIRT_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_CE_PUSH9_VIRT_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_CE_PUSH10_VIRT_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_CE_PUSH11_VIRT_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_CE_PUSH12_VIRT_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_CE_PUSH13_VIRT_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_CE_PUSH14_VIRT_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_CE_PUSH15_VIRT_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_CE_PUSH16_VIRT_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_CE_PUSH17_VIRT_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_CE_PUSH18_VIRT_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_CE_PUSH19_VIRT_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_GPFIFO_VIRT_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_GRAPHICS_TARGET_VIRT_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_COMPUTE_GPFIFO_VIRT_H_MEMORY);
OSVGPU_ASSERT_FIXED_HANDLE(OSVGPU_COMPUTE_PUSH_VIRT_H_MEMORY);
#undef OSVGPU_ASSERT_FIXED_HANDLE
/* The capture channel's memory and reservations lie outside both families that
 * carry a runtime resource's suffix. */
#define OSVGPU_OUTSIDE_RESOURCE_FAMILIES(handle) \
    (((handle) & 0xffff0000u) != 0xc1d30000u && ((handle) & 0xffff0000u) != 0xc1d90000u)
C_ASSERT(OSVGPU_OUTSIDE_RESOURCE_FAMILIES(OSVGPU_CAPTURE_USERD_H_MEMORY));
C_ASSERT(OSVGPU_OUTSIDE_RESOURCE_FAMILIES(OSVGPU_CAPTURE_GPFIFO_H_MEMORY));
C_ASSERT(OSVGPU_OUTSIDE_RESOURCE_FAMILIES(OSVGPU_CAPTURE_PUSH_H_MEMORY));
C_ASSERT(OSVGPU_OUTSIDE_RESOURCE_FAMILIES(OSVGPU_CAPTURE_GPFIFO_VIRT_H_MEMORY));
C_ASSERT(OSVGPU_OUTSIDE_RESOURCE_FAMILIES(OSVGPU_CAPTURE_PUSH_VIRT_H_MEMORY));
C_ASSERT(OSVGPU_COMPUTE_CONTROL_OFFSET + sizeof(struct osvgpu_wddm_compute_control) <=
    OSVGPU_COMPUTE_PROGRAM_OFFSET);
C_ASSERT(OSVGPU_COMPUTE_PROGRAM_OFFSET + sizeof(osvgpu_compute_store_fixture) <= PAGE_SIZE);
C_ASSERT(OSVGPU_COMPUTE_PROGRAM_OFFSET + sizeof(osvgpu_compute_grid_fixture) <= PAGE_SIZE);
C_ASSERT(OSVGPU_COMPUTE_PROGRAM_OFFSET + sizeof(osvgpu_compute_tiled_grid_image) <= PAGE_SIZE);

typedef struct osvgpu_wddm_allocation osvgpu_wddm_allocation;

#if OSVGPU_SPIRV_RENDER_PASS_ENABLED
#define OSVGPU_WDDM_RESOLVE_KIND 5u

typedef struct osvgpu_wddm_resolve_dma {
    osvgpu_wddm_allocation *images[2];
    ULONG image_handles[2];
    ULONGLONG image_serials[2];
    struct osvgpu_rgba8_4x_resolve_state upload;
    uint32_t push[OSVGPU_C997_RESOLVE_MAX_DWORDS];
} osvgpu_wddm_resolve_dma;
#endif

#include "osvgpu_wddm_primary.inc"
#include "osvgpu_wddm_post.inc"
#if OSVGPU_INTERNAL_HW_CURSOR
#include "osvgpu_wddm_cursor.h"

typedef struct osvgpu_wddm_cursor {
    FAST_MUTEX mutex;
    volatile LONG generation;
    LONG x, y;
    BOOLEAN visible;
    struct osvgpu_cursor_image image;
    /* The POST worker owns the saved pixels. */
    struct osvgpu_cursor_under under;
} osvgpu_wddm_cursor;
#endif
#ifndef OSVGPU_DIAGNOSTIC_VA_DRAIN_TAG
#define OSVGPU_DIAGNOSTIC_VA_DRAIN_TAG 0
#endif
#if OSVGPU_DIAGNOSTIC_VA_DRAIN_TAG
#include "osvgpu_wddm_va_tags.inc"
#endif
#ifndef OSVGPU_DIAGNOSTIC_DISPLAY_LOG
#define OSVGPU_DIAGNOSTIC_DISPLAY_LOG 0
#endif
#if OSVGPU_DIAGNOSTIC_DISPLAY_LOG
#include "osvgpu_wddm_display_log.inc"
#endif

#if OSVGPU_INTERNAL_SCREEN_CAPTURE
typedef struct osvgpu_capture_probe_result {
    NTSTATUS setup_status;
    ULONG setup_stage;
    BOOLEAN transport_poisoned;
    ULONG rpc_count;
    struct {
        ULONG function, sequence, failure_step;
        BOOLEAN sampled;
        ULONG header[8];
    } rpc[OSVGPU_CAPTURE_PROBE_RPC_COUNT];
} osvgpu_capture_probe_result;
#endif

typedef struct osvgpu_wddm_compute_channel {
    ULONG vas_handle;
    ULONG tsg_handle;
    ULONG share_handle;
    ULONG channel_handle;
    ULONG class_handle;
#if OSVGPU_INTERNAL_GPUMMU
    ULONG graphics_handle; /* 0 for a compute channel */
    /* A virtual channel's FERMI_TWOD_A object (card #264): its handle, kept
     * once given; whether the channel has it now (OSVGPU_VIRTUAL_COPY_*); and
     * whether it has ever had it, so that a channel made again gets it back. */
    ULONG copy_handle;
    ULONG copy_state;
    BOOLEAN copy_wanted;
#if OSVGPU_INTERNAL_COMPUTE_BIND
    /* Whether the channel has its compute object on subchannel 1 now
     * (OSVGPU_VIRTUAL_COMPUTE_*). Cleared with copy_state. */
    ULONG compute_bind;
    ULONG compute_bind_status; /* the last bind's NTSTATUS */
    ULONG compute_bind_value;  /* the semaphore word it read last */
    ULONG compute_bind_polls;
#endif
#if OSVGPU_INTERNAL_VIRTUAL_CE
    /* The channel's AMPERE_DMA_COPY_B object (card #606): its handle, kept
     * once given; whether the channel has it now (OSVGPU_VIRTUAL_CE_*); the
     * copy-engine instance the host took (OSVGPU_VIRTUAL_CE_NO_INSTANCE if
     * none) and the last answer. Cleared with copy_state. */
    ULONG ce_handle;
    ULONG ce_state;
    ULONG ce_instance;
    ULONG ce_status;
#endif
#endif
    ULONG userd_handle;
    ULONG gpfifo_handle;
    ULONG gpfifo_virtual_handle;
    ULONG push_handle;
    ULONG push_virtual_handle;
    ULONG object_stage;
    ULONG stage;
    ULONG work_token;
    PVOID userd_page;
    PVOID gpfifo_page;
    PVOID push_page;
    ULONGLONG gpfifo_gpu_va;
    ULONGLONG push_gpu_va;
} osvgpu_wddm_compute_channel;

#if OSVGPU_INTERNAL_NVUMD_CONNECTIONS
#include "osvgpu/nvumd_context.h"
/* A CUDA context's other connections (card #603): channel k + 1 of its NVDA
 * packets is extra[k]. Each is a channel of the process's TSG, in its address
 * space and subcontext, made and freed by the context; it never owns the TSG
 * (object_stage 0). Listed in its process under escape_mutex. */
typedef struct osvgpu_wddm_nvumd_connections {
    LIST_ENTRY link;
    ULONG others; /* listed in the context's 0xDC1 blob */
    ULONG count;  /* extra[] entries that may have anything at the host */
    ULONG expected_get[OSVGPU_NVUMD_CONTEXT_MAX_OTHERS];
    osvgpu_wddm_compute_channel extra[OSVGPU_NVUMD_CONTEXT_MAX_OTHERS];
} osvgpu_wddm_nvumd_connections;
#endif

typedef struct osvgpu_wddm_submit_packet {
    osvgpu_wddm_post_frame frame; /* what the framebuffer copy learns from it */
    osvgpu_wddm_compute_channel *compute_channel;
#if OSVGPU_INTERNAL_NVUMD_CONNECTIONS
    /* A virtual packet's other connections' channels, or NULL. Read only
     * for OSVGPU_WDDM_VIRTUAL_KIND. */
    osvgpu_wddm_nvumd_connections *connections;
#endif
    ULONGLONG deadline;
    ULONG fence_id;
    ULONG dma_bytes;
    ULONG has_textures;
    ULONG diagnostic_kind;
    /* The DMA buffer's number (see note_dma_use); 0 when it is not known. */
    ULONGLONG dma_epoch;
#if OSVGPU_INTERNAL_GPUMMU
    /* A refused virtual submission's fence, completed with this packet. */
    ULONG skipped_fence;
#if OSVGPU_INTERNAL_NVUMD_SUBMIT_GUARD
    BOOLEAN nvumd_packet;
    ULONGLONG nvumd_device_id;
#endif
#if OSVGPU_INTERNAL_NVUMD_SUBMIT
    /* Its accept ordinal (osvgpu_packet_timings), 0 for others (#607). */
    ULONG timing_ordinal;
#endif
#endif
    struct osvgpu_texture_pools textures;
#if OSVGPU_SPIRV_RENDER_PASS_ENABLED
    osvgpu_wddm_allocation *resolve_images[2];
    struct osvgpu_rgba8_4x_resolve_state resolve_upload;
#endif
    UCHAR dma[OSVGPU_GRAPHICS_SEMA_CPU_OFF];
} osvgpu_wddm_submit_packet;

/* Versioned REG_BINARY layout for WddmAsyncTerminalTimeoutTrace. */
typedef struct {
    ULONG version;
    ULONG timeout_count;
    ULONGLONG interrupt_time_100ns;
    ULONGLONG pending_fence;
    ULONGLONG completed_fence;
    ULONG poll_count;
    ULONG semaphore;
    ULONG gpget;
    ULONG expected_gpget;
    ULONG queue_depth;
    ULONG queue_high_water;
    ULONG submit_active;
    ULONG last_submit_status;
} osvgpu_wddm_timeout_snapshot;

/* StopDevicePreemptReceiptTrace is separate from the dump callback ABI.
 * "fence" is the pending request at first Stop; "report_fence" is the
 * selected notification already outside the lock when report_inflight=1.
 * Neither field proves scheduler settlement or host retirement. The capture
 * time distinguishes this first snapshot from persistent values left by an
 * earlier Stop. Correlate it with StopDeviceStatusTrace and the later
 * StopDeviceTime100nsTrace; registry writes are not atomic as a group. */
typedef struct {
    ULONG version;
    ULONG pending;
    ULONG fence;
    ULONG report_inflight;
    ULONG report_fence;
    ULONG reserved;
    ULONGLONG capture_time_100ns;
    ULONGLONG publication_attempt;
    ULONG publication_state;
    ULONG publication_fence;
    ULONG queue_depth;
} osvgpu_wddm_stop_preempt_receipt;

#include "osvgpu_wddm_va_history.inc"

#ifndef OSVGPU_INTERNAL_SHARED_MAP_TRACE
#define OSVGPU_INTERNAL_SHARED_MAP_TRACE 0
#endif
#if OSVGPU_INTERNAL_SHARED_MAP_TRACE
#include "osvgpu_wddm_shared_trace.inc"
#endif
typedef struct osvgpu_wddm_rpc_failure {
    ULONG version, step, function, sequence, length, send_put, send_get, waited_us;
    ULONG reply[16]; /* The message page then: 8 header words, 8 payload words. */
    /* Since version 2 (card #203): see osvgpu_wddm_failure_stamp. */
    ULONG start_attempt, reserved;
    ULONGLONG time_100ns;
} osvgpu_wddm_rpc_failure;
_Static_assert(sizeof(osvgpu_wddm_rpc_failure) == 112, "RpcFailureTrace layout");

typedef struct osvgpu_wddm_adapter {
    osvgpu_preempt_capture preempt_capture;
    PDEVICE_OBJECT physical_device;
    ULONG source_address_trace_id;
    ULONG source_identity_chars; /* Immutable after AddDevice. */
    WCHAR source_identity_instance[200]; /* MAX_DEVICE_ID_LEN, including NUL. */
    DECLSPEC_ALIGN(8) volatile LONG64 source_identity_start;
    DXGKRNL_INTERFACE dxgk;
    PVOID bar0;
    ULONG bar0_length;
    PHYSICAL_ADDRESS bar0_physical;
    ULONG pci_bar0[2];
    PVOID send_page;
    PVOID recv_page;
    PVOID message_page;
    uint64_t send_pfn;
    uint64_t recv_pfn;
    PVOID system_memory_page;
    PVOID destination_page;
    PVOID ce_userd_page;
    PVOID ce_gpfifo_page;
    PVOID ce_push_page;
    uint64_t system_gpu_va;
    uint64_t destination_gpu_va;
    BOOLEAN rings_published;
#if OSVGPU_INTERNAL_SAME_BOOT_ADOPT
    BOOLEAN rings_adopted;
    BOOLEAN rpc_closing; /* Under rpc_mutex. Only the stop-side root free may pass. */
    BOOLEAN adopt_client_freed; /* Stop got an acknowledged root free. */
    ULONG adopt_session_state; /* The record's session_state. */
#endif
    BOOLEAN message_published;
    BOOLEAN guest_info_complete;
    BOOLEAN rpc_poisoned;
    ULONG object_stage;
    ULONG memory_stage;
    ULONG ce_stage;
    /* NVENC0 channel: group, GPFIFO channel and the video encoder object. */
    PVOID nvenc_userd_page;
    PVOID nvenc_gpfifo_page;
    PVOID nvenc_push_page;
    ULONGLONG nvenc_gpfifo_gpu_va;
    ULONGLONG nvenc_push_gpu_va;
    ULONG nvenc_stage;
    ULONG nvenc_work_token;
    BOOLEAN nvenc_probe_passed;
    /* GPU-mapped encoder buffers handed out through the NVENC escapes. */
    struct osvgpu_wddm_allocation *nvenc_buffers[OSVGPU_ESCAPE_NVENC_BUFFERS];
    ULONG ce_work_token;
    volatile LONG ce_busy;
#if OSVGPU_INTERNAL_VIRTUAL_CE
    /* The copy-engine instance the host last took for a virtual channel's
     * copy object (card #606); the next channel asks for it first. */
    ULONG virtual_ce_hint;
#endif
    ULONG d16_queued; /* Includes the active head. Protected by graphics_submit_lock. */
    osvgpu_wddm_allocation *d16_active_source, *d16_active_destination;
    BOOLEAN copy_complete;
    ULONG graphics_stage;
    BOOLEAN twod_ready;
    volatile LONG submit_first_reject_stage;
    ULONG submit_reject_flags, submit_reject_start, submit_reject_end;
    ULONG submit_reject_private_size;
    ULONG graphics_work_token;
    volatile LONG graphics_submit_active;
    BOOLEAN graphics_restart_blocked;
    KSPIN_LOCK graphics_submit_lock;
    BOOLEAN graphics_accepting_submissions; /* protected by graphics_submit_lock */
#if OSVGPU_EXPERIMENTAL_CLEAR_REFERENCE
    LIST_ENTRY clear_reference_allocations;
    ULONGLONG clear_reference_sequence;
#endif
    ULONG graphics_queue_head;
    ULONG graphics_queue_count;
    DECLSPEC_ALIGN(8) volatile LONG64 dma_epoch; /* the last number given out */
    /* Waits before a free: one per callback that found a possible user queued,
     * whether or not it slept or went on to free anything. Then those of them
     * that ended with such a packet still queued. */
    volatile LONG va_drain_waits;
    volatile LONG va_drain_gave_up;
#if OSVGPU_DIAGNOSTIC_VA_DRAIN_TAG
    osvgpu_va_drain_tags va_tags; /* protected by graphics_submit_lock */
    ULONGLONG va_tags_saved_100ns;
#endif
    ULONG graphics_queue_high_water;
    ULONGLONG graphics_report_deadline;
    LONG64 graphics_report_fence;
    ULONG graphics_escalation_attempts;
    BOOLEAN graphics_escalation_delivered;
    BOOLEAN graphics_timer_running;
    BOOLEAN graphics_restart_pending; /* escape_mutex */
    BOOLEAN graphics_restore_twod; /* escape_mutex */
    BOOLEAN graphics_restore_compute; /* escape_mutex */
    UINT graphics_last_submitted_fence;
    osvgpu_wddm_va_history va_history; /* graphics_submit_lock */
    ULONGLONG va_frees_while_queued_exported;
    ULONG graphics_fence_queries;
    BOOLEAN preempt_pending;
    ULONG preempt_fence_id;
    ULONGLONG preempt_generation;
    volatile LONG preempt_requests, preempt_reports;
    volatile LONG preempt_notify_status;
    volatile LONG preempt_report_inflight;
    UINT preempt_report_fence_id; /* selected under graphics_submit_lock */
    osvgpu_wddm_submit_packet graphics_queue[OSVGPU_WDDM_SUBMIT_QUEUE_SIZE];
    volatile LONG64 graphics_completed_fence_id;
    volatile LONG64 graphics_pending_fence_id;
    volatile LONG64 graphics_last_reported_fence_id;
    volatile LONG64 graphics_last_accepted_packet;
    volatile LONG64 graphics_last_published_packet;
    volatile LONG64 graphics_last_completed_packet;
    volatile LONG64 graphics_last_submit_gpu_va;
    volatile LONG graphics_last_submit_dwords;
    volatile LONG graphics_last_submit_status;
    volatile LONG graphics_queued_fault_fence;
    volatile LONG graphics_queued_fault_status;
    volatile LONG graphics_queued_fault_notify;
    volatile LONG graphics_submit_count;
    volatile LONG graphics_submit_expected_gpget;
    volatile LONG graphics_submit_poll_count;
    /* Protected by graphics_submit_lock. Generation survives timer detach. */
    osvgpu_wddm_completion_state graphics_completion_state;
    ULONGLONG graphics_completion_generation;
    osvgpu_wddm_publication graphics_publication;
    osvgpu_wddm_publication graphics_stop_publication;
    BOOLEAN graphics_stop_publication_valid;
    osvgpu_wddm_stop_preempt_receipt graphics_stop_preempt_receipt;
    ULONG graphics_stop_queue_count;
    UINT graphics_stop_queue_fences[OSVGPU_WDDM_SUBMIT_QUEUE_SIZE];
    volatile LONG graphics_snapshot_work_queued;
    volatile LONG graphics_completion_success_count;
    volatile LONG graphics_completion_timeout_count;
    volatile LONG graphics_completion_last_semaphore;
    volatile LONG graphics_completion_last_gpget;
    volatile LONG graphics_fence_query_count;
    volatile LONG graphics_fence_notify_status;
    volatile LONG graphics_fence_notify_result;
    volatile LONG graphics_dpc_queue_status;
    volatile LONG graphics_dpc_notify_count;
    PEX_TIMER graphics_completion_timer;
    KDPC graphics_kick_dpc[OSVGPU_KICK_PROCESSORS];
    ULONG graphics_kick_processors;
    ULONGLONG graphics_kick_last, graphics_kick_burst_start; /* submit lock */
    PIO_WORKITEM graphics_snapshot_work_item;
    PIO_WORKITEM graphics_timeout_work_item;
    volatile LONG graphics_timeout_work_pending;
    osvgpu_wddm_timeout_snapshot graphics_timeout_snapshot;
    PVOID graphics_userd_page;
    PVOID graphics_gpfifo_page;
    osvgpu_wddm_allocation *texture_backing;
    NTSTATUS texture_backing_status;
#if OSVGPU_SPIRV_RENDER_PASS_ENABLED
    osvgpu_wddm_allocation *resolve_backing;
    NTSTATUS resolve_backing_status;
#endif
    PVOID graphics_push_page;
    PVOID graphics_target_page;
    ULONGLONG graphics_gpfifo_gpu_va;
    ULONGLONG graphics_push_gpu_va;
    ULONGLONG graphics_target_gpu_va;
    BOOLEAN graphics_target_mapped;
    /* Compute owns a separate GPFIFO, USERD, push page and channel object. */
    osvgpu_wddm_compute_channel shared_compute;
#if OSVGPU_INTERNAL_SCREEN_CAPTURE
    /* The screen capture's compute channel (card #324). */
    osvgpu_wddm_compute_channel capture_compute;
    BOOLEAN capture_probe_attempted;
    EX_RUNDOWN_REF capture_rundown;
    KEVENT capture_drained;
    volatile LONG capture_closed, capture_started;
    /* Set and read under rpc_mutex. Only the invoking thread contributes. */
    PVOID capture_rpc_thread;
    osvgpu_capture_probe_result *capture_result;
#endif
    LIST_ENTRY allocations;
#ifdef OSVGPU_OFFLINE_PROGRAM_CALLBACK_CHECK
    LIST_ENTRY program_allocations;
#endif
    osvgpu_wddm_resource_handles resource_handles;
    ULONGLONG allocation_serial;
    ULONG compute_handle_sequence; /* issued suffixes, or held suffixes with reuse */
#if OSVGPU_INTERNAL_COMPUTE_HANDLE_REUSE
    ULONG compute_handle_bits[0x10000u / 32u];
    ULONG compute_handle_hint;
#endif
    ULONG first_process_compute_channel;
    LIST_ENTRY compute_processes;
    volatile LONG rpc_sequence;
    FAST_MUTEX rpc_mutex;
    FAST_MUTEX escape_mutex;
    /* Host reply latency, updated under rpc_mutex. */
    ULONG rpc_latency_buckets[OSVGPU_RPC_LATENCY_BUCKETS];
    ULONG rpc_latency_max_us;
    /* The record of what poisoned the channel, until the registry can take it
     * (card #251). Filled and taken under rpc_mutex. */
    osvgpu_wddm_rpc_failure rpc_failure;
    volatile BOOLEAN rpc_failure_waiting;
    osvgpu_wddm_primary_binding primary_binding;
    osvgpu_wddm_flip_latch flip_latch;
#if OSVGPU_INTERNAL_HW_CURSOR
    osvgpu_wddm_cursor *pointer;
#endif
    volatile BOOLEAN display_source_visible;
    volatile LONG display_mode_active;
    ULONG display_frame_period;
#if OSVGPU_INTERNAL_HDR_SCANOUT
    /* Passive colorimetry and DIRQL metadata have separate writers. */
    DXGK_COLORIMETRY adjusted_colorimetry;
    D3DDDI_HDR_METADATA_HDR10 hdr10_metadata;
    BOOLEAN hdr10_metadata_valid;
#endif
    ULONG display_active_width;
    /* The committed mode's raster, for the software vblank and scan line. */
    ULONG display_active_lines;
    ULONG display_total_lines;
    KSPIN_LOCK vsync_lock;
    PEX_TIMER vsync_timer;
    volatile LONG vsync_enabled;
    ULONGLONG vsync_next_report;
    volatile LONG vsync_report_count;
    volatile LONG flip_latch_count;
    volatile LONG flip_arm_count;
    volatile LONG vsync_notify_status;
    volatile LONG vsync_callback_ran;
    KSPIN_LOCK aperture_lock;
    PFN_NUMBER aperture_pfns[OSVGPU_APERTURE_PAGE_COUNT];
    volatile LONG aperture_map_calls;
    volatile LONG aperture_unmap_calls;
    volatile LONG aperture_mapped_pages, aperture_mapped_peak; /* trace only, card #607 */
#if OSVGPU_INTERNAL_SHARED_MAP_TRACE
    osvgpu_wddm_shared_trace shared_trace;
#endif
    osvgpu_wddm_post_display post;
#if OSVGPU_DIAGNOSTIC_DISPLAY_LOG
    osvgpu_display_log display_log;
    /* Only the copy thread and, after it ends, its stopper use these. */
    ULONGLONG display_log_saved_100ns;
    LONG display_log_saved;
    ULONG display_log_look_state, display_log_look_nonzero;
    const VOID *display_log_look_published;
#endif
#if OSVGPU_INTERNAL_GPUMMU
    /* The mapping layer, under escape_mutex. */
    LIST_ENTRY gpuva_processes; /* whose updates it follows */
#if OSVGPU_INTERNAL_NVUMD_SUBMIT
    osvgpu_mapping_history mapping_history;
    osvgpu_mapping_history watched_mappings;
    osvgpu_binding_history channel_bindings;
    osvgpu_submit_history submit_history;
    osvgpu_busy_trace busy_trace;         /* under graphics_submit_lock */
    osvgpu_packet_timings packet_timings; /* under graphics_submit_lock */
    ULONG gpuva_trace_origin;             /* under escape_mutex */
    BOOLEAN busy_trace_exported;          /* the first busy unmap's export */
#endif
    LIST_ENTRY gpuva_records; /* every process with a mapping record */
    ULONG gpuva_handles;        /* resource handles the spaces hold */
    ULONG gpuva_spaces;         /* host address spaces made */
    ULONGLONG gpuva_maps, gpuva_unmaps;
    NTSTATUS gpuva_failure;     /* the first failure of any space */
    /* The first host call of the layer that failed, frees included, and the
     * host's result code for it (0 if the host gave none). */
    ULONG gpuva_refused_function, gpuva_refused_result;
#if OSVGPU_INTERNAL_GPUVA_OVERLAP_PROBE
    ULONG gpuva_overlap_verdict; /* 0 until the probe settles it */
#endif
    /* SubmitCommandVirtual, under graphics_submit_lock. */
#if OSVGPU_INTERNAL_NVUMD_SUBMIT_GUARD
    struct osvgpu_wddm_device *nvumd_devices;
    ULONG nvumd_pending_releases; /* graphics_submit_lock */
#endif
    ULONG gpuva_virtual_submits, gpuva_virtual_refusals;
    ULONG gpuva_nvumd_parsed_entries; /* last NVDA parse (card #597) */
    ULONG gpuva_nvumd_multi_refusals; /* NVDA packets of >1 connection */
#if OSVGPU_INTERNAL_NVUMD_CONNECTIONS
    ULONG gpuva_nvumd_routed; /* packets spread over 1 + n channels (#603) */
#endif
#if OSVGPU_INTERNAL_VIRTUAL_FAULTS
    /* Card #604, under graphics_submit_lock: the notifier as the head was
     * published, whether it has changed to an RC error since, and what the
     * last fault or timeout of a virtual head saw (read at PASSIVE_LEVEL when
     * a virtual context goes). */
    UCHAR gpuva_error_snapshot[16];
    BOOLEAN gpuva_head_channel_error;
    ULONG gpuva_virtual_faults;   /* channel errors reported */
    ULONG gpuva_virtual_overdue;  /* virtual heads past the deadline */
    ULONGLONG gpuva_error_seen;   /* info32 | info16 << 32 | status << 48 */
    ULONG gpuva_error_gpget;      /* the head's GP_GET then */
#endif
    ULONG gpuva_virtual_refusal; /* the last refusal's reason */
    /* 609/4: the last fixed per-process alias and the host's answer. */
    ULONGLONG nvumd_fixed_alias_va;
    ULONG nvumd_fixed_alias_status;
    /* PROVISIONAL escapes accepted (card #605), [0] 0x0200001E and
     * [1] 0x01000021: how many, and the first one's words at +0x1C, +0x30
     * and +0x34 (read when a virtual context goes). */
    volatile LONG nvumd_provisional_count[3];
    ULONG nvumd_provisional_first[3][3];
#endif
    /* The host's GR geometry for NVIDIA's libraries (card #601), read at
     * StartDevice; without it their record and GR controls are refused. */
    BOOLEAN nvumd_geometry_valid;
    osvgpu_nvumd_geometry nvumd_geometry;
} osvgpu_wddm_adapter;
#if OSVGPU_DIAGNOSTIC_VA_DRAIN_TAG
/* Defined with the wait; the power and stop callbacks above it use it. */
static VOID osvgpu_wddm_va_tags_save(osvgpu_wddm_adapter *adapter, ULONG reason);
#endif

#if OSVGPU_INTERNAL_GPUMMU
static void osvgpu_wddm_gpuva_forget(osvgpu_wddm_adapter *adapter);
#endif

/* Interlocked operations supply the release/acquire barriers. A contended
 * reservation is lost immediately, including at DIRQL. Published slots are
 * immutable, so passive export cannot observe a torn payload. */
static VOID osvgpu_wddm_preempt_event(osvgpu_wddm_adapter *adapter,
    ULONG event, ULONGLONG generation, UINT fence, ULONGLONG completed,
    ULONG status, ULONGLONG call_id)
{
    osvgpu_preempt_capture *capture = &adapter->preempt_capture;
    osvgpu_preempt_record *record;
    LONG index, previous;
    if (InterlockedCompareExchange(&capture->enabled, 0, 0) == 0)
        return;
    index = InterlockedCompareExchange(&capture->next_index, 0, 0);
    /* A single failed CAS is deliberate: never spin behind a writer at DIRQL. */
    if (index < 0 || index >= (LONG)OSVGPU_PREEMPT_RECORDS) {
        InterlockedExchange(&capture->overflow, 1);
        InterlockedExchange(&capture->enabled, 0);
        return;
    }
    previous = InterlockedCompareExchange(&capture->next_index, index + 1, index);
    if (previous != index) {
        InterlockedExchange(&capture->lost, 1);
        return;
    }
    record = &capture->records[index];
    InterlockedExchange(&record->state, 1);
    record->event = event;
    record->sequence = (ULONGLONG)index + 1;
    record->time_ticks = KeQueryPerformanceCounter(NULL).QuadPart;
    record->call_id = call_id;
    record->request_generation = generation;
    record->completed_fence = completed;
    record->request_fence = fence;
    record->status = status;
    record->irql = KeGetCurrentIrql();
    InterlockedExchange(&record->state, 2);
}

static VOID osvgpu_wddm_graphics_completion_timer(PEX_TIMER timer, PVOID context);
static KDEFERRED_ROUTINE osvgpu_wddm_completion_kick_dpc;
static NTSTATUS osvgpu_wddm_notify_completed_fence(
    osvgpu_wddm_adapter *adapter, UINT *completed_fence);
static NTSTATUS osvgpu_wddm_finish_preemption(osvgpu_wddm_adapter *adapter);
static VOID osvgpu_wddm_graphics_snapshot_worker(
    PDEVICE_OBJECT device_object, PVOID context);

#define OSVGPU_APERTURE_SEGMENT_ID 1u
#define OSVGPU_LOCAL_MEMORY_SEGMENT_ID 2u
#define OSVGPU_APERTURE_SIZE ((SIZE_T)OSVGPU_APERTURE_PAGE_COUNT * PAGE_SIZE)
#define OSVGPU_APERTURE_BASE 0xC0000000ull
C_ASSERT(OSVGPU_CHANNEL_ENTRIES * sizeof(ULONGLONG) == PAGE_SIZE);

typedef struct osvgpu_wddm_process {
    ULONG magic;
    HANDLE dxgk_process;
    osvgpu_wddm_adapter *adapter;
    volatile LONG references;
    PEPROCESS caller_process;
#if OSVGPU_INTERNAL_NV_MGMT_ESCAPES
    ULONG nvml_client; /* Under escape_mutex. */
#endif
    LIST_ENTRY adapter_link;
    osvgpu_wddm_compute_channel compute;
    LIST_ENTRY compute_aliases;
#if OSVGPU_INTERNAL_GPUMMU
    LIST_ENTRY gpuva_link;  /* adapter->gpuva_processes, to DestroyProcess */
    LIST_ENTRY gpuva_record_link; /* adapter->gpuva_records, while it has one */
#if OSVGPU_INTERNAL_NVUMD_SUBMIT_GUARD
    BOOLEAN nvumd_mapping_changing; /* graphics_submit_lock, writer holds escape_mutex */
#endif
    BOOLEAN gpuva_listed;
#if OSVGPU_INTERNAL_CTX_RECREATE
    ULONG virtual_contexts; /* protected by escape_mutex */
#endif
    BOOLEAN gpuva_refused;  /* the host refused it an address space */
    osvgpu_gpuva_space gpuva;
#if OSVGPU_INTERNAL_NVUMD_4G_RESERVATION
    ULONG gpuva_4g_reservation;
#endif
    ULONG gpuva_virtual;    /* the space's virtual memory object, or 0 */
    /* The channel for the process's virtual contexts. Its vas_handle is the
     * host address space the mapping layer fills. */
    osvgpu_wddm_compute_channel virtual_channel;
#if OSVGPU_INTERNAL_NVUMD_CONNECTIONS
    /* Its contexts' other channels in that channel's TSG
     * (osvgpu_wddm_nvumd_connections), under escape_mutex. The TSG is not
     * freed while one is listed. */
    LIST_ENTRY nvumd_connections;
#endif
#if OSVGPU_INTERNAL_VIRTUAL_FAULTS
    /* Bumped when a reset takes the channel; a context made before then is
     * lost (card #604). Under graphics_submit_lock. */
    ULONG virtual_generation;
#endif
#endif
} osvgpu_wddm_process;

static void osvgpu_wddm_record_qword(PCWSTR value, ULONGLONG data);
/* The only release of escape_mutex (card #251). */
static void osvgpu_wddm_escape_unlock(osvgpu_wddm_adapter *adapter);
static NTSTATUS osvgpu_wddm_destroy_process_compute(osvgpu_wddm_process *process);
#if OSVGPU_INTERNAL_GPUMMU
static void osvgpu_wddm_gpuva_unlist(osvgpu_wddm_process *process);
static NTSTATUS osvgpu_wddm_destroy_virtual_channel(osvgpu_wddm_process *process);
#endif

#if OSVGPU_INTERNAL_NV_MGMT_ESCAPES
static NTSTATUS osvgpu_wddm_free_nvml_client(osvgpu_wddm_process *process);
#endif

static void osvgpu_wddm_release_process(osvgpu_wddm_process *process)
{
    if (!process)
        return;
    osvgpu_wddm_adapter *adapter = process->adapter;
    ExAcquireFastMutex(&adapter->escape_mutex);
    const BOOLEAN final = InterlockedDecrement(&process->references) == 0;
    NTSTATUS status = STATUS_SUCCESS;
    const ULONG channel = process->compute.stage >= 6 ? process->compute.channel_handle : 0;
#if OSVGPU_INTERNAL_GPUMMU
    BOOLEAN had_space = FALSE;
    NTSTATUS space_status = STATUS_SUCCESS;
    ULONG refused_function = 0, refused_result = 0;
#endif
#if OSVGPU_INTERNAL_NV_MGMT_ESCAPES
    NTSTATUS nvml_status = STATUS_SUCCESS;
    if (final && process->nvml_client)
        nvml_status = osvgpu_wddm_free_nvml_client(process);
#endif
    if (final) {
        if (process->caller_process)
            RemoveEntryList(&process->adapter_link);
        status = osvgpu_wddm_destroy_process_compute(process);
#if OSVGPU_INTERNAL_GPUMMU
        osvgpu_wddm_gpuva_unlist(process);
        had_space = process->virtual_channel.object_stage != 0;
        space_status = osvgpu_wddm_destroy_virtual_channel(process);
        refused_function = adapter->gpuva_refused_function;
        refused_result = adapter->gpuva_refused_result;
#endif
    }
    osvgpu_wddm_escape_unlock(adapter);
    if (!final)
        return;
#if OSVGPU_INTERNAL_NV_MGMT_ESCAPES
    if (!NT_SUCCESS(nvml_status))
        osvgpu_wddm_record_qword(L"NvmlClientFreeStatusTrace", (ULONG)nvml_status);
#endif
#if OSVGPU_INTERNAL_GPUMMU
    if (had_space) {
        osvgpu_wddm_record_qword(L"GpuVaDestroyStatusTrace",
                                 (ULONG)space_status);
        osvgpu_wddm_record_qword(L"GpuVaRefusedFunctionTrace",
                                 refused_function);
        osvgpu_wddm_record_qword(L"GpuVaHostResultTrace", refused_result);
    }
    /* The host may still read the pages of a channel it did not release. A
     * space with no such pages holds nothing in this process's record. */
    if (NT_SUCCESS(status) && process->virtual_channel.stage != 0)
        status = space_status;
#endif
    if (channel)
        osvgpu_wddm_record_qword(NT_SUCCESS(status) ? L"ComputeProcessReleasedChannelTrace" :
            L"ComputeProcessTeardownErrorTrace", NT_SUCCESS(status) ? channel : (ULONG)status);
    /* Failed host release cannot prove it stopped accessing guest pages. */
    if (!NT_SUCCESS(status))
        return;
    if (process->caller_process)
        ObDereferenceObject(process->caller_process);
    process->magic = 0;
    ExFreePoolWithTag(process, OSVGPU_WDDM_PROCESS_TAG);
}

/* Full WDDM device/context handles. These are deliberately distinct from
 * runtime handles and are validated on every DDI entry. */
typedef struct osvgpu_wddm_device {
    ULONG magic;
    osvgpu_wddm_adapter *adapter;
    HANDLE runtime_device;
    osvgpu_wddm_process *process;
#if OSVGPU_INTERNAL_NVUMD_SUBMIT_GUARD
    struct osvgpu_wddm_device *guard_next;
    PEPROCESS guard_caller;
    BOOLEAN allocation_refused;
    ULONG nvumd_guard_refusals;
#endif
    volatile LONG compute_binding;
    ULONGLONG trace_id;
} osvgpu_wddm_device;

/* Seal before the first allocation or submitted command. The binder reserves
 * the same state before publishing a retained process pointer. */
#define OSVGPU_COMPUTE_BINDING_SEALED 1
#define OSVGPU_COMPUTE_BINDING_BOUND 2

static void osvgpu_wddm_seal_compute_binding(osvgpu_wddm_device *device)
{
    if (OSVGPU_INTERNAL_PROCESS_COMPUTE)
        InterlockedCompareExchange(&device->compute_binding, OSVGPU_COMPUTE_BINDING_SEALED, 0);
}

static osvgpu_wddm_process *osvgpu_wddm_bound_compute_process(const osvgpu_wddm_device *device)
{
    return OSVGPU_INTERNAL_PROCESS_COMPUTE &&
        ReadAcquire(&device->compute_binding) == OSVGPU_COMPUTE_BINDING_BOUND ? device->process : NULL;
}

typedef struct osvgpu_wddm_context {
    ULONG magic;
    osvgpu_wddm_device *device;
    HANDLE runtime_context;
    ULONG node_ordinal;
#if OSVGPU_INTERNAL_GPUMMU
    /* Set for a context that submits on its process's virtual channel. The
     * device's reference keeps the process. */
    osvgpu_wddm_process *virtual_process;
#if OSVGPU_INTERNAL_NVUMD_CONNECTIONS
    /* A CUDA context's other connections' channels, or NULL (card #603). */
    osvgpu_wddm_nvumd_connections *connections;
#endif
#if OSVGPU_INTERNAL_VIRTUAL_FAULTS
    /* Its process's virtual_generation when it was made (card #604). */
    ULONG virtual_generation;
#endif
#endif
} osvgpu_wddm_context;

typedef struct osvgpu_wddm_resource {
    ULONG magic;
} osvgpu_wddm_resource;

typedef struct osvgpu_wddm_allocation {
    ULONG magic;
    LIST_ENTRY adapter_link;
#if OSVGPU_EXPERIMENTAL_CLEAR_REFERENCE
    LIST_ENTRY clear_reference_link;
    ULONGLONG clear_reference_id;
#endif
    osvgpu_wddm_resource *resource;
    osvgpu_umd_resource_desc desc;
    PMDL backing_mdl;
    PVOID backing_system_address;
    PVOID pfn_tables[OSVGPU_RESOURCE_PFN_TABLES];
    ULONG page_count;
    ULONG memory_handle;
    ULONG virtual_handle;
#if OSVGPU_INTERNAL_NVUMD_BIG_ALLOC
    ULONG extra_memory[(OSVGPU_NVUMD_MAX_TOTAL_PAGES - 1) / OSVGPU_NVUMD_ALLOC_MAX_PAGES];
    ULONG extra_registered;
#endif
    ULONG handle_suffix; /* Held until the host has freed both objects. */
    ULONGLONG serial;    /* Never reused, unlike the handles and the address. */
    /* The newest Render or Present that listed this allocation; 0 if none. */
    DECLSPEC_ALIGN(8) volatile LONG64 last_dma_epoch;
    osvgpu_wddm_process *compute_owner;
    LIST_ENTRY compute_alias_link;
    ULONG compute_alias_handle;
    ULONGLONG compute_alias_va;
    ULONGLONG trace_id;
    ULONG trace_flags;
    BOOLEAN memory_registered;
#if OSVGPU_INTERNAL_NVUMD_SUBMIT_GUARD && OSVGPU_INTERNAL_ALLOC_FAIL_SCOPED
    BOOLEAN allocation_reply_uncertain;
#endif
    BOOLEAN virtual_reserved;
    BOOLEAN owns_backing_pages;
    /* A shared UMD surface: VidMm's section pages back it, bound at aperture map. */
    BOOLEAN section_backed;
    /* Created from NVIDIA's 0x24E-byte CUDA descriptor (card #596). */
    BOOLEAN nvumd;
#if OSVGPU_SPIRV_RENDER_PASS_ENABLED
    BOOLEAN resolve_destroying;
    ULONG resolve_pins;
#endif
    BOOLEAN is_primary;
    BOOLEAN is_standard;
    ULONGLONG gpu_virtual_address;
#if OSVGPU_INTERNAL_SHARED_MAP_TRACE
    ULONGLONG trace_last_address;
    volatile LONG trace_patched_fence;
#endif
} osvgpu_wddm_allocation;

/* Private payload for a WDDM shared primary. Initial placeholder backing is
 * replaced with independently retained VidMm section pages at aperture map.
 * Keep the requested layout explicit through CreateAllocation. */
typedef osvgpu_umd_standard_desc osvgpu_wddm_primary_desc;

C_ASSERT(sizeof(osvgpu_wddm_primary_desc) == 40);

/* SubmitCommand receives the private data associated with this DMA buffer.
 * The Vulkan copy owns its encoded words here across callbacks. */
typedef struct osvgpu_wddm_compute_general_dma {
    struct osvgpu_wddm_compute_launch launch;
    ULONG code_bytes;
    UCHAR code[OSVGPU_COMPUTE_GENERAL_MAX_CODE_BYTES];
    ULONG image_count;
    uint32_t image_tic[OSVGPU_SPIRV_COMPUTE_STORAGE_SLOTS + 1][8];
} osvgpu_wddm_compute_general_dma;

C_ASSERT(sizeof(osvgpu_wddm_compute_general_dma) <= OSVGPU_GRAPHICS_SEMA_CPU_OFF);
C_ASSERT(OSVGPU_COMPUTE_PROGRAM_OFFSET + OSVGPU_COMPUTE_GENERAL_MAX_CODE_BYTES <=
    OSVGPU_COMPUTE_IMAGE_POOL_OFFSET);
C_ASSERT(OSVGPU_COMPUTE_IMAGE_POOL_OFFSET +
    sizeof(((osvgpu_wddm_compute_general_dma *)0)->image_tic) <= PAGE_SIZE);

typedef struct osvgpu_wddm_dma_private {
    ULONG magic;
    ULONG size;
    PVOID dma_buffer;
    ULONG dma_bytes;
    ULONG reserved;
    ULONG has_textures;
    union {
        struct osvgpu_texture_pools textures;
        /* A Present stream (reserved == 1). */
        osvgpu_wddm_post_frame present;
        /* One rectangle, or two for a request above OSVGPU_TWOD_BYTE_RECT_MAX. */
        ULONG buffer_copy_dma[OSVGPU_TWOD_BYTE_COPY_DWORDS];
        struct osvgpu_wddm_compute_launch compute;
        osvgpu_wddm_compute_general_dma general_compute;
#if OSVGPU_SPIRV_RENDER_PASS_ENABLED
        osvgpu_wddm_resolve_dma resolve;
#endif
        osvgpu_wddm_d16_batch d16;
#if OSVGPU_EXPERIMENTAL_CLEAR_REFERENCE
        struct {
            ULONGLONG generation;
            ULONGLONG host_va;
            ULONG dma[OSVGPU_NV9097_CLEAR_DWORDS];
            ULONG patch_confirmed;
        } clear_reference;
#endif
    };
    ULONGLONG dma_epoch;
} osvgpu_wddm_dma_private;

C_ASSERT(sizeof(osvgpu_wddm_dma_private) == 9256);

#define OSVGPU_WDDM_RESOURCE_MAGIC 0x5256474fu
#define OSVGPU_WDDM_ALLOCATION_MAGIC 0x4156474fu
#define OSVGPU_WDDM_BUFFER_COPY_KIND 3u

/* CPU replay fixtures supply fake services after the private types are defined.
 * The alias macros suppress the corresponding hardware implementations. */
#ifdef OSVGPU_WDDM_REPLAY_SERVICES
#include OSVGPU_WDDM_REPLAY_SERVICES
#endif

#if OSVGPU_EXPERIMENTAL_CLEAR_REFERENCE
#define OSVGPU_WDDM_CLEAR_REFERENCE_KIND 2u
#define OSVGPU_WDDM_CLEAR_PATCH_ID 1u
#define OSVGPU_WDDM_CLEAR_PATCH_CONFIRMED 0x43503643u

static BOOLEAN osvgpu_wddm_clear_reference_shape(
    const osvgpu_wddm_allocation *a)
{
    return !a->is_standard && !a->owns_backing_pages &&
        a->desc.format == OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM &&
        a->desc.flags == (OSVGPU_UMD_RESOURCE_TILED_MIPS |
                         (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT));
}

static BOOLEAN osvgpu_wddm_clear_reference_fixed(
    const osvgpu_wddm_allocation *a)
{
    return osvgpu_wddm_clear_reference_shape(a) && a->backing_mdl &&
        a->memory_registered && a->virtual_reserved && a->memory_handle &&
        a->virtual_handle && a->gpu_virtual_address;
}

static BOOLEAN osvgpu_wddm_clear_reference_register(
    osvgpu_wddm_adapter *adapter, osvgpu_wddm_allocation *a)
{
    KIRQL irql;
    if (!osvgpu_wddm_clear_reference_fixed(a))
        return FALSE;
    KeAcquireSpinLock(&adapter->graphics_submit_lock, &irql);
    if (adapter->clear_reference_sequence != (ULONGLONG)-1) {
        a->clear_reference_id = ++adapter->clear_reference_sequence;
        InsertTailList(&adapter->clear_reference_allocations,
                       &a->clear_reference_link);
    }
    KeReleaseSpinLock(&adapter->graphics_submit_lock, irql);
    return a->clear_reference_id != 0;
}

static VOID osvgpu_wddm_clear_reference_detach(
    osvgpu_wddm_adapter *adapter, osvgpu_wddm_allocation *a)
{
    KIRQL irql;
    KeAcquireSpinLock(&adapter->graphics_submit_lock, &irql);
    if (a->clear_reference_id) {
        RemoveEntryList(&a->clear_reference_link);
        a->clear_reference_id = 0;
    }
    KeReleaseSpinLock(&adapter->graphics_submit_lock, irql);
}

/* Hold graphics_submit_lock. Never dereference a recorded allocation
 * pointer: only objects still linked in this adapter are examined. */
static const osvgpu_wddm_allocation *osvgpu_wddm_clear_reference_lookup(
    const osvgpu_wddm_adapter *adapter, const osvgpu_wddm_dma_private *data)
{
    const ULONGLONG id = data->clear_reference.generation;
    const ULONGLONG va = data->clear_reference.host_va;
    const ULONG word = OSVGPU_NV9097_CLEAR_ADDRESS_DWORD;
    if (!id || !va || data->dma_bytes != OSVGPU_NV9097_CLEAR_DWORDS * sizeof(ULONG) ||
        data->has_textures)
        return NULL;
    const ULONG *dma = data->clear_reference.dma;
    if (dma[word - 1] != 0x20020200u || dma[word] != (ULONG)(va >> 32) ||
        dma[word + 1] != (ULONG)va)
        return NULL;
    const LIST_ENTRY *head = &adapter->clear_reference_allocations;
    for (const LIST_ENTRY *entry = head->Flink; entry != head; entry = entry->Flink) {
        const osvgpu_wddm_allocation *a =
            CONTAINING_RECORD(entry, osvgpu_wddm_allocation, clear_reference_link);
        if (a->clear_reference_id == id)
            return a->gpu_virtual_address == va && osvgpu_wddm_clear_reference_fixed(a)
                ? a : NULL;
    }
    return NULL;
}
#endif

static const ULONG osvgpu_start_copy_data[4] = {
    0x53564750u, 0x20261114u, 0xa5c39e71u, 0x0f1e2d3cu
};

static NTSTATUS osvgpu_wddm_setup_graphics_channel(
    osvgpu_wddm_adapter *adapter);
static NTSTATUS osvgpu_wddm_setup_compute_channel(
    osvgpu_wddm_adapter *adapter);
static NTSTATUS osvgpu_wddm_submit_graphics_probe(
    osvgpu_wddm_adapter *adapter);
static NTSTATUS osvgpu_wddm_submit_graphics_clear(
    osvgpu_wddm_adapter *adapter,
    osvgpu_wddm_allocation *allocation,
    const osvgpu_escape_graphics_clear *request);
static ULONG osvgpu_wddm_next_rpc_sequence(osvgpu_wddm_adapter *adapter);

/* WDDM 3.2 introduced this optional QueryInterface ABI. Keep its v1 layout
 * local so a WDDM 2.6 miniport can explicitly report that it supports no
 * driver features instead of rejecting the feature-query interface itself. */
typedef struct osvgpu_feature_query_support {
    ULONG feature_id;
    USHORT min_supported_version;
    USHORT max_supported_version;
    BOOLEAN allow_experimental;
    BOOLEAN supported_by_driver;
    BOOLEAN supported_on_current_config;
} osvgpu_feature_query_support;

typedef struct osvgpu_feature_query_interface {
    ULONG feature_id;
    USHORT version;
    USHORT interface_size;
    PVOID interface_buffer;
} osvgpu_feature_query_interface;

typedef struct osvgpu_wddm_feature_interface_v1 {
    USHORT size;
    USHORT version;
    PVOID context;
    PINTERFACE_REFERENCE interface_reference;
    PINTERFACE_DEREFERENCE interface_dereference;
    NTSTATUS (APIENTRY *query_feature_support)(
        HANDLE adapter, osvgpu_feature_query_support *args);
    NTSTATUS (APIENTRY *query_feature_interface)(
        HANDLE adapter, osvgpu_feature_query_interface *args);
} osvgpu_wddm_feature_interface_v1;

static const GUID osvgpu_guid_wddm_interface_feature = {
    0x94bb3993, 0xc6c3, 0x4da7,
    {0x89, 0x49, 0xa1, 0x13, 0x82, 0x32, 0xe7, 0x59}
};

static const GUID osvgpu_guid_dxgk_mipi_dsi_interface = {
    0x14f9db8b, 0x85e1, 0x4aa5,
    {0x8d, 0xaf, 0xff, 0x4a, 0x78, 0x06, 0xd5, 0xe9}
};

static NTSTATUS APIENTRY osvgpu_wddm_query_feature_support(
    HANDLE adapter_handle, osvgpu_feature_query_support *args)
{
    UNREFERENCED_PARAMETER(adapter_handle);
    if (args == NULL)
        return STATUS_INVALID_PARAMETER;
    args->min_supported_version = 0;
    args->max_supported_version = 0;
    args->supported_by_driver = FALSE;
    args->supported_on_current_config = FALSE;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY osvgpu_wddm_query_feature_interface(
    HANDLE adapter_handle, osvgpu_feature_query_interface *args)
{
    UNREFERENCED_PARAMETER(adapter_handle);
    if (args == NULL)
        return STATUS_INVALID_PARAMETER;
    return STATUS_NOT_SUPPORTED;
}

static VOID NTAPI osvgpu_wddm_feature_interface_reference(PVOID context)
{
    UNREFERENCED_PARAMETER(context);
}

static VOID NTAPI osvgpu_wddm_feature_interface_dereference(PVOID context)
{
    UNREFERENCED_PARAMETER(context);
}

static NTSTATUS APIENTRY osvgpu_wddm_dsi_caps(
    HANDLE context, D3DDDI_VIDEO_PRESENT_TARGET_ID target_id,
    PDXGK_DSI_CAPS caps)
{
    UNREFERENCED_PARAMETER(context);
    if (target_id != 0 || caps == NULL)
        return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(caps, sizeof(*caps));
    osvgpu_wddm_record_qword(L"DsiCapsCallCountTrace",
        (ULONG)InterlockedIncrement(&osvgpu_wddm_dsi_caps_call_count));
    osvgpu_wddm_record_qword(L"DsiCapsTargetTrace", target_id);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY osvgpu_wddm_dsi_transmission(
    HANDLE context, D3DDDI_VIDEO_PRESENT_TARGET_ID target_id,
    PDXGK_DSI_TRANSMISSION transmission)
{
    UNREFERENCED_PARAMETER(context);
    if (target_id != 0 || transmission == NULL)
        return STATUS_INVALID_PARAMETER;
    osvgpu_wddm_record_qword(L"DsiTransmissionCallCountTrace",
        (ULONG)InterlockedIncrement(&osvgpu_wddm_dsi_transmission_call_count));
    osvgpu_wddm_record_qword(L"DsiTransmissionPacketCountTrace",
                             transmission->PacketCount);
    transmission->FailedPacket = DXGK_DSI_INVALID_PACKET_INDEX;
    transmission->ReadWordCount = 0;
    transmission->MipiErrors = 0;
    transmission->HostErrors = DXGK_HOST_DSI_DEVICE_NOT_READY;
    return STATUS_NOT_SUPPORTED;
}

static NTSTATUS APIENTRY osvgpu_wddm_dsi_reset(
    HANDLE context, D3DDDI_VIDEO_PRESENT_TARGET_ID target_id,
    PDXGK_DSI_RESET reset)
{
    UNREFERENCED_PARAMETER(context);
    if (target_id != 0 || reset == NULL)
        return STATUS_INVALID_PARAMETER;
    osvgpu_wddm_record_qword(L"DsiResetCallCountTrace",
        (ULONG)InterlockedIncrement(&osvgpu_wddm_dsi_reset_call_count));
    osvgpu_wddm_record_qword(L"DsiResetFlagsTrace", reset->Flags);
    reset->MipiErrors = 0;
    reset->ResetFailed = TRUE;
    reset->NeedModeSet = FALSE;
    return STATUS_NOT_SUPPORTED;
}

#if !defined(OSVGPU_WDDM_REPLAY) || !defined(osvgpu_wddm_alloc_page)
static PVOID osvgpu_wddm_alloc_page(void)
{
    PHYSICAL_ADDRESS lowest = {0};
    PHYSICAL_ADDRESS highest;
    PHYSICAL_ADDRESS boundary = {0};

    highest.QuadPart = ~0ull;
    return MmAllocateContiguousMemorySpecifyCache(PAGE_SIZE, lowest, highest,
                                                   boundary, MmNonCached);
}
#endif

#if !defined(OSVGPU_WDDM_REPLAY) || !defined(osvgpu_wddm_record_value)
static void osvgpu_wddm_record_value(PCWSTR value, ULONG type,
                                     PVOID data, ULONG size)
{
    UNICODE_STRING path = RTL_CONSTANT_STRING(
        L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\osvgpu-wddm\\Parameters");
    UNICODE_STRING value_name;
    OBJECT_ATTRIBUTES attributes;
    HANDLE key = NULL;
    NTSTATUS key_status;

    /* DxgkDdiSubmitCommand and the graphics completion DPC can run at
     * DISPATCH_LEVEL. Registry I/O is legal only at PASSIVE_LEVEL; skip a
     * trace write here instead of issuing Zw calls at an invalid IRQL. */
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return;

    RtlInitUnicodeString(&value_name, value);
    InitializeObjectAttributes(&attributes, &path,
                               OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE,
                               NULL, NULL);
    key_status = ZwCreateKey(&key, KEY_SET_VALUE, &attributes, 0, NULL,
                             REG_OPTION_NON_VOLATILE, NULL);
    if (!NT_SUCCESS(key_status))
        return;
    (void)ZwSetValueKey(key, &value_name, 0, type, data, size);
    ZwClose(key);
}
#endif


#if !defined(OSVGPU_WDDM_REPLAY) || !defined(osvgpu_wddm_record_qword)
static void osvgpu_wddm_record_qword(PCWSTR value, ULONGLONG data)
{
    osvgpu_wddm_record_value(value, REG_QWORD, &data, sizeof(data));
}
#endif

/* One registry value per slot keeps the callback arguments and UTC stamp
 * together. Adapter and child records cannot overwrite one another. */
static void osvgpu_wddm_record_restart_callback(PCWSTR name, NTSTATUS status,
                                               ULONG uid, ULONG state, ULONG action)
{
    struct {
        ULONGLONG time_100ns;
        ULONG version, status, uid, state, action, reserved;
    } record = {0};
    LARGE_INTEGER time;

    KeQuerySystemTimePrecise(&time);
    record.time_100ns = (ULONGLONG)time.QuadPart;
    record.version = 1;
    record.status = (ULONG)status;
    record.uid = uid;
    record.state = state;
    record.action = action;
    osvgpu_wddm_record_value(name, REG_BINARY, &record, sizeof(record));
}

/* Passive display-DDI errors survive later successful rollback callbacks.
 * Tags: 1 allocation, 2 open, 3 standard data, 4 paging, 5 commit,
 * 6 HW caps, 7 source address, 8 visibility, 9 cofunc, 10 describe. */
#if !defined(OSVGPU_WDDM_REPLAY) || !defined(osvgpu_wddm_mode_result)
static NTSTATUS osvgpu_wddm_mode_result(ULONG tag, NTSTATUS status)
{
    if (!NT_SUCCESS(status) && KeGetCurrentIrql() == PASSIVE_LEVEL) {
        LONG count = InterlockedIncrement(&osvgpu_wddm_mode_failure_count);
        LARGE_INTEGER now;
        KeQuerySystemTimePrecise(&now);
        if (count == 1) {
            osvgpu_wddm_record_qword(L"ModeFirstFailureTagTrace", tag);
            osvgpu_wddm_record_qword(L"ModeFirstFailureStatusTrace", (ULONG)status);
            osvgpu_wddm_record_qword(L"ModeFirstFailureTimeTrace", now.QuadPart);
            osvgpu_wddm_record_qword(L"ModeFirstFailurePidTrace",
                (ULONGLONG)(ULONG_PTR)PsGetCurrentProcessId());
            osvgpu_wddm_record_qword(L"ModeFirstFailureTidTrace",
                (ULONGLONG)(ULONG_PTR)PsGetCurrentThreadId());
        }
        osvgpu_wddm_record_qword(L"ModeFailureCountTrace", count);
        osvgpu_wddm_record_qword(L"ModeLastFailureTagTrace", tag);
        osvgpu_wddm_record_qword(L"ModeLastFailureStatusTrace", (ULONG)status);
    }
    return status;
}
#endif

#if !defined(OSVGPU_WDDM_REPLAY) || !defined(osvgpu_wddm_record_binary)
static void osvgpu_wddm_record_binary(PWSTR value, const void *data,
                                      ULONG data_bytes)
{
    UNICODE_STRING path = RTL_CONSTANT_STRING(
        L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\osvgpu-wddm\\Parameters");
    UNICODE_STRING value_name;
    OBJECT_ATTRIBUTES attributes;
    HANDLE key = NULL;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || value == NULL || data == NULL ||
        data_bytes == 0)
        return;
    RtlInitUnicodeString(&value_name, value);
    InitializeObjectAttributes(&attributes, &path,
                               OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE,
                               NULL, NULL);
    ACCESS_MASK access = KEY_SET_VALUE;
#if OSVGPU_INTERNAL_GPUMMU && OSVGPU_INTERNAL_NVUMD_SUBMIT
    PCWSTR status_name = NULL;
    if (wcscmp(value, L"GpuVaMappingHistoryTrace") == 0)
        status_name = L"GpuVaMappingHistoryPersistStatus";
    else if (wcscmp(value, L"GpuVaWatchedMappingTrace") == 0)
        status_name = L"GpuVaWatchedMappingPersistStatus";
    else if (wcscmp(value, L"GpuVaChannelBindingTrace") == 0)
        status_name = L"GpuVaChannelBindingPersistStatus";
    else if (wcscmp(value, L"GpuVaFenceHistoryTrace") == 0)
        status_name = L"GpuVaFenceHistoryPersistStatus";
    else if (wcscmp(value, L"GpuVaUnmapWhileBusyTrace") == 0)
        status_name = L"GpuVaUnmapWhileBusyPersistStatus";
    else if (wcscmp(value, L"GpuVaPacketTimingTrace") == 0)
        status_name = L"GpuVaPacketTimingPersistStatus";
    if (status_name != NULL)
        access |= KEY_QUERY_VALUE;
#endif
    if (!NT_SUCCESS(ZwCreateKey(&key, access, &attributes, 0, NULL,
                                REG_OPTION_NON_VOLATILE, NULL)))
        return;
#if OSVGPU_INTERNAL_GPUMMU && OSVGPU_INTERNAL_NVUMD_SUBMIT
    const NTSTATUS written = ZwSetValueKey(key, &value_name, 0, REG_BINARY,
                                           (PVOID)data, data_bytes);
    if (status_name != NULL) {
        const NTSTATUS result = NT_SUCCESS(written) ? ZwFlushKey(key) : written;
        UNICODE_STRING result_name;
        RtlInitUnicodeString(&result_name, status_name);
        (void)ZwSetValueKey(key, &result_name, 0, REG_DWORD, (PVOID)&result, sizeof(result));
    }
#else
    (void)ZwSetValueKey(key, &value_name, 0, REG_BINARY, (PVOID)data,
                        data_bytes);
#endif
    ZwClose(key);
}
#endif

static BOOLEAN osvgpu_wddm_preempt_opt_in(void)
{
    UNICODE_STRING path = RTL_CONSTANT_STRING(
        L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\osvgpu-wddm\\Parameters");
    UNICODE_STRING name = RTL_CONSTANT_STRING(L"PreemptTelemetryEnable");
    OBJECT_ATTRIBUTES attributes;
    UCHAR buffer[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + sizeof(ULONG)] = {0};
    PKEY_VALUE_PARTIAL_INFORMATION value = (PKEY_VALUE_PARTIAL_INFORMATION)buffer;
    ULONG bytes;
    HANDLE key;
    NTSTATUS status;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return FALSE;
    InitializeObjectAttributes(&attributes, &path,
        OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    status = ZwOpenKey(&key, KEY_QUERY_VALUE, &attributes);
    if (!NT_SUCCESS(status))
        return FALSE;
    status = ZwQueryValueKey(key, &name, KeyValuePartialInformation,
        value, sizeof(buffer), &bytes);
    ZwClose(key);
    return NT_SUCCESS(status) && value->Type == REG_DWORD &&
        value->DataLength == sizeof(ULONG) &&
        *(UNALIGNED ULONG *)value->Data == 1;
}

#if !defined(OSVGPU_WDDM_REPLAY) || !defined(osvgpu_wddm_preempt_export)
static NTSTATUS osvgpu_wddm_preempt_export(osvgpu_wddm_adapter *adapter,
    PCWSTR value_name)
{
    UNICODE_STRING path = RTL_CONSTANT_STRING(
        L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\osvgpu-wddm\\Parameters");
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES attributes;
    osvgpu_preempt_capture *snapshot, *source = &adapter->preempt_capture;
    HANDLE key;
    NTSTATUS status;
    ULONG i;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    if (source->version == 0)
        return STATUS_NOT_SUPPORTED;
    snapshot = ExAllocatePool2(POOL_FLAG_PAGED, sizeof(*snapshot), OSVGPU_WDDM_TAG);
    if (snapshot == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    RtlZeroMemory(snapshot, sizeof(*snapshot));
    snapshot->version = source->version;
    snapshot->record_count = OSVGPU_PREEMPT_RECORDS;
    snapshot->instance_id = source->instance_id;
    snapshot->next_index = InterlockedCompareExchange(&source->next_index, 0, 0);
    snapshot->enabled = InterlockedCompareExchange(&source->enabled, 0, 0);
    snapshot->stopped = InterlockedCompareExchange(&source->stopped, 0, 0);
    snapshot->lost = InterlockedCompareExchange(&source->lost, 0, 0);
    snapshot->overflow = InterlockedCompareExchange(&source->overflow, 0, 0);
    for (i = 0; i < OSVGPU_PREEMPT_RECORDS; ++i) {
        osvgpu_preempt_record *record = &source->records[i];
        if (InterlockedCompareExchange(&record->state, 0, 0) == 2) {
            RtlCopyMemory(&snapshot->records[i], record, sizeof(*record));
        } else if (i < (ULONG)snapshot->next_index) {
            snapshot->inflight = 1;
        }
    }
    RtlInitUnicodeString(&name, value_name);
    InitializeObjectAttributes(&attributes, &path,
        OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    status = ZwCreateKey(&key, KEY_SET_VALUE, &attributes, 0, NULL,
        REG_OPTION_NON_VOLATILE, NULL);
    if (NT_SUCCESS(status)) {
        status = ZwSetValueKey(key, &name, 0, REG_BINARY, snapshot,
            sizeof(*snapshot));
        ZwClose(key);
    }
    ExFreePoolWithTag(snapshot, OSVGPU_WDDM_TAG);
    return status;
}
#endif

static VOID osvgpu_wddm_graphics_snapshot_worker(
    PDEVICE_OBJECT device_object, PVOID context)
{
    osvgpu_wddm_adapter *adapter = context;


    LARGE_INTEGER delay;
    ULONG sample;

    UNREFERENCED_PARAMETER(device_object);
    if (adapter != NULL) {
        delay.QuadPart = -1000000; /* 100 ms */
        for (sample = 0; sample < 50; ++sample) {
    osvgpu_wddm_record_qword(L"PreemptRequestCountTrace", adapter->preempt_requests);
    osvgpu_wddm_record_qword(L"PreemptReportCountTrace", adapter->preempt_reports);
    osvgpu_wddm_record_qword(L"PreemptPendingTrace", adapter->preempt_pending);
    osvgpu_wddm_record_qword(L"PreemptNotifyStatusTrace", adapter->preempt_notify_status);
    osvgpu_wddm_record_qword(L"SubmitFirstRejectStageTrace", adapter->submit_first_reject_stage);
    osvgpu_wddm_record_qword(L"SubmitRejectFlagsTrace", adapter->submit_reject_flags);
    osvgpu_wddm_record_qword(L"SubmitRejectStartTrace", adapter->submit_reject_start);
    osvgpu_wddm_record_qword(L"SubmitRejectEndTrace", adapter->submit_reject_end);
    osvgpu_wddm_record_qword(L"SubmitRejectPrivateSizeTrace", adapter->submit_reject_private_size);
        osvgpu_wddm_record_qword(L"WddmAsyncQueueDepthTrace",
            adapter->graphics_queue_count);
        osvgpu_wddm_record_qword(L"WddmAsyncQueueHighWaterTrace",
            adapter->graphics_queue_high_water);
        osvgpu_wddm_record_qword(L"WddmAsyncSnapshotPollCountTrace",
            (ULONG)InterlockedCompareExchange(
                &adapter->graphics_submit_poll_count, 0, 0));
        osvgpu_wddm_record_qword(L"WddmAsyncSnapshotSemaphoreTrace",
            (ULONG)InterlockedCompareExchange(
                &adapter->graphics_completion_last_semaphore, 0, 0));
        osvgpu_wddm_record_qword(L"WddmAsyncSnapshotGpGetTrace",
            (ULONG)InterlockedCompareExchange(
                &adapter->graphics_completion_last_gpget, 0, 0));
        osvgpu_wddm_record_qword(L"WddmAsyncSnapshotExpectedGpGetTrace",
            (ULONG)InterlockedCompareExchange(
                &adapter->graphics_submit_expected_gpget, 0, 0));
        osvgpu_wddm_record_qword(L"WddmAsyncSnapshotSubmitActiveTrace",
            (ULONG)InterlockedCompareExchange(
                &adapter->graphics_submit_active, 0, 0));
        osvgpu_wddm_record_qword(L"WddmAsyncSnapshotCompletedFenceTrace",
            (ULONGLONG)InterlockedCompareExchange64(
                &adapter->graphics_completed_fence_id, 0, 0));
        osvgpu_wddm_record_qword(L"WddmAsyncSnapshotPendingFenceTrace",
            (ULONGLONG)InterlockedCompareExchange64(
                &adapter->graphics_pending_fence_id, 0, 0));
        osvgpu_wddm_record_qword(L"WddmAsyncSnapshotLastSubmitStatusTrace",
            (ULONG)InterlockedCompareExchange(
                &adapter->graphics_last_submit_status, 0, 0));
        osvgpu_wddm_record_qword(L"WddmQueuedStartFaultFenceTrace",
            (ULONG)InterlockedCompareExchange(&adapter->graphics_queued_fault_fence, 0, 0));
        osvgpu_wddm_record_qword(L"WddmQueuedStartFaultStatusTrace",
            (ULONG)InterlockedCompareExchange(&adapter->graphics_queued_fault_status, 0, 0));
        osvgpu_wddm_record_qword(L"WddmQueuedStartFaultNotifyTrace",
            (ULONG)InterlockedCompareExchange(&adapter->graphics_queued_fault_notify, 0, 0));
        osvgpu_wddm_record_qword(L"WddmAsyncSnapshotCompletionSuccessCountTrace",
            (ULONG)InterlockedCompareExchange(
                &adapter->graphics_completion_success_count, 0, 0));
        osvgpu_wddm_record_qword(L"WddmAsyncSnapshotCompletionTimeoutCountTrace",
            (ULONG)InterlockedCompareExchange(
                &adapter->graphics_completion_timeout_count, 0, 0));
        osvgpu_wddm_record_qword(L"WddmAsyncSnapshotFenceQueryCountTrace",
            (ULONG)InterlockedCompareExchange(
                &adapter->graphics_fence_query_count, 0, 0));
        osvgpu_wddm_record_qword(L"WddmAsyncSnapshotDpcNotifyCountTrace",
            (ULONG)InterlockedCompareExchange(
                &adapter->graphics_dpc_notify_count, 0, 0));
        osvgpu_wddm_record_qword(L"WddmAsyncSnapshotFenceNotifyStatusTrace",
            (ULONG)InterlockedCompareExchange(
                &adapter->graphics_fence_notify_status, 0, 0));
        osvgpu_wddm_record_qword(L"WddmAsyncSnapshotFenceNotifyResultTrace",
            (ULONG)InterlockedCompareExchange(
                &adapter->graphics_fence_notify_result, 0, 0));
        osvgpu_wddm_record_qword(L"WddmAsyncSnapshotDpcQueueStatusTrace",
            (ULONG)InterlockedCompareExchange(
                &adapter->graphics_dpc_queue_status, 0, 0));
        if (sample != 0 && InterlockedCompareExchange(
                &adapter->graphics_submit_active, 0, 0) == 0)
            break;
        (void)KeDelayExecutionThread(KernelMode, FALSE, &delay);
        }
        InterlockedExchange(&adapter->graphics_snapshot_work_queued, 0);
    }
}

#if !defined(OSVGPU_WDDM_REPLAY) || !defined(osvgpu_wddm_queue_graphics_snapshot)
static VOID osvgpu_wddm_queue_graphics_snapshot(
    osvgpu_wddm_adapter *adapter)
{
    if (adapter == NULL || adapter->graphics_snapshot_work_item == NULL)
        return;
    if (InterlockedCompareExchange(
            &adapter->graphics_snapshot_work_queued, 1, 0) == 0)
        IoQueueWorkItem(adapter->graphics_snapshot_work_item,
                        osvgpu_wddm_graphics_snapshot_worker,
                        DelayedWorkQueue, adapter);
}
#endif

/* PASSIVE_LEVEL. A copy, so that the lock is not held over the write. */
static VOID osvgpu_wddm_export_va_history(osvgpu_wddm_adapter *adapter)
{
    KIRQL irql;
    osvgpu_wddm_va_history *copy = ExAllocatePool2(POOL_FLAG_NON_PAGED,
        sizeof(*copy), OSVGPU_WDDM_ALLOCATION_TAG);
    if (copy == NULL)
        return;
    KeAcquireSpinLock(&adapter->graphics_submit_lock, &irql);
    RtlCopyMemory(copy, &adapter->va_history, sizeof(*copy));
    KeReleaseSpinLock(&adapter->graphics_submit_lock, irql);
    osvgpu_wddm_record_binary(L"VaHistoryTrace", copy, sizeof(*copy));
    ExFreePoolWithTag(copy, OSVGPU_WDDM_ALLOCATION_TAG);
}

#if OSVGPU_INTERNAL_GPUMMU && OSVGPU_INTERNAL_NVUMD_SUBMIT
/* Card #607: the busy-unmap trace and the packet timings, with the interrupt
 * time and system time read together. PASSIVE_LEVEL, no lock held. */
static void osvgpu_wddm_export_busy_trace(osvgpu_wddm_adapter *adapter)
{
    /* On the stack, one at a time (432 and 800 bytes): no pool, so callers'
     * allocation counts are unchanged. */
    LARGE_INTEGER utc;
    KIRQL irql;
    const ULONGLONG anchor = osvgpu_wddm_head_time();
    KeQuerySystemTimePrecise(&utc);
    {
        osvgpu_busy_trace busy;
        KeAcquireSpinLock(&adapter->graphics_submit_lock, &irql);
        RtlCopyMemory(&busy, &adapter->busy_trace, sizeof(busy));
        KeReleaseSpinLock(&adapter->graphics_submit_lock, irql);
        busy.version = 1;
        busy.record_bytes = sizeof(busy.events[0]);
        busy.anchor_time = anchor;
        busy.anchor_utc = (ULONGLONG)utc.QuadPart;
        osvgpu_wddm_record_binary(L"GpuVaUnmapWhileBusyTrace", &busy,
                                  sizeof(busy));
    }
    {
        osvgpu_packet_timings timings;
        KeAcquireSpinLock(&adapter->graphics_submit_lock, &irql);
        RtlCopyMemory(&timings, &adapter->packet_timings, sizeof(timings));
        KeReleaseSpinLock(&adapter->graphics_submit_lock, irql);
        timings.version = 1;
        timings.record_bytes = sizeof(timings.records[0]);
        timings.anchor_time = anchor;
        timings.anchor_utc = (ULONGLONG)utc.QuadPart;
        osvgpu_wddm_record_binary(L"GpuVaPacketTimingTrace", &timings,
                                  sizeof(timings));
    }
}

/* Copy under the respective writer locks. Issue registry writes at PASSIVE_LEVEL. */
static void osvgpu_wddm_export_mapping_history(osvgpu_wddm_adapter *adapter)
{
    osvgpu_wddm_export_busy_trace(adapter);
    osvgpu_mapping_history *copy = ExAllocatePool2(POOL_FLAG_NON_PAGED,
        sizeof(*copy), OSVGPU_WDDM_ALLOCATION_TAG);
    if (copy == NULL)
        return;
    ExAcquireFastMutex(&adapter->escape_mutex);
    RtlCopyMemory(copy, &adapter->mapping_history, sizeof(*copy));
    osvgpu_wddm_escape_unlock(adapter);
    copy->version = 2;
    copy->record_bytes = sizeof(copy->records[0]);
    osvgpu_wddm_record_binary(L"GpuVaMappingHistoryTrace", copy, sizeof(*copy));
    ExAcquireFastMutex(&adapter->escape_mutex);
    RtlCopyMemory(copy, &adapter->watched_mappings, sizeof(*copy));
    osvgpu_wddm_escape_unlock(adapter);
    copy->version = 2;
    copy->record_bytes = sizeof(copy->records[0]);
    /* Publish an empty snapshot too, so a previous boot cannot supply matches. */
    osvgpu_wddm_record_binary(L"GpuVaWatchedMappingTrace", copy, sizeof(*copy));
    ExFreePoolWithTag(copy, OSVGPU_WDDM_ALLOCATION_TAG);
    osvgpu_binding_history *bindings = ExAllocatePool2(POOL_FLAG_NON_PAGED,
        sizeof(*bindings), OSVGPU_WDDM_ALLOCATION_TAG);
    if (bindings != NULL) {
        KIRQL bind_irql;
        KeAcquireSpinLock(&adapter->graphics_submit_lock, &bind_irql);
        RtlCopyMemory(bindings, &adapter->channel_bindings, sizeof(*bindings));
        KeReleaseSpinLock(&adapter->graphics_submit_lock, bind_irql);
        bindings->version = 2;
        bindings->record_bytes = sizeof(bindings->records[0]);
        osvgpu_wddm_record_binary(L"GpuVaChannelBindingTrace", bindings, sizeof(*bindings));
        ExFreePoolWithTag(bindings, OSVGPU_WDDM_ALLOCATION_TAG);
    }
    osvgpu_submit_history *submits = ExAllocatePool2(POOL_FLAG_NON_PAGED,
        sizeof(*submits), OSVGPU_WDDM_ALLOCATION_TAG);
    if (submits == NULL)
        return;
    KIRQL irql;
    KeAcquireSpinLock(&adapter->graphics_submit_lock, &irql);
    RtlCopyMemory(submits, &adapter->submit_history, sizeof(*submits));
    KeReleaseSpinLock(&adapter->graphics_submit_lock, irql);
    submits->version = 2;
    submits->record_bytes = sizeof(submits->records[0]);
    if (submits->count != 0)
        osvgpu_wddm_record_binary(L"GpuVaFenceHistoryTrace", submits, sizeof(*submits));
    ExFreePoolWithTag(submits, OSVGPU_WDDM_ALLOCATION_TAG);
}
#endif

static VOID osvgpu_wddm_graphics_timeout_worker(
    PDEVICE_OBJECT device_object, PVOID context)
{
    osvgpu_wddm_adapter *adapter = context;

    UNREFERENCED_PARAMETER(device_object);
    osvgpu_wddm_record_binary(L"WddmAsyncTerminalTimeoutTrace",
        &adapter->graphics_timeout_snapshot,
        sizeof(adapter->graphics_timeout_snapshot));
    osvgpu_wddm_export_va_history(adapter);
#if OSVGPU_INTERNAL_GPUMMU && OSVGPU_INTERNAL_NVUMD_SUBMIT
    osvgpu_wddm_export_mapping_history(adapter);
#endif
    /* Final adapter access. Stop and remove wait for the pending write. */
    InterlockedExchange(&adapter->graphics_timeout_work_pending, 0);
}

#include "osvgpu_wddm_ringlog.inc"

/* Called under graphics_submit_lock. There is one terminal poll per
 * timer lifetime: timeout leaves the head active and does not rearm.
 * Stop drains this write before the adapter can start again. */
#if !defined(OSVGPU_WDDM_REPLAY) || !defined(osvgpu_wddm_queue_graphics_timeout_snapshot)
static VOID osvgpu_wddm_queue_graphics_timeout_snapshot(
    osvgpu_wddm_adapter *adapter, ULONG polls, ULONG semaphore,
    ULONG gpget, ULONG expected_gpget, ULONG timeout_count)
{
    ULONGLONG qpc_time;

    osvgpu_ringlog_append(OSVGPU_RINGLOG_FAULT,
        (ULONG)adapter->graphics_pending_fence_id, (ULONG)STATUS_IO_TIMEOUT);
    adapter->graphics_timeout_snapshot = (osvgpu_wddm_timeout_snapshot) {
        .version = 1,
        .timeout_count = timeout_count,
        .interrupt_time_100ns = KeQueryInterruptTimePrecise(&qpc_time),
        .pending_fence = (ULONGLONG)adapter->graphics_pending_fence_id,
        .completed_fence = (ULONGLONG)adapter->graphics_completed_fence_id,
        .poll_count = polls,
        .semaphore = semaphore,
        .gpget = gpget,
        .expected_gpget = expected_gpget,
        .queue_depth = adapter->graphics_queue_count,
        .queue_high_water = adapter->graphics_queue_high_water,
        .submit_active = (ULONG)adapter->graphics_submit_active,
        .last_submit_status = (ULONG)adapter->graphics_last_submit_status,
    };
    /* Give the terminal write its own work item and registry value so
     * the periodic observer can neither coalesce it nor overwrite it. */
    InterlockedExchange(&adapter->graphics_timeout_work_pending, 1);
    IoQueueWorkItem(adapter->graphics_timeout_work_item,
                    osvgpu_wddm_graphics_timeout_worker,
                    DelayedWorkQueue, adapter);
}
#endif

static VOID osvgpu_wddm_wait_graphics_snapshot_workers(
    osvgpu_wddm_adapter *adapter)
{
    LARGE_INTEGER delay;

    if (adapter == NULL)
        return;
    delay.QuadPart = -10000;
    while (InterlockedCompareExchange(
               &adapter->graphics_snapshot_work_queued, 0, 0) != 0 ||
           InterlockedCompareExchange(
               &adapter->graphics_timeout_work_pending, 0, 0) != 0)
        (void)KeDelayExecutionThread(KernelMode, FALSE, &delay);
}

#if !defined(OSVGPU_WDDM_REPLAY) || !defined(osvgpu_wddm_record_qai)
static void osvgpu_wddm_record_qai(ULONG sequence, PCWSTR field, ULONGLONG data)
{
    WCHAR name[64] = L"QAI";
    ULONG n = sequence % 16;
    WCHAR digits[10];
    ULONG digit_count = 0;
    SIZE_T at = 3;

    do {
        digits[digit_count++] = (WCHAR)(L'0' + (n % 10));
        n /= 10;
    } while (n != 0 && digit_count < RTL_NUMBER_OF(digits));
    while (digit_count != 0)
        name[at++] = digits[--digit_count];
    name[at++] = L'_';
    while (*field != L'\0' && at < RTL_NUMBER_OF(name) - 1)
        name[at++] = *field++;
    name[at] = L'\0';
    osvgpu_wddm_record_qword(name, data);
}
#endif

#if !defined(OSVGPU_WDDM_REPLAY) || !defined(osvgpu_wddm_record_descriptor)
static void osvgpu_wddm_record_descriptor(ULONG sequence, PCWSTR field,
                                          ULONGLONG data)
{
    WCHAR name[64] = L"DD";
    ULONG n = sequence % 8;
    WCHAR digits[10];
    ULONG digit_count = 0;
    SIZE_T at = 2;

    do {
        digits[digit_count++] = (WCHAR)(L'0' + (n % 10));
        n /= 10;
    } while (n != 0 && digit_count < RTL_NUMBER_OF(digits));
    while (digit_count != 0)
        name[at++] = digits[--digit_count];
    name[at++] = L'_';
    while (*field != L'\0' && at < RTL_NUMBER_OF(name) - 1)
        name[at++] = *field++;
    name[at] = L'\0';
    osvgpu_wddm_record_qword(name, data);
}
#endif

static void osvgpu_wddm_record_qi(ULONG sequence, PCWSTR field, ULONGLONG data)
{
    WCHAR name[64] = L"QI";
    ULONG n = sequence % 16;
    WCHAR digits[10];
    ULONG digit_count = 0;
    SIZE_T at = 2;

    do {
        digits[digit_count++] = (WCHAR)(L'0' + (n % 10));
        n /= 10;
    } while (n != 0 && digit_count < RTL_NUMBER_OF(digits));
    while (digit_count != 0)
        name[at++] = digits[--digit_count];
    name[at++] = L'_';
    while (*field != L'\0' && at < RTL_NUMBER_OF(name) - 1)
        name[at++] = *field++;
    name[at] = L'\0';
    osvgpu_wddm_record_qword(name, data);
}

static void osvgpu_wddm_record_start_trace(ULONG stage, NTSTATUS status)
{
    LARGE_INTEGER system_time;

    KeQuerySystemTimePrecise(&system_time);
    osvgpu_wddm_record_qword(L"StartTraceAttemptId",
        (ULONG)InterlockedCompareExchange(&osvgpu_wddm_start_attempt_id, 0, 0));
    osvgpu_wddm_record_qword(L"StartTraceTime100ns",
                             (ULONGLONG)system_time.QuadPart);
    osvgpu_wddm_record_qword(L"StartTrace",
                             ((ULONGLONG)stage << 32) | (ULONG)status);
}

/* Persist the last point reached in StartDevice, including operations that
 * never return.  This is deliberately a single registry value so it can be
 * polled while a device start is in progress. */
static void osvgpu_wddm_record_start_phase(ULONG phase, NTSTATUS status)
{
    osvgpu_ringlog_append(OSVGPU_RINGLOG_START_PHASE, phase, (ULONG)status);
    osvgpu_wddm_record_qword(L"StartPhaseTrace",
                             ((ULONGLONG)phase << 32) | (ULONG)status);
}

static void osvgpu_wddm_record_rpc_trace(ULONG result, ULONG put, ULONG get,
                                         const ULONG header[4])
{
    ULONGLONG ring = (ULONGLONG)result |
                     ((ULONGLONG)(put & 0xffffu) << 32) |
                     ((ULONGLONG)(get & 0xffffu) << 48);
    ULONGLONG response = (ULONGLONG)header[0] |
                         ((ULONGLONG)header[1] << 32);
    ULONGLONG function = (ULONGLONG)header[2] |
                         ((ULONGLONG)header[3] << 32);

    osvgpu_wddm_record_qword(L"RpcRingTrace", ring);
    osvgpu_wddm_record_qword(L"RpcHeaderTrace", response);
    osvgpu_wddm_record_qword(L"RpcFunctionTrace", function);
}

static ULONGLONG osvgpu_wddm_pack_words(const ULONG words[4], ULONG first)
{
    return (ULONGLONG)words[first] |
           ((ULONGLONG)words[first + 1] << 32);
}

static void osvgpu_wddm_record_copy_trace(
    const ULONG expected[4], const ULONG actual[4], ULONG semaphore,
    NTSTATUS status)
{
    osvgpu_wddm_record_qword(L"GpuCopyExpected0Trace",
                             osvgpu_wddm_pack_words(expected, 0));
    osvgpu_wddm_record_qword(L"GpuCopyExpected1Trace",
                             osvgpu_wddm_pack_words(expected, 2));
    osvgpu_wddm_record_qword(L"GpuCopyReadback0Trace",
                             osvgpu_wddm_pack_words(actual, 0));
    osvgpu_wddm_record_qword(L"GpuCopyReadback1Trace",
                             osvgpu_wddm_pack_words(actual, 2));
    osvgpu_wddm_record_qword(L"GpuCopySemaphoreTrace", semaphore);
    osvgpu_wddm_record_qword(L"GpuCopyStatusTrace", (ULONG)status);
}

static void osvgpu_wddm_free_unpublished(osvgpu_wddm_adapter *adapter)
{
    /* Publishing the ring PFNs does not disclose the message PFN. Once
     * disclosed, keep the message backing even after an acknowledged RPC. */
    if (!adapter->message_published && adapter->message_page != NULL) {
        MmFreeContiguousMemory(adapter->message_page);
        adapter->message_page = NULL;
    }
    if (adapter->rings_published)
        return;
    if (adapter->send_page != NULL)
        MmFreeContiguousMemory(adapter->send_page);
    if (adapter->recv_page != NULL)
        MmFreeContiguousMemory(adapter->recv_page);
    adapter->send_page = NULL;
    adapter->recv_page = NULL;
    adapter->send_pfn = 0;
    adapter->recv_pfn = 0;
}

#if OSVGPU_INTERNAL_SAME_BOOT_ADOPT
static BOOLEAN osvgpu_wddm_bar_has_dword(const osvgpu_wddm_adapter *adapter,
                                         ULONG offset)
{
    return adapter->bar0 != NULL && adapter->bar0_length >= sizeof(ULONG) &&
        offset <= adapter->bar0_length - sizeof(ULONG) &&
        (((ULONG_PTR)adapter->bar0 + offset) & (sizeof(ULONG) - 1)) == 0;
}

static ULONG osvgpu_wddm_read_bar_dword(const osvgpu_wddm_adapter *adapter,
                                       ULONG offset)
{
    return READ_REGISTER_ULONG((PULONG)((PUCHAR)adapter->bar0 + offset));
}

static BOOLEAN osvgpu_wddm_read_ring_pair(const osvgpu_wddm_adapter *adapter,
                                         osvgpu_wddm_ring_pair *pair)
{
    const ULONG base = OSVGPU_BAR0_RPC;
    if (!osvgpu_wddm_bar_has_dword(adapter, base + OSVGPU_RPC_RECV_HI))
        return FALSE;
    const ULONG send_hi = osvgpu_wddm_read_bar_dword(adapter, base + OSVGPU_RPC_SEND_HI);
    const ULONG send_lo = osvgpu_wddm_read_bar_dword(adapter, base + OSVGPU_RPC_SEND_LO);
    const ULONG recv_hi = osvgpu_wddm_read_bar_dword(adapter, base + OSVGPU_RPC_RECV_HI);
    const ULONG recv_lo = osvgpu_wddm_read_bar_dword(adapter, base + OSVGPU_RPC_RECV_LO);
    pair->send = ((ULONGLONG)send_hi << 32) | send_lo;
    pair->recv = ((ULONGLONG)recv_hi << 32) | recv_lo;
    return TRUE;
}

static BOOLEAN osvgpu_wddm_same_ring_pair(osvgpu_wddm_ring_pair a,
                                         osvgpu_wddm_ring_pair b)
{
    return a.send == b.send && a.recv == b.recv;
}

static BOOLEAN osvgpu_wddm_ring_descriptors(uint64_t send_pfn, uint64_t recv_pfn,
                                            osvgpu_wddm_ring_pair *pair)
{
    uint32_t send_hi, send_lo, recv_hi, recv_lo;

    if (send_pfn == 0 || recv_pfn == 0 || send_pfn == recv_pfn ||
        osvgpu_ring_desc_encode(send_pfn, 1, &send_hi, &send_lo) != OSVGPU_OK ||
        osvgpu_ring_desc_encode(recv_pfn, 1, &recv_hi, &recv_lo) != OSVGPU_OK)
        return FALSE;
    pair->send = ((ULONGLONG)send_hi << 32) | send_lo;
    pair->recv = ((ULONGLONG)recv_hi << 32) | recv_lo;
    return TRUE;
}

static BOOLEAN osvgpu_wddm_adopt_record_valid(const osvgpu_wddm_adopt_record *record)
{
    return record->version == OSVGPU_ADOPT_RECORD_VERSION &&
        record->flags == OSVGPU_ADOPT_MODE &&
        RtlCompareMemory(&record->layout, &osvgpu_wddm_adopt_layout_v4,
                         sizeof(record->layout)) == sizeof(record->layout) &&
        record->message_pfn != 0 && record->message_pfn != record->send_pfn &&
        record->message_pfn != record->recv_pfn;
}

/* An in-page ring keeps put at +8 and get at +12. Packed as put | get << 32. */
static ULONGLONG osvgpu_wddm_ring_positions(PVOID page)
{
    KeMemoryBarrier();
    return (ULONGLONG)*(volatile ULONG *)((PUCHAR)page + 8) |
           ((ULONGLONG)*(volatile ULONG *)((PUCHAR)page + 12) << 32);
}

static BOOLEAN osvgpu_wddm_ring_at_rest(ULONGLONG positions)
{
    const ULONG put = (ULONG)positions, get = (ULONG)(positions >> 32);
    return put < OSVGPU_RING_BYTES && (put % OSVGPU_RING_ENTRY_BYTES) == 0 &&
        put == get;
}

/* The previous instance's mapping of a page it never freed. Use it only if
 * it is still a valid kernel mapping of exactly that PFN. */
static PVOID osvgpu_wddm_kept_mapping(uint64_t va, uint64_t pfn)
{
    PVOID page = (PVOID)(ULONG_PTR)va;

    if (va == 0 || (va & (PAGE_SIZE - 1)) != 0 || pfn == 0 ||
        page < MM_SYSTEM_RANGE_START || !MmIsAddressValid(page) ||
        (uint64_t)MmGetPhysicalAddress(page).QuadPart != (pfn << PAGE_SHIFT))
        return NULL;
    return page;
}

static NTSTATUS osvgpu_wddm_open_unload_key(PHANDLE key, BOOLEAN create)
{
    UNICODE_STRING path = RTL_CONSTANT_STRING(L"\\Registry\\Machine\\HARDWARE\\OSVGPU-Unload");
    SECURITY_DESCRIPTOR descriptor;
    OBJECT_ATTRIBUTES attributes;
    ACL empty_acl;
    ULONG security[32], bytes;
    PSID owner;
    PACL dacl;
    BOOLEAN present, defaulted;
    const ACCESS_MASK access = KEY_QUERY_VALUE | KEY_SET_VALUE | READ_CONTROL;
    NTSTATUS status;

    /* HARDWARE is a volatile hive. The instance ID is the value name.
     * Restrict user-mode access even if the hive grants inherited access. */
    status = RtlCreateSecurityDescriptor(&descriptor, SECURITY_DESCRIPTOR_REVISION);
    if (status != STATUS_SUCCESS)
        return status;
    status = RtlCreateAcl(&empty_acl, sizeof(empty_acl), ACL_REVISION);
    if (status != STATUS_SUCCESS)
        return status;
    status = RtlSetDaclSecurityDescriptor(&descriptor, TRUE, &empty_acl, FALSE);
    if (status != STATUS_SUCCESS)
        return status;
    status = RtlSetOwnerSecurityDescriptor(&descriptor, SeExports->SeLocalSystemSid, FALSE);
    if (status != STATUS_SUCCESS)
        return status;
    descriptor.Control |= SE_DACL_PROTECTED;
    InitializeObjectAttributes(&attributes, &path,
        OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, &descriptor);
    status = create ? ZwCreateKey(key, access, &attributes, 0, NULL,
                                 REG_OPTION_VOLATILE | REG_OPTION_OPEN_LINK, NULL)
                    : ZwOpenKeyEx(key, access, &attributes, REG_OPTION_OPEN_LINK);
    if (status != STATUS_SUCCESS)
        return status;

    /* A pre-existing key must have the same restrictive security. */
    status = ZwQuerySecurityObject(*key, OWNER_SECURITY_INFORMATION |
        DACL_SECURITY_INFORMATION, (PSECURITY_DESCRIPTOR)security,
        sizeof(security), &bytes);
    if (status == STATUS_SUCCESS &&
        RtlGetOwnerSecurityDescriptor((PSECURITY_DESCRIPTOR)security,
                                      &owner, &defaulted) == STATUS_SUCCESS &&
        owner != NULL && RtlEqualSid(owner, SeExports->SeLocalSystemSid) &&
        RtlGetDaclSecurityDescriptor((PSECURITY_DESCRIPTOR)security, &present,
                                     &dacl, &defaulted) == STATUS_SUCCESS &&
        present && dacl != NULL && dacl->AceCount == 0)
        return STATUS_SUCCESS;
    ZwClose(*key);
    return STATUS_ACCESS_DENIED;
}

/* Read and delete this instance's record. Every start that reaches ring setup
 * consumes it, so a record cannot outlive a cold start or serve twice. */
static ULONG osvgpu_wddm_consume_adopt_record(const osvgpu_wddm_adapter *adapter,
                                              osvgpu_wddm_adopt_record *record)
{
    UNICODE_STRING name;
    HANDLE key;
    ULONG bytes = 0;
    ULONG storage[(offsetof(KEY_VALUE_PARTIAL_INFORMATION, Data) +
                   sizeof(osvgpu_wddm_adopt_record)) / sizeof(ULONG)];
    PKEY_VALUE_PARTIAL_INFORMATION value = (PKEY_VALUE_PARTIAL_INFORMATION)storage;
    ULONG result = OSVGPU_ADOPT_NO_RECORD;

    RtlInitUnicodeString(&name, adapter->source_identity_instance);
    KeWaitForSingleObject(&osvgpu_wddm_unload_mutex, Executive, KernelMode, FALSE, NULL);
    if (osvgpu_wddm_open_unload_key(&key, FALSE) == STATUS_SUCCESS) {
        const NTSTATUS query = ZwQueryValueKey(key, &name, KeyValuePartialInformation,
                                               value, sizeof(storage), &bytes);
        const NTSTATUS deleted = ZwDeleteValueKey(key, &name);
        const NTSTATUS closed = ZwClose(key);
        if (query != STATUS_OBJECT_NAME_NOT_FOUND && deleted == STATUS_SUCCESS &&
            closed == STATUS_SUCCESS) {
            result = OSVGPU_ADOPT_BAD_RECORD;
            if (query == STATUS_SUCCESS && bytes == sizeof(storage) &&
                value->Type == REG_BINARY && value->DataLength == sizeof(*record)) {
                RtlCopyMemory(record, value->Data, sizeof(*record));
                result = OSVGPU_ADOPT_NONE;
            }
        }
    }
    KeReleaseMutex(&osvgpu_wddm_unload_mutex, FALSE);
    return result;
}

/* Adopt the rings named by valid BAR0 descriptors if this boot's record for
 * this instance names the same pages, their kept mappings still map them, and
 * both rings are at rest. Writes no BAR0 register. Returns OSVGPU_ADOPT_*. */
static ULONG osvgpu_wddm_adopt_rings(osvgpu_wddm_adapter *adapter,
                                     osvgpu_wddm_ring_pair observed)
{
    osvgpu_wddm_adopt_record record = {0};
    osvgpu_wddm_ring_pair expected;
    PVOID send, recv, message;
    ULONGLONG send_positions, recv_positions;
    ULONG result;
    uint32_t message_hi, message_lo;
    const BOOLEAN inherited = ((observed.send | observed.recv) & OSVGPU_DESC_VALID) != 0;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || !adapter->source_identity_chars)
        return inherited ? OSVGPU_ADOPT_CONTEXT : OSVGPU_ADOPT_NONE;
    result = osvgpu_wddm_consume_adopt_record(adapter, &record);
    if (!inherited)
        return OSVGPU_ADOPT_NONE;
    if (result != OSVGPU_ADOPT_NONE)
        return result;
    if (!osvgpu_wddm_adopt_record_valid(&record) ||
        !osvgpu_wddm_ring_descriptors(record.send_pfn, record.recv_pfn, &expected))
        return OSVGPU_ADOPT_BAD_RECORD;
    if (!osvgpu_wddm_same_ring_pair(expected, observed))
        return OSVGPU_ADOPT_DESCRIPTORS;
    send = osvgpu_wddm_kept_mapping(record.send_va, record.send_pfn);
    recv = osvgpu_wddm_kept_mapping(record.recv_va, record.recv_pfn);
    message = osvgpu_wddm_kept_mapping(record.message_va, record.message_pfn);
    if (send == NULL || recv == NULL || message == NULL)
        return OSVGPU_ADOPT_MAPPING;

    send_positions = osvgpu_wddm_ring_positions(send);
    recv_positions = osvgpu_wddm_ring_positions(recv);
    osvgpu_wddm_record_qword(L"RingAdoptSendPositionsTrace", send_positions);
    osvgpu_wddm_record_qword(L"RingAdoptRecvPositionsTrace", recv_positions);
    osvgpu_wddm_record_qword(L"RingAdoptRecordPositionsTrace",
                             (ULONGLONG)record.send_put |
                             ((ULONGLONG)record.recv_put << 32));
    osvgpu_wddm_record_qword(L"RingAdoptBarIndexTrace",
        (ULONGLONG)osvgpu_wddm_read_bar_dword(adapter, OSVGPU_BAR0_RPC + OSVGPU_RPC_SEND_PUT) |
        ((ULONGLONG)osvgpu_wddm_read_bar_dword(adapter, OSVGPU_BAR0_RPC + OSVGPU_RPC_SEND_GET) << 32));
    osvgpu_wddm_record_qword(L"RingAdoptEntryTrace",
                             (ULONGLONG)*(volatile ULONG *)send |
                             ((ULONGLONG)*(volatile ULONG *)((PUCHAR)send + 4) << 32));
    osvgpu_wddm_record_qword(L"RingAdoptSequenceTrace", record.rpc_sequence);
    osvgpu_wddm_record_qword(L"RingAdoptSessionTrace", record.session_state);
    if (!osvgpu_wddm_ring_at_rest(send_positions) ||
        !osvgpu_wddm_ring_at_rest(recv_positions) ||
        record.send_put != (ULONG)send_positions || record.recv_put != (ULONG)recv_positions)
        return OSVGPU_ADOPT_POSITIONS;

    /* Every retained exchange publishes its message descriptor at offset
     * zero. The matched BAR0 send page independently identifies the DMA page. */
    if (osvgpu_ring_desc_encode(record.message_pfn, 0, &message_hi, &message_lo) != OSVGPU_OK ||
        *(volatile ULONG *)send != message_lo ||
        *(volatile ULONG *)((PUCHAR)send + 4) != message_hi)
        return OSVGPU_ADOPT_MESSAGE_ENTRY;

    /* The stop exchange validated and acknowledged this reply. Compare the
     * fields the record carries before guest info overwrites the message. */
    const volatile ULONG *reply = message;
    if (reply[0] != OSVGPU_RPC_VERSION_V03_00 || reply[1] != OSVGPU_RPC_SIGNATURE ||
        reply[2] != OSVGPU_FREE_MESSAGE || reply[3] != OSVGPU_FN_FREE ||
        reply[4] != record.session_state || reply[4] == OSVGPU_RPC_RESULT_PENDING ||
        (reply[5] != 0 && reply[5] != OSVGPU_RPC_RESULT_PENDING) ||
        reply[6] != 0x1000u + record.rpc_sequence)
        return OSVGPU_ADOPT_FREE_REPLY;

    adapter->send_page = send;
    adapter->recv_page = recv;
    adapter->message_page = message;
    adapter->send_pfn = record.send_pfn;
    adapter->recv_pfn = record.recv_pfn;
    adapter->rings_published = TRUE;
    adapter->message_published = TRUE;
    adapter->rings_adopted = TRUE;
    adapter->adopt_session_state = record.session_state;
    osvgpu_wddm_record_qword(L"RingAllocatedSendPfnTrace", record.send_pfn);
    osvgpu_wddm_record_qword(L"RingAllocatedRecvPfnTrace", record.recv_pfn);
    return OSVGPU_ADOPT_DONE;
}
#endif

static NTSTATUS osvgpu_wddm_prepare_rings(osvgpu_wddm_adapter *adapter)
{
    ULONG send_lo, send_hi, recv_lo, recv_hi;
    LARGE_INTEGER system_time;
    NTSTATUS status;

    if (adapter->send_page != NULL && adapter->recv_page != NULL)
        return STATUS_SUCCESS;

    /* Reset all branch markers first: registry diagnostics persist across
     * device restarts, so every value below must belong to this attempt. */
    KeQuerySystemTimePrecise(&system_time);
    osvgpu_wddm_record_qword(L"RingPrepareAttemptTime100ns",
                             (ULONGLONG)system_time.QuadPart);
    osvgpu_wddm_record_qword(L"RingPreparePathTrace", 0);
    osvgpu_wddm_record_qword(L"RingInheritedDescriptorTrace", 0);
    osvgpu_wddm_record_qword(L"RingAllocSendStatusTrace", STATUS_PENDING);
    osvgpu_wddm_record_qword(L"RingAllocRecvStatusTrace", STATUS_PENDING);
    osvgpu_wddm_record_qword(L"RingPrepareStatusTrace", STATUS_PENDING);

#if OSVGPU_INTERNAL_SAME_BOOT_ADOPT
    if (!osvgpu_wddm_bar_has_dword(adapter, OSVGPU_BAR0_RPC + OSVGPU_RPC_RECV_HI))
        return STATUS_DEVICE_CONFIGURATION_ERROR;
#endif
    send_lo = READ_REGISTER_ULONG((PULONG)((PUCHAR)adapter->bar0 +
                            OSVGPU_BAR0_RPC + OSVGPU_RPC_SEND_LO));
    send_hi = READ_REGISTER_ULONG((PULONG)((PUCHAR)adapter->bar0 +
                            OSVGPU_BAR0_RPC + OSVGPU_RPC_SEND_HI));
    recv_lo = READ_REGISTER_ULONG((PULONG)((PUCHAR)adapter->bar0 +
                            OSVGPU_BAR0_RPC + OSVGPU_RPC_RECV_LO));
    recv_hi = READ_REGISTER_ULONG((PULONG)((PUCHAR)adapter->bar0 +
                            OSVGPU_BAR0_RPC + OSVGPU_RPC_RECV_HI));
    osvgpu_wddm_record_qword(L"RingDescriptorBeforeSend",
                             (ULONGLONG)send_lo |
                             ((ULONGLONG)send_hi << 32));
    osvgpu_wddm_record_qword(L"RingDescriptorBeforeRecv",
                             (ULONGLONG)recv_lo |
                             ((ULONGLONG)recv_hi << 32));

    /* A warm reboot can retain the host's descriptors after Windows has
     * lost ownership of the pages. A fresh adapter can neither adopt those
     * PFNs nor replace live rings without a host worker reset. */
#if OSVGPU_INTERNAL_SAME_BOOT_ADOPT
    {
        const osvgpu_wddm_ring_pair observed = {
            ((ULONGLONG)send_hi << 32) | send_lo, ((ULONGLONG)recv_hi << 32) | recv_lo
        };
        const ULONG adopt = osvgpu_wddm_adopt_rings(adapter, observed);

        osvgpu_wddm_record_qword(L"RingAdoptTrace", adopt);
        if (adopt == OSVGPU_ADOPT_DONE) {
            osvgpu_wddm_record_qword(L"RingInheritedDescriptorTrace", 1);
            osvgpu_wddm_record_qword(L"RingPreparePathTrace", 4);
            return STATUS_SUCCESS;
        }
    }
#endif
    if (((send_lo | recv_lo) & OSVGPU_DESC_VALID) != 0) {
        osvgpu_wddm_record_qword(L"RingInheritedDescriptorTrace", 1);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    osvgpu_wddm_record_qword(L"RingPreparePathTrace", 3);
    adapter->send_page = osvgpu_wddm_alloc_page();
    status = adapter->send_page != NULL ? STATUS_SUCCESS :
                                          STATUS_INSUFFICIENT_RESOURCES;
    osvgpu_wddm_record_qword(L"RingAllocSendStatusTrace", (ULONG)status);
    adapter->recv_page = osvgpu_wddm_alloc_page();
    status = adapter->recv_page != NULL ? STATUS_SUCCESS :
                                          STATUS_INSUFFICIENT_RESOURCES;
    osvgpu_wddm_record_qword(L"RingAllocRecvStatusTrace", (ULONG)status);
    if (adapter->send_page == NULL || adapter->recv_page == NULL) {
        osvgpu_wddm_free_unpublished(adapter);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    adapter->send_pfn = (uint64_t)MmGetPhysicalAddress(
        adapter->send_page).QuadPart >> PAGE_SHIFT;
    adapter->recv_pfn = (uint64_t)MmGetPhysicalAddress(
        adapter->recv_page).QuadPart >> PAGE_SHIFT;
    osvgpu_wddm_record_qword(L"RingReuseModeTrace", 2);
    osvgpu_wddm_record_qword(L"RingAllocatedSendPfnTrace",
                             adapter->send_pfn);
    osvgpu_wddm_record_qword(L"RingAllocatedRecvPfnTrace",
                             adapter->recv_pfn);
    return STATUS_SUCCESS;
}

static void osvgpu_wddm_unmap_bar(osvgpu_wddm_adapter *adapter)
{
    if (adapter->bar0 != NULL) {
        MmUnmapIoSpace(adapter->bar0, adapter->bar0_length);
        adapter->bar0 = NULL;
        adapter->bar0_length = 0;
    }
}

/* Result completion precedes the host's receive-ring publication. Wait for
 * both sides before acknowledging; otherwise the host stops when its reply
 * ring fills even though the guest has read every result from message memory. */
static NTSTATUS osvgpu_wddm_ack_rpc_reply(osvgpu_wddm_adapter *adapter,
                                          ULONG send_put)
{
    ULONG attempt;
    for (attempt = 0; attempt < 200; ++attempt) {
        ULONG send_get, recv_put, recv_get;
        LARGE_INTEGER delay;
        KeMemoryBarrier();
        send_get = *(volatile ULONG *)((PUCHAR)adapter->send_page + 12);
        recv_put = *(volatile ULONG *)((PUCHAR)adapter->recv_page + 8);
        recv_get = *(volatile ULONG *)((PUCHAR)adapter->recv_page + 12);
        if (recv_put >= OSVGPU_RING_BYTES || recv_get >= OSVGPU_RING_BYTES ||
            (recv_put % OSVGPU_RING_ENTRY_BYTES) != 0 ||
            (recv_get % OSVGPU_RING_ENTRY_BYTES) != 0)
            return STATUS_DEVICE_PROTOCOL_ERROR;
        if (send_get == send_put && recv_put != recv_get) {
            *(volatile ULONG *)((PUCHAR)adapter->recv_page + 12) = recv_put;
            KeMemoryBarrier();
            return STATUS_SUCCESS;
        }
        delay.QuadPart = -100000LL;
        (void)KeDelayExecutionThread(KernelMode, FALSE, &delay);
    }
    return STATUS_IO_TIMEOUT;
}

enum {
    OSVGPU_RPC_FAILED_DESCRIPTOR = 1, /* The message page has no ring descriptor. */
    OSVGPU_RPC_FAILED_NOT_CONSUMED,   /* The previous request was not consumed. */
    OSVGPU_RPC_FAILED_SEND_RING,      /* The send ring indices are not at rest. */
    OSVGPU_RPC_FAILED_STORES,         /* The doorbell stores could not be made. */
    OSVGPU_RPC_FAILED_NO_REPLY,       /* No reply in the time allowed. */
    OSVGPU_RPC_FAILED_REPLY_HEADER,   /* The reply is not this request's. */
    OSVGPU_RPC_FAILED_ACK,            /* The reply could not be acknowledged. */
    /* Since card #230, what poisons the channel outside rpc_exchange. The
     * record is the same, with these steps, and is written only where nothing
     * had poisoned the channel before. */
    OSVGPU_RPC_POISONED_BOOTSTRAP_SEND = 0x101, /* The first message's stores or wait. */
    OSVGPU_RPC_POISONED_BOOTSTRAP_NO_REPLY,     /* Guest info got no reply. */
    OSVGPU_RPC_POISONED_BOOTSTRAP_REPLY,        /* Its reply is not this request's. */
    OSVGPU_RPC_POISONED_BOOTSTRAP_ACK,          /* Its reply could not be acknowledged. */
    OSVGPU_RPC_POISONED_MAP_ADDRESS,  /* A new virtual allocation's address is unusable. */
    OSVGPU_RPC_POISONED_MAP_ENCODE,   /* Its map could not be encoded. */
    OSVGPU_RPC_POISONED_MAP_FAILED,   /* Its map failed. */
    OSVGPU_RPC_POISONED_ALIAS_FREE,   /* A failed compute alias could not be freed. */
    OSVGPU_RPC_POISONED_COPY,         /* A copy-engine transfer did not complete. */
};

/* CeTokenRefusalTrace (cards #159 and #203): the refused reply's first 64
 * bytes, then a version and which start wrote them. */
typedef struct osvgpu_wddm_ce_token_refusal {
    ULONG reply[16];
    ULONG version, start_attempt;
    ULONGLONG time_100ns;
} osvgpu_wddm_ce_token_refusal;
_Static_assert(sizeof(osvgpu_wddm_ce_token_refusal) == 80, "CeTokenRefusalTrace layout");

/* Which start a failure record belongs to. Both records stay in the registry
 * until the next failure, across starts and boots. The attempt id counts the
 * starts since the driver was loaded, so it repeats after a reboot; the system
 * time tells those apart. A record is this start's if its attempt equals
 * StartAttemptIdTrace and its time is not before StartAttemptTime100ns. */
static void osvgpu_wddm_failure_stamp(ULONG *start_attempt, ULONGLONG *time_100ns)
{
    LARGE_INTEGER now;

    KeQuerySystemTimePrecise(&now);
    *start_attempt = (ULONG)InterlockedCompareExchange(
        &osvgpu_wddm_start_attempt_id, 0, 0);
    *time_100ns = (ULONGLONG)now.QuadPart;
}

static void osvgpu_wddm_record_ce_token_refusal(const void *message)
{
    osvgpu_wddm_ce_token_refusal refusal = {0};

    RtlCopyMemory(refusal.reply, message, sizeof(refusal.reply));
    refusal.version = 2;
    osvgpu_wddm_failure_stamp(&refusal.start_attempt, &refusal.time_100ns);
    osvgpu_wddm_record_binary(L"CeTokenRefusalTrace", &refusal, sizeof(refusal));
}

/* The registry takes a value only at PASSIVE_LEVEL, and rpc_mutex and
 * escape_mutex are fast mutexes, whose holder runs at APC_LEVEL. So a record
 * waits in the adapter. This writes it if the caller can: it runs after
 * rpc_mutex is released, for callers that held nothing else, and after every
 * release of escape_mutex, which most runtime RPC callers hold. */
static void osvgpu_wddm_write_rpc_failure(osvgpu_wddm_adapter *adapter)
{
    osvgpu_wddm_rpc_failure failure = {0};

    if (!adapter->rpc_failure_waiting || KeGetCurrentIrql() != PASSIVE_LEVEL)
        return;
    ExAcquireFastMutex(&adapter->rpc_mutex);
    const BOOLEAN waiting = adapter->rpc_failure_waiting;
    if (waiting)
        failure = adapter->rpc_failure;
    adapter->rpc_failure_waiting = FALSE;
    ExReleaseFastMutex(&adapter->rpc_mutex);
    if (waiting)
        osvgpu_wddm_record_binary(L"RpcFailureTrace", &failure,
                                  sizeof(failure));
}

#if !defined(OSVGPU_WDDM_REPLAY) || !defined(osvgpu_wddm_escape_unlock)
static void osvgpu_wddm_escape_unlock(osvgpu_wddm_adapter *adapter)
{
    ExReleaseFastMutex(&adapter->escape_mutex);
    osvgpu_wddm_write_rpc_failure(adapter);
}
#endif

/* What a record says of the channel as it is now. */
static void osvgpu_wddm_fill_rpc_failure(const osvgpu_wddm_adapter *adapter,
    osvgpu_wddm_rpc_failure *failure, ULONG step, ULONG function, ULONG length,
    ULONG sequence)
{
    size_t i;

    failure->version = 2;
    osvgpu_wddm_failure_stamp(&failure->start_attempt, &failure->time_100ns);
    failure->step = step;
    failure->function = function;
    failure->sequence = sequence;
    failure->length = length;
    if (adapter->send_page != NULL) {
        failure->send_put = *(volatile ULONG *)((PUCHAR)adapter->send_page + 8);
        failure->send_get = *(volatile ULONG *)((PUCHAR)adapter->send_page + 12);
    }
    if (adapter->message_page != NULL)
        for (i = 0; i < RTL_NUMBER_OF(failure->reply); ++i)
            failure->reply[i] =
                *(volatile ULONG *)((PUCHAR)adapter->message_page + i * 4);
}

/* Guest info keeps the channel poisoned while it runs, so a failure after its
 * message was published is recorded here. */
static void osvgpu_wddm_record_bootstrap_failure(
    osvgpu_wddm_adapter *adapter, ULONG step)
{
    osvgpu_wddm_rpc_failure failure = {0};

    osvgpu_wddm_fill_rpc_failure(adapter, &failure, step,
        OSVGPU_FN_SET_GUEST_SYSTEM_INFO, OSVGPU_GUEST_INFO_MESSAGE, 1);
    ExAcquireFastMutex(&adapter->rpc_mutex);
    adapter->rpc_failure = failure;
    adapter->rpc_failure_waiting = TRUE;
    ExReleaseFastMutex(&adapter->rpc_mutex);
    osvgpu_wddm_write_rpc_failure(adapter);
}

static NTSTATUS osvgpu_wddm_rpc_guest_info(osvgpu_wddm_adapter *adapter)
{
    osvgpu_guest_info guest = {0};
#if OSVGPU_INTERNAL_SAME_BOOT_ADOPT
    osvgpu_store stores[5];
#else
    osvgpu_store stores[4];
#endif
    size_t store_count = 0;
    uint32_t message_hi, message_lo;
    uint32_t put_after = 0;
    uint32_t put, get;
    uint32_t result = OSVGPU_RPC_RESULT_PENDING;
    uint32_t header[8];
    PHYSICAL_ADDRESS physical;
    size_t i;
    NTSTATUS status;
    ULONG step = OSVGPU_RPC_POISONED_BOOTSTRAP_SEND;

    if (adapter->guest_info_complete)
        return STATUS_SUCCESS;
    if (adapter->rpc_poisoned)
        return STATUS_IO_TIMEOUT;
    if (adapter->bar0 == NULL || adapter->send_page == NULL ||
        adapter->recv_page == NULL || adapter->message_page == NULL)
        return STATUS_DEVICE_NOT_READY;
    if (!adapter->rings_published) {
        RtlZeroMemory(adapter->send_page, PAGE_SIZE);
        RtlZeroMemory(adapter->recv_page, PAGE_SIZE);
    }
    RtlZeroMemory(adapter->message_page, PAGE_SIZE);

    physical = MmGetPhysicalAddress(adapter->message_page);
    if ((physical.QuadPart & (PAGE_SIZE - 1)) != 0 ||
        osvgpu_ring_desc_encode((uint64_t)physical.QuadPart >> 12, 0,
                                &message_hi, &message_lo) != OSVGPU_OK)
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    guest.vgx_major = OSVGPU_VGX_MAJOR_535;
    guest.vgx_minor = OSVGPU_VGX_MINOR_535;
    guest.changelist = 0;
    guest.driver_version = "osvgpu 0.1.0";
    guest.guest_version = "windrivers2";
    guest.guest_title = "osvgpu";
    if (osvgpu_encode_guest_info(adapter->message_page, PAGE_SIZE, &guest, 1) !=
        OSVGPU_OK)
        return STATUS_DATA_ERROR;

    if (!adapter->rings_published) {
        uint32_t send_hi, send_lo, recv_hi, recv_lo;

        if (osvgpu_ring_desc_encode(adapter->send_pfn, 1, &send_hi, &send_lo) !=
                OSVGPU_OK ||
            osvgpu_ring_desc_encode(adapter->recv_pfn, 1, &recv_hi, &recv_lo) !=
                OSVGPU_OK ||
            osvgpu_build_ring_setup(stores, RTL_NUMBER_OF(stores),
                                    &store_count, send_hi, send_lo, recv_hi,
                                    recv_lo) != OSVGPU_OK)
            return STATUS_DATA_ERROR;
        /* Keep the descriptor programming order from the 535 guest trace. */
        adapter->rings_published = TRUE;
        for (i = 0; i < store_count; ++i) {
            if (stores[i].where != OSVGPU_STORE_BAR0 ||
                stores[i].offset > adapter->bar0_length - sizeof(ULONG))
                return STATUS_DATA_ERROR;
            WRITE_REGISTER_ULONG(
                (PULONG)((PUCHAR)adapter->bar0 + stores[i].offset),
                stores[i].value);
        }
    }

    put = *(volatile ULONG *)((PUCHAR)adapter->send_page + 8);
    get = *(volatile ULONG *)((PUCHAR)adapter->send_page + 12);
    if (put >= OSVGPU_RING_BYTES || get >= OSVGPU_RING_BYTES ||
        (put % OSVGPU_RING_ENTRY_BYTES) != 0 || put != get)
        return STATUS_DEVICE_BUSY;
    osvgpu_wddm_record_qword(L"RpcRingIndicesBeforeTrace",
                             (ULONGLONG)put | ((ULONGLONG)get << 32));
    osvgpu_wddm_record_qword(L"RpcRingEntryBeforeTrace",
                             (ULONGLONG)*(volatile ULONG *)
                                 ((PUCHAR)adapter->send_page + put) |
                             ((ULONGLONG)*(volatile ULONG *)
                                 ((PUCHAR)adapter->send_page + put + 4) << 32));
#if OSVGPU_INTERNAL_SAME_BOOT_ADOPT
    /* Adopted rings continue at the host's position. As for every RPC after
     * the first, the message descriptor goes at send-page offset 0. */
    if (adapter->rings_adopted) {
        if (osvgpu_build_retained_next(stores, RTL_NUMBER_OF(stores), &store_count,
                                       put, message_hi, message_lo,
                                       &put_after) != OSVGPU_OK)
            return STATUS_DATA_ERROR;
    } else
#endif
    if (osvgpu_build_send_kick(stores, RTL_NUMBER_OF(stores), &store_count, 1,
                               put, message_hi, message_lo,
                               &put_after) != OSVGPU_OK)
        return STATUS_DATA_ERROR;
    /* Once the message can reach the host, a failed bootstrap must not
     * let another StartDevice overwrite it or accept a late sequence-1
     * reply. Release the latch only after validating and draining the reply. */
    adapter->rpc_poisoned = TRUE;
    adapter->message_published = TRUE;
    for (i = 0; i < store_count; ++i) {
        if (stores[i].where == OSVGPU_STORE_RING) {
            if (stores[i].offset > OSVGPU_RING_BYTES - sizeof(ULONG)) {
                status = STATUS_DATA_ERROR;
                goto failed;
            }
            *(volatile ULONG *)((PUCHAR)adapter->send_page + stores[i].offset) =
                stores[i].value;
            KeMemoryBarrier();
        } else if (stores[i].where == OSVGPU_STORE_BAR0) {
            if (stores[i].offset > adapter->bar0_length - sizeof(ULONG)) {
                status = STATUS_DATA_ERROR;
                goto failed;
            }
            /* The retained-next program stores SEND_PUT itself. */
            if (stores[i].offset == OSVGPU_BAR0_RPC +
                                    OSVGPU_RPC_DOORBELL
#if OSVGPU_INTERNAL_SAME_BOOT_ADOPT
                && !adapter->rings_adopted
#endif
                ) {
                WRITE_REGISTER_ULONG((PULONG)((PUCHAR)adapter->bar0 +
                                     OSVGPU_BAR0_RPC + OSVGPU_RPC_SEND_PUT),
                                     put_after);
                KeMemoryBarrier();
            }
            WRITE_REGISTER_ULONG((PULONG)((PUCHAR)adapter->bar0 + stores[i].offset),
                                 stores[i].value);
        } else {
            status = STATUS_DATA_ERROR;
            goto failed;
        }
    }
    KeMemoryBarrier();
    osvgpu_wddm_record_qword(L"RpcRingIndicesAfterKickTrace",
                             (ULONGLONG)*(volatile ULONG *)
                                 ((PUCHAR)adapter->send_page + 8) |
                             ((ULONGLONG)*(volatile ULONG *)
                                 ((PUCHAR)adapter->send_page + 12) << 32));
    osvgpu_wddm_record_qword(L"RpcRingEntryAfterKickTrace",
                             (ULONGLONG)*(volatile ULONG *)
                                 ((PUCHAR)adapter->send_page + put) |
                             ((ULONGLONG)*(volatile ULONG *)
                                 ((PUCHAR)adapter->send_page + put + 4) << 32));
    osvgpu_wddm_record_qword(L"RpcRingPutAfterKickTrace", put_after);
    UNREFERENCED_PARAMETER(put_after);

    for (i = 0; i < 200; ++i) {
        LARGE_INTEGER delay;

        delay.QuadPart = -100000LL;
        status = KeDelayExecutionThread(KernelMode, FALSE, &delay);
        if (!NT_SUCCESS(status) && status != STATUS_ALERTED)
            goto failed;
        result = *(volatile ULONG *)((PUCHAR)adapter->message_page + 16);
        if (result != OSVGPU_RPC_RESULT_PENDING)
            break;
    }
#if OSVGPU_INTERNAL_SAME_BOOT_ADOPT
    /* Message 1 on adopted rings: 0x40 means the host kept the session. */
    if (adapter->rings_adopted)
        osvgpu_wddm_record_qword(L"RingAdoptGuestInfoTrace", result);
#endif
    if (result == OSVGPU_RPC_RESULT_PENDING) {
        ULONG ring_put = *(volatile ULONG *)((PUCHAR)adapter->send_page + 8);
        ULONG ring_get = *(volatile ULONG *)((PUCHAR)adapter->send_page + 12);
        ULONG send_lo = READ_REGISTER_ULONG((PULONG)((PUCHAR)adapter->bar0 +
                                      OSVGPU_BAR0_RPC + OSVGPU_RPC_SEND_LO));
        ULONG send_hi = READ_REGISTER_ULONG((PULONG)((PUCHAR)adapter->bar0 +
                                      OSVGPU_BAR0_RPC + OSVGPU_RPC_SEND_HI));
        ULONG send_index = READ_REGISTER_ULONG((PULONG)((PUCHAR)adapter->bar0 +
                                      OSVGPU_BAR0_RPC + OSVGPU_RPC_SEND_PUT));
        ULONG get_index = READ_REGISTER_ULONG((PULONG)((PUCHAR)adapter->bar0 +
                                      OSVGPU_BAR0_RPC + OSVGPU_RPC_SEND_GET));
        ULONG recv_lo = READ_REGISTER_ULONG((PULONG)((PUCHAR)adapter->bar0 +
                                      OSVGPU_BAR0_RPC + OSVGPU_RPC_RECV_LO));
        ULONG recv_hi = READ_REGISTER_ULONG((PULONG)((PUCHAR)adapter->bar0 +
                                      OSVGPU_BAR0_RPC + OSVGPU_RPC_RECV_HI));
        PHYSICAL_ADDRESS message_pa = MmGetPhysicalAddress(adapter->message_page);
        ULONG response[4];

        for (i = 0; i < RTL_NUMBER_OF(response); ++i)
            response[i] = *(volatile ULONG *)((PUCHAR)adapter->message_page + i * 4);
        osvgpu_wddm_record_rpc_trace(result, ring_put, ring_get, response);
        osvgpu_wddm_record_qword(L"RpcBarSendTrace",
                                 (ULONGLONG)send_lo | ((ULONGLONG)send_hi << 32));
        osvgpu_wddm_record_qword(L"RpcBarRecvTrace",
                                 (ULONGLONG)recv_lo | ((ULONGLONG)recv_hi << 32));
        osvgpu_wddm_record_qword(L"RpcBarIndexTrace",
                                 (ULONGLONG)send_index |
                                 ((ULONGLONG)get_index << 32));
        osvgpu_wddm_record_qword(L"RpcBarResourceTrace",
                                 (ULONGLONG)adapter->bar0_physical.QuadPart);
        osvgpu_wddm_record_qword(L"RpcPciBarTrace",
                                 (ULONGLONG)adapter->pci_bar0[0] |
                                 ((ULONGLONG)adapter->pci_bar0[1] << 32));
        osvgpu_wddm_record_qword(L"RpcPageSendTrace",
                                 (ULONGLONG)adapter->send_pfn);
        osvgpu_wddm_record_qword(L"RpcPageRecvTrace",
                                 (ULONGLONG)adapter->recv_pfn);
        osvgpu_wddm_record_qword(L"RpcPageMessageTrace",
                                 (ULONGLONG)(message_pa.QuadPart >> PAGE_SHIFT));
        step = OSVGPU_RPC_POISONED_BOOTSTRAP_NO_REPLY;
        status = STATUS_IO_TIMEOUT;
        goto failed;
    }

    for (i = 0; i < RTL_NUMBER_OF(header); ++i)
        header[i] = *(volatile ULONG *)((PUCHAR)adapter->message_page + i * 4);
    if (header[0] != OSVGPU_RPC_VERSION_V03_00 ||
        header[1] != OSVGPU_RPC_SIGNATURE ||
        header[2] != OSVGPU_GUEST_INFO_MESSAGE ||
        header[3] != OSVGPU_FN_SET_GUEST_SYSTEM_INFO ||
        (header[4] != 0 && header[4] != 0x40u) ||
        (header[5] != 0 && header[5] != OSVGPU_RPC_RESULT_PENDING) ||
        header[6] != 1) {
        osvgpu_wddm_record_qword(L"RpcReplyHeader0Trace",
                                 (ULONGLONG)header[0] |
                                 ((ULONGLONG)header[1] << 32));
        osvgpu_wddm_record_qword(L"RpcReplyHeader1Trace",
                                 (ULONGLONG)header[2] |
                                 ((ULONGLONG)header[3] << 32));
        osvgpu_wddm_record_qword(L"RpcReplyHeader2Trace",
                                 (ULONGLONG)header[4] |
                                 ((ULONGLONG)header[5] << 32));
        osvgpu_wddm_record_qword(L"RpcReplyHeader3Trace",
                                 (ULONGLONG)header[6] |
                                 ((ULONGLONG)header[7] << 32));
        osvgpu_wddm_record_qword(L"RpcReplyRingTrace",
                                 (ULONGLONG)*(volatile ULONG
                                     *)((PUCHAR)adapter->send_page + 8) |
                                 ((ULONGLONG)*(volatile ULONG
                                     *)((PUCHAR)adapter->send_page + 12) << 32));
        step = OSVGPU_RPC_POISONED_BOOTSTRAP_REPLY;
        status = STATUS_DEVICE_PROTOCOL_ERROR;
        goto failed;
    }

    step = OSVGPU_RPC_POISONED_BOOTSTRAP_ACK;
    status = osvgpu_wddm_ack_rpc_reply(adapter, put_after);
    if (!NT_SUCCESS(status))
        goto failed;
    adapter->guest_info_complete = TRUE;
    adapter->rpc_poisoned = FALSE;
    return STATUS_SUCCESS;

failed:
    osvgpu_wddm_record_bootstrap_failure(adapter, step);
    return status;
}

typedef struct osvgpu_wddm_rpc_waiter {
    osvgpu_wddm_adapter *adapter;
    LARGE_INTEGER start;
    LARGE_INTEGER frequency;
    ULONG send_put;
} osvgpu_wddm_rpc_waiter;

static uint64_t osvgpu_wddm_rpc_elapsed_us(void *context)
{
    const osvgpu_wddm_rpc_waiter *waiter = context;
    const LARGE_INTEGER now = KeQueryPerformanceCounter(NULL);
    return (uint64_t)(now.QuadPart - waiter->start.QuadPart) * 1000000u /
        (uint64_t)waiter->frequency.QuadPart;
}

static int osvgpu_wddm_rpc_request_consumed(void *context)
{
    const osvgpu_wddm_rpc_waiter *waiter = context;
    const PUCHAR send = (PUCHAR)waiter->adapter->send_page;
    KeMemoryBarrier();
    return *(volatile ULONG *)(send + 8) == *(volatile ULONG *)(send + 12);
}

static int osvgpu_wddm_rpc_reply_ready(void *context)
{
    const osvgpu_wddm_rpc_waiter *waiter = context;
    const osvgpu_wddm_adapter *adapter = waiter->adapter;
    KeMemoryBarrier();
    const ULONG result = *(volatile ULONG *)((PUCHAR)adapter->message_page + 16);
    KeMemoryBarrier();
    return osvgpu_rpc_reply_posted(result, OSVGPU_RPC_RESULT_PENDING,
        *(volatile ULONG *)((PUCHAR)adapter->send_page + 12), waiter->send_put,
        *(volatile ULONG *)((PUCHAR)adapter->recv_page + 8),
        *(volatile ULONG *)((PUCHAR)adapter->recv_page + 12));
}

static void osvgpu_wddm_rpc_stall(void *context, uint32_t microseconds)
{
    UNREFERENCED_PARAMETER(context);
    KeStallExecutionProcessor(microseconds);
}

static void osvgpu_wddm_rpc_sleep(void *context, uint32_t microseconds)
{
    LARGE_INTEGER delay;
    UNREFERENCED_PARAMETER(context);
    delay.QuadPart = -10LL * (LONGLONG)microseconds;
    (void)KeDelayExecutionThread(KernelMode, FALSE, &delay);
}

static const osvgpu_rpc_wait_ops osvgpu_wddm_rpc_consume_ops = {
    osvgpu_wddm_rpc_elapsed_us, osvgpu_wddm_rpc_request_consumed,
    osvgpu_wddm_rpc_stall, osvgpu_wddm_rpc_sleep};
static const osvgpu_rpc_wait_ops osvgpu_wddm_rpc_reply_ops = {
    osvgpu_wddm_rpc_elapsed_us, osvgpu_wddm_rpc_reply_ready,
    osvgpu_wddm_rpc_stall, osvgpu_wddm_rpc_sleep};

/* Why an exchange poisoned the channel (card #159). The record is built under
 * rpc_mutex and kept in the adapter; osvgpu_wddm_write_rpc_failure writes it
 * once the caller is at PASSIVE_LEVEL (card #251). Only the exchange that
 * poisons the channel makes one; later calls return before they get that
 * far. */
#if OSVGPU_INTERNAL_SCREEN_CAPTURE
static void osvgpu_wddm_capture_rpc_note(osvgpu_wddm_adapter *adapter,
    ULONG function, ULONG sequence, ULONG step, const uint32_t *header)
{
    osvgpu_capture_probe_result *result = adapter->capture_result;
    if (!result || adapter->capture_rpc_thread != PsGetCurrentThread() ||
        result->rpc_count >= RTL_NUMBER_OF(result->rpc))
        return;
    const ULONG index = result->rpc_count++;
    result->rpc[index].function = function;
    result->rpc[index].sequence = sequence;
    result->rpc[index].failure_step = step;
    result->rpc[index].sampled = header != NULL;
    if (header)
        RtlCopyMemory(result->rpc[index].header, header, sizeof(result->rpc[index].header));
}
#endif

#if OSVGPU_INTERNAL_SAME_BOOT_ADOPT || !defined(OSVGPU_WDDM_REPLAY) || \
    !defined(osvgpu_wddm_rpc_exchange)
#if OSVGPU_INTERNAL_SAME_BOOT_ADOPT
static BOOLEAN osvgpu_wddm_rpc_admitted(const osvgpu_wddm_adapter *adapter,
                                       BOOLEAN closing_free)
{
    return !adapter->rpc_poisoned && adapter->rpc_closing == closing_free;
}

static NTSTATUS osvgpu_wddm_rpc_exchange_internal(osvgpu_wddm_adapter *adapter,
    ULONG function, ULONG length, ULONG sequence, BOOLEAN closing_free)
#else
static NTSTATUS osvgpu_wddm_rpc_exchange(osvgpu_wddm_adapter *adapter,
                                         ULONG function, ULONG length,
                                         ULONG sequence)
#endif
{
    osvgpu_store stores[5];
    uint32_t message_hi, message_lo, put = 0, get = 0, put_after;
    uint32_t header[8];
#if OSVGPU_INTERNAL_SCREEN_CAPTURE
    BOOLEAN header_sampled = FALSE;
#endif
    size_t count = 0;
    size_t i;
    osvgpu_wddm_rpc_waiter waiter = {0};
    uint64_t waited_us = 0;
    PHYSICAL_ADDRESS physical;
    osvgpu_wddm_rpc_failure failure = {0};
    ULONG step;

    if (adapter == NULL)
        return STATUS_INVALID_PARAMETER;
    ExAcquireFastMutex(&adapter->rpc_mutex);
#if OSVGPU_INTERNAL_SAME_BOOT_ADOPT
    if (!osvgpu_wddm_rpc_admitted(adapter, closing_free)) {
#else
    if (adapter->rpc_poisoned) {
#endif
        ExReleaseFastMutex(&adapter->rpc_mutex);
        return STATUS_DEVICE_PROTOCOL_ERROR;
    }
    /* Stop unmaps the BAR, and a process that a device still holds may be torn
     * down after it. With a length of 0 the store check below would pass. */
    if (adapter->bar0 == NULL) {
        ExReleaseFastMutex(&adapter->rpc_mutex);
        return STATUS_DEVICE_NOT_READY;
    }

    step = OSVGPU_RPC_FAILED_DESCRIPTOR;
    physical = MmGetPhysicalAddress(adapter->message_page);
    if (osvgpu_ring_desc_encode((uint64_t)physical.QuadPart >> 12, 0,
                                &message_hi, &message_lo) != OSVGPU_OK)
        goto fail;

    waiter.adapter = adapter;
    waiter.start = KeQueryPerformanceCounter(&waiter.frequency);
    step = OSVGPU_RPC_FAILED_NOT_CONSUMED;
    if (!osvgpu_rpc_wait(&osvgpu_wddm_rpc_consume_ops, &waiter, NULL))
        goto fail;
    step = OSVGPU_RPC_FAILED_SEND_RING;
    put = *(volatile ULONG *)((PUCHAR)adapter->send_page + 8);
    get = *(volatile ULONG *)((PUCHAR)adapter->send_page + 12);
    if (put >= OSVGPU_RING_BYTES ||
        (put % OSVGPU_RING_ENTRY_BYTES) != 0 || get != put)
        goto fail;

    step = OSVGPU_RPC_FAILED_STORES;
    if (osvgpu_build_retained_next(stores, RTL_NUMBER_OF(stores), &count,
                                   put, message_hi, message_lo,
                                   &put_after) != OSVGPU_OK)
        goto fail;
    KeMemoryBarrier();
    for (i = 0; i < count; ++i) {
        if (stores[i].where == OSVGPU_STORE_RING) {
            if (stores[i].offset > OSVGPU_RING_BYTES - sizeof(ULONG))
                goto fail;
            *(volatile ULONG *)((PUCHAR)adapter->send_page + stores[i].offset) =
                stores[i].value;
            KeMemoryBarrier();
        } else if (stores[i].where == OSVGPU_STORE_BAR0) {
            if (stores[i].offset > adapter->bar0_length - sizeof(ULONG))
                goto fail;
            WRITE_REGISTER_ULONG((PULONG)((PUCHAR)adapter->bar0 + stores[i].offset),
                                 stores[i].value);
        } else {
            goto fail;
        }
    }

    waiter.send_put = put_after;
    waiter.start = KeQueryPerformanceCounter(&waiter.frequency);
    step = OSVGPU_RPC_FAILED_NO_REPLY;
    if (!osvgpu_rpc_wait(&osvgpu_wddm_rpc_reply_ops, &waiter, &waited_us))
        goto fail;
    KeMemoryBarrier();
    ++adapter->rpc_latency_buckets[osvgpu_rpc_latency_bucket(waited_us)];
    if (waited_us > adapter->rpc_latency_max_us)
        adapter->rpc_latency_max_us = (ULONG)waited_us;
    for (i = 0; i < RTL_NUMBER_OF(header); ++i)
        header[i] = *(volatile ULONG *)((PUCHAR)adapter->message_page + i * 4);
#if OSVGPU_INTERNAL_SCREEN_CAPTURE
    header_sampled = TRUE;
#endif
    /* R535 leaves the optional private-result dword at its request sentinel
     * for ordinary RPC replies; only the primary result dword is completed. */
    if (header[0] != OSVGPU_RPC_VERSION_V03_00 ||
        header[1] != OSVGPU_RPC_SIGNATURE || header[2] != length ||
        header[3] != function ||
        (header[5] != 0 && header[5] != OSVGPU_RPC_RESULT_PENDING) ||
        header[6] != sequence) {
        step = OSVGPU_RPC_FAILED_REPLY_HEADER;
        goto fail;
    }
    step = OSVGPU_RPC_FAILED_ACK;
    if (!NT_SUCCESS(osvgpu_wddm_ack_rpc_reply(adapter, put_after)))
        goto fail;
#if OSVGPU_INTERNAL_SCREEN_CAPTURE
    osvgpu_wddm_capture_rpc_note(adapter, function, sequence, 0, header);
#endif
    if (header[4] != 0) {
        ExReleaseFastMutex(&adapter->rpc_mutex);
        return STATUS_UNSUCCESSFUL;
    }
    ExReleaseFastMutex(&adapter->rpc_mutex);
    return STATUS_SUCCESS;

fail:
#if OSVGPU_INTERNAL_SCREEN_CAPTURE
    osvgpu_wddm_capture_rpc_note(adapter, function, sequence, step,
        header_sampled ? header : NULL);
#endif
    adapter->rpc_poisoned = TRUE;
    osvgpu_wddm_fill_rpc_failure(adapter, &failure, step, function, length,
                                 sequence);
    failure.waited_us = (ULONG)waited_us;
    adapter->rpc_failure = failure;
    adapter->rpc_failure_waiting = TRUE;
    ExReleaseFastMutex(&adapter->rpc_mutex);
    osvgpu_wddm_write_rpc_failure(adapter);
    return STATUS_DEVICE_PROTOCOL_ERROR;
}

#endif

/* Poisons the channel for a failure found outside rpc_exchange, and records
 * it. Where the channel is poisoned already, the record of what did that
 * stays. */
#if !defined(OSVGPU_WDDM_REPLAY) || !defined(osvgpu_wddm_poison_rpc)
static void osvgpu_wddm_poison_rpc(osvgpu_wddm_adapter *adapter, ULONG step,
    ULONG function, ULONG length, ULONG sequence)
{
    osvgpu_wddm_rpc_failure failure = {0};

    ExAcquireFastMutex(&adapter->rpc_mutex);
    const BOOLEAN first = !adapter->rpc_poisoned;
    adapter->rpc_poisoned = TRUE;
    if (first) {
        osvgpu_wddm_fill_rpc_failure(adapter, &failure, step, function, length,
                                     sequence);
        adapter->rpc_failure = failure;
        adapter->rpc_failure_waiting = TRUE;
    }
    ExReleaseFastMutex(&adapter->rpc_mutex);
    osvgpu_wddm_write_rpc_failure(adapter);
}
#endif

#if OSVGPU_INTERNAL_SAME_BOOT_ADOPT || OSVGPU_INTERNAL_NV_MGMT_ESCAPES
/* RM's result for the exchange that just returned, from the reply left in the
 * message page; OSVGPU_RPC_RESULT_PENDING if the exchange got no valid reply. */
static ULONG osvgpu_wddm_rm_result(const osvgpu_wddm_adapter *adapter, NTSTATUS status)
{
    if (status != STATUS_SUCCESS && status != STATUS_UNSUCCESSFUL)
        return OSVGPU_RPC_RESULT_PENDING;
    KeMemoryBarrier();
    return *(volatile ULONG *)((PUCHAR)adapter->message_page + 16);
}

#endif

#if OSVGPU_INTERNAL_SAME_BOOT_ADOPT
#if !defined(OSVGPU_WDDM_REPLAY) || !defined(osvgpu_wddm_rpc_exchange)
static NTSTATUS osvgpu_wddm_rpc_exchange(osvgpu_wddm_adapter *adapter,
                                         ULONG function, ULONG length,
                                         ULONG sequence)
{
    return osvgpu_wddm_rpc_exchange_internal(adapter, function, length, sequence, FALSE);
}
#endif

/* Free the root client 0xc1d00001 and with it the device, subdevice,
 * channels, memory and VA spaces below it. The 535 guest RM frees a client
 * with parent NV01_NULL_OBJECT; NvRmFree callers pass the client itself. Try
 * the first and, if RM refuses it, the second. *results gets each form's RM
 * result (low: parent 0, high: parent = client; PENDING = no reply or not
 * sent). Returns STATUS_SUCCESS once freed, STATUS_UNSUCCESSFUL if RM refused
 * both, or the exchange's transport failure, which poisons the channel. */
static NTSTATUS osvgpu_wddm_free_root_client(osvgpu_wddm_adapter *adapter,
                                             ULONGLONG *results, BOOLEAN closing_free)
{
    static const ULONG parents[2] = {0, OSVGPU_ROOT_CLIENT};
    NTSTATUS status = STATUS_DEVICE_PROTOCOL_ERROR;
    ULONG i;

    *results = ~0ull;
    for (i = 0; i < RTL_NUMBER_OF(parents); ++i) {
        if (adapter->rpc_poisoned || adapter->message_page == NULL)
            return STATUS_DEVICE_PROTOCOL_ERROR;
        const ULONG sequence = osvgpu_wddm_next_rpc_sequence(adapter);
        if (osvgpu_encode_free_client(adapter->message_page, PAGE_SIZE,
                OSVGPU_ROOT_CLIENT, parents[i], sequence) != OSVGPU_OK)
            return STATUS_DATA_ERROR;
        KeMemoryBarrier();
        status = osvgpu_wddm_rpc_exchange_internal(adapter, OSVGPU_FN_FREE,
                                          OSVGPU_FREE_MESSAGE, sequence, closing_free);
        const ULONGLONG result = osvgpu_wddm_rm_result(adapter, status);
        *results = i == 0 ? (*results & ~0xffffffffull) | result
                          : (*results & 0xffffffffull) | (result << 32);
        if (status != STATUS_UNSUCCESSFUL)
            break;
    }
    return status;
}

#endif /* OSVGPU_INTERNAL_SAME_BOOT_ADOPT */

static NTSTATUS osvgpu_wddm_alloc_root_client(osvgpu_wddm_adapter *adapter,
    const osvgpu_alloc_root *root, ULONG sequence)
{
    if (osvgpu_encode_alloc_root(adapter->message_page, PAGE_SIZE, root, sequence) !=
        OSVGPU_OK)
        return STATUS_DATA_ERROR;
    KeMemoryBarrier();
    return osvgpu_wddm_rpc_exchange(adapter, OSVGPU_FN_ALLOC_ROOT,
                                    OSVGPU_ALLOC_ROOT_MESSAGE, sequence);
}

static const osvgpu_alloc_root osvgpu_wddm_adapter_root = {
    .h_client = OSVGPU_ROOT_CLIENT, .process_id = 4, .process_name = "osvgpu",
};

#if OSVGPU_INTERNAL_SAME_BOOT_ADOPT
/* Arm C on adopted rings: the host still has the previous instance's session.
 * Free its root client unless StopDevice did, then allocate the root again.
 * If ALLOC_ROOT is refused although StopDevice reported the free, free here
 * once and retry. A refused free still sends ALLOC_ROOT, whose result shows
 * what the host kept. The rest of the startup then runs as on a cold start. */
static NTSTATUS osvgpu_wddm_resume_session(osvgpu_wddm_adapter *adapter)
{
    ULONGLONG freed = ~0ull;
    ULONG path = OSVGPU_RESUME_DIRECT;
    ULONG root_result = OSVGPU_RPC_RESULT_PENDING;
    NTSTATUS free_status = STATUS_SUCCESS, status;

    if (adapter->adopt_session_state != 0) {
        path = OSVGPU_RESUME_FREED_AT_START;
        free_status = osvgpu_wddm_free_root_client(adapter, &freed, FALSE);
    }
    status = free_status;
    if (!adapter->rpc_poisoned) {
        status = osvgpu_wddm_alloc_root_client(adapter, &osvgpu_wddm_adapter_root, 2);
        root_result = osvgpu_wddm_rm_result(adapter, status);
        if (status == STATUS_UNSUCCESSFUL && path == OSVGPU_RESUME_DIRECT) {
            path = OSVGPU_RESUME_RETRIED;
            free_status = osvgpu_wddm_free_root_client(adapter, &freed, FALSE);
            status = free_status;
            root_result = OSVGPU_RPC_RESULT_PENDING;
            if (!adapter->rpc_poisoned) {
                status = osvgpu_wddm_alloc_root_client(adapter, &osvgpu_wddm_adapter_root, 2);
                root_result = osvgpu_wddm_rm_result(adapter, status);
            }
        }
    }
    osvgpu_wddm_record_qword(L"SessionFreeStartTrace", freed);
    osvgpu_wddm_record_qword(L"SessionFreeStartStatusTrace", (ULONG)free_status);
    osvgpu_wddm_record_qword(L"SessionResumeTrace",
                             ((ULONGLONG)path << 32) | root_result);
    osvgpu_wddm_record_qword(L"SessionResumeStatusTrace", (ULONG)status);
    return status;
}
#endif

/* Card #601: StartDevice reads the host's GR geometry in GPU-MMU builds
 * only. The host replay sets this alone: the fake WDK cannot build the
 * GPU-MMU miniport. */
#ifndef OSVGPU_WDDM_NVUMD_GEOMETRY
#define OSVGPU_WDDM_NVUMD_GEOMETRY OSVGPU_INTERNAL_GPUMMU
#endif
#if OSVGPU_WDDM_NVUMD_GEOMETRY
/* Card #601: the GR geometry NVIDIA's libraries need, from the host's
 * consolidated GR static info (function 156, nvumd_geometry.h): three
 * read-only windows, at 0x0 (0x50 bytes), 0xd40 (0xb44) and 0x6fc8 (0x68).
 * A refusal or a blob that fails the checks leaves the adapter without
 * geometry; NVIDIA's record and GR controls are then refused. Only a
 * poisoned transport (no reply, or a reply that does not match) fails
 * Start. GPU-MMU builds only: NVIDIA's allocations and submits need the
 * GPU-MMU path, so a default build makes no fn 156 call, has no geometry
 * and refuses the record and GR controls. NvUmdGeometryTrace: the last
 * NTSTATUS in the high half, the parse check (0 = accepted) in the low
 * half.
 *
 * QAI and the NVIDIA escapes read the geometry without a lock. Valid is
 * cleared before the geometry is rewritten and set only after it is
 * complete (x64 store order), so a concurrent reader on a restarted
 * adapter sees either no geometry or a complete one. */
static NTSTATUS osvgpu_wddm_read_gr_geometry(osvgpu_wddm_adapter *adapter)
{
    static const ULONG offsets[3] = {
        OSVGPU_GR_STATIC_INFO_OFFSET, OSVGPU_GR_STATIC_SM_ORDER_OFFSET,
        OSVGPU_GR_STATIC_FS_MASKS_OFFSET,
    };
    static const ULONG sizes[3] = {
        OSVGPU_GR_STATIC_INFO_BYTES, OSVGPU_GR_STATIC_SM_ORDER_BYTES,
        OSVGPU_GR_STATIC_FS_MASKS_BYTES,
    };
    const ULONG total = sizes[0] + sizes[1] + sizes[2];
    NTSTATUS status = STATUS_SUCCESS;
    ULONG check = 0xff, at = 0;
    UCHAR *blob;

    adapter->nvumd_geometry_valid = FALSE;
    RtlZeroMemory(&adapter->nvumd_geometry, sizeof(adapter->nvumd_geometry));
    blob = ExAllocatePool2(POOL_FLAG_PAGED, total, OSVGPU_WDDM_TAG);
    if (blob == NULL) {
        osvgpu_wddm_record_qword(L"NvUmdGeometryTrace",
            (ULONGLONG)(ULONG)STATUS_INSUFFICIENT_RESOURCES << 32 | check);
        return STATUS_SUCCESS;
    }
    for (ULONG i = 0; i < RTL_NUMBER_OF(offsets); ++i) {
        const ULONG sequence = 0x80601100u + i;
        if (osvgpu_encode_static_window(adapter->message_page, PAGE_SIZE,
                OSVGPU_FN_GET_CONSOLIDATED_GR_STATIC_INFO, offsets[i], sizes[i],
                sequence) != OSVGPU_OK) {
            status = STATUS_DATA_ERROR;
            break;
        }
        KeMemoryBarrier();
        status = osvgpu_wddm_rpc_exchange(adapter,
            OSVGPU_FN_GET_CONSOLIDATED_GR_STATIC_INFO,
            OSVGPU_STATIC_WINDOW_MESSAGE(sizes[i]), sequence);
        if (!NT_SUCCESS(status))
            break;
        RtlCopyMemory(blob + at,
            (PUCHAR)adapter->message_page + OSVGPU_RPC_HEADER_BYTES + 8, sizes[i]);
        at += sizes[i];
    }
    if (NT_SUCCESS(status)) {
        check = (ULONG)osvgpu_nvumd_geometry_parse(&adapter->nvumd_geometry,
            blob, sizes[0], blob + sizes[0], sizes[1],
            blob + sizes[0] + sizes[1], sizes[2]);
        adapter->nvumd_geometry_valid = check == 0;
    }
    osvgpu_wddm_record_qword(L"NvUmdGeometryTrace",
                             (ULONGLONG)(ULONG)status << 32 | check);
    ExFreePoolWithTag(blob, OSVGPU_WDDM_TAG);
    return adapter->rpc_poisoned ? status : STATUS_SUCCESS;
}
#endif

static NTSTATUS osvgpu_wddm_setup_objects(osvgpu_wddm_adapter *adapter)
{
    osvgpu_share_device device = {0};
    osvgpu_subdevice subdevice = {0};
    NTSTATUS status;

    if (adapter->rpc_poisoned)
        return STATUS_DEVICE_PROTOCOL_ERROR;
#if OSVGPU_INTERNAL_SAME_BOOT_ADOPT
    if (adapter->object_stage == 0 && adapter->rings_adopted) {
        status = osvgpu_wddm_resume_session(adapter);
        if (!NT_SUCCESS(status))
            return status;
        adapter->object_stage = 1;
    }
#endif
    if (adapter->object_stage == 0) {
        status = osvgpu_wddm_alloc_root_client(adapter, &osvgpu_wddm_adapter_root, 2);
        if (!NT_SUCCESS(status))
            return status;
        adapter->object_stage = 1;
    }
    if (adapter->object_stage == 1) {
        device.h_client = 0xc1d00001u;
        device.h_device = 0xc1d10001u;
        device.h_class = OSVGPU_NV01_DEVICE_0;
        if (osvgpu_encode_share_device(adapter->message_page, PAGE_SIZE,
                                       &device, 3) != OSVGPU_OK)
            return STATUS_DATA_ERROR;
        KeMemoryBarrier();
        status = osvgpu_wddm_rpc_exchange(adapter,
                                          OSVGPU_FN_ALLOC_SHARE_DEVICE,
                                          OSVGPU_SHARE_DEVICE_MESSAGE, 3);
        if (!NT_SUCCESS(status))
            return status;
        adapter->object_stage = 2;
    }
    if (adapter->object_stage == 2) {
        subdevice.subdevice_id = 0;
        subdevice.h_client = 0xc1d00001u;
        subdevice.h_device = 0xc1d10001u;
        subdevice.h_subdevice = 0xc1d20001u;
        subdevice.h_class = OSVGPU_NV20_SUBDEVICE_0;
        if (osvgpu_encode_subdevice(adapter->message_page, PAGE_SIZE,
                                    &subdevice, 4) != OSVGPU_OK)
            return STATUS_DATA_ERROR;
        KeMemoryBarrier();
        status = osvgpu_wddm_rpc_exchange(adapter,
                                          OSVGPU_FN_ALLOC_SUBDEVICE,
                                          OSVGPU_SUBDEVICE_MESSAGE, 4);
        if (!NT_SUCCESS(status))
            return status;
        adapter->object_stage = 3;
    }
    if (adapter->object_stage == 3) {
        if (osvgpu_encode_static_info(adapter->message_page, PAGE_SIZE, 5) !=
            OSVGPU_OK)
            return STATUS_DATA_ERROR;
        KeMemoryBarrier();
        status = osvgpu_wddm_rpc_exchange(adapter,
                                          OSVGPU_FN_GET_STATIC_INFO,
                                          OSVGPU_STATIC_INFO_MESSAGE, 5);
        if (!NT_SUCCESS(status))
            return status;
#if OSVGPU_WDDM_NVUMD_GEOMETRY
        status = osvgpu_wddm_read_gr_geometry(adapter);
        if (!NT_SUCCESS(status))
            return status;
#endif
#if OSVGPU_DIAGNOSTIC_FN51_FRAMEBUFFER
        /* The exchange validated the reply and drained its receive entry.
         * StartDevice is exclusive until the message page is reused. */
        {
            struct {
                ULONG version;
                ULONG start_attempt;
                ULONGLONG time_100ns;
                UCHAR header[OSVGPU_RPC_HEADER_BYTES];
                UCHAR fields[16];
                UCHAR region_count[4];
                UCHAR reserved[4];
                UCHAR region_rows[16 * 0x30];
            } capture = {0};
            _Static_assert(sizeof(capture) == 840, "Fn51 capture layout");
            _Static_assert(OSVGPU_RPC_HEADER_BYTES + 0x910u + sizeof(capture.region_rows)
                          <= OSVGPU_STATIC_INFO_MESSAGE, "Fn51 capture bounds");
            LARGE_INTEGER now;
            const UCHAR *reply = adapter->message_page;

            KeQuerySystemTimePrecise(&now);
            capture.version = 2;
            capture.start_attempt = (ULONG)InterlockedCompareExchange(
                &osvgpu_wddm_start_attempt_id, 0, 0);
            capture.time_100ns = (ULONGLONG)now.QuadPart;
            RtlCopyMemory(capture.header, reply, sizeof(capture.header));
            /* Two opaque, framebuffer-derived fields, not an allocation receipt. */
            RtlCopyMemory(capture.fields, reply + OSVGPU_RPC_HEADER_BYTES + 0x8e8u,
                          sizeof(capture.fields));
            /* Retain raw rows. The count and heap ownership are unqualified. */
            RtlCopyMemory(capture.region_count, reply + OSVGPU_RPC_HEADER_BYTES + 0x908u,
                          sizeof(capture.region_count));
            RtlCopyMemory(capture.region_rows, reply + OSVGPU_RPC_HEADER_BYTES + 0x910u,
                          sizeof(capture.region_rows));
            osvgpu_wddm_record_binary(L"Fn51FramebufferReplyTrace", &capture,
                                      sizeof(capture));
        }
#endif
#if OSVGPU_DIAGNOSTIC_FN80_PROFILE && !OSVGPU_DIAGNOSTIC_FN51_FRAMEBUFFER
#error Fn80 profile diagnostic requires the same-attempt Fn51 capture
#endif
#if OSVGPU_DIAGNOSTIC_FN80_PROFILE
        /* Read-only profile query, after Fn51 has been captured and acknowledged.
         * A host rejection is diagnostic; a poisoned transport still blocks Start. */
        {
            struct {
                ULONG version;
                ULONG start_attempt;
                ULONGLONG time_100ns;
                ULONG exchange_status;
                ULONG transport_poisoned;
                UCHAR header[OSVGPU_RPC_HEADER_BYTES];
                UCHAR payload[8 + OSVGPU_FB_PROFILE_BYTES];
            } capture = {0};
            LARGE_INTEGER now;
            const ULONG sequence = 0x80000005u;

            capture.version = 1;
            capture.start_attempt = (ULONG)InterlockedCompareExchange(
                &osvgpu_wddm_start_attempt_id, 0, 0);
            if (osvgpu_encode_fb_profile_query(adapter->message_page, PAGE_SIZE,
                                               sequence) != OSVGPU_OK)
                return STATUS_DATA_ERROR;
            KeMemoryBarrier();
            status = osvgpu_wddm_rpc_exchange(adapter,
                OSVGPU_FN_GET_CONSOLIDATED_STATIC_INFO,
                OSVGPU_FB_PROFILE_MESSAGE, sequence);
            KeQuerySystemTimePrecise(&now);
            capture.time_100ns = (ULONGLONG)now.QuadPart;
            capture.exchange_status = (ULONG)status;
            capture.transport_poisoned = adapter->rpc_poisoned != FALSE;
            if (NT_SUCCESS(status)) {
                /* rpc_exchange matched version, signature, length, function,
                 * sequence and result before acknowledging the reply. */
                RtlCopyMemory(capture.header, adapter->message_page,
                              sizeof(capture.header));
                RtlCopyMemory(capture.payload,
                              (PUCHAR)adapter->message_page + OSVGPU_RPC_HEADER_BYTES,
                              sizeof(capture.payload));
            }
            osvgpu_wddm_record_binary(L"Fn80FramebufferProfileReplyTrace",
                                      &capture, sizeof(capture));
            if (adapter->rpc_poisoned)
                return status;
        }
#endif
        adapter->object_stage = 4;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS osvgpu_wddm_setup_system_memory(osvgpu_wddm_adapter *adapter)
{
    osvgpu_alloc_memory memory = {0};
    osvgpu_alloc_ctx_dma context = {0};
    PHYSICAL_ADDRESS physical;
    NTSTATUS status;

    if (adapter->rpc_poisoned)
        return STATUS_DEVICE_PROTOCOL_ERROR;
    if (adapter->memory_stage == 0) {
        if (adapter->system_memory_page == NULL) {
            adapter->system_memory_page = osvgpu_wddm_alloc_page();
            if (adapter->system_memory_page == NULL)
                return STATUS_INSUFFICIENT_RESOURCES;
            RtlZeroMemory(adapter->system_memory_page, PAGE_SIZE);
            ((ULONG *)adapter->system_memory_page)[0] = 0x53564750u;
            ((ULONG *)adapter->system_memory_page)[1] = 0x20261114u;
            ((ULONG *)adapter->system_memory_page)[2] = 0xa5c39e71u;
            ((ULONG *)adapter->system_memory_page)[3] = 0x0f1e2d3cu;
        }
        physical = MmGetPhysicalAddress(adapter->system_memory_page);
        memory.h_client = 0xc1d00001u;
        memory.h_device = 0xc1d10001u;
        memory.h_memory = OSVGPU_SYSTEM_H_MEMORY;
        memory.h_class = OSVGPU_NV01_MEMORY_SYSTEM;
        memory.length = OSVGPU_PAGE_BYTES;
        memory.page_count = 1;
        memory.page_pfn = (uint64_t)physical.QuadPart >> 12;
        if (osvgpu_encode_alloc_memory(adapter->message_page, PAGE_SIZE,
                                       &memory, 6) != OSVGPU_OK)
            return STATUS_DATA_ERROR;
        KeMemoryBarrier();
        status = osvgpu_wddm_rpc_exchange(adapter, OSVGPU_FN_ALLOC_MEMORY,
                                          OSVGPU_ALLOC_MEMORY_MESSAGE, 6);
        if (!NT_SUCCESS(status))
            return status;
        adapter->memory_stage = 1;
    }
    if (adapter->memory_stage == 1) {
        context.h_client = 0xc1d00001u;
        context.h_ctx = OSVGPU_NOTIFIER_H_CTX;
        context.h_class = OSVGPU_NV01_CONTEXT_DMA;
        context.flags = OSVGPU_CTX_DMA_FLAGS;
        context.h_memory = OSVGPU_SYSTEM_H_MEMORY;
        context.offset = 0;
        context.limit = OSVGPU_CTX_DMA_LIMIT;
        if (osvgpu_encode_alloc_ctx_dma(adapter->message_page, PAGE_SIZE,
                                        &context, 7) != OSVGPU_OK)
            return STATUS_DATA_ERROR;
        KeMemoryBarrier();
        status = osvgpu_wddm_rpc_exchange(adapter, OSVGPU_FN_ALLOC_CTX_DMA,
                                          OSVGPU_CTX_DMA_MESSAGE, 7);
        if (!NT_SUCCESS(status))
            return status;
        adapter->memory_stage = 2;
    }
    if (adapter->memory_stage == 2) {
        osvgpu_alloc_vas vas = {0};
        vas.h_client = 0xc1d00001u;
        vas.h_parent = 0xc1d10001u;
        vas.h_object = OSVGPU_VAS_H_OBJECT;
        vas.h_class = OSVGPU_FERMI_VASPACE_A;
        if (osvgpu_encode_alloc_vas(adapter->message_page, PAGE_SIZE,
                                    &vas, 8) != OSVGPU_OK)
            return STATUS_DATA_ERROR;
        KeMemoryBarrier();
        status = osvgpu_wddm_rpc_exchange(adapter, OSVGPU_FN_ALLOC_OBJECT,
                                          OSVGPU_ALLOC_OBJECT_MESSAGE, 8);
        if (!NT_SUCCESS(status))
            return status;
        adapter->memory_stage = 3;
    }
    if (adapter->memory_stage == 3) {
        osvgpu_alloc_virtmem virtual_memory = {0};
        virtual_memory.h_client = 0xc1d00001u;
        virtual_memory.h_device = 0xc1d10001u;
        virtual_memory.h_vaspace = OSVGPU_VAS_H_OBJECT;
        virtual_memory.h_memory = OSVGPU_VIRT_H_MEMORY;
        virtual_memory.flags = OSVGPU_VIRT_FLAGS;
        virtual_memory.attr = OSVGPU_VIRT_ATTR;
        virtual_memory.size = OSVGPU_VIRT_SIZE;
        if (osvgpu_encode_alloc_virtmem(adapter->message_page, PAGE_SIZE,
                                        &virtual_memory, 9) != OSVGPU_OK)
            return STATUS_DATA_ERROR;
        KeMemoryBarrier();
        status = osvgpu_wddm_rpc_exchange(adapter, OSVGPU_FN_ALLOC_VIRTMEM,
                                          OSVGPU_VIRTMEM_MESSAGE, 9);
        if (!NT_SUCCESS(status))
            return status;
        adapter->system_gpu_va = *(volatile uint64_t *)
            ((PUCHAR)adapter->message_page + OSVGPU_RPC_HEADER_BYTES + 0x40);
        if (adapter->system_gpu_va != OSVGPU_MAP_DMA_GPU_OFFSET)
            return STATUS_DEVICE_PROTOCOL_ERROR;
        adapter->memory_stage = 4;
    }
    if (adapter->memory_stage == 4) {
        osvgpu_map_dma map = {0};
        map.h_client = 0xc1d00001u;
        map.h_device = 0xc1d10001u;
        map.h_dma = OSVGPU_VIRT_H_MEMORY;
        map.h_memory = OSVGPU_SYSTEM_H_MEMORY;
        map.offset = 0;
        map.length = OSVGPU_MAP_DMA_LENGTH;
        map.flags = OSVGPU_MAP_DMA_FLAGS;
        map.dma_offset = adapter->system_gpu_va;
        if (osvgpu_encode_map_dma(adapter->message_page, PAGE_SIZE,
                                  &map, 10) != OSVGPU_OK)
            return STATUS_DATA_ERROR;
        KeMemoryBarrier();
        status = osvgpu_wddm_rpc_exchange(adapter, OSVGPU_FN_MAP_MEMORY_DMA,
                                          OSVGPU_MAP_DMA_MESSAGE, 10);
        if (!NT_SUCCESS(status))
            return status;
        adapter->memory_stage = 5;
    }
    if (adapter->memory_stage == 5) {
        osvgpu_alloc_memory memory = {0};
        PHYSICAL_ADDRESS physical;
        if (adapter->destination_page == NULL) {
            adapter->destination_page = osvgpu_wddm_alloc_page();
            if (adapter->destination_page == NULL)
                return STATUS_INSUFFICIENT_RESOURCES;
            RtlZeroMemory(adapter->destination_page, PAGE_SIZE);
        }
        physical = MmGetPhysicalAddress(adapter->destination_page);
        osvgpu_wddm_record_qword(L"GpuCopyDestinationPfnTrace",
                                 (ULONGLONG)physical.QuadPart >> PAGE_SHIFT);
        memory.h_client = 0xc1d00001u;
        memory.h_device = 0xc1d10001u;
        memory.h_memory = OSVGPU_CE_DST_H_MEMORY;
        memory.h_class = OSVGPU_NV01_MEMORY_SYSTEM;
        memory.length = OSVGPU_PAGE_BYTES;
        memory.page_count = 1;
        memory.page_pfn = (uint64_t)physical.QuadPart >> 12;
        if (osvgpu_encode_alloc_memory(adapter->message_page, PAGE_SIZE,
                                       &memory, 11) != OSVGPU_OK)
            return STATUS_DATA_ERROR;
        KeMemoryBarrier();
        status = osvgpu_wddm_rpc_exchange(adapter, OSVGPU_FN_ALLOC_MEMORY,
                                          OSVGPU_ALLOC_MEMORY_MESSAGE, 11);
        if (!NT_SUCCESS(status))
            return status;
        adapter->memory_stage = 6;
    }
    if (adapter->memory_stage == 6) {
        osvgpu_alloc_virtmem virtual_memory = {0};
        virtual_memory.h_client = 0xc1d00001u;
        virtual_memory.h_device = 0xc1d10001u;
        virtual_memory.h_vaspace = OSVGPU_VAS_H_OBJECT;
        virtual_memory.h_memory = OSVGPU_CE_DST_VIRT_H_MEMORY;
        virtual_memory.flags = OSVGPU_VIRT_FLAGS;
        virtual_memory.attr = OSVGPU_VIRT_ATTR;
        virtual_memory.size = OSVGPU_VIRT_SIZE;
        if (osvgpu_encode_alloc_virtmem(adapter->message_page, PAGE_SIZE,
                                        &virtual_memory, 12) != OSVGPU_OK)
            return STATUS_DATA_ERROR;
        KeMemoryBarrier();
        status = osvgpu_wddm_rpc_exchange(adapter, OSVGPU_FN_ALLOC_VIRTMEM,
                                          OSVGPU_VIRTMEM_MESSAGE, 12);
        if (!NT_SUCCESS(status))
            return status;
        adapter->destination_gpu_va = *(volatile uint64_t *)
            ((PUCHAR)adapter->message_page + OSVGPU_RPC_HEADER_BYTES + 0x40);
        osvgpu_wddm_record_qword(L"GpuCopyDestinationVaTrace",
                                 adapter->destination_gpu_va);
        if (adapter->destination_gpu_va == 0 ||
            (adapter->destination_gpu_va & (PAGE_SIZE - 1)) != 0)
            return STATUS_DEVICE_PROTOCOL_ERROR;
        adapter->memory_stage = 7;
    }
    if (adapter->memory_stage == 7) {
        osvgpu_map_dma map = {0};
        map.h_client = 0xc1d00001u;
        map.h_device = 0xc1d10001u;
        map.h_dma = OSVGPU_CE_DST_VIRT_H_MEMORY;
        map.h_memory = OSVGPU_CE_DST_H_MEMORY;
        map.offset = 0;
        map.length = OSVGPU_MAP_DMA_LENGTH;
        map.flags = OSVGPU_MAP_DMA_FLAGS;
        map.dma_offset = adapter->destination_gpu_va;
        if (osvgpu_encode_map_dma(adapter->message_page, PAGE_SIZE,
                                  &map, 13) != OSVGPU_OK)
            return STATUS_DATA_ERROR;
        KeMemoryBarrier();
        status = osvgpu_wddm_rpc_exchange(adapter, OSVGPU_FN_MAP_MEMORY_DMA,
                                          OSVGPU_MAP_DMA_MESSAGE, 13);
        if (!NT_SUCCESS(status))
            return status;
        adapter->memory_stage = 8;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS osvgpu_wddm_alloc_system_page(osvgpu_wddm_adapter *adapter,
                                              PVOID *page, ULONG handle,
                                              ULONG sequence)
{
    osvgpu_alloc_memory memory = {0};
    PHYSICAL_ADDRESS physical;
    NTSTATUS status;

    if (*page == NULL) {
        *page = osvgpu_wddm_alloc_page();
        if (*page == NULL)
            return STATUS_INSUFFICIENT_RESOURCES;
        RtlZeroMemory(*page, PAGE_SIZE);
    }
    physical = MmGetPhysicalAddress(*page);
    memory.h_client = 0xc1d00001u;
    memory.h_device = 0xc1d10001u;
    memory.h_memory = handle;
    memory.h_class = OSVGPU_NV01_MEMORY_SYSTEM;
    memory.length = OSVGPU_PAGE_BYTES;
    memory.page_count = 1;
    memory.page_pfn = (uint64_t)physical.QuadPart >> 12;
    if (osvgpu_encode_alloc_memory(adapter->message_page, PAGE_SIZE,
                                   &memory, sequence) != OSVGPU_OK)
        return STATUS_DATA_ERROR;
    KeMemoryBarrier();
    status = osvgpu_wddm_rpc_exchange(adapter, OSVGPU_FN_ALLOC_MEMORY,
                                      OSVGPU_ALLOC_MEMORY_MESSAGE, sequence);
    return status;
}

static NTSTATUS osvgpu_wddm_map_system_page(osvgpu_wddm_adapter *adapter,
                                            ULONG memory_handle,
                                            ULONG virtual_handle,
                                            uint64_t gpu_va,
                                            ULONG alloc_sequence,
                                            ULONG map_sequence)
{
    osvgpu_alloc_virtmem virtual_memory = {0};
    osvgpu_map_dma map = {0};
    uint64_t returned_va;
    NTSTATUS status;

    virtual_memory.h_client = 0xc1d00001u;
    virtual_memory.h_device = 0xc1d10001u;
    virtual_memory.h_vaspace = OSVGPU_VAS_H_OBJECT;
    virtual_memory.h_memory = virtual_handle;
    virtual_memory.flags = OSVGPU_VIRT_FLAGS;
    virtual_memory.attr = OSVGPU_VIRT_ATTR;
    virtual_memory.size = OSVGPU_VIRT_SIZE;
    if (osvgpu_encode_alloc_virtmem(adapter->message_page, PAGE_SIZE,
                                    &virtual_memory, alloc_sequence) != OSVGPU_OK)
        return STATUS_DATA_ERROR;
    KeMemoryBarrier();
    status = osvgpu_wddm_rpc_exchange(adapter, OSVGPU_FN_ALLOC_VIRTMEM,
                                      OSVGPU_VIRTMEM_MESSAGE, alloc_sequence);
    if (!NT_SUCCESS(status))
        return status;
    returned_va = *(volatile uint64_t *)
        ((PUCHAR)adapter->message_page + OSVGPU_RPC_HEADER_BYTES + 0x40);
    if (returned_va != gpu_va)
        return STATUS_DEVICE_PROTOCOL_ERROR;

    map.h_client = 0xc1d00001u;
    map.h_device = 0xc1d10001u;
    map.h_dma = virtual_handle;
    map.h_memory = memory_handle;
    map.offset = 0;
    map.length = OSVGPU_MAP_DMA_LENGTH;
    map.flags = OSVGPU_MAP_DMA_FLAGS;
    map.dma_offset = gpu_va;
    if (osvgpu_encode_map_dma(adapter->message_page, PAGE_SIZE,
                              &map, map_sequence) != OSVGPU_OK)
        return STATUS_DATA_ERROR;
    KeMemoryBarrier();
    return osvgpu_wddm_rpc_exchange(adapter, OSVGPU_FN_MAP_MEMORY_DMA,
                                    OSVGPU_MAP_DMA_MESSAGE, map_sequence);
}

/* Reserve and map one host-selected GPU VA page. Unlike the COPY0 bring-up
 * pages, graphics addresses must not be assumed from their allocation order. */
static NTSTATUS osvgpu_wddm_map_dynamic_system_page(
    osvgpu_wddm_adapter *adapter, ULONG memory_handle, ULONG virtual_handle,
    ULONGLONG *gpu_va)
{
    osvgpu_alloc_virtmem virtual_memory = {0};
    osvgpu_map_dma map = {0};
    ULONG sequence;
    NTSTATUS status;

    virtual_memory.h_client = 0xc1d00001u;
    virtual_memory.h_device = 0xc1d10001u;
    virtual_memory.h_vaspace = OSVGPU_VAS_H_OBJECT;
    virtual_memory.h_memory = virtual_handle;
    virtual_memory.flags = OSVGPU_VIRT_FLAGS;
    virtual_memory.attr = OSVGPU_VIRT_ATTR;
    virtual_memory.size = PAGE_SIZE;
    sequence = osvgpu_wddm_next_rpc_sequence(adapter);
    if (osvgpu_encode_alloc_virtmem(adapter->message_page, PAGE_SIZE,
            &virtual_memory, sequence) != OSVGPU_OK)
        return STATUS_DATA_ERROR;
    KeMemoryBarrier();
    status = osvgpu_wddm_rpc_exchange(adapter, OSVGPU_FN_ALLOC_VIRTMEM,
        OSVGPU_VIRTMEM_MESSAGE, sequence);
    if (!NT_SUCCESS(status))
        return status;
    *gpu_va = *(volatile ULONGLONG *)((PUCHAR)adapter->message_page +
        OSVGPU_RPC_HEADER_BYTES + 0x40);
    if (*gpu_va == 0 || (*gpu_va & (PAGE_SIZE - 1u)) != 0 ||
        *gpu_va > MAXULONGLONG - PAGE_SIZE) {
        /* The virtual handle already exists; never allocate it again. */
        osvgpu_wddm_poison_rpc(adapter, OSVGPU_RPC_POISONED_MAP_ADDRESS,
            OSVGPU_FN_ALLOC_VIRTMEM, OSVGPU_VIRTMEM_MESSAGE, sequence);
        return STATUS_DEVICE_PROTOCOL_ERROR;
    }

    map.h_client = 0xc1d00001u;
    map.h_device = 0xc1d10001u;
    map.h_dma = virtual_handle;
    map.h_memory = memory_handle;
    map.length = PAGE_SIZE;
    map.flags = OSVGPU_MAP_DMA_FLAGS;
    map.dma_offset = *gpu_va;
    sequence = osvgpu_wddm_next_rpc_sequence(adapter);
    if (osvgpu_encode_map_dma_page(adapter->message_page, PAGE_SIZE,
            &map, sequence) != OSVGPU_OK) {
        osvgpu_wddm_poison_rpc(adapter, OSVGPU_RPC_POISONED_MAP_ENCODE,
            OSVGPU_FN_MAP_MEMORY_DMA, OSVGPU_MAP_DMA_MESSAGE, sequence);
        return STATUS_DATA_ERROR;
    }
    KeMemoryBarrier();
    status = osvgpu_wddm_rpc_exchange(adapter, OSVGPU_FN_MAP_MEMORY_DMA,
        OSVGPU_MAP_DMA_MESSAGE, sequence);
    /* Acknowledged allocation cannot be retried after a failed map. */
    if (!NT_SUCCESS(status))
        osvgpu_wddm_poison_rpc(adapter, OSVGPU_RPC_POISONED_MAP_FAILED,
            OSVGPU_FN_MAP_MEMORY_DMA, OSVGPU_MAP_DMA_MESSAGE, sequence);
    return status;
}

typedef int (*osvgpu_wddm_token_encoder)(uint8_t *, size_t,
    const osvgpu_work_token *, uint32_t);

/* A scheduled channel can briefly have no usable token (cards #159 and
 * #581). Retry successful exchanges at PASSIVE_LEVEL only. Runtime callers
 * holding the escape fast mutex keep the single-query behavior. */
static NTSTATUS osvgpu_wddm_query_work_token(osvgpu_wddm_adapter *adapter,
    ULONG channel, osvgpu_wddm_token_encoder encode, ULONG sequence,
    ULONG max_token, ULONG *work_token)
{
    const osvgpu_work_token request = { .h_client = 0xc1d00001u, .h_object = channel };
    const ULONG limit = KeGetCurrentIrql() == PASSIVE_LEVEL ? 10u : 1u;
    ULONG attempts = 0, first = 0, last = 0;
    NTSTATUS status;

    do {
        if (encode(adapter->message_page, PAGE_SIZE, &request, sequence) != OSVGPU_OK) {
            status = STATUS_DATA_ERROR;
            break;
        }
        ++attempts;
        status = osvgpu_wddm_rpc_exchange(adapter, OSVGPU_FN_CTRL_GET_WORK_SUBMIT_TOKEN,
                                          OSVGPU_TOKEN_MESSAGE, sequence);
        if (!NT_SUCCESS(status))
            break;

        last = *(volatile ULONG *)((PUCHAR)adapter->message_page + 0x28);
        if (attempts == 1)
            first = last;
        if (last != 0 && last <= max_token) {
            *work_token = last;
            break;
        }
        status = STATUS_DEVICE_PROTOCOL_ERROR;
        if (attempts == limit) {
            if (channel == OSVGPU_CE_CHANNEL_H_OBJECT)
                osvgpu_wddm_record_ce_token_refusal(adapter->message_page);
            break;
        }
        osvgpu_wddm_rpc_sleep(NULL, 50000u);
        sequence = osvgpu_wddm_next_rpc_sequence(adapter);
    } while (TRUE);

    if (channel == OSVGPU_CE_CHANNEL_H_OBJECT) {
        osvgpu_wddm_record_qword(L"CeWorkTokenAttemptsTrace", attempts);
        osvgpu_wddm_record_qword(L"CeWorkTokenFirstTrace", first);
        osvgpu_wddm_record_qword(L"CeWorkTokenLastTrace", last);
        osvgpu_wddm_record_qword(L"CeWorkTokenTrace", last);
    }
    return status;
}

#if !defined(OSVGPU_WDDM_REPLAY) || !defined(osvgpu_wddm_setup_graphics_channel)
static NTSTATUS osvgpu_wddm_setup_graphics_channel(
    osvgpu_wddm_adapter *adapter)
{
    osvgpu_alloc_tsg tsg = {0};
    osvgpu_alloc_ctxshare share = {0};
    osvgpu_alloc_channel channel = {0};
    osvgpu_schedule schedule = {0};
    osvgpu_alloc_i2m i2m = {0};
    osvgpu_alloc_gr gr = {0};
    ULONG sequence;
    NTSTATUS status = STATUS_SUCCESS;

    if (adapter == NULL || adapter->rpc_poisoned ||
        adapter->message_page == NULL || adapter->memory_stage < 3)
        return STATUS_DEVICE_NOT_READY;
    if (adapter->graphics_stage == 12 || adapter->graphics_stage == 13)
        return STATUS_SUCCESS;
    if (adapter->graphics_stage == MAXULONG)
        return STATUS_DEVICE_CONFIGURATION_ERROR;

#define OSVGPU_GRAPHICS_RPC(function, message_bytes, request_sequence) \
    do { \
        KeMemoryBarrier(); \
        status = osvgpu_wddm_rpc_exchange(adapter, function, message_bytes, \
                                          request_sequence); \
        if (!NT_SUCCESS(status)) goto graphics_failed; \
    } while (0)
#define OSVGPU_GRAPHICS_ENCODE(expression) \
    do { \
        if ((expression) != OSVGPU_OK) { \
            status = STATUS_DATA_ERROR; \
            goto graphics_failed; \
        } \
    } while (0)

    if (adapter->graphics_stage == 0) {
        tsg.h_client = 0xc1d00001u;
        tsg.h_parent = 0xc1d10001u;
        tsg.h_object = OSVGPU_TSG_H_OBJECT;
        tsg.h_class = OSVGPU_KEPLER_CHANNEL_GROUP_A;
        tsg.h_vaspace = OSVGPU_VAS_H_OBJECT;
        sequence = osvgpu_wddm_next_rpc_sequence(adapter);
        OSVGPU_GRAPHICS_ENCODE(osvgpu_encode_alloc_tsg(
            adapter->message_page, PAGE_SIZE, &tsg, sequence));
        OSVGPU_GRAPHICS_RPC(OSVGPU_FN_ALLOC_OBJECT,
            OSVGPU_ALLOC_OBJECT_MESSAGE, sequence);
        adapter->graphics_stage = 1;
    }
    if (adapter->graphics_stage == 1) {
        share.h_client = 0xc1d00001u;
        share.h_parent = OSVGPU_TSG_H_OBJECT;
        share.h_object = OSVGPU_CTXSHARE_H_OBJECT;
        share.h_class = OSVGPU_FERMI_CONTEXT_SHARE_A;
        share.h_vaspace = OSVGPU_VAS_H_OBJECT;
        sequence = osvgpu_wddm_next_rpc_sequence(adapter);
        OSVGPU_GRAPHICS_ENCODE(osvgpu_encode_alloc_ctxshare(
            adapter->message_page, PAGE_SIZE, &share, sequence));
        OSVGPU_GRAPHICS_RPC(OSVGPU_FN_ALLOC_OBJECT,
            OSVGPU_ALLOC_OBJECT_MESSAGE, sequence);
        adapter->graphics_stage = 2;
    }
    if (adapter->graphics_stage == 2) {
        sequence = osvgpu_wddm_next_rpc_sequence(adapter);
        status = osvgpu_wddm_alloc_system_page(adapter,
            &adapter->graphics_userd_page, OSVGPU_USERD_H_MEMORY, sequence);
        if (!NT_SUCCESS(status)) goto graphics_failed;
        adapter->graphics_stage = 3;
    }
    if (adapter->graphics_stage == 3) {
        sequence = osvgpu_wddm_next_rpc_sequence(adapter);
        status = osvgpu_wddm_alloc_system_page(adapter,
            &adapter->graphics_gpfifo_page, OSVGPU_GPFIFO_H_MEMORY, sequence);
        if (!NT_SUCCESS(status)) goto graphics_failed;
        adapter->graphics_stage = 4;
    }
    if (adapter->graphics_stage == 4) {
        status = osvgpu_wddm_map_dynamic_system_page(adapter,
            OSVGPU_GPFIFO_H_MEMORY, OSVGPU_GPFIFO_VIRT_H_MEMORY,
            &adapter->graphics_gpfifo_gpu_va);
        if (!NT_SUCCESS(status)) goto graphics_failed;
        adapter->graphics_stage = 5;
    }
    if (adapter->graphics_stage == 5) {
        sequence = osvgpu_wddm_next_rpc_sequence(adapter);
        status = osvgpu_wddm_alloc_system_page(adapter,
            &adapter->graphics_push_page, OSVGPU_PUSH_H_MEMORY, sequence);
        if (!NT_SUCCESS(status)) goto graphics_failed;
        adapter->graphics_stage = 6;
    }
    if (adapter->graphics_stage == 6) {
        status = osvgpu_wddm_map_dynamic_system_page(adapter,
            OSVGPU_PUSH_H_MEMORY, OSVGPU_PUSH_VIRT_H_MEMORY,
            &adapter->graphics_push_gpu_va);
        if (!NT_SUCCESS(status)) goto graphics_failed;
        adapter->graphics_stage = 7;
    }
    if (adapter->graphics_stage == 7) {
        channel.h_client = 0xc1d00001u;
        channel.h_parent = OSVGPU_TSG_H_OBJECT;
        channel.h_object = OSVGPU_CHANNEL_H_OBJECT;
        channel.h_class = OSVGPU_AMPERE_CHANNEL_GPFIFO_A;
        channel.h_object_error = OSVGPU_NOTIFIER_H_CTX;
        channel.gp_fifo_offset = adapter->graphics_gpfifo_gpu_va;
        channel.gp_fifo_entries = OSVGPU_CHANNEL_ENTRIES;
        channel.flags = OSVGPU_CHANNEL_FLAGS;
        channel.h_context_share = OSVGPU_CTXSHARE_H_OBJECT;
        channel.h_userd = OSVGPU_USERD_H_MEMORY;
        channel.engine_type = OSVGPU_ENGINE_TYPE_GRAPHICS;
        sequence = osvgpu_wddm_next_rpc_sequence(adapter);
        OSVGPU_GRAPHICS_ENCODE(osvgpu_encode_alloc_channel(
            adapter->message_page, PAGE_SIZE, &channel, sequence));
        OSVGPU_GRAPHICS_RPC(OSVGPU_FN_ALLOC_CHANNEL_DMA,
            OSVGPU_CHANNEL_MESSAGE, sequence);
        adapter->graphics_stage = 8;
    }
    if (adapter->graphics_stage == 8) {
        schedule.h_client = 0xc1d00001u;
        schedule.h_object = OSVGPU_CHANNEL_H_OBJECT;
        schedule.cmd = OSVGPU_CTRL_CMD_GPFIFO_SCHEDULE;
        schedule.b_enable = 1;
        sequence = osvgpu_wddm_next_rpc_sequence(adapter);
        OSVGPU_GRAPHICS_ENCODE(osvgpu_encode_schedule(
            adapter->message_page, PAGE_SIZE, &schedule, sequence));
        OSVGPU_GRAPHICS_RPC(OSVGPU_FN_CTRL_GPFIFO_SCHEDULE,
            OSVGPU_SCHEDULE_MESSAGE, sequence);
        adapter->graphics_stage = 9;
    }
    if (adapter->graphics_stage == 9) {
        status = osvgpu_wddm_query_work_token(adapter, OSVGPU_CHANNEL_H_OBJECT,
            osvgpu_encode_work_token, osvgpu_wddm_next_rpc_sequence(adapter),
            0xffu, &adapter->graphics_work_token);
        if (!NT_SUCCESS(status))
            goto graphics_failed;
        adapter->graphics_stage = 10;
    }
    if (adapter->graphics_stage == 10) {
        i2m.h_client = 0xc1d00001u;
        i2m.h_parent = OSVGPU_CHANNEL_H_OBJECT;
        i2m.h_object = OSVGPU_I2M_H_OBJECT;
        i2m.h_class = OSVGPU_KEPLER_INLINE_TO_MEMORY_B;
        sequence = osvgpu_wddm_next_rpc_sequence(adapter);
        OSVGPU_GRAPHICS_ENCODE(osvgpu_encode_alloc_i2m(
            adapter->message_page, PAGE_SIZE, &i2m, sequence));
        OSVGPU_GRAPHICS_RPC(OSVGPU_FN_ALLOC_OBJECT,
            OSVGPU_ALLOC_OBJECT_MESSAGE, sequence);
        adapter->graphics_stage = 11;
    }
    if (adapter->graphics_stage == 11) {
        gr.h_client = 0xc1d00001u;
        gr.h_parent = OSVGPU_CHANNEL_H_OBJECT;
        gr.h_object = OSVGPU_GR_H_OBJECT;
        gr.h_class = OSVGPU_ADA_A;
        gr.version = OSVGPU_GR_VERSION;
        gr.size = OSVGPU_GR_PARAM_SIZE;
        sequence = osvgpu_wddm_next_rpc_sequence(adapter);
        OSVGPU_GRAPHICS_ENCODE(osvgpu_encode_alloc_gr(
            adapter->message_page, PAGE_SIZE, &gr, sequence));
        OSVGPU_GRAPHICS_RPC(OSVGPU_FN_ALLOC_OBJECT,
            OSVGPU_ALLOC_OBJECT_MESSAGE, sequence);
        adapter->graphics_stage = 12;
    }
    osvgpu_wddm_record_qword(L"GraphicsChannelStageTrace",
                             adapter->graphics_stage);
    osvgpu_wddm_record_qword(L"GraphicsChannelTokenTrace",
                             adapter->graphics_work_token);
    osvgpu_wddm_record_qword(L"GraphicsGpfifoGpuVaTrace",
                             adapter->graphics_gpfifo_gpu_va);
    osvgpu_wddm_record_qword(L"GraphicsPushGpuVaTrace",
                             adapter->graphics_push_gpu_va);
    goto graphics_done;

graphics_failed:
    adapter->graphics_stage = MAXULONG;
    osvgpu_wddm_record_qword(L"GraphicsChannelStatusTrace", status);
graphics_done:
#undef OSVGPU_GRAPHICS_ENCODE
#undef OSVGPU_GRAPHICS_RPC
    return status;
}
#endif

/* Create a compute GPFIFO alongside the existing graphics channel. The
 * graphics TSG/context-share selects the GR runlist; this channel owns
 * distinct USERD, GPFIFO, push mappings, work token and Ada compute object.
 * Each stage advances only after its RPC is acknowledged. An ambiguous RPC
 * poisons the adapter, so a retry cannot duplicate host objects. */
/* All process RM allocations and alias changes run under escape_mutex. */
static ULONG osvgpu_wddm_compute_handle(osvgpu_wddm_adapter *adapter)
{
    if (adapter->compute_handle_sequence == 0xffffu)
        return 0;
#if OSVGPU_INTERNAL_COMPUTE_HANDLE_REUSE
    /* All users hold escape_mutex. Zero is reserved. */
    ULONG suffix = adapter->compute_handle_hint;
    do {
        suffix = suffix == 0xffffu ? 1u : suffix + 1u;
    } while (adapter->compute_handle_bits[suffix / 32u] & (1u << (suffix % 32u)));
    adapter->compute_handle_bits[suffix / 32u] |= 1u << (suffix % 32u);
    ++adapter->compute_handle_sequence;
    adapter->compute_handle_hint = suffix;
    return OSVGPU_COMPUTE_PROCESS_HANDLE_BASE | suffix;
#else
    return OSVGPU_COMPUTE_PROCESS_HANDLE_BASE | ++adapter->compute_handle_sequence;
#endif
}

/* Caller has either received FREE's acknowledgement or established that
 * the handle never named a host object. An uncertain RPC retains its ID. */
static void osvgpu_wddm_put_compute_handle(osvgpu_wddm_adapter *adapter, ULONG handle)
{
#if OSVGPU_INTERNAL_COMPUTE_HANDLE_REUSE
    if (!handle || adapter->rpc_poisoned)
        return;
    ULONG suffix = handle & 0xffffu;
    ULONG mask = 1u << (suffix % 32u);
    if ((handle & 0xffff0000u) != OSVGPU_COMPUTE_PROCESS_HANDLE_BASE ||
        !(adapter->compute_handle_bits[suffix / 32u] & mask))
        return;
    adapter->compute_handle_bits[suffix / 32u] &= ~mask;
    --adapter->compute_handle_sequence;
    if (suffix <= adapter->compute_handle_hint)
        adapter->compute_handle_hint = suffix - 1u;
#else
    UNREFERENCED_PARAMETER(adapter);
    UNREFERENCED_PARAMETER(handle);
#endif
}


static NTSTATUS osvgpu_wddm_free_rm_object(osvgpu_wddm_adapter *adapter,
    ULONG parent, ULONG handle)
{
    const osvgpu_free_object object = {
        .h_client = 0xc1d00001u, .h_parent = parent, .h_object = handle,
    };
    if (adapter->rpc_poisoned || !adapter->message_page)
        return STATUS_DEVICE_NOT_READY;
    const ULONG sequence = osvgpu_wddm_next_rpc_sequence(adapter);
    if (osvgpu_encode_free_object(adapter->message_page, PAGE_SIZE, &object,
            sequence) != OSVGPU_OK)
        return STATUS_DATA_ERROR;
    KeMemoryBarrier();
    return osvgpu_wddm_rpc_exchange(adapter, OSVGPU_FN_FREE, OSVGPU_FREE_MESSAGE, sequence);
}

/* `fixed` 0: the host places the alias; else it is reserved there (609/4). */
static NTSTATUS osvgpu_wddm_map_compute_alias_chunks(osvgpu_wddm_adapter *adapter,
    ULONG vas, ULONG backing, ULONG alias, ULONGLONG bytes, ULONGLONG fixed,
    ULONGLONG *va, const ULONG *extra)
{
    const osvgpu_alloc_virtmem memory = {
        .h_client = 0xc1d00001u, .h_device = 0xc1d10001u, .h_vaspace = vas,
        .h_memory = alias,
        .flags = OSVGPU_VIRT_FLAGS | (fixed ? OSVGPU_VIRT_FIXED_ADDRESS : 0u),
        .attr = OSVGPU_VIRT_ATTR, .size = bytes,
    };
    ULONG sequence = osvgpu_wddm_next_rpc_sequence(adapter);
    if ((fixed ? osvgpu_encode_alloc_virtmem_fixed_isolated(adapter->message_page,
                     PAGE_SIZE, &memory, fixed, sequence) :
                 osvgpu_encode_alloc_virtmem_range_isolated(adapter->message_page,
                     PAGE_SIZE, &memory, sequence)) != OSVGPU_OK)
        return STATUS_DATA_ERROR;
    KeMemoryBarrier();
    NTSTATUS status = osvgpu_wddm_rpc_exchange(adapter, OSVGPU_FN_ALLOC_VIRTMEM,
        OSVGPU_VIRTMEM_MESSAGE, sequence);
#if OSVGPU_INTERNAL_GPUMMU
    if (fixed) {
        /* Trace only (609/4), recorded at context destroy. */
        adapter->nvumd_fixed_alias_va = fixed;
        adapter->nvumd_fixed_alias_status = (ULONG)status;
    }
#endif
    if (!NT_SUCCESS(status))
        return status;
    const ULONGLONG base = fixed ? fixed : *(volatile ULONGLONG *)
        ((PUCHAR)adapter->message_page + OSVGPU_RPC_HEADER_BYTES + 0x40);
    sequence = osvgpu_wddm_next_rpc_sequence(adapter);
    if (!osvgpu_ada_compute_windows_exclude(base, bytes))
        status = STATUS_CONFLICTING_ADDRESSES;
    const ULONGLONG chunk = extra ? (ULONGLONG)OSVGPU_NVUMD_ALLOC_MAX_PAGES * PAGE_SIZE : bytes;
    for (ULONGLONG offset = 0; NT_SUCCESS(status) && offset < bytes; offset += chunk) {
        const osvgpu_map_dma map = {
            .h_client = memory.h_client, .h_device = memory.h_device, .h_dma = alias,
            .h_memory = offset ? extra[offset / chunk - 1] : backing,
            .length = min(chunk, bytes - offset), .flags = OSVGPU_MAP_DMA_FLAGS,
            .dma_offset = base + offset,
        };
        if (offset)
            sequence = osvgpu_wddm_next_rpc_sequence(adapter);
        if (osvgpu_encode_map_dma_range(adapter->message_page, PAGE_SIZE, &map, sequence) != OSVGPU_OK) {
            status = STATUS_DEVICE_PROTOCOL_ERROR;
            break;
        }
        KeMemoryBarrier();
        status = osvgpu_wddm_rpc_exchange(adapter, OSVGPU_FN_MAP_MEMORY_DMA,
            OSVGPU_MAP_DMA_MESSAGE, sequence);
    }
    if (!NT_SUCCESS(status)) {
        if (!NT_SUCCESS(osvgpu_wddm_free_rm_object(adapter, 0xc1d10001u, alias)))
            osvgpu_wddm_poison_rpc(adapter, OSVGPU_RPC_POISONED_ALIAS_FREE,
                OSVGPU_FN_FREE, 0, 0);
        return status;
    }
    *va = base;
    return STATUS_SUCCESS;
}

static NTSTATUS osvgpu_wddm_map_compute_alias(osvgpu_wddm_adapter *adapter,
    ULONG vas, ULONG backing, ULONG alias, ULONGLONG bytes, ULONGLONG fixed,
    ULONGLONG *va)
{
    return osvgpu_wddm_map_compute_alias_chunks(adapter, vas, backing, alias, bytes,
        fixed, va, NULL);
}

#if OSVGPU_INTERNAL_GPUMMU
static ULONG osvgpu_wddm_reserve_resource_handle(
    osvgpu_wddm_resource_handles *handles);
static VOID osvgpu_wddm_release_resource_handle(
    osvgpu_wddm_resource_handles *handles, ULONG suffix);
#if OSVGPU_INTERNAL_NVUMD_SUBMIT
/* The mapping callbacks hold escape_mutex. Sample the queue fence under its
 * own lock, then append to the adapter history while still serialised. */
/* Card #607: the head packet when it is a started, unretired virtual packet
 * on `channel`, or on any channel for NULL; else NULL. Holds
 * graphics_submit_lock. */
static const osvgpu_wddm_submit_packet *osvgpu_wddm_busy_head(
    const osvgpu_wddm_adapter *adapter,
    const osvgpu_wddm_compute_channel *channel)
{
    if (adapter->graphics_queue_count == 0 || !adapter->graphics_submit_active)
        return NULL;
    const osvgpu_wddm_submit_packet *head =
        &adapter->graphics_queue[adapter->graphics_queue_head];
    if (head->diagnostic_kind != OSVGPU_WDDM_VIRTUAL_KIND ||
        (channel != NULL && head->compute_channel != channel))
        return NULL;
    return head;
}

/* Counts an event and keeps its first time. Holds graphics_submit_lock. */
static VOID osvgpu_wddm_busy_event_locked(osvgpu_wddm_adapter *adapter,
    ULONG kind, ULONGLONG detail, ULONGLONG aux)
{
    osvgpu_busy_event_record *event = &adapter->busy_trace.events[kind];
    if (event->count++ != 0)
        return;
    const osvgpu_wddm_submit_packet *head = osvgpu_wddm_busy_head(adapter, NULL);
    event->first_time = osvgpu_wddm_head_time();
    event->detail = detail;
    event->aux = aux;
    event->head_ordinal = head != NULL ? head->timing_ordinal : 0;
}

/* The same, taking graphics_submit_lock. At or below DISPATCH_LEVEL. */
static VOID osvgpu_wddm_busy_event(osvgpu_wddm_adapter *adapter, ULONG kind,
    ULONGLONG detail, ULONGLONG aux)
{
    KIRQL irql;
    KeAcquireSpinLock(&adapter->graphics_submit_lock, &irql);
    osvgpu_wddm_busy_event_locked(adapter, kind, detail, aux);
    KeReleaseSpinLock(&adapter->graphics_submit_lock, irql);
}

/* Exports once, at the first busy unmap, while the evidence is fresh.
 * PASSIVE_LEVEL, no lock held. */
static VOID osvgpu_wddm_export_busy_first(osvgpu_wddm_adapter *adapter)
{
    KIRQL irql;
    KeAcquireSpinLock(&adapter->graphics_submit_lock, &irql);
    const BOOLEAN first = !adapter->busy_trace_exported &&
        adapter->busy_trace.unmaps + adapter->busy_trace.releases != 0;
    if (first)
        adapter->busy_trace_exported = TRUE;
    KeReleaseSpinLock(&adapter->graphics_submit_lock, irql);
    if (first)
        osvgpu_wddm_export_busy_trace(adapter);
}

#define OSVGPU_BUSY_EVENT(adapter, kind, detail, aux) \
    osvgpu_wddm_busy_event((adapter), (kind), (detail), (aux))
#define OSVGPU_TRACE_ORIGIN(adapter, origin) \
    ((adapter)->gpuva_trace_origin = (origin))
#define OSVGPU_BUSY_EXPORT_FIRST(adapter) osvgpu_wddm_export_busy_first(adapter)

static void osvgpu_wddm_trace_mapping(void *context, ULONG operation,
    ULONGLONG address, ULONG pages, ULONG reservation, ULONG memory,
    NTSTATUS status)
{
    osvgpu_wddm_process *process = context;
    osvgpu_wddm_adapter *adapter = process->adapter;
    /* Compare distances to avoid overflowing the end of a high VA mapping. */
    const BOOLEAN watched = pages && address < OSVGPU_WATCH_VA_END &&
        (address >= OSVGPU_WATCH_VA_START ||
         OSVGPU_WATCH_VA_START - address < (ULONGLONG)pages * OSVGPU_GPUVA_PAGE_BYTES);
    KIRQL irql;
    KeAcquireSpinLock(&adapter->graphics_submit_lock, &irql);
    const ULONG fence = adapter->graphics_last_submitted_fence;
    const ULONGLONG last_submit = adapter->submit_history.count;
    if (operation != OsGpuMap) {
        const osvgpu_wddm_submit_packet *head =
            osvgpu_wddm_busy_head(adapter, &process->virtual_channel);
        if (watched)
            osvgpu_wddm_busy_event_locked(adapter, OsBusyWatchedUnmap, address,
                                          head != NULL);
        if (head != NULL) {
            osvgpu_busy_trace *busy = &adapter->busy_trace;
            const ULONGLONG now = osvgpu_wddm_head_time();
            if (busy->unmaps + busy->releases == 0) {
                busy->first_time = now;
                busy->first_address = address;
                busy->first_pages = pages;
                busy->first_operation = operation;
                busy->head_fence = head->fence_id;
                busy->head_ordinal = head->timing_ordinal;
                busy->first_origin = adapter->gpuva_trace_origin;
                busy->first_vas = process->virtual_channel.vas_handle;
                /* The record this call appends below, under escape_mutex. */
                busy->first_mapping_ordinal = adapter->mapping_history.count + 1;
            }
            if (operation == OsGpuUnmap)
                ++busy->unmaps;
            else
                ++busy->releases;
            busy->last_time = now;
            busy->last_address = address;
            if (watched)
                ++busy->watched_busy;
        }
    }
    KeReleaseSpinLock(&adapter->graphics_submit_lock, irql);
    const ULONGLONG index = adapter->mapping_history.count++;
    /* Keep the beginning of context bring-up when later activity wraps. */
    const ULONG slot = index < OSVGPU_MAPPING_FIRST_RECORDS ? (ULONG)index :
        OSVGPU_MAPPING_FIRST_RECORDS + (ULONG)((index - OSVGPU_MAPPING_FIRST_RECORDS) %
                                              OSVGPU_MAPPING_RECENT_RECORDS);
    adapter->mapping_history.records[slot] =
        (osvgpu_mapping_record){index + 1, address, last_submit, pages,
            process->virtual_channel.vas_handle, reservation, memory, fence,
            operation, status, 0};
    if (watched) {
        osvgpu_mapping_history *history = &adapter->watched_mappings;
        const ULONGLONG match = history->count++;
        /* Preserve the earliest matches. Count beyond capacity reports loss. */
        if (match < RTL_NUMBER_OF(history->records))
            history->records[match] = adapter->mapping_history.records[slot];
    }
}
#endif
#include "osvgpu_wddm_gpuva_host.inc"
#if OSVGPU_INTERNAL_GPUVA_OVERLAP_PROBE
#include "osvgpu_wddm_gpuva_overlap.inc"
#endif
#endif

/* 609/4: per-process channel pages at fixed addresses (nvumd_alloc.h),
 * enabled in the CUDA trial profiles. */
#if OSVGPU_INTERNAL_FIXED_ALIAS_609
#define OSVGPU_WDDM_FIXED_ALIAS(handle) osvgpu_nvumd_fixed_alias_va(handle)
#else
#define OSVGPU_WDDM_FIXED_ALIAS(handle) 0ull
#endif

static NTSTATUS osvgpu_wddm_setup_compute_state(
    osvgpu_wddm_adapter *adapter, osvgpu_wddm_compute_channel *state)
{
    osvgpu_alloc_channel channel = {0};
    osvgpu_schedule schedule = {0};
    const BOOLEAN isolated = state->vas_handle != 0;
#if OSVGPU_INTERNAL_GPUMMU
    const ULONG ready_stage = state->graphics_handle != 0 ?
        OSVGPU_WDDM_VIRTUAL_CHANNEL_STAGE : 9u;
#else
    const ULONG ready_stage = 9u;
#endif
    ULONG sequence;
    NTSTATUS status;

    if (adapter->rpc_poisoned ||
        adapter->message_page == NULL || adapter->memory_stage < 3)
        return STATUS_DEVICE_NOT_READY;
    if (state->stage == ready_stage)
        return STATUS_SUCCESS;
    if (state->stage > ready_stage)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    status = osvgpu_wddm_setup_graphics_channel(adapter);
    if (!NT_SUCCESS(status))
        return status;
    if (adapter->graphics_stage != 12 && adapter->graphics_stage != 13)
        return STATUS_DEVICE_NOT_READY;

#define OSVGPU_COMPUTE_RPC(function, message_bytes, request_sequence) \
    do { \
        KeMemoryBarrier(); \
        status = osvgpu_wddm_rpc_exchange(adapter, function, message_bytes, \
                                          request_sequence); \
        if (!NT_SUCCESS(status)) goto compute_done; \
    } while (0)
#define OSVGPU_COMPUTE_ENCODE(expression) \
    do { \
        if ((expression) != OSVGPU_OK) { \
            status = STATUS_DATA_ERROR; \
            goto compute_done; \
        } \
    } while (0)

    if (state->stage == 0) {
        sequence = osvgpu_wddm_next_rpc_sequence(adapter);
        status = osvgpu_wddm_alloc_system_page(adapter,
            &state->userd_page, state->userd_handle,
            sequence);
        if (!NT_SUCCESS(status)) goto compute_done;
        state->stage = 1;
    }
    if (state->stage == 1) {
        sequence = osvgpu_wddm_next_rpc_sequence(adapter);
        status = osvgpu_wddm_alloc_system_page(adapter,
            &state->gpfifo_page, state->gpfifo_handle,
            sequence);
        if (!NT_SUCCESS(status)) goto compute_done;
        state->stage = 2;
    }
    if (state->stage == 2) {
        status = isolated ? osvgpu_wddm_map_compute_alias(adapter, state->vas_handle,
            state->gpfifo_handle, state->gpfifo_virtual_handle, PAGE_SIZE,
            OSVGPU_WDDM_FIXED_ALIAS(state->gpfifo_virtual_handle),
            &state->gpfifo_gpu_va) : osvgpu_wddm_map_dynamic_system_page(adapter,
            state->gpfifo_handle,
            state->gpfifo_virtual_handle,
            &state->gpfifo_gpu_va);
        if (!NT_SUCCESS(status)) goto compute_done;
        state->stage = 3;
    }
    if (state->stage == 3) {
        sequence = osvgpu_wddm_next_rpc_sequence(adapter);
        status = osvgpu_wddm_alloc_system_page(adapter,
            &state->push_page, state->push_handle,
            sequence);
        if (!NT_SUCCESS(status)) goto compute_done;
        state->stage = 4;
    }
    if (state->stage == 4) {
        status = isolated ? osvgpu_wddm_map_compute_alias(adapter, state->vas_handle,
            state->push_handle, state->push_virtual_handle, PAGE_SIZE,
            OSVGPU_WDDM_FIXED_ALIAS(state->push_virtual_handle),
            &state->push_gpu_va) : osvgpu_wddm_map_dynamic_system_page(adapter,
            state->push_handle, state->push_virtual_handle,
            &state->push_gpu_va);
        if (!NT_SUCCESS(status)) goto compute_done;
        state->stage = 5;
    }
    if (state->stage == 5) {
        channel.h_client = 0xc1d00001u;
        channel.h_parent = state->tsg_handle;
        channel.h_object = state->channel_handle;
        channel.h_class = OSVGPU_AMPERE_CHANNEL_GPFIFO_A;
        channel.h_object_error = OSVGPU_NOTIFIER_H_CTX;
        channel.gp_fifo_offset = state->gpfifo_gpu_va;
        channel.gp_fifo_entries = OSVGPU_CHANNEL_ENTRIES;
        channel.flags = OSVGPU_CHANNEL_FLAGS;
        channel.h_context_share = state->share_handle;
        channel.h_userd = state->userd_handle;
        channel.engine_type = OSVGPU_ENGINE_TYPE_GRAPHICS;
        sequence = osvgpu_wddm_next_rpc_sequence(adapter);
        OSVGPU_COMPUTE_ENCODE((isolated ? osvgpu_encode_alloc_compute_channel_isolated : osvgpu_encode_alloc_compute_channel)(
            adapter->message_page, PAGE_SIZE, &channel, sequence));
        OSVGPU_COMPUTE_RPC(OSVGPU_FN_ALLOC_CHANNEL_DMA,
            OSVGPU_CHANNEL_MESSAGE, sequence);
        state->stage = 6;
    }
    if (state->stage == 6) {
        schedule.h_client = 0xc1d00001u;
        schedule.h_object = state->channel_handle;
        schedule.cmd = OSVGPU_CTRL_CMD_GPFIFO_SCHEDULE;
        schedule.b_enable = 1;
        sequence = osvgpu_wddm_next_rpc_sequence(adapter);
        OSVGPU_COMPUTE_ENCODE((isolated ? osvgpu_encode_compute_schedule_isolated : osvgpu_encode_compute_schedule)(
            adapter->message_page, PAGE_SIZE, &schedule, sequence));
        OSVGPU_COMPUTE_RPC(OSVGPU_FN_CTRL_GPFIFO_SCHEDULE,
            OSVGPU_SCHEDULE_MESSAGE, sequence);
        state->stage = 7;
    }
    if (state->stage == 7) {
        status = osvgpu_wddm_query_work_token(adapter, state->channel_handle,
            isolated ? osvgpu_encode_compute_work_token_isolated : osvgpu_encode_compute_work_token,
            osvgpu_wddm_next_rpc_sequence(adapter), 0xffu, &state->work_token);
        if (!NT_SUCCESS(status))
            goto compute_done;
#if OSVGPU_INTERNAL_GPUMMU && OSVGPU_INTERNAL_NVUMD_SUBMIT
        if (isolated) {
            osvgpu_binding_history *history = &adapter->channel_bindings;
            KIRQL bind_irql;
            KeAcquireSpinLock(&adapter->graphics_submit_lock, &bind_irql);
            const ULONGLONG index = history->count++;
            history->records[index % RTL_NUMBER_OF(history->records)] =
                (osvgpu_channel_binding){index + 1, state->channel_handle,
                    state->work_token, state->vas_handle, state->share_handle,
                    state->tsg_handle, 0};
            KeReleaseSpinLock(&adapter->graphics_submit_lock, bind_irql);
        }
#endif
        state->stage = 8;
    }
    if (state->stage == 8) {
        sequence = osvgpu_wddm_next_rpc_sequence(adapter);
        OSVGPU_COMPUTE_ENCODE((isolated ? osvgpu_encode_alloc_compute_class_isolated : osvgpu_encode_alloc_compute_class)(
            adapter->message_page, PAGE_SIZE, 0xc1d00001u,
            state->channel_handle,
            state->class_handle, sequence));
        OSVGPU_COMPUTE_RPC(OSVGPU_FN_ALLOC_OBJECT,
            OSVGPU_ALLOC_OBJECT_MESSAGE, sequence);
        state->stage = 9;
    }
#if OSVGPU_INTERNAL_GPUMMU
    if (state->stage == 9 && ready_stage == OSVGPU_WDDM_VIRTUAL_CHANNEL_STAGE) {
        const osvgpu_alloc_gr gr = {
            .h_client = 0xc1d00001u, .h_parent = state->channel_handle,
            .h_object = state->graphics_handle, .h_class = OSVGPU_ADA_A,
            .version = OSVGPU_GR_VERSION, .size = OSVGPU_GR_PARAM_SIZE,
        };
        sequence = osvgpu_wddm_next_rpc_sequence(adapter);
        OSVGPU_COMPUTE_ENCODE(osvgpu_encode_alloc_gr_isolated(
            adapter->message_page, PAGE_SIZE, &gr, sequence));
        OSVGPU_COMPUTE_RPC(OSVGPU_FN_ALLOC_OBJECT,
            OSVGPU_ALLOC_OBJECT_MESSAGE, sequence);
        state->stage = OSVGPU_WDDM_VIRTUAL_CHANNEL_STAGE;
    }
#endif
    status = STATUS_SUCCESS;

compute_done:
    /* A virtual channel is set up under escape_mutex, where nothing is
     * recorded. */
    if (!OSVGPU_INTERNAL_SPIRV_COMPUTE && ready_stage == 9u
#if OSVGPU_INTERNAL_SCREEN_CAPTURE
        && state != &adapter->capture_compute /* these name the shared one */
#endif
        ) {
        osvgpu_wddm_record_qword(L"ComputeChannelStageTrace", state->stage);
        osvgpu_wddm_record_qword(L"ComputeChannelTokenTrace", state->work_token);
        osvgpu_wddm_record_qword(L"ComputeGpfifoGpuVaTrace", state->gpfifo_gpu_va);
        osvgpu_wddm_record_qword(L"ComputePushGpuVaTrace", state->push_gpu_va);
        osvgpu_wddm_record_qword(L"ComputeChannelStatusTrace", (ULONG)status);
    }
#undef OSVGPU_COMPUTE_ENCODE
#undef OSVGPU_COMPUTE_RPC
    return status;
}

/* Clear a small render target through NVK's Ada MME clear macro and report. */
static NTSTATUS osvgpu_wddm_setup_compute_channel(osvgpu_wddm_adapter *adapter)
{
    if (!adapter)
        return STATUS_INVALID_PARAMETER;
    osvgpu_wddm_compute_channel *state = &adapter->shared_compute;
    state->tsg_handle = OSVGPU_TSG_H_OBJECT;
    state->share_handle = OSVGPU_CTXSHARE_H_OBJECT;
    state->channel_handle = OSVGPU_COMPUTE_CHANNEL_H_OBJECT;
    state->class_handle = OSVGPU_COMPUTE_CLASS_H_OBJECT;
    state->userd_handle = OSVGPU_INTERNAL_SPIRV_COMPUTE ?
        OSVGPU_COMPUTE_USERD_H_MEMORY : OSVGPU_COMPUTE_LEGACY_USERD_H_MEMORY;
    state->gpfifo_handle = OSVGPU_INTERNAL_SPIRV_COMPUTE ?
        OSVGPU_COMPUTE_GPFIFO_H_MEMORY : OSVGPU_COMPUTE_LEGACY_GPFIFO_H_MEMORY;
    state->push_handle = OSVGPU_INTERNAL_SPIRV_COMPUTE ?
        OSVGPU_COMPUTE_PUSH_H_MEMORY : OSVGPU_COMPUTE_LEGACY_PUSH_H_MEMORY;
    state->gpfifo_virtual_handle = OSVGPU_COMPUTE_GPFIFO_VIRT_H_MEMORY;
    state->push_virtual_handle = OSVGPU_COMPUTE_PUSH_VIRT_H_MEMORY;
    return osvgpu_wddm_setup_compute_state(adapter, state);
}

#if OSVGPU_INTERNAL_SCREEN_CAPTURE
/* The screen capture's own compute channel (card #324): like the shared one, in
 * the graphics TSG, context share and address space (OSVGPU_VAS_H_OBJECT), with
 * objects and pages of its own, so that a capture can submit to it without
 * moving the graphics or compute channel's GPFIFO or completion semaphore under
 * the scheduler. The caller holds escape_mutex. */
static NTSTATUS osvgpu_wddm_setup_capture_channel(osvgpu_wddm_adapter *adapter)
{
    if (!adapter)
        return STATUS_INVALID_PARAMETER;
    osvgpu_wddm_compute_channel *state = &adapter->capture_compute;
    state->tsg_handle = OSVGPU_TSG_H_OBJECT;
    state->share_handle = OSVGPU_CTXSHARE_H_OBJECT;
    state->channel_handle = OSVGPU_CAPTURE_CHANNEL_H_OBJECT;
    state->class_handle = OSVGPU_CAPTURE_CLASS_H_OBJECT;
    state->userd_handle = OSVGPU_CAPTURE_USERD_H_MEMORY;
    state->gpfifo_handle = OSVGPU_CAPTURE_GPFIFO_H_MEMORY;
    state->push_handle = OSVGPU_CAPTURE_PUSH_H_MEMORY;
    state->gpfifo_virtual_handle = OSVGPU_CAPTURE_GPFIFO_VIRT_H_MEMORY;
    state->push_virtual_handle = OSVGPU_CAPTURE_PUSH_VIRT_H_MEMORY;
    return osvgpu_wddm_setup_compute_state(adapter, state);
}

/* Permanently close this diagnostic for the adapter object on its first
 * teardown or adapter power-down. The caller holds no probe mutex or ref. */
static void osvgpu_wddm_drain_capture_probe(osvgpu_wddm_adapter *adapter)
{
    if (InterlockedExchange(&adapter->capture_closed, 1) == 0) {
        ExWaitForRundownProtectionRelease(&adapter->capture_rundown);
        KeSetEvent(&adapter->capture_drained, IO_NO_INCREMENT, FALSE);
    } else {
        KeWaitForSingleObject(&adapter->capture_drained, Executive, KernelMode, FALSE, NULL);
    }
}

/* Setup-only qualification. The private caller must own a live DXGK adapter
 * reference throughout the call and supply trusted kernel output storage.
 * Its admission binds exact candidate media separately. No DDI or escape
 * invokes this helper. Enter at PASSIVE_LEVEL, without either mutex. */
__attribute__((unused))
static NTSTATUS osvgpu_wddm_probe_capture_channel(osvgpu_wddm_adapter *adapter,
    LONG64 expected_start, osvgpu_capture_probe_result *result)
{
    if (!adapter || !result || !expected_start)
        return STATUS_INVALID_PARAMETER;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;

    KeEnterCriticalRegion();
    if (!ExAcquireRundownProtection(&adapter->capture_rundown)) {
        KeLeaveCriticalRegion();
        return STATUS_DEVICE_NOT_READY;
    }
    ExAcquireFastMutex(&adapter->escape_mutex);
    NTSTATUS status = STATUS_INVALID_DEVICE_STATE;
    if (adapter->capture_probe_attempted)
        goto done;
    status = STATUS_DEVICE_NOT_READY;
    osvgpu_wddm_compute_channel *state = &adapter->capture_compute;
    KIRQL old_irql;
    KeAcquireSpinLock(&adapter->graphics_submit_lock, &old_irql);
    const BOOLEAN graphics_ready = adapter->graphics_accepting_submissions;
    KeReleaseSpinLock(&adapter->graphics_submit_lock, old_irql);
    if (!graphics_ready || InterlockedCompareExchange(&adapter->capture_closed, 0, 0) ||
        !InterlockedCompareExchange(&adapter->capture_started, 0, 0) ||
        InterlockedCompareExchange64(&adapter->source_identity_start, 0, 0) != expected_start ||
        adapter->rpc_poisoned || !adapter->bar0 || !adapter->message_page ||
        !adapter->send_page || !adapter->recv_page || adapter->memory_stage < 3 ||
        (adapter->graphics_stage != 12 && adapter->graphics_stage != 13))
        goto done;
    status = STATUS_INVALID_DEVICE_STATE;
    if (state->stage ||
        state->userd_page || state->gpfifo_page || state->push_page)
        goto done;

    adapter->capture_probe_attempted = TRUE;
    RtlZeroMemory(result, sizeof(*result));
    ExAcquireFastMutex(&adapter->rpc_mutex);
    adapter->capture_rpc_thread = PsGetCurrentThread();
    adapter->capture_result = result;
    ExReleaseFastMutex(&adapter->rpc_mutex);

    status = osvgpu_wddm_setup_capture_channel(adapter);
    result->setup_status = status;
    result->setup_stage = state->stage;
    if (NT_SUCCESS(status)) {
        status = osvgpu_wddm_free_rm_object(adapter, state->tsg_handle,
            state->channel_handle);
        if (NT_SUCCESS(status)) {
            RtlZeroMemory(state->userd_page, PAGE_SIZE);
            RtlZeroMemory(state->gpfifo_page, PAGE_SIZE);
            RtlZeroMemory(state->push_page, PAGE_SIZE);
            state->work_token = 0;
            state->stage = 5; /* Mapped pages and their handles remain owned. */
        }
    }
    ExAcquireFastMutex(&adapter->rpc_mutex);
    result->transport_poisoned = adapter->rpc_poisoned;
    adapter->capture_result = NULL;
    adapter->capture_rpc_thread = NULL;
    ExReleaseFastMutex(&adapter->rpc_mutex);

done:
    osvgpu_wddm_escape_unlock(adapter);
    ExReleaseRundownProtection(&adapter->capture_rundown);
    KeLeaveCriticalRegion();
    return status;
}

#endif


/* A channel with a channel group of its own in an address space of its own,
 * made if the caller has not. Under escape_mutex. */
static NTSTATUS osvgpu_wddm_setup_isolated_channel(
    osvgpu_wddm_adapter *adapter, osvgpu_wddm_compute_channel *state)
{
    NTSTATUS status;
    ULONG sequence;

    if (adapter->rpc_poisoned || !adapter->message_page || adapter->memory_stage < 3)
        return STATUS_DEVICE_NOT_READY;
    if (!state->tsg_handle) {
        if (adapter->compute_handle_sequence > 0xffffu - 10)
            return STATUS_INSUFFICIENT_RESOURCES;
        if (!state->vas_handle)
            state->vas_handle = osvgpu_wddm_compute_handle(adapter);
        state->tsg_handle = osvgpu_wddm_compute_handle(adapter);
        state->share_handle = osvgpu_wddm_compute_handle(adapter);
        state->channel_handle = osvgpu_wddm_compute_handle(adapter);
        state->class_handle = osvgpu_wddm_compute_handle(adapter);
        state->userd_handle = osvgpu_wddm_compute_handle(adapter);
        state->gpfifo_handle = osvgpu_wddm_compute_handle(adapter);
        state->gpfifo_virtual_handle = osvgpu_wddm_compute_handle(adapter);
        state->push_handle = osvgpu_wddm_compute_handle(adapter);
        state->push_virtual_handle = osvgpu_wddm_compute_handle(adapter);
    }
#define OSVGPU_PROCESS_ALLOC(encode_call, next_stage) \
    do { \
        if ((encode_call) != OSVGPU_OK) return STATUS_DATA_ERROR; \
        KeMemoryBarrier(); \
        status = osvgpu_wddm_rpc_exchange(adapter, OSVGPU_FN_ALLOC_OBJECT, \
            OSVGPU_ALLOC_OBJECT_MESSAGE, sequence); \
        if (!NT_SUCCESS(status)) return status; \
        state->object_stage = next_stage; \
    } while (0)
    if (state->object_stage == 0) {
        const osvgpu_alloc_vas vas = {
            .h_client = 0xc1d00001u, .h_parent = 0xc1d10001u,
            .h_object = state->vas_handle, .h_class = OSVGPU_FERMI_VASPACE_A,
        };
        sequence = osvgpu_wddm_next_rpc_sequence(adapter);
        OSVGPU_PROCESS_ALLOC(osvgpu_encode_alloc_vas(adapter->message_page,
            PAGE_SIZE, &vas, sequence), 1);
    }
    if (state->object_stage == 1) {
        const osvgpu_alloc_tsg tsg = {
            .h_client = 0xc1d00001u, .h_parent = 0xc1d10001u,
            .h_object = state->tsg_handle, .h_class = OSVGPU_KEPLER_CHANNEL_GROUP_A,
            .h_vaspace = state->vas_handle,
        };
        sequence = osvgpu_wddm_next_rpc_sequence(adapter);
        OSVGPU_PROCESS_ALLOC(osvgpu_encode_alloc_tsg_isolated(adapter->message_page,
            PAGE_SIZE, &tsg, sequence), 2);
    }
    if (state->object_stage == 2) {
        const osvgpu_alloc_ctxshare share = {
            .h_client = 0xc1d00001u, .h_parent = state->tsg_handle,
            .h_object = state->share_handle, .h_class = OSVGPU_FERMI_CONTEXT_SHARE_A,
            .h_vaspace = state->vas_handle,
        };
        sequence = osvgpu_wddm_next_rpc_sequence(adapter);
        OSVGPU_PROCESS_ALLOC(osvgpu_encode_alloc_ctxshare_isolated(adapter->message_page,
            PAGE_SIZE, &share, sequence), 3);
    }
#undef OSVGPU_PROCESS_ALLOC
    return osvgpu_wddm_setup_compute_state(adapter, state);
}

static NTSTATUS osvgpu_wddm_setup_process_compute(osvgpu_wddm_process *process)
{
    return osvgpu_wddm_setup_isolated_channel(process->adapter,
                                              &process->compute);
}

#if OSVGPU_INTERNAL_GPUMMU
/* The copy consumer of a process's virtual channel (card #264): FERMI_TWOD_A,
 * the class the shared graphics channel binds for its byte and color copies
 * (osvgpu_wddm_setup_twod_locked), here as a child of the process's own
 * channel. Assumed, not yet measured on a guest: that the host accepts the
 * class under an isolated process channel, and that the object then
 * translates through that channel's space, the one VidMm's mappings for the
 * process are in (notes/d3d12-process-copy-20261203.md, assumptions 1 and 2).
 * Bound once per channel; a host refusal is kept, so the host is not asked
 * again for that channel. Freed with the channel. Under escape_mutex. */
enum {
    OSVGPU_VIRTUAL_COPY_NONE = 0,
    OSVGPU_VIRTUAL_COPY_BOUND,
    OSVGPU_VIRTUAL_COPY_REFUSED,
};

static NTSTATUS osvgpu_wddm_bind_virtual_copy(osvgpu_wddm_adapter *adapter,
    osvgpu_wddm_compute_channel *state)
{
    if (state->stage != OSVGPU_WDDM_VIRTUAL_CHANNEL_STAGE ||
        state->channel_handle == 0)
        return STATUS_DEVICE_NOT_READY;
    if (state->copy_state == OSVGPU_VIRTUAL_COPY_BOUND)
        return STATUS_SUCCESS;
    if (state->copy_state == OSVGPU_VIRTUAL_COPY_REFUSED)
        return STATUS_NOT_SUPPORTED;
    if (adapter->rpc_poisoned || adapter->message_page == NULL)
        return STATUS_DEVICE_NOT_READY;
    if (state->copy_handle == 0) {
        state->copy_handle = osvgpu_wddm_compute_handle(adapter);
        if (state->copy_handle == 0)
            return STATUS_INSUFFICIENT_RESOURCES;
    }
    const ULONG sequence = osvgpu_wddm_next_rpc_sequence(adapter);
    if (osvgpu_encode_alloc_twod_isolated(adapter->message_page, PAGE_SIZE,
            state->channel_handle, state->copy_handle, sequence) != OSVGPU_OK)
        return STATUS_DATA_ERROR;
    KeMemoryBarrier();
    const NTSTATUS status = osvgpu_wddm_rpc_exchange(adapter,
        OSVGPU_FN_ALLOC_OBJECT, OSVGPU_ALLOC_OBJECT_MESSAGE, sequence);
    if (NT_SUCCESS(status)) {
        state->copy_state = OSVGPU_VIRTUAL_COPY_BOUND;
        state->copy_wanted = TRUE;
    } else if (!adapter->rpc_poisoned) {
        /* An answer: the host has no such object. After a lost reply nothing
         * more is asked of the host anyway. */
        state->copy_state = OSVGPU_VIRTUAL_COPY_REFUSED;
    }
    return status;
}

#if OSVGPU_INTERNAL_COMPUTE_BIND
/* The compute object on subchannel 1 (card #600). The channel's ADA_COMPUTE_A
 * object exists from its setup (stage 8); the bind is one SET_OBJECT the
 * driver sends on the channel itself, followed by a host semaphore release
 * that waits for idle, into the channel's push page. The release landing is
 * the host's completion. The channel takes no packet until then
 * (osvgpu_wddm_virtual_channel_ready), so its ring has nothing else on it. A
 * bind that did not complete leaves the channel unready and is not tried
 * again until the channel is made again. Under escape_mutex, PASSIVE_LEVEL
 * below it. */
enum {
    OSVGPU_VIRTUAL_COMPUTE_NONE = 0,
    OSVGPU_VIRTUAL_COMPUTE_BOUND,
    OSVGPU_VIRTUAL_COMPUTE_FAILED,
};
#define OSVGPU_VIRTUAL_COMPUTE_SUBCHANNEL 1u
/* Clear of the virtual fence's words at 0 and 0x100. */
#define OSVGPU_VIRTUAL_COMPUTE_PUSH_OFFSET 0x200u
#define OSVGPU_VIRTUAL_COMPUTE_VALUE_OFFSET 0x300u
#define OSVGPU_VIRTUAL_COMPUTE_PAYLOAD 0x600c0b1du

#if OSVGPU_INTERNAL_VIRTUAL_CE
/* The copy object on subchannel 4 (card #606). NVIDIA's library sends
 * AMPERE_DMA_COPY_B methods there without a SET_OBJECT (subchannel 4 is
 * NVA06F_SUBCHANNEL_COPY_ENGINE, cla06fsubch.h). The host's RM takes a copy
 * object under a channel only for a copy engine on that channel's runlist (the
 * GR runlist here, so a GRCE): any other instance is refused with
 * NV_ERR_INVALID_STATE (535 kernel_fifo_gm107.c kfifoRunlistSetId), and which
 * instance that is is not known in the guest. So the instances are asked in
 * turn, version 0 (engineType is the instance, kernel_ce_context.c), starting
 * with the one the host last took; the first it takes is kept. All refused:
 * the channel keeps compute only, and the host is not asked again for it.
 * After a lost reply nothing more is asked. The object goes with its channel.
 * Under escape_mutex. */
enum {
    OSVGPU_VIRTUAL_CE_NONE = 0,
    OSVGPU_VIRTUAL_CE_BOUND,
    OSVGPU_VIRTUAL_CE_REFUSED,
};
#define OSVGPU_VIRTUAL_CE_SUBCHANNEL 4u
#define OSVGPU_VIRTUAL_CE_INSTANCES OSVGPU_VIRTUAL_CE_MAX_INSTANCE
#define OSVGPU_VIRTUAL_CE_NO_INSTANCE 0xffffffffu

static NTSTATUS osvgpu_wddm_alloc_virtual_ce(osvgpu_wddm_adapter *adapter,
    osvgpu_wddm_compute_channel *state)
{
    NTSTATUS status = STATUS_NOT_SUPPORTED;

    if (state->ce_state == OSVGPU_VIRTUAL_CE_BOUND)
        return STATUS_SUCCESS;
    if (state->ce_state == OSVGPU_VIRTUAL_CE_REFUSED)
        return STATUS_NOT_SUPPORTED;
    if (adapter->rpc_poisoned || adapter->message_page == NULL ||
        state->channel_handle == 0)
        return STATUS_DEVICE_NOT_READY;
    state->ce_instance = OSVGPU_VIRTUAL_CE_NO_INSTANCE;
    if (state->ce_handle == 0)
        state->ce_handle = osvgpu_wddm_compute_handle(adapter);
    if (state->ce_handle == 0) {
        state->ce_state = OSVGPU_VIRTUAL_CE_REFUSED;
        state->ce_status = (ULONG)STATUS_INSUFFICIENT_RESOURCES;
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    for (ULONG k = 0; k < OSVGPU_VIRTUAL_CE_INSTANCES; ++k) {
        const ULONG instance = (adapter->virtual_ce_hint + k) %
            OSVGPU_VIRTUAL_CE_INSTANCES;
        const ULONG sequence = osvgpu_wddm_next_rpc_sequence(adapter);
        if (osvgpu_encode_alloc_ce_isolated(adapter->message_page, PAGE_SIZE,
                state->channel_handle, state->ce_handle, instance,
                sequence) != OSVGPU_OK) {
            status = STATUS_DATA_ERROR;
            break;
        }
        KeMemoryBarrier();
        status = osvgpu_wddm_rpc_exchange(adapter, OSVGPU_FN_ALLOC_OBJECT,
            OSVGPU_ALLOC_OBJECT_MESSAGE, sequence);
        state->ce_status = (ULONG)status;
        if (NT_SUCCESS(status)) {
            state->ce_state = OSVGPU_VIRTUAL_CE_BOUND;
            state->ce_instance = instance;
            adapter->virtual_ce_hint = instance;
            return STATUS_SUCCESS;
        }
        if (adapter->rpc_poisoned)
            return status;
    }
    state->ce_state = OSVGPU_VIRTUAL_CE_REFUSED;
    state->ce_status = (ULONG)status;
    return status;
}
#endif

static NTSTATUS osvgpu_wddm_bind_virtual_compute(osvgpu_wddm_adapter *adapter,
    osvgpu_wddm_compute_channel *state)
{
    uint32_t push[4u + OSVGPU_HOST_SEMA_DWORDS];
    uint32_t sema_entry[2], entry[2];
    uint32_t next_put;
    ULONG value = 0, attempt;
    KIRQL old_irql;
    NTSTATUS status;

    if (state->compute_bind == OSVGPU_VIRTUAL_COMPUTE_BOUND)
        return STATUS_SUCCESS;
    if (state->compute_bind == OSVGPU_VIRTUAL_COMPUTE_FAILED)
        return STATUS_DEVICE_NOT_READY;
    if (state->stage != OSVGPU_WDDM_VIRTUAL_CHANNEL_STAGE ||
        state->class_handle == 0 || state->work_token == 0 ||
        state->userd_page == NULL || state->gpfifo_page == NULL ||
        state->push_page == NULL || adapter->bar0 == NULL ||
        adapter->rpc_poisoned)
        return STATUS_DEVICE_NOT_READY;
    ULONG words = 2u; /* the SET_OBJECTs before the release */
#if OSVGPU_INTERNAL_VIRTUAL_CE
    /* The copy object first; a refusal leaves the bind as for compute only. */
    (void)osvgpu_wddm_alloc_virtual_ce(adapter, state);
    if (adapter->rpc_poisoned)
        return STATUS_DEVICE_NOT_READY;
#endif
    const ULONGLONG value_va =
        state->push_gpu_va + OSVGPU_VIRTUAL_COMPUTE_VALUE_OFFSET;
    push[0] = 0x20010000u | (OSVGPU_VIRTUAL_COMPUTE_SUBCHANNEL << 13); /* SET_OBJECT */
    push[1] = OSVGPU_ADA_COMPUTE_A;
#if OSVGPU_INTERNAL_VIRTUAL_CE
    if (state->ce_state == OSVGPU_VIRTUAL_CE_BOUND) {
        push[words++] = 0x20010000u | (OSVGPU_VIRTUAL_CE_SUBCHANNEL << 13);
        push[words++] = OSVGPU_AMPERE_DMA_COPY_B;
    }
#endif
    const ULONG dwords = words + OSVGPU_HOST_SEMA_DWORDS;
    if (osvgpu_encode_graphics_fence(push + words, sema_entry) != OSVGPU_OK ||
        (value_va >> 32) > 0xffu ||
        osvgpu_encode_gpfifo_entry(
            state->push_gpu_va + OSVGPU_VIRTUAL_COMPUTE_PUSH_OFFSET,
            dwords, entry) != OSVGPU_OK)
        return STATUS_DEVICE_PROTOCOL_ERROR;
    push[words + 1u] = (ULONG)(value_va >> 32);
    push[words + 2u] = (ULONG)value_va;
    push[words + 3u] = OSVGPU_VIRTUAL_COMPUTE_PAYLOAD;

    KeAcquireSpinLock(&adapter->graphics_submit_lock, &old_irql);
    PUCHAR userd = state->userd_page;
    const ULONG gp_get = *(volatile ULONG *)(userd + OSVGPU_USERD_GPGET_OFF);
    const ULONG gp_put = *(volatile ULONG *)(userd + OSVGPU_USERD_GPPUT_OFF);
    if (gp_get != gp_put || osvgpu_gpfifo_ring_reserve(gp_put, gp_get,
            OSVGPU_CHANNEL_ENTRIES, 1, &next_put) != OSVGPU_OK) {
        KeReleaseSpinLock(&adapter->graphics_submit_lock, old_irql);
        return STATUS_DEVICE_BUSY;
    }
    PUCHAR page = state->push_page;
    *(volatile ULONG *)(page + OSVGPU_VIRTUAL_COMPUTE_VALUE_OFFSET) = 0;
    RtlCopyMemory(page + OSVGPU_VIRTUAL_COMPUTE_PUSH_OFFSET, push,
        dwords * sizeof(push[0]));
    RtlCopyMemory((PUCHAR)state->gpfifo_page + (SIZE_T)gp_put * sizeof(entry),
        entry, sizeof(entry));
    KeMemoryBarrier();
    *(volatile ULONG *)(userd + OSVGPU_USERD_GPPUT_OFF) = next_put;
    KeMemoryBarrier();
    WRITE_REGISTER_ULONG((PULONG)((PUCHAR)adapter->bar0 +
        OSVGPU_USERMODE_DOORBELL), state->work_token);
    KeReleaseSpinLock(&adapter->graphics_submit_lock, old_irql);

    status = STATUS_IO_TIMEOUT;
    for (attempt = 0; attempt < 200; ++attempt) {
        LARGE_INTEGER delay;
        KeMemoryBarrier();
        value = *(volatile ULONG *)(page + OSVGPU_VIRTUAL_COMPUTE_VALUE_OFFSET);
        if (value == OSVGPU_VIRTUAL_COMPUTE_PAYLOAD) {
            status = STATUS_SUCCESS;
            break;
        }
        delay.QuadPart = -100000LL; /* 10 ms; 2 s in all */
        (void)KeDelayExecutionThread(KernelMode, FALSE, &delay);
    }
    state->compute_bind = NT_SUCCESS(status) ?
        OSVGPU_VIRTUAL_COMPUTE_BOUND : OSVGPU_VIRTUAL_COMPUTE_FAILED;
    state->compute_bind_status = (ULONG)status;
    state->compute_bind_value = value;
    state->compute_bind_polls = attempt + 1u;
    return status;
}
#endif

/* The process's virtual channel, in the address space the mapping layer fills.
 * `asked` and `space` report the host's answer if this asked for the space.
 * Under escape_mutex. */
static NTSTATUS osvgpu_wddm_setup_virtual_channel(
    osvgpu_wddm_process *process, BOOLEAN *asked, NTSTATUS *space)
{
    osvgpu_wddm_adapter *adapter = process->adapter;
    osvgpu_wddm_compute_channel *state = &process->virtual_channel;

    *space = osvgpu_wddm_gpuva_open(adapter, process, asked);
    if (!NT_SUCCESS(*space))
        return *space;
    /* A failed space takes no submission, so its process gets no context. */
    if (!NT_SUCCESS(process->gpuva.failure))
        return process->gpuva.failure;
    if (state->graphics_handle == 0) {
        state->graphics_handle = osvgpu_wddm_compute_handle(adapter);
        if (state->graphics_handle == 0)
            return STATUS_INSUFFICIENT_RESOURCES;
    }
    NTSTATUS status = osvgpu_wddm_setup_isolated_channel(adapter, state);
    /* Commands recorded once the copy object was bound name its class. A
     * channel made again, after a reset freed the old one and its objects, has
     * to have it before any context runs on it: a SET_OBJECT of a class the
     * channel lacks is a channel error. */
    if (NT_SUCCESS(status) && state->copy_wanted)
        status = osvgpu_wddm_bind_virtual_copy(adapter, state);
#if OSVGPU_INTERNAL_COMPUTE_BIND
    if (NT_SUCCESS(status))
        status = osvgpu_wddm_bind_virtual_compute(adapter, state);
#endif
    return status;
}
#endif

static NTSTATUS osvgpu_wddm_submit_graphics_probe(
    osvgpu_wddm_adapter *adapter)
{
    const ULONG target_bytes = 32u * 16u * sizeof(ULONG);
    const uint32_t clear_rgba[4] = {
        0x3f800000u, 0x3f800000u, 0x3f800000u, 0x3f800000u
    };
    uint32_t push[OSVGPU_NV9097_PROBE_DWORDS];
    uint32_t marker_push[OSVGPU_HOST_SEMA_DWORDS];
    uint32_t fence_push[OSVGPU_HOST_SEMA_DWORDS];
    uint32_t clear_entry[2];
    uint32_t marker_entry[2];
    uint32_t fence_entry[2];
    ULONGLONG semaphore_gpu_va;
    ULONGLONG fence_gpu_va;
    ULONGLONG report_gpu_va;
    size_t probe_dwords = 0;
    size_t clear_dwords = 0;
    uint32_t gp_get;
    uint32_t gp_put;
    uint32_t next_put;
    uint32_t marker_slot;
    uint32_t fence_slot;
    ULONG packet_capture[9u + OSVGPU_NV9097_PROBE_DWORDS + 6u];
    ULONG attempt;
    ULONG sequence;
    NTSTATUS status;
    NTSTATUS report_status;

    status = osvgpu_wddm_setup_graphics_channel(adapter);
    if (!NT_SUCCESS(status))
        return status;
    if (adapter->graphics_stage == 13)
        return STATUS_SUCCESS;
    if (adapter->graphics_stage != 12 || adapter->bar0 == NULL ||
        adapter->graphics_userd_page == NULL ||
        adapter->graphics_gpfifo_page == NULL ||
        adapter->graphics_push_page == NULL ||
        adapter->graphics_work_token == 0)
        return STATUS_DEVICE_NOT_READY;
    if (adapter->graphics_target_page == NULL) {
        sequence = osvgpu_wddm_next_rpc_sequence(adapter);
        status = osvgpu_wddm_alloc_system_page(adapter,
            &adapter->graphics_target_page, OSVGPU_GRAPHICS_TARGET_H_MEMORY,
            sequence);
        osvgpu_wddm_record_qword(L"GraphicsTargetAllocationStatusTrace",
                                 status);
        if (!NT_SUCCESS(status))
            return status;
    }
    if (!adapter->graphics_target_mapped) {
        status = osvgpu_wddm_map_dynamic_system_page(adapter,
            OSVGPU_GRAPHICS_TARGET_H_MEMORY,
            OSVGPU_GRAPHICS_TARGET_VIRT_H_MEMORY,
            &adapter->graphics_target_gpu_va);
        osvgpu_wddm_record_qword(L"GraphicsTargetMapStatusTrace", status);
        if (!NT_SUCCESS(status))
            return status;
        adapter->graphics_target_mapped = TRUE;
        osvgpu_wddm_record_qword(L"GraphicsTargetGpuVaTrace",
                                 adapter->graphics_target_gpu_va);
    }
    report_gpu_va = adapter->graphics_target_gpu_va + 2u * sizeof(ULONG);
    if (report_gpu_va < adapter->graphics_target_gpu_va ||
        osvgpu_encode_nv9097_clear_b8g8r8a8(
            adapter->graphics_target_gpu_va, 128u, 32u, 16u,
            clear_rgba, push, OSVGPU_NV9097_CLEAR_DWORDS,
            &clear_dwords) != OSVGPU_OK ||
        clear_dwords != OSVGPU_NV9097_CLEAR_DWORDS ||
        osvgpu_encode_nv9097_report_semaphore(report_gpu_va,
            OSVGPU_NV9097_REPORT_MARKER, push + clear_dwords) != OSVGPU_OK)
        return STATUS_DEVICE_PROTOCOL_ERROR;
    probe_dwords = clear_dwords + OSVGPU_NV9097_REPORT_DWORDS;
    if (probe_dwords != OSVGPU_NV9097_PROBE_DWORDS ||
        probe_dwords > RTL_NUMBER_OF(push))
        return STATUS_DEVICE_PROTOCOL_ERROR;

    /* The full clear command is 452 bytes. Keep its marker/fence words out
     * of the command stream; the 0x100 offsets only fit the small probes. */
    semaphore_gpu_va = adapter->graphics_push_gpu_va +
                       OSVGPU_GRAPHICS_SEMA_CPU_OFF;
    fence_gpu_va = semaphore_gpu_va + 0x20u;
    if (semaphore_gpu_va < adapter->graphics_push_gpu_va ||
        fence_gpu_va < semaphore_gpu_va ||
        fence_gpu_va > MAXULONGLONG - sizeof(ULONG) ||
        (semaphore_gpu_va >> 32) > 0xffu || (fence_gpu_va >> 32) > 0xffu)
        return STATUS_DEVICE_PROTOCOL_ERROR;
    if (osvgpu_encode_host_sema(marker_push, marker_entry) != OSVGPU_OK ||
        osvgpu_encode_graphics_fence(fence_push, fence_entry) != OSVGPU_OK)
        return STATUS_DATA_ERROR;
    marker_push[1] = (ULONG)(adapter->graphics_target_gpu_va >> 32);
    marker_push[2] = (ULONG)adapter->graphics_target_gpu_va;
    fence_push[1] = (ULONG)(fence_gpu_va >> 32);
    fence_push[2] = (ULONG)fence_gpu_va;
    if (osvgpu_encode_gpfifo_entry(adapter->graphics_push_gpu_va,
            (uint32_t)probe_dwords, clear_entry) != OSVGPU_OK ||
        osvgpu_encode_gpfifo_entry(semaphore_gpu_va,
            OSVGPU_HOST_SEMA_DWORDS, marker_entry) != OSVGPU_OK ||
        osvgpu_encode_gpfifo_entry(fence_gpu_va,
            OSVGPU_HOST_SEMA_DWORDS, fence_entry) != OSVGPU_OK)
        return STATUS_DEVICE_PROTOCOL_ERROR;

    gp_get = *(volatile ULONG *)((PUCHAR)adapter->graphics_userd_page +
                                  OSVGPU_USERD_GPGET_OFF);
    gp_put = *(volatile ULONG *)((PUCHAR)adapter->graphics_userd_page +
                                  OSVGPU_USERD_GPPUT_OFF);
    if (osvgpu_gpfifo_ring_reserve(gp_put, gp_get,
            OSVGPU_CHANNEL_ENTRIES, 3, &next_put) != OSVGPU_OK)
        return STATUS_DEVICE_BUSY;
    osvgpu_wddm_record_qword(L"GraphicsProbeGpGetBeforeTrace", gp_get);
    osvgpu_wddm_record_qword(L"GraphicsProbeGpPutBeforeTrace", gp_put);
    osvgpu_wddm_record_qword(L"GraphicsProbeGpPutAfterTrace", next_put);

    /* Preserve the exact packet bytes for offline review. */
    packet_capture[0] = 0x5047564fu; /* "OVGP" */
    packet_capture[1] = 1u;
    packet_capture[2] = (ULONG)probe_dwords;
    packet_capture[3] = 3u;
    packet_capture[4] = gp_get;
    packet_capture[5] = gp_put;
    packet_capture[6] = next_put;
    packet_capture[7] = (ULONG)adapter->graphics_push_gpu_va;
    packet_capture[8] = (ULONG)(adapter->graphics_push_gpu_va >> 32);
    RtlCopyMemory(&packet_capture[9], push,
                  probe_dwords * sizeof(packet_capture[0]));
    RtlCopyMemory(&packet_capture[9u + probe_dwords], clear_entry,
                  sizeof(clear_entry));
    RtlCopyMemory(&packet_capture[11u + probe_dwords], marker_entry,
                  sizeof(marker_entry));
    RtlCopyMemory(&packet_capture[13u + probe_dwords], fence_entry,
                  sizeof(fence_entry));
    osvgpu_wddm_record_binary(L"GraphicsProbePacketCapture", packet_capture,
                              sizeof(packet_capture));

    adapter->graphics_stage = 0xfffffffeu;
    RtlFillMemory(adapter->graphics_target_page, target_bytes, 0x5au);
    *(volatile ULONG *)((PUCHAR)adapter->graphics_push_page +
                        OSVGPU_GRAPHICS_SEMA_CPU_OFF) = 0;
    *(volatile ULONG *)((PUCHAR)adapter->graphics_push_page +
                        OSVGPU_GRAPHICS_SEMA_CPU_OFF + 0x20u) = 0;
    RtlCopyMemory(adapter->graphics_push_page, push,
                  probe_dwords * sizeof(ULONG));
    RtlCopyMemory((PUCHAR)adapter->graphics_push_page +
                      OSVGPU_GRAPHICS_SEMA_CPU_OFF + 0x20u,
                  fence_push, sizeof(fence_push));
    marker_push[1] = (ULONG)(adapter->graphics_target_gpu_va >> 32);
    marker_push[2] = (ULONG)adapter->graphics_target_gpu_va;
    RtlCopyMemory((PUCHAR)adapter->graphics_push_page +
                      OSVGPU_GRAPHICS_SEMA_CPU_OFF,
                  marker_push, sizeof(marker_push));
    RtlCopyMemory((PUCHAR)adapter->graphics_gpfifo_page +
                  ((SIZE_T)gp_put * sizeof(ULONGLONG)),
                  clear_entry, sizeof(clear_entry));
    marker_slot = (gp_put + 1u) % OSVGPU_CHANNEL_ENTRIES;
    RtlCopyMemory((PUCHAR)adapter->graphics_gpfifo_page +
                  ((SIZE_T)marker_slot * sizeof(ULONGLONG)),
                  marker_entry, sizeof(marker_entry));
    fence_slot = (gp_put + 2u) % OSVGPU_CHANNEL_ENTRIES;
    RtlCopyMemory((PUCHAR)adapter->graphics_gpfifo_page +
                  ((SIZE_T)fence_slot * sizeof(ULONGLONG)),
                  fence_entry, sizeof(fence_entry));
    KeMemoryBarrier();
    *(volatile ULONG *)((PUCHAR)adapter->graphics_userd_page +
                        OSVGPU_USERD_GPPUT_OFF) = (ULONG)next_put;
    KeMemoryBarrier();
    WRITE_REGISTER_ULONG((PULONG)((PUCHAR)adapter->bar0 +
                         OSVGPU_USERMODE_DOORBELL),
                         adapter->graphics_work_token);

    status = STATUS_IO_TIMEOUT;
    for (attempt = 0; attempt < 200; ++attempt) {
        LARGE_INTEGER delay;
        ULONG semaphore;
        ULONG gp_get;
        delay.QuadPart = -100000LL;
        (void)KeDelayExecutionThread(KernelMode, FALSE, &delay);
        KeMemoryBarrier();
        semaphore = *(volatile ULONG *)((PUCHAR)adapter->graphics_push_page +
                                         OSVGPU_GRAPHICS_SEMA_CPU_OFF + 0x20u);
        gp_get = *(volatile ULONG *)((PUCHAR)adapter->graphics_userd_page +
                                      OSVGPU_USERD_GPGET_OFF);
        if (semaphore == OSVGPU_HOST_SEMA_C && gp_get == next_put) {
            status = STATUS_SUCCESS;
            break;
        }
    }
    osvgpu_wddm_record_qword(L"GraphicsProbeSemaphoreTrace",
        *(volatile ULONG *)((PUCHAR)adapter->graphics_push_page +
                             OSVGPU_GRAPHICS_SEMA_CPU_OFF + 0x20u));
    osvgpu_wddm_record_qword(L"GraphicsProbeGpGetTrace",
        *(volatile ULONG *)((PUCHAR)adapter->graphics_userd_page +
                             OSVGPU_USERD_GPGET_OFF));
    osvgpu_wddm_record_qword(L"GraphicsProbeDwordsTrace", probe_dwords);
    osvgpu_wddm_record_qword(L"GraphicsProbeTargetVaTrace",
                             adapter->graphics_target_gpu_va);
    osvgpu_wddm_record_qword(L"GraphicsProbeFirstWordTrace",
                             *(volatile ULONG *)adapter->graphics_target_page);
    osvgpu_wddm_record_qword(L"GraphicsTargetMarkerTrace",
        ((volatile ULONG *)adapter->graphics_target_page)[0]);
    if (adapter->system_memory_page != NULL) {
        ULONG *error_page = (ULONG *)adapter->system_memory_page;
        osvgpu_wddm_record_qword(L"GraphicsErrorPage0Trace", error_page[0]);
        osvgpu_wddm_record_qword(L"GraphicsErrorPage1Trace", error_page[1]);
        osvgpu_wddm_record_qword(L"GraphicsErrorPage2Trace", error_page[2]);
        osvgpu_wddm_record_qword(L"GraphicsErrorPage3Trace", error_page[3]);
    }
    osvgpu_wddm_record_qword(L"GraphicsTargetSecondDwordTrace",
        ((volatile ULONG *)adapter->graphics_target_page)[1]);
    osvgpu_wddm_record_qword(L"Graphics3DReportWordTrace",
        ((volatile ULONG *)adapter->graphics_target_page)[2]);
    osvgpu_wddm_record_qword(L"GraphicsProbeStatusTrace", status);
    if (NT_SUCCESS(status)) {
        report_status =
            ((volatile ULONG *)adapter->graphics_target_page)[2] ==
                OSVGPU_NV9097_REPORT_MARKER ? STATUS_SUCCESS : STATUS_DATA_ERROR;
        if (NT_SUCCESS(report_status)) {
            ULONG pixel;
            const ULONG *target = (const ULONG *)adapter->graphics_target_page;
            for (pixel = 0; pixel < target_bytes / sizeof(ULONG); ++pixel) {
                if (pixel == 2u)
                    continue;
                if (target[pixel] != 0xffffffffu) {
                    report_status = STATUS_DATA_ERROR;
                    break;
                }
            }
        }
        osvgpu_wddm_record_qword(L"Graphics3DReportReadbackStatusTrace",
                                 report_status);
        if (!NT_SUCCESS(report_status))
            status = report_status;
    }
    if (NT_SUCCESS(status)) {
        adapter->graphics_stage = 13;
        osvgpu_wddm_record_qword(L"GraphicsChannelStageTrace",
                                 adapter->graphics_stage);
        return status;
    }
    adapter->graphics_stage = MAXULONG;
    return status;
}

/* Application-facing ClearRenderTargetView primitive. The caller can name
 * only an allocation tracked by CreateAllocation, and the requested shape
 * must match that allocation exactly. */
static NTSTATUS osvgpu_wddm_submit_graphics_clear(
    osvgpu_wddm_adapter *adapter,
    osvgpu_wddm_allocation *allocation,
    const osvgpu_escape_graphics_clear *request)
{
    uint32_t clear_rgba[4];
    uint32_t push[OSVGPU_NV9097_CLEAR_DWORDS];
    uint32_t fence_push[OSVGPU_HOST_SEMA_DWORDS];
    uint32_t clear_entry[2];
    uint32_t fence_entry[2];
    ULONG capture[9u + OSVGPU_NV9097_CLEAR_DWORDS + 4u];
    ULONGLONG fence_gpu_va;
    PVOID backing;
    size_t clear_dwords = 0;
    ULONG gp_get;
    ULONG gp_put;
    uint32_t next_put;
    ULONG attempt;
    NTSTATUS status;
    ULONGLONG reject_mask = 0;

    if (adapter == NULL) reject_mask |= 1ull << 0;
    if (allocation == NULL) reject_mask |= 1ull << 1;
    if (request == NULL) reject_mask |= 1ull << 2;
    if (allocation != NULL && allocation->magic != OSVGPU_WDDM_ALLOCATION_MAGIC)
        reject_mask |= 1ull << 3;
    if (allocation != NULL && allocation->backing_mdl == NULL)
        reject_mask |= 1ull << 4;
    if (request != NULL && allocation != NULL &&
        request->target_gpu_va != allocation->gpu_virtual_address)
        reject_mask |= 1ull << 5;
    if (request != NULL && allocation != NULL && request->width != allocation->desc.width)
        reject_mask |= 1ull << 6;
    if (request != NULL && allocation != NULL && request->height != allocation->desc.height)
        reject_mask |= 1ull << 7;
    if (request != NULL && allocation != NULL && request->pitch != allocation->desc.pitch)
        reject_mask |= 1ull << 8;
    if (request != NULL && allocation != NULL && request->format != allocation->desc.format)
        reject_mask |= 1ull << 9;
    if (adapter != NULL && adapter->bar0 == NULL) reject_mask |= 1ull << 10;
    if (reject_mask != 0) {
        osvgpu_wddm_record_qword(L"GraphicsClearRejectMaskTrace", reject_mask);
        if (request != NULL)
            osvgpu_wddm_record_qword(L"GraphicsClearRequestVaTrace",
                                     request->target_gpu_va);
        if (allocation != NULL)
            osvgpu_wddm_record_qword(L"GraphicsClearAllocationVaTrace",
                                     allocation->gpu_virtual_address);
        return STATUS_INVALID_PARAMETER;
    }
    status = osvgpu_wddm_setup_graphics_channel(adapter);
    if (!NT_SUCCESS(status))
        return status;
    reject_mask = 0;
    if (adapter->bar0 == NULL) reject_mask |= 1ull << 10;
    if (adapter->graphics_userd_page == NULL) reject_mask |= 1ull << 11;
    if (adapter->graphics_gpfifo_page == NULL)
        reject_mask |= 1ull << 12;
    if (adapter->graphics_push_page == NULL) reject_mask |= 1ull << 13;
    if (adapter->graphics_work_token == 0) reject_mask |= 1ull << 14;
    if (reject_mask != 0) {
        osvgpu_wddm_record_qword(L"GraphicsClearRejectMaskTrace", reject_mask);
        return STATUS_DEVICE_NOT_READY;
    }
    RtlCopyMemory(clear_rgba, request->rgba, sizeof(clear_rgba));
    osvgpu_wddm_record_qword(L"GraphicsClearRgba0BitsTrace", clear_rgba[0]);
    osvgpu_wddm_record_qword(L"GraphicsClearRgba1BitsTrace", clear_rgba[1]);
    osvgpu_wddm_record_qword(L"GraphicsClearRgba2BitsTrace", clear_rgba[2]);
    osvgpu_wddm_record_qword(L"GraphicsClearRgba3BitsTrace", clear_rgba[3]);
    if ((request->format == OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM ?
         osvgpu_encode_nv9097_clear_b8g8r8a8(
            request->target_gpu_va, request->pitch, request->width,
            request->height, clear_rgba, push,
            RTL_NUMBER_OF(push), &clear_dwords) :
         osvgpu_encode_nv9097_clear_r8g8b8a8(
            request->target_gpu_va, request->pitch, request->width,
            request->height, clear_rgba, push,
            RTL_NUMBER_OF(push), &clear_dwords)) != OSVGPU_OK ||
        clear_dwords != RTL_NUMBER_OF(push))
        return STATUS_DEVICE_PROTOCOL_ERROR;

    fence_gpu_va = adapter->graphics_push_gpu_va +
                   OSVGPU_GRAPHICS_SEMA_CPU_OFF + 0x20u;
    if (fence_gpu_va < adapter->graphics_push_gpu_va ||
        fence_gpu_va > MAXULONGLONG - sizeof(ULONG) ||
        (fence_gpu_va >> 32) > 0xffu ||
        osvgpu_encode_graphics_fence(fence_push, fence_entry) != OSVGPU_OK ||
        osvgpu_encode_gpfifo_entry(adapter->graphics_push_gpu_va,
            (uint32_t)clear_dwords, clear_entry) != OSVGPU_OK)
        return STATUS_DEVICE_PROTOCOL_ERROR;
    fence_push[1] = (ULONG)(fence_gpu_va >> 32);
    fence_push[2] = (ULONG)fence_gpu_va;
    if (osvgpu_encode_gpfifo_entry(fence_gpu_va,
            OSVGPU_HOST_SEMA_DWORDS, fence_entry) != OSVGPU_OK)
        return STATUS_DEVICE_PROTOCOL_ERROR;

    gp_get = *(volatile ULONG *)((PUCHAR)adapter->graphics_userd_page +
                                  OSVGPU_USERD_GPGET_OFF);
    gp_put = *(volatile ULONG *)((PUCHAR)adapter->graphics_userd_page +
                                  OSVGPU_USERD_GPPUT_OFF);
    if (osvgpu_gpfifo_ring_reserve(gp_put, gp_get,
            OSVGPU_CHANNEL_ENTRIES, 2, &next_put) != OSVGPU_OK)
        return STATUS_DEVICE_BUSY;

    capture[0] = 0x5047564fu;
    capture[1] = 1u;
    capture[2] = (ULONG)clear_dwords;
    capture[3] = 2u;
    capture[4] = gp_get;
    capture[5] = gp_put;
    capture[6] = next_put;
    capture[7] = (ULONG)adapter->graphics_push_gpu_va;
    capture[8] = (ULONG)(adapter->graphics_push_gpu_va >> 32);
    RtlCopyMemory(&capture[9], push, clear_dwords * sizeof(ULONG));
    RtlCopyMemory(&capture[9u + clear_dwords], clear_entry,
                  sizeof(clear_entry));
    RtlCopyMemory(&capture[11u + clear_dwords], fence_entry,
                  sizeof(fence_entry));
    osvgpu_wddm_record_binary(L"GraphicsClearPacketCapture", capture,
                              sizeof(capture));

    *(volatile ULONG *)((PUCHAR)adapter->graphics_push_page +
        OSVGPU_GRAPHICS_SEMA_CPU_OFF + 0x20u) = 0;
    RtlCopyMemory(adapter->graphics_push_page, push,
                  clear_dwords * sizeof(ULONG));
    RtlCopyMemory((PUCHAR)adapter->graphics_push_page +
        OSVGPU_GRAPHICS_SEMA_CPU_OFF + 0x20u, fence_push,
        sizeof(fence_push));
    RtlCopyMemory((PUCHAR)adapter->graphics_gpfifo_page +
        ((SIZE_T)gp_put * sizeof(ULONGLONG)), clear_entry,
        sizeof(clear_entry));
    RtlCopyMemory((PUCHAR)adapter->graphics_gpfifo_page +
        ((SIZE_T)((gp_put + 1u) % OSVGPU_CHANNEL_ENTRIES) *
            sizeof(ULONGLONG)), fence_entry, sizeof(fence_entry));
    KeMemoryBarrier();
    *(volatile ULONG *)((PUCHAR)adapter->graphics_userd_page +
        OSVGPU_USERD_GPPUT_OFF) = next_put;
    KeMemoryBarrier();
    WRITE_REGISTER_ULONG((PULONG)((PUCHAR)adapter->bar0 +
        OSVGPU_USERMODE_DOORBELL), adapter->graphics_work_token);

    status = STATUS_IO_TIMEOUT;
    for (attempt = 0; attempt < 200; ++attempt) {
        LARGE_INTEGER delay;
        ULONG semaphore;
        delay.QuadPart = -100000LL;
        (void)KeDelayExecutionThread(KernelMode, FALSE, &delay);
        KeMemoryBarrier();
        semaphore = *(volatile ULONG *)((PUCHAR)adapter->graphics_push_page +
            OSVGPU_GRAPHICS_SEMA_CPU_OFF + 0x20u);
        gp_get = *(volatile ULONG *)((PUCHAR)adapter->graphics_userd_page +
            OSVGPU_USERD_GPGET_OFF);
        if (semaphore == OSVGPU_HOST_SEMA_C && gp_get == next_put) {
            status = STATUS_SUCCESS;
            break;
        }
    }
    backing = MmGetSystemAddressForMdlSafe(allocation->backing_mdl,
                                           NormalPagePriority);
    osvgpu_wddm_record_qword(L"GraphicsClearStatusTrace", status);
    osvgpu_wddm_record_qword(L"GraphicsClearSemaphoreTrace",
        *(volatile ULONG *)((PUCHAR)adapter->graphics_push_page +
            OSVGPU_GRAPHICS_SEMA_CPU_OFF + 0x20u));
    osvgpu_wddm_record_qword(L"GraphicsClearGpGetTrace", gp_get);
    if (!NT_SUCCESS(status))
        return status;
    if (backing == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    osvgpu_wddm_record_qword(L"GraphicsClearFirstPixelTrace",
                             *(volatile ULONG *)backing);
    return STATUS_SUCCESS;
}

static NTSTATUS osvgpu_wddm_setup_ce_channel(osvgpu_wddm_adapter *adapter)
{
    osvgpu_alloc_tsg tsg = {0};
    osvgpu_alloc_channel channel = {0};
    osvgpu_schedule schedule = {0};
    osvgpu_alloc_ce copy = {0};
    NTSTATUS status;

    if (adapter->rpc_poisoned)
        return STATUS_DEVICE_PROTOCOL_ERROR;
    osvgpu_wddm_record_qword(L"CeSetupStageTrace", adapter->ce_stage);
    if (adapter->ce_stage == 0) {
        tsg.h_client = 0xc1d00001u;
        tsg.h_parent = 0xc1d10001u;
        tsg.h_object = OSVGPU_CE_TSG_H_OBJECT;
        tsg.h_class = OSVGPU_KEPLER_CHANNEL_GROUP_A;
        tsg.h_vaspace = OSVGPU_VAS_H_OBJECT;
        if (osvgpu_encode_alloc_ce_tsg(adapter->message_page, PAGE_SIZE,
                                       &tsg, 14) != OSVGPU_OK)
            return STATUS_DATA_ERROR;
        KeMemoryBarrier();
        status = osvgpu_wddm_rpc_exchange(adapter, OSVGPU_FN_ALLOC_OBJECT,
                                          OSVGPU_ALLOC_OBJECT_MESSAGE, 14);
        if (!NT_SUCCESS(status))
            return status;
        adapter->ce_stage = 1;
    }
    if (adapter->ce_stage == 1) {
        status = osvgpu_wddm_alloc_system_page(adapter,
                                               &adapter->ce_userd_page,
                                               OSVGPU_CE_USERD_H_MEMORY, 15);
        if (!NT_SUCCESS(status))
            return status;
        adapter->ce_stage = 2;
    }
    if (adapter->ce_stage == 2) {
        status = osvgpu_wddm_alloc_system_page(adapter,
                                               &adapter->ce_gpfifo_page,
                                               OSVGPU_CE_GPFIFO_H_MEMORY, 16);
        if (!NT_SUCCESS(status))
            return status;
        adapter->ce_stage = 3;
    }
    if (adapter->ce_stage == 3) {
        status = osvgpu_wddm_map_system_page(adapter,
                                             OSVGPU_CE_GPFIFO_H_MEMORY,
                                             OSVGPU_CE_VIRT_H_MEMORY,
                                             OSVGPU_CE_GPFIFO_GPU_OFFSET,
                                             17, 18);
        if (!NT_SUCCESS(status))
            return status;
        adapter->ce_stage = 4;
    }
    if (adapter->ce_stage == 4) {
        channel.h_client = 0xc1d00001u;
        channel.h_parent = OSVGPU_CE_TSG_H_OBJECT;
        channel.h_object = OSVGPU_CE_CHANNEL_H_OBJECT;
        channel.h_class = OSVGPU_AMPERE_CHANNEL_GPFIFO_A;
        channel.h_object_error = OSVGPU_NOTIFIER_H_CTX;
        channel.gp_fifo_offset = OSVGPU_CE_GPFIFO_GPU_OFFSET;
        channel.gp_fifo_entries = OSVGPU_CHANNEL_ENTRIES;
        channel.flags = OSVGPU_CHANNEL_FLAGS;
        channel.h_context_share = 0;
        channel.h_userd = OSVGPU_CE_USERD_H_MEMORY;
        channel.engine_type = OSVGPU_ENGINE_TYPE_COPY0;
        if (osvgpu_encode_alloc_ce_channel(adapter->message_page, PAGE_SIZE,
                                           &channel, 19) != OSVGPU_OK)
            return STATUS_DATA_ERROR;
        KeMemoryBarrier();
        status = osvgpu_wddm_rpc_exchange(adapter,
                                          OSVGPU_FN_ALLOC_CHANNEL_DMA,
                                          OSVGPU_CHANNEL_MESSAGE, 19);
        if (!NT_SUCCESS(status))
            return status;
        adapter->ce_stage = 5;
    }
    if (adapter->ce_stage == 5) {
        schedule.h_client = 0xc1d00001u;
        schedule.h_object = OSVGPU_CE_CHANNEL_H_OBJECT;
        schedule.cmd = OSVGPU_CTRL_CMD_GPFIFO_SCHEDULE;
        schedule.b_enable = 1;
        if (osvgpu_encode_ce_schedule(adapter->message_page, PAGE_SIZE,
                                      &schedule, 20) != OSVGPU_OK)
            return STATUS_DATA_ERROR;
        KeMemoryBarrier();
        status = osvgpu_wddm_rpc_exchange(adapter,
                                          OSVGPU_FN_CTRL_GPFIFO_SCHEDULE,
                                          OSVGPU_SCHEDULE_MESSAGE, 20);
        if (!NT_SUCCESS(status))
            return status;
        adapter->ce_stage = 6;
    }
    if (adapter->ce_stage == 6) {
        status = osvgpu_wddm_query_work_token(adapter, OSVGPU_CE_CHANNEL_H_OBJECT,
            osvgpu_encode_ce_work_token, 21, 0xffu, &adapter->ce_work_token);
        if (!NT_SUCCESS(status))
            return status;
        adapter->ce_stage = 7;
    }
    if (adapter->ce_stage == 7) {
        status = osvgpu_wddm_alloc_system_page(adapter,
                                               &adapter->ce_push_page,
                                               OSVGPU_CE_PUSH_H_MEMORY, 22);
        if (!NT_SUCCESS(status))
            return status;
        adapter->ce_stage = 8;
    }
    if (adapter->ce_stage == 8) {
        status = osvgpu_wddm_map_system_page(adapter, OSVGPU_CE_PUSH_H_MEMORY,
                                             OSVGPU_CE_PUSH_VIRT_H_MEMORY,
                                             OSVGPU_CE_PUSH_GPU_OFFSET,
                                             23, 24);
        if (!NT_SUCCESS(status))
            return status;
        adapter->ce_stage = 9;
    }
    if (adapter->ce_stage == 9) {
        copy.h_client = 0xc1d00001u;
        copy.h_parent = OSVGPU_CE_CHANNEL_H_OBJECT;
        copy.h_object = OSVGPU_CE_COPY_H_OBJECT;
        copy.h_class = OSVGPU_AMPERE_DMA_COPY_B;
        copy.version = OSVGPU_CE_COPY_VERSION;
        copy.engine_instance = OSVGPU_CE_COPY_ENGINE;
        if (osvgpu_encode_alloc_ce(adapter->message_page, PAGE_SIZE,
                                   &copy, 25) != OSVGPU_OK)
            return STATUS_DATA_ERROR;
        KeMemoryBarrier();
        status = osvgpu_wddm_rpc_exchange(adapter, OSVGPU_FN_ALLOC_OBJECT,
                                          OSVGPU_ALLOC_OBJECT_MESSAGE, 25);
        if (!NT_SUCCESS(status))
            return status;
        adapter->ce_stage = 10;
    }
    return STATUS_SUCCESS;
}

/* Bring up a channel on the NVENC0 engine and allocate the video encoder
 * class on it, in the same order as the COPY0 channel. A host refusal
 * leaves the stage where it stopped and is not fatal to device start. */
static NTSTATUS osvgpu_wddm_setup_nvenc_channel(osvgpu_wddm_adapter *adapter)
{
    osvgpu_alloc_tsg tsg = {0};
    osvgpu_alloc_channel channel = {0};
    osvgpu_schedule schedule = {0};
    osvgpu_alloc_nvenc nvenc = {0};
    ULONG sequence;
    NTSTATUS status = STATUS_SUCCESS;

    if (adapter == NULL || adapter->rpc_poisoned || adapter->message_page == NULL)
        return STATUS_DEVICE_NOT_READY;
#define OSVGPU_NVENC_STEP(function, message_bytes) \
    do { \
        KeMemoryBarrier(); \
        status = osvgpu_wddm_rpc_exchange(adapter, function, message_bytes, sequence); \
        if (!NT_SUCCESS(status)) goto nvenc_done; \
    } while (0)
#define OSVGPU_NVENC_ENCODE(expression) \
    do { \
        if ((expression) != OSVGPU_OK) { status = STATUS_DATA_ERROR; goto nvenc_done; } \
    } while (0)

    if (adapter->nvenc_stage == 0) {
        tsg.h_client = 0xc1d00001u;
        tsg.h_parent = 0xc1d10001u;
        tsg.h_object = OSVGPU_NVENC_TSG_H_OBJECT;
        tsg.h_class = OSVGPU_KEPLER_CHANNEL_GROUP_A;
        tsg.h_vaspace = OSVGPU_VAS_H_OBJECT;
        sequence = osvgpu_wddm_next_rpc_sequence(adapter);
        OSVGPU_NVENC_ENCODE(osvgpu_encode_alloc_nvenc_tsg(
            adapter->message_page, PAGE_SIZE, &tsg, sequence));
        OSVGPU_NVENC_STEP(OSVGPU_FN_ALLOC_OBJECT, OSVGPU_ALLOC_OBJECT_MESSAGE);
        adapter->nvenc_stage = 1;
    }
    if (adapter->nvenc_stage == 1) {
        sequence = osvgpu_wddm_next_rpc_sequence(adapter);
        status = osvgpu_wddm_alloc_system_page(adapter, &adapter->nvenc_userd_page,
            OSVGPU_NVENC_USERD_H_MEMORY, sequence);
        if (!NT_SUCCESS(status)) goto nvenc_done;
        adapter->nvenc_stage = 2;
    }
    if (adapter->nvenc_stage == 2) {
        sequence = osvgpu_wddm_next_rpc_sequence(adapter);
        status = osvgpu_wddm_alloc_system_page(adapter, &adapter->nvenc_gpfifo_page,
            OSVGPU_NVENC_GPFIFO_H_MEMORY, sequence);
        if (!NT_SUCCESS(status)) goto nvenc_done;
        adapter->nvenc_stage = 3;
    }
    if (adapter->nvenc_stage == 3) {
        status = osvgpu_wddm_map_dynamic_system_page(adapter,
            OSVGPU_NVENC_GPFIFO_H_MEMORY, OSVGPU_NVENC_GPFIFO_VIRT_H_MEMORY,
            &adapter->nvenc_gpfifo_gpu_va);
        if (!NT_SUCCESS(status)) goto nvenc_done;
        adapter->nvenc_stage = 4;
    }
    if (adapter->nvenc_stage == 4) {
        sequence = osvgpu_wddm_next_rpc_sequence(adapter);
        status = osvgpu_wddm_alloc_system_page(adapter, &adapter->nvenc_push_page,
            OSVGPU_NVENC_PUSH_H_MEMORY, sequence);
        if (!NT_SUCCESS(status)) goto nvenc_done;
        adapter->nvenc_stage = 5;
    }
    if (adapter->nvenc_stage == 5) {
        status = osvgpu_wddm_map_dynamic_system_page(adapter,
            OSVGPU_NVENC_PUSH_H_MEMORY, OSVGPU_NVENC_PUSH_VIRT_H_MEMORY,
            &adapter->nvenc_push_gpu_va);
        if (!NT_SUCCESS(status)) goto nvenc_done;
        adapter->nvenc_stage = 6;
    }
    if (adapter->nvenc_stage == 6) {
        channel.h_client = 0xc1d00001u;
        channel.h_parent = OSVGPU_NVENC_TSG_H_OBJECT;
        channel.h_object = OSVGPU_NVENC_CHANNEL_H_OBJECT;
        channel.h_class = OSVGPU_AMPERE_CHANNEL_GPFIFO_A;
        channel.h_object_error = OSVGPU_NOTIFIER_H_CTX;
        channel.gp_fifo_offset = adapter->nvenc_gpfifo_gpu_va;
        channel.gp_fifo_entries = OSVGPU_CHANNEL_ENTRIES;
        channel.flags = OSVGPU_CHANNEL_FLAGS;
        channel.h_userd = OSVGPU_NVENC_USERD_H_MEMORY;
        channel.engine_type = OSVGPU_ENGINE_TYPE_NVENC0;
        sequence = osvgpu_wddm_next_rpc_sequence(adapter);
        OSVGPU_NVENC_ENCODE(osvgpu_encode_alloc_nvenc_channel(
            adapter->message_page, PAGE_SIZE, &channel, sequence));
        OSVGPU_NVENC_STEP(OSVGPU_FN_ALLOC_CHANNEL_DMA, OSVGPU_CHANNEL_MESSAGE);
        adapter->nvenc_stage = 7;
    }
    if (adapter->nvenc_stage == 7) {
        schedule.h_client = 0xc1d00001u;
        schedule.h_object = OSVGPU_NVENC_CHANNEL_H_OBJECT;
        schedule.cmd = OSVGPU_CTRL_CMD_GPFIFO_SCHEDULE;
        schedule.b_enable = 1;
        sequence = osvgpu_wddm_next_rpc_sequence(adapter);
        OSVGPU_NVENC_ENCODE(osvgpu_encode_nvenc_schedule(
            adapter->message_page, PAGE_SIZE, &schedule, sequence));
        OSVGPU_NVENC_STEP(OSVGPU_FN_CTRL_GPFIFO_SCHEDULE, OSVGPU_SCHEDULE_MESSAGE);
        adapter->nvenc_stage = 8;
    }
    if (adapter->nvenc_stage == 8) {
        /* NVENC0 carries the runlist in the upper bits, e.g. 0x40021. */
        status = osvgpu_wddm_query_work_token(adapter, OSVGPU_NVENC_CHANNEL_H_OBJECT,
            osvgpu_encode_nvenc_work_token, osvgpu_wddm_next_rpc_sequence(adapter),
            (ULONG)-1, &adapter->nvenc_work_token);
        if (!NT_SUCCESS(status))
            goto nvenc_done;
        adapter->nvenc_stage = 9;
    }
    if (adapter->nvenc_stage == 9) {
        nvenc.h_client = 0xc1d00001u;
        nvenc.h_parent = OSVGPU_NVENC_CHANNEL_H_OBJECT;
        nvenc.h_object = OSVGPU_NVENC_H_OBJECT;
        nvenc.h_class = OSVGPU_NVC9B7_VIDEO_ENCODER;
        nvenc.size = OSVGPU_NVENC_PARAM_LEN;
        sequence = osvgpu_wddm_next_rpc_sequence(adapter);
        OSVGPU_NVENC_ENCODE(osvgpu_encode_alloc_nvenc(
            adapter->message_page, PAGE_SIZE, &nvenc, sequence));
        OSVGPU_NVENC_STEP(OSVGPU_FN_ALLOC_OBJECT, OSVGPU_ALLOC_OBJECT_MESSAGE);
        adapter->nvenc_stage = 10;
    }
nvenc_done:
#undef OSVGPU_NVENC_STEP
#undef OSVGPU_NVENC_ENCODE
    osvgpu_wddm_record_qword(L"NvencSetupStageTrace", adapter->nvenc_stage);
    osvgpu_wddm_record_qword(L"NvencSetupStatusTrace", (ULONG)status);
    osvgpu_wddm_record_qword(L"NvencSetupHostResultTrace",
        *(volatile ULONG *)((PUCHAR)adapter->message_page + 16));
    osvgpu_wddm_record_qword(L"NvencWorkTokenTrace", adapter->nvenc_work_token);
    osvgpu_wddm_record_qword(L"NvencGpfifoGpuVaTrace", adapter->nvenc_gpfifo_gpu_va);
    osvgpu_wddm_record_qword(L"NvencPushGpuVaTrace", adapter->nvenc_push_gpu_va);
    return status;
}

/* Prove the NVENC0 channel executes: two host semaphore releases around a
 * SET_OBJECT of the encoder class must both land in the push page. */
static NTSTATUS osvgpu_wddm_probe_nvenc_channel(osvgpu_wddm_adapter *adapter)
{
    uint32_t push[OSVGPU_NVENC_PROBE_DWORDS];
    uint32_t gp[2];
    ULONG gp_get, gp_put, first = 0, second = 0, attempt;
    uint32_t next_put;
    NTSTATUS status = STATUS_IO_TIMEOUT;

    if (adapter->nvenc_stage != 10 || adapter->bar0 == NULL ||
        adapter->nvenc_userd_page == NULL || adapter->nvenc_gpfifo_page == NULL ||
        adapter->nvenc_push_page == NULL)
        return STATUS_DEVICE_NOT_READY;
    gp_get = *(volatile ULONG *)((PUCHAR)adapter->nvenc_userd_page + OSVGPU_USERD_GPGET_OFF);
    gp_put = *(volatile ULONG *)((PUCHAR)adapter->nvenc_userd_page + OSVGPU_USERD_GPPUT_OFF);
    if (gp_get != gp_put || osvgpu_gpfifo_ring_reserve(gp_put, gp_get,
            OSVGPU_CHANNEL_ENTRIES, 1, &next_put) != OSVGPU_OK)
        return STATUS_DEVICE_BUSY;
    if (osvgpu_encode_nvenc_probe(push, gp, adapter->nvenc_push_gpu_va) != OSVGPU_OK)
        return STATUS_DATA_ERROR;
    RtlZeroMemory(adapter->nvenc_push_page, PAGE_SIZE);
    RtlCopyMemory(adapter->nvenc_push_page, push, sizeof(push));
    RtlCopyMemory((PUCHAR)adapter->nvenc_gpfifo_page + (SIZE_T)gp_put * sizeof(gp),
                  gp, sizeof(gp));
    KeMemoryBarrier();
    *(volatile ULONG *)((PUCHAR)adapter->nvenc_userd_page + OSVGPU_USERD_GPPUT_OFF) = next_put;
    KeMemoryBarrier();
    WRITE_REGISTER_ULONG((PULONG)((PUCHAR)adapter->bar0 + OSVGPU_USERMODE_DOORBELL),
                         adapter->nvenc_work_token);
    for (attempt = 0; attempt < 200; ++attempt) {
        LARGE_INTEGER delay;
        delay.QuadPart = -100000LL;
        (void)KeDelayExecutionThread(KernelMode, FALSE, &delay);
        KeMemoryBarrier();
        first = *(volatile ULONG *)((PUCHAR)adapter->nvenc_push_page + OSVGPU_NVENC_PROBE_SEMA0_OFF);
        second = *(volatile ULONG *)((PUCHAR)adapter->nvenc_push_page + OSVGPU_NVENC_PROBE_SEMA1_OFF);
        if (first == OSVGPU_NVENC_PROBE_SEMA0 && second == OSVGPU_NVENC_PROBE_SEMA1) {
            status = STATUS_SUCCESS;
            break;
        }
    }
    adapter->nvenc_probe_passed = NT_SUCCESS(status);
    osvgpu_wddm_record_qword(L"NvencProbeMarkersTrace", ((ULONGLONG)second << 32) | first);
    osvgpu_wddm_record_qword(L"NvencProbeGpGetTrace",
        *(volatile ULONG *)((PUCHAR)adapter->nvenc_userd_page + OSVGPU_USERD_GPGET_OFF));
    osvgpu_wddm_record_qword(L"NvencProbeStatusTrace", (ULONG)status);
    return status;
}

static NTSTATUS osvgpu_wddm_run_copy_locked(osvgpu_wddm_adapter *adapter,
                                     ULONGLONG source_va,
                                     const VOID *expected, VOID *actual_output,
                                     ULONG bytes)
{
    uint32_t dma[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];
    ULONG actual[4] = {0};
    ULONG semaphore;
    ULONG attempt;
    ULONG gp_get, gp_put;
    uint32_t next_put;

    if (expected == NULL || actual_output == NULL || bytes == 0 ||
        bytes > PAGE_SIZE || (bytes & 3u) != 0)
        return STATUS_INVALID_PARAMETER;
    if (adapter->ce_stage != 10 || !adapter->ce_work_token || adapter->bar0 == NULL ||
        adapter->ce_userd_page == NULL || adapter->ce_gpfifo_page == NULL ||
        adapter->ce_push_page == NULL || adapter->system_memory_page == NULL ||
        adapter->destination_page == NULL)
        return STATUS_DEVICE_NOT_READY;
    if (adapter->rpc_poisoned)
        return STATUS_DEVICE_PROTOCOL_ERROR;
    /* The fixed pushbuffer and semaphore are shared by all synchronous
     * copies. Reserve one entry only when the previous submission is drained. */
    gp_get = *(volatile ULONG *)((PUCHAR)adapter->ce_userd_page +
                                  OSVGPU_USERD_GPGET_OFF);
    gp_put = *(volatile ULONG *)((PUCHAR)adapter->ce_userd_page +
                                  OSVGPU_USERD_GPPUT_OFF);
    if (gp_get != gp_put || osvgpu_gpfifo_ring_reserve(gp_put, gp_get,
            OSVGPU_CHANNEL_ENTRIES, 1, &next_put) != OSVGPU_OK)
        return STATUS_DEVICE_BUSY;

    RtlZeroMemory(adapter->destination_page, PAGE_SIZE);
    /* A copy from another address must not be able to pass by reading the
     * system page: give that page bytes the caller does not expect. */
    if (source_va == adapter->system_gpu_va)
        RtlCopyMemory(adapter->system_memory_page, expected, bytes);
    else
        RtlFillMemory(adapter->system_memory_page, PAGE_SIZE, 0xee);
    if (osvgpu_encode_ce_dma_copy(dma, gp, source_va,
                                  adapter->destination_gpu_va,
                                  bytes,
                                  OSVGPU_CE_DMA_SEMA_C) != OSVGPU_OK)
        return STATUS_DATA_ERROR;

    /* The copy packet binds the CE object itself. The first entry can
     * therefore use the initial producer slot, like every later copy. */
    RtlCopyMemory((PUCHAR)adapter->ce_push_page + OSVGPU_CE_DMA_OFF,
                  dma, sizeof(dma));
    RtlCopyMemory((PUCHAR)adapter->ce_gpfifo_page +
                      (SIZE_T)gp_put * sizeof(gp),
                  gp, sizeof(gp));
    /* Clear the old completion before reusing its semaphore address so a
     * matching prior value cannot make this submission look complete. */
    *(volatile ULONG *)((PUCHAR)adapter->ce_push_page +
                        OSVGPU_CE_DMA_SEMA_CPU) = 0;
    KeMemoryBarrier();
    *(volatile ULONG *)((PUCHAR)adapter->ce_userd_page + OSVGPU_USERD_GPPUT_OFF) =
        next_put;
    KeMemoryBarrier();

    WRITE_REGISTER_ULONG((PULONG)((PUCHAR)adapter->bar0 +
                         OSVGPU_USERMODE_DOORBELL), adapter->ce_work_token);
    for (attempt = 0; attempt < 200; ++attempt) {
        LARGE_INTEGER delay;
        delay.QuadPart = -100000LL;
        (void)KeDelayExecutionThread(KernelMode, FALSE, &delay);
        KeMemoryBarrier();
        RtlCopyMemory(actual, adapter->destination_page,
                      min(bytes, sizeof(actual)));
        semaphore = *(volatile ULONG *)((PUCHAR)adapter->ce_push_page +
                                        OSVGPU_CE_DMA_SEMA_CPU);
        /* Prefer to return with the ring ready for another copy. If GET
         * lags until the last poll, the data and semaphore still prove this
         * copy completed. The admission check protects reuse until GET catches up. */
        if (semaphore == OSVGPU_CE_DMA_SEMA_C &&
            (attempt == 199 || *(volatile ULONG *)((PUCHAR)adapter->ce_userd_page +
                OSVGPU_USERD_GPGET_OFF) == next_put) &&
            RtlCompareMemory(adapter->destination_page, expected, bytes) == bytes) {
            RtlCopyMemory(actual_output, adapter->destination_page, bytes);
            adapter->copy_complete = TRUE;
            osvgpu_wddm_record_copy_trace(expected, actual, semaphore,
                                          STATUS_SUCCESS);
            return STATUS_SUCCESS;
        }
    }
    osvgpu_wddm_poison_rpc(adapter, OSVGPU_RPC_POISONED_COPY, 0, 0, 0);
    osvgpu_wddm_record_copy_trace(expected, actual, semaphore,
                                  STATUS_IO_TIMEOUT);
    return STATUS_IO_TIMEOUT;
}

static NTSTATUS osvgpu_wddm_run_copy(osvgpu_wddm_adapter *adapter,
    const VOID *expected, VOID *output, ULONG bytes)
{
    if (InterlockedCompareExchange(&adapter->ce_busy, 1, 0) != 0)
        return STATUS_DEVICE_BUSY;
    const NTSTATUS status = osvgpu_wddm_run_copy_locked(adapter,
        adapter->system_gpu_va, expected, output, bytes);
    InterlockedExchange(&adapter->ce_busy, 0);
    return status;
}

/* This virtual output has a software raster clock. At its vblank, latch
 * any armed flip and report the address now scanned, at the adapter's
 * synchronization level. The OS expects that address even while the source
 * is not visible. */
static BOOLEAN osvgpu_wddm_report_vsync(PVOID context)
{
    osvgpu_wddm_adapter *adapter = context;
    DXGKARGCB_NOTIFY_INTERRUPT_DATA interrupt_data;
    if (adapter->dxgk.DxgkCbNotifyInterrupt == NULL)
        return FALSE;
    RtlZeroMemory(&interrupt_data, sizeof(interrupt_data));
    interrupt_data.InterruptType = DXGK_INTERRUPT_CRTC_VSYNC;
    interrupt_data.CrtcVsync.VidPnTargetId = 0;
    if (osvgpu_wddm_flip_latch_vblank(&adapter->flip_latch,
                                      &adapter->primary_binding))
        InterlockedIncrement(&adapter->flip_latch_count);
    interrupt_data.CrtcVsync.PhysicalAddress.QuadPart =
        osvgpu_wddm_primary_offset(&adapter->primary_binding);
    adapter->dxgk.DxgkCbNotifyInterrupt(adapter->dxgk.DeviceHandle,
                                        &interrupt_data);
    InterlockedIncrement(&adapter->vsync_report_count);
    return TRUE;
}

#ifndef OSVGPU_INTERNAL_VSYNC_ONESHOT
#define OSVGPU_INTERNAL_VSYNC_ONESHOT 0
#endif

/* Called with vsync_lock held for an active target. */
static VOID osvgpu_wddm_arm_vsync(osvgpu_wddm_adapter *adapter)
{
    ULONG64 qpc_time;
    ULONGLONG now = KeQueryInterruptTimePrecise(&qpc_time);
    ULONGLONG period = adapter->display_frame_period;
    ULONGLONG blank_start =
        (period * adapter->display_active_lines + adapter->display_total_lines - 1) /
        adapter->display_total_lines;
    ULONGLONG delay = (blank_start + period - now % period) % period;

    if (delay == 0)
        delay = period;
    adapter->vsync_next_report = now + delay;
    (void)ExSetTimer(adapter->vsync_timer, -(LONG64)delay,
        OSVGPU_INTERNAL_VSYNC_ONESHOT ? 0 : period, NULL);
}

static VOID osvgpu_wddm_vsync_timer(PEX_TIMER timer, PVOID context)
{
    osvgpu_wddm_adapter *adapter = context;
    BOOLEAN reported = FALSE;
    KIRQL old_irql;
    ULONG64 qpc_time;
    ULONGLONG now;
    NTSTATUS status;

    /* Hold the gate through the notification and DPC request so disable
     * cannot return while a report is still being delivered. */
    KeAcquireSpinLock(&adapter->vsync_lock, &old_irql);
    now = KeQueryInterruptTimePrecise(&qpc_time);
    if (timer == adapter->vsync_timer && adapter->vsync_enabled &&
        adapter->display_mode_active && now >= adapter->vsync_next_report &&
        adapter->dxgk.DxgkCbSynchronizeExecution != NULL) {
        /* Coalesce late callbacks and reject an old expiry delivered
         * before the newly armed deadline after disable/re-enable. */
        adapter->vsync_next_report = now + adapter->display_frame_period -
            (now - adapter->vsync_next_report) % adapter->display_frame_period;
#if OSVGPU_INTERNAL_VSYNC_ONESHOT
        /* Anchor each expiry to the raster so periodic timer jitter cannot
         * put the next callback on the early side of its report deadline. */
        (void)ExSetTimer(timer, -(LONG64)(adapter->vsync_next_report - now), 0, NULL);
#endif
        status = adapter->dxgk.DxgkCbSynchronizeExecution(
            adapter->dxgk.DeviceHandle, osvgpu_wddm_report_vsync, adapter,
            0, &reported);
        InterlockedExchange(&adapter->vsync_notify_status, status);
        InterlockedExchange(&adapter->vsync_callback_ran, reported ? 1 : 0);
        if (NT_SUCCESS(status) && reported &&
            adapter->dxgk.DxgkCbQueueDpc != NULL)
            (void)adapter->dxgk.DxgkCbQueueDpc(adapter->dxgk.DeviceHandle);
    }
    KeReleaseSpinLock(&adapter->vsync_lock, old_irql);
}

#if OSVGPU_DIAGNOSTIC_DISPLAY_LOG
static VOID osvgpu_wddm_display_log_call(osvgpu_wddm_adapter *adapter, ULONG kind,
    NTSTATUS status, ULONG arg0, ULONG arg1, const VOID *allocation, ULONGLONG address);
#endif

static VOID osvgpu_wddm_stop_vsync(osvgpu_wddm_adapter *adapter)
{
    KIRQL old_irql;
    PEX_TIMER timer;

    KeAcquireSpinLock(&adapter->vsync_lock, &old_irql);
    adapter->vsync_enabled = 0;
    adapter->display_mode_active = 0;
    adapter->display_frame_period = 0;
    adapter->display_source_visible = FALSE;
    osvgpu_wddm_flip_cancel(&adapter->flip_latch);
    osvgpu_wddm_primary_publish(&adapter->primary_binding, NULL, 0);
    timer = adapter->vsync_timer;
    adapter->vsync_timer = NULL;
    KeReleaseSpinLock(&adapter->vsync_lock, old_irql);
#if OSVGPU_DIAGNOSTIC_DISPLAY_LOG
    osvgpu_wddm_display_log_call(adapter, OSVGPU_DISPLAY_LOG_STOP, STATUS_SUCCESS,
                                 0, 0, NULL, 0);
#endif
    if (timer != NULL)
        (void)ExDeleteTimer(timer, TRUE, TRUE, NULL);
}

static VOID osvgpu_wddm_record_vsync(osvgpu_wddm_adapter *adapter)
{
    osvgpu_wddm_record_qword(L"VsyncEnabledTrace", adapter->vsync_enabled);
    osvgpu_wddm_record_qword(L"VsyncReportCountTrace", adapter->vsync_report_count);
    osvgpu_wddm_record_qword(L"VsyncNotifyStatusTrace", (ULONG)adapter->vsync_notify_status);
    osvgpu_wddm_record_qword(L"VsyncCallbackRanTrace", adapter->vsync_callback_ran);
    osvgpu_wddm_record_qword(L"FlipArmCountTrace", adapter->flip_arm_count);
    osvgpu_wddm_record_qword(L"FlipLatchCountTrace", adapter->flip_latch_count);
}

/* The mode that matches the POST framebuffer, so that the copy into it is not
 * scaled. Without one, or at a size we do not offer, the first mode. */
static const osvgpu_wddm_display_mode *osvgpu_wddm_preferred_mode(
    const osvgpu_wddm_adapter *adapter)
{
    const osvgpu_wddm_display_mode *mode = NULL;
    if (adapter != NULL && adapter->post.info.Width != 0)
        mode = osvgpu_wddm_find_display_mode(adapter->post.info.Width,
                                             adapter->post.info.Height);
    return mode != NULL ? mode : &osvgpu_wddm_display_modes[0];
}

/* The pixel rate of the EDID's detailed timing for the preferred mode. The
 * first mode keeps its 40 MHz; the others round to the EDID's 10 kHz units. */
static ULONGLONG osvgpu_wddm_edid_pixel_rate(
    const osvgpu_wddm_display_mode *mode)
{
    if (mode == &osvgpu_wddm_display_modes[0])
        return OSVGPU_EDID_PIXEL_RATE;
    return (osvgpu_wddm_pixel_rate(mode) + 5000u) / 10000u * 10000u;
}

#include "osvgpu_wddm_ramfb.inc"

/* The boot framebuffer (osvgpu_wddm_post.inc). The thread looks about 30
 * times a second. It copies when the GPU has finished a Present to a primary
 * or a flip was made since its last copy. DWM on this adapter presents by blt
 * into one primary, not by flipping. With nothing new it reads the primary at
 * every eighth look, for drawing that reaches it some other way, and, once
 * such a read finds the picture unchanged, at every thirtieth. */
#define OSVGPU_WDDM_POST_PERIOD_100NS 333333ll
/* While copies come from a cached surface. A wait counts from where it begins,
 * so after such a copy the thread waits only what the copy left of this period,
 * and never less than the second figure: with Windows' 15.6 ms clock a copy of
 * up to about 20 ms and its wait then end on the second tick. This period ends
 * there too, the longer one on the third. */
#define OSVGPU_WDDM_POST_CACHED_PERIOD_100NS 300000ll
#define OSVGPU_WDDM_POST_MIN_WAIT_100NS 100000ll
#define OSVGPU_WDDM_POST_IDLE_TICKS 8u
#define OSVGPU_WDDM_POST_STATIC_TICKS 30u

/* A linear 32-bit surface the framebuffer copy can read. */
static BOOLEAN osvgpu_wddm_post_readable(const osvgpu_wddm_allocation *picture)
{
    return picture != NULL &&
        picture->magic == OSVGPU_WDDM_ALLOCATION_MAGIC &&
        picture->backing_system_address != NULL &&
        picture->desc.width != 0 &&
        picture->desc.width <= OSVGPU_WDDM_POST_MAX_DIMENSION &&
        picture->desc.height != 0 &&
        picture->desc.height <= OSVGPU_WDDM_POST_MAX_DIMENSION &&
        picture->desc.pitch >= picture->desc.width * 4u &&
        (picture->desc.pitch & 3u) == 0 &&
        (ULONGLONG)picture->desc.pitch * picture->desc.height <=
            picture->desc.allocation_bytes;
}

#if OSVGPU_DIAGNOSTIC_DISPLAY_LOG
/* check: the caller holds something that keeps the primary alive. */
static ULONG osvgpu_wddm_display_log_state(const osvgpu_wddm_adapter *adapter,
    const osvgpu_wddm_allocation *primary, BOOLEAN check)
{
    ULONG state = (adapter->display_mode_active ? OSVGPU_DISPLAY_STATE_ACTIVE : 0u) |
        (adapter->display_source_visible ? OSVGPU_DISPLAY_STATE_VISIBLE : 0u) |
        (primary != NULL ? OSVGPU_DISPLAY_STATE_PUBLISHED : 0u);
    if (check) {
        state |= OSVGPU_DISPLAY_STATE_CHECKED;
        if (osvgpu_wddm_post_readable(primary)) {
            state |= OSVGPU_DISPLAY_STATE_READABLE;
            if (primary->desc.format == OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM)
                state |= OSVGPU_DISPLAY_STATE_BGRA;
        }
    }
    return state;
}

static VOID osvgpu_wddm_display_log_add(osvgpu_wddm_adapter *adapter, ULONG kind,
    NTSTATUS status, ULONG arg0, ULONG arg1, const VOID *allocation, ULONGLONG address,
    const VOID *published, ULONG state, ULONG nonzero)
{
    const ULONG index = (ULONG)InterlockedIncrement(&adapter->display_log.count) - 1u;
    osvgpu_display_log_entry *entry = &adapter->display_log.entries[
        index < OSVGPU_DISPLAY_LOG_HEAD ? index : OSVGPU_DISPLAY_LOG_HEAD +
            (index - OSVGPU_DISPLAY_LOG_HEAD) %
                (OSVGPU_DISPLAY_LOG_ENTRIES - OSVGPU_DISPLAY_LOG_HEAD)];
    ULONG64 qpc;
    entry->time_100ns = KeQueryInterruptTimePrecise(&qpc);
    entry->kind = kind;
    entry->status = (ULONG)status;
    entry->arg0 = arg0;
    entry->arg1 = arg1;
    entry->allocation = (ULONGLONG)(ULONG_PTR)allocation;
    entry->address = address;
    entry->published = (ULONGLONG)(ULONG_PTR)published;
    entry->state = state;
    entry->nonzero = nonzero;
}

/* After a mode call, at any IRQL. A primary is retired under vsync_lock before
 * it is freed, so it is read only under that lock. */
static VOID osvgpu_wddm_display_log_call(osvgpu_wddm_adapter *adapter, ULONG kind,
    NTSTATUS status, ULONG arg0, ULONG arg1, const VOID *allocation, ULONGLONG address)
{
    const BOOLEAN check = KeGetCurrentIrql() <= DISPATCH_LEVEL;
    KIRQL old_irql = 0;
    if (check)
        KeAcquireSpinLock(&adapter->vsync_lock, &old_irql);
    const osvgpu_wddm_allocation *primary =
        osvgpu_wddm_primary_allocation(&adapter->primary_binding);
    osvgpu_wddm_display_log_add(adapter, kind, status, arg0, arg1, allocation, address,
        primary, osvgpu_wddm_display_log_state(adapter, primary, check), 0);
    if (check)
        KeReleaseSpinLock(&adapter->vsync_lock, old_irql);
}

/* A look of the copy thread, under post->mutex: an entry when what a copy needs,
 * the published primary or whether it holds any colour has changed. */
static VOID osvgpu_wddm_display_log_look(osvgpu_wddm_adapter *adapter,
    const osvgpu_wddm_allocation *primary)
{
    const ULONG state = osvgpu_wddm_display_log_state(adapter, primary, TRUE);
    ULONG nonzero = 0;
    if (state & OSVGPU_DISPLAY_STATE_READABLE) {
        const ULONG *words = (const ULONG *)primary->backing_system_address;
        const ULONGLONG count = (ULONGLONG)primary->desc.pitch * primary->desc.height / 4u;
        for (ULONGLONG i = 0; i < count; i += 997u)
            if (words[i] & 0x00ffffffu)
                ++nonzero;
    }
    if (adapter->display_log.count != 0 && state == adapter->display_log_look_state &&
        primary == adapter->display_log_look_published &&
        (nonzero != 0) == (adapter->display_log_look_nonzero != 0))
        return;
    adapter->display_log_look_state = state;
    adapter->display_log_look_published = primary;
    adapter->display_log_look_nonzero = nonzero;
    osvgpu_wddm_display_log_add(adapter, OSVGPU_DISPLAY_LOG_LOOK, STATUS_SUCCESS, 0, 0,
        NULL, 0, primary, state, nonzero);
}

/* PASSIVE_LEVEL, the copy thread or its stopper. */
static VOID osvgpu_wddm_display_log_save(osvgpu_wddm_adapter *adapter, BOOLEAN last)
{
    const LONG count = adapter->display_log.count;
    ULONG64 qpc;
    const ULONGLONG now = KeQueryInterruptTimePrecise(&qpc);
    if (!last && (count == adapter->display_log_saved ||
                  now - adapter->display_log_saved_100ns < 10000000ull))
        return;
    adapter->display_log.version = 1;
    adapter->display_log.entry_bytes = sizeof(osvgpu_display_log_entry);
    adapter->display_log.head = OSVGPU_DISPLAY_LOG_HEAD;
    adapter->display_log.capacity = OSVGPU_DISPLAY_LOG_ENTRIES;
    osvgpu_wddm_record_binary(L"DisplayLogTrace", &adapter->display_log,
                              sizeof(adapter->display_log));
    adapter->display_log_saved = count;
    adapter->display_log_saved_100ns = now;
}
#endif

#if OSVGPU_INTERNAL_HW_CURSOR
/* Only the final console sink sees the overlay. The primary and any cached
 * Present source remain clean for Desktop Duplication. Caller owns post. */
static VOID osvgpu_wddm_post_restore_cursor(osvgpu_wddm_adapter *adapter)
{
    osvgpu_wddm_cursor *cursor = adapter->pointer;
    if (cursor && cursor->under.height && adapter->post.view && !adapter->post.bugcheck_owner) {
        osvgpu_cursor_restore(&cursor->under, adapter->post.view, adapter->post.info.Pitch);
        KeMemoryBarrier();
    }
}

static VOID osvgpu_wddm_post_draw_cursor(osvgpu_wddm_adapter *adapter)
{
    osvgpu_wddm_post_display *post = &adapter->post;
    osvgpu_wddm_cursor *cursor = adapter->pointer;
    if (!cursor || !post->drawn || !post->source_width || !post->source_height ||
        !adapter->display_mode_active || !adapter->display_source_visible || post->bugcheck_owner)
        return;
    ExAcquireFastMutex(&cursor->mutex);
    if (cursor->visible)
        osvgpu_cursor_draw(&cursor->image, &cursor->under, post->view, post->info.Pitch,
            post->info.Width, post->info.Height,
            (LONGLONG)cursor->x * post->info.Width / post->source_width,
            (LONGLONG)cursor->y * post->info.Height / post->source_height);
    ExReleaseFastMutex(&cursor->mutex);
    KeMemoryBarrier();
}

static VOID osvgpu_wddm_post_cursor_only(osvgpu_wddm_adapter *adapter)
{
    osvgpu_wddm_post_display *post = &adapter->post;
    ExAcquireFastMutex(&post->mutex);
    if (post->view && !post->bugcheck_owner) {
        osvgpu_wddm_post_restore_cursor(adapter);
        osvgpu_wddm_post_draw_cursor(adapter);
    }
    ExReleaseFastMutex(&post->mutex);
}
#endif

/* Bring the framebuffer up to date once. PASSIVE_LEVEL. FALSE when it is
 * known that the picture did not change; only a look with nothing new on the
 * screen can know that. */
static BOOLEAN osvgpu_wddm_post_refresh(osvgpu_wddm_adapter *adapter)
{
    osvgpu_wddm_post_display *post = &adapter->post;
    const osvgpu_wddm_allocation *primary;
    osvgpu_wddm_post_frame latest;
    BOOLEAN altered = TRUE;
    KIRQL old_irql;

    if (post->view == NULL || post->bugcheck_owner)
        return altered;
    ExAcquireFastMutex(&post->mutex);
#if OSVGPU_INTERNAL_HW_CURSOR
    osvgpu_wddm_post_restore_cursor(adapter);
#endif
    primary = osvgpu_wddm_primary_allocation(&adapter->primary_binding);
#if OSVGPU_DIAGNOSTIC_DISPLAY_LOG
    osvgpu_wddm_display_log_look(adapter, primary);
#endif
    KeAcquireSpinLock(&adapter->graphics_submit_lock, &old_irql);
    latest = post->latest;
    const LONG presents = post->presents;
    KeReleaseSpinLock(&adapter->graphics_submit_lock, old_irql);
    const LONG flips = (LONG)((ULONG)adapter->flip_arm_count +
                              (ULONG)adapter->flip_latch_count);
    const BOOLEAN presented = presents != post->copied_presents;
    const BOOLEAN flipped = flips != post->copied_flips;
    if (!adapter->display_mode_active || !adapter->display_source_visible) {
        /* A powered-off or hidden source is a dark monitor. Until our first
         * picture, whatever the buffer holds stays. */
        if (post->drawn) {
            osvgpu_wddm_post_black(post);
            post->drawn = FALSE;
        }
        post->copied_cached = FALSE;
    } else if (osvgpu_wddm_post_readable(primary) &&
        primary->desc.format == OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM) {
        /* A Present's source is used only right after that Present: later its
         * owner draws into it again. After a flip the primary may have been
         * drawn into some other way. */
        const osvgpu_wddm_allocation *picture = primary;
        const osvgpu_wddm_allocation *cached = latest.source;
        if (presented && !flipped && latest.destination == primary &&
            osvgpu_wddm_post_readable(cached) && cached->desc.flags == 0 &&
            (cached->desc.format == OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM ||
             cached->desc.format == OSVGPU_DXGI_FORMAT_BGRX8_UNORM) &&
            cached->desc.width == primary->desc.width &&
            cached->desc.height == primary->desc.height)
            picture = cached;
        const BOOLEAN compare = !presented && !flipped &&
            (post->surface != NULL || post->view_kept);
        osvgpu_wddm_post_diff diff = {0};
        LARGE_INTEGER frequency, begin, end;
        begin = KeQueryPerformanceCounter(&frequency);
        const BOOLEAN differs = osvgpu_wddm_post_blit(post,
            picture->backing_system_address, picture->desc.width,
            picture->desc.height, picture->desc.pitch,
            compare ? &diff : NULL);
        end = KeQueryPerformanceCounter(NULL);
        post->last_us = (ULONG)((end.QuadPart - begin.QuadPart) * 1000000 /
                                frequency.QuadPart);
        if (post->last_us > post->max_us)
            post->max_us = post->last_us;
        post->total_us += post->last_us;
        post->source_width = picture->desc.width;
        post->source_height = picture->desc.height;
        ++post->frames;
        post->drawn = TRUE;
        if (compare) {
            altered = differs;
            if (post->copied_cached && latest.destination == primary) {
                ++post->checks;
                if (differs) {
                    const ULONG at = post->check_mismatches++ %
                        OSVGPU_WDDM_POST_MISMATCHES;
                    post->mismatch_log.mismatches = post->check_mismatches;
                    post->mismatch_log.entry[at].check = post->checks;
                    post->mismatch_log.entry[at].frame = post->frames;
                    post->mismatch_log.entry[at].since_cached_us =
                        (ULONG)((begin.QuadPart - post->cached_end) * 1000000 /
                                frequency.QuadPart);
                    post->mismatch_log.entry[at].diff = diff;
                }
            }
        }
        post->copied_cached = picture != primary;
        if (post->copied_cached) {
            ++post->cached_frames;
            post->cached_total_us += post->last_us;
            post->cached_end = end.QuadPart;
        }
    }
    post->copied_presents = presents;
    post->copied_flips = flips;
#if OSVGPU_INTERNAL_HW_CURSOR
    osvgpu_wddm_post_draw_cursor(adapter);
#endif
    ExReleaseFastMutex(&post->mutex);
    return altered;
}

/* No later copy or retirement may use an allocation that is going away. A copy
 * already running is waited for with osvgpu_wddm_post_barrier. */
static VOID osvgpu_wddm_post_drop(osvgpu_wddm_adapter *adapter,
    const VOID *allocation)
{
    KIRQL old_irql;
    ULONG i;
    KeAcquireSpinLock(&adapter->graphics_submit_lock, &old_irql);
    osvgpu_wddm_post_forget(&adapter->post.latest, allocation);
    for (i = 0; i < adapter->graphics_queue_count; ++i)
        osvgpu_wddm_post_forget(&adapter->graphics_queue[
            (adapter->graphics_queue_head + i) %
                OSVGPU_WDDM_SUBMIT_QUEUE_SIZE].frame, allocation);
    KeReleaseSpinLock(&adapter->graphics_submit_lock, old_irql);
}

static VOID osvgpu_wddm_post_record(const osvgpu_wddm_post_display *post)
{
    osvgpu_wddm_record_qword(L"PostDisplayFramesTrace", post->frames);
    osvgpu_wddm_record_qword(L"PostDisplaySourceTrace",
        ((ULONGLONG)post->source_width << 32) | post->source_height);
    osvgpu_wddm_record_qword(L"PostDisplayCopyLastUsTrace", post->last_us);
    osvgpu_wddm_record_qword(L"PostDisplayCopyMaxUsTrace", post->max_us);
    osvgpu_wddm_record_qword(L"PostDisplayCopyTotalUsTrace", post->total_us);
    osvgpu_wddm_record_qword(L"PostDisplayCachedFramesTrace",
                             post->cached_frames);
    osvgpu_wddm_record_qword(L"PostDisplayCachedTotalUsTrace",
                             post->cached_total_us);
    osvgpu_wddm_record_qword(L"PostDisplayCheckTrace", post->checks);
    osvgpu_wddm_record_qword(L"PostDisplayCheckMismatchTrace",
                             post->check_mismatches);
    osvgpu_wddm_record_binary(L"PostDisplayCheckDiffTrace",
                              &post->mismatch_log, sizeof(post->mismatch_log));
}

static VOID osvgpu_wddm_post_thread(PVOID context)
{
    osvgpu_wddm_adapter *adapter = context;
    LARGE_INTEGER period;
    LONGLONG pace = OSVGPU_WDDM_POST_PERIOD_100NS;
    ULONG recorded = 0, idle = 0, unrecorded_looks = 0;
    ULONG quiet = OSVGPU_WDDM_POST_IDLE_TICKS;
    LONG seen = 0;
#if OSVGPU_INTERNAL_HW_CURSOR
    LONG cursor_seen = 0;
#endif

    period.QuadPart = -pace;
    while (KeWaitForSingleObject(&adapter->post.stop, Executive, KernelMode,
                                 FALSE, &period) == STATUS_TIMEOUT) {
        period.QuadPart = -pace;
#if OSVGPU_DIAGNOSTIC_DISPLAY_LOG
        osvgpu_wddm_display_log_save(adapter, FALSE);
#endif
        /* An armed flip shows its address at the next vblank: count both. */
        const LONG changes = (LONG)((ULONG)adapter->post.presents +
            (ULONG)adapter->flip_arm_count + (ULONG)adapter->flip_latch_count);
        const BOOLEAN changed = changes != seen;
        ++unrecorded_looks;
#if OSVGPU_INTERNAL_HW_CURSOR
        const LONG cursor_changes = adapter->pointer ?
            InterlockedCompareExchange(&adapter->pointer->generation, 0, 0) : 0;
        const BOOLEAN cursor_changed = cursor_changes != cursor_seen;
        cursor_seen = cursor_changes;
#endif
        if (!changed && ++idle < quiet) {
#if OSVGPU_INTERNAL_HW_CURSOR
            if (cursor_changed)
                osvgpu_wddm_post_cursor_only(adapter);
#endif
            continue;
        }
        seen = changes;
        idle = 0;
        const ULONG frames = adapter->post.frames;
        const BOOLEAN altered = osvgpu_wddm_post_refresh(adapter);
        quiet = changed || altered ?
            OSVGPU_WDDM_POST_IDLE_TICKS : OSVGPU_WDDM_POST_STATIC_TICKS;
        pace = adapter->post.copied_cached ?
            OSVGPU_WDDM_POST_CACHED_PERIOD_100NS :
            OSVGPU_WDDM_POST_PERIOD_100NS;
        period.QuadPart = -pace;
        if (adapter->post.copied_cached && adapter->post.frames != frames) {
            const LONGLONG left = pace - (LONGLONG)adapter->post.last_us * 10;
            period.QuadPart = left > OSVGPU_WDDM_POST_MIN_WAIT_100NS ?
                -left : -OSVGPU_WDDM_POST_MIN_WAIT_100NS;
        }
        /* Every 150 copies, or about every ten seconds. */
        if (adapter->post.frames != recorded &&
            (recorded == 0 || adapter->post.frames - recorded >= 150u ||
             unrecorded_looks >= 300u)) {
            recorded = adapter->post.frames;
            unrecorded_looks = 0;
            osvgpu_wddm_post_record(&adapter->post);
        }
    }
    (void)PsTerminateSystemThread(STATUS_SUCCESS);
}

/* Returns once no copy is running and none will start. */
static VOID osvgpu_wddm_post_stop_copy(osvgpu_wddm_adapter *adapter)
{
    osvgpu_wddm_post_display *post = &adapter->post;
    if (post->thread == NULL)
        return;
    (void)KeSetEvent(&post->stop, IO_NO_INCREMENT, FALSE);
    (void)KeWaitForSingleObject(post->thread, Executive, KernelMode, FALSE,
                                NULL);
    ObDereferenceObject(post->thread);
    post->thread = NULL;
#if OSVGPU_INTERNAL_HW_CURSOR
    osvgpu_wddm_post_restore_cursor(adapter);
#endif
    osvgpu_wddm_post_record(post);
#if OSVGPU_DIAGNOSTIC_DISPLAY_LOG
    osvgpu_wddm_display_log_save(adapter, TRUE);
#endif
}

static PVOID osvgpu_wddm_post_contiguous(SIZE_T bytes)
{
    PHYSICAL_ADDRESS lowest, highest, boundary;
    lowest.QuadPart = 0;
    highest.QuadPart = MAXLONGLONG;
    boundary.QuadPart = 0;
    return MmAllocateContiguousMemorySpecifyCache(bytes, lowest, highest,
                                                   boundary, MmCached);
}

/* Whether the framebuffer touches memory Windows manages. The firmware's is
 * expected to be set aside from it. One in it is ordinary RAM, which is not to
 * be mapped as I/O space: a buffer a driver start in this boot left on show
 * when ramfb refused the hand-back. Without the list nothing shows that it is
 * not RAM, so the answer is yes. PASSIVE_LEVEL. */
static BOOLEAN osvgpu_wddm_post_in_ram(const DXGK_DISPLAY_INFORMATION *info)
{
    const ULONGLONG start = (ULONGLONG)info->PhysicAddress.QuadPart;
    const ULONGLONG end = start + (ULONGLONG)info->Pitch * info->Height;
    PPHYSICAL_MEMORY_RANGE ranges = MmGetPhysicalMemoryRanges();
    BOOLEAN touches = FALSE;
    ULONG i;

    if (ranges == NULL)
        return TRUE;
    /* The list ends with an empty entry. */
    for (i = 0; !touches && ranges[i].NumberOfBytes.QuadPart != 0; ++i) {
        const ULONGLONG base = (ULONGLONG)ranges[i].BaseAddress.QuadPart;
        touches = start < base + (ULONGLONG)ranges[i].NumberOfBytes.QuadPart &&
            end > base;
    }
    ExFreePool(ranges);
    return touches;
}

/* The kept mapping, only for exactly the buffer it maps. */
static PUCHAR osvgpu_wddm_post_kept_view(const DXGK_DISPLAY_INFORMATION *info)
{
    return osvgpu_wddm_post_kept.view != NULL &&
        info->PhysicAddress.QuadPart ==
            osvgpu_wddm_post_kept.physical.QuadPart &&
        (SIZE_T)info->Pitch * info->Height == osvgpu_wddm_post_kept.bytes ?
        osvgpu_wddm_post_kept.view : NULL;
}

/* A mapping of the firmware's framebuffer. NULL for RAM. */
static PVOID osvgpu_wddm_post_map_firmware(
    const osvgpu_wddm_post_display *post)
{
    if (post->firmware_ram)
        return NULL;
    return MmMapIoSpaceEx(post->firmware.PhysicAddress,
        (SIZE_T)post->firmware.Pitch * post->firmware.Height,
        PAGE_READWRITE | PAGE_WRITECOMBINE);
}

/* Point ramfb at a framebuffer of our own, of the target size. FALSE, with the
 * firmware's description untouched, when a framebuffer we can map already has
 * that size, there is no ramfb to ask, or any step fails. */
static BOOLEAN osvgpu_wddm_post_resize(osvgpu_wddm_adapter *adapter)
{
    osvgpu_wddm_post_display *post = &adapter->post;
    DXGK_DISPLAY_INFORMATION wanted = post->firmware;
    const SIZE_T bytes = (SIZE_T)OSVGPU_WDDM_POST_TARGET_WIDTH * 4u *
        OSVGPU_WDDM_POST_TARGET_HEIGHT;
    PVOID scratch, surface;
    ULONGLONG scratch_physical;
    USHORT item;

    if (!post->firmware_ram &&
        wanted.Width == OSVGPU_WDDM_POST_TARGET_WIDTH &&
        wanted.Height == OSVGPU_WDDM_POST_TARGET_HEIGHT)
        return FALSE;
    item = osvgpu_ramfb_find();
    osvgpu_wddm_record_qword(L"PostDisplayRamfbItemTrace", item);
    if (item == 0)
        return FALSE;
    scratch = osvgpu_wddm_post_contiguous(PAGE_SIZE);
    surface = scratch != NULL ? osvgpu_wddm_post_contiguous(bytes) : NULL;
    if (surface == NULL) {
        if (scratch != NULL)
            MmFreeContiguousMemory(scratch);
        return FALSE;
    }
    RtlZeroMemory(surface, bytes);
    scratch_physical = (ULONGLONG)MmGetPhysicalAddress(scratch).QuadPart;
    wanted.Width = OSVGPU_WDDM_POST_TARGET_WIDTH;
    wanted.Height = OSVGPU_WDDM_POST_TARGET_HEIGHT;
    wanted.Pitch = OSVGPU_WDDM_POST_TARGET_WIDTH * 4u;
    wanted.PhysicAddress = MmGetPhysicalAddress(surface);
    if (!osvgpu_ramfb_write(item, scratch, scratch_physical, &wanted)) {
        MmFreeContiguousMemory(surface);
        MmFreeContiguousMemory(scratch);
        return FALSE;
    }
    post->ramfb_item = item;
    post->scratch = scratch;
    post->scratch_physical = scratch_physical;
    post->surface = surface;
    post->view = surface;
    post->info = wanted;
    return TRUE;
}

/* The bugcheck path draws through view, without a lock: it is withdrawn before
 * whatever is behind it is unmapped or freed. */
static VOID osvgpu_wddm_post_withdraw_view(osvgpu_wddm_post_display *post)
{
    post->view = NULL;
    KeMemoryBarrier();
}

/* Give ramfb back the firmware's framebuffer, black, and free ours. The caller
 * has stopped the copy. If fw_cfg refuses, our buffer is still on show: it is
 * blacked, left allocated and mapped, and info goes on describing it. */
static VOID osvgpu_wddm_post_restore(osvgpu_wddm_adapter *adapter)
{
    osvgpu_wddm_post_display *post = &adapter->post;
    const SIZE_T bytes = (SIZE_T)post->firmware.Pitch * post->firmware.Height;
    PVOID view;
    BOOLEAN restored;

    if (post->surface == NULL)
        return;
    view = osvgpu_wddm_post_map_firmware(post);
    if (view != NULL) {
        RtlZeroMemory(view, bytes);
        KeMemoryBarrier();
        MmUnmapIoSpace(view, bytes);
    }
    restored = osvgpu_ramfb_write(post->ramfb_item, post->scratch,
        post->scratch_physical, &post->firmware);
    osvgpu_wddm_record_qword(L"PostDisplayRestoreTrace", restored);
    if (!restored) {
        osvgpu_wddm_post_black(post);
        osvgpu_wddm_post_kept.physical = post->info.PhysicAddress;
        osvgpu_wddm_post_kept.view = post->surface;
        osvgpu_wddm_post_kept.bytes =
            (SIZE_T)post->info.Pitch * post->info.Height;
    }
    osvgpu_wddm_post_withdraw_view(post);
    if (restored) {
        post->info = post->firmware;
        MmFreeContiguousMemory(post->surface);
        MmFreeContiguousMemory(post->scratch);
    }
    post->surface = NULL;
    post->scratch = NULL;
}

/* A return to D0 may follow a resume from disk, where the firmware has set
 * ramfb to its own framebuffer again. */
static VOID osvgpu_wddm_post_resume(osvgpu_wddm_adapter *adapter)
{
    if (adapter->post.surface != NULL)
        (void)osvgpu_ramfb_write(adapter->post.ramfb_item,
            adapter->post.scratch, adapter->post.scratch_physical,
            &adapter->post.info);
}

/* Stop copying, give back and forget the framebuffer. Safe to repeat. */
static VOID osvgpu_wddm_post_stop(osvgpu_wddm_adapter *adapter)
{
    osvgpu_wddm_post_display *post = &adapter->post;
    osvgpu_wddm_post_stop_copy(adapter);
#if OSVGPU_INTERNAL_HW_CURSOR
    if (adapter->pointer) {
        ExAcquireFastMutex(&adapter->pointer->mutex);
        adapter->pointer->visible = FALSE;
        adapter->pointer->image.width = adapter->pointer->image.height = 0;
        adapter->pointer->under.height = 0;
        ExReleaseFastMutex(&adapter->pointer->mutex);
    }
#endif
    osvgpu_wddm_post_restore(adapter);
    if (post->view != NULL) {
        /* After a restore only a mapping of the firmware's buffer, or the kept
         * one, is left. */
        PVOID view = post->view;
        osvgpu_wddm_post_withdraw_view(post);
        if (!post->view_kept)
            MmUnmapIoSpace(view,
                (SIZE_T)post->info.Pitch * post->info.Height);
    }
    if (post->line != NULL)
        ExFreePoolWithTag(post->line, OSVGPU_WDDM_TAG);
    post->line = NULL;
    RtlZeroMemory(&post->info, sizeof(post->info));
    RtlZeroMemory(&post->firmware, sizeof(post->firmware));
    post->firmware_ram = post->view_kept = FALSE;
    post->bugcheck_owner = 0;
    post->drawn = FALSE;
    post->frames = post->last_us = post->max_us = 0;
    post->source_width = post->source_height = 0;
    post->total_us = 0;
}

/* PASSIVE_LEVEL, at the end of a successful StartDevice. A failure here costs
 * the VNC picture, not the device. */
static VOID osvgpu_wddm_post_start(osvgpu_wddm_adapter *adapter)
{
    osvgpu_wddm_post_display *post = &adapter->post;
    DXGK_DISPLAY_INFORMATION info;
    OBJECT_ATTRIBUTES attributes;
    HANDLE thread = NULL;
    NTSTATUS status;

    osvgpu_wddm_post_stop(adapter);
    if (adapter->dxgk.DxgkCbAcquirePostDisplayOwnership == NULL)
        return;
    RtlZeroMemory(&info, sizeof(info));
    status = adapter->dxgk.DxgkCbAcquirePostDisplayOwnership(
        adapter->dxgk.DeviceHandle, &info);
    osvgpu_wddm_record_qword(L"PostDisplayStatusTrace", (ULONG)status);
    osvgpu_wddm_record_qword(L"PostDisplaySizeTrace",
        ((ULONGLONG)info.Width << 32) | info.Height);
    osvgpu_wddm_record_qword(L"PostDisplayPitchTrace", info.Pitch);
    osvgpu_wddm_record_qword(L"PostDisplayFormatTrace",
                             (ULONG)info.ColorFormat);
    osvgpu_wddm_record_qword(L"PostDisplayAddressTrace",
                             (ULONGLONG)info.PhysicAddress.QuadPart);
    if (!NT_SUCCESS(status) || !osvgpu_wddm_post_usable(&info))
        return;
    /* The display is ours from here on, mapped or not: a release has to give
     * it back. */
    post->firmware = info;
    post->info = info;
    /* The buffer a refused hand-back left is used through the mapping it
     * already has. Other RAM is never mapped; ramfb is asked to take a new
     * buffer instead, and without that there is no picture. */
    PUCHAR kept = osvgpu_wddm_post_kept_view(&info);
    post->firmware_ram = kept != NULL || osvgpu_wddm_post_in_ram(&info);
    osvgpu_wddm_record_qword(L"PostDisplayRamTrace",
        (ULONG)post->firmware_ram | (kept != NULL ? 2u : 0u));
    if (kept != NULL) {
        post->view = kept;
        post->view_kept = TRUE;
    } else if (!osvgpu_wddm_post_resize(adapter)) {
        post->view = osvgpu_wddm_post_map_firmware(post);
    }
    osvgpu_wddm_record_qword(L"PostDisplayShownSizeTrace",
        ((ULONGLONG)post->info.Width << 32) | post->info.Height);
    post->line = ExAllocatePool2(POOL_FLAG_NON_PAGED,
        osvgpu_wddm_post_scratch_bytes(post->info.Width), OSVGPU_WDDM_TAG);
    post->streaming = ExIsProcessorFeaturePresent(
        PF_SSE4_1_INSTRUCTIONS_AVAILABLE) != 0;
    if (post->view == NULL || post->line == NULL) {
        osvgpu_wddm_record_qword(L"PostDisplayThreadTrace",
                                 (ULONG)STATUS_INSUFFICIENT_RESOURCES);
        return;
    }
    osvgpu_wddm_post_reset_frames(post);
    KeInitializeEvent(&post->stop, NotificationEvent, FALSE);
    InitializeObjectAttributes(&attributes, NULL, OBJ_KERNEL_HANDLE,
                               NULL, NULL);
    status = PsCreateSystemThread(&thread, THREAD_ALL_ACCESS, &attributes,
        NULL, NULL, osvgpu_wddm_post_thread, adapter);
    if (NT_SUCCESS(status)) {
        status = ObReferenceObjectByHandle(thread, THREAD_ALL_ACCESS,
            *PsThreadType, KernelMode, &post->thread, NULL);
        if (!NT_SUCCESS(status)) {
            post->thread = NULL;
            (void)KeSetEvent(&post->stop, IO_NO_INCREMENT, FALSE);
            (void)ZwWaitForSingleObject(thread, FALSE, NULL);
        }
        (void)ZwClose(thread);
    }
    osvgpu_wddm_record_qword(L"PostDisplayThreadTrace", (ULONG)status);
    osvgpu_wddm_record_qword(L"PostDisplayStreamingTrace", post->streaming);
}

/* DEVPKEY_Device_InstanceId from devpkey.h. No registry-path parsing. */
static const DEVPROPKEY osvgpu_instance_key = {
    {0x78c34fc8, 0x104a, 0x4aca, {0x9e, 0xa4, 0x52, 0x4d, 0x52, 0x99, 0x6e, 0x57}}, 256
};

static void osvgpu_wddm_cache_source_identity(osvgpu_wddm_adapter *adapter)
{
    ULONG bytes = 0;
    DEVPROPTYPE type = 0;
    WCHAR *id = adapter->source_identity_instance;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL || !PsIsSystemThread(PsGetCurrentThread()))
        return;
    const NTSTATUS status = IoGetDevicePropertyData(adapter->physical_device,
        &osvgpu_instance_key, LOCALE_NEUTRAL, 0, sizeof(adapter->source_identity_instance),
        id, &bytes, &type);
    if (!NT_SUCCESS(status) || type != DEVPROP_TYPE_STRING ||
        bytes < 6 * sizeof(*id) || bytes > sizeof(adapter->source_identity_instance) ||
        bytes % sizeof(*id))
        return;
    const ULONG chars = bytes / sizeof(*id) - 1;
    if (id[0] != L'P' || id[1] != L'C' || id[2] != L'I' || id[3] != L'\\' || id[chars])
        return;
    for (ULONG i = 0; i < chars; ++i)
        if (id[i] < 0x21 || id[i] > 0x7e)
            return;
    adapter->source_identity_chars = chars;
}

static void osvgpu_wddm_open_source_identity(osvgpu_wddm_adapter *adapter,
                                             PDEVICE_OBJECT pdo)
{
    if (pdo == adapter->physical_device && adapter->source_identity_chars != 0)
        InterlockedExchange64(&adapter->source_identity_start,
            InterlockedIncrement64(&osvgpu_wddm_identity_start_sequence));
}

/* One DPC object for each processor, its target set here once: the target of a
 * DPC object that may be queued must not change. MediumHigh importance makes
 * the target processor take the DPC at once. Where a target cannot be set, one
 * object is left, which runs on the processor that queues it. KeFlushQueuedDpcs
 * covers every processor. */
static VOID osvgpu_wddm_init_completion_kick(osvgpu_wddm_adapter *adapter)
{
    const ULONG active = KeQueryActiveProcessorCountEx(ALL_PROCESSOR_GROUPS);
    const ULONG count = active < OSVGPU_KICK_PROCESSORS ? active : OSVGPU_KICK_PROCESSORS;
    ULONG ready;
    for (ready = 0; ready < count; ++ready) {
        PROCESSOR_NUMBER processor;
        KDPC *dpc = &adapter->graphics_kick_dpc[ready];
        KeInitializeDpc(dpc, osvgpu_wddm_completion_kick_dpc, adapter);
        if (!NT_SUCCESS(KeGetProcessorNumberFromIndex(ready, &processor)) ||
            !NT_SUCCESS(KeSetTargetProcessorDpcEx(dpc, &processor)))
            break;
        KeSetImportanceDpc(dpc, MediumHighImportance);
    }
    if (!ready)
        KeInitializeDpc(&adapter->graphics_kick_dpc[0], osvgpu_wddm_completion_kick_dpc, adapter);
    adapter->graphics_kick_processors = ready ? ready : 1u;
}

static NTSTATUS NTAPI osvgpu_wddm_add_device(
    PDEVICE_OBJECT physical_device,
    PVOID *miniport_context)
{
    osvgpu_wddm_adapter *adapter;
    LARGE_INTEGER time;

    KeQuerySystemTimePrecise(&time);
    osvgpu_wddm_record_qword(L"AddDeviceTime100nsTrace", (ULONGLONG)time.QuadPart);
    if (physical_device == NULL || miniport_context == NULL) {
        osvgpu_wddm_record_qword(L"AddDeviceStatusTrace",
                                 STATUS_INVALID_PARAMETER);
        return STATUS_INVALID_PARAMETER;
    }

    adapter = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*adapter),
                              OSVGPU_WDDM_TAG);
    if (adapter == NULL) {
        osvgpu_wddm_record_qword(L"AddDeviceStatusTrace",
                                 STATUS_INSUFFICIENT_RESOURCES);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(adapter, sizeof(*adapter));
    InitializeListHead(&adapter->allocations);
    InitializeListHead(&adapter->compute_processes);
#if OSVGPU_INTERNAL_GPUMMU
    InitializeListHead(&adapter->gpuva_processes);
    InitializeListHead(&adapter->gpuva_records);
#endif
    osvgpu_wddm_init_completion_kick(adapter);
#if OSVGPU_EXPERIMENTAL_CLEAR_REFERENCE
    InitializeListHead(&adapter->clear_reference_allocations);
#endif
#ifdef OSVGPU_OFFLINE_PROGRAM_CALLBACK_CHECK
    InitializeListHead(&adapter->program_allocations);
#endif
    adapter->physical_device = physical_device;
    KeInitializeSpinLock(&adapter->aperture_lock);
    KeInitializeSpinLock(&adapter->vsync_lock);
    KeInitializeSpinLock(&adapter->graphics_submit_lock);
    ExInitializeFastMutex(&adapter->rpc_mutex);
    ExInitializeFastMutex(&adapter->escape_mutex);
#if OSVGPU_INTERNAL_SCREEN_CAPTURE
    ExInitializeRundownProtection(&adapter->capture_rundown);
    KeInitializeEvent(&adapter->capture_drained, NotificationEvent, FALSE);
#endif
    ExInitializeFastMutex(&adapter->post.mutex);
    adapter->graphics_snapshot_work_item = IoAllocateWorkItem(physical_device);
    if (adapter->graphics_snapshot_work_item != NULL)
        adapter->graphics_timeout_work_item = IoAllocateWorkItem(physical_device);
    if (adapter->graphics_timeout_work_item == NULL) {
        if (adapter->graphics_snapshot_work_item != NULL)
            IoFreeWorkItem(adapter->graphics_snapshot_work_item);
        ExFreePoolWithTag(adapter, OSVGPU_WDDM_TAG);
        osvgpu_wddm_record_qword(L"AddDeviceStatusTrace",
                                 STATUS_INSUFFICIENT_RESOURCES);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
#if OSVGPU_INTERNAL_HW_CURSOR
    adapter->pointer = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*adapter->pointer),
        OSVGPU_WDDM_TAG);
    if (adapter->pointer)
        ExInitializeFastMutex(&adapter->pointer->mutex);
#endif
    adapter->source_address_trace_id =
        (ULONG)InterlockedIncrement(&osvgpu_wddm_adapter_trace_sequence);
    if (osvgpu_wddm_preempt_opt_in()) {
        adapter->preempt_capture.version = 1;
        adapter->preempt_capture.record_count = OSVGPU_PREEMPT_RECORDS;
        adapter->preempt_capture.instance_id = KeQueryPerformanceCounter(NULL).QuadPart ^
            ((ULONGLONG)adapter->source_address_trace_id << 32);
        InterlockedExchange(&adapter->preempt_capture.enabled, 1);
    }
    osvgpu_wddm_cache_source_identity(adapter);
    *miniport_context = adapter;
    osvgpu_wddm_record_qword(L"AddDeviceStatusTrace", STATUS_SUCCESS);
    return STATUS_SUCCESS;
}

static void osvgpu_wddm_open_graphics_admission(osvgpu_wddm_adapter *adapter,
                                                PDEVICE_OBJECT pdo)
{
    KIRQL irql;
    KeAcquireSpinLock(&adapter->graphics_submit_lock, &irql);
    RtlZeroMemory(&adapter->graphics_publication, sizeof(adapter->graphics_publication));
    adapter->graphics_stop_publication_valid = FALSE;
    osvgpu_wddm_open_source_identity(adapter, pdo);
    adapter->graphics_accepting_submissions = TRUE;
    KeReleaseSpinLock(&adapter->graphics_submit_lock, irql);
}

static NTSTATUS NTAPI osvgpu_wddm_start_device(
    PVOID miniport_context,
    PDXGK_START_INFO start_info,
    PDXGKRNL_INTERFACE dxgk_interface,
    PULONG number_of_sources,
    PULONG number_of_children)
{
    osvgpu_wddm_adapter *adapter = miniport_context;
    DXGK_DEVICE_INFO device_info = {0};
    PCI_COMMON_HEADER pci = {0};
    PCM_RESOURCE_LIST resources;
    ULONG list_index;
    ULONG bytes_read = 0;
    NTSTATUS status;
    LARGE_INTEGER system_time;

    osvgpu_wddm_record_start_phase(1, STATUS_PENDING);
    (void)InterlockedIncrement(&osvgpu_wddm_start_attempt_id);
    KeQuerySystemTimePrecise(&system_time);
    osvgpu_wddm_record_qword(L"StartAttemptIdTrace",
        (ULONG)InterlockedCompareExchange(&osvgpu_wddm_start_attempt_id, 0, 0));
    osvgpu_wddm_record_qword(L"StartAttemptTime100ns",
                             (ULONGLONG)system_time.QuadPart);

    if (miniport_context == NULL || number_of_sources == NULL ||
        number_of_children == NULL) {
        osvgpu_wddm_record_start_phase(1, STATUS_INVALID_PARAMETER);
        osvgpu_wddm_record_start_trace(1, STATUS_INVALID_PARAMETER);
        return STATUS_INVALID_PARAMETER;
    }
    InterlockedExchange64(&adapter->source_identity_start, 0);
    if (start_info == NULL || dxgk_interface == NULL ||
        dxgk_interface->DxgkCbGetDeviceInformation == NULL) {
        osvgpu_wddm_record_start_phase(1, STATUS_INVALID_PARAMETER);
        osvgpu_wddm_record_start_trace(2, STATUS_INVALID_PARAMETER);
        return STATUS_INVALID_PARAMETER;
    }
    if (adapter->graphics_restart_blocked) {
        osvgpu_wddm_record_start_trace(2, STATUS_DEVICE_CONFIGURATION_ERROR);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    osvgpu_wddm_unmap_bar(adapter);
    adapter->dxgk = *dxgk_interface;

    osvgpu_wddm_record_start_phase(2, STATUS_PENDING);
    status = dxgk_interface->DxgkCbGetDeviceInformation(
        dxgk_interface->DeviceHandle, &device_info);
    osvgpu_wddm_record_start_phase(2, status);
    if (!NT_SUCCESS(status)) {
        osvgpu_wddm_record_start_trace(3, status);
        return status;
    }
    if (dxgk_interface->DxgkCbReadDeviceSpace == NULL) {
        osvgpu_wddm_record_start_trace(4, STATUS_NOT_SUPPORTED);
        return STATUS_NOT_SUPPORTED;
    }
    osvgpu_wddm_record_start_phase(3, STATUS_PENDING);
    status = dxgk_interface->DxgkCbReadDeviceSpace(
        dxgk_interface->DeviceHandle, DXGK_WHICHSPACE_CONFIG, &pci, 0,
        sizeof(pci), &bytes_read);
    osvgpu_wddm_record_start_phase(3, status);
    if (!NT_SUCCESS(status)) {
        osvgpu_wddm_record_start_trace(5, status);
        return status;
    }
    if (bytes_read < sizeof(pci) || pci.VendorID != OSVGPU_PCI_VENDOR_NVIDIA ||
        pci.DeviceID != OSVGPU_PCI_DEVICE_W11_04) {
        osvgpu_wddm_record_start_trace(6, STATUS_DEVICE_DOES_NOT_EXIST);
        return STATUS_DEVICE_DOES_NOT_EXIST;
    }
    adapter->pci_bar0[0] = pci.u.type0.BaseAddresses[0];
    adapter->pci_bar0[1] = pci.u.type0.BaseAddresses[1];

    resources = device_info.TranslatedResourceList;
    if (resources == NULL) {
        osvgpu_wddm_record_start_trace(7, STATUS_DEVICE_CONFIGURATION_ERROR);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    osvgpu_wddm_record_start_phase(4, STATUS_PENDING);
    for (list_index = 0; list_index < resources->Count; ++list_index) {
        PCM_FULL_RESOURCE_DESCRIPTOR full = &resources->List[list_index];
        ULONG resource_index;

        for (resource_index = 0;
             resource_index < full->PartialResourceList.Count;
             ++resource_index) {
            PCM_PARTIAL_RESOURCE_DESCRIPTOR resource =
                &full->PartialResourceList.PartialDescriptors[resource_index];

            if (resource->Type != CmResourceTypeMemory ||
                resource->u.Memory.Length != OSVGPU_BAR0_BYTES)
                continue;
            adapter->bar0 = MmMapIoSpace(resource->u.Memory.Start,
                                         resource->u.Memory.Length, MmNonCached);
            if (adapter->bar0 == NULL) {
                osvgpu_wddm_record_start_trace(8,
                                               STATUS_INSUFFICIENT_RESOURCES);
                return STATUS_INSUFFICIENT_RESOURCES;
            }
            adapter->bar0_length = resource->u.Memory.Length;
            adapter->bar0_physical = resource->u.Memory.Start;
            break;
        }
        if (adapter->bar0 != NULL)
            break;
    }
    osvgpu_wddm_record_start_phase(4, adapter->bar0 != NULL ?
                                   STATUS_SUCCESS :
                                   STATUS_DEVICE_CONFIGURATION_ERROR);
    if (adapter->bar0 == NULL) {
        osvgpu_wddm_record_start_trace(9,
                                       STATUS_DEVICE_CONFIGURATION_ERROR);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    if (adapter->send_page == NULL || adapter->recv_page == NULL) {
        osvgpu_wddm_record_start_phase(5, STATUS_PENDING);
        status = osvgpu_wddm_prepare_rings(adapter);
        osvgpu_wddm_record_qword(L"RingPrepareStatusTrace",
                                 (ULONGLONG)(ULONG)status);
        osvgpu_wddm_record_start_phase(5, status);
        if (!NT_SUCCESS(status)) {
            osvgpu_wddm_unmap_bar(adapter);
            osvgpu_wddm_record_start_trace(10, status);
            return status;
        }
    }
    if (adapter->message_page == NULL) {
        osvgpu_wddm_record_start_phase(6, STATUS_PENDING);
        adapter->message_page = osvgpu_wddm_alloc_page();
        osvgpu_wddm_record_start_phase(6, adapter->message_page != NULL ?
                                       STATUS_SUCCESS :
                                       STATUS_INSUFFICIENT_RESOURCES);
        if (adapter->message_page == NULL) {
            osvgpu_wddm_free_unpublished(adapter);
            osvgpu_wddm_unmap_bar(adapter);
            osvgpu_wddm_record_start_trace(10,
                                           STATUS_INSUFFICIENT_RESOURCES);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
    }

    osvgpu_wddm_record_start_phase(7, STATUS_PENDING);
    status = osvgpu_wddm_rpc_guest_info(adapter);
    osvgpu_wddm_record_start_phase(7, status);
    if (!NT_SUCCESS(status)) {
        osvgpu_wddm_free_unpublished(adapter);
        osvgpu_wddm_unmap_bar(adapter);
        osvgpu_wddm_record_start_trace(11, status);
        return status;
    }
    osvgpu_wddm_record_start_phase(8, STATUS_PENDING);
    status = osvgpu_wddm_setup_objects(adapter);
    osvgpu_wddm_record_start_phase(8, status);
    if (!NT_SUCCESS(status)) {
        osvgpu_wddm_unmap_bar(adapter);
        osvgpu_wddm_record_start_trace(12, status);
        return status;
    }
    osvgpu_wddm_record_start_phase(9, STATUS_PENDING);
    status = osvgpu_wddm_setup_system_memory(adapter);
    osvgpu_wddm_record_start_phase(9, status);
    if (!NT_SUCCESS(status)) {
        osvgpu_wddm_unmap_bar(adapter);
        osvgpu_wddm_record_start_trace(13, status);
        return status;
    }
    osvgpu_wddm_record_start_phase(10, STATUS_PENDING);
    status = osvgpu_wddm_setup_ce_channel(adapter);
    osvgpu_wddm_record_start_phase(10, status);
    if (!NT_SUCCESS(status)) {
        osvgpu_wddm_unmap_bar(adapter);
        osvgpu_wddm_record_start_trace(14, status);
        return status;
    }
    {
        ULONG actual[RTL_NUMBER_OF(osvgpu_start_copy_data)] = {0};
        osvgpu_wddm_record_start_phase(11, STATUS_PENDING);
        status = osvgpu_wddm_run_copy(adapter, osvgpu_start_copy_data,
                                      actual, sizeof(osvgpu_start_copy_data));
        osvgpu_wddm_record_start_phase(11, status);
    }
    if (!NT_SUCCESS(status)) {
        osvgpu_wddm_unmap_bar(adapter);
        osvgpu_wddm_record_start_trace(15, status);
        return status;
    }
    /* The encoder channel is optional: record how far it got and continue. */
    if (NT_SUCCESS(osvgpu_wddm_setup_nvenc_channel(adapter)))
        (void)osvgpu_wddm_probe_nvenc_channel(adapter);

    /* One software-presented target is exposed. The source mode remains
     * intentionally bounded to 800x600x32 so its shared primary fits in the
     * current single-message system-memory allocator. */
    if (adapter->vsync_timer == NULL) {
        adapter->vsync_timer = ExAllocateTimer(osvgpu_wddm_vsync_timer,
                                                adapter, EX_TIMER_HIGH_RESOLUTION);
        if (adapter->vsync_timer == NULL) {
            osvgpu_wddm_unmap_bar(adapter);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
    }
    if (!adapter->graphics_completion_timer) {
        adapter->graphics_completion_timer = ExAllocateTimer(osvgpu_wddm_graphics_completion_timer,
            adapter, EX_TIMER_HIGH_RESOLUTION);
        if (!adapter->graphics_completion_timer) {
            osvgpu_wddm_stop_vsync(adapter);
            osvgpu_wddm_unmap_bar(adapter);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
    }
    *number_of_sources = 1;
    *number_of_children = 1;
    osvgpu_wddm_record_start_phase(12, STATUS_SUCCESS);
    osvgpu_wddm_record_qword(L"StartDeviceSourceCountTrace",
                             *number_of_sources);
    osvgpu_wddm_record_qword(L"StartDeviceChildCountTrace",
                             *number_of_children);
    osvgpu_wddm_record_start_trace(0, STATUS_SUCCESS);
    osvgpu_wddm_open_graphics_admission(adapter, device_info.PhysicalDeviceObject);
    osvgpu_wddm_post_start(adapter);
#if OSVGPU_INTERNAL_SCREEN_CAPTURE
    InterlockedExchange(&adapter->capture_started, 1);
#endif
    return STATUS_SUCCESS;
}

/* Detach under the same lock used to arm and rearm the timer. Wait for any
 * callback, including fence notification outside the lock, before unmapping. */
#if OSVGPU_SPIRV_RENDER_PASS_ENABLED
/* Caller holds graphics_submit_lock. A dropped OS fence is insufficient:
 * the host must have retired the packet or acknowledged channel teardown. */
static VOID osvgpu_wddm_release_resolve_images(osvgpu_wddm_submit_packet *packet)
{
    if (packet->diagnostic_kind != OSVGPU_WDDM_RESOLVE_KIND)
        return;
    for (UINT i = 0; i < RTL_NUMBER_OF(packet->resolve_images); ++i) {
        if (packet->resolve_images[i]) {
            --packet->resolve_images[i]->resolve_pins;
            packet->resolve_images[i] = NULL;
        }
    }
}

static VOID osvgpu_wddm_discard_resolves(osvgpu_wddm_adapter *adapter,
    BOOLEAN keep_active)
{
    for (ULONG i = keep_active ? 1u : 0u; i < adapter->graphics_queue_count; ++i)
        osvgpu_wddm_release_resolve_images(&adapter->graphics_queue[
            (adapter->graphics_queue_head + i) % OSVGPU_WDDM_SUBMIT_QUEUE_SIZE]);
}
#endif

static VOID osvgpu_wddm_stop_graphics_completion(osvgpu_wddm_adapter *adapter)
{
    KIRQL old_irql;
    KeAcquireSpinLock(&adapter->graphics_submit_lock, &old_irql);
    InterlockedExchange64(&adapter->source_identity_start, 0);
    adapter->graphics_accepting_submissions = FALSE;
    if (!adapter->graphics_stop_publication_valid) {
        ULONG i;
        LARGE_INTEGER capture_time;
        KeQuerySystemTimePrecise(&capture_time);
        adapter->graphics_stop_publication = adapter->graphics_publication;
        adapter->graphics_stop_queue_count = adapter->graphics_queue_count;
        RtlZeroMemory(&adapter->graphics_stop_preempt_receipt,
            sizeof(adapter->graphics_stop_preempt_receipt));
        adapter->graphics_stop_preempt_receipt.version = 1;
        adapter->graphics_stop_preempt_receipt.pending = adapter->preempt_pending;
        adapter->graphics_stop_preempt_receipt.fence = adapter->preempt_pending ?
            adapter->preempt_fence_id : 0;
        adapter->graphics_stop_preempt_receipt.report_inflight =
            (ULONG)InterlockedCompareExchange(&adapter->preempt_report_inflight, 0, 0);
        adapter->graphics_stop_preempt_receipt.report_fence =
            adapter->graphics_stop_preempt_receipt.report_inflight ?
            adapter->preempt_report_fence_id : 0;
        adapter->graphics_stop_preempt_receipt.capture_time_100ns =
            (ULONGLONG)capture_time.QuadPart;
        adapter->graphics_stop_preempt_receipt.publication_attempt =
            adapter->graphics_publication.attempt;
        adapter->graphics_stop_preempt_receipt.publication_state =
            adapter->graphics_publication.state;
        adapter->graphics_stop_preempt_receipt.publication_fence =
            adapter->graphics_publication.fence;
        adapter->graphics_stop_preempt_receipt.queue_depth = adapter->graphics_queue_count;
        for (i = 0; i < adapter->graphics_queue_count; ++i)
            adapter->graphics_stop_queue_fences[i] = adapter->graphics_queue[
                (adapter->graphics_queue_head + i) % OSVGPU_WDDM_SUBMIT_QUEUE_SIZE].fence_id;
        adapter->graphics_stop_publication_valid = TRUE;
    }
    PEX_TIMER timer = adapter->graphics_completion_timer;
    adapter->graphics_completion_timer = NULL;
    adapter->graphics_completion_state = OSVGPU_COMPLETION_POLLING;
    adapter->graphics_report_deadline = 0;
    /* A stopped timer proves neither GPU retirement nor scheduler
     * retirement. A queued successor can remain after a failed start with
     * no active packet. Keep restart blocked until ownership is resolved. */
    if (adapter->graphics_submit_active != 0 || adapter->graphics_queue_count != 0)
        adapter->graphics_restart_blocked = TRUE;
#if OSVGPU_SPIRV_RENDER_PASS_ENABLED
    /* Stop has no host channel teardown receipt. Keep unmatched active
     * image pins and resident staging quarantined across Stop/Remove. */
    osvgpu_wddm_discard_resolves(adapter,
        adapter->graphics_submit_active && !adapter->graphics_publication.matched);
#endif
    InterlockedExchange(&adapter->graphics_submit_active, 0);
    adapter->preempt_pending = FALSE;
    adapter->graphics_queue_head = 0;
    adapter->graphics_queue_count = 0;
    KeReleaseSpinLock(&adapter->graphics_submit_lock, old_irql);
    if (timer) (void)ExDeleteTimer(timer, TRUE, TRUE, NULL);
}

/* Registry traces survive a boot. Timestamp teardown results so a capture
 * can distinguish them from results left by an earlier driver instance. */
static void osvgpu_wddm_record_teardown_status(PCWSTR status_name,
                                              PCWSTR time_name,
                                              NTSTATUS status)
{
    LARGE_INTEGER system_time;

    KeQuerySystemTimePrecise(&system_time);
    osvgpu_wddm_record_qword(status_name, (ULONG)status);
    osvgpu_wddm_record_qword(time_name, (ULONGLONG)system_time.QuadPart);
}

#if OSVGPU_INTERNAL_SAME_BOOT_ADOPT
/* Leave a record that lets the next start in this boot adopt the rings.
 * Arm C sends no function 47: after it the host refuses the old rings. It
 * frees the root client instead, so the host drops this instance's RM objects
 * while the transport stays live. It records only if that exchange got a
 * valid reply (freed, or refused by RM: the next start frees again), the
 * descriptors still name this context's pages and both rings are at rest, and
 * it leaves this context unable to send another RPC or to start again: a fresh
 * AddDevice adopts. The record lives in the volatile HARDWARE hive, so no
 * reboot, warm or after a crash, can see it. */
#if !defined(OSVGPU_WDDM_REPLAY) || !defined(osvgpu_wddm_record_adopt_state)
static void osvgpu_wddm_record_adopt_state(osvgpu_wddm_adapter *adapter)
{
    osvgpu_wddm_adopt_record record = {0};
    osvgpu_wddm_ring_pair expected, before = {0}, after = {0};
    ULONGLONG send_positions = 0, recv_positions = 0, freed = ~0ull;
    UNICODE_STRING name;
    HANDLE key;
    NTSTATUS status, record_status = STATUS_DEVICE_NOT_READY;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || !adapter->source_identity_chars ||
        adapter->bar0 == NULL)
        return;
    RtlInitUnicodeString(&name, adapter->source_identity_instance);
    KeWaitForSingleObject(&osvgpu_wddm_unload_mutex, Executive, KernelMode, FALSE, NULL);
    status = osvgpu_wddm_open_unload_key(&key, TRUE);
    if (status != STATUS_SUCCESS)
        goto done;

    status = ZwDeleteValueKey(key, &name);
    if (status != STATUS_SUCCESS && status != STATUS_OBJECT_NAME_NOT_FOUND)
        goto close;
    status = STATUS_DEVICE_NOT_READY;
    ExAcquireFastMutex(&adapter->escape_mutex);
    if (!adapter->graphics_restart_blocked && adapter->rings_published &&
        adapter->message_published && adapter->guest_info_complete &&
        !adapter->rpc_poisoned && adapter->send_page != NULL &&
        adapter->recv_page != NULL && adapter->message_page != NULL &&
        osvgpu_wddm_bar_has_dword(adapter, OSVGPU_BAR0_RPC + OSVGPU_RPC_DOORBELL) &&
        osvgpu_wddm_ring_descriptors(adapter->send_pfn, adapter->recv_pfn, &expected) &&
        osvgpu_wddm_read_ring_pair(adapter, &before) &&
        osvgpu_wddm_same_ring_pair(before, expected)) {
        /* Preserve unload -> escape -> RPC ordering. Escape serializes runtime
         * encoders. Taking rpc_mutex drains a running exchange and closes
         * admission before encoding FREE. Only this call can bypass the gate. */
        ExAcquireFastMutex(&adapter->rpc_mutex);
        adapter->rpc_closing = TRUE;
        ExReleaseFastMutex(&adapter->rpc_mutex);
        status = osvgpu_wddm_free_root_client(adapter, &freed, TRUE);
        adapter->graphics_restart_blocked = TRUE;
        ExAcquireFastMutex(&adapter->rpc_mutex);
        adapter->rpc_poisoned = TRUE;
        send_positions = osvgpu_wddm_ring_positions(adapter->send_page);
        recv_positions = osvgpu_wddm_ring_positions(adapter->recv_page);
        record.rpc_sequence = (ULONG)adapter->rpc_sequence;
        ExReleaseFastMutex(&adapter->rpc_mutex);
        if ((status == STATUS_SUCCESS || status == STATUS_UNSUCCESSFUL) &&
            osvgpu_wddm_read_ring_pair(adapter, &after) &&
            osvgpu_wddm_same_ring_pair(after, expected) &&
            osvgpu_wddm_ring_at_rest(send_positions) &&
            osvgpu_wddm_ring_at_rest(recv_positions)) {
            adapter->adopt_client_freed = status == STATUS_SUCCESS;
            record.version = OSVGPU_ADOPT_RECORD_VERSION;
            record.flags = OSVGPU_ADOPT_MODE;
            record.layout = osvgpu_wddm_adopt_layout_v4;
            record.send_pfn = adapter->send_pfn;
            record.recv_pfn = adapter->recv_pfn;
            record.message_pfn = (uint64_t)MmGetPhysicalAddress(
                adapter->message_page).QuadPart >> PAGE_SHIFT;
            record.send_va = (uint64_t)(ULONG_PTR)adapter->send_page;
            record.recv_va = (uint64_t)(ULONG_PTR)adapter->recv_page;
            record.message_va = (uint64_t)(ULONG_PTR)adapter->message_page;
            record.send_put = (ULONG)send_positions;
            record.recv_put = (ULONG)recv_positions;
            /* Refused by RM in both forms: the last form's nonzero result. */
            record.session_state = status == STATUS_SUCCESS ? 0 : (ULONG)(freed >> 32);
            record_status = STATUS_SUCCESS;
        }
    }
    osvgpu_wddm_escape_unlock(adapter);
    if (record_status == STATUS_SUCCESS)
        record_status = ZwSetValueKey(key, &name, 0, REG_BINARY, (PVOID)&record,
                                      sizeof(record));
close:
    ZwClose(key);
done:
    KeReleaseMutex(&osvgpu_wddm_unload_mutex, FALSE);
    osvgpu_wddm_record_qword(L"SessionFreeStopTrace", freed);
    osvgpu_wddm_record_qword(L"UnloadRpcStatusTrace", (ULONG)status);
    osvgpu_wddm_record_qword(L"UnloadProofStatusTrace", (ULONG)record_status);
    osvgpu_wddm_record_qword(L"UnloadDescriptorBeforeSend", before.send);
    osvgpu_wddm_record_qword(L"UnloadDescriptorBeforeRecv", before.recv);
    osvgpu_wddm_record_qword(L"UnloadDescriptorAfterSend", after.send);
    osvgpu_wddm_record_qword(L"UnloadDescriptorAfterRecv", after.recv);
    osvgpu_wddm_record_qword(L"UnloadSendPositionsTrace", send_positions);
    osvgpu_wddm_record_qword(L"UnloadRecvPositionsTrace", recv_positions);
}
#endif
#endif

static VOID osvgpu_wddm_release_private_backings(osvgpu_wddm_adapter *adapter,
    BOOLEAN remove);

static NTSTATUS NTAPI osvgpu_wddm_stop_device(PVOID miniport_context)
{
    osvgpu_wddm_adapter *adapter = miniport_context;
    NTSTATUS export_status;
    if (adapter == NULL) {
        osvgpu_wddm_record_teardown_status(L"StopDeviceStatusTrace",
            L"StopDeviceTime100nsTrace", STATUS_INVALID_PARAMETER);
        return STATUS_INVALID_PARAMETER;
    }
#if OSVGPU_INTERNAL_SCREEN_CAPTURE
    osvgpu_wddm_drain_capture_probe(adapter);
#endif
    /* Stop source-identity observations before waiting on the VSync path. */
    InterlockedExchange(&adapter->preempt_capture.enabled, 0);
    InterlockedExchange(&adapter->preempt_capture.stopped, 1);
    InterlockedExchange64(&adapter->source_identity_start, 0);
    osvgpu_wddm_post_stop(adapter);
    osvgpu_wddm_stop_vsync(adapter);
    osvgpu_wddm_stop_graphics_completion(adapter);
    KeFlushQueuedDpcs();
    osvgpu_wddm_wait_graphics_snapshot_workers(adapter);
#if OSVGPU_INTERNAL_GPUMMU
    osvgpu_wddm_gpuva_forget(adapter);
#endif
#if OSVGPU_DIAGNOSTIC_VA_DRAIN_TAG
    osvgpu_wddm_va_tags_save(adapter, OSVGPU_VA_TAGS_STOP);
#endif
    export_status = osvgpu_wddm_preempt_export(adapter,
        L"StopDevicePreemptTelemetryV1");
    osvgpu_wddm_record_qword(L"StopDevicePreemptTelemetryStatus",
        (ULONG)export_status);
    osvgpu_wddm_record_binary(L"StopDevicePreemptReceiptTrace",
        &adapter->graphics_stop_preempt_receipt,
        sizeof(adapter->graphics_stop_preempt_receipt));
#if OSVGPU_INTERNAL_SAME_BOOT_ADOPT
    osvgpu_wddm_record_adopt_state(adapter);
#endif
    osvgpu_wddm_release_private_backings(adapter, FALSE);
    osvgpu_wddm_unmap_bar(adapter);
    /* Host-visible pages require a separate host retirement guarantee. */
    osvgpu_wddm_free_unpublished(adapter);
    RtlZeroMemory(&adapter->dxgk, sizeof(adapter->dxgk));
    osvgpu_wddm_record_teardown_status(L"StopDeviceStatusTrace",
        L"StopDeviceTime100nsTrace", STATUS_SUCCESS);
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI osvgpu_wddm_stop_device_logged(PVOID miniport_context)
{
    osvgpu_ringlog_append(OSVGPU_RINGLOG_STOP_ENTER, 0, 0);
    const NTSTATUS status = osvgpu_wddm_stop_device(miniport_context);
    osvgpu_ringlog_append(OSVGPU_RINGLOG_STOP_RETURN, 0, (ULONG)status);
    return status;
}

#if OSVGPU_INTERNAL_SAME_BOOT_ADOPT
static void osvgpu_wddm_release_adopt_session_pages(osvgpu_wddm_adapter *adapter)
{
    PVOID *const pages[] = {
        &adapter->system_memory_page, &adapter->destination_page,
        &adapter->ce_userd_page, &adapter->ce_gpfifo_page, &adapter->ce_push_page,
        &adapter->graphics_userd_page, &adapter->graphics_gpfifo_page, &adapter->graphics_push_page,
        &adapter->nvenc_userd_page, &adapter->nvenc_gpfifo_page, &adapter->nvenc_push_page,
        &adapter->shared_compute.userd_page, &adapter->shared_compute.gpfifo_page,
        &adapter->shared_compute.push_page, &adapter->graphics_target_page,
    };
    ULONG released = 0;

    /* The acknowledged root free retires the channels, GPU maps and RM
     * memory objects that refer to these adapter-owned pages. Retain the
     * pages on uncertain/refused teardown, and leave the transport live. */
    if (!adapter->adopt_client_freed)
        return;
    for (ULONG i = 0; i < RTL_NUMBER_OF(pages); ++i) {
        if (*pages[i]) {
            MmFreeContiguousMemory(*pages[i]);
            *pages[i] = NULL;
            ++released;
        }
    }
    osvgpu_wddm_record_qword(L"SessionPagesReleasedTrace", released);
}
#endif

static NTSTATUS NTAPI osvgpu_wddm_remove_device(PVOID miniport_context)
{
    osvgpu_wddm_adapter *adapter = miniport_context;
    NTSTATUS export_status;
    if (adapter == NULL) {
        osvgpu_wddm_record_teardown_status(L"RemoveDeviceStatusTrace",
            L"RemoveDeviceTime100nsTrace", STATUS_INVALID_PARAMETER);
        return STATUS_INVALID_PARAMETER;
    }
#if OSVGPU_INTERNAL_SCREEN_CAPTURE
    osvgpu_wddm_drain_capture_probe(adapter);
#endif
    /* Stop source-identity observations before waiting on the VSync path. */
    InterlockedExchange(&adapter->preempt_capture.enabled, 0);
    InterlockedExchange(&adapter->preempt_capture.stopped, 1);
    InterlockedExchange64(&adapter->source_identity_start, 0);
    osvgpu_wddm_post_stop(adapter);
    osvgpu_wddm_stop_vsync(adapter);
    osvgpu_wddm_stop_graphics_completion(adapter);
    KeFlushQueuedDpcs();
    osvgpu_wddm_wait_graphics_snapshot_workers(adapter);
#if OSVGPU_INTERNAL_GPUMMU
    osvgpu_wddm_gpuva_forget(adapter);
#endif
    export_status = osvgpu_wddm_preempt_export(adapter,
        L"RemoveDevicePreemptTelemetryV1");
    osvgpu_wddm_record_qword(L"RemoveDevicePreemptTelemetryStatus",
        (ULONG)export_status);
    osvgpu_wddm_release_private_backings(adapter, TRUE);
    osvgpu_wddm_unmap_bar(adapter);
    /* Host-visible pages require a separate host retirement guarantee. */
    osvgpu_wddm_free_unpublished(adapter);
    RtlZeroMemory(&adapter->dxgk, sizeof(adapter->dxgk));
    if (adapter->graphics_snapshot_work_item != NULL)
        IoFreeWorkItem(adapter->graphics_snapshot_work_item);
    IoFreeWorkItem(adapter->graphics_timeout_work_item);
#if OSVGPU_INTERNAL_SAME_BOOT_ADOPT
    osvgpu_wddm_release_adopt_session_pages(adapter);
#endif
#if OSVGPU_INTERNAL_HW_CURSOR
    if (adapter->pointer)
        ExFreePoolWithTag(adapter->pointer, OSVGPU_WDDM_TAG);
#endif
    ExFreePoolWithTag(adapter, OSVGPU_WDDM_TAG);
    osvgpu_wddm_record_teardown_status(L"RemoveDeviceStatusTrace",
        L"RemoveDeviceTime100nsTrace", STATUS_SUCCESS);
    return STATUS_SUCCESS;
}

#if OSVGPU_INTERNAL_HDR_SCANOUT
static NTSTATUS APIENTRY osvgpu_wddm_set_target_colorimetry(
    IN_CONST_HANDLE adapter_handle, D3DDDI_VIDEO_PRESENT_TARGET_ID target,
    DXGK_COLORIMETRY colorimetry)
{
    osvgpu_wddm_adapter *adapter = (osvgpu_wddm_adapter *)adapter_handle;
    KIRQL old_irql;
    if (adapter == NULL || target != 0)
        return STATUS_INVALID_PARAMETER;
    KeAcquireSpinLock(&adapter->vsync_lock, &old_irql);
    adapter->adjusted_colorimetry = colorimetry;
    KeReleaseSpinLock(&adapter->vsync_lock, old_irql);
    return STATUS_SUCCESS;
}
#endif

static NTSTATUS APIENTRY osvgpu_wddm_query_adapter_info(
    HANDLE adapter_handle,
    CONST DXGKARG_QUERYADAPTERINFO *query)
{
    DXGK_DRIVERCAPS *caps;
    ULONG qai_sequence;
    ULONG caps_bytes;
    LARGE_INTEGER qai_time;

    if (query == NULL) {
        osvgpu_wddm_record_qword(L"QueryAdapterInfoLastTypeTrace",
                                 0xffffffffffffffffull);
        osvgpu_wddm_record_qword(L"QueryAdapterInfoStatusTrace",
                                 STATUS_INVALID_PARAMETER);
        return STATUS_INVALID_PARAMETER;
    }
    qai_sequence = (ULONG)InterlockedIncrement(&osvgpu_wddm_qai_sequence);
    KeQuerySystemTimePrecise(&qai_time);
    osvgpu_wddm_record_qword(L"QueryAdapterInfoLastTypeTrace", query->Type);
    osvgpu_wddm_record_qword(L"QueryAdapterInfoInputSizeTrace",
                             query->InputDataSize);
    osvgpu_wddm_record_qword(L"QueryAdapterInfoOutputSizeTrace",
                             query->OutputDataSize);
    osvgpu_wddm_record_qai(qai_sequence, L"Type", query->Type);
    osvgpu_wddm_record_qai(qai_sequence, L"Input", query->InputDataSize);
    osvgpu_wddm_record_qai(qai_sequence, L"Output", query->OutputDataSize);
    osvgpu_wddm_record_qai(qai_sequence, L"Time100ns",
                           (ULONGLONG)qai_time.QuadPart);
    if (query->Type == DXGKQAITYPE_UMDRIVERPRIVATE &&
        query->OutputDataSize == OSVGPU_NVUMD_RECORD_BYTES &&
        query->pOutputData != NULL) {
        /* NVIDIA's user-mode libraries ask for their own adapter record
         * (card #594). It is written in place: it is too large for the
         * kernel stack. Without the host's GR geometry the record is
         * refused rather than sent with zero GPC and TPC counts (#601). */
        const osvgpu_wddm_adapter *nv_adapter =
            (const osvgpu_wddm_adapter *)adapter_handle;
        if (nv_adapter == NULL || !nv_adapter->nvumd_geometry_valid) {
            osvgpu_wddm_record_qai(qai_sequence, L"Status", STATUS_NOT_SUPPORTED);
            return STATUS_NOT_SUPPORTED;
        }
        osvgpu_nvumd_record_fill(query->pOutputData);
        osvgpu_nvumd_record_set_device(query->pOutputData,
            OSVGPU_NVUMD_DEVICE_NAME_FALLBACK, OSVGPU_WDDM_FRAMEBUFFER_BYTES);
        osvgpu_nvumd_record_set_geometry(query->pOutputData,
                                         &nv_adapter->nvumd_geometry);
        osvgpu_wddm_record_qai(qai_sequence, L"Status", STATUS_SUCCESS);
        return STATUS_SUCCESS;
    }
    if (query->Type == DXGKQAITYPE_UMDRIVERPRIVATE) {
        osvgpu_umd_adapter_info record;
        osvgpu_umd_adapter_info *info = &record;
        UINT bytes;
        /* UM driver private queries may include an opaque input request.
         * It is not interpreted here; validate only a conservative bound and
         * return the adapter capability record through pOutputData. A caller
         * built before features3 asks for the 24-byte base form. */
        if (query->InputDataSize > 4096 || query->pOutputData == NULL ||
            (query->OutputDataSize != OSVGPU_UMD_ADAPTER_INFO_BASE_BYTES &&
             query->OutputDataSize < sizeof(record))) {
            osvgpu_wddm_record_qai(qai_sequence, L"Status",
                                   STATUS_BUFFER_TOO_SMALL);
            return STATUS_BUFFER_TOO_SMALL;
        }
        bytes = query->OutputDataSize < sizeof(record) ?
            OSVGPU_UMD_ADAPTER_INFO_BASE_BYTES : (UINT)sizeof(record);
        RtlZeroMemory(info, sizeof(*info));
        info->magic = OSVGPU_UMD_ADAPTER_INFO_MAGIC;
        info->version = OSVGPU_UMD_ADAPTER_INFO_VERSION;
        info->size = bytes;
        if (OSVGPU_INTERNAL_LARGE_IMAGE_BACKING && OSVGPU_INTERNAL_VULKAN_BUFFER_COPY)
            info->features3 |= OSVGPU_UMD_FEATURE3_LARGE_IMAGE_BACKING;
        if (OSVGPU_INTERNAL_FULL_CUBE_BACKING &&
            (info->features3 & OSVGPU_UMD_FEATURE3_LARGE_IMAGE_BACKING))
            info->features3 |= OSVGPU_UMD_FEATURE3_FULL_CUBE_BACKING;
        if (OSVGPU_LARGE_RENDER_TARGET_ENABLED && OSVGPU_SPIRV_RENDER_PASS_ENABLED)
            info->features3 |= OSVGPU_UMD_FEATURE3_LARGE_RENDER_TARGET;
        info->features3 |= OSVGPU_UMD_FEATURE3_LINEAR_COLOR_COPY |
                           OSVGPU_UMD_FEATURE3_A8_COLOR_COPY |
                           OSVGPU_UMD_FEATURE3_COLOR_LEVEL_COPY |
                           OSVGPU_UMD_FEATURE3_BGRX_COLOR_COPY |
                           OSVGPU_UMD_FEATURE3_BGRX_LEVEL_COPY;
        info->device_id = OSVGPU_PCI_DEVICE_W11_04;
        info->features = OSVGPU_UMD_FEATURE_TILED_BC3 |
                         OSVGPU_UMD_FEATURE_BC1_SRGB_STORAGE |
                         OSVGPU_UMD_FEATURE_BC3_SRGB_STORAGE |
                         OSVGPU_UMD_FEATURE_COPY_PAGE |
                         OSVGPU_UMD_FEATURE_GRAPHICS_CLEAR |
                         OSVGPU_UMD_FEATURE_TILED_ARRAY |
                         OSVGPU_UMD_FEATURE_ARRAY_SAMPLE |
                         OSVGPU_UMD_FEATURE_PITCH_2D_ANISO_16 |
                         OSVGPU_UMD_FEATURE_TEXTURE_2D_ANISO |
                         OSVGPU_UMD_FEATURE_RG32_FLOAT;
        if (OSVGPU_INTERNAL_VULKAN_BUFFER_COPY) {
            info->features |= OSVGPU_UMD_FEATURE_VULKAN_BUFFER_COPY;
            info->reserved |= OSVGPU_UMD_ADAPTER_BUFFER_COPY_PITCH128;
            if (OSVGPU_INTERNAL_VULKAN_OPTIMAL_COLOR) {
                info->reserved |= OSVGPU_UMD_FEATURE2_OPTIMAL_COLOR_COPY;
                if (OSVGPU_INTERNAL_VULKAN_OPTIMAL_FORMATS)
                    info->reserved |= OSVGPU_UMD_FEATURE2_OPTIMAL_COLOR_FORMATS;
                if (OSVGPU_INTERNAL_VULKAN_OPTIMAL_BLIT)
                    info->reserved |= OSVGPU_UMD_FEATURE2_OPTIMAL_COLOR_BLIT;
            }
        }
        if (OSVGPU_INTERNAL_SPIRV_SUBMIT)
            info->features |= OSVGPU_UMD_FEATURE_SPIRV_SUBMIT;
        if (OSVGPU_INTERNAL_SPIRV_COMPUTE)
            info->reserved |= OSVGPU_UMD_FEATURE2_SPIRV_COMPUTE_STORE |
                OSVGPU_UMD_FEATURE2_SPIRV_COMPUTE_TILES |
                OSVGPU_UMD_FEATURE2_SPIRV_COMPUTE_STATIC_STORE;
        if (OSVGPU_INTERNAL_SPIRV_COMPUTE && OSVGPU_INTERNAL_SUBGROUP_BASIC)
            info->reserved |= OSVGPU_UMD_FEATURE2_SPIRV_COMPUTE_SUBGROUP;
        if (bytes == sizeof(*info) && OSVGPU_INTERNAL_PROCESS_COMPUTE && OSVGPU_INTERNAL_SPIRV_COMPUTE)
            info->features3 |= OSVGPU_UMD_FEATURE3_ISOLATED_GENERAL_COMPUTE;
        if (OSVGPU_INTERNAL_GENERAL_DISPATCH_BASE &&
            (info->features3 & OSVGPU_UMD_FEATURE3_ISOLATED_GENERAL_COMPUTE))
            info->features3 |= OSVGPU_UMD_FEATURE3_GENERAL_DISPATCH_BASE;
        if (bytes == sizeof(*info) && OSVGPU_INTERNAL_PROCESS_COMPUTE && OSVGPU_INTERNAL_SPIRV_COMPUTE &&
            OSVGPU_INTERNAL_VULKAN_BUFFER_COPY && OSVGPU_INTERNAL_VULKAN_OPTIMAL_COLOR &&
            OSVGPU_INTERNAL_VULKAN_OPTIMAL_FORMATS) {
            if (OSVGPU_INTERNAL_COMPUTE_STORAGE_IMAGE)
                info->features3 |= OSVGPU_UMD_FEATURE3_COMPUTE_STORAGE_IMAGE;
            if (OSVGPU_INTERNAL_COMPUTE_IMAGE_ATOMICS)
                info->features3 |= OSVGPU_UMD_FEATURE3_COMPUTE_IMAGE_ATOMICS;
        }
        if (OSVGPU_SPIRV_RENDER_PASS_ENABLED) {
            info->features |= OSVGPU_UMD_FEATURE_SPIRV_RENDER_PASS;
            info->reserved |= OSVGPU_UMD_FEATURE2_SPIRV_INDEXED |
                OSVGPU_UMD_FEATURE2_SPIRV_EXTENDED | OSVGPU_UMD_FEATURE2_SPIRV_ATTACHMENT_WORK |
                OSVGPU_UMD_FEATURE2_SPIRV_GRAPHICS_UNIFORM | OSVGPU_UMD_FEATURE2_SPIRV_DEPTH_DRAW |
                OSVGPU_UMD_FEATURE2_SPIRV_DEPTH_CLEAR_RECT | OSVGPU_UMD_FEATURE2_SPIRV_DEPTH_UNIFORM_DRAW |
                OSVGPU_UMD_FEATURE2_SPIRV_DEPTH_BIAS | OSVGPU_UMD_FEATURE2_SPIRV_INSTANCING |
                OSVGPU_UMD_FEATURE2_SPIRV_DEPTH_INSTANCING |
                OSVGPU_UMD_FEATURE2_SHADER_DRAW_PARAMETERS;
            /* The D16 readback packet, in the builds that accept it. The
             * upload bit stays reserved. */
            if (OSVGPU_INTERNAL_D16_READBACK)
                info->reserved |= OSVGPU_UMD_FEATURE2_D16_READBACK;
            if (OSVGPU_D24S8_ENABLED)
                info->features3 |= OSVGPU_UMD_FEATURE3_D24S8;
            if (OSVGPU_INTERNAL_D16_MSAA4 && OSVGPU_INTERNAL_D16_READBACK &&
                OSVGPU_INTERNAL_D16_UPLOAD && OSVGPU_INTERNAL_VULKAN_BUFFER_COPY)
                info->features3 |= OSVGPU_UMD_FEATURE3_D16_MSAA4;
            /* Colour 4x shares F04-06's gate and has its own switch. */
            if (OSVGPU_INTERNAL_RGBA8_MSAA4 &&
                (info->features3 & OSVGPU_UMD_FEATURE3_D16_MSAA4))
                info->features3 |= OSVGPU_UMD_FEATURE3_RGBA8_MSAA4;
        }
        if (OSVGPU_INTERNAL_VULKAN_OCCLUSION && OSVGPU_SPIRV_RENDER_PASS_ENABLED)
            info->reserved |= OSVGPU_UMD_FEATURE2_VULKAN_OCCLUSION;
        if (OSVGPU_INTERNAL_VULKAN_TIMESTAMP && OSVGPU_SPIRV_RENDER_PASS_ENABLED)
            info->features3 |= OSVGPU_UMD_FEATURE3_VULKAN_TIMESTAMP;
#if OSVGPU_COUNTED_DRAW_ENABLED
        info->features3 |= OSVGPU_UMD_FEATURE3_COUNTED_DRAW;
#endif
#if OSVGPU_INTERNAL_D3D9_HAL
        info->features3 |= OSVGPU_UMD_FEATURE3_LINEAR_LEVEL_VIEW |
                           OSVGPU_UMD_FEATURE3_LINEAR_LEVEL_SOURCE;
#endif
#if OSVGPU_TIMESTAMP_PACKET_ENABLED
        info->features3 |= OSVGPU_UMD_FEATURE3_TIMESTAMP_PACKET;
#endif
        if (OSVGPU_SPIRV_RASTER_STATE_ENABLED)
            info->reserved |= OSVGPU_UMD_FEATURE2_SPIRV_RASTER_STATE;
        if (OSVGPU_SPIRV_OUTPUT_STATE_ENABLED)
            info->reserved |= OSVGPU_UMD_FEATURE2_SPIRV_OUTPUT_STATE;
        if (OSVGPU_INTERNAL_SPIRV_UINT8_INDEX && OSVGPU_SPIRV_OUTPUT_STATE_ENABLED)
            info->reserved |= OSVGPU_UMD_FEATURE2_SPIRV_UINT8_INDEX;
        if (OSVGPU_INTERNAL_SPIRV_LIST_RESTART && OSVGPU_SPIRV_OUTPUT_STATE_ENABLED)
            info->reserved |= OSVGPU_UMD_FEATURE2_SPIRV_LIST_RESTART;
        if (OSVGPU_INTERNAL_SPIRV_DEPTH_CLIP_ENABLE && OSVGPU_SPIRV_OUTPUT_STATE_ENABLED)
            info->reserved |= OSVGPU_UMD_FEATURE2_SPIRV_DEPTH_CLIP_ENABLE;
        if (OSVGPU_INTERNAL_SPIRV_DEPTH_CLIP_CONTROL && OSVGPU_SPIRV_OUTPUT_STATE_ENABLED)
            info->reserved |= OSVGPU_UMD_FEATURE2_SPIRV_DEPTH_CLIP_CONTROL;
        if (OSVGPU_SPIRV_SAMPLED_ENABLED) {
            info->reserved |= OSVGPU_UMD_FEATURE2_SPIRV_SAMPLED;
            if (OSVGPU_INTERNAL_VULKAN_OPTIMAL_COLOR && OSVGPU_INTERNAL_VULKAN_BUFFER_COPY &&
                OSVGPU_INTERNAL_VULKAN_OPTIMAL_SAMPLED)
                info->reserved |= OSVGPU_UMD_FEATURE2_SPIRV_OPTIMAL_SAMPLED;
            if (OSVGPU_INTERNAL_VULKAN_OPTIMAL_COLOR && OSVGPU_INTERNAL_VULKAN_BUFFER_COPY &&
                OSVGPU_INTERNAL_VULKAN_OPTIMAL_FORMATS && OSVGPU_INTERNAL_VULKAN_OPTIMAL_SAMPLED &&
                OSVGPU_INTERNAL_VULKAN_EXPANDED_SAMPLED)
                info->features3 |= OSVGPU_UMD_FEATURE3_EXPANDED_SAMPLED;
            if (OSVGPU_INTERNAL_VULKAN_OPTIMAL_COLOR && OSVGPU_INTERNAL_VULKAN_BUFFER_COPY &&
                OSVGPU_INTERNAL_VULKAN_OPTIMAL_FORMATS && OSVGPU_INTERNAL_VULKAN_OPTIMAL_SAMPLED &&
                OSVGPU_INTERNAL_VULKAN_FLOAT_SAMPLED)
                info->features3 |= OSVGPU_UMD_FEATURE3_FLOAT_SAMPLED;
            if (OSVGPU_INTERNAL_VULKAN_OPTIMAL_COLOR && OSVGPU_INTERNAL_VULKAN_BUFFER_COPY &&
                OSVGPU_INTERNAL_VULKAN_OPTIMAL_FORMATS && OSVGPU_INTERNAL_VULKAN_OPTIMAL_SAMPLED &&
                OSVGPU_INTERNAL_VULKAN_INTEGER_SAMPLED)
                info->features3 |= OSVGPU_UMD_FEATURE3_INTEGER_SAMPLED;
            if (OSVGPU_INTERNAL_VULKAN_OPTIMAL_COLOR && OSVGPU_INTERNAL_VULKAN_BUFFER_COPY &&
                OSVGPU_INTERNAL_VULKAN_OPTIMAL_FORMATS && OSVGPU_INTERNAL_VULKAN_OPTIMAL_SAMPLED &&
                OSVGPU_INTERNAL_VULKAN_PACKED_FLOAT_SAMPLED)
                info->features3 |= OSVGPU_UMD_FEATURE3_PACKED_FLOAT_SAMPLED;
        }
        if (OSVGPU_SPIRV_SAMPLED_ENABLED && OSVGPU_INTERNAL_SPIRV_SPATIAL_TEXTURES &&
            (info->features3 & OSVGPU_UMD_FEATURE3_LARGE_IMAGE_BACKING))
            info->features3 |= OSVGPU_UMD_FEATURE3_SPIRV_SPATIAL_TEXTURES;
        if (OSVGPU_INTERNAL_SPIRV_MIP_CHAINS &&
            (info->reserved & OSVGPU_UMD_FEATURE2_SPIRV_OPTIMAL_SAMPLED))
            info->features3 |= OSVGPU_UMD_FEATURE3_SPIRV_MIP_CHAINS;
        if (OSVGPU_SPIRV_OPTIMAL_RGBA8_TARGET_ENABLED && OSVGPU_SPIRV_SAMPLED_ENABLED)
            info->reserved |= OSVGPU_UMD_FEATURE2_SAMPLED_D16;
        if (OSVGPU_SPIRV_OPTIMAL_RGBA8_TARGET_ENABLED)
            info->features3 |= OSVGPU_UMD_FEATURE3_OPTIMAL_RGBA8_TARGET | OSVGPU_UMD_FEATURE3_VERTEX_INDEX_DRAW;
        if (OSVGPU_SPIRV_OPTIMAL_16BIT_TARGET_ENABLED)
            info->features3 |= OSVGPU_UMD_FEATURE3_OPTIMAL_16BIT_TARGET;
        if (OSVGPU_SPIRV_OPTIMAL_32BIT_TARGET_ENABLED)
            info->features3 |= OSVGPU_UMD_FEATURE3_OPTIMAL_32BIT_TARGET;
        if (OSVGPU_SPIRV_OPTIMAL_PACKED_TARGET_ENABLED)
            info->features3 |= OSVGPU_UMD_FEATURE3_OPTIMAL_PACKED_TARGET;
        if (OSVGPU_INTERNAL_GEOMETRY_DRAW)
            info->features |= OSVGPU_UMD_FEATURE_GEOMETRY_DRAW;
        if (OSVGPU_INTERNAL_BC3_SRGB_DRAW)
            info->features |= OSVGPU_UMD_FEATURE_BC3_SRGB_DRAW;
        if (OSVGPU_INTERNAL_BC3_SAMPLE)
            info->features |= OSVGPU_UMD_FEATURE_BC3_SAMPLE;
        if (OSVGPU_INTERNAL_RG32_ARRAY_STORAGE)
            info->features |= OSVGPU_UMD_FEATURE_RG32_ARRAY_STORAGE;
        if (OSVGPU_BGRA_SRGB_ARRAY_SAMPLE_BUILD)
            info->features |= OSVGPU_UMD_FEATURE_BGRA_SRGB_ARRAY_SAMPLE;
        if (OSVGPU_INTERNAL_TILED_RGBA32_1D)
            info->features |= OSVGPU_UMD_FEATURE_TILED_RGBA32_1D;
        if (OSVGPU_INTERNAL_RGBA8_4X)
            info->features3 |= OSVGPU_UMD_FEATURE3_ALPHA_COVERAGE_4X;
        if (OSVGPU_INTERNAL_ALPHA_COVERAGE_1X)
            info->features |= OSVGPU_UMD_FEATURE_ALPHA_COVERAGE_1X;
        if (OSVGPU_INTERNAL_BGRA_SRGB_ARRAY)
            info->features |= OSVGPU_UMD_FEATURE_BGRA_SRGB_ARRAY;
        if (OSVGPU_BC1_PITCH_ANISO_BUILD)
            info->features |= OSVGPU_UMD_FEATURE_BC1_PITCH_ANISO;
        if (OSVGPU_RG32_HORIZONTAL_BLUR_BUILD)
            info->features |= OSVGPU_UMD_FEATURE_RG32_HORIZONTAL_BLUR;
        if (OSVGPU_RG32_VERTICAL_BLUR_BUILD)
            info->features |= OSVGPU_UMD_FEATURE_RG32_VERTICAL_BLUR;
        if (OSVGPU_BC1_MIP_SAMPLE_BUILD)
            info->features |= OSVGPU_UMD_FEATURE_TILED_BC1_SRGB;
        if (OSVGPU_INTERNAL_BC1_SRGB_SAMPLE)
            info->features |= OSVGPU_UMD_FEATURE_BC1_SRGB_SAMPLE;
        if (OSVGPU_INTERNAL_FP16_CUBE_STORAGE)
            info->features |= OSVGPU_UMD_FEATURE_FP16_CUBE_STORAGE;
        if (OSVGPU_BC3_SCENE_DRAW_BUILD)
            info->features |= OSVGPU_UMD_FEATURE_BC3_SCENE_DRAW;
        if (OSVGPU_RG32_SCENE_DRAW_BUILD)
            info->features |= OSVGPU_UMD_FEATURE_RG32_SCENE_DRAW;
        if (OSVGPU_SCENE_SAMPLER_BUILD)
            info->features |= OSVGPU_UMD_FEATURE_SCENE_SAMPLER;
        if (OSVGPU_INTERNAL_BC3_MIP_SAMPLE)
            info->features |= OSVGPU_UMD_FEATURE_BC3_MIP_SAMPLE;
        const BOOLEAN d3d11_compute = OSVGPU_INTERNAL_D3D11_COMPUTE &&
            OSVGPU_INTERNAL_COMPUTE_STORAGE_IMAGE &&
            (info->features3 & OSVGPU_UMD_FEATURE3_ISOLATED_GENERAL_COMPUTE);
        if ((OSVGPU_INTERNAL_WGC_SHARED_RGBA16F || OSVGPU_INTERNAL_TYPED_BC ||
             OSVGPU_INTERNAL_D3D_MSAA_EXTENDED || d3d11_compute) &&
            query->OutputDataSize == sizeof(osvgpu_umd_adapter_info_extended)) {
            osvgpu_umd_adapter_info_extended extended;
            extended.base = record;
            extended.base.size = sizeof(extended);
            extended.features4 = ((OSVGPU_INTERNAL_WGC_SHARED_RGBA16F ? OSVGPU_UMD_FEATURE4_SHARED_RGBA16F : 0u) |
                (OSVGPU_INTERNAL_TYPED_BC ? OSVGPU_UMD_FEATURE4_TYPED_BC : 0u) |
                (OSVGPU_INTERNAL_D3D_MSAA_EXTENDED ? OSVGPU_UMD_FEATURE4_D3D_MSAA_EXTENDED : 0u) |
                (d3d11_compute ? OSVGPU_UMD_FEATURE4_D3D11_COMPUTE : 0u));
            RtlCopyMemory(query->pOutputData, &extended, sizeof(extended));
        } else {
            RtlCopyMemory(query->pOutputData, &record, bytes);
        }
        osvgpu_wddm_record_qai(qai_sequence, L"Status", STATUS_SUCCESS);
        return STATUS_SUCCESS;
    }
#if DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_6
    if (query->Type == DXGKQAITYPE_WDDMDEVICECAPS) {
        DXGK_WDDMDEVICECAPS *wddm_caps;
        DXGK_WDDMDEVICECAPSIN *wddm_caps_in;

        if (query->pOutputData == NULL ||
            query->OutputDataSize < sizeof(*wddm_caps) ||
            query->pInputData == NULL ||
            query->InputDataSize < sizeof(*wddm_caps_in)) {
            osvgpu_wddm_record_qword(L"QueryAdapterInfoStatusTrace",
                                     STATUS_BUFFER_TOO_SMALL);
            osvgpu_wddm_record_qai(qai_sequence, L"Status", STATUS_BUFFER_TOO_SMALL);
            return STATUS_BUFFER_TOO_SMALL;
        }
        wddm_caps_in = query->pInputData;
        wddm_caps = query->pOutputData;
        osvgpu_wddm_record_qword(L"WddmCapsInputInterfaceTrace",
                                 wddm_caps_in->DxgkrnlInterfaceVersion);
        RtlZeroMemory(wddm_caps, sizeof(*wddm_caps));
        /* Report the same capability version as the WDDM 2.9 initializer. */
        wddm_caps->WDDMVersion = DXGKDDI_WDDMv2_9;
        osvgpu_wddm_record_qword(L"WddmCapsOutputVersionTrace",
                                 wddm_caps->WDDMVersion);
        osvgpu_wddm_record_qword(L"QueryAdapterInfoStatusTrace",
                                 STATUS_SUCCESS);
        osvgpu_wddm_record_qai(qai_sequence, L"Status", STATUS_SUCCESS);
        return STATUS_SUCCESS;
    }
#endif
#if DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_4
    if (query->Type == DXGKQAITYPE_ADAPTERPERFDATA_CAPS) {
        ULONG *physical_adapter_index;
        DXGK_ADAPTER_PERFDATACAPS *perf_caps;

        if (query->pInputData == NULL ||
            query->InputDataSize < sizeof(*physical_adapter_index) ||
            query->pOutputData == NULL ||
            query->OutputDataSize < sizeof(*perf_caps)) {
            osvgpu_wddm_record_qai(qai_sequence, L"Status",
                                   STATUS_BUFFER_TOO_SMALL);
            return STATUS_BUFFER_TOO_SMALL;
        }
        physical_adapter_index = query->pInputData;
        if (*physical_adapter_index != 0) {
            osvgpu_wddm_record_qai(qai_sequence, L"Status",
                                   STATUS_INVALID_PARAMETER);
            return STATUS_INVALID_PARAMETER;
        }
        /* This display-only virtual adapter does not expose hardware
         * telemetry. Zero means no reported telemetry limits. */
        perf_caps = query->pOutputData;
        RtlZeroMemory(perf_caps, sizeof(*perf_caps));
        osvgpu_wddm_record_qai(qai_sequence, L"MaxMemoryBandwidth",
                               perf_caps->MaxMemoryBandwidth);
        osvgpu_wddm_record_qai(qai_sequence, L"MaxPCIEBandwidth",
                               perf_caps->MaxPCIEBandwidth);
        osvgpu_wddm_record_qai(qai_sequence, L"Status", STATUS_SUCCESS);
        return STATUS_SUCCESS;
    }
    if (query->Type == DXGKQAITYPE_GPUVERSION) {
        ULONG *physical_adapter_index;
        DXGK_GPUVERSION *gpu_version;
        static const WCHAR architecture[] = L"Ada";

        if (query->pInputData == NULL ||
            query->InputDataSize < sizeof(*physical_adapter_index) ||
            query->pOutputData == NULL ||
            query->OutputDataSize < sizeof(*gpu_version)) {
            osvgpu_wddm_record_qai(qai_sequence, L"Status",
                                   STATUS_BUFFER_TOO_SMALL);
            return STATUS_BUFFER_TOO_SMALL;
        }
        physical_adapter_index = query->pInputData;
        if (*physical_adapter_index != 0) {
            osvgpu_wddm_record_qai(qai_sequence, L"Status",
                                   STATUS_INVALID_PARAMETER);
            return STATUS_INVALID_PARAMETER;
        }
        gpu_version = query->pOutputData;
        RtlZeroMemory(gpu_version, sizeof(*gpu_version));
        /* The guest-visible device is an Ada-generation vGPU. Its physical
         * VBIOS version is not exposed by this driver. */
        RtlCopyMemory(gpu_version->GpuArchitecture, architecture,
                      sizeof(architecture));
        osvgpu_wddm_record_qai(qai_sequence, L"ArchitectureChars",
                               RTL_NUMBER_OF(architecture) - 1);
        osvgpu_wddm_record_qai(qai_sequence, L"Status", STATUS_SUCCESS);
        return STATUS_SUCCESS;
    }
#endif
#if DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_4
    if (query->Type == DXGKQAITYPE_NODEPERFDATA) {
        ULONG *node_ordinal;
        DXGK_NODE_PERFDATA *node_data;

        if (query->pInputData == NULL ||
            query->InputDataSize < sizeof(*node_ordinal) ||
            query->pOutputData == NULL ||
            query->OutputDataSize < sizeof(*node_data)) {
            osvgpu_wddm_record_qai(qai_sequence, L"Status",
                                   STATUS_BUFFER_TOO_SMALL);
            return STATUS_BUFFER_TOO_SMALL;
        }
        node_ordinal = query->pInputData;
        if (*node_ordinal != 0) {
            osvgpu_wddm_record_qai(qai_sequence, L"Status",
                                   STATUS_INVALID_PARAMETER);
            return STATUS_INVALID_PARAMETER;
        }
        /* This vGPU does not export engine frequency or voltage sensors. */
        node_data = query->pOutputData;
        RtlZeroMemory(node_data, sizeof(*node_data));
        osvgpu_wddm_record_qai(qai_sequence, L"NodeOrdinal", *node_ordinal);
        osvgpu_wddm_record_qai(qai_sequence, L"Status", STATUS_SUCCESS);
        return STATUS_SUCCESS;
    }
    if (query->Type == DXGKQAITYPE_ADAPTERPERFDATA) {
        ULONG *physical_adapter_index;
        DXGK_ADAPTER_PERFDATA *adapter_data;

        if (query->pInputData == NULL ||
            query->InputDataSize < sizeof(*physical_adapter_index) ||
            query->pOutputData == NULL ||
            query->OutputDataSize < sizeof(*adapter_data)) {
            osvgpu_wddm_record_qai(qai_sequence, L"Status",
                                   STATUS_BUFFER_TOO_SMALL);
            return STATUS_BUFFER_TOO_SMALL;
        }
        physical_adapter_index = query->pInputData;
        if (*physical_adapter_index != 0) {
            osvgpu_wddm_record_qai(qai_sequence, L"Status",
                                   STATUS_INVALID_PARAMETER);
            return STATUS_INVALID_PARAMETER;
        }
        /* Telemetry is not collected; return an explicitly empty sample. */
        adapter_data = query->pOutputData;
        RtlZeroMemory(adapter_data, sizeof(*adapter_data));
        osvgpu_wddm_record_qai(qai_sequence, L"PhysicalAdapterIndex",
                               *physical_adapter_index);
        osvgpu_wddm_record_qai(qai_sequence, L"Status", STATUS_SUCCESS);
        return STATUS_SUCCESS;
    }
#endif
    if (query->Type == DXGKQAITYPE_NUMPOWERCOMPONENTS) {
        if (query->pOutputData == NULL ||
            query->OutputDataSize < sizeof(ULONG)) {
            osvgpu_wddm_record_qai(qai_sequence, L"Status",
                                   STATUS_BUFFER_TOO_SMALL);
            return STATUS_BUFFER_TOO_SMALL;
        }
        *(ULONG *)query->pOutputData = 0;
        osvgpu_wddm_record_qai(qai_sequence, L"Status", STATUS_SUCCESS);
        return STATUS_SUCCESS;
    }
#if DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM1_3
    if (query->Type == DXGKQAITYPE_HISTORYBUFFERPRECISION) {
        DXGKARG_HISTORYBUFFERPRECISION *precision;
        if (query->pOutputData == NULL ||
            query->OutputDataSize < sizeof(*precision)) {
            osvgpu_wddm_record_qai(qai_sequence, L"Status",
                                   STATUS_BUFFER_TOO_SMALL);
            return STATUS_BUFFER_TOO_SMALL;
        }
        precision = query->pOutputData;
        precision->PrecisionBits = 64;
        osvgpu_wddm_record_qai(qai_sequence, L"Status", STATUS_SUCCESS);
        return STATUS_SUCCESS;
    }
#endif
#if DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_2
    if (query->Type == DXGKQAITYPE_QUERYCOLORIMETRYOVERRIDES) {
        const DXGK_QUERYCOLORIMETRYOVERRIDESIN *in;
        DXGK_COLORIMETRY *out;

        if (query->pInputData == NULL ||
            query->InputDataSize < sizeof(*in) ||
            query->pOutputData == NULL ||
            query->OutputDataSize < sizeof(*out)) {
            osvgpu_wddm_record_qword(L"QueryAdapterInfoStatusTrace",
                                     STATUS_BUFFER_TOO_SMALL);
            osvgpu_wddm_record_qai(qai_sequence, L"Status",
                                   STATUS_BUFFER_TOO_SMALL);
            return STATUS_BUFFER_TOO_SMALL;
        }
        in = query->pInputData;
        if (in->TargetId != 0) {
            osvgpu_wddm_record_qai(qai_sequence, L"Status",
                                   STATUS_INVALID_PARAMETER);
            return STATUS_INVALID_PARAMETER;
        }

        out = query->pOutputData;
        RtlZeroMemory(out, sizeof(*out));
#if OSVGPU_INTERNAL_HDR_SCANOUT
        /* BT.2020 with D65, in 10-bit EDID chromaticity coordinates.
         * This virtual target uses the luminance of the HDR EDID block. */
        out->RedPoint = (D3DKMDT_2DREGION){725, 299};
        out->GreenPoint = (D3DKMDT_2DREGION){174, 816};
        out->BluePoint = (D3DKMDT_2DREGION){134, 47};
        out->WhitePoint = (D3DKMDT_2DREGION){320, 337};
        out->MinLuminance = 492;
        out->MaxLuminance = 8000000;
        out->MaxFullFrameLuminance = 4000000;
        out->FormatBitDepths.Rgb = D3DKMDT_BITS_PER_COMPONENT_08 | D3DKMDT_BITS_PER_COMPONENT_10;
        out->StandardColorimetryFlags.BT2020RGB = 1;
        out->StandardColorimetryFlags.ST2084 = 1;
#endif
        osvgpu_wddm_record_qai(qai_sequence, L"Status", STATUS_SUCCESS);
        return STATUS_SUCCESS;
    }
#endif
#if DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_0
    if (query->Type == DXGKQAITYPE_DISPLAY_DRIVERCAPS_EXTENSION) {
        DXGK_DISPLAY_DRIVERCAPS_EXTENSION *display_caps;

        if (query->pOutputData == NULL ||
            query->OutputDataSize < sizeof(*display_caps)) {
            osvgpu_wddm_record_qword(L"QueryAdapterInfoStatusTrace",
                                     STATUS_BUFFER_TOO_SMALL);
            osvgpu_wddm_record_qai(qai_sequence, L"Status",
                                   STATUS_BUFFER_TOO_SMALL);
            return STATUS_BUFFER_TOO_SMALL;
        }
        display_caps = query->pOutputData;
        RtlZeroMemory(display_caps, sizeof(*display_caps));
#if OSVGPU_INTERNAL_HDR_SCANOUT
        display_caps->HdrFP16ScanoutSupport = 1;
        display_caps->HdrARGB10ScanoutSupport = 1;
        display_caps->Hdr10MetadataSupport = 1;
#endif
        osvgpu_wddm_record_qai(qai_sequence, L"Status", STATUS_SUCCESS);
        return STATUS_SUCCESS;
    }
#endif
#if DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_3
    if (query->Type == DXGKQAITYPE_DISPLAYID_DESCRIPTOR) {
        const DXGK_QAITARGETIN *in;

        if (query->pInputData == NULL ||
            query->InputDataSize < sizeof(*in) ||
            query->pOutputData == NULL || query->OutputDataSize < sizeof(ULONG)) {
            osvgpu_wddm_record_qword(L"QueryAdapterInfoStatusTrace",
                                     STATUS_BUFFER_TOO_SMALL);
            osvgpu_wddm_record_qai(qai_sequence, L"Status",
                                   STATUS_BUFFER_TOO_SMALL);
            return STATUS_BUFFER_TOO_SMALL;
        }
        in = query->pInputData;
        if (in->TargetId != 0) {
            osvgpu_wddm_record_qai(qai_sequence, L"Status",
                                   STATUS_INVALID_PARAMETER);
            return STATUS_INVALID_PARAMETER;
        }

        /* The virtual output has no integrated-panel DisplayID payload. A
         * zeroed output reports no panel-specific descriptor; its EDID is
         * supplied by QueryDeviceDescriptor for this external target. */
        RtlZeroMemory(query->pOutputData, query->OutputDataSize);
        osvgpu_wddm_record_qai(qai_sequence, L"Status", STATUS_SUCCESS);
        return STATUS_SUCCESS;
    }
#endif
    if (query->Type == DXGKQAITYPE_QUERYSEGMENT3) {
        DXGK_QUERYSEGMENTIN *in;
        DXGK_QUERYSEGMENTOUT3 *out;
        const SIZE_T framebuffer_bytes = OSVGPU_WDDM_FRAMEBUFFER_BYTES;

        if (query->pInputData == NULL ||
            query->InputDataSize < sizeof(*in) ||
            query->pOutputData == NULL ||
            query->OutputDataSize < sizeof(*out)) {
            osvgpu_wddm_record_qai(qai_sequence, L"Status",
                                   STATUS_BUFFER_TOO_SMALL);
            return STATUS_BUFFER_TOO_SMALL;
        }
        in = query->pInputData;
        out = query->pOutputData;
        if (in->AgpApertureBase.QuadPart != 0 ||
            in->AgpApertureSize.QuadPart != 0) {
            osvgpu_wddm_record_qai(qai_sequence, L"Status",
                                   STATUS_NOT_SUPPORTED);
            return STATUS_NOT_SUPPORTED;
        }
        if (out->pSegmentDescriptor == NULL) {
            out->NbSegment = 1;
            out->PagingBufferSegmentId = 1;
            out->PagingBufferSize = PAGE_SIZE;
            out->PagingBufferPrivateDataSize = 0;
        } else {
            if (out->NbSegment < 1)
                return STATUS_BUFFER_TOO_SMALL;
            RtlZeroMemory(out->pSegmentDescriptor,
                          sizeof(*out->pSegmentDescriptor));
            out->pSegmentDescriptor[0].BaseAddress.QuadPart = 0;
            out->pSegmentDescriptor[0].CpuTranslatedAddress.QuadPart = 0;
            out->pSegmentDescriptor[0].Size = framebuffer_bytes;
            out->NbSegment = 1;
            out->PagingBufferSegmentId = 1;
            out->PagingBufferSize = PAGE_SIZE;
            out->PagingBufferPrivateDataSize = 0;
        }
        osvgpu_wddm_record_qai(qai_sequence, L"Status", STATUS_SUCCESS);
        return STATUS_SUCCESS;
    }
#if DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_0
    if (query->Type == DXGKQAITYPE_QUERYSEGMENT4) {
        DXGK_QUERYSEGMENTIN4 *in;
        DXGK_QUERYSEGMENTOUT4 *out;
        DXGK_SEGMENTDESCRIPTOR4 *aperture;
        DXGK_SEGMENTDESCRIPTOR4 *local_memory;
        const SIZE_T framebuffer_bytes = OSVGPU_WDDM_FRAMEBUFFER_BYTES;

        if (query->pInputData == NULL ||
            query->InputDataSize < sizeof(*in) ||
            query->pOutputData == NULL ||
            query->OutputDataSize < sizeof(*out)) {
            osvgpu_wddm_record_qword(L"QueryAdapterInfoStatusTrace",
                                     STATUS_BUFFER_TOO_SMALL);
            osvgpu_wddm_record_qai(qai_sequence, L"Status", STATUS_BUFFER_TOO_SMALL);
            return STATUS_BUFFER_TOO_SMALL;
        }
        in = query->pInputData;
        out = query->pOutputData;
        if (in->PhysicalAdapterIndex != 0) {
            osvgpu_wddm_record_qai(qai_sequence, L"Status",
                                   STATUS_INVALID_PARAMETER);
            return STATUS_INVALID_PARAMETER;
        }
        if (out->pSegmentDescriptor == NULL) {
            out->NbSegment = 2;
            out->PagingBufferSegmentId = OSVGPU_APERTURE_SEGMENT_ID;
            out->PagingBufferSize = PAGE_SIZE;
            out->PagingBufferPrivateDataSize = 0;
            out->SegmentDescriptorStride = sizeof(*aperture);
        } else {
            if (out->NbSegment < 2 ||
                out->SegmentDescriptorStride < sizeof(*aperture)) {
                osvgpu_wddm_record_qword(L"QueryAdapterInfoStatusTrace",
                                         STATUS_BUFFER_TOO_SMALL);
                osvgpu_wddm_record_qai(qai_sequence, L"Status", STATUS_BUFFER_TOO_SMALL);
                return STATUS_BUFFER_TOO_SMALL;
            }
            aperture = (DXGK_SEGMENTDESCRIPTOR4 *)out->pSegmentDescriptor;
            local_memory = (DXGK_SEGMENTDESCRIPTOR4 *)
                ((PUCHAR)out->pSegmentDescriptor + out->SegmentDescriptorStride);
            RtlZeroMemory(aperture, sizeof(*aperture));
            aperture->Flags.Aperture = TRUE;
            aperture->Flags.CpuVisible = FALSE;
            aperture->Flags.CacheCoherent = TRUE;
            aperture->Flags.PreservedDuringStandby = TRUE;
            aperture->Flags.PreservedDuringHibernate = TRUE;
            /* Card #610/3: NonLocalBudgetGroup is NOT set. 610/2 set it under
             * OSVGPU_INTERNAL_GPUMMU; both CUDA reruns on that build lost the
             * guest within 6 s of the suite starting (partd-v3-c04-6102-B,
             * partd-v3-c01-6102-A), so it is reverted until the cause is
             * known. cuMemAllocHost keeps failing with OUT_OF_MEMORY (the
             * non-local budget reads 0). Exception: OSVGPU_INTERNAL_NONLOCAL_BUDGET
             * (card #594, A03 r4) sets both budget groups below, with
             * non-zero sizes and commit limits, for one isolated trial. */
            aperture->BaseAddress.QuadPart = OSVGPU_APERTURE_BASE;
            aperture->CpuTranslatedAddress.QuadPart = 0;
            aperture->Size = OSVGPU_APERTURE_SIZE;
            aperture->CommitLimit = OSVGPU_APERTURE_SIZE;

            RtlZeroMemory(local_memory, sizeof(*local_memory));
            local_memory->Flags.CpuVisible = FALSE;
            local_memory->Flags.CacheCoherent = FALSE;
            local_memory->Flags.DirectFlip = FALSE;
#if OSVGPU_INTERNAL_NONLOCAL_BUDGET
            /* Describe both process residency pools together. */
            aperture->Flags.NonLocalBudgetGroup = TRUE;
            local_memory->Flags.LocalBudgetGroup = TRUE;
#endif
            local_memory->BaseAddress.QuadPart = 0;
            local_memory->CpuTranslatedAddress.QuadPart = 0;
            local_memory->Size = framebuffer_bytes;
#if OSVGPU_INTERNAL_NONLOCAL_BUDGET
            /* VidMm uses Size for a memory segment. Fill both capacity
             * fields consistently when advertising explicit budgets. */
            local_memory->CommitLimit = local_memory->Size;
#else
            local_memory->CommitLimit = 0;
#endif
            local_memory->SystemMemoryEndAddress = 0;
            out->NbSegment = 2;
            out->PagingBufferSegmentId = OSVGPU_APERTURE_SEGMENT_ID;
            out->PagingBufferSize = PAGE_SIZE;
            out->PagingBufferPrivateDataSize = 0;
        }
        osvgpu_wddm_record_qword(L"QueryAdapterInfoStatusTrace", STATUS_SUCCESS);
        osvgpu_wddm_record_qai(qai_sequence, L"Status", STATUS_SUCCESS);
        osvgpu_wddm_record_qai(qai_sequence, L"SegmentCount", out->NbSegment);
        osvgpu_wddm_record_qai(qai_sequence, L"PagingBufferSegmentId",
                               out->PagingBufferSegmentId);
        return STATUS_SUCCESS;
    }
    if (query->Type == DXGKQAITYPE_PHYSICALADAPTERCAPS) {
        DXGK_QUERYPHYSICALADAPTERCAPSIN *in;
        DXGK_PHYSICALADAPTERCAPS *physical_caps;
        osvgpu_wddm_adapter *adapter = (osvgpu_wddm_adapter *)adapter_handle;

        if (query->pInputData == NULL ||
            query->InputDataSize < sizeof(*in) ||
            query->pOutputData == NULL ||
            query->OutputDataSize < sizeof(*physical_caps)) {
            osvgpu_wddm_record_qword(L"QueryAdapterInfoStatusTrace",
                                     STATUS_BUFFER_TOO_SMALL);
            osvgpu_wddm_record_qai(qai_sequence, L"Status", STATUS_BUFFER_TOO_SMALL);
            return STATUS_BUFFER_TOO_SMALL;
        }
        in = query->pInputData;
        if (in->PhysicalAdapterIndex != 0) {
            osvgpu_wddm_record_qword(L"QueryAdapterInfoStatusTrace",
                                     STATUS_INVALID_PARAMETER);
            osvgpu_wddm_record_qai(qai_sequence, L"Status", STATUS_INVALID_PARAMETER);
            return STATUS_INVALID_PARAMETER;
        }
        physical_caps = query->pOutputData;
        RtlZeroMemory(physical_caps, sizeof(*physical_caps));
        physical_caps->NumExecutionNodes = 1;
        physical_caps->PagingNodeIndex = 0;
        physical_caps->Flags.GpuMmuSupported = OSVGPU_INTERNAL_GPUMMU;
        physical_caps->DxgkPhysicalAdapterHandle =
            adapter != NULL ? adapter->dxgk.DeviceHandle : NULL;
        osvgpu_wddm_record_qword(L"PhysicalAdapterHandleTrace",
            (ULONGLONG)(ULONG_PTR)physical_caps->DxgkPhysicalAdapterHandle);
        osvgpu_wddm_record_qword(L"PhysicalAdapterIndexTrace",
                                 in->PhysicalAdapterIndex);
        osvgpu_wddm_record_qword(L"QueryAdapterInfoStatusTrace", STATUS_SUCCESS);
        osvgpu_wddm_record_qai(qai_sequence, L"Status", STATUS_SUCCESS);
        return STATUS_SUCCESS;
    }
#endif
    if (query->Type == DXGKQAITYPE_64BITONLYCAPS) {
        /* This adapter has no 64-bit-only address capability to advertise.
         * The current WDK does not publish a named output structure; the OS
         * requests a 4-byte result. Return an explicit zero mask rather than
         * rejecting this initialization query. */
        if (query->pOutputData == NULL ||
            query->OutputDataSize < sizeof(ULONG)) {
            osvgpu_wddm_record_qword(L"QueryAdapterInfoStatusTrace",
                                     STATUS_BUFFER_TOO_SMALL);
            osvgpu_wddm_record_qai(qai_sequence, L"Status", STATUS_BUFFER_TOO_SMALL);
            return STATUS_BUFFER_TOO_SMALL;
        }
        *(ULONG *)query->pOutputData = 0;
        osvgpu_wddm_record_qword(L"Query64BitOnlyCapsOutputTrace", 0);
        osvgpu_wddm_record_qword(L"QueryAdapterInfoStatusTrace",
                                 STATUS_SUCCESS);
        osvgpu_wddm_record_qai(qai_sequence, L"Status", STATUS_SUCCESS);
        return STATUS_SUCCESS;
    }
#if OSVGPU_INTERNAL_GPUMMU
    if (query->Type == DXGKQAITYPE_GPUMMUCAPS) {
        if (query->pOutputData == NULL ||
            query->OutputDataSize < sizeof(DXGK_GPUMMUCAPS)) {
            osvgpu_wddm_record_qai(qai_sequence, L"Status", STATUS_BUFFER_TOO_SMALL);
            return STATUS_BUFFER_TOO_SMALL;
        }
        osvgpu_gpummu_caps(query->pOutputData);
        osvgpu_wddm_record_qai(qai_sequence, L"Status", STATUS_SUCCESS);
        return STATUS_SUCCESS;
    }
    if (query->Type == DXGKQAITYPE_PAGETABLELEVELDESC) {
        const DXGK_QUERYPAGETABLELEVELDESCIN *in = query->pInputData;
        NTSTATUS level_status = STATUS_BUFFER_TOO_SMALL;
        if (in != NULL && query->InputDataSize >= sizeof(*in) &&
            query->pOutputData != NULL &&
            query->OutputDataSize >= sizeof(DXGK_PAGE_TABLE_LEVEL_DESC))
            level_status = in->PhysicalAdapterIndex ? STATUS_INVALID_PARAMETER :
                osvgpu_gpummu_level(in->LevelIndex, OSVGPU_APERTURE_SEGMENT_ID,
                                    query->pOutputData);
        osvgpu_wddm_record_qai(qai_sequence, L"Status", level_status);
        return level_status;
    }
#endif
    if (query->Type != DXGKQAITYPE_DRIVERCAPS) {
        osvgpu_wddm_record_qword(L"QueryAdapterInfoStatusTrace",
                                 STATUS_NOT_SUPPORTED);
        osvgpu_wddm_record_qai(qai_sequence, L"Status", STATUS_NOT_SUPPORTED);
        return STATUS_NOT_SUPPORTED;
    }
    if (query->pOutputData == NULL ||
        query->OutputDataSize < OSVGPU_DXGK_DRIVERCAPS_WDDM1_2_BYTES) {
        osvgpu_wddm_record_qword(L"QueryAdapterInfoStatusTrace",
                                 STATUS_BUFFER_TOO_SMALL);
        osvgpu_wddm_record_qai(qai_sequence, L"Status", STATUS_BUFFER_TOO_SMALL);
        return STATUS_BUFFER_TOO_SMALL;
    }

    caps = query->pOutputData;
    /* DxgKrnl may provide either the WDDM 1.2 prefix or a larger buffer
     * because the miniport was registered with a newer interface. Clear the
     * caller-reported length, bounded by this build's structure, to avoid
     * both overwriting a short buffer and leaking uninitialized newer fields
     * back to DxgKrnl. */
    caps_bytes = query->OutputDataSize;
    if (caps_bytes > sizeof(*caps))
        caps_bytes = sizeof(*caps);
    RtlZeroMemory(caps, caps_bytes);
    caps->WDDMVersion = DXGKDDI_WDDMv2_9;
    caps->HighestAcceptableAddress.QuadPart = -1;
    /* Present emits distinct patch slots for its source and destination. */
    caps->MaxAllocationListSlotId = DXGK_PRESENT_MAX_INDEX;
#if OSVGPU_INTERNAL_HW_CURSOR
    if (adapter_handle && ((const osvgpu_wddm_adapter *)adapter_handle)->pointer) {
        caps->MaxPointerWidth = OSVGPU_CURSOR_LIMIT;
        caps->MaxPointerHeight = OSVGPU_CURSOR_LIMIT;
        caps->PointerCaps.Monochrome = 1;
        caps->PointerCaps.Color = 1;
        caps->PointerCaps.MaskedColor = 1;
    }
#endif
    /* TRUE only while StartDevice holds a POST framebuffer: it is what makes
     * Windows stop the device through
     * DxgkDdiStopDeviceAndReleasePostDisplayOwnership, which hands the
     * framebuffer back. FALSE beside an emulated VGA card, as before. */
    caps->SupportNonVGA = adapter_handle != NULL && osvgpu_wddm_post_usable(
        &((const osvgpu_wddm_adapter *)adapter_handle)->post.info);
    caps->GammaRampCaps.Gamma_Rgb256x3x16 = caps->SupportNonVGA;
    /* Expose one scheduler node for the render-only adapter. */
    caps->SchedulingCaps.MultiEngineAware = 1;
    caps->SchedulingCaps.CancelCommandAware = 0;
    caps->SchedulingCaps.PreemptionAware = 0;
    caps->GpuEngineTopology.NbAsymetricProcessingNodes = 1;
    caps->MemoryManagementCaps.SectionBackedPrimary = TRUE;
    caps->MemoryManagementCaps.VirtualAddressingSupported = OSVGPU_INTERNAL_GPUMMU;
    caps->MemoryManagementCaps.GpuMmuSupported = OSVGPU_INTERNAL_GPUMMU;
    /* MMIO flip-on-VSync: Present accepts the null-DMA flip, the DIRQL
     * source-address call arms it, and the raster clock latches and
     * reports it at vblank. */
    caps->FlipCaps.FlipOnVSyncMmIo = TRUE;
    if (OSVGPU_INTERNAL_DESKTOP_DUPLICATION)
        caps->PresentationCaps.NoOverlapScreenBlt = TRUE;
    caps->PresentationCaps.AlignmentShift = OSVGPU_TWOD_PITCH_SHIFT;
    caps->PresentationCaps.SupportSoftwareDeviceBitmaps = TRUE;
    /* Preemption drains bounded buffers. VidSch can reset the shared node. */
    caps->SupportPerEngineTDR = TRUE;
    osvgpu_wddm_record_qword(L"DriverCapsWddmVersionTrace",
                             caps->WDDMVersion);
    osvgpu_wddm_record_qword(L"DriverCapsEngineNodesTrace",
                             caps->GpuEngineTopology.NbAsymetricProcessingNodes);
    osvgpu_wddm_record_qword(L"DriverCapsMultiEngineAwareTrace",
                             caps->SchedulingCaps.MultiEngineAware);
    osvgpu_wddm_record_qword(L"DriverCapsCancelCommandAwareTrace",
                             caps->SchedulingCaps.CancelCommandAware);
    osvgpu_wddm_record_qword(L"DriverCapsPreemptionAwareTrace",
                             caps->SchedulingCaps.PreemptionAware);
    osvgpu_wddm_record_qword(L"DriverCapsVirtualAddressingTrace",
                             caps->MemoryManagementCaps.VirtualAddressingSupported);
    osvgpu_wddm_record_qword(L"DriverCapsGpuMmuTrace",
                             caps->MemoryManagementCaps.GpuMmuSupported);
    osvgpu_wddm_record_qword(L"DriverCapsFlipOnVSyncMmIoTrace",
                             caps->FlipCaps.FlipOnVSyncMmIo);
    osvgpu_wddm_record_qword(L"DriverCapsSoftwareBitmapsTrace",
                             caps->PresentationCaps.SupportSoftwareDeviceBitmaps);
    osvgpu_wddm_record_qword(L"DriverCapsPerEngineTdrTrace",
                             caps->SupportPerEngineTDR);
    osvgpu_wddm_record_qword(L"DriverCapsMiscCapsTrace", 0);
    osvgpu_wddm_record_qword(L"DriverCapsComputeOnlyTrace", 0);
    osvgpu_wddm_record_qword(L"QueryAdapterInfoStatusTrace", STATUS_SUCCESS);
    osvgpu_wddm_record_qai(qai_sequence, L"Status", STATUS_SUCCESS);
    return STATUS_SUCCESS;
}

/* The first bring-up is headless and has no interrupt source. These DDI
 * callbacks make that limited contract explicit while Dxgkrnl enumerates the
 * adapter and its children. */
static NTSTATUS APIENTRY osvgpu_wddm_dispatch_io_request(
    IN_CONST_PVOID miniport_context, IN_ULONG source_id,
    IN_PVIDEO_REQUEST_PACKET request)
{
    if (miniport_context == NULL || request == NULL)
        return STATUS_INVALID_PARAMETER;
    osvgpu_wddm_record_qword(L"DispatchIoRequestCodeTrace", request->IoControlCode);
    osvgpu_wddm_record_qword(L"DispatchIoRequestSourceTrace", source_id);
    osvgpu_wddm_record_qword(L"DispatchIoRequestInputBytesTrace", request->InputBufferLength);
    osvgpu_wddm_record_qword(L"DispatchIoRequestOutputBytesTrace", request->OutputBufferLength);
    return STATUS_NOT_SUPPORTED;
}

static BOOLEAN APIENTRY osvgpu_wddm_interrupt(
    IN_CONST_PVOID miniport_context, IN_ULONG message_number)
{
    UNREFERENCED_PARAMETER(miniport_context);
    UNREFERENCED_PARAMETER(message_number);
    return FALSE;
}

static VOID APIENTRY osvgpu_wddm_dpc(IN_CONST_PVOID miniport_context)
{
    osvgpu_wddm_adapter *adapter =
        (osvgpu_wddm_adapter *)miniport_context;
    if (adapter == NULL)
        return;
    osvgpu_wddm_preempt_event(adapter, OSVGPU_PRE_DPC_ENTRY, 0, 0, 0, 0, 0);
    if (adapter->dxgk.DxgkCbNotifyDpc == NULL) {
        osvgpu_wddm_preempt_event(adapter, OSVGPU_PRE_DPC_MISSING, 0, 0, 0, 0, 0);
        return;
    }
    InterlockedIncrement(&adapter->graphics_dpc_notify_count);
    osvgpu_wddm_preempt_event(adapter, OSVGPU_PRE_NOTIFY_DPC_BEFORE, 0, 0, 0, 0, 0);
    adapter->dxgk.DxgkCbNotifyDpc(adapter->dxgk.DeviceHandle);
    osvgpu_wddm_preempt_event(adapter, OSVGPU_PRE_NOTIFY_DPC_AFTER, 0, 0, 0, 0, 0);
}

static NTSTATUS APIENTRY osvgpu_wddm_query_child_relations(
    IN_CONST_PVOID miniport_context,
    _Inout_updates_bytes_(child_relations_size)
        PDXGK_CHILD_DESCRIPTOR child_relations,
    IN_ULONG child_relations_size)
{
    UNREFERENCED_PARAMETER(miniport_context);
    osvgpu_wddm_record_qword(L"ChildRelationsCallCountTrace",
        (ULONG)InterlockedIncrement(&osvgpu_wddm_child_callback_count));
    osvgpu_wddm_record_qword(L"ChildRelationsSizeTrace",
                             child_relations_size);
    if (child_relations == NULL ||
        child_relations_size < 2 * sizeof(*child_relations) ||
        child_relations_size % sizeof(*child_relations) != 0) {
        osvgpu_wddm_record_qword(L"ChildRelationsStatusTrace",
                                 STATUS_INVALID_PARAMETER);
        return STATUS_INVALID_PARAMETER;
    }
    /* A final zeroed descriptor is required after the one video-output
     * descriptor. DxgkKrnl does not promise a zeroed caller buffer. */
    RtlZeroMemory(child_relations, child_relations_size);
    if (child_relations_size >= 2 * sizeof(*child_relations)) {
        child_relations[0].ChildDeviceType = TypeVideoOutput;
        child_relations[0].ChildCapabilities.HpdAwareness =
            HpdAwarenessAlwaysConnected;
        child_relations[0].ChildCapabilities.Type.VideoOutput.
            InterfaceTechnology = D3DKMDT_VOT_OTHER;
        child_relations[0].ChildCapabilities.Type.VideoOutput.
            MonitorOrientationAwareness = D3DKMDT_MOA_NONE;
        child_relations[0].ChildCapabilities.Type.VideoOutput.
            SupportsSdtvModes = FALSE;
        child_relations[0].AcpiUid = 0;
        child_relations[0].ChildUid = 0;
    }
    osvgpu_wddm_record_qword(L"ChildRelationsStatusTrace", STATUS_SUCCESS);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY osvgpu_wddm_query_child_status(
    IN_CONST_PVOID miniport_context, INOUT_PDXGK_CHILD_STATUS child_status,
    IN_BOOLEAN non_destructive_only)
{
    UNREFERENCED_PARAMETER(miniport_context);
    UNREFERENCED_PARAMETER(non_destructive_only);
    osvgpu_wddm_record_qword(L"ChildStatusCallCountTrace",
        (ULONG)InterlockedIncrement(&osvgpu_wddm_child_callback_count));
    if (child_status == NULL) {
        osvgpu_wddm_record_qword(L"ChildStatusStatusTrace",
                                 STATUS_INVALID_PARAMETER);
        return STATUS_INVALID_PARAMETER;
    }
    osvgpu_wddm_record_qword(L"ChildStatusUidTrace", child_status->ChildUid);
    osvgpu_wddm_record_qword(L"ChildStatusTypeTrace", child_status->Type);
    if (child_status->ChildUid != 0) {
        osvgpu_wddm_record_qword(L"ChildStatusStatusTrace", STATUS_NO_SUCH_DEVICE);
        return STATUS_NO_SUCH_DEVICE;
    }
    if (child_status->Type == StatusConnection) {
        child_status->HotPlug.Connected = TRUE;
        osvgpu_wddm_record_qword(L"ChildStatusStatusTrace", STATUS_SUCCESS);
        return STATUS_SUCCESS;
    }
    if (child_status->Type == StatusRotation) {
        child_status->Rotation.Angle = 0;
        osvgpu_wddm_record_qword(L"ChildStatusStatusTrace", STATUS_SUCCESS);
        return STATUS_SUCCESS;
    }
    osvgpu_wddm_record_qword(L"ChildStatusStatusTrace", STATUS_NOT_SUPPORTED);
    return STATUS_NOT_SUPPORTED;
}

/* The monitor's EDID. Its detailed timing, which Windows takes as the native
 * mode, is 800x600's, or the preferred mode's when a POST framebuffer asks for
 * another size. That is then another monitor (product code 2), so that settings
 * Windows saved for the 800x600 one do not apply to it. */
static VOID osvgpu_wddm_edid_timing(UCHAR *timing, const osvgpu_wddm_display_mode *mode)
{
    ULONG clock, horizontal_blank, vertical_blank, front;
    clock = (ULONG)(osvgpu_wddm_edid_pixel_rate(mode) / 10000u);
    horizontal_blank = mode->total_width - mode->width;
    vertical_blank = mode->total_height - mode->height;
    front = horizontal_blank / 4u < 48u ? horizontal_blank / 4u : 48u;
    timing[0] = (UCHAR)clock;
    timing[1] = (UCHAR)(clock >> 8);
    timing[2] = (UCHAR)mode->width;
    timing[3] = (UCHAR)horizontal_blank;
    timing[4] = (UCHAR)(((mode->width >> 8) << 4) | (horizontal_blank >> 8));
    timing[5] = (UCHAR)mode->height;
    timing[6] = (UCHAR)vertical_blank;
    timing[7] = (UCHAR)(((mode->height >> 8) << 4) | (vertical_blank >> 8));
    timing[8] = (UCHAR)front; /* horizontal front porch and sync width */
    timing[9] = 32;
    timing[10] = 0x36;        /* vertical front porch 3, sync width 6 */
    timing[11] = 0;
}

static VOID osvgpu_wddm_edid_checksum(UCHAR *block)
{
    UCHAR sum = 0;
    for (ULONG i = 0; i < 127; ++i)
        sum += block[i];
    block[127] = (UCHAR)(0u - sum);
}

#if OSVGPU_INTERNAL_MODE_LIST
#define OSVGPU_EDID_BYTES 384
#elif OSVGPU_INTERNAL_HDR_SCANOUT
#define OSVGPU_EDID_BYTES 256
#else
#define OSVGPU_EDID_BYTES 128
#endif

#if OSVGPU_INTERNAL_HDR_SCANOUT
static const UCHAR osvgpu_hdr_cta_data[] = {
    0xe3, 0x05, 0x80, 0,       /* RGB BT.2020. */
    0xe6, 0x06, 0x05, 0x01, 128, 96, 20 /* SDR and PQ, HDR10, luminance. */
};
#endif

static ULONG osvgpu_wddm_primary_format_bytes(D3DDDIFORMAT format)
{
    if (format == D3DDDIFMT_X8R8G8B8 || format == D3DDDIFMT_A8R8G8B8)
        return 4;
    if (OSVGPU_INTERNAL_HDR_SCANOUT && format == D3DDDIFMT_A2B10G10R10)
        return 4;
    if (OSVGPU_INTERNAL_HDR_SCANOUT && format == D3DDDIFMT_A16B16G16R16F)
        return 8;
    return 0;
}

static ULONG osvgpu_wddm_rgb_wire_formats(void)
{
    return D3DKMDT_BITS_PER_COMPONENT_08 |
        (OSVGPU_INTERNAL_HDR_SCANOUT ? D3DKMDT_BITS_PER_COMPONENT_10 : 0);
}

/* Keep the SDR mode list. Typed HDR primaries have the standard allocation limit. */
static BOOLEAN osvgpu_wddm_display_format_fits(const osvgpu_wddm_display_mode *mode,
                                                D3DDDIFORMAT format)
{
    const ULONG texel_bytes = osvgpu_wddm_primary_format_bytes(format);
    if (!texel_bytes)
        return FALSE;
    if (format == D3DDDIFMT_A2B10G10R10 || format == D3DDDIFMT_A16B16G16R16F)
        return (ULONGLONG)mode->width * mode->height * texel_bytes <= OSVGPU_RESOURCE_MAX_BYTES;
    return TRUE;
}

static VOID osvgpu_wddm_fill_edid(UCHAR *edid, const UCHAR *base,
    const osvgpu_wddm_display_mode *preferred)
{
    static const UCHAR name[13] = {
        'O','S','V','G','P','U',' ','r','a','m','f','b','\n'};
    RtlCopyMemory(edid, base, 128);
    if (preferred != &osvgpu_wddm_display_modes[0]) {
        edid[10] = 2;
        osvgpu_wddm_edid_timing(edid + 54, preferred);
        RtlCopyMemory(edid + 77, name, sizeof(name));
    }
#if OSVGPU_INTERNAL_MODE_LIST || OSVGPU_INTERNAL_HDR_SCANOUT
    RtlZeroMemory(edid + 128, OSVGPU_EDID_BYTES - 128);
#endif
#if OSVGPU_INTERNAL_HDR_SCANOUT
    static const USHORT chromaticity[] = {725, 299, 174, 816, 134, 47, 320, 337};
    UCHAR *hdr_cta = edid + 128;
    edid[10] += 4;
    edid[20] = (edid[20] & 0x8f) | 0x30;
    edid[25] = edid[26] = 0;
    for (ULONG i = 0; i < ARRAYSIZE(chromaticity); ++i) {
        edid[25 + i / 4] |= (UCHAR)((chromaticity[i] & 3u) << (6 - 2 * (i % 4)));
        edid[27 + i] = (UCHAR)(chromaticity[i] >> 2);
    }
    edid[126] = 1;
    hdr_cta[0] = 2;
    hdr_cta[1] = 3;
    hdr_cta[2] = 4 + sizeof(osvgpu_hdr_cta_data);
    RtlCopyMemory(hdr_cta + 4, osvgpu_hdr_cta_data, sizeof(osvgpu_hdr_cta_data));
#endif
#if OSVGPU_INTERNAL_MODE_LIST
    /* Change product ID so Windows enumerates this monitor descriptor even
     * when it has cached the old single-timing monitor. Keep the preferred
     * DTD and monitor name. Use the other two slots, then six per CTA block. */
    edid[10] += 2;
    /* EDID base-block timings precede all display descriptors. */
    RtlCopyMemory(edid + 108, edid + 72, 18);
    ULONG count = 0;
    for (ULONG i = 0; i < ARRAYSIZE(osvgpu_wddm_display_modes); ++i) {
        const osvgpu_wddm_display_mode *m = &osvgpu_wddm_display_modes[i];
        if (m == preferred || !(m->height == 720 || m->height == 900 ||
            m->height == 1080 || m->height == 1440 || m->height == 2160))
            continue;
        UCHAR *timing;
        if (count < 2) {
            timing = edid + 72 + count * 18;
        } else {
            ULONG block = 1 + (count - 2) / 6;
            if (block >= OSVGPU_EDID_BYTES / 128)
                break;
            UCHAR *cta = edid + block * 128;
            if (!cta[0]) {
                cta[0] = 2;
                cta[1] = 3;
                cta[2] = 4;
            }
            edid[126] = (UCHAR)block;
            timing = cta + cta[2] + ((count - 2) % 6) * 18;
        }
        RtlCopyMemory(timing, edid + 54, 18);
        osvgpu_wddm_edid_timing(timing, m);
        ++count;
    }
#endif
    for (ULONG block = 1; block <= edid[126]; ++block)
        osvgpu_wddm_edid_checksum(edid + block * 128);
    osvgpu_wddm_edid_checksum(edid);
}

static NTSTATUS APIENTRY osvgpu_wddm_query_device_descriptor(
    IN_CONST_PVOID miniport_context, IN_ULONG child_uid,
    INOUT_PDXGK_DEVICE_DESCRIPTOR descriptor)
{
    UNREFERENCED_PARAMETER(child_uid);
    static const UCHAR base_edid[128] = {
        0x00,0xff,0xff,0xff,0xff,0xff,0xff,0x00,0x4c,0x2d,0x01,0x00,0x01,0x00,0x00,0x00,
        0x01,0x1e,0x01,0x04,0x80,0x34,0x1d,0x78,0x0a,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
        0x00,0x00,0x00,0x01,0x00,0x00,0x01,0x01,0x01,0x01,0x01,0x01,0x01,0x01,0x01,0x01,
        0x01,0x01,0x01,0x01,0x01,0x01,0xa0,0x0f,0x20,0x00,0x31,0x58,0x1c,0x20,0x28,0x80,
        0x14,0x00,0x08,0x22,0x21,0x00,0x00,0x1e,0x00,0x00,0x00,0xfc,0x00,0x4f,0x53,0x56,
        0x47,0x50,0x55,0x20,0x38,0x30,0x30,0x78,0x36,0x0a,0x00,0x00,0x00,0xff,0x00,0x4f,
        0x53,0x56,0x47,0x50,0x55,0x30,0x30,0x30,0x30,0x30,0x31,0x0a,0x00,0x00,0x00,0x10,
        0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xdc
    };
    ULONG copy_bytes;
    ULONG sequence = (ULONG)InterlockedIncrement(
        &osvgpu_wddm_device_descriptor_sequence);
    UCHAR edid[OSVGPU_EDID_BYTES];

    osvgpu_wddm_fill_edid(edid, base_edid, osvgpu_wddm_preferred_mode(
        (const osvgpu_wddm_adapter *)miniport_context));
    osvgpu_wddm_record_qword(L"DeviceDescriptorCallCountTrace",
        (ULONG)InterlockedIncrement(&osvgpu_wddm_child_callback_count));
    osvgpu_wddm_record_qword(L"DeviceDescriptorChildUidTrace", child_uid);
    if (descriptor == NULL) {
        osvgpu_wddm_record_descriptor(sequence, L"Status",
                                       STATUS_INVALID_PARAMETER);
        osvgpu_wddm_record_qword(L"DeviceDescriptorStatusTrace",
                                 STATUS_INVALID_PARAMETER);
        return STATUS_INVALID_PARAMETER;
    }
    osvgpu_wddm_record_descriptor(sequence, L"ChildUid", child_uid);
    osvgpu_wddm_record_qword(L"DeviceDescriptorOffsetTrace",
                             descriptor->DescriptorOffset);
    osvgpu_wddm_record_qword(L"DeviceDescriptorLengthTrace",
                             descriptor->DescriptorLength);
    osvgpu_wddm_record_descriptor(sequence, L"Offset",
                                  descriptor->DescriptorOffset);
    osvgpu_wddm_record_descriptor(sequence, L"Length",
                                  descriptor->DescriptorLength);
    osvgpu_wddm_record_descriptor(sequence, L"Buffer",
        (ULONGLONG)(ULONG_PTR)descriptor->DescriptorBuffer);
    if (child_uid != 0 || descriptor->DescriptorBuffer == NULL) {
        osvgpu_wddm_record_descriptor(sequence, L"Status",
                                       STATUS_INVALID_PARAMETER);
        osvgpu_wddm_record_qword(L"DeviceDescriptorStatusTrace",
                                 STATUS_INVALID_PARAMETER);
        return STATUS_INVALID_PARAMETER;
    }
    if (descriptor->DescriptorOffset >= sizeof(edid)) {
        osvgpu_wddm_record_descriptor(sequence, L"Status",
                                       STATUS_MONITOR_NO_MORE_DESCRIPTOR_DATA);
        osvgpu_wddm_record_qword(L"DeviceDescriptorStatusTrace",
                                 STATUS_MONITOR_NO_MORE_DESCRIPTOR_DATA);
        return STATUS_MONITOR_NO_MORE_DESCRIPTOR_DATA;
    }
    copy_bytes = min(descriptor->DescriptorLength,
                     (ULONG)sizeof(edid) - descriptor->DescriptorOffset);
    RtlCopyMemory(descriptor->DescriptorBuffer,
                  edid + descriptor->DescriptorOffset, copy_bytes);
    osvgpu_wddm_record_descriptor(sequence, L"Copied", copy_bytes);
    osvgpu_wddm_record_descriptor(sequence, L"Status", STATUS_SUCCESS);
    osvgpu_wddm_record_qword(L"DeviceDescriptorCopiedTrace", copy_bytes);
    osvgpu_wddm_record_qword(L"DeviceDescriptorStatusTrace", STATUS_SUCCESS);
    return STATUS_SUCCESS;
}

/* The sizes pinned in path 0's source and target mode sets; 0x0 when unpinned. */
static NTSTATUS osvgpu_wddm_pinned_sizes(D3DKMDT_HVIDPN handle,
    const DXGK_VIDPN_INTERFACE *vidpn, D3DKMDT_2DREGION *source_size,
    D3DKMDT_2DREGION *target_size)
{
    const DXGK_VIDPNSOURCEMODESET_INTERFACE *source_modes = NULL;
    const DXGK_VIDPNTARGETMODESET_INTERFACE *target_modes = NULL;
    const D3DKMDT_VIDPN_SOURCE_MODE *source = NULL;
    const D3DKMDT_VIDPN_TARGET_MODE *target = NULL;
    D3DKMDT_HVIDPNSOURCEMODESET source_set = 0;
    D3DKMDT_HVIDPNTARGETMODESET target_set = 0;
    NTSTATUS status;

    RtlZeroMemory(source_size, sizeof(*source_size));
    RtlZeroMemory(target_size, sizeof(*target_size));
    status = vidpn->pfnAcquireSourceModeSet(handle, 0, &source_set, &source_modes);
    if (!NT_SUCCESS(status))
        return status;
    status = source_modes->pfnAcquirePinnedModeInfo(source_set, &source);
    if (NT_SUCCESS(status) && source != NULL) {
        *source_size = source->Format.Graphics.PrimSurfSize;
        status = source_modes->pfnReleaseModeInfo(source_set, source);
    }
    (void)vidpn->pfnReleaseSourceModeSet(handle, source_set);
    if (!NT_SUCCESS(status))
        return status;
    status = vidpn->pfnAcquireTargetModeSet(handle, 0, &target_set, &target_modes);
    if (!NT_SUCCESS(status))
        return status;
    status = target_modes->pfnAcquirePinnedModeInfo(target_set, &target);
    if (NT_SUCCESS(status) && target != NULL) {
        *target_size = target->VideoSignalInfo.ActiveSize;
        status = target_modes->pfnReleaseModeInfo(target_set, target);
    }
    (void)vidpn->pfnReleaseTargetModeSet(handle, target_set);
    return NT_SUCCESS(status) ? STATUS_SUCCESS : status;
}

/* Whether a mode may be offered next to the size pinned on the other side. */
static BOOLEAN osvgpu_wddm_mode_fits(const osvgpu_wddm_display_mode *mode,
    const D3DKMDT_2DREGION *pinned)
{
    return (pinned->cx == 0 && pinned->cy == 0) ||
           (pinned->cx == mode->width && pinned->cy == mode->height);
}

static NTSTATUS APIENTRY osvgpu_wddm_is_supported_vidpn(
    IN_CONST_HANDLE adapter_handle,
    INOUT_PDXGKARG_ISSUPPORTEDVIDPN args)
{
    osvgpu_wddm_adapter *adapter = (osvgpu_wddm_adapter *)adapter_handle;
    const DXGK_VIDPN_INTERFACE *vidpn = NULL;
    const DXGK_VIDPNTOPOLOGY_INTERFACE *topology = NULL;
    D3DKMDT_HVIDPNTOPOLOGY topology_handle;
    const D3DKMDT_VIDPN_PRESENT_PATH *path = NULL;
    SIZE_T path_count = 0;
    NTSTATUS status;

    if (adapter == NULL)
        return STATUS_INVALID_PARAMETER;
    if (args == NULL)
        return STATUS_INVALID_PARAMETER;
    args->IsVidPnSupported = FALSE;
    osvgpu_wddm_record_qword(L"IsSupportedVidPnSequenceTrace",
        (ULONG)InterlockedIncrement(&osvgpu_wddm_is_supported_vidpn_count));
    osvgpu_wddm_record_qword(L"IsSupportedVidPnHandleTrace",
                             (ULONGLONG)(ULONG_PTR)args->hDesiredVidPn);
    if (args->hDesiredVidPn == 0) {
        args->IsVidPnSupported = TRUE;
        status = STATUS_SUCCESS;
        goto done;
    }

    status = adapter->dxgk.DxgkCbQueryVidPnInterface(
        args->hDesiredVidPn, DXGK_VIDPN_INTERFACE_VERSION_V1, &vidpn);
    if (!NT_SUCCESS(status))
        goto done;
    status = vidpn->pfnGetTopology(args->hDesiredVidPn, &topology_handle,
                                   &topology);
    if (!NT_SUCCESS(status))
        goto done;
    status = topology->pfnGetNumPaths(topology_handle, &path_count);
    if (!NT_SUCCESS(status))
        goto done;
    if (path_count == 0) {
        args->IsVidPnSupported = TRUE;
        goto done;
    }
    if (path_count != 1)
        goto done;
    status = topology->pfnAcquireFirstPathInfo(topology_handle, &path);
    if (!NT_SUCCESS(status))
        goto done;
    args->IsVidPnSupported =
        path->VidPnSourceId == 0 && path->VidPnTargetId == 0;
    status = topology->pfnReleasePathInfo(topology_handle, path);
    if (NT_SUCCESS(status) && args->IsVidPnSupported) {
        D3DKMDT_2DREGION source_size, target_size;
        args->IsVidPnSupported = FALSE;
        status = osvgpu_wddm_pinned_sizes(args->hDesiredVidPn, vidpn,
                                          &source_size, &target_size);
        if (NT_SUCCESS(status)) {
            const BOOLEAN has_source = source_size.cx != 0 || source_size.cy != 0;
            const BOOLEAN has_target = target_size.cx != 0 || target_size.cy != 0;
            args->IsVidPnSupported =
                (!has_source || osvgpu_wddm_find_display_mode(
                     source_size.cx, source_size.cy) != NULL) &&
                (!has_target || osvgpu_wddm_find_display_mode(
                     target_size.cx, target_size.cy) != NULL) &&
                (!has_source || !has_target ||
                 (source_size.cx == target_size.cx && source_size.cy == target_size.cy));
        }
    }
done:
    osvgpu_wddm_record_qword(L"IsSupportedVidPnPathCountTrace", path_count);
    osvgpu_wddm_record_qword(L"IsSupportedVidPnResultTrace",
                             args->IsVidPnSupported);
    osvgpu_wddm_record_qword(L"IsSupportedVidPnStatusTrace", status);
    return status;
}

static NTSTATUS APIENTRY osvgpu_wddm_recommend_functional_vidpn(
    IN_CONST_HANDLE adapter_handle,
    IN_CONST_PDXGKARG_RECOMMENDFUNCTIONALVIDPN_CONST args)
{
    osvgpu_wddm_adapter *adapter = (osvgpu_wddm_adapter *)adapter_handle;
    const DXGK_VIDPN_INTERFACE *vidpn = NULL;
    const DXGK_VIDPNTOPOLOGY_INTERFACE *topology = NULL;
    const DXGK_VIDPNSOURCEMODESET_INTERFACE *source_modes = NULL;
    const DXGK_VIDPNTARGETMODESET_INTERFACE *target_modes = NULL;
    D3DKMDT_HVIDPNTOPOLOGY topology_handle = 0;
    D3DKMDT_HVIDPNSOURCEMODESET source_set = 0;
    D3DKMDT_HVIDPNTARGETMODESET target_set = 0;
    D3DKMDT_VIDPN_PRESENT_PATH *path = NULL;
    D3DKMDT_VIDPN_SOURCE_MODE *source_mode = NULL;
    D3DKMDT_VIDPN_TARGET_MODE *target_mode = NULL;
    D3DKMDT_VIDEO_PRESENT_SOURCE_MODE_ID source_mode_id = 0;
    D3DKMDT_VIDEO_PRESENT_TARGET_MODE_ID target_mode_id = 0;
    LONG sequence = InterlockedIncrement(
        &osvgpu_wddm_recommend_functional_vidpn_count);
    NTSTATUS status;

    osvgpu_wddm_record_qword(L"RecommendFunctionalVidPnSequenceTrace",
                             sequence);
    if (args != NULL) {
        osvgpu_wddm_record_qword(L"RecommendFunctionalVidPnRequestReasonTrace",
                                 args->RequestReason);
        osvgpu_wddm_record_qword(L"RecommendFunctionalVidPnTargetCountTrace",
                                 args->NumberOfVidPnTargets);
        osvgpu_wddm_record_qword(L"RecommendFunctionalVidPnHandleTrace",
            (ULONGLONG)(ULONG_PTR)args->hRecommendedFunctionalVidPn);
    }
    if (adapter == NULL || args == NULL ||
        adapter->dxgk.DxgkCbQueryVidPnInterface == NULL) {
        osvgpu_wddm_record_qword(L"RecommendFunctionalVidPnStatusTrace",
                                 STATUS_INVALID_PARAMETER);
        return STATUS_INVALID_PARAMETER;
    }
    status = adapter->dxgk.DxgkCbQueryVidPnInterface(
        args->hRecommendedFunctionalVidPn, DXGK_VIDPN_INTERFACE_VERSION_V1,
        &vidpn);
    osvgpu_wddm_record_qword(L"RecommendFunctionalVidPnQueryInterfaceStatusTrace",
                             status);
    if (!NT_SUCCESS(status)) {
        osvgpu_wddm_record_qword(L"RecommendFunctionalVidPnStatusTrace", status);
        return status;
    }
    status = vidpn->pfnGetTopology(args->hRecommendedFunctionalVidPn,
                                   &topology_handle, &topology);
    osvgpu_wddm_record_qword(L"RecommendFunctionalVidPnGetTopologyStatusTrace",
                             status);
    if (!NT_SUCCESS(status)) {
        osvgpu_wddm_record_qword(L"RecommendFunctionalVidPnStatusTrace", status);
        return status;
    }

    status = topology->pfnCreateNewPathInfo(topology_handle, &path);
    if (!NT_SUCCESS(status))
        goto done;
    RtlZeroMemory(path, sizeof(*path));
    path->VidPnSourceId = 0;
    path->VidPnTargetId = 0;
    path->ImportanceOrdinal = D3DKMDT_VPPI_PRIMARY;
    path->ContentTransformation.Scaling = D3DKMDT_VPPS_IDENTITY;
    path->ContentTransformation.ScalingSupport.Identity = 1;
    path->ContentTransformation.Rotation = D3DKMDT_VPPR_IDENTITY;
    path->ContentTransformation.RotationSupport.Identity = 1;
    path->ContentTransformation.RotationSupport.Offset0 = 1;
    path->VidPnTargetColorBasis = D3DKMDT_CB_SRGB;
    path->VidPnTargetColorCoeffDynamicRanges.FirstChannel = 8;
    path->VidPnTargetColorCoeffDynamicRanges.SecondChannel = 8;
    path->VidPnTargetColorCoeffDynamicRanges.ThirdChannel = 8;
    path->VidPnTargetColorCoeffDynamicRanges.FourthChannel = 8;
    path->Content = D3DKMDT_VPPC_GRAPHICS;
    path->CopyProtection.CopyProtectionType = D3DKMDT_VPPMT_NOPROTECTION;
    path->CopyProtection.CopyProtectionSupport.NoProtection = 1;
    status = topology->pfnAddPath(topology_handle, path);
    osvgpu_wddm_record_qword(L"RecommendFunctionalVidPnAddPathStatusTrace",
                             status);
    if (!NT_SUCCESS(status))
        goto done;
    path = NULL; /* AddPath consumes the allocated path on success. */

    status = vidpn->pfnCreateNewSourceModeSet(
        args->hRecommendedFunctionalVidPn, 0, &source_set, &source_modes);
    if (!NT_SUCCESS(status))
        goto done;
    status = source_modes->pfnCreateNewModeInfo(source_set, &source_mode);
    if (!NT_SUCCESS(status))
        goto done;
    /* CreateNewModeInfo assigns an OS-owned unique ID; do not erase it. */
    source_mode_id = source_mode->Id;
    RtlZeroMemory(source_mode, sizeof(*source_mode));
    source_mode->Id = source_mode_id;
    source_mode->Type = D3DKMDT_RMT_GRAPHICS;
    source_mode->Format.Graphics.PrimSurfSize.cx = 800;
    source_mode->Format.Graphics.PrimSurfSize.cy = 600;
    source_mode->Format.Graphics.VisibleRegionSize =
        source_mode->Format.Graphics.PrimSurfSize;
    source_mode->Format.Graphics.Stride = 800u * 4u;
    source_mode->Format.Graphics.PixelFormat = D3DDDIFMT_A8R8G8B8;
    source_mode->Format.Graphics.ColorBasis = D3DKMDT_CB_SRGB;
    source_mode->Format.Graphics.PixelValueAccessMode = D3DKMDT_PVAM_DIRECT;
    status = source_modes->pfnAddMode(source_set, source_mode);
    source_mode = NULL;
    if (!NT_SUCCESS(status))
        goto done;
    status = source_modes->pfnPinMode(source_set, source_mode_id);
    osvgpu_wddm_record_qword(L"RecommendFunctionalVidPnPinSourceStatusTrace",
                             status);
    if (!NT_SUCCESS(status))
        goto done;
    status = vidpn->pfnAssignSourceModeSet(
        args->hRecommendedFunctionalVidPn, 0, source_set);
    if (!NT_SUCCESS(status))
        goto done;
    source_set = 0;

    status = vidpn->pfnCreateNewTargetModeSet(
        args->hRecommendedFunctionalVidPn, 0, &target_set, &target_modes);
    if (!NT_SUCCESS(status))
        goto done;
    status = target_modes->pfnCreateNewModeInfo(target_set, &target_mode);
    if (!NT_SUCCESS(status))
        goto done;
    /* CreateNewModeInfo assigns an OS-owned unique ID; do not erase it. */
    target_mode_id = target_mode->Id;
    RtlZeroMemory(target_mode, sizeof(*target_mode));
    target_mode->Id = target_mode_id;
    osvgpu_wddm_fill_signal(&target_mode->VideoSignalInfo, &osvgpu_wddm_display_modes[0]);
    /* V1 does not accept a concrete minimum refresh. */
    target_mode->MinimumVSyncFreq.Numerator = D3DKMDT_FREQUENCY_UNINITIALIZED;
    target_mode->MinimumVSyncFreq.Denominator = D3DKMDT_FREQUENCY_UNINITIALIZED;
    /* WDDM 2.2+ requires the target mode to advertise supported wire
     * formats. The source is 32-bit RGB, so report 8 bits per RGB channel. */
    target_mode->WireFormatAndPreference.Rgb = osvgpu_wddm_rgb_wire_formats();
    target_mode->Preference = D3DKMDT_MP_PREFERRED;
    status = target_modes->pfnAddMode(target_set, target_mode);
    target_mode = NULL;
    if (!NT_SUCCESS(status))
        goto done;
    status = target_modes->pfnPinMode(target_set, target_mode_id);
    osvgpu_wddm_record_qword(L"RecommendFunctionalVidPnPinTargetStatusTrace",
                             status);
    if (!NT_SUCCESS(status))
        goto done;
    status = vidpn->pfnAssignTargetModeSet(
        args->hRecommendedFunctionalVidPn, 0, target_set);
    if (!NT_SUCCESS(status))
        goto done;
    target_set = 0;

done:
    if (source_mode != NULL && source_modes != NULL && source_set != 0)
        (void)source_modes->pfnReleaseModeInfo(source_set, source_mode);
    if (target_mode != NULL && target_modes != NULL && target_set != 0)
        (void)target_modes->pfnReleaseModeInfo(target_set, target_mode);
    if (source_set != 0)
        (void)vidpn->pfnReleaseSourceModeSet(
            args->hRecommendedFunctionalVidPn, source_set);
    if (target_set != 0)
        (void)vidpn->pfnReleaseTargetModeSet(
            args->hRecommendedFunctionalVidPn, target_set);
    if (path != NULL)
        (void)topology->pfnReleasePathInfo(topology_handle, path);
    osvgpu_wddm_record_qword(L"RecommendFunctionalVidPnStatusTrace", status);
    return status;
}

static NTSTATUS APIENTRY osvgpu_wddm_enum_vidpn_cofunc_modality(
    IN_CONST_HANDLE adapter_handle,
    IN_CONST_PDXGKARG_ENUMVIDPNCOFUNCMODALITY_CONST args)
{
    osvgpu_wddm_adapter *adapter = (osvgpu_wddm_adapter *)adapter_handle;
    const DXGK_VIDPN_INTERFACE *vidpn = NULL;
    const DXGK_VIDPNTOPOLOGY_INTERFACE *topology = NULL;
    const DXGK_VIDPNSOURCEMODESET_INTERFACE *source_modes = NULL;
    const DXGK_VIDPNTARGETMODESET_INTERFACE *target_modes = NULL;
    const D3DKMDT_VIDPN_PRESENT_PATH *path = NULL;
    const D3DKMDT_VIDPN_SOURCE_MODE *pinned_source = NULL;
    const D3DKMDT_VIDPN_TARGET_MODE *pinned_target = NULL;
    D3DKMDT_HVIDPNTOPOLOGY topology_handle = 0;
    D3DKMDT_HVIDPNSOURCEMODESET source_set = 0;
    D3DKMDT_HVIDPNTARGETMODESET target_set = 0;
    SIZE_T path_count = 0;
    D3DKMDT_2DREGION source_size, target_size;
    ULONG i;
    LONG sequence = InterlockedIncrement(&osvgpu_wddm_enum_vidpn_cofunc_count);
    BOOLEAN source_is_pivot;
    BOOLEAN target_is_pivot;
    NTSTATUS status;

    osvgpu_wddm_record_qword(L"EnumVidPnCofuncSequenceTrace", sequence);
    if (args != NULL) {
        osvgpu_wddm_record_qword(L"EnumVidPnCofuncSourcePivotTrace",
            args->EnumPivotType == D3DKMDT_EPT_VIDPNSOURCE ?
                args->EnumPivot.VidPnSourceId : 0xffff);
        osvgpu_wddm_record_qword(L"EnumVidPnCofuncTargetPivotTrace",
            args->EnumPivotType == D3DKMDT_EPT_VIDPNTARGET ?
                args->EnumPivot.VidPnTargetId : 0xffff);
    }
    if (adapter == NULL || args == NULL ||
        adapter->dxgk.DxgkCbQueryVidPnInterface == NULL) {
        osvgpu_wddm_record_qword(L"EnumVidPnCofuncStatusTrace",
                                 STATUS_INVALID_PARAMETER);
        return osvgpu_wddm_mode_result(9, STATUS_INVALID_PARAMETER);
    }
    source_is_pivot = args->EnumPivotType == D3DKMDT_EPT_VIDPNSOURCE &&
                      args->EnumPivot.VidPnSourceId == 0;
    target_is_pivot = args->EnumPivotType == D3DKMDT_EPT_VIDPNTARGET &&
                      args->EnumPivot.VidPnTargetId == 0;
    status = adapter->dxgk.DxgkCbQueryVidPnInterface(
        args->hConstrainingVidPn, DXGK_VIDPN_INTERFACE_VERSION_V1, &vidpn);
    if (!NT_SUCCESS(status))
        return osvgpu_wddm_mode_result(9, status);
    status = vidpn->pfnGetTopology(args->hConstrainingVidPn,
                                   &topology_handle, &topology);
    if (!NT_SUCCESS(status))
        return osvgpu_wddm_mode_result(9, status);
    status = topology->pfnGetNumPaths(topology_handle, &path_count);
    osvgpu_wddm_record_qword(L"EnumVidPnCofuncPathCountTrace", path_count);
    if (NT_SUCCESS(status) && path_count == 0) {
        osvgpu_wddm_record_qword(L"EnumVidPnCofuncStatusTrace", STATUS_SUCCESS);
        return osvgpu_wddm_mode_result(9, STATUS_SUCCESS);
    }
    if (!NT_SUCCESS(status) || path_count != 1)
        return osvgpu_wddm_mode_result(9, NT_SUCCESS(status) ? STATUS_GRAPHICS_INVALID_VIDPN_TOPOLOGY : status);
    status = topology->pfnAcquireFirstPathInfo(topology_handle, &path);
    if (!NT_SUCCESS(status))
        return osvgpu_wddm_mode_result(9, status);
    if (path->VidPnSourceId != 0 || path->VidPnTargetId != 0) {
        status = STATUS_GRAPHICS_INVALID_VIDPN_TOPOLOGY;
        goto done;
    }
    status = osvgpu_wddm_pinned_sizes(args->hConstrainingVidPn, vidpn,
                                      &source_size, &target_size);
    if (!NT_SUCCESS(status))
        goto done;

    if (!source_is_pivot) {
        status = vidpn->pfnAcquireSourceModeSet(
            args->hConstrainingVidPn, 0, &source_set, &source_modes);
        if (!NT_SUCCESS(status))
            goto done;
        status = source_modes->pfnAcquirePinnedModeInfo(source_set,
                                                         &pinned_source);
        if (!NT_SUCCESS(status))
            goto done;
        if (pinned_source != NULL) {
            status = source_modes->pfnReleaseModeInfo(source_set,
                                                      pinned_source);
            pinned_source = NULL;
            if (!NT_SUCCESS(status))
                goto done;
        } else {
            status = vidpn->pfnReleaseSourceModeSet(args->hConstrainingVidPn,
                                                     source_set);
            source_set = 0;
            if (!NT_SUCCESS(status))
                goto done;
            status = vidpn->pfnCreateNewSourceModeSet(
                args->hConstrainingVidPn, 0, &source_set, &source_modes);
            if (!NT_SUCCESS(status))
                goto done;
            for (i = 0; i < ARRAYSIZE(osvgpu_wddm_display_modes); ++i) {
                const osvgpu_wddm_display_mode *offer = &osvgpu_wddm_display_modes[i];
                if (offer->hz != 60 || !osvgpu_wddm_mode_fits(offer, &target_size))
                    continue;
                const D3DDDIFORMAT formats[] = {
                    D3DDDIFMT_A8R8G8B8, D3DDDIFMT_A2B10G10R10, D3DDDIFMT_A16B16G16R16F,
                };
                for (ULONG f = 0; f < (OSVGPU_INTERNAL_HDR_SCANOUT ? ARRAYSIZE(formats) : 1); ++f) {
                    const D3DDDIFORMAT format = formats[f];
                    if (!osvgpu_wddm_display_format_fits(offer, format))
                        continue;
                    D3DKMDT_VIDPN_SOURCE_MODE *mode = NULL;
                    status = source_modes->pfnCreateNewModeInfo(source_set, &mode);
                    if (!NT_SUCCESS(status))
                        goto done;
                    {
                        /* Preserve the ID allocated by CreateNewModeInfo. */
                        D3DKMDT_VIDEO_PRESENT_SOURCE_MODE_ID mode_id = mode->Id;
                        RtlZeroMemory(mode, sizeof(*mode));
                        mode->Id = mode_id;
                    }
                    mode->Type = D3DKMDT_RMT_GRAPHICS;
                    mode->Format.Graphics.PrimSurfSize.cx = offer->width;
                    mode->Format.Graphics.PrimSurfSize.cy = offer->height;
                    mode->Format.Graphics.VisibleRegionSize =
                        mode->Format.Graphics.PrimSurfSize;
                    mode->Format.Graphics.Stride = offer->width * osvgpu_wddm_primary_format_bytes(format);
                    mode->Format.Graphics.PixelFormat = format;
                    mode->Format.Graphics.ColorBasis = format == D3DDDIFMT_A16B16G16R16F ?
                        D3DKMDT_CB_SCRGB : D3DKMDT_CB_SRGB;
                    mode->Format.Graphics.PixelValueAccessMode = D3DKMDT_PVAM_DIRECT;
                    status = source_modes->pfnAddMode(source_set, mode);
                    osvgpu_wddm_record_qword(L"EnumVidPnCofuncAddSourceModeStatusTrace",
                                             status);
                    if (status == STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET) {
                        (void)source_modes->pfnReleaseModeInfo(source_set, mode);
                        status = STATUS_SUCCESS;
                    } else if (!NT_SUCCESS(status)) {
                        (void)source_modes->pfnReleaseModeInfo(source_set, mode);
                        goto done;
                    }
                }
            }
            status = vidpn->pfnAssignSourceModeSet(
                args->hConstrainingVidPn, 0, source_set);
            if (NT_SUCCESS(status))
                source_set = 0;
            if (!NT_SUCCESS(status))
                goto done;
        }
    }

    if (!target_is_pivot) {
        status = vidpn->pfnAcquireTargetModeSet(
            args->hConstrainingVidPn, 0, &target_set, &target_modes);
        if (!NT_SUCCESS(status))
            goto done;
        status = target_modes->pfnAcquirePinnedModeInfo(target_set,
                                                         &pinned_target);
        if (!NT_SUCCESS(status))
            goto done;
        if (pinned_target != NULL) {
            status = target_modes->pfnReleaseModeInfo(target_set,
                                                      pinned_target);
            pinned_target = NULL;
            if (!NT_SUCCESS(status))
                goto done;
        } else {
            status = vidpn->pfnReleaseTargetModeSet(args->hConstrainingVidPn,
                                                     target_set);
            target_set = 0;
            if (!NT_SUCCESS(status))
                goto done;
            status = vidpn->pfnCreateNewTargetModeSet(
                args->hConstrainingVidPn, 0, &target_set, &target_modes);
            if (!NT_SUCCESS(status))
                goto done;
            for (i = 0; i < ARRAYSIZE(osvgpu_wddm_display_modes); ++i) {
                const osvgpu_wddm_display_mode *offer = &osvgpu_wddm_display_modes[i];
                D3DKMDT_VIDPN_TARGET_MODE *mode = NULL;
                if (!osvgpu_wddm_mode_fits(offer, &source_size))
                    continue;
                status = target_modes->pfnCreateNewModeInfo(target_set, &mode);
                if (!NT_SUCCESS(status))
                    goto done;
                {
                    /* Preserve the ID allocated by CreateNewModeInfo. */
                    D3DKMDT_VIDEO_PRESENT_TARGET_MODE_ID mode_id = mode->Id;
                    RtlZeroMemory(mode, sizeof(*mode));
                    mode->Id = mode_id;
                    osvgpu_wddm_record_qword(
                        L"EnumVidPnCofuncTargetModeIdTrace", mode_id);
                }
                osvgpu_wddm_fill_signal(&mode->VideoSignalInfo, offer);
                /* V1 AddMode rejects an initialized MinimumVSyncFreq. */
                mode->MinimumVSyncFreq.Numerator = D3DKMDT_FREQUENCY_UNINITIALIZED;
                mode->MinimumVSyncFreq.Denominator = D3DKMDT_FREQUENCY_UNINITIALIZED;
                mode->WireFormatAndPreference.Rgb = osvgpu_wddm_rgb_wire_formats();
                mode->Preference = offer == osvgpu_wddm_preferred_mode(
                    (const osvgpu_wddm_adapter *)adapter_handle) ?
                    D3DKMDT_MP_PREFERRED : D3DKMDT_MP_NOTPREFERRED;
                osvgpu_wddm_record_qword(L"EnumVidPnCofuncTargetModeSizeTrace",
                                         sizeof(*mode));
                osvgpu_wddm_record_qword(L"EnumVidPnCofuncTargetPixelRateTrace",
                                         mode->VideoSignalInfo.PixelRate);
                osvgpu_wddm_record_qword(L"EnumVidPnCofuncTargetVSyncNumeratorTrace",
                                         mode->VideoSignalInfo.VSyncFreq.Numerator);
                osvgpu_wddm_record_qword(L"EnumVidPnCofuncTargetVSyncDenominatorTrace",
                                         mode->VideoSignalInfo.VSyncFreq.Denominator);
                osvgpu_wddm_record_qword(L"EnumVidPnCofuncTargetMinVSyncNumeratorTrace",
                                         mode->MinimumVSyncFreq.Numerator);
                osvgpu_wddm_record_qword(L"EnumVidPnCofuncTargetMinVSyncDenominatorTrace",
                                         mode->MinimumVSyncFreq.Denominator);
                status = target_modes->pfnAddMode(target_set, mode);
                osvgpu_wddm_record_qword(L"EnumVidPnCofuncAddTargetModeStatusTrace",
                                         status);
                if (status == STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET) {
                    (void)target_modes->pfnReleaseModeInfo(target_set, mode);
                    status = STATUS_SUCCESS;
                } else if (!NT_SUCCESS(status)) {
                    (void)target_modes->pfnReleaseModeInfo(target_set, mode);
                    goto done;
                }
            }
            status = vidpn->pfnAssignTargetModeSet(
                args->hConstrainingVidPn, 0, target_set);
            if (NT_SUCCESS(status))
                target_set = 0;
            if (!NT_SUCCESS(status))
                goto done;
        }
    }
    {
        D3DKMDT_VIDPN_PRESENT_PATH supported_path = *path;
        BOOLEAN changed = FALSE;
        BOOLEAN path_is_pivot =
            (args->EnumPivotType == D3DKMDT_EPT_SCALING ||
             args->EnumPivotType == D3DKMDT_EPT_ROTATION) &&
            args->EnumPivot.VidPnSourceId == path->VidPnSourceId &&
            args->EnumPivot.VidPnTargetId == path->VidPnTargetId;
        if (path->ContentTransformation.Scaling == D3DKMDT_VPPS_UNPINNED &&
            !(path_is_pivot && args->EnumPivotType == D3DKMDT_EPT_SCALING)) {
            RtlZeroMemory(&supported_path.ContentTransformation.ScalingSupport,
                sizeof(supported_path.ContentTransformation.ScalingSupport));
            supported_path.ContentTransformation.ScalingSupport.Identity = 1;
            changed = TRUE;
        }
        if (path->ContentTransformation.Rotation == D3DKMDT_VPPR_UNPINNED &&
            !(path_is_pivot && args->EnumPivotType == D3DKMDT_EPT_ROTATION)) {
            RtlZeroMemory(&supported_path.ContentTransformation.RotationSupport,
                sizeof(supported_path.ContentTransformation.RotationSupport));
            supported_path.ContentTransformation.RotationSupport.Identity = 1;
            /* WDDM >= 1.3 path-independent rotation requires an offset bit
             * even for identity-only hardware. Missing Offset0 bugchecks
             * in SetRotationSupport when test signing is enabled. */
            supported_path.ContentTransformation.RotationSupport.Offset0 = 1;
            changed = TRUE;
        }
        osvgpu_wddm_record_qword(L"EnumVidPnCofuncScalingTrace",
            path->ContentTransformation.Scaling);
        osvgpu_wddm_record_qword(L"EnumVidPnCofuncRotationTrace",
            path->ContentTransformation.Rotation);
        osvgpu_wddm_record_qword(L"EnumVidPnCofuncPivotTypeTrace", args->EnumPivotType);
        osvgpu_wddm_record_qword(L"EnumVidPnCofuncPathSupportChangedTrace", changed);
        osvgpu_wddm_record_qword(L"EnumVidPnCofuncRotationSupportTrace",
            *(const ULONG *)&supported_path.ContentTransformation.RotationSupport);
        if (changed) {
            status = topology->pfnUpdatePathSupportInfo(topology_handle, &supported_path);
            osvgpu_wddm_record_qword(L"EnumVidPnCofuncPathSupportStatusTrace", status);
        }
    }


done:
    if (pinned_source != NULL && source_modes != NULL && source_set != 0)
        (void)source_modes->pfnReleaseModeInfo(source_set, pinned_source);
    if (pinned_target != NULL && target_modes != NULL && target_set != 0)
        (void)target_modes->pfnReleaseModeInfo(target_set, pinned_target);
    if (source_set != 0)
        (void)vidpn->pfnReleaseSourceModeSet(args->hConstrainingVidPn,
                                              source_set);
    if (target_set != 0)
        (void)vidpn->pfnReleaseTargetModeSet(args->hConstrainingVidPn,
                                              target_set);
    if (path != NULL)
        (void)topology->pfnReleasePathInfo(topology_handle, path);
    osvgpu_wddm_record_qword(L"EnumVidPnCofuncStatusTrace", status);
    return osvgpu_wddm_mode_result(9, status);
}

/* Source-address request and returned status. Success records guest
 * primary bookkeeping only. No allocation pointers or scanout address. */
typedef struct osvgpu_wddm_source_address_event {
    LONGLONG begin_qpc, end_qpc;
    ULONGLONG requested_address;
    ULONG sequence, adapter_id, source_id, segment, flags, status;
    ULONG pid, tid, context_count, presence, version, bytes;
} osvgpu_wddm_source_address_event;

C_ASSERT(sizeof(osvgpu_wddm_source_address_event) == 72);

static const GUID osvgpu_wddm_source_address_event_guid =
    {0x5372758d, 0x56ef, 0x4097, {0x96, 0x52, 0xe8, 0xc0, 0xef, 0x60, 0x8a, 0x1d}};

/* Companion to the unchanged v1 request. Scopes the PDO association
 * to one successful Start and one observed callback, not a frame. */
typedef struct osvgpu_wddm_source_identity_event {
    LONGLONG begin_qpc;
    ULONGLONG start_id;
    ULONG sequence, adapter_id, source_id, instance_chars;
    WCHAR instance[200];
} osvgpu_wddm_source_identity_event;

C_ASSERT(sizeof(osvgpu_wddm_source_identity_event) == 432);

static const GUID osvgpu_wddm_source_identity_event_guid =
    {0xc5279118, 0x4dfa, 0x42f1, {0x9e, 0x47, 0xfa, 0x6e, 0x12, 0x4b, 0xeb, 0xd0}};

static NTSTATUS APIENTRY osvgpu_wddm_set_vidpn_source_address(
    IN_CONST_HANDLE adapter_handle,
    IN_CONST_PDXGKARG_SETVIDPNSOURCEADDRESS args)
{
    osvgpu_wddm_adapter *adapter = (osvgpu_wddm_adapter *)adapter_handle;
    LONG sequence = InterlockedIncrement(&osvgpu_wddm_source_address_count);
    NTSTATUS status = STATUS_SUCCESS;
    osvgpu_wddm_allocation *allocation =
        args != NULL ? (osvgpu_wddm_allocation *)args->hAllocation : NULL;

    DXGKCB_LOG_ETW_EVENT log = NULL;
    LONG64 identity_start = 0;
    osvgpu_wddm_source_address_event event;
    /* Legacy source-address calls are PASSIVE_LEVEL. Keep new telemetry
     * disabled at elevated IRQL, including any future MMIO flip route. */
    if (adapter != NULL && ReadAcquire(&osvgpu_wddm_informational_etw_enabled) &&
        KeGetCurrentIrql() == PASSIVE_LEVEL)
        log = adapter->dxgk.DxgkCbLogEtwEvent;
    if (log != NULL) {
        identity_start = InterlockedCompareExchange64(&adapter->source_identity_start, 0, 0);
        event = (osvgpu_wddm_source_address_event){
            .begin_qpc = KeQueryPerformanceCounter(NULL).QuadPart,
            .sequence = (ULONG)sequence,
            .adapter_id = adapter->source_address_trace_id,
            .pid = (ULONG)(ULONG_PTR)PsGetCurrentProcessId(),
            .tid = (ULONG)(ULONG_PTR)PsGetCurrentThreadId(),
            .version = 1, .bytes = sizeof(event),
        };
        if (args != NULL) {
            event.source_id = args->VidPnSourceId;
            event.segment = args->PrimarySegment;
            event.requested_address = (ULONGLONG)args->PrimaryAddress.QuadPart;
            event.flags = args->Flags.Value;
            event.context_count = args->ContextCount;
            /* bit 0: top-level args present; bit 1: allocation handle present */
            event.presence = 1u | (allocation != NULL ? 2u : 0u);
        }
    }

    osvgpu_wddm_record_qword(L"SetVidPnSourceAddressSequenceTrace", sequence);
    if (args != NULL) {
        osvgpu_wddm_record_qword(L"SetVidPnSourceAddressSourceIdTrace",
                                 args->VidPnSourceId);
        osvgpu_wddm_record_qword(L"SetVidPnSourceAddressPrimaryTrace",
            (ULONGLONG)args->PrimaryAddress.QuadPart);
        osvgpu_wddm_record_qword(L"SetVidPnSourceAddressSegmentTrace",
                                 args->PrimarySegment);
        osvgpu_wddm_record_qword(L"SetVidPnSourceAddressFlagsTrace",
                                 args->Flags.Value);
        osvgpu_wddm_record_qword(L"SetVidPnSourceAddressAllocationTrace",
            (ULONGLONG)(ULONG_PTR)args->hAllocation);
    }
    if (adapter == NULL || args == NULL || args->VidPnSourceId != 0) {
        status = STATUS_INVALID_PARAMETER;
        goto done;
    }
    /* Stereo, independent and move flips are not advertised. */
    if (args->Flags.FlipStereo ||
        args->Flags.FlipStereoTemporaryMono || args->Flags.FlipStereoPreferRight ||
        args->Flags.IndependentFlipExclusive || args->Flags.MoveFlip) {
        status = STATUS_NOT_SUPPORTED;
        goto done;
    }
    if (allocation != NULL &&
        (allocation->magic != OSVGPU_WDDM_ALLOCATION_MAGIC ||
         (args->PrimarySegment != OSVGPU_APERTURE_SEGMENT_ID
#if OSVGPU_INTERNAL_GPUMMU
          /* Under GPU-MMU, Windows has named a primary by segment 0 and
           * address 0 (cards #208 and #240). The miniport reads a primary
           * through the pages it gave the allocation, so it needs no address:
           * the 0 passes the range check below as an offset and is what is
           * reported at vblank. */
          && (args->PrimarySegment != 0 || args->PrimaryAddress.QuadPart != 0)
#endif
         ) ||
         (allocation->desc.format != OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM &&
          !(allocation->is_primary && !allocation->desc.flags &&
            osvgpu_hdr_scanout_format(allocation->desc.format))) ||
         allocation->backing_system_address == NULL)) {
        status = STATUS_INVALID_PARAMETER;
        goto done;
    }
    /* DxgKrnl passes PrimaryAddress with the aperture segment's advertised
     * BaseAddress included (observed natively: 0xC0004000 for an offset of
     * 0x4000). Accept that form and the bare segment offset, and require the
     * complete allocation to fit the aperture advertised to VidMm. The
     * address is cached and reported back at vblank exactly as given. */
    if (allocation != NULL) {
        ULONGLONG offset = (ULONGLONG)args->PrimaryAddress.QuadPart;
        if (args->PrimaryAddress.QuadPart >= (LONGLONG)OSVGPU_APERTURE_BASE)
            offset -= OSVGPU_APERTURE_BASE;
        if (args->PrimaryAddress.QuadPart < 0 ||
            offset >= OSVGPU_APERTURE_SIZE ||
            allocation->desc.allocation_bytes == 0 ||
            allocation->desc.allocation_bytes > OSVGPU_APERTURE_SIZE - offset) {
            status = STATUS_INVALID_PARAMETER;
            goto done;
        }
    }
    /* A mode set has no contributing contexts; anything else is an MMIO
     * flip, which DxgKrnl delivers at DIRQL. Arm the lock-free latch: the
     * raster clock scans the new address from its next vblank and reports
     * it there. With the clock stopped no vblank will come, so the flip
     * takes effect at once, as an immediate flip does. */
    if (args->ContextCount != 0 || args->Flags.FlipImmediate ||
        args->Flags.FlipOnNextVSync || KeGetCurrentIrql() > DISPATCH_LEVEL) {
        osvgpu_wddm_flip_arm(&adapter->flip_latch, &adapter->primary_binding,
            allocation, (ULONGLONG)args->PrimaryAddress.QuadPart,
            args->Flags.FlipImmediate || !adapter->vsync_enabled ||
                !adapter->display_mode_active);
        InterlockedIncrement(&adapter->flip_arm_count);
        goto done;
    }
    /* The PASSIVE_LEVEL mode-set path supersedes an unlatched flip. Use the
     * same lock as the software vblank reporter and allocation retirement. */
    KIRQL old_irql;
    KeAcquireSpinLock(&adapter->vsync_lock, &old_irql);
    osvgpu_wddm_flip_cancel(&adapter->flip_latch);
    osvgpu_wddm_primary_publish(&adapter->primary_binding, allocation,
        (ULONGLONG)args->PrimaryAddress.QuadPart);
    KeReleaseSpinLock(&adapter->vsync_lock, old_irql);
done:
#if OSVGPU_DIAGNOSTIC_DISPLAY_LOG
    if (adapter != NULL && args != NULL)
        osvgpu_wddm_display_log_call(adapter, OSVGPU_DISPLAY_LOG_ADDRESS, status,
            args->PrimarySegment, args->Flags.Value, args->hAllocation,
            (ULONGLONG)args->PrimaryAddress.QuadPart);
#endif
    osvgpu_wddm_record_qword(L"SetVidPnSourceAddressStatusTrace", status);
    status = osvgpu_wddm_mode_result(7, status);
    if (log != NULL) {
        event.status = (ULONG)status;
        event.end_qpc = KeQueryPerformanceCounter(NULL).QuadPart;
        log(&osvgpu_wddm_source_address_event_guid, 1, sizeof(event), &event);
        if (args != NULL && identity_start != 0 &&
            identity_start == InterlockedCompareExchange64(&adapter->source_identity_start, 0, 0)) {
            osvgpu_wddm_source_identity_event identity = {
                .begin_qpc = event.begin_qpc, .start_id = (ULONGLONG)identity_start,
                .sequence = event.sequence, .adapter_id = event.adapter_id,
                .source_id = event.source_id, .instance_chars = adapter->source_identity_chars,
            };
            RtlCopyMemory(identity.instance, adapter->source_identity_instance,
                          identity.instance_chars * sizeof(WCHAR));
            log(&osvgpu_wddm_source_identity_event_guid, 1, sizeof(identity), &identity);
        }
    }
    return status;
}

#include "osvgpu_wddm_mpo.inc"

static NTSTATUS APIENTRY osvgpu_wddm_set_vidpn_source_visibility(
    IN_CONST_HANDLE adapter_handle,
    IN_CONST_PDXGKARG_SETVIDPNSOURCEVISIBILITY args)
{
    osvgpu_wddm_adapter *adapter = (osvgpu_wddm_adapter *)adapter_handle;
    LONG sequence = InterlockedIncrement(&osvgpu_wddm_source_visibility_count);
    NTSTATUS status = STATUS_SUCCESS;

    osvgpu_wddm_record_qword(L"SetVidPnSourceVisibilitySequenceTrace", sequence);
    if (args != NULL) {
        osvgpu_wddm_record_qword(L"SetVidPnSourceVisibilitySourceIdTrace",
                                 args->VidPnSourceId);
        osvgpu_wddm_record_qword(L"SetVidPnSourceVisibilityVisibleTrace",
                                 args->Visible);
    }
    if (adapter == NULL || args == NULL || args->VidPnSourceId != 0) {
        status = STATUS_INVALID_PARAMETER;
        goto done;
    }
    KIRQL old_irql;
    KeAcquireSpinLock(&adapter->vsync_lock, &old_irql);
    adapter->display_source_visible = args->Visible;
    KeReleaseSpinLock(&adapter->vsync_lock, old_irql);
done:
#if OSVGPU_DIAGNOSTIC_DISPLAY_LOG
    if (adapter != NULL && args != NULL)
        osvgpu_wddm_display_log_call(adapter, OSVGPU_DISPLAY_LOG_VISIBILITY, status,
            args->Visible, 0, NULL, args->VidPnSourceId);
#endif
    osvgpu_wddm_record_qword(L"SetVidPnSourceVisibilityStatusTrace", status);
    return osvgpu_wddm_mode_result(8, status);
}

/* VidPn stores gamma on the presentation path. Apply it only to scanout. */
static NTSTATUS osvgpu_wddm_set_path_gamma(osvgpu_wddm_post_display *post,
                                          const D3DKMDT_GAMMA_RAMP *gamma)
{
    const BOOLEAN custom=gamma && gamma->Type==D3DDDI_GAMMARAMP_RGB256x3x16;
    if (custom && (!gamma->Data.pRgb256x3x16 || gamma->DataSize!=sizeof(*gamma->Data.pRgb256x3x16)))
        return STATUS_INVALID_PARAMETER;
    if (!custom && gamma && gamma->Type>D3DDDI_GAMMARAMP_DEFAULT)
        return STATUS_NOT_SUPPORTED;
    ExAcquireFastMutex(&post->mutex);
    if (custom) {
        const D3DDDI_GAMMA_RAMP_RGB256x3x16 *rgb=gamma->Data.pRgb256x3x16;
        for (ULONG i=0;i<256;++i) {
            post->gamma[0][i]=(UCHAR)((rgb->Blue[i]+128u)/257u);
            post->gamma[1][i]=(UCHAR)((rgb->Green[i]+128u)/257u);
            post->gamma[2][i]=(UCHAR)((rgb->Red[i]+128u)/257u);
        }
    }
    post->use_gamma=custom;
    ExReleaseFastMutex(&post->mutex);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY osvgpu_wddm_commit_vidpn(
    IN_CONST_HANDLE adapter_handle,
    IN_CONST_PDXGKARG_COMMITVIDPN_CONST args)
{
    osvgpu_wddm_adapter *adapter = (osvgpu_wddm_adapter *)adapter_handle;
    const DXGK_VIDPN_INTERFACE *vidpn = NULL;
    const DXGK_VIDPNTOPOLOGY_INTERFACE *topology = NULL;
    const DXGK_VIDPNSOURCEMODESET_INTERFACE *source_modes = NULL;
    const DXGK_VIDPNTARGETMODESET_INTERFACE *target_modes = NULL;
    D3DKMDT_HVIDPNTOPOLOGY topology_handle = 0;
    D3DKMDT_HVIDPNSOURCEMODESET source_set = 0;
    D3DKMDT_HVIDPNTARGETMODESET target_set = 0;
    const D3DKMDT_VIDPN_PRESENT_PATH *path = NULL;
    const D3DKMDT_VIDPN_SOURCE_MODE *source = NULL;
    const D3DKMDT_VIDPN_TARGET_MODE *target = NULL;
    osvgpu_wddm_allocation *primary = NULL;
    SIZE_T path_count = 0;
    ULONG stage = 1;
    ULONG frame_period = 0;
    ULONG previous_period, previous_lines, previous_active_lines;
    const osvgpu_wddm_display_mode *mode = NULL;
    BOOLEAN was_active, resized;
    KIRQL old_irql;
    LONG sequence = InterlockedIncrement(&osvgpu_wddm_display_commit_count);
    NTSTATUS status = STATUS_INVALID_PARAMETER;

    osvgpu_wddm_record_qword(L"CommitVidPnSequenceTrace", sequence);
    if (adapter == NULL || args == NULL ||
        (args->AffectedVidPnSourceId != 0 && args->AffectedVidPnSourceId != D3DDDI_ID_ALL))
        goto done;
    osvgpu_wddm_record_qword(L"CommitVidPnSourceIdTrace", args->AffectedVidPnSourceId);
    osvgpu_wddm_record_qword(L"CommitVidPnPrimaryAllocationTrace",
        (ULONGLONG)(ULONG_PTR)args->hPrimaryAllocation);
    osvgpu_wddm_record_qword(L"CommitVidPnFunctionalVidPnTrace",
        (ULONGLONG)(ULONG_PTR)args->hFunctionalVidPn);
    if (args->hFunctionalVidPn != 0) {
        stage = 2;
        status = adapter->dxgk.DxgkCbQueryVidPnInterface(args->hFunctionalVidPn,
            DXGK_VIDPN_INTERFACE_VERSION_V1, &vidpn);
        if (!NT_SUCCESS(status)) goto done;
        stage = 3;
        status = vidpn->pfnGetTopology(args->hFunctionalVidPn, &topology_handle, &topology);
        if (!NT_SUCCESS(status)) goto done;
        status = topology->pfnGetNumPaths(topology_handle, &path_count);
        if (!NT_SUCCESS(status)) goto done;
        if (path_count > 1) { status = STATUS_GRAPHICS_INVALID_VIDPN_TOPOLOGY; goto done; }
        if (path_count == 1) {
            stage = 4;
            status = topology->pfnAcquireFirstPathInfo(topology_handle, &path);
            if (!NT_SUCCESS(status)) goto done;
            if (path->VidPnSourceId != 0 || path->VidPnTargetId != 0) {
                status = STATUS_GRAPHICS_INVALID_VIDPN_TOPOLOGY; goto done;
            }
            stage = 5;
            status = vidpn->pfnAcquireSourceModeSet(args->hFunctionalVidPn, 0,
                &source_set, &source_modes);
            if (!NT_SUCCESS(status)) goto done;
            status = source_modes->pfnAcquirePinnedModeInfo(source_set, &source);
            if (!NT_SUCCESS(status)) goto done;
            stage = 6;
            status = vidpn->pfnAcquireTargetModeSet(args->hFunctionalVidPn, 0,
                &target_set, &target_modes);
            if (!NT_SUCCESS(status)) goto done;
            status = target_modes->pfnAcquirePinnedModeInfo(target_set, &target);
            if (!NT_SUCCESS(status)) goto done;
            stage = 7;
            if (source != NULL && source->Type == D3DKMDT_RMT_GRAPHICS)
                mode = osvgpu_wddm_find_display_mode(
                    source->Format.Graphics.PrimSurfSize.cx,
                    source->Format.Graphics.PrimSurfSize.cy);
            if (mode != NULL && target != NULL && OSVGPU_INTERNAL_MODE_LIST) {
                const D3DKMDT_VIDEO_SIGNAL_INFO *signal = &target->VideoSignalInfo;
                for (ULONG i = 0; i < ARRAYSIZE(osvgpu_wddm_display_modes); ++i) {
                    const osvgpu_wddm_display_mode *offer = &osvgpu_wddm_display_modes[i];
                    if (offer->width == mode->width && offer->height == mode->height &&
                        signal->TotalSize.cx == offer->total_width &&
                        signal->TotalSize.cy == offer->total_height &&
                        signal->PixelRate == osvgpu_wddm_pixel_rate(offer)) {
                        mode = offer;
                        break;
                    }
                }
            }
            if (mode == NULL || target == NULL ||
                !osvgpu_wddm_display_format_fits(mode, source->Format.Graphics.PixelFormat) ||
                target->VideoSignalInfo.ActiveSize.cx != mode->width ||
                target->VideoSignalInfo.ActiveSize.cy != mode->height ||
                target->VideoSignalInfo.TotalSize.cx != mode->total_width ||
                target->VideoSignalInfo.TotalSize.cy != mode->total_height ||
                target->VideoSignalInfo.ScanLineOrdering != D3DDDI_VSSLO_PROGRESSIVE ||
                target->VideoSignalInfo.VSyncFreq.Denominator == 0 ||
                path->ContentTransformation.Scaling != D3DKMDT_VPPS_IDENTITY ||
                path->ContentTransformation.Rotation != D3DKMDT_VPPR_IDENTITY) {
                status = STATUS_NOT_SUPPORTED; goto done;
            }
            const D3DKMDT_VIDEO_SIGNAL_INFO *signal = &target->VideoSignalInfo;
            /* The EDID's own timing exists for the preferred mode only. */
            const BOOLEAN edid_timing =
                mode == osvgpu_wddm_preferred_mode(adapter) &&
                signal->PixelRate == osvgpu_wddm_edid_pixel_rate(mode);
            if ((signal->PixelRate != osvgpu_wddm_pixel_rate(mode) && !edid_timing) ||
                signal->HSyncFreq.Denominator == 0 ||
                (ULONGLONG)signal->HSyncFreq.Numerator * signal->TotalSize.cx !=
                    signal->PixelRate * signal->HSyncFreq.Denominator ||
                (ULONGLONG)signal->VSyncFreq.Numerator * signal->TotalSize.cx *
                    signal->TotalSize.cy != signal->PixelRate * signal->VSyncFreq.Denominator) {
                status = STATUS_NOT_SUPPORTED;
                goto done;
            }
            frame_period = !edid_timing ? (10000000u + mode->hz / 2u) / mode->hz :
                mode == &osvgpu_wddm_display_modes[0] ?
                OSVGPU_EDID_VSYNC_PERIOD_100NS :
                (ULONG)((ULONGLONG)mode->total_width * mode->total_height *
                        10000000u / signal->PixelRate);
            osvgpu_wddm_record_qword(L"CommitVidPnSourceModeTrace",
                ((ULONGLONG)source->Format.Graphics.PrimSurfSize.cx << 32) |
                source->Format.Graphics.PrimSurfSize.cy);
            osvgpu_wddm_record_qword(L"CommitVidPnTargetModeTrace",
                ((ULONGLONG)target->VideoSignalInfo.ActiveSize.cx << 32) |
                target->VideoSignalInfo.ActiveSize.cy);
        }
    }
    stage = 8;
    primary = (osvgpu_wddm_allocation *)args->hPrimaryAllocation;
    if (primary != NULL && (primary->magic != OSVGPU_WDDM_ALLOCATION_MAGIC ||
        !primary->is_primary)) { status = STATUS_INVALID_HANDLE; goto done; }
    if (primary && (primary->desc.format == OSVGPU_DXGI_FORMAT_RGBA16_FLOAT ||
                    primary->desc.format == OSVGPU_DXGI_FORMAT_RGB10A2_UNORM) &&
        !osvgpu_hdr_scanout_format(primary->desc.format)) {
        status = STATUS_NOT_SUPPORTED; goto done;
    }
    status=osvgpu_wddm_set_path_gamma(&adapter->post,path ? &path->GammaRamp : NULL);
    if (!NT_SUCCESS(status)) goto done;
    /* Publish the target and its timer together after validation. */
    KeAcquireSpinLock(&adapter->vsync_lock, &old_irql);
    was_active = adapter->display_mode_active;
    previous_period = adapter->display_frame_period;
    previous_lines = adapter->display_total_lines;
    previous_active_lines = adapter->display_active_lines;
    resized = mode != NULL && (adapter->display_active_width != mode->width ||
        previous_active_lines != mode->height);
    adapter->display_active_width = mode != NULL ? mode->width : 0;
    adapter->display_frame_period = frame_period;
    adapter->display_active_lines = mode != NULL ? mode->height : 0;
    adapter->display_total_lines = mode != NULL ? mode->total_height : 0;
    osvgpu_wddm_flip_cancel(&adapter->flip_latch);
    if (path_count == 0) {
        adapter->display_mode_active = 0;
        adapter->display_source_visible = FALSE;
        osvgpu_wddm_primary_publish(&adapter->primary_binding, NULL, 0);
    } else {
        /* Commit has no segment offset for a replacement allocation. */
        if (primary != NULL)
            osvgpu_wddm_primary_replace(&adapter->primary_binding, primary);
        else if (OSVGPU_INTERNAL_MODE_LIST && resized && previous_active_lines)
            osvgpu_wddm_primary_publish(&adapter->primary_binding, NULL, 0);
        adapter->display_mode_active = !args->Flags.PathPoweredOff;
    }
    if (adapter->vsync_enabled && adapter->vsync_timer != NULL) {
        if (adapter->display_mode_active) {
            if (!was_active || previous_period != frame_period ||
                previous_lines != adapter->display_total_lines ||
                (OSVGPU_INTERNAL_MODE_LIST && previous_active_lines != adapter->display_active_lines))
                osvgpu_wddm_arm_vsync(adapter);
        } else if (was_active) {
            (void)ExCancelTimer(adapter->vsync_timer, NULL);
        }
    }
    KeReleaseSpinLock(&adapter->vsync_lock, old_irql);
    status = STATUS_SUCCESS;
    stage = 0;
done:
    if (source != NULL) (void)source_modes->pfnReleaseModeInfo(source_set, source);
    if (target != NULL) (void)target_modes->pfnReleaseModeInfo(target_set, target);
    if (source_set != 0) (void)vidpn->pfnReleaseSourceModeSet(args->hFunctionalVidPn, source_set);
    if (target_set != 0) (void)vidpn->pfnReleaseTargetModeSet(args->hFunctionalVidPn, target_set);
    if (path != NULL) (void)topology->pfnReleasePathInfo(topology_handle, path);
#if OSVGPU_DIAGNOSTIC_DISPLAY_LOG
    if (adapter != NULL && args != NULL)
        osvgpu_wddm_display_log_call(adapter, OSVGPU_DISPLAY_LOG_COMMIT, status,
            (ULONG)path_count, args->Flags.PathPoweredOff, args->hPrimaryAllocation,
            args->AffectedVidPnSourceId);
#endif
    osvgpu_wddm_record_qword(L"CommitVidPnPathCountTrace", path_count);
    osvgpu_wddm_record_qword(L"CommitVidPnValidationStageTrace", stage);
    osvgpu_wddm_record_qword(L"CommitVidPnStatusTrace", (ULONG)status);
    if (adapter != NULL)
        osvgpu_wddm_record_qword(L"CommitVidPnModeActiveTrace", adapter->display_mode_active);
    return osvgpu_wddm_mode_result(5, status);
}

static NTSTATUS APIENTRY osvgpu_wddm_update_active_vidpn_present_path(
    IN_CONST_HANDLE adapter_handle,
    IN_CONST_PDXGKARG_UPDATEACTIVEVIDPNPRESENTPATH_CONST args)
{
    ULONG sequence = (ULONG)InterlockedIncrement(
        &osvgpu_wddm_update_active_path_count);
    NTSTATUS status = STATUS_SUCCESS;

    osvgpu_wddm_record_qword(L"UpdateActiveVidPnPresentPathSequenceTrace",
                             sequence);
    osvgpu_wddm_record_qword(L"UpdateActiveVidPnPresentPathAdapterTrace",
        (ULONGLONG)(ULONG_PTR)adapter_handle);
    if (!args || !adapter_handle || args->VidPnPresentPathInfo.VidPnSourceId ||
        args->VidPnPresentPathInfo.VidPnTargetId) {
        status = STATUS_INVALID_PARAMETER;
    } else {
        status=osvgpu_wddm_set_path_gamma(&((osvgpu_wddm_adapter *)adapter_handle)->post,
                                          &args->VidPnPresentPathInfo.GammaRamp);
        osvgpu_wddm_record_qword(L"UpdateActiveVidPnPresentPathSourceTrace",
            args->VidPnPresentPathInfo.VidPnSourceId);
        osvgpu_wddm_record_qword(L"UpdateActiveVidPnPresentPathTargetTrace",
            args->VidPnPresentPathInfo.VidPnTargetId);
    }
    osvgpu_wddm_record_qword(L"UpdateActiveVidPnPresentPathStatusTrace", status);
    return status;
}

static NTSTATUS APIENTRY osvgpu_wddm_recommend_monitor_modes(
    IN_CONST_HANDLE adapter_handle,
    IN_CONST_PDXGKARG_RECOMMENDMONITORMODES_CONST args)
{
    ULONG sequence = (ULONG)InterlockedIncrement(
        &osvgpu_wddm_recommend_monitor_modes_count);
    D3DKMDT_MONITOR_SOURCE_MODE *mode;
    D3DKMDT_MONITOR_SOURCE_MODE_ID mode_id;
    const DXGK_MONITORSOURCEMODESET_INTERFACE *mode_set;
    NTSTATUS status;
    LARGE_INTEGER query_time;
    ULONG i;

    KeQuerySystemTimePrecise(&query_time);
    osvgpu_wddm_record_qword(L"RecommendMonitorModesSequenceTrace",
                             sequence);
    osvgpu_wddm_record_qword(L"RecommendMonitorModesTime100nsTrace",
                             (ULONGLONG)query_time.QuadPart);
    if (args == NULL) {
        osvgpu_wddm_record_qword(L"RecommendMonitorModesStatusTrace",
                                 STATUS_INVALID_PARAMETER);
        return STATUS_INVALID_PARAMETER;
    }
    osvgpu_wddm_record_qword(L"RecommendMonitorModesTargetIdTrace",
                             args->VideoPresentTargetId);
    osvgpu_wddm_record_qword(L"RecommendMonitorModesSourceModeSetTrace",
                             (ULONGLONG)(ULONG_PTR)
                                 args->hMonitorSourceModeSet);
    osvgpu_wddm_record_qword(L"RecommendMonitorModesInterfaceTrace",
                             (ULONGLONG)(ULONG_PTR)
                                 args->pMonitorSourceModeSetInterface);
    if (args->VideoPresentTargetId != 0 ||
        args->pMonitorSourceModeSetInterface == NULL) {
        osvgpu_wddm_record_qword(L"RecommendMonitorModesStatusTrace",
                                 STATUS_INVALID_PARAMETER);
        return STATUS_INVALID_PARAMETER;
    }
    mode_set = args->pMonitorSourceModeSetInterface;
    /* The EDID names one timing; the driver adds the virtual output's modes. */
    for (i = 0; i < ARRAYSIZE(osvgpu_wddm_display_modes); ++i) {
        status = mode_set->pfnCreateNewModeInfo(args->hMonitorSourceModeSet,
                                                 &mode);
        osvgpu_wddm_record_qword(L"RecommendMonitorModesCreateStatusTrace",
                                 status);
        if (!NT_SUCCESS(status))
            break;

        /* CreateNewModeInfo assigns the monitor mode ID. */
        mode_id = mode->Id;
        RtlZeroMemory(mode, sizeof(*mode));
        mode->Id = mode_id;
        osvgpu_wddm_record_qword(L"RecommendMonitorModesModeIdTrace", mode_id);
        osvgpu_wddm_fill_signal(&mode->VideoSignalInfo,
                                &osvgpu_wddm_display_modes[i]);
        mode->Origin = D3DKMDT_MCO_DRIVER;
        mode->Preference = &osvgpu_wddm_display_modes[i] ==
            osvgpu_wddm_preferred_mode(
                (const osvgpu_wddm_adapter *)adapter_handle) ?
            D3DKMDT_MP_PREFERRED : D3DKMDT_MP_NOTPREFERRED;
        mode->ColorBasis = D3DKMDT_CB_SRGB;
        mode->ColorCoeffDynamicRanges.FirstChannel = 8;
        mode->ColorCoeffDynamicRanges.SecondChannel = 8;
        mode->ColorCoeffDynamicRanges.ThirdChannel = 8;
        mode->ColorCoeffDynamicRanges.FourthChannel = 8;

        /* Ownership passes to VidPN after a successful add. */
        status = mode_set->pfnAddMode(args->hMonitorSourceModeSet, mode);
        osvgpu_wddm_record_qword(L"RecommendMonitorModesAddStatusTrace",
                                 status);
        if (!NT_SUCCESS(status) ||
            status == STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET)
            (void)mode_set->pfnReleaseModeInfo(args->hMonitorSourceModeSet,
                                               mode);
        if (status == STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET)
            status = STATUS_SUCCESS;
        if (!NT_SUCCESS(status))
            break;
    }
    if (NT_SUCCESS(status))
        status = STATUS_SUCCESS;
    osvgpu_wddm_record_qword(L"RecommendMonitorModesStatusTrace", status);
    return status;
}

#if DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_1
static NTSTATUS APIENTRY osvgpu_wddm_update_monitor_link_info(
    IN_CONST_HANDLE adapter_handle,
    INOUT_PDXGKARG_UPDATEMONITORLINKINFO args)
{
    ULONG sequence = (ULONG)InterlockedIncrement(
        &osvgpu_wddm_update_monitor_link_info_count);

    osvgpu_wddm_record_qword(L"UpdateMonitorLinkInfoSequenceTrace", sequence);
    if (args == NULL || adapter_handle == NULL ||
        args->VideoPresentTargetId != 0) {
        osvgpu_wddm_record_qword(L"UpdateMonitorLinkInfoStatusTrace",
                                 STATUS_INVALID_PARAMETER);
        return STATUS_INVALID_PARAMETER;
    }

    /* The virtual target exposes no optional link capabilities. Keep the
     * OS-provided UsageHints intact and explicitly report an empty set. */
    args->MonitorLinkInfo.Capabilities.Value = 0;
#if DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_4
    args->MonitorLinkInfo.DitheringSupport.Value = 0;
#endif
    osvgpu_wddm_record_qword(L"UpdateMonitorLinkInfoTargetTrace",
                             args->VideoPresentTargetId);
    osvgpu_wddm_record_qword(L"UpdateMonitorLinkInfoUsageHintsTrace",
                             args->MonitorLinkInfo.UsageHints.Value);
    osvgpu_wddm_record_qword(L"UpdateMonitorLinkInfoCapabilitiesTrace",
                             args->MonitorLinkInfo.Capabilities.Value);
    osvgpu_wddm_record_qword(L"UpdateMonitorLinkInfoStatusTrace",
                             STATUS_SUCCESS);
    return STATUS_SUCCESS;
}
#endif

static NTSTATUS APIENTRY osvgpu_wddm_get_scanline(
    IN_CONST_HANDLE adapter_handle,
    INOUT_PDXGKARG_GETSCANLINE args)
{
    osvgpu_wddm_adapter *adapter = (osvgpu_wddm_adapter *)adapter_handle;
    ULONGLONG frame_phase;
    ULONG period, active_lines, total_lines;
    KIRQL old_irql;
    ULONG64 qpc_time;
    ULONG scanline;

    if (adapter_handle == NULL || args == NULL || args->VidPnTargetId != 0)
        return STATUS_INVALID_PARAMETER;

    KeAcquireSpinLock(&adapter->vsync_lock, &old_irql);
    if (!adapter->display_mode_active) {
        KeReleaseSpinLock(&adapter->vsync_lock, old_irql);
        return STATUS_DEVICE_NOT_READY;
    }
    period = adapter->display_frame_period;
    active_lines = adapter->display_active_lines;
    total_lines = adapter->display_total_lines;
    frame_phase = KeQueryInterruptTimePrecise(&qpc_time) % period;
    KeReleaseSpinLock(&adapter->vsync_lock, old_irql);
    scanline = (ULONG)((frame_phase * total_lines) / period);
    args->InVerticalBlank = (scanline >= active_lines);
    args->ScanLine = scanline;
    osvgpu_wddm_record_qword(L"GetScanLineTargetTrace",
                             args->VidPnTargetId);
    osvgpu_wddm_record_qword(L"GetScanLineOutputTrace",
        ((ULONGLONG)args->InVerticalBlank << 32) | scanline);
    osvgpu_wddm_record_qword(L"GetScanLineCountTrace",
        (ULONG)InterlockedIncrement(&osvgpu_wddm_scanline_call_count));
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY osvgpu_wddm_control_interrupt(
    IN_CONST_HANDLE adapter_handle,
    IN_CONST_DXGK_INTERRUPT_TYPE interrupt_type,
    IN_BOOLEAN enable_interrupt)
{
    osvgpu_wddm_adapter *adapter = (osvgpu_wddm_adapter *)adapter_handle;
    KIRQL old_irql;
    if (adapter == NULL)
        return STATUS_INVALID_PARAMETER;
    osvgpu_wddm_record_qword(L"ControlInterruptTypeTrace", interrupt_type);
    osvgpu_wddm_record_qword(L"ControlInterruptEnableTrace", enable_interrupt ? 1 : 0);
    osvgpu_wddm_record_qword(L"ControlInterruptCountTrace",
        (ULONG)InterlockedIncrement(&osvgpu_wddm_control_interrupt_call_count));
    if (interrupt_type != DXGK_INTERRUPT_CRTC_VSYNC)
        return STATUS_NOT_IMPLEMENTED;
    KeAcquireSpinLock(&adapter->vsync_lock, &old_irql);
    if (adapter->vsync_timer == NULL) {
        KeReleaseSpinLock(&adapter->vsync_lock, old_irql);
        return STATUS_DEVICE_NOT_READY;
    }
    if (enable_interrupt && !adapter->vsync_enabled) {
        adapter->vsync_enabled = 1;
        if (adapter->display_mode_active)
            osvgpu_wddm_arm_vsync(adapter);
    } else if (!enable_interrupt && adapter->vsync_enabled) {
        adapter->vsync_enabled = 0;
        if (adapter->display_mode_active)
            (void)ExCancelTimer(adapter->vsync_timer, NULL);
    }
    KeReleaseSpinLock(&adapter->vsync_lock, old_irql);
    osvgpu_wddm_record_vsync(adapter);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY osvgpu_wddm_set_power_component_fstate(
    IN_CONST_HANDLE adapter_handle, UINT component_index, UINT fstate)
{
    osvgpu_wddm_record_qword(L"PowerComponentIndexTrace", component_index);
    osvgpu_wddm_record_qword(L"PowerComponentFStateTrace", fstate);
    osvgpu_wddm_record_qword(L"PowerCallbackCountTrace",
        (ULONG)InterlockedIncrement(&osvgpu_wddm_power_callback_count));
    return adapter_handle != NULL ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
}

static NTSTATUS APIENTRY osvgpu_wddm_power_runtime_control_request(
    IN_CONST_HANDLE adapter_handle, LPCGUID power_control_code,
    PVOID input_buffer, SIZE_T input_buffer_size, PVOID output_buffer,
    SIZE_T output_buffer_size, PSIZE_T bytes_returned)
{
    UNREFERENCED_PARAMETER(input_buffer_size);
    UNREFERENCED_PARAMETER(output_buffer);
    UNREFERENCED_PARAMETER(output_buffer_size);
    if (bytes_returned != NULL)
        *bytes_returned = 0;
    if (adapter_handle == NULL || power_control_code == NULL)
        return STATUS_INVALID_PARAMETER;
    osvgpu_wddm_record_qword(L"PowerControlCodeTrace",
                             *(const ULONG *)power_control_code);
    osvgpu_wddm_record_qword(L"PowerCallbackCountTrace",
        (ULONG)InterlockedIncrement(&osvgpu_wddm_power_callback_count));
    UNREFERENCED_PARAMETER(input_buffer);
    return STATUS_NOT_SUPPORTED;
}

static NTSTATUS APIENTRY osvgpu_wddm_set_palette(
    IN_CONST_HANDLE adapter_handle,
    IN_CONST_PDXGKARG_SETPALETTE args)
{
    UNREFERENCED_PARAMETER(adapter_handle);
    if (args == NULL || args->VidPnSourceId != 0)
        return STATUS_INVALID_PARAMETER;
    /* The virtual output is true-color; palette updates are not needed. */
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY osvgpu_wddm_set_pointer_position(
    IN_CONST_HANDLE adapter_handle,
    IN_CONST_PDXGKARG_SETPOINTERPOSITION args)
{
    UNREFERENCED_PARAMETER(adapter_handle);
    if (args == NULL || args->VidPnSourceId != 0)
        return STATUS_INVALID_PARAMETER;
#if OSVGPU_INTERNAL_HW_CURSOR
    osvgpu_wddm_adapter *adapter = (osvgpu_wddm_adapter *)adapter_handle;
    if (adapter && adapter->pointer) {
        if (adapter->display_mode_active) {
            osvgpu_wddm_cursor *cursor = adapter->pointer;
            ExAcquireFastMutex(&cursor->mutex);
            cursor->visible = args->Flags.Visible != 0;
            if (cursor->visible) {
                cursor->x = args->X;
                cursor->y = args->Y;
            }
            InterlockedIncrement(&cursor->generation);
            ExReleaseFastMutex(&cursor->mutex);
        }
        return STATUS_SUCCESS;
    }
#endif
    /* Cursor composition is performed by Windows in the framebuffer. */
    return args->Flags.Visible ? STATUS_NOT_SUPPORTED : STATUS_SUCCESS;
}

static NTSTATUS APIENTRY osvgpu_wddm_set_pointer_shape(
    IN_CONST_HANDLE adapter_handle,
    IN_CONST_PDXGKARG_SETPOINTERSHAPE args)
{
    UNREFERENCED_PARAMETER(adapter_handle);
    if (args == NULL || args->VidPnSourceId != 0)
        return STATUS_INVALID_PARAMETER;
#if OSVGPU_INTERNAL_HW_CURSOR
    osvgpu_wddm_adapter *adapter = (osvgpu_wddm_adapter *)adapter_handle;
    if (adapter && adapter->pointer) {
        osvgpu_wddm_cursor *cursor = adapter->pointer;
        ExAcquireFastMutex(&cursor->mutex);
        const BOOLEAN accepted = osvgpu_cursor_set_image(&cursor->image, args->Flags.Value,
            args->Width, args->Height, args->Pitch, args->XHot, args->YHot, args->pPixels);
        if (accepted)
            InterlockedIncrement(&cursor->generation);
        ExReleaseFastMutex(&cursor->mutex);
        return accepted ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
    }
#endif
    /* Advertise no hardware cursor; the OS composes the cursor in software. */
    return STATUS_NOT_SUPPORTED;
}

static NTSTATUS APIENTRY osvgpu_wddm_query_vidpn_hw_capability(
    IN_CONST_HANDLE adapter_handle,
    INOUT_PDXGKARG_QUERYVIDPNHWCAPABILITY args)
{
    UNREFERENCED_PARAMETER(adapter_handle);
    if (args == NULL || args->SourceId != 0 || args->TargetId != 0)
        return osvgpu_wddm_mode_result(6, STATUS_INVALID_PARAMETER);
    RtlZeroMemory(&args->VidPnHWCaps, sizeof(args->VidPnHWCaps));
    args->VidPnHWCaps.DriverColorConvert = TRUE;
    return osvgpu_wddm_mode_result(6, STATUS_SUCCESS);
}

static NTSTATUS APIENTRY osvgpu_wddm_stop_and_release_post_display(
    PVOID miniport_context,
    D3DDDI_VIDEO_PRESENT_TARGET_ID target_id,
    PDXGK_DISPLAY_INFORMATION display_info)
{
    osvgpu_wddm_adapter *adapter = (osvgpu_wddm_adapter *)miniport_context;
    NTSTATUS status = STATUS_NOT_SUPPORTED;
    if (miniport_context == NULL || target_id != 0 || display_info == NULL) {
        status = STATUS_INVALID_PARAMETER;
    } else if (osvgpu_wddm_post_usable(&adapter->post.info)) {
        /* Hand back the framebuffer on show, black, and stop as usual. It is
         * what Windows gave us; only if ramfb will not take that back is it
         * ours, since the next driver has to draw where VNC looks. */
        osvgpu_wddm_post_stop_copy(adapter);
        if (adapter->post.surface != NULL)
            osvgpu_wddm_post_restore(adapter);
        else if (adapter->post.view != NULL)
            osvgpu_wddm_post_black(&adapter->post);
        DXGK_DISPLAY_INFORMATION info = adapter->post.info;
        status = osvgpu_wddm_stop_device(adapter);
        if (NT_SUCCESS(status)) {
            info.TargetId = target_id;
            *display_info = info;
        }
    }

    /* Without a POST framebuffer there is nothing to hand off: the failure
     * requests the ordinary StopDevice path. */
    osvgpu_wddm_record_restart_callback(L"StopReleasePostDisplayTrace", status,
                                        target_id, 0, 0);
    return status;
}

static NTSTATUS APIENTRY osvgpu_wddm_present_display_only(
    IN_CONST_HANDLE adapter_handle,
    IN_CONST_PDXGKARG_PRESENT_DISPLAYONLY args)
{
    DXGKARGCB_PRESENT_DISPLAYONLY_PROGRESS progress;
    osvgpu_wddm_adapter *adapter = (osvgpu_wddm_adapter *)adapter_handle;
    osvgpu_wddm_allocation *allocation;
    NTSTATUS status = STATUS_SUCCESS;

    if (adapter == NULL || args == NULL || args->VidPnSourceId != 0 ||
        args->pfnPresentDisplayOnlyProgress == NULL || args->pSource == NULL ||
        args->BytesPerPixel != 4 || args->Pitch <= 0 || args->Flags.Rotate)
        return STATUS_INVALID_PARAMETER;
    ExAcquireFastMutex(&adapter->escape_mutex);
    allocation = osvgpu_wddm_primary_allocation(&adapter->primary_binding);
    if (allocation == NULL ||
        allocation->magic != OSVGPU_WDDM_ALLOCATION_MAGIC ||
        allocation->backing_system_address == NULL ||
        allocation->desc.format != OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM ||
        args->Pitch < (LONG)(allocation->desc.width * 4u) ||
        allocation->desc.pitch < allocation->desc.width * 4u ||
        allocation->desc.allocation_bytes <
            (ULONGLONG)allocation->desc.pitch * allocation->desc.height) {
        status = STATUS_GRAPHICS_NO_VIDEO_MEMORY;
    } else {
        ULONG row;
        for (row = 0; row < allocation->desc.height; ++row) {
            RtlCopyMemory((PUCHAR)allocation->backing_system_address +
                              (SIZE_T)row * allocation->desc.pitch,
                          (const PUCHAR)args->pSource +
                              (SIZE_T)row * (ULONG)args->Pitch,
                          allocation->desc.width * 4u);
        }
        KeMemoryBarrier();
    }
    osvgpu_wddm_escape_unlock(adapter);
    progress.VidPnSourceId = args->VidPnSourceId;
    progress.ProgressId = NT_SUCCESS(status) ?
        DXGK_PRESENT_DISPLAYONLY_PROGRESS_ID_COMPLETE :
        DXGK_PRESENT_DISPLAYONLY_PROGRESS_ID_FAILED;
    args->pfnPresentDisplayOnlyProgress(adapter_handle, &progress);
    return status;
}

static NTSTATUS APIENTRY osvgpu_wddm_system_display_enable(
    PVOID miniport_context,
    D3DDDI_VIDEO_PRESENT_TARGET_ID target_id,
    PDXGKARG_SYSTEM_DISPLAY_ENABLE_FLAGS flags,
    UINT *width, UINT *height, D3DDDIFORMAT *color_format)
{
    osvgpu_wddm_adapter *adapter = (osvgpu_wddm_adapter *)miniport_context;
    UNREFERENCED_PARAMETER(flags);
    UNREFERENCED_PARAMETER(target_id);
    if (miniport_context == NULL || width == NULL || height == NULL ||
        color_format == NULL)
        return STATUS_INVALID_PARAMETER;

    /* Only the POST framebuffer stays mapped through a bugcheck. VidPN
     * backing can be replaced or unmapped during ordinary allocation
     * teardown, so without one there is no safe handoff. */
    if (adapter->post.view == NULL)
        return STATUS_NOT_SUPPORTED;
    InterlockedExchange(&adapter->post.bugcheck_owner, 1);
    *width = adapter->post.info.Width;
    *height = adapter->post.info.Height;
    *color_format = adapter->post.info.ColorFormat;
    return STATUS_SUCCESS;
}

static VOID APIENTRY osvgpu_wddm_system_display_write(
    PVOID miniport_context, PVOID source, UINT source_width,
    UINT source_height, UINT source_stride, UINT position_x, UINT position_y)
{
    osvgpu_wddm_adapter *adapter = (osvgpu_wddm_adapter *)miniport_context;
    osvgpu_wddm_allocation *allocation;
    ULONG row_bytes, copy_width, copy_height;
    ULONGLONG source_bytes, destination_bytes;

    if (adapter == NULL || source == NULL || source_width == 0 ||
        source_height == 0 || source_width > MAXULONG / 4u ||
        source_stride < source_width * 4u)
        return;
    if (adapter->post.bugcheck_owner) {
        if (adapter->post.view != NULL)
            osvgpu_wddm_post_system_write(&adapter->post, source, source_width,
                source_height, source_stride, position_x, position_y);
        return;
    }
    allocation = osvgpu_wddm_primary_allocation(&adapter->primary_binding);
    if (allocation == NULL ||
        allocation->magic != OSVGPU_WDDM_ALLOCATION_MAGIC ||
        allocation->backing_system_address == NULL ||
        allocation->desc.format != OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM ||
        allocation->desc.width > MAXULONG / 4u ||
        allocation->desc.pitch < allocation->desc.width * 4u)
        return;

    /* PositionX/Y select the destination; the source starts at its first pixel. */
    if (position_x >= allocation->desc.width ||
        position_y >= allocation->desc.height)
        return;
    destination_bytes = (ULONGLONG)allocation->desc.pitch * allocation->desc.height;
    if (destination_bytes > allocation->desc.allocation_bytes ||
        destination_bytes > MAXULONG_PTR -
            (ULONG_PTR)allocation->backing_system_address)
        return;
    copy_width = min(source_width, allocation->desc.width - position_x);
    copy_height = min(source_height, allocation->desc.height - position_y);
    row_bytes = copy_width * 4u;
    source_bytes = (ULONGLONG)(copy_height - 1u) * source_stride + row_bytes;
    if (source_bytes > MAXULONG_PTR - (ULONG_PTR)source)
        return;
    for (ULONG row = 0; row < copy_height; ++row) {
        RtlCopyMemory((PUCHAR)allocation->backing_system_address +
                          (SIZE_T)(row + position_y) *
                              allocation->desc.pitch + position_x * 4u,
                      (const PUCHAR)source +
                          (SIZE_T)row * source_stride,
                      row_bytes);
    }
    KeMemoryBarrier();
}

static NTSTATUS APIENTRY osvgpu_wddm_set_power_state(
    IN_CONST_PVOID miniport_context, IN_ULONG device_uid,
    IN_DEVICE_POWER_STATE device_power_state, IN_POWER_ACTION action_type)
{
    UNREFERENCED_PARAMETER(miniport_context);
    /* DISPLAY_ADAPTER_HW_ID (Video.h) is the all-ones UID. ActionType
     * is unreliable in D0, so only bucket reset on a non-D0 request. */
    const BOOLEAN reset = device_power_state != PowerDeviceD0 &&
                          action_type == PowerActionShutdownReset;
    const BOOLEAN resume = device_power_state == PowerDeviceD0;
    PCWSTR slot;
#if OSVGPU_INTERNAL_SCREEN_CAPTURE
    if (!resume && device_uid == (ULONG)-1 && miniport_context != NULL)
        osvgpu_wddm_drain_capture_probe((osvgpu_wddm_adapter *)miniport_context);
#endif
    if (resume && device_uid == (ULONG)-1 && miniport_context != NULL)
        osvgpu_wddm_post_resume((osvgpu_wddm_adapter *)miniport_context);
#if OSVGPU_DIAGNOSTIC_VA_DRAIN_TAG
    if (!resume && device_uid == (ULONG)-1 && miniport_context != NULL)
        osvgpu_wddm_va_tags_save((osvgpu_wddm_adapter *)miniport_context,
                                 OSVGPU_VA_TAGS_POWER);
#endif
    if (device_uid == (ULONG)-1)
        slot = resume ? L"AdapterPowerD0Trace" :
            (reset ? L"AdapterShutdownResetTrace" : L"AdapterPowerTransitionTrace");
    else
        slot = resume ? L"ChildPowerD0Trace" :
            (reset ? L"ChildShutdownResetTrace" : L"ChildPowerTransitionTrace");
    osvgpu_wddm_record_restart_callback(slot, STATUS_SUCCESS, device_uid,
                                        (ULONG)device_power_state, (ULONG)action_type);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY osvgpu_wddm_notify_acpi_event(
    IN_CONST_PVOID miniport_context, IN_DXGK_EVENT_TYPE event_type,
    IN_ULONG event, IN_PVOID argument, OUT_PULONG acpi_flags)
{
    UNREFERENCED_PARAMETER(miniport_context);
    UNREFERENCED_PARAMETER(event_type);
    UNREFERENCED_PARAMETER(event);
    UNREFERENCED_PARAMETER(argument);
    if (acpi_flags != NULL)
        *acpi_flags = 0;
    return STATUS_NOT_SUPPORTED;
}

static VOID APIENTRY osvgpu_wddm_reset_device(IN_CONST_PVOID miniport_context)
{
    UNREFERENCED_PARAMETER(miniport_context);
}

static VOID APIENTRY osvgpu_wddm_unload(VOID)
{
}

static NTSTATUS APIENTRY osvgpu_wddm_query_interface(
    IN_CONST_PVOID miniport_context, IN_PQUERY_INTERFACE query_interface)
{
    ULONG sequence = (ULONG)InterlockedIncrement(
        &osvgpu_wddm_query_interface_sequence);
    PVOID stack_frames[8] = {0};
    ULONG stack_frame_count;
    LARGE_INTEGER query_time;
    PVOID caller_address = _ReturnAddress();
    ULONGLONG interface_guid_data4 = 0;
    NTSTATUS status = STATUS_NOT_SUPPORTED;

    KeQuerySystemTimePrecise(&query_time);
    if (query_interface == NULL || query_interface->InterfaceType == NULL) {
        osvgpu_wddm_record_qword(L"QueryInterfaceStatusTrace",
                                 STATUS_INVALID_PARAMETER);
        osvgpu_wddm_record_qi(sequence, L"Status", STATUS_INVALID_PARAMETER);
        return STATUS_INVALID_PARAMETER;
    }
    osvgpu_wddm_record_qi(sequence, L"InterfaceGuidData1",
        query_interface->InterfaceType->Data1);
    osvgpu_wddm_record_qi(sequence, L"InterfaceGuidData2",
        query_interface->InterfaceType->Data2);
    osvgpu_wddm_record_qi(sequence, L"InterfaceGuidData3",
        query_interface->InterfaceType->Data3);
    RtlCopyMemory(&interface_guid_data4,
                  query_interface->InterfaceType->Data4,
                  sizeof(query_interface->InterfaceType->Data4));
    osvgpu_wddm_record_qi(sequence, L"InterfaceGuidData4",
                          interface_guid_data4);
    osvgpu_wddm_record_qi(sequence, L"InterfaceSize",
                           query_interface->Size);
    osvgpu_wddm_record_qi(sequence, L"InterfaceVersion",
                           query_interface->Version);
    osvgpu_wddm_record_qi(sequence, L"InterfaceDeviceUid",
                           query_interface->DeviceUid);
    osvgpu_wddm_record_qi(sequence, L"CallerAddress",
                           (ULONGLONG)(ULONG_PTR)caller_address);
    osvgpu_wddm_record_qi(sequence, L"InterfaceSpecificDataAddress",
                           (ULONGLONG)(ULONG_PTR)
                               query_interface->InterfaceSpecificData);
    stack_frame_count = RtlWalkFrameChain(
        stack_frames, RTL_NUMBER_OF(stack_frames), 0);
    osvgpu_wddm_record_qi(sequence, L"StackFrameCount", stack_frame_count);
    for (ULONG frame_index = 0;
         frame_index < stack_frame_count &&
             frame_index < RTL_NUMBER_OF(stack_frames);
         ++frame_index) {
        WCHAR field[24] = L"StackFrame0";

        field[10] = (WCHAR)(L'0' + frame_index);
        field[11] = L'\0';
        osvgpu_wddm_record_qi(sequence, field,
            (ULONGLONG)(ULONG_PTR)stack_frames[frame_index]);
    }
    osvgpu_wddm_record_qi(sequence, L"Time100ns",
                           (ULONGLONG)query_time.QuadPart);

    if (RtlCompareMemory(query_interface->InterfaceType,
                         &osvgpu_guid_wddm_interface_feature,
                         sizeof(osvgpu_guid_wddm_interface_feature)) ==
        sizeof(osvgpu_guid_wddm_interface_feature)) {
        osvgpu_wddm_feature_interface_v1 *feature_interface;

        if (query_interface->Version >= 1 &&
            query_interface->Size >= sizeof(*feature_interface) &&
            query_interface->Interface != NULL) {
            feature_interface = (osvgpu_wddm_feature_interface_v1 *)
                query_interface->Interface;
            RtlZeroMemory(feature_interface, sizeof(*feature_interface));
            feature_interface->size = sizeof(*feature_interface);
            feature_interface->version = 1;
            feature_interface->context = (PVOID)miniport_context;
            feature_interface->interface_reference =
                osvgpu_wddm_feature_interface_reference;
            feature_interface->interface_dereference =
                osvgpu_wddm_feature_interface_dereference;
            feature_interface->query_feature_support =
                osvgpu_wddm_query_feature_support;
            feature_interface->query_feature_interface =
                osvgpu_wddm_query_feature_interface;
            query_interface->Size = sizeof(*feature_interface);
            query_interface->Version = 1;
            status = STATUS_SUCCESS;
        } else if (query_interface->Interface == NULL) {
            status = STATUS_INVALID_PARAMETER;
        } else {
            status = STATUS_BUFFER_TOO_SMALL;
        }
    } else if (RtlCompareMemory(query_interface->InterfaceType,
                                &osvgpu_guid_dxgk_mipi_dsi_interface,
                                sizeof(osvgpu_guid_dxgk_mipi_dsi_interface)) ==
               sizeof(osvgpu_guid_dxgk_mipi_dsi_interface)) {
        DXGK_MIPI_DSI_INTERFACE *dsi_interface;

        if (query_interface->Version >=
                DXGK_MIPI_DSI_INTERFACE_VERSION_1 &&
            query_interface->Size >= sizeof(*dsi_interface) &&
            query_interface->Interface != NULL) {
            dsi_interface = (DXGK_MIPI_DSI_INTERFACE *)
                query_interface->Interface;
            RtlZeroMemory(dsi_interface, sizeof(*dsi_interface));
            dsi_interface->Size = sizeof(*dsi_interface);
            dsi_interface->Version = DXGK_MIPI_DSI_INTERFACE_VERSION_1;
            dsi_interface->Context = (PVOID)miniport_context;
            dsi_interface->InterfaceReference =
                osvgpu_wddm_feature_interface_reference;
            dsi_interface->InterfaceDereference =
                osvgpu_wddm_feature_interface_dereference;
            dsi_interface->DxgkDdiDsiCaps = osvgpu_wddm_dsi_caps;
            dsi_interface->DxgkDdiDsiTransmission =
                osvgpu_wddm_dsi_transmission;
            dsi_interface->DxgkDdiDsiReset = osvgpu_wddm_dsi_reset;
            query_interface->Size = sizeof(*dsi_interface);
            query_interface->Version =
                DXGK_MIPI_DSI_INTERFACE_VERSION_1;
            status = STATUS_SUCCESS;
        } else if (query_interface->Interface == NULL) {
            status = STATUS_INVALID_PARAMETER;
        } else {
            status = STATUS_BUFFER_TOO_SMALL;
        }
    }
    osvgpu_wddm_record_qword(L"QueryInterfaceStatusTrace",
                             status);
    osvgpu_wddm_record_qi(sequence, L"Status", status);
    return status;
}

static VOID APIENTRY osvgpu_wddm_control_etw_logging(
    IN_BOOLEAN enable, IN_ULONG flags, IN_UCHAR level)
{
    UNREFERENCED_PARAMETER(flags);
    /* ETW level 0 collects all levels; this event is informational (4). */
    InterlockedExchange(&osvgpu_wddm_informational_etw_enabled,
                        enable && (level == 0 || level >= 4));
}

static NTSTATUS osvgpu_wddm_allocate_gpu_backing(
    osvgpu_wddm_adapter *adapter, osvgpu_wddm_allocation *allocation);
static NTSTATUS osvgpu_wddm_free_gpu_backing(
    osvgpu_wddm_adapter *adapter, osvgpu_wddm_allocation *allocation);
static VOID osvgpu_wddm_release_allocation_backing(
    osvgpu_wddm_allocation *allocation);

/* Free one encoder buffer. Pages stay allocated when the host did not
 * confirm the unmap, because the GPU may still address them. */
static NTSTATUS osvgpu_wddm_nvenc_free_buffer(osvgpu_wddm_adapter *adapter, ULONG index)
{
    osvgpu_wddm_allocation *buffer = adapter->nvenc_buffers[index];
    NTSTATUS status;

    if (buffer == NULL)
        return STATUS_SUCCESS;
    status = osvgpu_wddm_free_gpu_backing(adapter, buffer);
    if (!NT_SUCCESS(status))
        return status;
    adapter->nvenc_buffers[index] = NULL;
    osvgpu_wddm_release_allocation_backing(buffer);
    ExFreePoolWithTag(buffer, OSVGPU_WDDM_ALLOCATION_TAG);
    return STATUS_SUCCESS;
}

static NTSTATUS osvgpu_wddm_nvenc_alloc_buffer(osvgpu_wddm_adapter *adapter,
    ULONG bytes, uint32_t *index_out, ULONGLONG *gpu_va)
{
    PHYSICAL_ADDRESS low = {0}, high, skip = {0};
    osvgpu_wddm_allocation *buffer;
    SIZE_T rounded = ((SIZE_T)bytes + PAGE_SIZE - 1) & ~((SIZE_T)PAGE_SIZE - 1);
    ULONG index;
    NTSTATUS status;

    if (bytes == 0 || bytes > OSVGPU_ESCAPE_NVENC_MAX_BUFFER_BYTES)
        return STATUS_INVALID_PARAMETER;
    for (index = 0; index < OSVGPU_ESCAPE_NVENC_BUFFERS; ++index)
        if (adapter->nvenc_buffers[index] == NULL)
            break;
    if (index == OSVGPU_ESCAPE_NVENC_BUFFERS)
        return STATUS_INSUFFICIENT_RESOURCES;
    buffer = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*buffer), OSVGPU_WDDM_ALLOCATION_TAG);
    if (buffer == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    RtlZeroMemory(buffer, sizeof(*buffer));
    high.QuadPart = MAXLONGLONG;
    buffer->backing_mdl = MmAllocatePagesForMdl(low, high, skip, rounded);
    buffer->owns_backing_pages = TRUE;
    if (buffer->backing_mdl == NULL || MmGetMdlByteCount(buffer->backing_mdl) < rounded) {
        osvgpu_wddm_release_allocation_backing(buffer);
        ExFreePoolWithTag(buffer, OSVGPU_WDDM_ALLOCATION_TAG);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    __try {
        buffer->backing_system_address = MmMapLockedPagesSpecifyCache(
            buffer->backing_mdl, KernelMode, MmCached, NULL, FALSE, NormalPagePriority);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        buffer->backing_system_address = NULL;
    }
    if (buffer->backing_system_address == NULL) {
        osvgpu_wddm_release_allocation_backing(buffer);
        ExFreePoolWithTag(buffer, OSVGPU_WDDM_ALLOCATION_TAG);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(buffer->backing_system_address, rounded);
    buffer->magic = OSVGPU_WDDM_ALLOCATION_MAGIC;
    buffer->page_count = (ULONG)(rounded / PAGE_SIZE);
    buffer->desc.allocation_bytes = rounded;
    status = osvgpu_wddm_allocate_gpu_backing(adapter, buffer);
    if (!NT_SUCCESS(status)) {
        /* Only release the pages when the host holds no mapping of them. */
        if (NT_SUCCESS(osvgpu_wddm_free_gpu_backing(adapter, buffer))) {
            osvgpu_wddm_release_allocation_backing(buffer);
            ExFreePoolWithTag(buffer, OSVGPU_WDDM_ALLOCATION_TAG);
        }
        return status;
    }
    adapter->nvenc_buffers[index] = buffer;
    *index_out = index;
    *gpu_va = buffer->gpu_virtual_address;
    return STATUS_SUCCESS;
}

/* Copy one method segment to the channel's push page and ring the doorbell.
 * The single push page is reused, so the previous segment must have drained. */
static NTSTATUS osvgpu_wddm_nvenc_submit(osvgpu_wddm_adapter *adapter,
    const uint32_t *dwords, ULONG count, uint32_t *gp_get_out)
{
    uint32_t gp[2];
    uint32_t next_put;
    ULONG gp_get = 0, gp_put, attempt;

    if (adapter->nvenc_stage != 10 || adapter->bar0 == NULL ||
        adapter->nvenc_userd_page == NULL || adapter->nvenc_gpfifo_page == NULL ||
        adapter->nvenc_push_page == NULL)
        return STATUS_DEVICE_NOT_READY;
    if (count == 0 || count > OSVGPU_ESCAPE_NVENC_MAX_SUBMIT_DWORDS)
        return STATUS_INVALID_PARAMETER;
    gp_put = *(volatile ULONG *)((PUCHAR)adapter->nvenc_userd_page + OSVGPU_USERD_GPPUT_OFF);
    for (attempt = 0; attempt < 300; ++attempt) {
        LARGE_INTEGER delay;
        gp_get = *(volatile ULONG *)((PUCHAR)adapter->nvenc_userd_page + OSVGPU_USERD_GPGET_OFF);
        if (gp_get == gp_put)
            break;
        delay.QuadPart = -10000LL;
        (void)KeDelayExecutionThread(KernelMode, FALSE, &delay);
    }
    if (gp_get != gp_put || osvgpu_gpfifo_ring_reserve(gp_put, gp_get,
            OSVGPU_CHANNEL_ENTRIES, 1, &next_put) != OSVGPU_OK)
        return STATUS_DEVICE_BUSY;
    if (osvgpu_encode_gpfifo_entry(adapter->nvenc_push_gpu_va, count, gp) != OSVGPU_OK)
        return STATUS_DATA_ERROR;
    RtlCopyMemory(adapter->nvenc_push_page, dwords, (SIZE_T)count * sizeof(uint32_t));
    RtlCopyMemory((PUCHAR)adapter->nvenc_gpfifo_page + (SIZE_T)gp_put * sizeof(gp),
                  gp, sizeof(gp));
    KeMemoryBarrier();
    *(volatile ULONG *)((PUCHAR)adapter->nvenc_userd_page + OSVGPU_USERD_GPPUT_OFF) = next_put;
    KeMemoryBarrier();
    WRITE_REGISTER_ULONG((PULONG)((PUCHAR)adapter->bar0 + OSVGPU_USERMODE_DOORBELL),
                         adapter->nvenc_work_token);
    *gp_get_out = *(volatile ULONG *)((PUCHAR)adapter->nvenc_userd_page + OSVGPU_USERD_GPGET_OFF);
    return STATUS_SUCCESS;
}

static NTSTATUS osvgpu_wddm_nvenc_escape(osvgpu_wddm_adapter *adapter,
    IN_CONST_PDXGKARG_ESCAPE escape)
{
    osvgpu_escape_nvenc *request = (osvgpu_escape_nvenc *)escape->pPrivateDriverData;
    const SIZE_T size = escape->PrivateDriverDataSize;
    PUCHAR data = (PUCHAR)(request + 1);
    osvgpu_wddm_allocation *buffer = NULL;
    NTSTATUS status = STATUS_INVALID_PARAMETER;
    ULONG index;

    if (size < sizeof(*request))
        return STATUS_INVALID_PARAMETER;
    if (adapter->rpc_poisoned)
        return STATUS_DEVICE_PROTOCOL_ERROR;
    ExAcquireFastMutex(&adapter->escape_mutex);
    if (request->operation == OSVGPU_ESCAPE_NVENC_WRITE ||
        request->operation == OSVGPU_ESCAPE_NVENC_READ) {
        if (request->buffer < OSVGPU_ESCAPE_NVENC_BUFFERS)
            buffer = adapter->nvenc_buffers[request->buffer];
        if (buffer == NULL || request->count == 0 ||
            request->count > OSVGPU_ESCAPE_NVENC_MAX_IO_BYTES ||
            size != sizeof(*request) + (SIZE_T)request->count ||
            request->offset > buffer->desc.allocation_bytes ||
            request->count > buffer->desc.allocation_bytes - request->offset)
            goto done;
    }
    switch (request->operation) {
    case OSVGPU_ESCAPE_NVENC_INFO:
        if (size != sizeof(*request))
            break;
        request->value = adapter->nvenc_stage == 10 && adapter->nvenc_probe_passed ?
            OSVGPU_NVC9B7_VIDEO_ENCODER : 0;
        request->count = adapter->nvenc_stage;
        request->offset = OSVGPU_ESCAPE_NVENC_BUFFERS;
        status = STATUS_SUCCESS;
        break;
    case OSVGPU_ESCAPE_NVENC_ALLOC:
        if (size != sizeof(*request))
            break;
        if (adapter->nvenc_stage != 10) {
            status = STATUS_DEVICE_NOT_READY;
            break;
        }
        status = osvgpu_wddm_nvenc_alloc_buffer(adapter, request->count,
            &request->buffer, &request->offset);
        break;
    case OSVGPU_ESCAPE_NVENC_WRITE:
        RtlCopyMemory((PUCHAR)buffer->backing_system_address + request->offset,
                      data, request->count);
        status = STATUS_SUCCESS;
        break;
    case OSVGPU_ESCAPE_NVENC_READ:
        RtlCopyMemory(data, (PUCHAR)buffer->backing_system_address + request->offset,
                      request->count);
        status = STATUS_SUCCESS;
        break;
    case OSVGPU_ESCAPE_NVENC_SUBMIT:
        if (request->count == 0 || request->count > OSVGPU_ESCAPE_NVENC_MAX_SUBMIT_DWORDS ||
            size != sizeof(*request) + (SIZE_T)request->count * sizeof(uint32_t))
            break;
        status = osvgpu_wddm_nvenc_submit(adapter, (const uint32_t *)data,
            request->count, &request->value);
        break;
    case OSVGPU_ESCAPE_NVENC_RESET:
        if (size != sizeof(*request))
            break;
        status = STATUS_SUCCESS;
        for (index = 0; index < OSVGPU_ESCAPE_NVENC_BUFFERS; ++index) {
            NTSTATUS freed = osvgpu_wddm_nvenc_free_buffer(adapter, index);
            if (!NT_SUCCESS(freed))
                status = freed;
        }
        break;
    default:
        break;
    }
done:
    request->status = (uint32_t)status;
    osvgpu_wddm_escape_unlock(adapter);
    osvgpu_wddm_record_qword(L"NvencEscapeLastTrace",
        ((ULONGLONG)request->operation << 32) | (ULONG)status);
    return status;
}

static NTSTATUS osvgpu_wddm_bind_compute_process(osvgpu_wddm_adapter *adapter,
    const DXGKARG_ESCAPE *escape, const osvgpu_escape_packet *packet)
{
    if (!OSVGPU_INTERNAL_PROCESS_COMPUTE || !OSVGPU_INTERNAL_SPIRV_COMPUTE)
        return STATUS_NOT_SUPPORTED;
    osvgpu_wddm_device *device = escape->hDevice;
    if (escape->PrivateDriverDataSize != sizeof(*packet) || packet->status ||
        packet->payload[0] || packet->payload[1] || packet->payload[2] || packet->payload[3] ||
        escape->hContext || !device || device->magic != OSVGPU_WDDM_DEVICE_MAGIC ||
        device->adapter != adapter || ExGetPreviousMode() != UserMode)
        return STATUS_INVALID_PARAMETER;

    /* Dxgkrnl resolves hDevice and invokes a native KMT escape in the
     * requesting thread. The packet contains no identity or device handle. */
    PEPROCESS caller = PsGetCurrentProcess();
    if (caller == PsInitialSystemProcess)
        return STATUS_ACCESS_DENIED;
    NTSTATUS status = STATUS_SUCCESS;
    ExAcquireFastMutex(&adapter->escape_mutex);
    if (InterlockedCompareExchange(&device->compute_binding,
            OSVGPU_COMPUTE_BINDING_SEALED, 0) != 0) {
        status = STATUS_INVALID_DEVICE_STATE;
        goto done;
    }
    if (!device->process) {
        osvgpu_wddm_process *process = NULL;
        for (PLIST_ENTRY entry = adapter->compute_processes.Flink;
                entry != &adapter->compute_processes; entry = entry->Flink) {
            osvgpu_wddm_process *candidate = CONTAINING_RECORD(entry,
                osvgpu_wddm_process, adapter_link);
            if (candidate->caller_process == caller) {
                process = candidate;
                InterlockedIncrement(&process->references);
                break;
            }
        }
        if (!process) {
            process = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*process), OSVGPU_WDDM_PROCESS_TAG);
            if (!process) {
                status = STATUS_INSUFFICIENT_RESOURCES;
                goto done;
            }
            ObReferenceObject(caller);
            process->magic = OSVGPU_WDDM_PROCESS_MAGIC;
            process->adapter = adapter;
            process->caller_process = caller;
            process->references = 1;
            InitializeListHead(&process->compute_aliases);
#if OSVGPU_INTERNAL_NVUMD_CONNECTIONS
            InitializeListHead(&process->nvumd_connections);
#endif
            InsertTailList(&adapter->compute_processes, &process->adapter_link);
        }
        device->process = process;
    }
    InterlockedExchange(&device->compute_binding, OSVGPU_COMPUTE_BINDING_BOUND);
done:
    osvgpu_wddm_escape_unlock(adapter);
    if (NT_SUCCESS(status))
        osvgpu_wddm_record_qword(L"ComputeProcessBindPidTrace", (ULONG_PTR)PsGetProcessId(caller));
    return status;
}

#if OSVGPU_INTERNAL_GPUMMU
/* OSVGPU_ESCAPE_BIND_PROCESS_COPY (card #264). The process is that of the
 * escape's context when it names one (the D3D12 queue's), else of its device.
 * A context or device of the paging process, which the mapping layer does not
 * follow, has no virtual channel. The escape binds the object on a channel a
 * virtual context has already made; it never makes the channel itself, so a
 * channel exists only by way of CreateContext and, in a build with card
 * #175's probe, only after its verdict (STATUS_DEVICE_NOT_READY otherwise).
 * Nothing here stops a context or the adapter: a refusal is the caller's
 * answer, and its contexts go on as before. */
static NTSTATUS osvgpu_wddm_bind_process_copy(osvgpu_wddm_adapter *adapter,
    const DXGKARG_ESCAPE *escape, osvgpu_escape_packet *packet)
{
    const osvgpu_wddm_context *context = escape->hContext;
    const osvgpu_wddm_device *device = escape->hDevice;
    if (context != NULL) {
        if (context->magic != OSVGPU_WDDM_CONTEXT_MAGIC ||
            (device != NULL && device != context->device))
            return STATUS_INVALID_PARAMETER;
        device = context->device;
    }
    if (escape->PrivateDriverDataSize != sizeof(*packet) || packet->status ||
        packet->payload[0] || packet->payload[1] || packet->payload[2] ||
        packet->payload[3] || device == NULL ||
        device->magic != OSVGPU_WDDM_DEVICE_MAGIC || device->adapter != adapter ||
        device->process == NULL)
        return STATUS_INVALID_PARAMETER;
    osvgpu_wddm_process *process = device->process;
    NTSTATUS status;

    ExAcquireFastMutex(&adapter->escape_mutex);
    if (!process->gpuva_listed)
        status = STATUS_NOT_SUPPORTED;
    else if (!NT_SUCCESS(process->gpuva.failure))
        status = process->gpuva.failure; /* a failed space takes nothing */
    else
        status = osvgpu_wddm_bind_virtual_copy(adapter,
            &process->virtual_channel);
    const ULONG stage = process->virtual_channel.stage;
    const ULONG copy_state = process->virtual_channel.copy_state;
    osvgpu_wddm_escape_unlock(adapter);

    osvgpu_wddm_record_qword(L"GpuVaVirtualCopyStatusTrace", (ULONG)status);
    osvgpu_wddm_record_qword(L"GpuVaVirtualCopyStateTrace",
        ((ULONGLONG)stage << 32) | copy_state);
    packet->status = (ULONG)status;
    packet->payload[0] = NT_SUCCESS(status) ? OSVGPU_TWOD_CLASS : 0;
    return status;
}
#endif

#if OSVGPU_INTERNAL_VA_REMAP_PROBE
#define OSVGPU_VA_PROBE_BYTES    0x10000u

static ULONG osvgpu_wddm_reserve_resource_handle(
    osvgpu_wddm_resource_handles *handles);
static VOID osvgpu_wddm_release_resource_handle(
    osvgpu_wddm_resource_handles *handles, ULONG suffix);

/* One RPC of the probe; keeps the host's function and result when refused. */
static NTSTATUS osvgpu_wddm_va_probe_rpc(osvgpu_wddm_adapter *adapter,
    int encoded, ULONG function, ULONG length, ULONG sequence,
    osvgpu_escape_va_remap *report)
{
    if (encoded != OSVGPU_OK)
        return STATUS_DATA_ERROR;
    KeMemoryBarrier();
    const NTSTATUS status = osvgpu_wddm_rpc_exchange(adapter, function, length,
                                                     sequence);
    if (status == STATUS_UNSUCCESSFUL && !report->host_result) {
        report->host_result = *(volatile ULONG *)((PUCHAR)adapter->message_page + 16);
        report->refused_function = function;
    }
    return status;
}

static NTSTATUS osvgpu_wddm_va_probe_map(osvgpu_wddm_adapter *adapter,
    ULONG virtual_handle, ULONG memory, ULONGLONG address,
    osvgpu_escape_va_remap *report)
{
    const osvgpu_map_dma map = {
        .h_client = 0xc1d00001u, .h_device = 0xc1d10001u,
        .h_dma = virtual_handle, .h_memory = memory,
        .length = PAGE_SIZE, .flags = OSVGPU_MAP_DMA_FLAGS,
        .dma_offset = address,
    };
    const ULONG sequence = osvgpu_wddm_next_rpc_sequence(adapter);
    const NTSTATUS status = osvgpu_wddm_va_probe_rpc(adapter,
        osvgpu_encode_map_dma_page(adapter->message_page, PAGE_SIZE, &map, sequence),
        OSVGPU_FN_MAP_MEMORY_DMA, OSVGPU_MAP_DMA_MESSAGE, sequence, report);
    if (!NT_SUCCESS(status))
        return status;
    report->mapped_va = *(volatile ULONGLONG *)((PUCHAR)adapter->message_page +
        OSVGPU_RPC_HEADER_BYTES + 0x28);
    return report->mapped_va == address ? STATUS_SUCCESS : STATUS_DEVICE_PROTOCOL_ERROR;
}

static NTSTATUS osvgpu_wddm_va_probe_unmap(osvgpu_wddm_adapter *adapter,
    ULONG virtual_handle, ULONG memory, ULONGLONG address,
    osvgpu_escape_va_remap *report)
{
    const struct osvgpu_unmap_dma unmap = {
        .h_client = 0xc1d00001u, .h_device = 0xc1d10001u,
        .h_dma = virtual_handle, .h_memory = memory,
        .dma_offset = address,
    };
    const ULONG sequence = osvgpu_wddm_next_rpc_sequence(adapter);
    return osvgpu_wddm_va_probe_rpc(adapter,
        osvgpu_encode_unmap_dma(adapter->message_page, PAGE_SIZE, &unmap, sequence),
        OSVGPU_FN_UNMAP_MEMORY_DMA, OSVGPU_UNMAP_DMA_MESSAGE, sequence, report);
}

/* Copy one page from `address` and require it to equal `expected`. */
static NTSTATUS osvgpu_wddm_va_probe_read(osvgpu_wddm_adapter *adapter,
    ULONGLONG address, const VOID *expected, PVOID output, uint32_t *word)
{
    if (InterlockedCompareExchange(&adapter->ce_busy, 1, 0) != 0)
        return STATUS_DEVICE_BUSY;
    RtlZeroMemory(output, PAGE_SIZE);
    const NTSTATUS status = osvgpu_wddm_run_copy_locked(adapter, address,
        expected, output, PAGE_SIZE);
    *word = ((volatile ULONG *)adapter->destination_page)[1];
    InterlockedExchange(&adapter->ce_busy, 0);
    return status;
}

/* Runs under escape_mutex. Every address the GPU reads is mapped at the time. */
static NTSTATUS osvgpu_wddm_va_probe_locked(osvgpu_wddm_adapter *adapter,
    osvgpu_escape_va_remap *report)
{
    ULONG ids[2] = {0, 0}, handles[2] = {0, 0}, virtual_handle = 0;
    PVOID pages[2] = {NULL, NULL}, output = NULL;
    ULONG registered = 0, mapped = 0, i, w;
    BOOLEAN reserved = FALSE, keep_pages = FALSE;
    const ULONGLONG at = report->gpu_va + OSVGPU_VA_PROBE_MAP_OFFSET;
    NTSTATUS status = STATUS_SUCCESS, cleanup;
    ULONG sequence;

    output = osvgpu_wddm_alloc_page();
    for (i = 0; i < 2; ++i)
        pages[i] = osvgpu_wddm_alloc_page();
    if (!output || !pages[0] || !pages[1]) {
        status = STATUS_INSUFFICIENT_RESOURCES;
        goto done;
    }
    /* Handles come from the resource allocator, like every allocation's. */
    for (i = 0; i < 2; ++i) {
        ids[i] = osvgpu_wddm_reserve_resource_handle(&adapter->resource_handles);
        if (!ids[i]) {
            status = STATUS_INSUFFICIENT_RESOURCES;
            goto done;
        }
        handles[i] = 0xc1d30000u | ids[i];
    }
    virtual_handle = 0xc1d90000u | ids[0];
    for (w = 0; w < PAGE_SIZE / sizeof(ULONG); ++w) {
        ((ULONG *)pages[0])[w] = 0xa11a0000u | w;
        ((ULONG *)pages[1])[w] = 0xb22b0000u | w;
    }
    for (i = 0; i < 2; ++i) {
        const osvgpu_alloc_memory memory = {
            .h_client = 0xc1d00001u, .h_device = 0xc1d10001u,
            .h_memory = handles[i], .h_class = OSVGPU_NV01_MEMORY_SYSTEM,
            .length = OSVGPU_PAGE_BYTES, .page_count = 1,
            .page_pfn = (uint64_t)MmGetPhysicalAddress(pages[i]).QuadPart >> PAGE_SHIFT,
        };
        sequence = osvgpu_wddm_next_rpc_sequence(adapter);
        status = osvgpu_wddm_va_probe_rpc(adapter,
            osvgpu_encode_alloc_memory(adapter->message_page, PAGE_SIZE, &memory, sequence),
            OSVGPU_FN_ALLOC_MEMORY, OSVGPU_ALLOC_MEMORY_MESSAGE, sequence, report);
        if (!NT_SUCCESS(status))
            goto done;
        ++registered;
    }
    report->stages |= OSVGPU_VA_PROBE_MEMORY;

    {
        const osvgpu_alloc_virtmem memory = {
            .h_client = 0xc1d00001u, .h_device = 0xc1d10001u,
            .h_vaspace = OSVGPU_VAS_H_OBJECT, .h_memory = virtual_handle,
            .flags = OSVGPU_VIRT_FLAGS | OSVGPU_VIRT_FIXED_ADDRESS,
            .attr = OSVGPU_VIRT_ATTR, .size = OSVGPU_VA_PROBE_BYTES,
        };
        sequence = osvgpu_wddm_next_rpc_sequence(adapter);
        status = osvgpu_wddm_va_probe_rpc(adapter,
            osvgpu_encode_alloc_virtmem_fixed(adapter->message_page, PAGE_SIZE,
                &memory, report->gpu_va, sequence),
            OSVGPU_FN_ALLOC_VIRTMEM, OSVGPU_VIRTMEM_MESSAGE, sequence, report);
        if (!NT_SUCCESS(status))
            goto done;
        reserved = TRUE;
        report->reserved_va = *(volatile ULONGLONG *)((PUCHAR)adapter->message_page +
            OSVGPU_RPC_HEADER_BYTES + 0x40);
        if (report->reserved_va != report->gpu_va) {
            status = STATUS_CONFLICTING_ADDRESSES;
            goto done;
        }
        report->stages |= OSVGPU_VA_PROBE_RESERVED;
    }

#define OSVGPU_VA_PROBE_STEP(call, bit) do { \
        status = (call); \
        if (!NT_SUCCESS(status)) goto done; \
        report->stages |= (bit); \
    } while (0)
    OSVGPU_VA_PROBE_STEP(osvgpu_wddm_va_probe_map(adapter, virtual_handle, handles[0], at, report),
        OSVGPU_VA_PROBE_MAP_A);
    mapped = handles[0];
    OSVGPU_VA_PROBE_STEP(osvgpu_wddm_va_probe_read(adapter, at, pages[0], output,
        &report->read_word[0]), OSVGPU_VA_PROBE_READ_A);
    OSVGPU_VA_PROBE_STEP(osvgpu_wddm_va_probe_unmap(adapter, virtual_handle, handles[0], at, report),
        OSVGPU_VA_PROBE_UNMAP_A);
    mapped = 0;
    OSVGPU_VA_PROBE_STEP(osvgpu_wddm_va_probe_map(adapter, virtual_handle, handles[1], at, report),
        OSVGPU_VA_PROBE_MAP_B);
    mapped = handles[1];
    OSVGPU_VA_PROBE_STEP(osvgpu_wddm_va_probe_read(adapter, at, pages[1], output,
        &report->read_word[1]), OSVGPU_VA_PROBE_READ_B);
    OSVGPU_VA_PROBE_STEP(osvgpu_wddm_va_probe_unmap(adapter, virtual_handle, handles[1], at, report),
        OSVGPU_VA_PROBE_UNMAP_B);
    mapped = 0;
    status = osvgpu_wddm_va_probe_map(adapter, virtual_handle, handles[0], at, report);
    if (!NT_SUCCESS(status))
        goto done;
    mapped = handles[0];
    OSVGPU_VA_PROBE_STEP(osvgpu_wddm_va_probe_read(adapter, at, pages[0], output,
        &report->read_word[2]), OSVGPU_VA_PROBE_READ_A2);
#undef OSVGPU_VA_PROBE_STEP

done:
    /* Release in reverse order. An unacknowledged release keeps the pages:
     * the host may still hold them. */
    cleanup = STATUS_SUCCESS;
    if (mapped)
        cleanup = osvgpu_wddm_va_probe_unmap(adapter, virtual_handle, mapped, at, report);
    if (NT_SUCCESS(cleanup) && reserved)
        cleanup = osvgpu_wddm_free_rm_object(adapter, 0xc1d10001u, virtual_handle);
    for (i = 0; NT_SUCCESS(cleanup) && i < registered; ++i)
        cleanup = osvgpu_wddm_free_rm_object(adapter, 0xc1d10001u, handles[i]);
    if (!NT_SUCCESS(cleanup))
        keep_pages = TRUE;
    else if (NT_SUCCESS(status))
        report->stages |= OSVGPU_VA_PROBE_RELEASED;
    /* Like the pages, a handle goes back only once the host holds nothing. */
    if (!keep_pages)
        for (i = 0; i < 2; ++i) {
            if (pages[i]) MmFreeContiguousMemory(pages[i]);
            if (ids[i]) osvgpu_wddm_release_resource_handle(&adapter->resource_handles, ids[i]);
        }
    if (output) MmFreeContiguousMemory(output);
    return NT_SUCCESS(status) ? cleanup : status;
}

static NTSTATUS osvgpu_wddm_va_remap_probe(osvgpu_wddm_adapter *adapter,
    IN_CONST_PDXGKARG_ESCAPE escape)
{
    osvgpu_escape_va_remap *report = (osvgpu_escape_va_remap *)escape->pPrivateDriverData;

    if (escape->PrivateDriverDataSize != sizeof(*report) ||
        (report->gpu_va & (OSVGPU_VA_PROBE_BYTES - 1u)) ||
        report->gpu_va < 0x200000000ull || report->gpu_va >= (1ull << 48))
        return STATUS_INVALID_PARAMETER;
    if (adapter->rpc_poisoned || !adapter->message_page || adapter->ce_stage != 10)
        return STATUS_DEVICE_NOT_READY;
    report->reserved_va = report->mapped_va = 0;
    report->stages = report->host_result = report->refused_function = 0;
    report->read_word[0] = report->read_word[1] = report->read_word[2] = 0;
    ExAcquireFastMutex(&adapter->escape_mutex);
    const NTSTATUS status = osvgpu_wddm_va_probe_locked(adapter, report);
    osvgpu_wddm_escape_unlock(adapter);
    report->status = (ULONG)status;
    return STATUS_SUCCESS;
}
#endif

#if OSVGPU_INTERNAL_SCREEN_CAPTURE && OSVGPU_INTERNAL_CAPTURE_SETUP_PROBE
/* HardwareAccess dispatch supplies a synchronous DXGK adapter/device binding.
 * The outer rundown additionally covers validation and receipt copy-out. */
static NTSTATUS osvgpu_wddm_capture_setup_escape(osvgpu_wddm_adapter *adapter,
    const DXGKARG_ESCAPE *escape)
{
    if (!adapter || !escape || !escape->pPrivateDriverData ||
        escape->PrivateDriverDataSize != sizeof(osvgpu_escape_capture_setup) ||
        escape->Flags.Value != 1 || escape->hContext || !escape->hDevice)
        return STATUS_INVALID_PARAMETER;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL || ExGetPreviousMode() != UserMode ||
        !SeSinglePrivilegeCheck(RtlConvertLongToLuid(SE_TCB_PRIVILEGE), UserMode))
        return STATUS_ACCESS_DENIED;

    osvgpu_escape_capture_setup packet;
    RtlCopyMemory(&packet, escape->pPrivateDriverData, sizeof(packet));
    if (packet.magic != OSVGPU_ESCAPE_MAGIC || packet.version != OSVGPU_ESCAPE_VERSION ||
        packet.operation != OSVGPU_ESCAPE_CAPTURE_SETUP_PROBE ||
        packet.abi != OSVGPU_CAPTURE_PROBE_ABI || !packet.expected_start ||
        packet.expected_pid != (ULONG_PTR)PsGetCurrentProcessId())
        return STATUS_INVALID_PARAMETER;

    KeEnterCriticalRegion();
    if (!ExAcquireRundownProtection(&adapter->capture_rundown)) {
        KeLeaveCriticalRegion();
        return STATUS_DEVICE_NOT_READY;
    }
    const osvgpu_wddm_device *device = escape->hDevice;
    NTSTATUS status = STATUS_INVALID_PARAMETER;
    if (device->magic != OSVGPU_WDDM_DEVICE_MAGIC || device->adapter != adapter ||
        !adapter->source_identity_chars ||
        RtlCompareMemory(packet.instance, adapter->source_identity_instance,
            sizeof(packet.instance)) != sizeof(packet.instance))
        goto done;

    osvgpu_capture_probe_result result = {0};
    status = osvgpu_wddm_probe_capture_channel(adapter, (LONG64)packet.expected_start, &result);
    /* Copy only sanitized, fixed-size setup receipts. No frame or address
     * payload and no caller pointer ever reaches the probe. */
    RtlZeroMemory(&packet.completed, sizeof(packet) -
        FIELD_OFFSET(osvgpu_escape_capture_setup, completed));
    packet.completed = 1;
    packet.final_status = status;
    packet.setup_status = result.setup_status;
    packet.setup_stage = result.setup_stage;
    packet.transport_poisoned = result.transport_poisoned;
    packet.rpc_count = result.rpc_count;
    for (ULONG i = 0; i < result.rpc_count; ++i) {
        packet.rpc[i].function = result.rpc[i].function;
        packet.rpc[i].sequence = result.rpc[i].sequence;
        packet.rpc[i].failure_step = result.rpc[i].failure_step;
        packet.rpc[i].sampled = result.rpc[i].sampled;
        RtlCopyMemory(packet.rpc[i].header, result.rpc[i].header, sizeof(packet.rpc[i].header));
    }
    RtlCopyMemory(escape->pPrivateDriverData, &packet, sizeof(packet));
    status = STATUS_SUCCESS; /* Keep terminal helper failure in the receipt. */

done:
    ExReleaseRundownProtection(&adapter->capture_rundown);
    KeLeaveCriticalRegion();
    return status;
}
#endif

static volatile LONG64 osvgpu_wddm_nvumd_unknown_escapes;

#if OSVGPU_INTERNAL_GPUMMU
/* Escape 0x01000113: the window nvcuda64 builds its own UVA heap over (it
 * hands out addresses there itself, CPU address = GPU address). Its fixed
 * reservations (0x5000000 .. 0x2_02800000) sit far below, so the top half of
 * what the GPUVA layer maps is reserved for the heap; the miniport places no
 * GPU addresses of its own, and VidMm tracks the heap's reservations. */
#define OSVGPU_NVUMD_UVA_BASE (OSVGPU_GPUVA_LIMIT / 2)
#define OSVGPU_NVUMD_UVA_LIMIT OSVGPU_GPUVA_LIMIT
_Static_assert(OSVGPU_NVUMD_UVA_BASE < OSVGPU_NVUMD_UVA_LIMIT &&
               OSVGPU_NVUMD_UVA_BASE % 0x10000ull == 0 &&
               OSVGPU_NVUMD_UVA_LIMIT % 0x10000ull == 0,
               "NVIDIA UVA heap window: ordered, 64 KiB aligned");
#endif

#if OSVGPU_INTERNAL_GPUMMU && (OSVGPU_NVESC_PROVISIONAL_605 || OSVGPU_INTERNAL_NVUMD_SUBMIT)
static BOOLEAN osvgpu_wddm_nvumd_live_context(const osvgpu_wddm_adapter *adapter,
                                              const DXGKARG_ESCAPE *escape)
{
    const osvgpu_wddm_context *context = escape->hContext;
    if (context == NULL ||
        context->magic != OSVGPU_WDDM_CONTEXT_MAGIC ||
        context->device == NULL ||
        context->device->magic != OSVGPU_WDDM_DEVICE_MAGIC ||
        context->device->adapter != adapter ||
        (escape->hDevice != NULL && escape->hDevice != context->device) ||
        context->virtual_process == NULL)
        return FALSE;
#if OSVGPU_INTERNAL_VIRTUAL_FAULTS
    /* A context a reset has lost (card #604) is not live. */
    if (context->virtual_generation !=
        (ULONG)InterlockedCompareExchange(
            (volatile LONG *)&context->virtual_process->virtual_generation, 0, 0))
        return FALSE;
#endif
    return TRUE;
}
#endif

#if OSVGPU_INTERNAL_GPUMMU && OSVGPU_NVESC_PROVISIONAL_605
/* Card #605, PROVISIONAL and behaviour-derived; the meaning is unknown
 * (nvumd_escape.h). Accepted only from a live virtual context of the
 * caller's device; the buffer goes back as received. */
static BOOLEAN osvgpu_wddm_nvumd_provisional(osvgpu_wddm_adapter *adapter,
                                             const DXGKARG_ESCAPE *escape)
{
    const UCHAR *packet = escape->pPrivateDriverData;
    const uint32_t id = osvgpu_nvesc_provisional(packet,
                                                 escape->PrivateDriverDataSize);
    ULONG slot;

    if (!id || !osvgpu_wddm_nvumd_live_context(adapter, escape))
        return FALSE;
    slot = id == OSVGPU_NVESC_PROVISIONAL_0200001E ? 0u :
           id == OSVGPU_NVESC_PROVISIONAL_01000021 ? 1u : 2u;
    if (InterlockedIncrement(&adapter->nvumd_provisional_count[slot]) == 1) {
        adapter->nvumd_provisional_first[slot][0] = osvgpu_nvesc_get32(packet, 0x1c);
        adapter->nvumd_provisional_first[slot][1] = osvgpu_nvesc_get32(packet, 0x30);
        /* 0x01000140 is 0x36 bytes: it has no +0x34 word. */
        adapter->nvumd_provisional_first[slot][2] = slot == 2u ? 0u :
            osvgpu_nvesc_get32(packet, 0x34);
    }
    return TRUE;
}
#endif

static NTSTATUS osvgpu_wddm_nvumd_escape(const osvgpu_wddm_adapter *adapter,
                                         UCHAR *packet, ULONG bytes)
{
#if OSVGPU_INTERNAL_GPUMMU
    const ULONGLONG floor = OSVGPU_NVUMD_UVA_BASE;
    const ULONGLONG limit = OSVGPU_NVUMD_UVA_LIMIT;
#else
    const ULONGLONG floor = 0;
    const ULONGLONG limit = 0;
#endif
    const osvgpu_nvesc_result result = osvgpu_nvesc_reply(packet, bytes,
        floor, limit,
        adapter->nvumd_geometry_valid ? &adapter->nvumd_geometry : NULL);

    if (result == OSVGPU_NVESC_REPLIED)
        return STATUS_SUCCESS;
    if (result == OSVGPU_NVESC_PRIVATE_NOT_SUPPORTED)
        return STATUS_NOT_SUPPORTED;
    if (result == OSVGPU_NVESC_UNSUPPORTED) {
        const ULONGLONG count = (ULONGLONG)InterlockedIncrement64(
            &osvgpu_wddm_nvumd_unknown_escapes);
        osvgpu_wddm_record_qword(L"NvUmdUnknownEscapeCountTrace", count);
        /* Card #607, trace only: the last refused RM control, command << 32
         * | parameter size, and the handles at +0x30 << 32 | +0x34.
         * osvgpu_nvesc_rm_reply checked the header and the 0x44 bytes. */
        if (osvgpu_nvesc_get32(packet, OSVGPU_NVESC_ID_OFFSET) == OSVGPU_NVESC_RM_CONTROL) {
            osvgpu_wddm_record_qword(L"NvUmdRefusedRmControlTrace",
                (ULONGLONG)osvgpu_nvesc_get32(packet, OSVGPU_NVESC_RM_CMD_OFFSET) << 32 |
                osvgpu_nvesc_get32(packet, OSVGPU_NVESC_RM_SIZE_OFFSET));
            osvgpu_wddm_record_qword(L"NvUmdRefusedRmObjectTrace",
                (ULONGLONG)osvgpu_nvesc_get32(packet, OSVGPU_NVESC_RM_CLIENT_OFFSET) << 32 |
                osvgpu_nvesc_get32(packet, OSVGPU_NVESC_RM_OBJECT_OFFSET));
        }
    }
    return STATUS_INVALID_PARAMETER;
}

#if OSVGPU_DIAGNOSTIC_NVESC_DISCOVER
#if !(OSVGPU_INTERNAL_GPUMMU && OSVGPU_INTERNAL_NVUMD_SUBMIT)
#error "OSVGPU_DIAGNOSTIC_NVESC_DISCOVER needs OSVGPU_INTERNAL_GPUMMU and OSVGPU_INTERNAL_NVUMD_SUBMIT"
#endif
/* Card #607 discovery build (nvumd_escape.h): the RM controls answered
 * without an entry and the other NVDA escapes refused, as registry traces. */
static osvgpu_nvesc_discovered_log osvgpu_wddm_nvumd_discovered;
static osvgpu_nvesc_refused_log osvgpu_wddm_nvumd_refused;
static volatile LONG osvgpu_wddm_nvumd_discover_busy;

static void osvgpu_wddm_nvumd_discover_log(const UCHAR *packet, ULONG bytes,
                                           BOOLEAN answered, NTSTATUS status,
                                           ULONG flags)
{
    union {
        osvgpu_nvesc_discovered_log discovered;
        osvgpu_nvesc_refused_log refused;
    } copy;

    /* Escapes run at PASSIVE_LEVEL; the holder only updates memory. The
     * registry write happens after the release, with no lock held. */
    while (InterlockedCompareExchange(&osvgpu_wddm_nvumd_discover_busy, 1, 0) != 0) {
    }
    if (answered) {
        osvgpu_nvesc_log_discovered(&osvgpu_wddm_nvumd_discovered, packet, bytes);
        copy.discovered = osvgpu_wddm_nvumd_discovered;
    } else {
        osvgpu_nvesc_log_refused(&osvgpu_wddm_nvumd_refused,
                                 osvgpu_nvesc_get32(packet, OSVGPU_NVESC_ID_OFFSET), bytes,
                                 (ULONG)status, flags);
        copy.refused = osvgpu_wddm_nvumd_refused;
    }
    InterlockedExchange(&osvgpu_wddm_nvumd_discover_busy, 0);
    if (answered)
        osvgpu_wddm_record_binary(L"NvUmdDiscoveredRmControlsTrace", &copy.discovered,
                                  sizeof(copy.discovered));
    else
        osvgpu_wddm_record_binary(L"NvUmdRefusedEscapesTrace", &copy.refused,
                                  sizeof(copy.refused));
}

#if OSVGPU_NVESC_DISCOVER_609
/* Card #609: one copy between the caller's user buffer and a kernel buffer.
 * The probe raises for a range not wholly in user space; a fault in the
 * probe or in the copy ends here, with nothing acted on. */
static NTSTATUS osvgpu_wddm_nvumd_user_copy(VOID *to, const VOID *from,
                                            SIZE_T bytes, BOOLEAN to_user)
{
    NTSTATUS status = STATUS_SUCCESS;

    if (to_user) {
        PMDL mdl = IoAllocateMdl(to, (ULONG)bytes, FALSE, FALSE, NULL);
        BOOLEAN locked = FALSE;
        if (mdl == NULL)
            return STATUS_INSUFFICIENT_RESOURCES;
        __try {
            /* Pin the entire writable range before modifying its first byte. */
            MmProbeAndLockPages(mdl, UserMode, IoWriteAccess);
            locked = TRUE;
            VOID *mapped = MmGetSystemAddressForMdlSafe(mdl, NormalPagePriority | MdlMappingNoExecute);
            if (mapped != NULL)
                RtlCopyMemory(mapped, from, bytes);
            else
                status = STATUS_INSUFFICIENT_RESOURCES;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            status = STATUS_INVALID_USER_BUFFER;
        }
        if (locked)
            MmUnlockPages(mdl);
        IoFreeMdl(mdl);
    } else {
        __try {
            ProbeForRead((volatile VOID *)(ULONG_PTR)from, bytes, 1);
            RtlCopyMemory(to, from, bytes);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            status = STATUS_INVALID_USER_BUFFER;
        }
    }
    return status;
}

/* Card #609: RM control 0x05000024 with a parameter pointer
 * (NVOS54_PARAMETERS, nvumd_escape.h). Admitted only from user mode at
 * PASSIVE_LEVEL with the caller's own device (a context, if given, a live
 * virtual one of it): D3DKMTEscape runs this in the calling thread, so the
 * pointer is resolved in the caller's address space and only there. The
 * escape buffer is captured once; the pointer and size come from that
 * capture; the parameters are copied in once, answered on the kernel copy by
 * the inline form's handlers (or the discovery answer), and copied out once.
 * RM status goes to +0x4C. */
static NTSTATUS osvgpu_wddm_nvumd_rm_control_ptr(osvgpu_wddm_adapter *adapter,
                                                 const DXGKARG_ESCAPE *escape)
{
    const osvgpu_wddm_device *device = escape->hDevice;
    UCHAR captured[OSVGPU_NVESC_RM_PTR_BYTES];
    UCHAR *inline_packet;
    osvgpu_nvesc_rm_ptr rm;
    osvgpu_nvesc_result result = OSVGPU_NVESC_UNSUPPORTED;
    BOOLEAN discovered = FALSE;
    ULONG inline_bytes;
    NTSTATUS status;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || ExGetPreviousMode() != UserMode ||
        escape->PrivateDriverDataSize != sizeof(captured) ||
        device == NULL || device->magic != OSVGPU_WDDM_DEVICE_MAGIC ||
        device->adapter != adapter ||
        (escape->hContext != NULL && !osvgpu_wddm_nvumd_live_context(adapter, escape)))
        return STATUS_INVALID_PARAMETER;
    RtlCopyMemory(captured, escape->pPrivateDriverData, sizeof(captured));
    if (!osvgpu_nvesc_rm_ptr_decode(captured, sizeof(captured),
                                    (ULONGLONG)(ULONG_PTR)MM_HIGHEST_USER_ADDRESS, &rm))
        return STATUS_INVALID_PARAMETER;
    inline_bytes = OSVGPU_NVESC_RM_PARAMS_OFFSET + rm.params_bytes;
    inline_packet = ExAllocatePool2(POOL_FLAG_PAGED, inline_bytes, OSVGPU_WDDM_TAG);
    if (inline_packet == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    osvgpu_nvesc_rm_ptr_inline(captured, &rm, inline_packet);
    if (rm.params_bytes != 0) {
        status = osvgpu_wddm_nvumd_user_copy(inline_packet + OSVGPU_NVESC_RM_PARAMS_OFFSET,
                                             (const VOID *)(ULONG_PTR)rm.params,
                                             rm.params_bytes, FALSE);
        if (!NT_SUCCESS(status))
            goto done;
    }
#if OSVGPU_NVESC_CUDA_LIMIT_607
    if (osvgpu_nvesc_answer_cuda_limit(inline_packet, inline_bytes))
        result = OSVGPU_NVESC_REPLIED;
#endif
    if (result != OSVGPU_NVESC_REPLIED)
        result = osvgpu_nvesc_rm_reply(inline_packet, inline_bytes,
            adapter->nvumd_geometry_valid ? &adapter->nvumd_geometry : NULL);
    if (result == OSVGPU_NVESC_UNSUPPORTED &&
        osvgpu_nvesc_discoverable(inline_packet, inline_bytes)) {
        osvgpu_nvesc_put32(inline_packet, OSVGPU_NVESC_RM_STATUS_OFFSET, 0);
        discovered = TRUE;
        result = OSVGPU_NVESC_REPLIED;
    }
    if (result != OSVGPU_NVESC_REPLIED) {
        status = STATUS_INVALID_PARAMETER;
        goto done;
    }
    if (rm.params_bytes != 0) {
        status = osvgpu_wddm_nvumd_user_copy((VOID *)(ULONG_PTR)rm.params,
                                             inline_packet + OSVGPU_NVESC_RM_PARAMS_OFFSET,
                                             rm.params_bytes, TRUE);
        if (!NT_SUCCESS(status))
            goto done;
    }
    osvgpu_nvesc_put32(escape->pPrivateDriverData, OSVGPU_NVESC_RM_PTR_STATUS_OFFSET,
                       osvgpu_nvesc_get32(inline_packet, OSVGPU_NVESC_RM_STATUS_OFFSET));
    if (discovered)
        osvgpu_wddm_nvumd_discover_log(inline_packet, inline_bytes, TRUE, STATUS_SUCCESS, 0);
    {
        /* Trace only: answers so far << 32 | the RM status; command << 32 |
         * parameter size of the last one. */
        static volatile LONG64 answered;
        const ULONGLONG count = (ULONGLONG)InterlockedIncrement64(&answered);
        osvgpu_wddm_record_qword(L"NvUmdRmControlPtrTrace",
            count << 32 | osvgpu_nvesc_get32(inline_packet, OSVGPU_NVESC_RM_STATUS_OFFSET));
        osvgpu_wddm_record_qword(L"NvUmdRmControlPtrCmdTrace",
            (ULONGLONG)rm.command << 32 | rm.params_bytes);
    }
    status = STATUS_SUCCESS;
done:
    ExFreePoolWithTag(inline_packet, OSVGPU_WDDM_TAG);
    return status;
}
#endif
#endif

#if OSVGPU_INTERNAL_NV_MGMT_ESCAPES
/* The client is only used for management. Keep it separate from the
 * adapter's rendering client and release it with the owning WDDM process. */
static NTSTATUS osvgpu_wddm_free_nvml_client(osvgpu_wddm_process *process)
{
    osvgpu_wddm_adapter *adapter = process->adapter;
    if (adapter->rpc_poisoned || !adapter->message_page
#if OSVGPU_INTERNAL_SAME_BOOT_ADOPT
        || adapter->rpc_closing
#endif
        )
        return STATUS_DEVICE_NOT_READY;

    ULONG sequence = osvgpu_wddm_next_rpc_sequence(adapter);
    if (osvgpu_encode_free_client(adapter->message_page, PAGE_SIZE,
            process->nvml_client, 0, sequence) != OSVGPU_OK)
        return STATUS_DATA_ERROR;
    KeMemoryBarrier();
    return osvgpu_wddm_rpc_exchange(adapter, OSVGPU_FN_FREE, OSVGPU_FREE_MESSAGE, sequence);
}

static NTSTATUS osvgpu_wddm_nvml_alloc_client(osvgpu_wddm_adapter *adapter,
    const DXGKARG_ESCAPE *escape)
{
    const osvgpu_wddm_device *device = escape->hDevice;
    osvgpu_wddm_process *process = NULL;
    if (escape->Flags.Value || escape->hContext ||
        KeGetCurrentIrql() != PASSIVE_LEVEL || ExGetPreviousMode() != UserMode)
        return STATUS_INVALID_PARAMETER;

    NTSTATUS status = STATUS_INVALID_PARAMETER;
    ExAcquireFastMutex(&adapter->escape_mutex);
    if (device && device->magic == OSVGPU_WDDM_DEVICE_MAGIC && device->adapter == adapter)
        process = device->process;
#if OSVGPU_INTERNAL_GPUMMU && OSVGPU_INTERNAL_NVUMD_SUBMIT_GUARD
    if (!device) {
        /* Adapter-only escapes can still use a live device that was opened
         * by this caller. The escape mutex protects the process lifetime. */
        const PEPROCESS caller = PsGetCurrentProcess();
        KIRQL irql;
        KeAcquireSpinLock(&adapter->graphics_submit_lock, &irql);
        for (const osvgpu_wddm_device *d = adapter->nvumd_devices; caller && d; d = d->guard_next) {
            if (d->guard_caller == caller && d->process) {
                if (process && process != d->process) {
                    process = NULL;
                    break;
                }
                process = d->process;
            }
        }
        KeReleaseSpinLock(&adapter->graphics_submit_lock, irql);
    }
#endif
    if (!process)
        goto done;

    status = STATUS_DEVICE_NOT_READY;
    if (adapter->object_stage != 4 || adapter->rpc_poisoned || !adapter->message_page
#if OSVGPU_INTERNAL_SAME_BOOT_ADOPT
        || adapter->rpc_closing
#endif
        )
        goto done;

    if (!process->nvml_client) {
        const ULONG64 id = InterlockedIncrement64(&osvgpu_wddm_nvml_client_sequence);
        if (id > 0xffffu) {
            status = STATUS_INSUFFICIENT_RESOURCES;
            goto done;
        }
        const osvgpu_alloc_root root = {
            .h_client = OSVGPU_NVML_CLIENT_BASE | (ULONG)id,
            .process_id = (ULONG)(ULONG_PTR)PsGetCurrentProcessId(),
            .process_name = "nvml",
        };
        status = osvgpu_wddm_alloc_root_client(adapter, &root,
            osvgpu_wddm_next_rpc_sequence(adapter));
        if (!NT_SUCCESS(status)) {
            if (status == STATUS_UNSUCCESSFUL && !adapter->rpc_poisoned) {
                osvgpu_nvesc_put32(escape->pPrivateDriverData,
                    OSVGPU_NVESC_ALLOC_STATUS_OFFSET, osvgpu_wddm_rm_result(adapter, status));
                status = STATUS_SUCCESS;
            }
            goto done;
        }
        process->nvml_client = root.h_client;
    }
    osvgpu_nvesc_root_alloc_reply(escape->pPrivateDriverData, process->nvml_client);
    status = STATUS_SUCCESS;
done:
    osvgpu_wddm_escape_unlock(adapter);
    return status;
}
#endif

/* Every NVDA packet: a PROVISIONAL one from a live virtual context (card
 * #605), else the replies above. */
static NTSTATUS osvgpu_wddm_nvumd_escape_from(osvgpu_wddm_adapter *adapter,
                                              const DXGKARG_ESCAPE *escape)
{
#if OSVGPU_INTERNAL_NV_MGMT_ESCAPES
    if (osvgpu_nvesc_root_alloc_matches(escape->pPrivateDriverData, escape->PrivateDriverDataSize))
        return osvgpu_wddm_nvml_alloc_client(adapter, escape);
#endif
#if OSVGPU_INTERNAL_GPUMMU && OSVGPU_INTERNAL_NVUMD_SUBMIT
#if OSVGPU_INTERNAL_MEDIA_RM_TRACE
    const UCHAR *packet = escape->pPrivateDriverData;
    const ULONG cls = osvgpu_nvesc_media_alloc_class(packet, escape->PrivateDriverDataSize);
    if (cls) {
        const BOOLEAN channel = cls == 0xa06c || cls == 0xc56f;
        struct {
            ULONG version, pid, cls, client, parent, object, param_bytes;
            ULONG size, prohibit_multiple_instances, instance;
        } record = {0};
        record.version = 1;
        record.pid = (ULONG)(ULONG_PTR)PsGetCurrentProcessId();
        record.cls = cls;
        record.client = osvgpu_nvesc_get32(packet, 0x30);
        record.parent = osvgpu_nvesc_get32(packet, 0x34);
        record.object = osvgpu_nvesc_get32(packet, 0x38);
        record.param_bytes = osvgpu_nvesc_get32(packet, OSVGPU_NVESC_ALLOC_SIZE_OFFSET);
        if (!channel && record.param_bytes == (cls == 0xc9fa ? 8u : 12u)) {
            record.size = osvgpu_nvesc_get32(packet, 0x48);
            record.prohibit_multiple_instances = osvgpu_nvesc_get32(packet, 0x4c);
            if (cls != 0xc9fa)
                record.instance = osvgpu_nvesc_get32(packet, 0x50);
        }
        osvgpu_wddm_record_binary(channel ? L"NvUmdMediaChannelAllocTrace" :
            L"NvUmdMediaEngineAllocTrace", &record, sizeof(record));
    }
#endif
    if (escape->PrivateDriverDataSize == OSVGPU_NVESC_DEBUGGER_BYTES &&
        osvgpu_wddm_nvumd_live_context(adapter, escape) &&
        osvgpu_nvesc_refuse_debugger(escape->pPrivateDriverData,
                                     escape->PrivateDriverDataSize))
        return STATUS_SUCCESS;
#if OSVGPU_NVESC_CUDA_LIMIT_607
    /* Card #607: sent with the caller's device and no context (escape
     * #204); a context, if given, must be a live virtual one of it. */
    {
        const osvgpu_wddm_device *device = escape->hDevice;
        if (escape->PrivateDriverDataSize == OSVGPU_NVESC_CUDA_LIMIT_BYTES &&
            device != NULL && device->magic == OSVGPU_WDDM_DEVICE_MAGIC &&
            device->adapter == adapter &&
            (escape->hContext == NULL || osvgpu_wddm_nvumd_live_context(adapter, escape)) &&
            osvgpu_nvesc_answer_cuda_limit(escape->pPrivateDriverData,
                                           escape->PrivateDriverDataSize)) {
            /* Trace only: answers so far << 32 | the last bCudaLimit byte. */
            static volatile LONG64 answered;
            const ULONGLONG count = (ULONGLONG)InterlockedIncrement64(&answered);
            osvgpu_wddm_record_qword(L"NvUmdCudaLimitAnsweredTrace",
                count << 32 |
                ((const UCHAR *)escape->pPrivateDriverData)[OSVGPU_NVESC_RM_PARAMS_OFFSET]);
            return STATUS_SUCCESS;
        }
    }
#endif
#endif
#if OSVGPU_INTERNAL_GPUMMU && OSVGPU_NVESC_PROVISIONAL_605
    if (osvgpu_wddm_nvumd_provisional(adapter, escape))
        return STATUS_SUCCESS;
#endif
#if OSVGPU_DIAGNOSTIC_NVESC_DISCOVER
    /* Discovery build only: an RM control without an entry, from the
     * caller's own device (a context, if given, a live virtual one of it),
     * gets RM status 0 and keeps its parameters; others go on as before, and
     * a refused escape that is not an RM control is logged. */
    {
        const osvgpu_wddm_device *device = escape->hDevice;
        UCHAR *packet = escape->pPrivateDriverData;
        const ULONG bytes = escape->PrivateDriverDataSize;
        NTSTATUS status;

        if (device != NULL && device->magic == OSVGPU_WDDM_DEVICE_MAGIC &&
            device->adapter == adapter &&
            (escape->hContext == NULL || osvgpu_wddm_nvumd_live_context(adapter, escape)) &&
            osvgpu_nvesc_discoverable(packet, bytes)) {
            osvgpu_nvesc_put32(packet, OSVGPU_NVESC_RM_STATUS_OFFSET, 0);
            osvgpu_wddm_nvumd_discover_log(packet, bytes, TRUE, STATUS_SUCCESS, 0);
            return STATUS_SUCCESS;
        }
#if OSVGPU_NVESC_DISCOVER_609
        /* Card #609: the RM control with a parameter pointer; refusals are
         * logged with their status. */
        if (bytes >= OSVGPU_NVESC_ID_OFFSET + 4u &&
            osvgpu_nvesc_get32(packet, OSVGPU_NVESC_ID_OFFSET) == OSVGPU_NVESC_RM_CONTROL_PTR) {
            status = osvgpu_wddm_nvumd_rm_control_ptr(adapter, escape);
            if (!NT_SUCCESS(status))
                osvgpu_wddm_nvumd_discover_log(packet, bytes, FALSE, status, 0);
            return status;
        }
        /* Card #609: 0x0100000F ANSWERED BLIND (nvumd_escape.h), adapter
         * level: no context, no device or the caller's own, user mode. */
        if (escape->hContext == NULL &&
            (device == NULL ||
             (device->magic == OSVGPU_WDDM_DEVICE_MAGIC && device->adapter == adapter)) &&
            KeGetCurrentIrql() == PASSIVE_LEVEL && ExGetPreviousMode() == UserMode &&
            osvgpu_nvesc_answer_blind(packet, bytes)) {
            osvgpu_wddm_nvumd_discover_log(packet, bytes, FALSE, STATUS_SUCCESS,
                                           OSVGPU_NVESC_ANSWERED_BLIND);
            return STATUS_SUCCESS;
        }
#endif
        status = osvgpu_wddm_nvumd_escape(adapter, packet, bytes);
        if (!NT_SUCCESS(status) && bytes >= OSVGPU_NVESC_ID_OFFSET + 4u &&
            osvgpu_nvesc_get32(packet, OSVGPU_NVESC_ID_OFFSET) != OSVGPU_NVESC_RM_CONTROL)
            osvgpu_wddm_nvumd_discover_log(packet, bytes, FALSE, status, 0);
        return status;
    }
#else
    return osvgpu_wddm_nvumd_escape(adapter, escape->pPrivateDriverData,
                                    escape->PrivateDriverDataSize);
#endif
}

static NTSTATUS APIENTRY osvgpu_wddm_escape(
    IN_CONST_HANDLE adapter_handle, IN_CONST_PDXGKARG_ESCAPE escape)
{
    osvgpu_wddm_adapter *adapter = (osvgpu_wddm_adapter *)adapter_handle;
    osvgpu_escape_packet *packet16;
    osvgpu_escape_page_packet *packet_page;
    const VOID *payload;
    PVOID readback;
    ULONG bytes;
    ULONG operation;
    BOOLEAN graphics_init = FALSE;
    BOOLEAN graphics_clear = FALSE;
    osvgpu_escape_graphics_clear *clear_request = NULL;
    osvgpu_wddm_allocation *clear_allocation = NULL;
    PLIST_ENTRY allocation_entry;
    NTSTATUS status;

    if (adapter == NULL || escape == NULL || escape->pPrivateDriverData == NULL)
        return STATUS_INVALID_PARAMETER;
    if (osvgpu_nvesc_matches(escape->pPrivateDriverData,
                             escape->PrivateDriverDataSize))
        return osvgpu_wddm_nvumd_escape_from(adapter, escape);
    packet16 = (osvgpu_escape_packet *)escape->pPrivateDriverData;
    if (escape->PrivateDriverDataSize < sizeof(*packet16) ||
        packet16->magic != OSVGPU_ESCAPE_MAGIC ||
        packet16->version != OSVGPU_ESCAPE_VERSION)
        return STATUS_INVALID_PARAMETER;
    operation = packet16->operation;
    if (operation == OSVGPU_ESCAPE_RINGLOG)
        return osvgpu_ringlog_export(escape);
    if (operation == OSVGPU_ESCAPE_CAPTURE_SETUP_PROBE) {
#if OSVGPU_INTERNAL_SCREEN_CAPTURE && OSVGPU_INTERNAL_CAPTURE_SETUP_PROBE
        return osvgpu_wddm_capture_setup_escape(adapter, escape);
#else
        return STATUS_NOT_SUPPORTED;
#endif
    }
#if OSVGPU_INTERNAL_VA_REMAP_PROBE
    if (operation == OSVGPU_ESCAPE_VA_REMAP_PROBE)
        return osvgpu_wddm_va_remap_probe(adapter, escape);
#endif
    if (operation == OSVGPU_ESCAPE_BIND_COMPUTE_PROCESS)
        return osvgpu_wddm_bind_compute_process(adapter, escape, packet16);
#if OSVGPU_INTERNAL_GPUMMU
    if (operation == OSVGPU_ESCAPE_BIND_PROCESS_COPY)
        return osvgpu_wddm_bind_process_copy(adapter, escape, packet16);
#endif
    if (operation >= OSVGPU_ESCAPE_NVENC_INFO && operation <= OSVGPU_ESCAPE_NVENC_RESET)
        return osvgpu_wddm_nvenc_escape(adapter, escape);
    if (operation == OSVGPU_ESCAPE_COPY16) {
        if (escape->PrivateDriverDataSize != sizeof(*packet16))
            return STATUS_INVALID_PARAMETER;
        payload = packet16->payload;
        readback = packet16->payload;
        bytes = sizeof(packet16->payload);
    } else if (operation == OSVGPU_ESCAPE_COPY_PAGE) {
        if (escape->PrivateDriverDataSize != sizeof(*packet_page))
            return STATUS_INVALID_PARAMETER;
        packet_page = (osvgpu_escape_page_packet *)escape->pPrivateDriverData;
        payload = packet_page->payload;
        readback = packet_page->payload;
        bytes = sizeof(packet_page->payload);
    } else if (operation == OSVGPU_ESCAPE_GRAPHICS_INIT) {
        if (escape->PrivateDriverDataSize != sizeof(*packet16))
            return STATUS_INVALID_PARAMETER;
        graphics_init = TRUE;
        payload = NULL;
        readback = NULL;
        bytes = 0;
    } else if (operation == OSVGPU_ESCAPE_GRAPHICS_CLEAR) {
        if (escape->PrivateDriverDataSize != sizeof(*clear_request))
            return STATUS_INVALID_PARAMETER;
        clear_request = (osvgpu_escape_graphics_clear *)
            escape->pPrivateDriverData;
        if (clear_request->width == 0 || clear_request->height == 0 ||
            clear_request->width > 0xffffu ||
            clear_request->height > 0xffffu ||
            clear_request->pitch <
                (ULONGLONG)clear_request->width * sizeof(ULONG) ||
            (ULONGLONG)clear_request->pitch * clear_request->height >
                MAXULONG ||
            !OSVGPU_ESCAPE_FORMAT_IS_RGBA8(clear_request->format))
            return STATUS_INVALID_PARAMETER;
        graphics_clear = TRUE;
        payload = NULL;
        readback = NULL;
        bytes = 0;
    } else {
        return STATUS_INVALID_PARAMETER;
    }
    if (adapter->rpc_poisoned)
        return STATUS_DEVICE_PROTOCOL_ERROR;

    ExAcquireFastMutex(&adapter->escape_mutex);
    if (graphics_clear) {
        osvgpu_wddm_record_qword(L"GraphicsClearRequestVaTrace",
                                 clear_request->target_gpu_va);
        osvgpu_wddm_record_qword(L"GraphicsClearRequestShapeTrace",
            ((ULONGLONG)clear_request->width << 32) |
                clear_request->height);
        osvgpu_wddm_record_qword(L"GraphicsClearRequestPitchFormatTrace",
            ((ULONGLONG)clear_request->pitch << 32) |
                clear_request->format);
        for (allocation_entry = adapter->allocations.Flink;
             allocation_entry != &adapter->allocations;
             allocation_entry = allocation_entry->Flink) {
            osvgpu_wddm_allocation *candidate = CONTAINING_RECORD(
                allocation_entry, osvgpu_wddm_allocation, adapter_link);
            if (candidate->magic == OSVGPU_WDDM_ALLOCATION_MAGIC &&
                candidate->gpu_virtual_address == clear_request->target_gpu_va &&
                candidate->desc.width == clear_request->width &&
                candidate->desc.height == clear_request->height &&
                candidate->desc.pitch == clear_request->pitch &&
                candidate->desc.format == clear_request->format &&
                candidate->desc.allocation_bytes >=
                    (ULONGLONG)clear_request->pitch *
                        clear_request->height) {
                clear_allocation = candidate;
                break;
            }
        }
        osvgpu_wddm_record_qword(L"GraphicsClearMatchedAllocationTrace",
            clear_allocation != NULL ? 1u : 0u);
        if (clear_allocation != NULL)
            osvgpu_wddm_record_qword(L"GraphicsClearMatchedAllocationVaTrace",
                                     clear_allocation->gpu_virtual_address);
        status = clear_allocation != NULL ?
            osvgpu_wddm_submit_graphics_clear(adapter, clear_allocation,
                                               clear_request) :
            STATUS_INVALID_PARAMETER;
        clear_request->status = status;
    } else {
        status = graphics_init ? osvgpu_wddm_submit_graphics_probe(adapter) :
            osvgpu_wddm_run_copy(adapter, payload, readback, bytes);
    }
    packet16->status = (ULONG)status;
    osvgpu_wddm_record_qword(L"UserEscapeStatusTrace", status);
    osvgpu_wddm_record_qword(L"UserEscapeOperationTrace",
                             operation);
    osvgpu_wddm_escape_unlock(adapter);
    return status;
}

#define OSVGPU_WDDM_MAX_ALLOC_PAGES OSVGPU_RESOURCE_MAX_PAGES

#if !defined(OSVGPU_WDDM_REPLAY) || !defined(osvgpu_wddm_next_rpc_sequence)
static ULONG osvgpu_wddm_next_rpc_sequence(osvgpu_wddm_adapter *adapter)
{
    return 0x1000u + (ULONG)InterlockedIncrement(&adapter->rpc_sequence);
}
#endif

#if !defined(OSVGPU_WDDM_REPLAY) || !defined(osvgpu_wddm_release_pfn_tables)
static VOID osvgpu_wddm_release_pfn_tables(osvgpu_wddm_allocation *allocation)
{
    ULONG i;
    for (i = 0; i < OSVGPU_RESOURCE_PFN_TABLES; ++i) {
        if (allocation->pfn_tables[i] != NULL) {
            MmFreeContiguousMemory(allocation->pfn_tables[i]);
            allocation->pfn_tables[i] = NULL;
        }
    }
}
#endif

/* Returns a free suffix, or zero when every one is held. The search starts
 * after the last suffix issued, so a freed one is reused as late as possible. */
static ULONG osvgpu_wddm_reserve_resource_handle(
    osvgpu_wddm_resource_handles *handles)
{
    for (ULONG tried = 0; tried < OSVGPU_RUNTIME_RESOURCE_HANDLES; ++tried) {
        const ULONG index = ((ULONG)InterlockedIncrement(&handles->cursor) - 1u) %
            OSVGPU_RUNTIME_RESOURCE_HANDLES;
        const ULONG suffix = OSVGPU_RUNTIME_RESOURCE_HANDLE_BASE + 1u + index;
        volatile LONG *word = &handles->used[suffix / 32u];
        const LONG bit = (LONG)(1u << (suffix % 32u));
        LONG current = InterlockedCompareExchange(word, 0, 0);
        while (!(current & bit)) {
            const LONG observed =
                InterlockedCompareExchange(word, current | bit, current);
            if (observed == current)
                return suffix;
            current = observed;
        }
    }
    return 0;
}

#if !defined(OSVGPU_WDDM_REPLAY) || !defined(osvgpu_wddm_release_resource_handle)
static VOID osvgpu_wddm_release_resource_handle(
    osvgpu_wddm_resource_handles *handles, ULONG suffix)
{
    volatile LONG *word = &handles->used[suffix / 32u];
    const LONG bit = (LONG)(1u << (suffix % 32u));
    LONG current = InterlockedCompareExchange(word, 0, 0);
    while (current & bit) {
        const LONG observed =
            InterlockedCompareExchange(word, current & ~bit, current);
        if (observed == current)
            return;
        current = observed;
    }
}
#endif

/* Not called with graphics_submit_lock held. */
static VOID osvgpu_wddm_va_event(osvgpu_wddm_adapter *adapter,
    const osvgpu_wddm_allocation *allocation, ULONG operation)
{
    ULONGLONG qpc;
    KIRQL irql;
    KeAcquireSpinLock(&adapter->graphics_submit_lock, &irql);
    osvgpu_wddm_va_history *history = &adapter->va_history;
    osvgpu_wddm_va_record record = {
        .va = allocation->gpu_virtual_address,
        .bytes = allocation->desc.allocation_bytes,
        .time_100ns = KeQueryInterruptTimePrecise(&qpc),
        .serial = allocation->serial,
        .operation = operation,
        .queued = adapter->graphics_queue_count,
        .flags = (allocation->is_standard ? 1u : 0u) |
            (allocation->section_backed ? 2u : 0u) |
            (allocation->is_primary ? 4u : 0u),
    };
    if (record.queued != 0) {
        record.oldest_fence =
            adapter->graphics_queue[adapter->graphics_queue_head].fence_id;
        record.newest_fence = adapter->graphics_queue[
            (adapter->graphics_queue_head + record.queued - 1u) %
                OSVGPU_WDDM_SUBMIT_QUEUE_SIZE].fence_id;
    }
    history->version = 1;
    history->capacity = OSVGPU_VA_HISTORY_RECORDS;
    history->record_bytes = sizeof(record);
    history->records[history->total++ % OSVGPU_VA_HISTORY_RECORDS] = record;
    if (operation == OSVGPU_VA_FREE && record.queued != 0) {
        ++history->frees_while_queued;
        history->last_free_while_queued = record;
    }
    KeReleaseSpinLock(&adapter->graphics_submit_lock, irql);
}

/* Render and Present give each DMA buffer a number, write it into the DMA
 * private data and onto every allocation in the buffer's list (card #201). The
 * DMA buffer holds those allocations' GPU addresses. A queued packet with a
 * number above an allocation's cannot have listed it. */
static VOID osvgpu_wddm_note_dma_use(osvgpu_wddm_allocation *allocation, LONG64 epoch)
{
    if (allocation == NULL || allocation->magic != OSVGPU_WDDM_ALLOCATION_MAGIC)
        return;
    LONG64 seen = InterlockedCompareExchange64(&allocation->last_dma_epoch, 0, 0);
    while (seen < epoch) {
        const LONG64 observed = InterlockedCompareExchange64(
            &allocation->last_dma_epoch, epoch, seen);
        if (observed == seen)
            return;
        seen = observed;
    }
}

/* Before Render or Present writes `bytes` of DMA private data: whatever they
 * leave untagged then reads as an unknown buffer (number 0). */
static VOID osvgpu_wddm_track_dma_begin(PVOID private_data, UINT bytes)
{
    if (private_data != NULL)
        RtlZeroMemory(private_data, bytes);
}

/* After it: tags every record written there, whatever the callback returned (a
 * Present that runs out of DMA buffer still submits what it wrote), and the
 * listed allocations list[first..end). */
static VOID osvgpu_wddm_track_dma(osvgpu_wddm_adapter *adapter,
    const DXGK_ALLOCATIONLIST *list, UINT first, UINT end,
    PVOID private_data, UINT bytes)
{
    LONG64 epoch = 0;
    for (UINT offset = 0; private_data != NULL &&
         bytes - offset >= sizeof(osvgpu_wddm_dma_private);
         offset += sizeof(osvgpu_wddm_dma_private)) {
        osvgpu_wddm_dma_private *record =
            (osvgpu_wddm_dma_private *)((PUCHAR)private_data + offset);
        if (record->magic != OSVGPU_WDDM_DMA_PRIVATE_MAGIC)
            break;
        if (epoch == 0)
            epoch = InterlockedIncrement64(&adapter->dma_epoch);
        record->dma_epoch = (ULONGLONG)epoch;
    }
    for (UINT i = first; epoch != 0 && list != NULL && i < end; ++i)
        osvgpu_wddm_note_dma_use(
            (osvgpu_wddm_allocation *)list[i].hDeviceSpecificAllocation, epoch);
}

#define OSVGPU_VA_DRAIN_BOUND_100NS 20000000ull /* 2 s, under TdrDdiDelay's 5 */

#if OSVGPU_INTERNAL_GPUMMU
/* The DMA number of a queued virtual packet that was held back (card #174): its
 * start failed before anything of it was shown to the host, and a packet at the
 * head is not started again. It reads no address, so a free need not wait for
 * it (card #215). No buffer is ever given this number. */
#define OSVGPU_WDDM_DMA_EPOCH_NEVER_STARTED (~0ull)
#endif

/* Whether a queued packet may have listed an allocation last used by DMA
 * buffer `last_use`. Holds graphics_submit_lock. */
static BOOLEAN osvgpu_wddm_dma_may_be_queued(const osvgpu_wddm_adapter *adapter,
    ULONGLONG last_use)
{
    for (ULONG i = 0; i < adapter->graphics_queue_count; ++i) {
        const ULONGLONG epoch = adapter->graphics_queue[
            (adapter->graphics_queue_head + i) % OSVGPU_WDDM_SUBMIT_QUEUE_SIZE].dma_epoch;
        if (epoch == 0 || epoch <= last_use)
            return TRUE;
    }
    return FALSE;
}

#if OSVGPU_DIAGNOSTIC_VA_DRAIN_TAG
/* Copies the counts and writes them. Holds graphics_submit_lock on entry and
 * releases it. PASSIVE_LEVEL after that, as the registry write needs. */
static VOID osvgpu_wddm_va_tags_write(osvgpu_wddm_adapter *adapter, PWSTR name,
    ULONG reason, KIRQL irql)
{
    osvgpu_va_drain_tags copy = adapter->va_tags;
    KeReleaseSpinLock(&adapter->graphics_submit_lock, irql);
    LARGE_INTEGER now;
    KeQuerySystemTimePrecise(&now);
    copy.version = 1;
    copy.bytes = sizeof(copy);
    copy.reason = reason;
    copy.time_utc = (ULONGLONG)now.QuadPart;
    osvgpu_wddm_record_binary(name, &copy, sizeof(copy));
}

#if !defined(OSVGPU_WDDM_REPLAY) || !defined(osvgpu_wddm_va_tags_save)
static VOID osvgpu_wddm_va_tags_save(osvgpu_wddm_adapter *adapter, ULONG reason)
{
    KIRQL irql;
    KeAcquireSpinLock(&adapter->graphics_submit_lock, &irql);
    osvgpu_wddm_va_tags_write(adapter, L"VaDrainTagStopTrace", reason, irql);
}
#endif

/* One look per call of the wait, before it waits, under the lock the queue
 * changes under: so "a packet queued" and "a possible user" are of one moment.
 * The wait looks again for itself. */
#if !defined(OSVGPU_WDDM_REPLAY) || !defined(osvgpu_wddm_va_tags_note)
static VOID osvgpu_wddm_va_tags_note(osvgpu_wddm_adapter *adapter, ULONGLONG last_use)
{
    ULONG64 qpc;
    const ULONGLONG now = KeQueryInterruptTimePrecise(&qpc);
    KIRQL irql;
    KeAcquireSpinLock(&adapter->graphics_submit_lock, &irql);
    osvgpu_va_drain_tags *tags = &adapter->va_tags;
    ++tags->calls;
    if (last_use != 0) {
        ++tags->tagged;
        tags->last_use = last_use;
        tags->issued = (ULONGLONG)InterlockedCompareExchange64(&adapter->dma_epoch, 0, 0);
        tags->queue_depth = adapter->graphics_queue_count;
        tags->last_possible = osvgpu_wddm_dma_may_be_queued(adapter, last_use);
        if (adapter->graphics_queue_count != 0)
            ++tags->tagged_queued;
        if (tags->last_possible)
            ++tags->tagged_possible;
    }
    if (now - adapter->va_tags_saved_100ns < 10000000ull) { /* since boot, at first */
        KeReleaseSpinLock(&adapter->graphics_submit_lock, irql);
        return;
    }
    adapter->va_tags_saved_100ns = now;
    osvgpu_wddm_va_tags_write(adapter, L"VaDrainTagTrace", OSVGPU_VA_TAGS_WAIT, irql);
}
#endif
#endif

/* Before a GPU address is freed: waits until no queued packet may have listed
 * an allocation whose newest DMA buffer is `last_use`. PASSIVE_LEVEL, and
 * without escape_mutex: an engine reset takes it, and DxgKrnl resets only
 * after the other callbacks have returned. For the same reason the wait is
 * bounded. It also stops when the queue can no longer retire. The caller then
 * frees as before, so this narrows the window; a stalled queue does not close
 * it. Packets DxgKrnl has not submitted yet are VidMm's to order. */
static VOID osvgpu_wddm_drain_va_users(osvgpu_wddm_adapter *adapter, ULONGLONG last_use)
{
    ULONGLONG started = 0, qpc;
    BOOLEAN waited = FALSE, gave_up = FALSE;
#if OSVGPU_DIAGNOSTIC_VA_DRAIN_TAG
    osvgpu_wddm_va_tags_note(adapter, last_use);
#endif
    if (last_use == 0)
        return;
    for (;;) {
        KIRQL irql;
        KeAcquireSpinLock(&adapter->graphics_submit_lock, &irql);
        const BOOLEAN queued = osvgpu_wddm_dma_may_be_queued(adapter, last_use);
        const BOOLEAN stuck =
            adapter->graphics_completion_state == OSVGPU_COMPLETION_TERMINAL ||
            adapter->graphics_completion_state == OSVGPU_COMPLETION_RESETTING;
        KeReleaseSpinLock(&adapter->graphics_submit_lock, irql);
        if (!queued)
            break;
        const ULONGLONG now = KeQueryInterruptTimePrecise(&qpc);
        if (!waited) {
            waited = TRUE;
            started = now;
        }
        if (stuck || now - started >= OSVGPU_VA_DRAIN_BOUND_100NS) {
            gave_up = TRUE;
            break;
        }
        LARGE_INTEGER delay = {.QuadPart = -10000}; /* 1 ms */
        (void)KeDelayExecutionThread(KernelMode, FALSE, &delay);
    }
    if (waited)
        osvgpu_wddm_record_qword(L"VaDrainWaitCountTrace",
            (ULONG)InterlockedIncrement(&adapter->va_drain_waits));
    if (gave_up)
        osvgpu_wddm_record_qword(L"VaDrainGaveUpCountTrace",
            (ULONG)InterlockedIncrement(&adapter->va_drain_gave_up));
}

/* PASSIVE_LEVEL, with no mutex held (the registry write needs both). Writes
 * only when a free was requested with packets queued since the last call. Two
 * callers can write in the opposite order of their snapshots; the older values
 * then stay until the next change. */
static VOID osvgpu_wddm_export_va_free_queued(osvgpu_wddm_adapter *adapter)
{
    KIRQL irql;
    KeAcquireSpinLock(&adapter->graphics_submit_lock, &irql);
    const ULONGLONG count = adapter->va_history.frees_while_queued;
    osvgpu_wddm_va_record last = adapter->va_history.last_free_while_queued;
    const BOOLEAN changed = count != adapter->va_frees_while_queued_exported;
    adapter->va_frees_while_queued_exported = count;
    KeReleaseSpinLock(&adapter->graphics_submit_lock, irql);
    if (!changed)
        return;
    osvgpu_wddm_record_qword(L"VaFreeWhileQueuedCountTrace", count);
    osvgpu_wddm_record_binary(L"VaLastFreeWhileQueuedTrace", &last, sizeof(last));
}

#if !defined(OSVGPU_WDDM_REPLAY) || !defined(osvgpu_wddm_allocate_gpu_backing)
static NTSTATUS osvgpu_wddm_allocate_gpu_backing(
    osvgpu_wddm_adapter *adapter, osvgpu_wddm_allocation *allocation)
{
    osvgpu_alloc_memory memory = {0};
    osvgpu_alloc_virtmem virtual_memory = {0};
    osvgpu_map_dma map = {0};
    PPFN_NUMBER mdls_pfns;
    uint64_t *pfns;
    uint64_t table_pfns[OSVGPU_RESOURCE_PFN_TABLES] = {0};
    ULONG table_count = 0;
    int encoded;
    SIZE_T allocation_bytes = allocation->desc.allocation_bytes;
    ULONG sequence;
    ULONG i;
    ULONG object_id;
    NTSTATUS status;

    const ULONG chunk_pages = allocation->nvumd ? OSVGPU_NVUMD_ALLOC_MAX_PAGES : OSVGPU_TRANSPORT_MAX_PAGES;
    const ULONG max_pages = allocation->nvumd ? OSVGPU_NVUMD_MAX_TOTAL_PAGES : OSVGPU_TRANSPORT_MAX_PAGES;
    if (adapter->rpc_poisoned || adapter->message_page == NULL ||
        allocation->backing_mdl == NULL || allocation->page_count == 0 ||
        allocation->page_count > max_pages)
        return STATUS_DEVICE_PROTOCOL_ERROR;
    object_id = osvgpu_wddm_reserve_resource_handle(&adapter->resource_handles);
    if (object_id == 0)
        return STATUS_INSUFFICIENT_RESOURCES;
    /* Only the free path releases the suffix, once the host holds neither
     * object. A failed allocation keeps it until then. */
    allocation->handle_suffix = object_id;
    allocation->serial = ++adapter->allocation_serial;
    /* Function 4 memory handles are in c1d3xxxx and VA handles in c1d9xxxx.
     * c1d40001/c1da0001 are other object namespaces, not memory objects. */
    allocation->memory_handle = 0xc1d30000u | object_id;
    allocation->virtual_handle = 0xc1d90000u | object_id;
    osvgpu_wddm_record_qword(L"CreateAllocationMemoryHandleTrace",
                             allocation->memory_handle);
    osvgpu_wddm_record_qword(L"CreateAllocationVirtualHandleTrace",
                             allocation->virtual_handle);

    pfns = ExAllocatePool2(POOL_FLAG_NON_PAGED,
        allocation->page_count * sizeof(*pfns), OSVGPU_WDDM_ALLOCATION_TAG);
    if (pfns == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    mdls_pfns = MmGetMdlPfnArray(allocation->backing_mdl);
    for (i = 0; i < allocation->page_count; ++i)
        pfns[i] = (uint64_t)mdls_pfns[i];

    memory.h_client = 0xc1d00001u;
    memory.h_device = 0xc1d10001u;
    memory.h_memory = allocation->memory_handle;
    memory.h_class = OSVGPU_NV01_MEMORY_SYSTEM;
    memory.length = allocation_bytes;
    ULONG va_alignment = PAGE_SIZE;
    if (allocation->desc.flags == OSVGPU_UMD_RESOURCE_TILED_RGBA32_1D) {
        memory.format = OSVGPU_PTE_KIND_GENERIC_MEMORY;
    } else if (allocation->desc.flags & (OSVGPU_UMD_RESOURCE_TILED_BC1_SRGB | OSVGPU_UMD_RESOURCE_TILED_BC)) {
        struct osvgpu_mip_layout layout;
        if (((allocation->desc.flags & OSVGPU_UMD_RESOURCE_TILED_BC) ?
             !OSVGPU_INTERNAL_TYPED_BC : !OSVGPU_BC1_MIP_SAMPLE_BUILD) ||
            osvgpu_bc_layout_from_resource(&allocation->desc, &layout)) {
            ExFreePoolWithTag(pfns, OSVGPU_WDDM_ALLOCATION_TAG);
            return STATUS_INVALID_PARAMETER;
        }
        va_alignment = osvgpu_bc3_alignment(&layout);
        memory.format = OSVGPU_PTE_KIND_GENERIC_MEMORY;
    } else if (osvgpu_depth_samples(allocation->desc.flags) > 1) {
        if (allocation->desc.format == OSVGPU_DXGI_FORMAT_D16_UNORM)
            memory.format = OSVGPU_PTE_KIND_Z16;
        else if (allocation->desc.format == OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT)
            memory.format = OSVGPU_PTE_KIND_S8Z24;
    } else if (allocation->desc.flags == OSVGPU_UMD_RESOURCE_DEPTH) {
        if (allocation->desc.format == OSVGPU_DXGI_FORMAT_D16_UNORM)
            memory.format = OSVGPU_PTE_KIND_Z16;
        if (allocation->desc.format == OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT)
            memory.format = OSVGPU_PTE_KIND_S8Z24;
        if (allocation->desc.format == OSVGPU_DXGI_FORMAT_D32_FLOAT_S8X24_UINT)
            memory.format = OSVGPU_PTE_KIND_ZF32_X24S8;
    }
    /* Function 52 reserves a page-aligned extent. For a larger alignment,
     * reserve enough room for the worst page-aligned prefix. */
    const ULONG reserve_slack = va_alignment - PAGE_SIZE;
    if (allocation_bytes > (ULONGLONG)max_pages * PAGE_SIZE - reserve_slack) {
        ExFreePoolWithTag(pfns, OSVGPU_WDDM_ALLOCATION_TAG);
        return STATUS_INVALID_PARAMETER;
    }
    const ULONGLONG reservation_bytes = (ULONGLONG)allocation_bytes + reserve_slack;
    for (ULONG first_page = 0; first_page < allocation->page_count; first_page += chunk_pages) {
        ULONG count = min(chunk_pages, allocation->page_count - first_page);
#if OSVGPU_INTERNAL_NVUMD_BIG_ALLOC
        if (first_page) {
            ULONG suffix = osvgpu_wddm_reserve_resource_handle(&adapter->resource_handles);
            if (!suffix) {
                ExFreePoolWithTag(pfns, OSVGPU_WDDM_ALLOCATION_TAG);
                return STATUS_INSUFFICIENT_RESOURCES;
            }
            memory.h_memory = 0xc1d30000u | suffix;
            allocation->extra_memory[allocation->extra_registered] = memory.h_memory;
        }
#endif
        memory.length = (ULONGLONG)count * PAGE_SIZE;
        memory.page_count = count;
        memory.page_pfn = pfns[first_page];
        sequence = osvgpu_wddm_next_rpc_sequence(adapter);
        if (count > OSVGPU_ALLOC_INLINE_PAGES) {
            table_count = (count + OSVGPU_PFN_TABLE_ENTRIES - 1u) /
                OSVGPU_PFN_TABLE_ENTRIES;
            for (i = 0; i < table_count; ++i) {
                ULONG first = i * OSVGPU_PFN_TABLE_ENTRIES;
                ULONG entries = min(count - first, OSVGPU_PFN_TABLE_ENTRIES);
                allocation->pfn_tables[i] = osvgpu_wddm_alloc_page();
                if (allocation->pfn_tables[i] == NULL) {
                    osvgpu_wddm_release_pfn_tables(allocation);
                    ExFreePoolWithTag(pfns, OSVGPU_WDDM_ALLOCATION_TAG);
                    return STATUS_INSUFFICIENT_RESOURCES;
                }
                RtlZeroMemory(allocation->pfn_tables[i], PAGE_SIZE);
                RtlCopyMemory(allocation->pfn_tables[i], pfns + first_page + first, entries * sizeof(*pfns));
                table_pfns[i] = (uint64_t)MmGetPhysicalAddress(allocation->pfn_tables[i]).QuadPart >> PAGE_SHIFT;
            }
            encoded = osvgpu_encode_alloc_memory_indirect(adapter->message_page, PAGE_SIZE,
                &memory, table_pfns, table_count, sequence);
        } else {
            encoded = osvgpu_encode_alloc_memory_pages(adapter->message_page, PAGE_SIZE,
                &memory, pfns + first_page, count, sequence);
        }
        if (encoded != OSVGPU_OK) {
            osvgpu_wddm_release_pfn_tables(allocation);
            ExFreePoolWithTag(pfns, OSVGPU_WDDM_ALLOCATION_TAG);
            return STATUS_DATA_ERROR;
        }
        osvgpu_wddm_record_qword(L"CreateAllocationPfnTableCountTrace", table_count);
        KeMemoryBarrier();
        status = osvgpu_wddm_rpc_exchange(adapter, OSVGPU_FN_ALLOC_MEMORY,
            OSVGPU_ALLOC_MEMORY_MESSAGE, sequence);
        if (!NT_SUCCESS(status)) {
#if OSVGPU_INTERNAL_NVUMD_SUBMIT_GUARD && OSVGPU_INTERNAL_ALLOC_FAIL_SCOPED
            /* The escape mutex protects the allocation. Read the failed RPC
             * under its own mutex. A consume timeout precedes publication.
             * The wire encoder writes the send-ring PUT before its BAR stores. */
            if (allocation->nvumd && !allocation->memory_registered) {
                ExAcquireFastMutex(&adapter->rpc_mutex);
                const osvgpu_wddm_rpc_failure *failure = &adapter->rpc_failure;
                allocation->allocation_reply_uncertain = adapter->rpc_poisoned &&
                    failure->sequence == sequence && failure->function == OSVGPU_FN_ALLOC_MEMORY &&
                    failure->step >= OSVGPU_RPC_FAILED_STORES && failure->step <= OSVGPU_RPC_FAILED_ACK;
                ExReleaseFastMutex(&adapter->rpc_mutex);
            }
#endif
            ExFreePoolWithTag(pfns, OSVGPU_WDDM_ALLOCATION_TAG);
            return status; /* A timed-out host may still read the retained tables. */
        }
        osvgpu_wddm_release_pfn_tables(allocation);
#if OSVGPU_INTERNAL_NVUMD_BIG_ALLOC
        if (first_page)
            ++allocation->extra_registered;
#endif
        allocation->memory_registered = TRUE;
    }
    ExFreePoolWithTag(pfns, OSVGPU_WDDM_ALLOCATION_TAG);

    virtual_memory.h_client = 0xc1d00001u;
    virtual_memory.h_device = 0xc1d10001u;
    virtual_memory.h_vaspace = OSVGPU_VAS_H_OBJECT;
    virtual_memory.h_memory = allocation->virtual_handle;
    virtual_memory.flags = OSVGPU_VIRT_FLAGS;
    virtual_memory.attr = OSVGPU_VIRT_ATTR;
    virtual_memory.size = reservation_bytes;
    sequence = osvgpu_wddm_next_rpc_sequence(adapter);
    if (osvgpu_encode_alloc_virtmem_range(adapter->message_page, PAGE_SIZE,
            &virtual_memory, sequence) != OSVGPU_OK)
        return STATUS_DATA_ERROR;
    KeMemoryBarrier();
    status = osvgpu_wddm_rpc_exchange(adapter, OSVGPU_FN_ALLOC_VIRTMEM,
        OSVGPU_VIRTMEM_MESSAGE, sequence);
    if (!NT_SUCCESS(status))
        return status;
    allocation->virtual_reserved = TRUE;
    const ULONGLONG reservation_base = *(volatile uint64_t *)
        ((PUCHAR)adapter->message_page + OSVGPU_RPC_HEADER_BYTES + 0x40);
    const ULONGLONG va_limit =
        (allocation->desc.flags & OSVGPU_UMD_RESOURCE_TILED_BC1_SRGB) ?
        (UINT64_C(1) << 48) : MAXULONGLONG;
    if (!reservation_base || (reservation_base & (PAGE_SIZE - 1u)) ||
        reservation_base >= va_limit || reservation_bytes > va_limit - reservation_base)
        return STATUS_DEVICE_PROTOCOL_ERROR;

    /* FIXED takes an absolute VA within the virtual object. Keep physical
     * offset zero and use the original handle to release the entire extent. */
    const ULONGLONG prefix = (0ull - reservation_base) & (va_alignment - 1u);
    if (prefix > reservation_bytes - allocation_bytes)
        return STATUS_DEVICE_PROTOCOL_ERROR;
    const ULONGLONG mapped_va = reservation_base + prefix;

    map.h_client = 0xc1d00001u;
    map.h_device = 0xc1d10001u;
    map.h_dma = allocation->virtual_handle;
    map.h_memory = allocation->memory_handle;
    map.flags = OSVGPU_MAP_DMA_FLAGS;
    map.offset = 0;
    for (ULONG first = 0; first < allocation->page_count; first += chunk_pages) {
#if OSVGPU_INTERNAL_NVUMD_BIG_ALLOC
        if (first)
            map.h_memory = allocation->extra_memory[first / chunk_pages - 1];
#endif
        map.length = (ULONGLONG)min(chunk_pages, allocation->page_count - first) * PAGE_SIZE;
        map.dma_offset = mapped_va + (ULONGLONG)first * PAGE_SIZE;
        sequence = osvgpu_wddm_next_rpc_sequence(adapter);
        if (osvgpu_encode_map_dma_range(adapter->message_page, PAGE_SIZE,
                &map, sequence) != OSVGPU_OK)
            return STATUS_DATA_ERROR;
        KeMemoryBarrier();
        status = osvgpu_wddm_rpc_exchange(adapter, OSVGPU_FN_MAP_MEMORY_DMA,
            OSVGPU_MAP_DMA_MESSAGE, sequence);
        if (!NT_SUCCESS(status))
            return status;
        if (*(volatile ULONGLONG *)((PUCHAR)adapter->message_page +
                OSVGPU_RPC_HEADER_BYTES + 0x28) != map.dma_offset)
            return STATUS_DEVICE_PROTOCOL_ERROR;
    }
    allocation->gpu_virtual_address = mapped_va;
    osvgpu_wddm_va_event(adapter, allocation, OSVGPU_VA_MAPPED);
    return STATUS_SUCCESS;
}
#endif

#if !defined(OSVGPU_WDDM_REPLAY) || !defined(osvgpu_wddm_drop_compute_alias)
static NTSTATUS osvgpu_wddm_drop_compute_alias(osvgpu_wddm_adapter *adapter,
    osvgpu_wddm_allocation *allocation)
{
    if (!allocation->compute_alias_handle)
        return STATUS_SUCCESS;
    NTSTATUS status = osvgpu_wddm_free_rm_object(adapter, 0xc1d10001u,
        allocation->compute_alias_handle);
    if (NT_SUCCESS(status)) {
        osvgpu_wddm_put_compute_handle(adapter, allocation->compute_alias_handle);
        allocation->compute_alias_handle = 0;
        allocation->compute_alias_va = 0;
    }
    return status;
}
#endif

static NTSTATUS osvgpu_wddm_get_compute_alias(osvgpu_wddm_process *process,
    osvgpu_wddm_allocation *allocation)
{
    osvgpu_wddm_adapter *adapter = process->adapter;
    if (allocation->compute_owner != process || !allocation->memory_registered)
        return STATUS_INVALID_PARAMETER;
    if (allocation->compute_alias_va)
        return STATUS_SUCCESS;
    ULONG handle = osvgpu_wddm_compute_handle(adapter);
    if (!handle)
        return STATUS_INSUFFICIENT_RESOURCES;
    const ULONG *extra = NULL;
#if OSVGPU_INTERNAL_NVUMD_BIG_ALLOC
    if (allocation->extra_registered)
        extra = allocation->extra_memory;
#endif
    NTSTATUS status = osvgpu_wddm_map_compute_alias_chunks(adapter,
        process->compute.vas_handle, allocation->memory_handle, handle,
        allocation->desc.allocation_bytes, 0, &allocation->compute_alias_va, extra);
    if (NT_SUCCESS(status))
        allocation->compute_alias_handle = handle;
    else
        osvgpu_wddm_put_compute_handle(adapter, handle);
    return status;
}

#if !defined(OSVGPU_WDDM_REPLAY) || !defined(osvgpu_wddm_detach_compute_owner)
static void osvgpu_wddm_detach_compute_owner(osvgpu_wddm_allocation *allocation)
{
    if (allocation->compute_owner) {
        RemoveEntryList(&allocation->compute_alias_link);
        allocation->compute_owner = NULL;
    }
}
#endif

static NTSTATUS osvgpu_wddm_destroy_channel(osvgpu_wddm_process *process,
    osvgpu_wddm_compute_channel *state)
{
    osvgpu_wddm_adapter *adapter = process->adapter;
    NTSTATUS status = STATUS_SUCCESS;
    KIRQL old_irql;
    KeAcquireSpinLock(&adapter->graphics_submit_lock, &old_irql);
    for (ULONG i = 0; i < adapter->graphics_queue_count; ++i) {
        ULONG index = (adapter->graphics_queue_head + i) % OSVGPU_WDDM_SUBMIT_QUEUE_SIZE;
        if (adapter->graphics_queue[index].compute_channel == state) {
            status = STATUS_DEVICE_BUSY;
            break;
        }
    }
    KeReleaseSpinLock(&adapter->graphics_submit_lock, old_irql);
    if (!NT_SUCCESS(status))
        goto done;

    /* Free the GPFIFO before destroying anything referenced by its GPU work. */
    if (state->stage >= 6) {
        status = osvgpu_wddm_free_rm_object(adapter, state->tsg_handle,
            state->channel_handle);
        if (!NT_SUCCESS(status))
            goto done;
        state->stage = 5;
#if OSVGPU_INTERNAL_GPUMMU
        state->copy_state = 0; /* the channel's objects went with it */
#if OSVGPU_INTERNAL_COMPUTE_BIND
        state->compute_bind = 0;
#endif
#if OSVGPU_INTERNAL_VIRTUAL_CE
        state->ce_state = 0;
#endif
#endif
    }
    while (state == &process->compute &&
           !IsListEmpty(&process->compute_aliases)) {
        osvgpu_wddm_allocation *allocation = CONTAINING_RECORD(
            process->compute_aliases.Flink, osvgpu_wddm_allocation, compute_alias_link);
        status = osvgpu_wddm_drop_compute_alias(adapter, allocation);
        if (!NT_SUCCESS(status))
            goto done;
        osvgpu_wddm_detach_compute_owner(allocation);
    }
#if OSVGPU_INTERNAL_GPUMMU
    /* What VidMm had mapped, now that the channel cannot use it. */
    if (state == &process->virtual_channel) {
        status = osvgpu_wddm_gpuva_close(process);
        if (!NT_SUCCESS(status))
            goto done;
    }
#endif

    const struct { ULONG stage, handle; } pages[] = {
        {5, state->push_virtual_handle}, {4, state->push_handle},
        {3, state->gpfifo_virtual_handle}, {2, state->gpfifo_handle},
        {1, state->userd_handle},
    };
    for (ULONG i = 0; i < RTL_NUMBER_OF(pages); ++i) {
        if (state->stage < pages[i].stage)
            continue;
        status = osvgpu_wddm_free_rm_object(adapter, 0xc1d10001u, pages[i].handle);
        if (!NT_SUCCESS(status))
            goto done;
        state->stage = pages[i].stage - 1;
    }
    if (adapter->rpc_poisoned) {
        /* Even a failed allocation may have reached the host. */
        status = STATUS_DEVICE_PROTOCOL_ERROR;
        goto done;
    }
    const struct { ULONG stage, parent, handle; } objects[] = {
        {3, state->tsg_handle, state->share_handle},
        {2, 0xc1d10001u, state->tsg_handle},
        {1, 0xc1d10001u, state->vas_handle},
    };
    for (ULONG i = 0; i < RTL_NUMBER_OF(objects); ++i) {
        if (state->object_stage < objects[i].stage)
            continue;
        status = osvgpu_wddm_free_rm_object(adapter, objects[i].parent, objects[i].handle);
        if (!NT_SUCCESS(status))
            goto done;
        state->object_stage = objects[i].stage - 1;
    }
#if OSVGPU_INTERNAL_COMPUTE_HANDLE_REUSE
    /* Extra connection channels borrow their parent's VAS, TSG and share. */
    if (state == &process->compute
#if OSVGPU_INTERNAL_GPUMMU
        || state == &process->virtual_channel
#endif
    ) {
        osvgpu_wddm_put_compute_handle(adapter, state->vas_handle);
        osvgpu_wddm_put_compute_handle(adapter, state->tsg_handle);
        osvgpu_wddm_put_compute_handle(adapter, state->share_handle);
    }
    const ULONG owned[] = {state->channel_handle, state->class_handle,
        state->userd_handle, state->gpfifo_handle, state->gpfifo_virtual_handle,
        state->push_handle, state->push_virtual_handle,
#if OSVGPU_INTERNAL_GPUMMU
        state->graphics_handle, state->copy_handle,
#if OSVGPU_INTERNAL_VIRTUAL_CE
        state->ce_handle,
#endif
#endif
    };
    for (ULONG i = 0; i < RTL_NUMBER_OF(owned); ++i)
        osvgpu_wddm_put_compute_handle(adapter, owned[i]);
#endif
    if (state->push_page)
        MmFreeContiguousMemory(state->push_page);
    if (state->gpfifo_page)
        MmFreeContiguousMemory(state->gpfifo_page);
    if (state->userd_page)
        MmFreeContiguousMemory(state->userd_page);
#if OSVGPU_INTERNAL_COMPUTE_HANDLE_REUSE
    RtlZeroMemory(state, sizeof(*state));
#endif
done:
#if OSVGPU_INTERNAL_GPUMMU
    /* STATUS_UNSUCCESSFUL is a host's refusal, and the calls here are frees:
     * for a virtual channel and its space, the mapping layer's too. */
    if (state == &process->virtual_channel && status == STATUS_UNSUCCESSFUL)
        osvgpu_wddm_gpuva_note(adapter, OSVGPU_FN_FREE, status);
#endif
    return status;
}

static NTSTATUS osvgpu_wddm_destroy_process_compute(osvgpu_wddm_process *process)
{
    if (!OSVGPU_INTERNAL_PROCESS_COMPUTE)
        return STATUS_SUCCESS;
    return osvgpu_wddm_destroy_channel(process, &process->compute);
}

#if OSVGPU_INTERNAL_GPUMMU
#if OSVGPU_INTERNAL_NVUMD_CONNECTIONS
static BOOLEAN osvgpu_wddm_virtual_channel_ready(
    const osvgpu_wddm_compute_channel *state);

/* Frees a context's other channels, last made first, then the block. Each is
 * only a channel and its pages (object_stage 0): the TSG, ctxshare and space
 * stay with the process's channel. A channel the host did not free keeps the
 * block listed, as a failed free keeps a process record: the host may still
 * read its pages. Under escape_mutex. */
static NTSTATUS osvgpu_wddm_nvumd_close_connections(osvgpu_wddm_process *process,
    osvgpu_wddm_nvumd_connections *block)
{
    osvgpu_wddm_adapter *adapter = process->adapter;
    NTSTATUS status = STATUS_SUCCESS;
    KIRQL old_irql;

    KeAcquireSpinLock(&adapter->graphics_submit_lock, &old_irql);
    for (ULONG i = 0; i < adapter->graphics_queue_count; ++i) {
        const osvgpu_wddm_submit_packet *packet = &adapter->graphics_queue[
            (adapter->graphics_queue_head + i) % OSVGPU_WDDM_SUBMIT_QUEUE_SIZE];
        if (packet->diagnostic_kind == OSVGPU_WDDM_VIRTUAL_KIND &&
            packet->connections == block)
            status = STATUS_DEVICE_BUSY;
    }
    KeReleaseSpinLock(&adapter->graphics_submit_lock, old_irql);
    while (NT_SUCCESS(status) && block->count != 0) {
        osvgpu_wddm_compute_channel *state = &block->extra[block->count - 1u];
        /* USERD backing is allocated before the first registration RPC.
         * Its refusal leaves stage zero with a guest page still owned. */
        if (state->stage != 0 || state->userd_page != NULL ||
            (OSVGPU_INTERNAL_COMPUTE_HANDLE_REUSE && state->channel_handle != 0))
            status = osvgpu_wddm_destroy_channel(process, state);
        if (NT_SUCCESS(status))
            --block->count;
    }
    if (!NT_SUCCESS(status))
        return status;
    RemoveEntryList(&block->link);
    ExFreePoolWithTag(block, OSVGPU_WDDM_CONTEXT_TAG);
    return STATUS_SUCCESS;
}

/* A CUDA context's `others` other connections: for each, a channel in the TSG
 * of the process's virtual channel, set up as that channel is (pages, aliases
 * in the space, the channel, schedule, work token, ADA_COMPUTE_A, ADA_A) and
 * with the compute object bound on subchannel 1 (card #600), which the
 * library's segments use without a SET_OBJECT. On a failure the channels made
 * so far are freed again. Under escape_mutex, with the process's channel
 * ready. */
static NTSTATUS osvgpu_wddm_nvumd_open_connections(osvgpu_wddm_process *process,
    ULONG others, osvgpu_wddm_nvumd_connections **result)
{
    osvgpu_wddm_adapter *adapter = process->adapter;
    const osvgpu_wddm_compute_channel *zero = &process->virtual_channel;
    NTSTATUS status = STATUS_SUCCESS;

    *result = NULL;
    if (others == 0)
        return STATUS_SUCCESS;
    if (others > OSVGPU_NVUMD_CONTEXT_MAX_OTHERS ||
        !osvgpu_wddm_virtual_channel_ready(zero))
        return STATUS_INVALID_PARAMETER;
    osvgpu_wddm_nvumd_connections *block = ExAllocatePool2(
        POOL_FLAG_NON_PAGED, sizeof(*block), OSVGPU_WDDM_CONTEXT_TAG);
    if (block == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    RtlZeroMemory(block, sizeof(*block));
    block->others = others;
    InsertTailList(&process->nvumd_connections, &block->link);
    for (ULONG k = 0; k < others && NT_SUCCESS(status); ++k) {
        osvgpu_wddm_compute_channel *state = &block->extra[k];
        /* Eight handles a channel, nine with its copy object (card #606),
         * none given back (compute_handle). */
        if (adapter->compute_handle_sequence > 0xffffu - 9u) {
            status = STATUS_INSUFFICIENT_RESOURCES;
            break;
        }
        state->vas_handle = zero->vas_handle;
        state->tsg_handle = zero->tsg_handle;
        state->share_handle = zero->share_handle;
        state->channel_handle = osvgpu_wddm_compute_handle(adapter);
        state->class_handle = osvgpu_wddm_compute_handle(adapter);
        state->graphics_handle = osvgpu_wddm_compute_handle(adapter);
        state->userd_handle = osvgpu_wddm_compute_handle(adapter);
        state->gpfifo_handle = osvgpu_wddm_compute_handle(adapter);
        state->gpfifo_virtual_handle = osvgpu_wddm_compute_handle(adapter);
        state->push_handle = osvgpu_wddm_compute_handle(adapter);
        state->push_virtual_handle = osvgpu_wddm_compute_handle(adapter);
        block->count = k + 1u;
        status = osvgpu_wddm_setup_compute_state(adapter, state);
        if (NT_SUCCESS(status))
            status = osvgpu_wddm_bind_virtual_compute(adapter, state);
    }
    if (NT_SUCCESS(status)) {
        *result = block;
        return STATUS_SUCCESS;
    }
    /* What could not be freed stays listed, and keeps the TSG. */
    (void)osvgpu_wddm_nvumd_close_connections(process, block);
    return status;
}

/* Every block a context left: one whose free failed when it went. */
static NTSTATUS osvgpu_wddm_nvumd_close_left(osvgpu_wddm_process *process)
{
    while (!IsListEmpty(&process->nvumd_connections)) {
        const NTSTATUS status = osvgpu_wddm_nvumd_close_connections(process,
            CONTAINING_RECORD(process->nvumd_connections.Flink,
                osvgpu_wddm_nvumd_connections, link));
        if (!NT_SUCCESS(status))
            return status;
    }
    return STATUS_SUCCESS;
}
#endif

static NTSTATUS osvgpu_wddm_destroy_virtual_channel(osvgpu_wddm_process *process)
{
    osvgpu_wddm_compute_channel *state = &process->virtual_channel;
    if (state->object_stage == 0 && state->stage == 0)
        return STATUS_SUCCESS;
#if OSVGPU_INTERNAL_NVUMD_CONNECTIONS
    /* Channels of the TSG go before it. */
    const NTSTATUS left = osvgpu_wddm_nvumd_close_left(process);
    if (!NT_SUCCESS(left))
        return left;
#endif
    return osvgpu_wddm_destroy_channel(process, state);
}
#endif

#ifdef OSVGPU_WDDM_REPLAY_PRESENT
#undef osvgpu_wddm_free_gpu_backing
#define osvgpu_wddm_free_gpu_backing test_isolated_free_gpu_backing
#endif
#ifndef OSVGPU_WDDM_REPLAY_STOP
static NTSTATUS osvgpu_wddm_free_gpu_backing_impl(
    osvgpu_wddm_adapter *adapter, osvgpu_wddm_allocation *allocation)
{
    osvgpu_free_object object = {0};
    ULONG sequence;
    NTSTATUS status = STATUS_SUCCESS;

    if (adapter->rpc_poisoned)
        return STATUS_DEVICE_PROTOCOL_ERROR;
    status = osvgpu_wddm_drop_compute_alias(adapter, allocation);
    if (!NT_SUCCESS(status))
        return status;
    object.h_client = 0xc1d00001u;
    object.h_parent = 0xc1d10001u;
    if (allocation->virtual_reserved) {
        object.h_object = allocation->virtual_handle;
        sequence = osvgpu_wddm_next_rpc_sequence(adapter);
        if (osvgpu_encode_free_object(adapter->message_page, PAGE_SIZE,
                &object, sequence) != OSVGPU_OK)
            return STATUS_DATA_ERROR;
        KeMemoryBarrier();
        if (allocation->gpu_virtual_address)
            osvgpu_wddm_va_event(adapter, allocation, OSVGPU_VA_FREE);
        status = osvgpu_wddm_rpc_exchange(adapter, OSVGPU_FN_FREE,
            OSVGPU_FREE_MESSAGE, sequence);
        if (!NT_SUCCESS(status))
            return status;
        allocation->virtual_reserved = FALSE;
        allocation->virtual_handle = 0;
        allocation->gpu_virtual_address = 0;
    }
#if OSVGPU_INTERNAL_NVUMD_BIG_ALLOC
    for (ULONG i = RTL_NUMBER_OF(allocation->extra_memory); i > 0; --i) {
        ULONG handle = allocation->extra_memory[i - 1];
        if (!handle)
            continue;
        if (i <= allocation->extra_registered) {
            status = osvgpu_wddm_free_rm_object(adapter, object.h_parent, handle);
            if (!NT_SUCCESS(status))
                return status;
            --allocation->extra_registered;
        }
        osvgpu_wddm_release_resource_handle(&adapter->resource_handles, handle & 0xffffu);
        allocation->extra_memory[i - 1] = 0;
    }
#endif
    if (allocation->memory_registered) {
        object.h_object = allocation->memory_handle;
        sequence = osvgpu_wddm_next_rpc_sequence(adapter);
        if (osvgpu_encode_free_object(adapter->message_page, PAGE_SIZE,
                &object, sequence) != OSVGPU_OK)
            return STATUS_DATA_ERROR;
        KeMemoryBarrier();
        status = osvgpu_wddm_rpc_exchange(adapter, OSVGPU_FN_FREE,
            OSVGPU_FREE_MESSAGE, sequence);
        if (!NT_SUCCESS(status))
            return status;
        allocation->memory_registered = FALSE;
        allocation->memory_handle = 0;
    }
    if (allocation->handle_suffix) {
        osvgpu_wddm_release_resource_handle(&adapter->resource_handles,
            allocation->handle_suffix);
        allocation->handle_suffix = 0;
    }
    return status;
}

static NTSTATUS osvgpu_wddm_free_gpu_backing(
    osvgpu_wddm_adapter *adapter, osvgpu_wddm_allocation *allocation)
{
#if OSVGPU_INTERNAL_NVUMD_SUBMIT_GUARD
    if (allocation->nvumd) {
        /* DestroyAllocation and UnmapApertureSegment share this release.
         * Neither the backing nor its host handle is device-specific. */
        KIRQL irql;
        KeAcquireSpinLock(&adapter->graphics_submit_lock, &irql);
        ++adapter->nvumd_pending_releases;
        KeReleaseSpinLock(&adapter->graphics_submit_lock, irql);
        NTSTATUS status = osvgpu_wddm_free_gpu_backing_impl(adapter, allocation);
        KeAcquireSpinLock(&adapter->graphics_submit_lock, &irql);
        --adapter->nvumd_pending_releases;
        KeReleaseSpinLock(&adapter->graphics_submit_lock, irql);
        return status;
    }
#endif
    return osvgpu_wddm_free_gpu_backing_impl(adapter, allocation);
}

#endif
#ifdef OSVGPU_WDDM_REPLAY_PRESENT
#undef osvgpu_wddm_free_gpu_backing
#define osvgpu_wddm_free_gpu_backing replay_free_gpu_backing
#endif

#if !defined(OSVGPU_WDDM_REPLAY) || !defined(osvgpu_wddm_release_allocation_backing)
static VOID osvgpu_wddm_release_allocation_backing(
    osvgpu_wddm_allocation *allocation)
{
    if (allocation == NULL || allocation->backing_mdl == NULL)
        return;
    osvgpu_wddm_release_pfn_tables(allocation);
    if (allocation->owns_backing_pages) {
        if (allocation->backing_system_address != NULL)
            MmUnmapLockedPages(allocation->backing_system_address,
                               allocation->backing_mdl);
        MmFreePagesFromMdl(allocation->backing_mdl);
        ExFreePool(allocation->backing_mdl);
    } else {
        MmUnlockPages(allocation->backing_mdl);
        IoFreeMdl(allocation->backing_mdl);
    }
    allocation->backing_mdl = NULL;
    allocation->backing_system_address = NULL;
}
#endif

/* Stop has drained CPU consumers. Reclaim private backing after a root FREE
 * or an individually acknowledged unmap. An active/uncertain submission can
 * still reference these pages, even after its OS fence has been dropped.
 * Remove abandons what remains: the pages, MDL and PFN tables stay
 * allocated like other host-visible pages; only the descriptor goes. */
static ULONG osvgpu_wddm_release_private_backing(osvgpu_wddm_adapter *adapter,
    osvgpu_wddm_allocation **slot, BOOLEAN client_freed, BOOLEAN remove)
{
    osvgpu_wddm_allocation *allocation = *slot;
    BOOLEAN abandoned = FALSE;
    if (allocation == NULL)
        return 0;
    if (!client_freed &&
        (adapter->graphics_restart_blocked || adapter->bar0 == NULL ||
         adapter->message_page == NULL ||
         !NT_SUCCESS(osvgpu_wddm_free_gpu_backing(adapter, allocation)))) {
        if (!remove)
            return 0;
        abandoned = TRUE;
    }
    *slot = NULL;
    if (!abandoned)
        osvgpu_wddm_release_allocation_backing(allocation);
    allocation->magic = 0;
    ExFreePoolWithTag(allocation, OSVGPU_WDDM_ALLOCATION_TAG);
    return abandoned;
}

static VOID osvgpu_wddm_release_private_backings(osvgpu_wddm_adapter *adapter,
    BOOLEAN remove)
{
    BOOLEAN client_freed = FALSE;
    ULONG abandoned = 0;
#if OSVGPU_INTERNAL_SAME_BOOT_ADOPT
    client_freed = adapter->adopt_client_freed;
#endif
    ExAcquireFastMutex(&adapter->escape_mutex);
    abandoned += osvgpu_wddm_release_private_backing(adapter,
        &adapter->texture_backing, client_freed, remove);
#if OSVGPU_SPIRV_RENDER_PASS_ENABLED
    abandoned += osvgpu_wddm_release_private_backing(adapter,
        &adapter->resolve_backing, client_freed, remove);
#endif
    for (ULONG i = 0; i < RTL_NUMBER_OF(adapter->nvenc_buffers); ++i)
        abandoned += osvgpu_wddm_release_private_backing(adapter,
            &adapter->nvenc_buffers[i], client_freed, remove);
    osvgpu_wddm_escape_unlock(adapter);
    if (abandoned)
        osvgpu_wddm_record_qword(L"PrivateBackingAbandonedTrace", abandoned);
}

/* Caller holds escape_mutex at PASSIVE_LEVEL. Failed published backing is
 * retained and never replayed: a timed-out host RPC may still own its PFNs. */
#if !defined(OSVGPU_WDDM_REPLAY) || !defined(osvgpu_wddm_prepare_internal_backing)
static NTSTATUS osvgpu_wddm_prepare_internal_backing(osvgpu_wddm_adapter *adapter,
    SIZE_T bytes, osvgpu_wddm_allocation **backing, NTSTATUS *backing_status)
{
    if (*backing) return *backing_status;
    if (adapter->rpc_poisoned || !adapter->message_page)
        return STATUS_DEVICE_NOT_READY;
    osvgpu_wddm_allocation *a = ExAllocatePool2(POOL_FLAG_NON_PAGED,
        sizeof(*a), OSVGPU_WDDM_ALLOCATION_TAG);
    if (!a) return STATUS_INSUFFICIENT_RESOURCES;
    PHYSICAL_ADDRESS low = {0}, high, skip = {0};
    high.QuadPart = MAXLONGLONG;
    a->backing_mdl = MmAllocatePagesForMdl(low, high, skip, bytes);
    a->owns_backing_pages = TRUE;
    if (!a->backing_mdl || MmGetMdlByteCount(a->backing_mdl) < bytes)
        goto no_backing;
    __try {
        a->backing_system_address = MmMapLockedPagesSpecifyCache(a->backing_mdl,
            KernelMode, MmCached, NULL, FALSE, NormalPagePriority);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        a->backing_system_address = NULL;
    }
    if (!a->backing_system_address)
        goto no_backing;
    RtlZeroMemory(a->backing_system_address, bytes);
    a->magic = OSVGPU_WDDM_ALLOCATION_MAGIC;
    a->page_count = (ULONG)(bytes / PAGE_SIZE);
    a->desc.allocation_bytes = bytes;
    *backing_status = osvgpu_wddm_allocate_gpu_backing(adapter, a);
    if (NT_SUCCESS(*backing_status) &&
        (a->gpu_virtual_address > (1ull << 40) - bytes))
        *backing_status = STATUS_NOT_SUPPORTED;
    *backing = a;
    return *backing_status;

no_backing:
    osvgpu_wddm_release_allocation_backing(a);
    ExFreePoolWithTag(a, OSVGPU_WDDM_ALLOCATION_TAG);
    return STATUS_INSUFFICIENT_RESOURCES;
}
#endif

#if !defined(OSVGPU_WDDM_REPLAY) || !defined(osvgpu_wddm_prepare_texture_backing)
NTSTATUS osvgpu_wddm_prepare_texture_backing(osvgpu_wddm_adapter *adapter)
{
    const SIZE_T bytes = (sizeof(struct osvgpu_texture_pools) + PAGE_SIZE - 1) &
        ~((SIZE_T)PAGE_SIZE - 1);
    return osvgpu_wddm_prepare_internal_backing(adapter, bytes,
        &adapter->texture_backing, &adapter->texture_backing_status);
}
#endif

static NTSTATUS osvgpu_wddm_upload_texture_pool(osvgpu_wddm_adapter *adapter,
    const VOID *pool, SIZE_T bytes)
{
    const osvgpu_wddm_allocation *backing = adapter->texture_backing;
    if (!backing || !NT_SUCCESS(adapter->texture_backing_status) ||
        !backing->owns_backing_pages || !backing->backing_system_address ||
        !backing->gpu_virtual_address || bytes > backing->desc.allocation_bytes)
        return STATUS_DEVICE_NOT_READY;
    RtlCopyMemory(backing->backing_system_address, pool, bytes);
    KeMemoryBarrier();
    return STATUS_SUCCESS;
}

/* Private staging entry. A future submit caller must serialize with ordinary
 * graphics work, wait for prior pool readers and hold the source allocations
 * through the consuming fence. This entry does not queue GPU work. */
NTSTATUS osvgpu_wddm_stage_grass_texture_pool(osvgpu_wddm_adapter *adapter,
    UINT features, const struct osvgpu_draw_textures *textures,
    const struct osvgpu_draw_allocation *views, SIZE_T view_count, UINT target,
    UINT coverage_index, const struct osvgpu_buffer_view *coverage_view,
    UINT random_index, const struct osvgpu_texture_sampler *point,
    struct osvgpu_texture_pools *ordinary, struct osvgpu_grass_texture_pools *grass,
    ULONG *bindings, SIZE_T binding_capacity)
{
    C_ASSERT(sizeof(struct osvgpu_grass_texture_pools) <=
        ((sizeof(struct osvgpu_texture_pools) + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1)));
    if (!views || coverage_index >= view_count || random_index >= view_count ||
        coverage_index == target || random_index == target ||
        !bindings || binding_capacity < OSVGPU_TEXTURE_POOL_BIND_WORDS ||
        osvgpu_texture_pools_build(textures, views, view_count, target, ordinary) ||
        osvgpu_grass_texture_pools_build(features, ordinary, &views[coverage_index],
            coverage_view, &views[random_index], point, grass))
        return STATUS_INVALID_PARAMETER;
    NTSTATUS status = osvgpu_wddm_prepare_texture_backing(adapter);
    if (!NT_SUCCESS(status))
        return status;
    uint32_t methods[OSVGPU_TEXTURE_POOL_BIND_WORDS];
    if (osvgpu_grass_texture_pool_bind(adapter->texture_backing->gpu_virtual_address,
        methods, RTL_NUMBER_OF(methods)))
        return STATUS_INVALID_PARAMETER;
    status = osvgpu_wddm_upload_texture_pool(adapter, grass, sizeof(*grass));
    if (NT_SUCCESS(status))
        RtlCopyMemory(bindings, methods, sizeof(methods));
    return status;
}

#if !defined(OSVGPU_WDDM_REPLAY) || !defined(osvgpu_wddm_record_allocation_rpc)
static VOID osvgpu_wddm_record_allocation_rpc(
    NTSTATUS status, const ULONG header[8], ULONGLONG indices,
    BOOLEAN poisoned)
{
    ULONG i;
    PWSTR names[] = {L"CreateAllocationRpcHeader0Trace",
        L"CreateAllocationRpcHeader1Trace", L"CreateAllocationRpcHeader2Trace",
        L"CreateAllocationRpcHeader3Trace"};
    osvgpu_wddm_record_qword(L"CreateAllocationPrePublishStatusTrace",
                             STATUS_SUCCESS);
    osvgpu_wddm_record_qword(L"CreateAllocationPrePublishReasonTrace", 0);
    osvgpu_wddm_record_qword(L"CreateAllocationGpuBackingStatusTrace", status);
    osvgpu_wddm_record_qword(L"CreateAllocationRpcPoisonedTrace", poisoned);
    osvgpu_wddm_record_qword(L"CreateAllocationRpcIndicesTrace", indices);
    for (i = 0; i < RTL_NUMBER_OF(names); ++i)
        osvgpu_wddm_record_qword(names[i], (ULONGLONG)header[i * 2] |
            ((ULONGLONG)header[i * 2 + 1] << 32));
}
#endif

#ifdef OSVGPU_OFFLINE_PROGRAM_CALLBACK_CHECK
#include "osvgpu_wddm_program.inc"
#endif

/* Classic informational event controlled by DxgkDdiControlEtwLogging.
 * IDs are driver-load-local counters. No addresses or opaque runtime handles leave
 * the driver in this event. A zero allocation ID denotes an unknown operand. */
enum osvgpu_wddm_allocation_operation {
    OSVGPU_ALLOCATION_CREATE = 1,
    OSVGPU_ALLOCATION_OPEN_ENTRY,
    OSVGPU_ALLOCATION_OPEN_RESULT,
    OSVGPU_ALLOCATION_CLOSE_ENTRY,
    OSVGPU_ALLOCATION_CLOSE_RESULT,
};

typedef struct osvgpu_wddm_allocation_event {
    ULONGLONG call_id, device_id, allocation_id;
    ULONG version, operation, pid, tid, status, count, index;
    ULONG input_flags, allocation_flags, backing_class, private_bytes;
    ULONG adapter_id;
} osvgpu_wddm_allocation_event;

C_ASSERT(sizeof(osvgpu_wddm_allocation_event) == 72);

static const GUID osvgpu_wddm_allocation_event_guid =
    {0x94c83253, 0x6dc6, 0x4860, {0xb5, 0xaf, 0xd4, 0x0b, 0x84, 0x68, 0xad, 0x3e}};

static ULONGLONG osvgpu_wddm_begin_allocation_trace(
    const osvgpu_wddm_adapter *adapter)
{
    if (!adapter || KeGetCurrentIrql() != PASSIVE_LEVEL ||
        !ReadAcquire(&osvgpu_wddm_informational_etw_enabled) ||
        !adapter->dxgk.DxgkCbLogEtwEvent)
        return 0;
    return InterlockedIncrement64(&osvgpu_wddm_allocation_trace_sequence);
}

static void osvgpu_wddm_emit_allocation_trace(const osvgpu_wddm_adapter *adapter,
    ULONGLONG call_id, const osvgpu_wddm_device *device, ULONG operation,
    NTSTATUS status, ULONG count, ULONG index, ULONG input_flags,
    ULONG private_bytes, const osvgpu_wddm_allocation *allocation)
{
    if (!call_id)
        return;
    osvgpu_wddm_allocation_event event = {
        .call_id = call_id, .device_id = device ? device->trace_id : 0,
        .version = 2, .operation = operation,
        .adapter_id = adapter->source_address_trace_id,
        .pid = (ULONG)(ULONG_PTR)PsGetCurrentProcessId(),
        .tid = (ULONG)(ULONG_PTR)PsGetCurrentThreadId(),
        .status = (ULONG)status, .count = count, .index = index,
        .input_flags = input_flags, .private_bytes = private_bytes,
    };
    if (allocation && allocation->trace_id) {
        event.allocation_id = allocation->trace_id;
        event.allocation_flags = allocation->trace_flags;
        /* 1 = retained producer pages, 2 = driver-owned pages. */
        event.backing_class = allocation->owns_backing_pages ? 2u : 1u;
    }
    adapter->dxgk.DxgkCbLogEtwEvent(&osvgpu_wddm_allocation_event_guid,
        1, sizeof(event), &event);
}

#if OSVGPU_INTERNAL_GPUMMU
/* Which NVIDIA 0x24E descriptors (nvumd_alloc.h) become a linear buffer, and
 * of what size: the two measured kinds (#596), page aligned, at most
 * OSVGPU_NVUMD_MAX_TOTAL_PAGES (1 GiB with OSVGPU_INTERNAL_NVUMD_BIG_ALLOC). Reads only the kernel copy. */
static BOOLEAN osvgpu_wddm_nvumd_alloc_admit(const unsigned char *copy,
                                             unsigned int *kind, unsigned long long *bytes)
{
    *kind = 0;
    *bytes = 0;
    if (osvgpu_nvumd_alloc_parse(copy, OSVGPU_NVUMD_ALLOC_DESC_BYTES, kind, bytes)) {
#if (OSVGPU_DIAGNOSTIC_NVESC_DISCOVER || OSVGPU_INTERNAL_NVDEC_KIND80) && OSVGPU_NVUMD_ALLOC_KIND80_609
        /* Cards #594/#609: kind 0x80 with its size GUESSED
         * from the u32 at 0x30 (nvumd_alloc.h); driver pages as kind 0x800. */
        if (osvgpu_nvumd_alloc_parse_kind80(copy, OSVGPU_NVUMD_ALLOC_DESC_BYTES, bytes) == 0) {
            *kind = OSVGPU_NVUMD_ALLOC_KIND_PROVISIONAL_80;
            /* 609/3: back it with 1 MiB (guess, nvumd_alloc.h); trace the
             * u32 at 0x30 and the backing actually given. */
            osvgpu_wddm_record_qword(L"CreateAllocationNvumdKind80FieldTrace", *bytes);
            if ((*bytes & (PAGE_SIZE - 1u)) != 0)
                return FALSE;
            *bytes = OSVGPU_NVUMD_ALLOC_KIND80_BACKING_BYTES;
            osvgpu_wddm_record_qword(L"CreateAllocationNvumdKind80BytesTrace", *bytes);
        } else
#endif
        {
            /* Trace only (card #609): the kind of the last refused
             * descriptor (0 if its header was bad). */
            osvgpu_wddm_record_qword(L"CreateAllocationNvumdRefusedKindTrace", *kind);
            return FALSE;
        }
    }
    if ((*bytes & (PAGE_SIZE - 1u)) != 0)
        return FALSE;
    if (*bytes > (ULONGLONG)OSVGPU_NVUMD_MAX_TOTAL_PAGES * PAGE_SIZE) {
        /* Trace only (card #607): the byte count of an over-size refusal. */
        osvgpu_wddm_record_qword(L"CreateAllocationNvumdRefusedBytesTrace", *bytes);
        return FALSE;
    }
    return TRUE;
}
#endif

#if OSVGPU_INTERNAL_NVUMD_SUBMIT_GUARD
static void osvgpu_wddm_block_caller_devices(osvgpu_wddm_adapter *adapter)
{
    PEPROCESS caller = PsGetCurrentProcess();
    BOOLEAN matched = FALSE;
    KIRQL irql;
    KeAcquireSpinLock(&adapter->graphics_submit_lock, &irql);
    for (osvgpu_wddm_device *d = adapter->nvumd_devices; d; d = d->guard_next)
        if (caller && d->guard_caller == caller)
            matched = TRUE;
    for (osvgpu_wddm_device *d = adapter->nvumd_devices; d; d = d->guard_next)
        if (!matched || d->guard_caller == caller)
            d->allocation_refused = TRUE;
    KeReleaseSpinLock(&adapter->graphics_submit_lock, irql);
}
#endif

/* Site IDs refer to the return sites on e47a7cc25. Preserve the last
 * matching outcome across unrelated allocations. */
static NTSTATUS osvgpu_wddm_allocation_site(BOOLEAN kind80, ULONG site, NTSTATUS status)
{
    if (kind80) {
        const ULONGLONG result = ((ULONGLONG)site << 32) | (ULONG)status;
        osvgpu_wddm_record_qword(L"CreateAllocationKind80SiteTrace", result);
        if (!NT_SUCCESS(status)) {
            static LONG failures;
            osvgpu_wddm_record_qword(L"CreateAllocationKind80FailureTrace", result);
            osvgpu_wddm_record_qword(L"CreateAllocationKind80FailuresTrace",
                (ULONG)InterlockedIncrement(&failures));
        }
    }
    return osvgpu_wddm_mode_result(1, status);
}

static NTSTATUS osvgpu_wddm_create_allocation_impl(
    HANDLE adapter_handle, INOUT_PDXGKARG_CREATEALLOCATION args)
{
    osvgpu_wddm_adapter *adapter = (osvgpu_wddm_adapter *)adapter_handle;
    DXGK_ALLOCATIONINFO *allocation_info;
    osvgpu_umd_resource_desc normalized_desc;
    osvgpu_umd_resource_desc *desc = &normalized_desc;
    osvgpu_wddm_primary_desc *primary_desc = NULL;
    osvgpu_wddm_allocation *allocation;
    osvgpu_wddm_resource *resource = NULL;
    ULONGLONG minimum_bytes;
    SIZE_T page_count;
    PMDL backing_mdl = NULL;
    PVOID backing_system_address = NULL;
    NTSTATUS status;
    BOOLEAN created_resource = FALSE;
    BOOLEAN owns_backing_pages = FALSE;
    /* NVIDIA's CUDA allocation descriptor (card #596); system: pSystemMem pages. */
    BOOLEAN kind80 = FALSE;
    BOOLEAN nvumd = FALSE;
    BOOLEAN nvumd_system = FALSE;
    ULONG rpc_header[8];
    ULONGLONG rpc_indices;
    BOOLEAN rpc_poisoned;

    osvgpu_wddm_record_qword(L"AllocationCallbackSequenceCreateTrace",
        (ULONG)InterlockedIncrement(&osvgpu_wddm_allocation_callback_sequence));
    osvgpu_wddm_record_qword(L"CreateAllocationCallCountTrace",
        (ULONG)InterlockedIncrement(&osvgpu_wddm_create_allocation_call_count));
    osvgpu_wddm_record_qword(L"CreateAllocationAdapterTrace",
                             adapter != NULL ? 1u : 0u);
    osvgpu_wddm_record_qword(L"CreateAllocationArgsTrace",
                             args != NULL ? 1u : 0u);
    if (args != NULL) {
        osvgpu_wddm_record_qword(L"CreateAllocationPrivateSizeTrace",
                                 args->PrivateDriverDataSize);
        osvgpu_wddm_record_qword(L"CreateAllocationFlagsTrace", args->Flags.Value);
        osvgpu_wddm_record_qword(L"CreateAllocationCountTrace", args->NumAllocations);
        osvgpu_wddm_record_qword(L"CreateAllocationResourceTrace",
                                 args->hResource != NULL ? 1u : 0u);
        osvgpu_wddm_record_qword(L"CreateAllocationInfoArrayTrace",
                                 args->pAllocationInfo != NULL ? 1u : 0u);
    }
#if OSVGPU_DIAGNOSTIC_NVESC_DISCOVER
    /* Use the KMD private-data copy. A short payload can still identify its
     * kind, including when the later exact-length check rejects it. */
    if (args && args->NumAllocations && args->pAllocationInfo) {
        const DXGK_ALLOCATIONINFO *info = &args->pAllocationInfo[0];
        if (info->pPrivateDriverData && info->PrivateDriverDataSize >=
                OSVGPU_NVUMD_ALLOC_KIND_OFFSET + sizeof(ULONG)) {
            const UCHAR *data = info->pPrivateDriverData;
            ULONG magic, kind;
            RtlCopyMemory(&magic, data, sizeof(magic));
            RtlCopyMemory(&kind, data + OSVGPU_NVUMD_ALLOC_KIND_OFFSET, sizeof(kind));
            kind80 = magic == OSVGPU_NVUMD_SIGNATURE && kind == OSVGPU_NVUMD_ALLOC_KIND_PROVISIONAL_80;
            if (kind80) {
                static LONG calls;
                osvgpu_wddm_record_qword(L"CreateAllocationKind80CallsTrace",
                    (ULONG)InterlockedIncrement(&calls));
            }
        }
    }
#endif
    if (adapter == NULL || args == NULL || args->NumAllocations != 1 ||
        args->pAllocationInfo == NULL)
        return osvgpu_wddm_allocation_site(kind80, 12317, STATUS_INVALID_PARAMETER);
    allocation_info = &args->pAllocationInfo[0];
    RtlZeroMemory(&normalized_desc, sizeof(normalized_desc));
    osvgpu_wddm_record_qword(L"CreateAllocationInfoPrivateSizeTrace",
                             allocation_info->PrivateDriverDataSize);
    osvgpu_wddm_record_qword(L"CreateAllocationInfoPrivateTrace",
                             allocation_info->pPrivateDriverData != NULL ? 1u : 0u);
    if (allocation_info->pPrivateDriverData != NULL &&
        allocation_info->PrivateDriverDataSize >= sizeof(ULONG)) {
        ULONG private_magic = *(ULONG *)allocation_info->pPrivateDriverData;
        if ((private_magic == OSVGPU_WDDM_PRIMARY_MAGIC ||
             private_magic == OSVGPU_WDDM_STANDARD_MAGIC) &&
            allocation_info->PrivateDriverDataSize == sizeof(*primary_desc)) {
            ULONG bytes;
            primary_desc = allocation_info->pPrivateDriverData;
            const BOOLEAN typed_primary = private_magic == OSVGPU_WDDM_PRIMARY_MAGIC &&
                (osvgpu_hdr_scanout_format(primary_desc->format) ||
                 (OSVGPU_INTERNAL_DESKTOP_DUPLICATION &&
                  primary_desc->format == OSVGPU_DXGI_FORMAT_RGBA16_FLOAT));
            const ULONG texel_bytes = typed_primary ? osvgpu_color_texel_bytes(primary_desc->format) : 4;
            if (primary_desc->version != OSVGPU_WDDM_PRIMARY_VERSION ||
                primary_desc->size != sizeof(*primary_desc) ||
                primary_desc->width == 0 || primary_desc->height == 0 ||
                primary_desc->pitch <
                    (ULONGLONG)primary_desc->width * texel_bytes ||
                (typed_primary && (primary_desc->pitch % texel_bytes)) ||
                (!typed_primary && !OSVGPU_ESCAPE_FORMAT_IS_RGBA8(primary_desc->format)) ||
                primary_desc->gpu_virtual_address != 0 ||
                primary_desc->height > MAXULONG / primary_desc->pitch)
                return osvgpu_wddm_allocation_site(kind80, 12340, STATUS_INVALID_PARAMETER);
            bytes = primary_desc->pitch * primary_desc->height;
            if (bytes > MAXULONG - (PAGE_SIZE - 1u))
                return osvgpu_wddm_allocation_site(kind80, 12343, STATUS_INVALID_PARAMETER);
            bytes = (bytes + PAGE_SIZE - 1u) & ~(PAGE_SIZE - 1u);
            if (typed_primary && primary_desc->allocation_bytes != bytes)
                return osvgpu_wddm_mode_result(1, STATUS_INVALID_PARAMETER);
            normalized_desc.magic = OSVGPU_UMD_RESOURCE_MAGIC;
            normalized_desc.version = OSVGPU_UMD_RESOURCE_VERSION;
            normalized_desc.size = sizeof(normalized_desc);
            normalized_desc.width = primary_desc->width;
            normalized_desc.height = primary_desc->height;
            normalized_desc.pitch = primary_desc->pitch;
            normalized_desc.format = primary_desc->format;
            normalized_desc.allocation_bytes = bytes;
            owns_backing_pages = TRUE;
        } else if (private_magic == OSVGPU_UMD_RESOURCE_MAGIC &&
                   allocation_info->PrivateDriverDataSize == sizeof(*desc)) {
            RtlCopyMemory(&normalized_desc,
                          allocation_info->pPrivateDriverData,
                          sizeof(normalized_desc));
#if OSVGPU_INTERNAL_GPUMMU
        } else if (private_magic == OSVGPU_NVUMD_SIGNATURE) {
            /* A linear buffer of the size the descriptor names. Its pages are
             * bound at MapApertureSegment like a section-backed surface: VidMm's
             * own pages, or with ExistingSysMem the caller's pSystemMem pages,
             * which VidMm probes and locks. The descriptor is not written back. */
            unsigned char copy[OSVGPU_NVUMD_ALLOC_DESC_BYTES];
            unsigned int kind = 0;
            unsigned long long bytes = 0;
            if (allocation_info->PrivateDriverDataSize != sizeof(copy) || !args->Flags.Resource)
                return osvgpu_wddm_allocation_site(kind80, 12369, STATUS_INVALID_PARAMETER);
            RtlCopyMemory(copy, allocation_info->pPrivateDriverData, sizeof(copy));
            if (!osvgpu_wddm_nvumd_alloc_admit(copy, &kind, &bytes))
                return osvgpu_wddm_allocation_site(kind80, 12372, STATUS_INVALID_PARAMETER);
            normalized_desc.magic = OSVGPU_UMD_RESOURCE_MAGIC;
            normalized_desc.version = OSVGPU_UMD_RESOURCE_VERSION;
            normalized_desc.size = sizeof(normalized_desc);
            normalized_desc.width = (ULONG)bytes;
            normalized_desc.height = 1;
            normalized_desc.pitch = (ULONG)bytes;
            normalized_desc.flags = OSVGPU_UMD_RESOURCE_BUFFER;
            normalized_desc.allocation_bytes = (ULONG)bytes;
            nvumd = TRUE;
            nvumd_system = kind == OSVGPU_NVUMD_ALLOC_KIND_SYSTEM;
            osvgpu_wddm_record_qword(L"CreateAllocationNvumdTrace",
                ((ULONGLONG)kind << 32) | (bytes / PAGE_SIZE));
#endif
        } else {
            return osvgpu_wddm_allocation_site(kind80, 12387, STATUS_INVALID_PARAMETER);
        }
    } else {
        return osvgpu_wddm_allocation_site(kind80, 12390, STATUS_INVALID_PARAMETER);
    }
    if (allocation_info->PrivateDriverDataSize >= sizeof(*desc) &&
        !owns_backing_pages) {
        osvgpu_wddm_record_qword(L"CreateAllocationDescMagicTrace", desc->magic);
        osvgpu_wddm_record_qword(L"CreateAllocationDescVersionTrace", desc->version);
        osvgpu_wddm_record_qword(L"CreateAllocationDescSizeTrace", desc->size);
        osvgpu_wddm_record_qword(L"CreateAllocationDescDimensionsTrace",
            ((ULONGLONG)desc->width << 32) | desc->height);
        osvgpu_wddm_record_qword(L"CreateAllocationDescPitchTrace", desc->pitch);
        osvgpu_wddm_record_qword(L"CreateAllocationDescBytesTrace",
                                 desc->allocation_bytes);
    }
#if OSVGPU_INTERNAL_D3D12
    /* Normalize the D3D12 wire tag before common buffer validation. */
    const BOOLEAN write_combined = desc->version == OSVGPU_UMD_RESOURCE_WRITE_COMBINE_VERSION;
    if (write_combined) {
        if (owns_backing_pages || !desc->user_address ||
            desc->flags != OSVGPU_UMD_RESOURCE_BUFFER || desc->format ||
            desc->height != 1 || desc->width != desc->allocation_bytes ||
            desc->pitch != desc->allocation_bytes)
            return osvgpu_wddm_allocation_site(kind80, 12411, STATUS_INVALID_PARAMETER);
        desc->version = OSVGPU_UMD_RESOURCE_VERSION;
    }
#endif
    /* A linear Vulkan array enters as a BUFFER with one plane per row.
     * Check the plane range before handing the flat allocation to existing
     * buffer operations. The ICD adds no new copy command. */
    if (OSVGPU_INTERNAL_FULL_CUBE_BACKING && !owns_backing_pages &&
        desc->version == OSVGPU_UMD_RESOURCE_VERSION &&
        desc->flags == OSVGPU_UMD_RESOURCE_BUFFER && !desc->format &&
        desc->height > 1 && desc->height <= OSVGPU_UMD_MAX_LINEAR_ARRAY_LAYERS &&
        desc->width && desc->width == desc->pitch) {
        const ULONGLONG bytes = (ULONGLONG)desc->pitch * desc->height;
        if (((bytes + PAGE_SIZE - 1u) & ~(ULONGLONG)(PAGE_SIZE - 1u)) !=
            desc->allocation_bytes)
            return osvgpu_wddm_allocation_site(kind80, 12426, STATUS_INVALID_PARAMETER);
        normalized_desc.width = desc->allocation_bytes;
        normalized_desc.height = 1;
        normalized_desc.pitch = desc->allocation_bytes;
    }
#if OSVGPU_INTERNAL_PLANE_VIEWS
    struct osvgpu_plane_span plane;
    const ULONG first_format = osvgpu_plane_view_format(desc->format);
    const BOOLEAN plane_storage = !desc->flags && !owns_backing_pages &&
        osvgpu_plane_span(desc->format, first_format, desc->width, desc->height, &plane) &&
        desc->pitch == plane.pitch && desc->allocation_bytes == plane.total;
#endif
    if (desc->magic != OSVGPU_UMD_RESOURCE_MAGIC ||
        !osvgpu_umd_resource_version_valid(desc) ||
        desc->size != sizeof(*desc) || desc->width == 0 || desc->height == 0 ||
        desc->pitch == 0 ||
        !(
#if OSVGPU_INTERNAL_PLANE_VIEWS
          plane_storage ||
#endif
          (desc->flags == 0 && osvgpu_color_texel_bytes(desc->format) &&
           (!owns_backing_pages ||
            (primary_desc && primary_desc->magic == OSVGPU_WDDM_PRIMARY_MAGIC &&
             (osvgpu_hdr_scanout_format(desc->format) ||
              (OSVGPU_INTERNAL_DESKTOP_DUPLICATION && desc->format == OSVGPU_DXGI_FORMAT_RGBA16_FLOAT))) ||
            (!osvgpu_color_is_offscreen_float(desc->format) &&
                                   !osvgpu_bgrx8_format(desc->format) &&
                                   !osvgpu_byte_color_format(desc->format)))) ||
          ((desc->flags & OSVGPU_UMD_RESOURCE_TILED_MIPS) &&
           (osvgpu_color_texel_bytes(desc->format) ||
            (OSVGPU_SPIRV_OPTIMAL_RGBA8_TARGET_ENABLED && osvgpu_rgba8_is_srgb(desc->format) &&
             osvgpu_umd_mip_count(desc->flags) == 1) ||
            (((OSVGPU_SPIRV_OPTIMAL_16BIT_TARGET_ENABLED &&
               osvgpu_color_target_16bit(desc->format).texel_bytes) ||
              (OSVGPU_SPIRV_OPTIMAL_32BIT_TARGET_ENABLED &&
               osvgpu_color_target_32bit(desc->format).texel_bytes) ||
              (OSVGPU_SPIRV_OPTIMAL_PACKED_TARGET_ENABLED &&
               osvgpu_color_target_packed(desc->format).texel_bytes)) &&
             osvgpu_umd_mip_count(desc->flags) == 1) ||
            (OSVGPU_INTERNAL_VULKAN_OPTIMAL_COLOR && (desc->format == OSVGPU_ESCAPE_FORMAT_R8_UNORM ||
                (OSVGPU_INTERNAL_VULKAN_OPTIMAL_FORMATS && osvgpu_optimal_color_texel_bytes(desc->format)))))) ||
          ((!desc->flags || (OSVGPU_INTERNAL_TILED_RGBA32_1D &&
                            desc->flags == OSVGPU_UMD_RESOURCE_TILED_RGBA32_1D)) &&
           !owns_backing_pages && desc->format == OSVGPU_DXGI_FORMAT_RGBA32_FLOAT) ||
          (osvgpu_color_samples(desc->flags) > 1 &&
           !owns_backing_pages && osvgpu_4x_color_format(desc->format) &&
           (osvgpu_color_samples(desc->flags) == 4 || OSVGPU_INTERNAL_D3D_MSAA_EXTENDED) &&
           osvgpu_color_msaa_backing_matches(desc->format, desc->width, desc->height, desc->pitch,
               desc->allocation_bytes, osvgpu_color_samples(desc->flags))) ||
          (osvgpu_depth_samples(desc->flags) > 1 && !owns_backing_pages &&
           (desc->format == OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT ||
            (OSVGPU_INTERNAL_D3D_MSAA_EXTENDED && desc->format == OSVGPU_DXGI_FORMAT_D32_FLOAT) ||
            (OSVGPU_INTERNAL_D16_MSAA4 && desc->format == OSVGPU_DXGI_FORMAT_D16_UNORM)) &&
           osvgpu_depth_msaa_backing_matches(desc->format, desc->width, desc->height, desc->pitch,
               desc->allocation_bytes, osvgpu_depth_samples(desc->flags))) ||
          (desc->flags == OSVGPU_UMD_RESOURCE_DEPTH &&
           !owns_backing_pages &&
           osvgpu_depth_layout_matches(desc->format, desc->width, desc->height, desc->pitch,
                                       desc->allocation_bytes)) ||
          (osvgpu_bc_block_bytes(desc->format) && !owns_backing_pages) ||
          (desc->flags == OSVGPU_UMD_RESOURCE_BUFFER && desc->format == 0 &&
           desc->height == 1)) ||
        desc->allocation_bytes == 0 ||
        desc->pitch < (ULONGLONG)desc->width *
            (desc->flags == OSVGPU_UMD_RESOURCE_BUFFER ? 1u :
             (desc->flags == OSVGPU_UMD_RESOURCE_DEPTH ||
              osvgpu_depth_samples(desc->flags) > 1) ?
             osvgpu_depth_sample_bytes(desc->format) : osvgpu_color_texel_bytes(desc->format)))
        return osvgpu_wddm_allocation_site(kind80, 12477, STATUS_INVALID_PARAMETER);
    if (desc->flags == OSVGPU_UMD_RESOURCE_TILED_RGBA32_1D) {
        if (!OSVGPU_INTERNAL_TILED_RGBA32_1D || desc->format != OSVGPU_DXGI_FORMAT_RGBA32_FLOAT ||
            desc->version != OSVGPU_UMD_RESOURCE_VERSION ||
            !osvgpu_rgba32_1d_layout_matches(desc->width, desc->height, desc->pitch,
                desc->allocation_bytes))
            return osvgpu_wddm_allocation_site(kind80, 12483, STATUS_INVALID_PARAMETER);
    } else if (desc->format == OSVGPU_DXGI_FORMAT_RGBA32_FLOAT) {
        uint32_t pitch, bytes;
        if (desc->version != OSVGPU_UMD_RESOURCE_VERSION ||
            osvgpu_rgba32_float_pitch_layout(desc->width, desc->height, &pitch, &bytes) ||
            desc->pitch != pitch || desc->allocation_bytes != bytes)
            return osvgpu_wddm_allocation_site(kind80, 12489, STATUS_INVALID_PARAMETER);
    } else if (osvgpu_bc_block_bytes(desc->format)) {
        struct osvgpu_mip_layout layout;
        const BOOLEAN typed = (desc->flags & OSVGPU_UMD_RESOURCE_TILED_BC) != 0;
        if ((typed && !OSVGPU_INTERNAL_TYPED_BC) ||
            (!typed && desc->format == OSVGPU_DXGI_FORMAT_BC1_UNORM && !OSVGPU_INTERNAL_BC1_SRGB_SAMPLE) ||
            ((desc->flags & OSVGPU_UMD_RESOURCE_TILED_BC1_SRGB) && !OSVGPU_BC1_MIP_SAMPLE_BUILD) ||
            osvgpu_bc_layout_from_resource(desc, &layout))
            return osvgpu_wddm_allocation_site(kind80, 12495, STATUS_INVALID_PARAMETER);
    } else if (desc->version == OSVGPU_UMD_RESOURCE_TILED_VOLUME_VERSION) {
        struct osvgpu_mip_layout layout;
        if (owns_backing_pages || osvgpu_volume_layout_from_resource(desc, &layout))
            return osvgpu_wddm_allocation_site(kind80, 12499, STATUS_INVALID_PARAMETER);
    } else if (desc->flags & OSVGPU_UMD_RESOURCE_TILED_ARRAY) {
        struct osvgpu_mip_layout layout;
        if (owns_backing_pages ||
            (desc->format == OSVGPU_DXGI_FORMAT_RG32_FLOAT && !OSVGPU_INTERNAL_RG32_ARRAY_STORAGE) ||
            (desc->format == OSVGPU_DXGI_FORMAT_RGBA16_FLOAT && !OSVGPU_INTERNAL_FP16_CUBE_STORAGE) ||
            (desc->format == OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM && !OSVGPU_INTERNAL_BGRA_SRGB_ARRAY) ||
            (osvgpu_array_layout_from_resource(desc, &layout) &&
             osvgpu_rgba8_cube_mip_layout_from_resource(desc, &layout)))
            return osvgpu_wddm_allocation_site(kind80, 12508, STATUS_INVALID_PARAMETER);
    } else if (desc->flags & OSVGPU_UMD_RESOURCE_TILED_MIPS) {
        struct osvgpu_mip_layout mip_layout;
        if (owns_backing_pages || osvgpu_mip_layout_from_resource(
                desc->format, desc->width, desc->height, desc->pitch, desc->allocation_bytes,
                desc->flags, &mip_layout))
            return osvgpu_wddm_allocation_site(kind80, 12514, STATUS_INVALID_PARAMETER);
    }
    /* A shared surface carries no process address. Other processes open it, so
     * its pages cannot be the creator's: VidMm's section pages back it, as for
     * standard surfaces. The section route takes single-level linear color layouts.
     * DxgkDdiCreateAllocation is not told whether a resource will be shared
     * (DXGK_CREATEALLOCATIONFLAGS has only Resource), so that is all there is
     * to check: every shared surface is a resource. A private resource that
     * names no address gets the same fresh, zeroed, VidMm-backed pages, and
     * that is accepted on purpose: any process gets exactly this backing by
     * creating the resource as shared, so refusing it would protect nothing.
     * What has to hold either way is that the GPU never reaches a page the
     * driver has let go of (tests/host/allocation-paging.c). */
    const BOOLEAN section_backed = nvumd || (!owns_backing_pages && args->Flags.Resource &&
        desc->user_address == 0 && desc->flags == 0 &&
        (OSVGPU_ESCAPE_FORMAT_IS_RGBA8(desc->format) ||
         ((OSVGPU_INTERNAL_WGC_SHARED_RGBA16F || OSVGPU_INTERNAL_DESKTOP_DUPLICATION) &&
          desc->format == OSVGPU_DXGI_FORMAT_RGBA16_FLOAT && !(desc->pitch % 8u))) &&
        desc->gpu_virtual_address == 0);
    if (!owns_backing_pages && !section_backed &&
        (desc->user_address == 0 || desc->gpu_virtual_address != 0 ||
         desc->user_address > MAXULONGLONG - desc->allocation_bytes ||
         (desc->user_address & (PAGE_SIZE - 1u)) != 0))
        return osvgpu_wddm_allocation_site(kind80, 12535, STATUS_INVALID_PARAMETER);
    minimum_bytes = (ULONGLONG)desc->pitch *
        (osvgpu_bc_block_bytes(desc->format) ? osvgpu_bc3_blocks(desc->height) : desc->height);
    if (minimum_bytes > desc->allocation_bytes ||
        (desc->allocation_bytes & (PAGE_SIZE - 1u)) != 0)
        return osvgpu_wddm_allocation_site(kind80, 12540, STATUS_INVALID_PARAMETER);
    page_count = desc->allocation_bytes / PAGE_SIZE;
    const BOOLEAN rg32_array = desc->format == OSVGPU_DXGI_FORMAT_RG32_FLOAT &&
        (desc->flags & OSVGPU_UMD_RESOURCE_TILED_ARRAY);
    const BOOLEAN large_color_target = OSVGPU_LARGE_RENDER_TARGET_ENABLED && !owns_backing_pages &&
        !desc->flags && desc->format == OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM &&
        desc->width <= OSVGPU_LARGE_RENDER_MAX_DIMENSION &&
        desc->height <= OSVGPU_LARGE_RENDER_MAX_DIMENSION;
    /* NVUMD has its own total size limit independent of PFNs per RPC. */
    const ULONG max_pages = nvumd ? OSVGPU_NVUMD_MAX_TOTAL_PAGES :
        rg32_array ? OSVGPU_RG32_ARRAY_MAX_PAGES :
        large_color_target ? OSVGPU_LARGE_IMAGE_MAX_PAGES :
        desc->flags == OSVGPU_UMD_RESOURCE_BUFFER && OSVGPU_INTERNAL_LARGE_IMAGE_BACKING ?
        OSVGPU_TRANSPORT_MAX_PAGES : OSVGPU_WDDM_MAX_ALLOC_PAGES;
    if (page_count > max_pages)
        return osvgpu_wddm_allocation_site(kind80, 12555, STATUS_INVALID_PARAMETER);

    if (section_backed)
        owns_backing_pages = TRUE; /* placeholder pages until the aperture map */
    if (owns_backing_pages) {
        PHYSICAL_ADDRESS low = {0};
        PHYSICAL_ADDRESS high;
        PHYSICAL_ADDRESS skip = {0};
        high.QuadPart = MAXLONGLONG;
        backing_mdl = MmAllocatePagesForMdl(low, high, skip,
                                            desc->allocation_bytes);
        if (backing_mdl == NULL ||
            MmGetMdlByteCount(backing_mdl) < desc->allocation_bytes) {
            if (backing_mdl != NULL) {
                MmFreePagesFromMdl(backing_mdl);
                ExFreePool(backing_mdl);
            }
            return osvgpu_wddm_allocation_site(kind80, 12572, STATUS_INSUFFICIENT_RESOURCES);
        }
        __try {
            backing_system_address = MmMapLockedPagesSpecifyCache(
                backing_mdl, KernelMode, MmCached, NULL, FALSE,
                NormalPagePriority);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            backing_system_address = NULL;
        }
        if (backing_system_address == NULL) {
            MmFreePagesFromMdl(backing_mdl);
            ExFreePool(backing_mdl);
            return osvgpu_wddm_allocation_site(kind80, 12584, STATUS_INSUFFICIENT_RESOURCES);
        }
        RtlZeroMemory(backing_system_address, desc->allocation_bytes);
        normalized_desc.user_address = (ULONGLONG)(ULONG_PTR)
            backing_system_address;
    } else {
        backing_mdl = IoAllocateMdl((PVOID)(ULONG_PTR)desc->user_address,
            desc->allocation_bytes, FALSE, FALSE, NULL);
        if (backing_mdl == NULL)
            return osvgpu_wddm_allocation_site(kind80, 12593, STATUS_INSUFFICIENT_RESOURCES);
        __try {
            MmProbeAndLockPages(backing_mdl, UserMode, IoModifyAccess);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            IoFreeMdl(backing_mdl);
            return osvgpu_wddm_allocation_site(kind80, 12598, GetExceptionCode());
        }
#if OSVGPU_INTERNAL_D3D12
        if (write_combined) {
            /* The process pages are write-combined. Request the same type for
             * the system alias. MmUnlockPages releases this mapping. */
            backing_system_address = MmMapLockedPagesSpecifyCache(backing_mdl,
                KernelMode, MmWriteCombined, NULL, FALSE,
                NormalPagePriority | MdlMappingNoExecute);
        } else
#endif
        {
            backing_system_address = MmGetSystemAddressForMdlSafe(backing_mdl,
                NormalPagePriority | MdlMappingNoExecute);
        }
        if (backing_system_address == NULL) {
            MmUnlockPages(backing_mdl);
            IoFreeMdl(backing_mdl);
            return osvgpu_wddm_allocation_site(kind80, 12616, STATUS_INSUFFICIENT_RESOURCES);
        }
    }

    if (args->Flags.Resource) {
        if (args->hResource == NULL) {
            resource = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*resource),
                                       OSVGPU_WDDM_RESOURCE_TAG);
            if (resource == NULL) {
                if (owns_backing_pages) {
                    MmUnmapLockedPages(backing_system_address, backing_mdl);
                    MmFreePagesFromMdl(backing_mdl);
                    ExFreePool(backing_mdl);
                } else {
                    MmUnlockPages(backing_mdl);
                    IoFreeMdl(backing_mdl);
                }
                return osvgpu_wddm_allocation_site(kind80, 12633, STATUS_INSUFFICIENT_RESOURCES);
            }
            RtlZeroMemory(resource, sizeof(*resource));
            resource->magic = OSVGPU_WDDM_RESOURCE_MAGIC;
            created_resource = TRUE;
        } else {
            resource = (osvgpu_wddm_resource *)args->hResource;
            if (resource->magic != OSVGPU_WDDM_RESOURCE_MAGIC) {
                if (owns_backing_pages) {
                    MmUnmapLockedPages(backing_system_address, backing_mdl);
                    MmFreePagesFromMdl(backing_mdl);
                    ExFreePool(backing_mdl);
                } else {
                    MmUnlockPages(backing_mdl);
                    IoFreeMdl(backing_mdl);
                }
                return osvgpu_wddm_allocation_site(kind80, 12649, STATUS_INVALID_PARAMETER);
            }
        }
    }

    allocation = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*allocation),
                                 OSVGPU_WDDM_ALLOCATION_TAG);
    if (allocation == NULL) {
        if (created_resource)
            ExFreePoolWithTag(resource, OSVGPU_WDDM_RESOURCE_TAG);
        if (owns_backing_pages) {
            MmUnmapLockedPages(backing_system_address, backing_mdl);
            MmFreePagesFromMdl(backing_mdl);
            ExFreePool(backing_mdl);
        } else {
            MmUnlockPages(backing_mdl);
            IoFreeMdl(backing_mdl);
        }
        return osvgpu_wddm_allocation_site(kind80, 12667, STATUS_INSUFFICIENT_RESOURCES);
    }
    RtlZeroMemory(allocation, sizeof(*allocation));
    allocation->magic = OSVGPU_WDDM_ALLOCATION_MAGIC;
    allocation->resource = resource;
    allocation->desc = *desc;
    allocation->backing_mdl = backing_mdl;
    allocation->backing_system_address = backing_system_address;
    allocation->owns_backing_pages = owns_backing_pages;
    allocation->section_backed = section_backed;
    allocation->nvumd = nvumd;
    allocation->is_standard = primary_desc != NULL;
    allocation->is_primary = primary_desc != NULL &&
        primary_desc->magic == OSVGPU_WDDM_PRIMARY_MAGIC;
    allocation->page_count = (ULONG)page_count;

    ExAcquireFastMutex(&adapter->escape_mutex);
    /* No PFNs from this allocation have been published yet. A previous
     * transaction may have poisoned the channel while this callback was
     * preparing its MDL; release that local backing before returning. */
    if (adapter->rpc_poisoned || adapter->message_page == NULL) {
        ULONG reason = (adapter->rpc_poisoned ? 1u : 0u) |
            (adapter->message_page == NULL ? 2u : 0u);
        osvgpu_wddm_escape_unlock(adapter);
        osvgpu_wddm_record_qword(L"CreateAllocationPrePublishStatusTrace",
                                 STATUS_DEVICE_PROTOCOL_ERROR);
        osvgpu_wddm_record_qword(L"CreateAllocationPrePublishReasonTrace",
                                 reason);
        osvgpu_wddm_release_allocation_backing(allocation);
        ExFreePoolWithTag(allocation, OSVGPU_WDDM_ALLOCATION_TAG);
        if (created_resource)
            ExFreePoolWithTag(resource, OSVGPU_WDDM_RESOURCE_TAG);
        return osvgpu_wddm_allocation_site(kind80, 12699, STATUS_DEVICE_PROTOCOL_ERROR);
    }
    status = osvgpu_wddm_allocate_gpu_backing(adapter, allocation);
#if OSVGPU_INTERNAL_NVUMD_SUBMIT_GUARD && OSVGPU_INTERNAL_ALLOC_FAIL_SCOPED
    /* Capture this transaction's outcome under escape_mutex, before rollback
     * clears its stage. A poisoned first reply leaves host ownership unknown. */
    if (!NT_SUCCESS(status) && nvumd && (allocation->memory_registered || allocation->allocation_reply_uncertain))
        osvgpu_wddm_block_caller_devices(adapter);
#endif
    RtlCopyMemory(rpc_header, adapter->message_page, sizeof(rpc_header));
    rpc_indices = (ULONGLONG)*(volatile ULONG *)
        ((PUCHAR)adapter->send_page + 8) |
        ((ULONGLONG)*(volatile ULONG *)
            ((PUCHAR)adapter->send_page + 12) << 32);
    rpc_poisoned = adapter->rpc_poisoned;
    if (!NT_SUCCESS(status) && !adapter->rpc_poisoned) {
        NTSTATUS release_status =
            osvgpu_wddm_free_gpu_backing(adapter, allocation);
        if (NT_SUCCESS(release_status)) {
            osvgpu_wddm_escape_unlock(adapter);
            osvgpu_wddm_record_allocation_rpc(status, rpc_header,
                                             rpc_indices, rpc_poisoned);
            osvgpu_wddm_release_allocation_backing(allocation);
            ExFreePoolWithTag(allocation, OSVGPU_WDDM_ALLOCATION_TAG);
            if (created_resource)
                ExFreePoolWithTag(resource, OSVGPU_WDDM_RESOURCE_TAG);
            return osvgpu_wddm_allocation_site(kind80, 12719, status);
        }
    }
    /* Retain uncertain remote ownership on the adapter list even when the
     * callback fails. Do not lose the only pointer to its backing MDL. */
#if OSVGPU_SPIRV_RENDER_PASS_ENABLED
    KIRQL resolve_irql;
    KeAcquireSpinLock(&adapter->graphics_submit_lock, &resolve_irql);
#endif
    InsertTailList(&adapter->allocations, &allocation->adapter_link);
#if OSVGPU_SPIRV_RENDER_PASS_ENABLED
    KeReleaseSpinLock(&adapter->graphics_submit_lock, resolve_irql);
#endif
    osvgpu_wddm_escape_unlock(adapter);
    osvgpu_wddm_record_allocation_rpc(status, rpc_header,
                                     rpc_indices, rpc_poisoned);
    if (!NT_SUCCESS(status))
        return osvgpu_wddm_allocation_site(kind80, 12736, status);

    /* pPrivateDriverData is in/out on D3DDDI_ALLOCATIONINFO. Returning the
     * assigned VA gives the UMD its target address without an address guess. */
    allocation->desc.gpu_virtual_address = allocation->gpu_virtual_address;
    if (primary_desc != NULL)
        primary_desc->gpu_virtual_address = allocation->gpu_virtual_address;
    else if (!nvumd)
        ((osvgpu_umd_resource_desc *)allocation_info->pPrivateDriverData)->
            gpu_virtual_address = allocation->gpu_virtual_address;
    osvgpu_wddm_record_qword(L"CreateAllocationGpuVirtualAddressTrace",
                             allocation->gpu_virtual_address);

    allocation_info->Alignment = PAGE_SIZE;
    allocation_info->Size = desc->allocation_bytes;
    allocation_info->PitchAlignedSize = 0;
    allocation_info->HintedBank.Value = 0;
    allocation_info->PreferredSegment.Value = 0;
    allocation_info->PreferredSegment.SegmentId0 =
        OSVGPU_APERTURE_SEGMENT_ID;
    allocation_info->PreferredSegment.Direction0 = 0;
    /* These allocations use locked system-memory backing. Keep them resident
     * in the aperture segment, whose MAP_APERTURE paging callback redirects
     * the pages. Local memory has no copy-in paging path for these resources. */
    allocation_info->SupportedReadSegmentSet =
        1u << (OSVGPU_APERTURE_SEGMENT_ID - 1u);
    allocation_info->SupportedWriteSegmentSet =
        1u << (OSVGPU_APERTURE_SEGMENT_ID - 1u);
    allocation_info->EvictionSegmentSet = 0;
    allocation_info->PhysicalAdapterIndex = 0;
    allocation_info->FlagsWddm2.Value = 0;
    allocation_info->FlagsWddm2.CpuVisible = TRUE;
    /* pSystemMem was supplied for UMD resources. Without ExistingSysMem,
     * VidMm allocates unrelated backing and LockCb exposes the wrong pages.
     * Shared primaries must not carry either ExistingSysMem or Cached. */
    allocation_info->FlagsWddm2.ExistingSysMem = !owns_backing_pages;
    allocation_info->FlagsWddm2.Cached = !owns_backing_pages;
#if OSVGPU_INTERNAL_D3D12
    if (write_combined)
        allocation_info->FlagsWddm2.Cached = FALSE;
#endif
#if OSVGPU_EXPERIMENTAL_CLEAR_REFERENCE
    allocation_info->FlagsWddm2.AccessedPhysically =
        osvgpu_wddm_clear_reference_register(adapter, allocation);
#endif
#if OSVGPU_INTERNAL_GPUMMU
    /* Render and Present name allocations in their lists, and a standard or
     * section-backed surface gets the miniport's mapping of its pages only from
     * MapApertureSegment (card #270). Under GPU-MMU, VidMm maps an
     * aperture-segment allocation there only if it is marked as accessed
     * physically; without the mark its pages stay behind VidMm's own page
     * tables. */
    allocation_info->FlagsWddm2.AccessedPhysically = TRUE;
#endif
    if (args->Flags.Resource && !allocation->is_standard &&
        !allocation->desc.flags && OSVGPU_ESCAPE_FORMAT_IS_RGBA8(allocation->desc.format)) {
        allocation->trace_id = InterlockedIncrement64(&osvgpu_wddm_allocation_trace_sequence);
        allocation->trace_flags = allocation_info->FlagsWddm2.Value;
    }
    /* NVIDIA's system kind: the GPU must reach the caller's own pages
     * (after the flag block tests/host/allocation-residency.c copies). */
    if (nvumd_system) {
        allocation_info->FlagsWddm2.ExistingSysMem = TRUE;
        allocation_info->FlagsWddm2.Cached = TRUE;
    }
    allocation_info->pAllocationUsageHint = NULL;
    allocation_info->AllocationPriority = D3DDDI_ALLOCATIONPRIORITY_NORMAL;
    allocation_info->hAllocation = allocation;
    osvgpu_wddm_record_qword(L"CreateAllocationOutHandleValueTrace",
                             (ULONGLONG)(ULONG_PTR)allocation);
    osvgpu_wddm_record_qword(L"CreateAllocationOutAlignmentTrace",
                             allocation_info->Alignment);
    osvgpu_wddm_record_qword(L"CreateAllocationOutSizeTrace",
                             allocation_info->Size);
    osvgpu_wddm_record_qword(L"CreateAllocationOutPitchSizeTrace",
                             allocation_info->PitchAlignedSize);
    osvgpu_wddm_record_qword(L"CreateAllocationOutPreferredSegmentTrace",
                             allocation_info->PreferredSegment.Value);
    osvgpu_wddm_record_qword(L"CreateAllocationOutReadSegmentsTrace",
                             allocation_info->SupportedReadSegmentSet);
    osvgpu_wddm_record_qword(L"CreateAllocationOutWriteSegmentsTrace",
                             allocation_info->SupportedWriteSegmentSet);
    osvgpu_wddm_record_qword(L"CreateAllocationOutEvictionSegmentsTrace",
                             allocation_info->EvictionSegmentSet);
    osvgpu_wddm_record_qword(L"CreateAllocationOutFlagsWddm2Trace",
                             allocation_info->FlagsWddm2.Value);
    osvgpu_wddm_record_qword(L"CreateAllocationOutPriorityTrace",
                             allocation_info->AllocationPriority);
    osvgpu_wddm_record_qword(L"CreateAllocationOutHandleTrace",
                             allocation_info->hAllocation != NULL ? 1u : 0u);
    if (created_resource)
        args->hResource = resource;
    return osvgpu_wddm_allocation_site(kind80, 12828, STATUS_SUCCESS);
}

#if OSVGPU_INTERNAL_NVUMD_SUBMIT_GUARD && !OSVGPU_INTERNAL_ALLOC_FAIL_SCOPED
/* CreateAllocation has no hDevice. A matching caller narrows the refusal to
 * its devices. A system worker or unknown caller invalidates existing devices
 * on the adapter. Only NVDA command packets consult the latch. */
static void osvgpu_wddm_guard_failed_allocation(osvgpu_wddm_adapter *adapter,
    const DXGKARG_CREATEALLOCATION *args)
{
    if (!adapter || !args || !args->pAllocationInfo)
        return;
    for (UINT i = 0; i < args->NumAllocations; ++i) {
        const DXGK_ALLOCATIONINFO *info = &args->pAllocationInfo[i];
        ULONG magic;
        if (!info->pPrivateDriverData || info->PrivateDriverDataSize < sizeof(magic))
            continue;
        RtlCopyMemory(&magic, info->pPrivateDriverData, sizeof(magic));
        if (magic != OSVGPU_NVUMD_SIGNATURE)
            continue;
        osvgpu_wddm_block_caller_devices(adapter);
        break;
    }
}
#endif

static NTSTATUS APIENTRY osvgpu_wddm_create_allocation(
    HANDLE adapter_handle, INOUT_PDXGKARG_CREATEALLOCATION args)
{
    osvgpu_wddm_adapter *adapter = adapter_handle;
    const BOOLEAN candidate = args && args->Flags.Resource && args->NumAllocations == 1 &&
        args->pAllocationInfo &&
        args->pAllocationInfo[0].PrivateDriverDataSize == sizeof(osvgpu_umd_resource_desc);
    const ULONGLONG call_id = candidate ? osvgpu_wddm_begin_allocation_trace(adapter) : 0;
    const NTSTATUS status = osvgpu_wddm_create_allocation_impl(adapter_handle, args);
#if OSVGPU_INTERNAL_NVUMD_SUBMIT_GUARD && !OSVGPU_INTERNAL_ALLOC_FAIL_SCOPED
    if (!NT_SUCCESS(status))
        osvgpu_wddm_guard_failed_allocation(adapter, args);
#endif
    if (call_id) {
        const osvgpu_wddm_allocation *allocation = NT_SUCCESS(status) ?
            args->pAllocationInfo[0].hAllocation : NULL;
        if (!allocation || allocation->trace_id)
            osvgpu_wddm_emit_allocation_trace(adapter, call_id, NULL, OSVGPU_ALLOCATION_CREATE, status,
                1, 0, args->Flags.Value, args->pAllocationInfo[0].PrivateDriverDataSize, allocation);
    }
    return status;
}

/* Dxgkrnl owns the input list and can supply pageable storage. Capture
 * it before raising IRQL, then check and mark the whole batch atomically. */
static NTSTATUS osvgpu_wddm_mark_allocations_destroying(osvgpu_wddm_adapter *adapter,
    UINT count, const HANDLE *handles)
{
    HANDLE local[8];
    const SIZE_T bytes = (SIZE_T)count * sizeof(*handles);
    HANDLE *resident = local;
    if (count > RTL_NUMBER_OF(local)) {
        resident = ExAllocatePool2(POOL_FLAG_NON_PAGED, bytes, OSVGPU_WDDM_ALLOCATION_TAG);
        if (resident == NULL)
            return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlCopyMemory(resident, handles, bytes);

    NTSTATUS status = STATUS_SUCCESS;
    KIRQL old_irql;
    KeAcquireSpinLock(&adapter->graphics_submit_lock, &old_irql);
    for (UINT i = 0; i < count; ++i) {
        const osvgpu_wddm_allocation *allocation = resident[i];
        if (allocation == adapter->d16_active_source ||
            allocation == adapter->d16_active_destination
#if OSVGPU_SPIRV_RENDER_PASS_ENABLED
            || allocation->resolve_pins
#endif
        ) {
            status = STATUS_DEVICE_BUSY;
            break;
        }
    }
#if OSVGPU_SPIRV_RENDER_PASS_ENABLED
    if (NT_SUCCESS(status)) {
        for (UINT i = 0; i < count; ++i) {
            osvgpu_wddm_allocation *allocation = resident[i];
            allocation->resolve_destroying = TRUE;
        }
    }
#endif
    KeReleaseSpinLock(&adapter->graphics_submit_lock, old_irql);
    if (resident != local)
        ExFreePoolWithTag(resident, OSVGPU_WDDM_ALLOCATION_TAG);
    return status;
}

static NTSTATUS APIENTRY osvgpu_wddm_destroy_allocation(
    HANDLE adapter_handle, IN_CONST_PDXGKARG_DESTROYALLOCATION args)
{
    UINT i;
    osvgpu_wddm_adapter *adapter = (osvgpu_wddm_adapter *)adapter_handle;
    osvgpu_wddm_resource *resource = NULL;

    /* Persist interrupt-safe MPO counters here, outside the flip callback. */
    osvgpu_wddm_record_qword(L"Mpo3CallCountTrace", osvgpu_wddm_mpo3_calls);
    osvgpu_wddm_record_qword(L"Mpo3DisableCountTrace", osvgpu_wddm_mpo3_disables);
    osvgpu_wddm_record_qword(L"Mpo3EnabledRejectionCountTrace",
                             osvgpu_wddm_mpo3_enabled_rejections);
    osvgpu_wddm_record_qword(L"AllocationCallbackSequenceDestroyTrace",
        (ULONG)InterlockedIncrement(&osvgpu_wddm_allocation_callback_sequence));
    osvgpu_wddm_record_qword(L"DestroyAllocationCallCountTrace",
        (ULONG)InterlockedIncrement(&osvgpu_wddm_destroy_allocation_call_count));
    if (adapter == NULL || args == NULL || args->NumAllocations == 0 ||
        args->pAllocationList == NULL)
        return STATUS_INVALID_PARAMETER;
    if (args->Flags.DestroyResource && args->hResource != NULL) {
        resource = (osvgpu_wddm_resource *)args->hResource;
        if (resource->magic != OSVGPU_WDDM_RESOURCE_MAGIC)
            return STATUS_INVALID_PARAMETER;
    }
    for (i = 0; i < args->NumAllocations; ++i) {
        osvgpu_wddm_allocation *allocation =
            (osvgpu_wddm_allocation *)args->pAllocationList[i];
        osvgpu_wddm_record_qword(L"DestroyAllocationHandleValueTrace",
                                 (ULONGLONG)(ULONG_PTR)allocation);
        if (allocation == NULL ||
            allocation->magic != OSVGPU_WDDM_ALLOCATION_MAGIC)
            return STATUS_INVALID_PARAMETER;
    }
    LONG64 last_use = 0;
    for (i = 0; i < args->NumAllocations; ++i) {
        osvgpu_wddm_allocation *allocation =
            (osvgpu_wddm_allocation *)args->pAllocationList[i];
        const LONG64 use = InterlockedCompareExchange64(&allocation->last_dma_epoch, 0, 0);
        if (use > last_use)
            last_use = use;
    }
    osvgpu_wddm_drain_va_users(adapter, (ULONGLONG)last_use);
    ExAcquireFastMutex(&adapter->escape_mutex);
    NTSTATUS pin_status = osvgpu_wddm_mark_allocations_destroying(adapter,
        args->NumAllocations, args->pAllocationList);
    if (!NT_SUCCESS(pin_status)) {
        osvgpu_wddm_escape_unlock(adapter);
        return pin_status;
    }
#if OSVGPU_SPIRV_RENDER_PASS_ENABLED
    KIRQL resolve_irql;
#endif
    for (i = 0; i < args->NumAllocations; ++i) {
        osvgpu_wddm_allocation *allocation =
            (osvgpu_wddm_allocation *)args->pAllocationList[i];
        KIRQL old_irql;
#if OSVGPU_DIAGNOSTIC_DISPLAY_LOG
        const BOOLEAN published =
            osvgpu_wddm_primary_allocation(&adapter->primary_binding) == allocation;
#endif
        KeAcquireSpinLock(&adapter->vsync_lock, &old_irql);
        osvgpu_wddm_flip_retire(&adapter->flip_latch, allocation);
        osvgpu_wddm_primary_retire(&adapter->primary_binding, allocation);
        KeReleaseSpinLock(&adapter->vsync_lock, old_irql);
#if OSVGPU_DIAGNOSTIC_DISPLAY_LOG
        if (allocation->is_primary)
            osvgpu_wddm_display_log_call(adapter, OSVGPU_DISPLAY_LOG_DESTROY,
                STATUS_SUCCESS, published, 0, allocation, 0);
#endif
        /* A framebuffer copy may still be reading it. */
        osvgpu_wddm_post_drop(adapter, allocation);
        osvgpu_wddm_post_barrier(&adapter->post);
#if OSVGPU_EXPERIMENTAL_CLEAR_REFERENCE
        /* VidMm synchronizes accepted allocation references before Destroy.
         * Invalidate any stale unsubmitted DMA before starting remote release. */
        osvgpu_wddm_clear_reference_detach(adapter, allocation);
#endif
        NTSTATUS status = osvgpu_wddm_free_gpu_backing(adapter, allocation);
        if (!NT_SUCCESS(status)) {
            osvgpu_wddm_escape_unlock(adapter);
            return status;
        }
#if OSVGPU_SPIRV_RENDER_PASS_ENABLED
        KeAcquireSpinLock(&adapter->graphics_submit_lock, &resolve_irql);
#endif
        RemoveEntryList(&allocation->adapter_link);
        osvgpu_wddm_detach_compute_owner(allocation);
#if OSVGPU_SPIRV_RENDER_PASS_ENABLED
        KeReleaseSpinLock(&adapter->graphics_submit_lock, resolve_irql);
#endif
        if (allocation->backing_mdl != NULL) {
            osvgpu_wddm_release_allocation_backing(allocation);
        }
        allocation->magic = 0;
        ExFreePoolWithTag(allocation, OSVGPU_WDDM_ALLOCATION_TAG);
    }
    osvgpu_wddm_escape_unlock(adapter);
    osvgpu_wddm_export_va_free_queued(adapter);
    if (resource != NULL) {
        resource->magic = 0;
        ExFreePoolWithTag(resource, OSVGPU_WDDM_RESOURCE_TAG);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY osvgpu_wddm_describe_allocation(
    HANDLE adapter_handle, INOUT_PDXGKARG_DESCRIBEALLOCATION args)
{
    osvgpu_wddm_allocation *allocation;

    UNREFERENCED_PARAMETER(adapter_handle);
    if (args == NULL || args->hAllocation == NULL)
        return osvgpu_wddm_mode_result(10, STATUS_INVALID_PARAMETER);
    allocation = (osvgpu_wddm_allocation *)args->hAllocation;
    if (allocation->magic != OSVGPU_WDDM_ALLOCATION_MAGIC)
        return osvgpu_wddm_mode_result(10, STATUS_INVALID_PARAMETER);
    args->Width = allocation->desc.width;
    args->Height = allocation->desc.height;
    if (allocation->desc.flags == OSVGPU_UMD_RESOURCE_BUFFER) {
        args->Format = D3DDDIFMT_VERTEXDATA;
    } else {
        switch (allocation->desc.format) {
        case OSVGPU_DXGI_FORMAT_RG32_FLOAT:
            args->Format = D3DDDIFMT_G32R32F;
            break;
        case OSVGPU_DXGI_FORMAT_RGBA16_FLOAT:
            args->Format =
                (((OSVGPU_INTERNAL_DESKTOP_DUPLICATION || OSVGPU_INTERNAL_HDR_SCANOUT) &&
                  allocation->is_primary) ||
                 ((OSVGPU_INTERNAL_DESKTOP_DUPLICATION || OSVGPU_INTERNAL_WGC_SHARED_RGBA16F) &&
                  allocation->section_backed)) ? D3DDDIFMT_A16B16G16R16F : D3DDDIFMT_A8R8G8B8;
            break;
        case OSVGPU_DXGI_FORMAT_RGBA32_FLOAT:
            args->Format = D3DDDIFMT_A32B32G32R32F;
            break;
        case OSVGPU_DXGI_FORMAT_BC1_UNORM:
        case OSVGPU_DXGI_FORMAT_BC1_UNORM_SRGB:
            args->Format = D3DDDIFMT_DXT1;
            break;
        case OSVGPU_DXGI_FORMAT_BC3_UNORM:
        case OSVGPU_DXGI_FORMAT_BC3_UNORM_SRGB:
            args->Format = D3DDDIFMT_DXT5;
            break;
        case OSVGPU_DXGI_FORMAT_BGRX8_UNORM:
        case OSVGPU_DXGI_FORMAT_BGRX8_SRGB:
            args->Format = D3DDDIFMT_X8R8G8B8;
            break;
        case OSVGPU_DXGI_FORMAT_RGB10A2_UNORM:
            args->Format = D3DDDIFMT_A2B10G10R10;
            break;
        case OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM:
            args->Format = D3DDDIFMT_A8B8G8R8;
            break;
        default:
            args->Format = D3DDDIFMT_A8R8G8B8;
            break;
        }
    }
    args->MultisampleMethod.NumSamples = max(osvgpu_color_samples(allocation->desc.flags),
        osvgpu_depth_samples(allocation->desc.flags));
    /* Both layouts use quality index zero. */
    args->MultisampleMethod.NumQualityLevels = 0;
    args->RefreshRate.Numerator = 60;
    args->RefreshRate.Denominator = 1;
    args->PrivateDriverFormatAttribute = 0;
    osvgpu_wddm_record_qword(L"DescribeAllocationPrimaryTrace", allocation->is_primary);
    osvgpu_wddm_record_qword(L"DescribeAllocationFormatTrace", args->Format);
    osvgpu_wddm_record_qword(L"DescribeAllocationDimensionsTrace",
        ((ULONGLONG)args->Width << 32) | args->Height);
    osvgpu_wddm_record_qword(L"DescribeAllocationSamplesQualityTrace",
        ((ULONGLONG)args->MultisampleMethod.NumSamples << 32) |
        args->MultisampleMethod.NumQualityLevels);
#if DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WIN8
    args->Flags.Value = 0;
    args->Rotation = D3DDDI_ROTATION_IDENTITY;
#endif
    return osvgpu_wddm_mode_result(10, STATUS_SUCCESS);
}

static NTSTATUS APIENTRY osvgpu_wddm_open_allocation(
    HANDLE device_handle, IN_CONST_PDXGKARG_OPENALLOCATION args)
{
    osvgpu_wddm_device *device = (osvgpu_wddm_device *)device_handle;
    const osvgpu_wddm_adapter *adapter = device && device->magic == OSVGPU_WDDM_DEVICE_MAGIC ?
        device->adapter : NULL;
    const ULONGLONG call_id = osvgpu_wddm_begin_allocation_trace(adapter);
    const ULONG count = args ? args->NumAllocations : 0;
    const ULONG flags = args ? args->Flags.Value : 0;
    NTSTATUS status;
    UINT i = 0;
    LONG call_count = InterlockedIncrement(
        &osvgpu_wddm_open_allocation_call_count);

    osvgpu_wddm_record_qword(L"AllocationCallbackSequenceOpenTrace",
        (ULONG)InterlockedIncrement(&osvgpu_wddm_allocation_callback_sequence));
    osvgpu_wddm_record_qword(L"OpenAllocationCallCountTrace",
                             (ULONG)call_count);
    osvgpu_wddm_record_qword(L"OpenAllocationDeviceTrace",
                             device != NULL ? 1u : 0u);
    osvgpu_wddm_record_qword(L"OpenAllocationArgsTrace",
                             args != NULL ? 1u : 0u);
    if (args != NULL) {
        osvgpu_wddm_record_qword(L"OpenAllocationCountTrace",
                                 args->NumAllocations);
        osvgpu_wddm_record_qword(L"OpenAllocationCreateFlagTrace",
                                 args->Flags.Create);
        osvgpu_wddm_record_qword(L"OpenAllocationArrayTrace",
                                 args->pOpenAllocation != NULL ? 1u : 0u);
    }

    if (device == NULL || device->magic != OSVGPU_WDDM_DEVICE_MAGIC ||
        args == NULL || args->NumAllocations == 0 ||
        args->pOpenAllocation == NULL ||
        device->adapter == NULL ||
        device->adapter->dxgk.DxgkCbAcquireHandleData == NULL ||
        device->adapter->dxgk.DxgkCbReleaseHandleData == NULL) {
        osvgpu_wddm_record_qword(L"OpenAllocationStatusTrace",
                                 STATUS_INVALID_PARAMETER);
        status = STATUS_INVALID_PARAMETER;
        goto done;
    }
    osvgpu_wddm_seal_compute_binding(device);
    for (i = 0; i < args->NumAllocations; ++i) {
        DXGKARGCB_GETHANDLEDATA get_data = {0};
        DXGKARG_RELEASE_HANDLE release_handle = NULL;
        DXGK_OPENALLOCATIONINFO *open_info = &args->pOpenAllocation[i];
        osvgpu_wddm_allocation *allocation;

        get_data.hObject = open_info->hAllocation;
        get_data.Type = DXGK_HANDLE_ALLOCATION;
        osvgpu_wddm_record_qword(L"OpenAllocationGetHandleFlagsTrace",
                                 get_data.Flags.Value);
        osvgpu_wddm_record_qword(L"OpenAllocationHandleTrace",
                                 (ULONGLONG)(ULONG_PTR)get_data.hObject);
        osvgpu_wddm_record_qword(L"OpenAllocationPrivateDataSizeTrace",
                                 open_info->PrivateDriverDataSize);
        osvgpu_wddm_record_qword(L"OpenAllocationPrivateDataTrace",
                                 open_info->pPrivateDriverData != NULL ? 1u : 0u);
        allocation = device->adapter->dxgk.DxgkCbAcquireHandleData(
            &get_data, &release_handle);
        osvgpu_wddm_record_qword(L"OpenAllocationAcquireDataTrace",
                                 allocation != NULL ? 1u : 0u);
        osvgpu_wddm_record_qword(L"OpenAllocationAcquireDataValueTrace",
                                 (ULONGLONG)(ULONG_PTR)allocation);
        osvgpu_wddm_record_qword(L"OpenAllocationAcquireDataMagicTrace",
            allocation != NULL && MmIsAddressValid(allocation) ?
                allocation->magic : 0u);
        osvgpu_wddm_record_qword(L"OpenAllocationAcquireReleaseTrace",
                                 release_handle != NULL ? 1u : 0u);
        if (allocation == NULL || release_handle == NULL) {
            if (release_handle != NULL) {
                DXGKARGCB_RELEASEHANDLEDATA release_args = {0};
                release_args.ReleaseHandle = release_handle;
                release_args.Type = DXGK_HANDLE_ALLOCATION;
                device->adapter->dxgk.DxgkCbReleaseHandleData(release_args);
            }
            osvgpu_wddm_record_qword(L"OpenAllocationStatusTrace",
                                     STATUS_INVALID_HANDLE);
            status = STATUS_INVALID_HANDLE;
            osvgpu_wddm_emit_allocation_trace(adapter, call_id, device, OSVGPU_ALLOCATION_OPEN_ENTRY,
                status, count, i, flags, open_info->PrivateDriverDataSize, NULL);
            goto done;
        }
        if ((!args->Flags.Create &&
             (allocation->desc.format == OSVGPU_DXGI_FORMAT_BC3_UNORM_SRGB ||
              (allocation->desc.flags & (OSVGPU_UMD_RESOURCE_RGBA8_4X |
                                         OSVGPU_UMD_RESOURCE_COLOR_8X | OSVGPU_UMD_RESOURCE_DEPTH_8X |
                                         OSVGPU_UMD_RESOURCE_TILED_ARRAY |
                                         OSVGPU_UMD_RESOURCE_TILED_RGBA32_1D |
                                         OSVGPU_UMD_RESOURCE_TILED_BC |
                                         OSVGPU_UMD_RESOURCE_TILED_BC3 |
                                         OSVGPU_UMD_RESOURCE_LINEAR_BC1_SRGB |
                                         OSVGPU_UMD_RESOURCE_TILED_BC1_SRGB)))) ||
            (args->Flags.Create &&
             (open_info->pPrivateDriverData == NULL ||
             open_info->PrivateDriverDataSize != (allocation->is_standard ?
                 sizeof(osvgpu_wddm_primary_desc) : allocation->nvumd ?
                 OSVGPU_NVUMD_ALLOC_DESC_BYTES : sizeof(allocation->desc))))) {
            DXGKARGCB_RELEASEHANDLEDATA release_args = {0};
            if (call_id && allocation->trace_id)
                osvgpu_wddm_emit_allocation_trace(adapter, call_id, device, OSVGPU_ALLOCATION_OPEN_ENTRY,
                    STATUS_INVALID_PARAMETER, count, i, flags,
                    open_info->PrivateDriverDataSize, allocation);
            release_args.ReleaseHandle = release_handle;
            release_args.Type = DXGK_HANDLE_ALLOCATION;
            device->adapter->dxgk.DxgkCbReleaseHandleData(release_args);
            osvgpu_wddm_record_qword(L"OpenAllocationStatusTrace",
                                     STATUS_INVALID_PARAMETER);
            status = STATUS_INVALID_PARAMETER;
            goto done;
        }
        /* All private allocations can be referenced by their creator's
         * isolated VAS. Consumers opening an existing allocation do not own it. */
        if (OSVGPU_INTERNAL_PROCESS_COMPUTE && args->Flags.Create &&
            !allocation->is_standard && !allocation->is_primary) {
            ExAcquireFastMutex(&device->adapter->escape_mutex);
            osvgpu_wddm_process *process = osvgpu_wddm_bound_compute_process(device);
            if (process && !allocation->compute_owner) {
                allocation->compute_owner = process;
                InsertTailList(&process->compute_aliases, &allocation->compute_alias_link);
            }
            osvgpu_wddm_escape_unlock(device->adapter);
        }
        open_info->hDeviceSpecificAllocation = allocation;
        if (args->Flags.Create) {
            if (allocation->is_standard) {
                osvgpu_wddm_primary_desc *desc = open_info->pPrivateDriverData;
                desc->gpu_virtual_address = allocation->gpu_virtual_address;
            } else if (!allocation->nvumd) { /* NVIDIA's descriptor is read back as sent */
                osvgpu_umd_resource_desc *desc = open_info->pPrivateDriverData;
                desc->gpu_virtual_address = allocation->gpu_virtual_address;
            }
        }
        if (call_id && allocation->trace_id)
            osvgpu_wddm_emit_allocation_trace(adapter, call_id, device, OSVGPU_ALLOCATION_OPEN_ENTRY,
                STATUS_SUCCESS, count, i, flags, open_info->PrivateDriverDataSize, allocation);
        /* The acquired reference protects the lookup itself. The KMD's
         * allocation remains alive until Dxgkrnl closes this binding, so the
         * reference need not be retained in a second wrapper object. */
        {
            DXGKARGCB_RELEASEHANDLEDATA release_args = {0};
            release_args.ReleaseHandle = release_handle;
            release_args.Type = DXGK_HANDLE_ALLOCATION;
            device->adapter->dxgk.DxgkCbReleaseHandleData(release_args);
        }
    }
    osvgpu_wddm_record_qword(L"OpenAllocationStatusTrace", STATUS_SUCCESS);
    status = STATUS_SUCCESS;
done:
    osvgpu_wddm_emit_allocation_trace(adapter, call_id, device, OSVGPU_ALLOCATION_OPEN_RESULT, status,
        count, i, flags, 0, NULL);
    return osvgpu_wddm_mode_result(2, status);
}

static NTSTATUS APIENTRY osvgpu_wddm_close_allocation(
    HANDLE device_handle, IN_CONST_PDXGKARG_CLOSEALLOCATION args)
{
    const osvgpu_wddm_device *device = device_handle;
    const osvgpu_wddm_adapter *adapter = device && device->magic == OSVGPU_WDDM_DEVICE_MAGIC ?
        device->adapter : NULL;
    const ULONGLONG call_id = osvgpu_wddm_begin_allocation_trace(adapter);
    const ULONG count = args ? args->NumAllocations : 0;
    NTSTATUS status = STATUS_INVALID_PARAMETER;
    UINT i = 0;

    if (!device || !count || !args->pOpenHandleList)
        goto done;
    for (; i < count; ++i) {
        if (args->pOpenHandleList[i] == NULL)
            goto done;
    }

    status = STATUS_SUCCESS;
    if (call_id) {
        /* Close receives only the device and the driver handles returned
         * by OpenAllocation. This driver returns the backing allocation for
         * every open, so a close entry identifies the device/allocation
         * pair, never an individual open. Do not infer an open order. */
        for (UINT j = 0; j < count; ++j) {
            const osvgpu_wddm_allocation *allocation = args->pOpenHandleList[j];
            if (allocation->trace_id)
                osvgpu_wddm_emit_allocation_trace(adapter, call_id, device, OSVGPU_ALLOCATION_CLOSE_ENTRY,
                    status, count, j, 0, 0, allocation);
        }
    }
done:
    osvgpu_wddm_emit_allocation_trace(adapter, call_id, device, OSVGPU_ALLOCATION_CLOSE_RESULT, status,
        count, i, 0, 0, NULL);
    return status;
}

/* Initial full-WDDM object lifetime. GPU allocations and command submission
 * are intentionally rejected until their backing-store and scheduling paths
 * are implemented; these handles are not themselves a renderer. */
static NTSTATUS APIENTRY osvgpu_wddm_create_device(
    HANDLE adapter_handle, INOUT_PDXGKARG_CREATEDEVICE args)
{
    osvgpu_wddm_adapter *adapter = (osvgpu_wddm_adapter *)adapter_handle;
    osvgpu_wddm_device *device;

    if (adapter == NULL || args == NULL)
        return STATUS_INVALID_PARAMETER;
    osvgpu_wddm_process *process = args->hKmdProcess;
    if (process && (process->magic != OSVGPU_WDDM_PROCESS_MAGIC ||
                    process->adapter != adapter))
        return STATUS_INVALID_PARAMETER;
    device = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*device),
                             OSVGPU_WDDM_DEVICE_TAG);
    if (device == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    RtlZeroMemory(device, sizeof(*device));
    device->magic = OSVGPU_WDDM_DEVICE_MAGIC;
    device->adapter = adapter;
    device->runtime_device = args->hDevice;
    if (process)
        InterlockedIncrement(&process->references);
    device->process = process;
    device->trace_id = InterlockedIncrement64(&osvgpu_wddm_allocation_trace_sequence);
#if OSVGPU_INTERNAL_NVUMD_SUBMIT_GUARD
    PEPROCESS caller = PsGetCurrentProcess();
    if (caller && caller != PsInitialSystemProcess) {
        ObReferenceObject(caller);
        device->guard_caller = caller;
    }
    KIRQL irql;
    KeAcquireSpinLock(&adapter->graphics_submit_lock, &irql);
    device->guard_next = adapter->nvumd_devices;
    adapter->nvumd_devices = device;
    KeReleaseSpinLock(&adapter->graphics_submit_lock, irql);
#endif
    args->hDevice = device;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY osvgpu_wddm_destroy_device(HANDLE device_handle)
{
    osvgpu_wddm_device *device = (osvgpu_wddm_device *)device_handle;
    if (device == NULL || device->magic != OSVGPU_WDDM_DEVICE_MAGIC)
        return STATUS_INVALID_PARAMETER;
#if OSVGPU_INTERNAL_NVUMD_SUBMIT_GUARD
    KIRQL irql;
    KeAcquireSpinLock(&device->adapter->graphics_submit_lock, &irql);
    osvgpu_wddm_device **link = &device->adapter->nvumd_devices;
    while (*link && *link != device)
        link = &(*link)->guard_next;
    if (*link)
        *link = device->guard_next;
    KeReleaseSpinLock(&device->adapter->graphics_submit_lock, irql);
    if (device->guard_caller)
        ObDereferenceObject(device->guard_caller);
#endif
    device->magic = 0;
    /* PASSIVE_LEVEL and outside the RPC mutex, so registry writes work here.
     * The counters may move while being copied; they are only diagnostics. */
    osvgpu_wddm_record_value(L"RpcReplyLatencyBucketsTrace", REG_BINARY,
                             device->adapter->rpc_latency_buckets,
                             sizeof(device->adapter->rpc_latency_buckets));
    osvgpu_wddm_record_qword(L"RpcReplyLatencyMaxUsTrace",
                             device->adapter->rpc_latency_max_us);
    osvgpu_wddm_release_process(device->process);
    ExFreePoolWithTag(device, OSVGPU_WDDM_DEVICE_TAG);
    return STATUS_SUCCESS;
}

#if OSVGPU_INTERNAL_GPUMMU
/* A context for virtual addressing submits on its process's virtual channel.
 * A device of the paging process, which the mapping layer does not follow,
 * keeps an ordinary context. PASSIVE_LEVEL. */
static NTSTATUS osvgpu_wddm_open_virtual_context(osvgpu_wddm_context *context,
    ULONG others)
{
    osvgpu_wddm_process *process = context->device->process;
    osvgpu_wddm_adapter *adapter = context->device->adapter;
    NTSTATUS status = STATUS_SUCCESS, space = STATUS_SUCCESS;
    BOOLEAN asked = FALSE, followed;
    ULONG stage, refused_function, refused_result;
#if OSVGPU_INTERNAL_GPUVA_OVERLAP_PROBE
    osvgpu_wddm_overlap_report overlap;
    BOOLEAN probed = FALSE, later = FALSE;
    ULONGLONG later_gpfifo = 0, later_push = 0;
#endif

    ExAcquireFastMutex(&adapter->escape_mutex);
    followed = process->gpuva_listed;
#if OSVGPU_INTERNAL_GPUVA_OVERLAP_PROBE
    /* Card #175: no channel in a space until the probe has found, once this
     * boot, both controls taken, both overlaps refused and the host's
     * placement clear of VidMm's pages. Once it has asked the host anything
     * its verdict holds for the boot; a space it asked nothing in (not the
     * test's) leaves the next context to probe. */
    if (followed && process->virtual_channel.stage == 0 &&
        adapter->gpuva_overlap_verdict != OSVGPU_OVERLAP_CLEAR) {
        status = STATUS_CONFLICTING_ADDRESSES;
        if (adapter->gpuva_overlap_verdict == 0) {
            probed = TRUE;
            if (osvgpu_wddm_overlap_probe(process, &overlap))
                status = STATUS_SUCCESS;
            if (overlap.done & OSVGPU_OVERLAP_CONTROL)
                adapter->gpuva_overlap_verdict = overlap.verdict;
        }
    }
    if (followed && NT_SUCCESS(status)) {
        const BOOLEAN fresh = process->virtual_channel.stage == 0;
        status = osvgpu_wddm_setup_virtual_channel(process, &asked, &space);
        if (NT_SUCCESS(status))
            context->virtual_process = process;
        if (probed && NT_SUCCESS(status))
            osvgpu_wddm_overlap_channel(process, &overlap);
        /* The placement control: where the host puts the first pages of a
         * later space, one the probe did not put VidMm's page in. */
        if (!probed && fresh && NT_SUCCESS(status)) {
            later = TRUE;
            later_gpfifo = process->virtual_channel.gpfifo_gpu_va;
            later_push = process->virtual_channel.push_gpu_va;
        }
    }
#else
    if (followed) {
        status = osvgpu_wddm_setup_virtual_channel(process, &asked, &space);
        if (NT_SUCCESS(status))
            context->virtual_process = process;
    }
#endif
#if OSVGPU_INTERNAL_NVUMD_CONNECTIONS
    /* Card #603: a CUDA context's other connections, in the same TSG. */
    if (context->virtual_process != NULL && others != 0) {
        status = osvgpu_wddm_nvumd_open_connections(process, others,
            &context->connections);
        if (!NT_SUCCESS(status))
            context->virtual_process = NULL;
    }
#else
    (void)others;
#endif
#if OSVGPU_INTERNAL_VIRTUAL_FAULTS
    /* The channel this context runs on is the one made before the next reset
     * (card #604). */
    context->virtual_generation = (ULONG)InterlockedCompareExchange(
        (volatile LONG *)&process->virtual_generation, 0, 0);
#endif
#if OSVGPU_INTERNAL_CTX_RECREATE
    if (context->virtual_process)
        ++process->virtual_contexts;
#endif
    stage = process->virtual_channel.stage;
#if OSVGPU_INTERNAL_COMPUTE_BIND
    const ULONG compute_bind = process->virtual_channel.compute_bind;
    const ULONG compute_bind_status = process->virtual_channel.compute_bind_status;
    const ULONG compute_bind_value = process->virtual_channel.compute_bind_value;
    const ULONG compute_bind_polls = process->virtual_channel.compute_bind_polls;
#endif
    refused_function = adapter->gpuva_refused_function;
    refused_result = adapter->gpuva_refused_result;
    osvgpu_wddm_escape_unlock(adapter);

    if (asked) {
        osvgpu_wddm_record_qword(L"GpuVaSpaceStatusTrace", (ULONG)space);
        osvgpu_wddm_record_qword(L"GpuVaRefusedFunctionTrace",
                                 refused_function);
        osvgpu_wddm_record_qword(L"GpuVaHostResultTrace", refused_result);
    }
    if (followed) {
        osvgpu_wddm_record_qword(L"GpuVaVirtualContextStatusTrace",
                                 (ULONG)status);
        osvgpu_wddm_record_qword(L"GpuVaVirtualChannelStageTrace", stage);
#if OSVGPU_INTERNAL_COMPUTE_BIND
        /* Card #600: class bound on subchannel 1 and the host's completion
         * status; 0 in the low half once the release landed. */
        if (compute_bind != OSVGPU_VIRTUAL_COMPUTE_NONE) {
            osvgpu_wddm_record_qword(L"GpuVaVirtualComputeBindTrace",
                ((ULONGLONG)OSVGPU_ADA_COMPUTE_A << 32) | compute_bind_status);
            osvgpu_wddm_record_qword(L"GpuVaVirtualComputeBindValueTrace",
                ((ULONGLONG)compute_bind_polls << 32) | compute_bind_value);
        }
#endif
#if OSVGPU_INTERNAL_NVUMD_CONNECTIONS
        /* Other connections asked for, and the context's status. */
        if (others != 0)
            osvgpu_wddm_record_qword(L"GpuVaNvumdConnectionsTrace",
                ((ULONGLONG)others << 32) | (ULONG)status);
#endif
    }
#if OSVGPU_INTERNAL_GPUVA_OVERLAP_PROBE
    if (probed)
        osvgpu_wddm_overlap_record(&overlap);
    if (later) {
        osvgpu_wddm_record_qword(L"GpuVaOverlapLaterGpfifoVaTrace",
                                 later_gpfifo);
        osvgpu_wddm_record_qword(L"GpuVaOverlapLaterPushVaTrace", later_push);
    }
#endif
    return status;
}
#endif

static NTSTATUS APIENTRY osvgpu_wddm_create_context(
    HANDLE device_handle, INOUT_PDXGKARG_CREATECONTEXT args)
{
    osvgpu_wddm_device *device = (osvgpu_wddm_device *)device_handle;
    osvgpu_wddm_context *context;

    if (device == NULL || device->magic != OSVGPU_WDDM_DEVICE_MAGIC ||
        args == NULL || args->NodeOrdinal != 0)
        return STATUS_INVALID_PARAMETER;
    context = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*context),
                              OSVGPU_WDDM_CONTEXT_TAG);
    if (context == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    RtlZeroMemory(context, sizeof(*context));
    context->magic = OSVGPU_WDDM_CONTEXT_MAGIC;
    context->device = device;
    context->runtime_context = args->hContext;
    context->node_ordinal = args->NodeOrdinal;
    /* ContextInfo is an output structure. Do not let caller-provided or
     * uninitialized bytes advertise optional capabilities or reserved bits. */
    RtlZeroMemory(&args->ContextInfo, sizeof(args->ContextInfo));
    args->ContextInfo.DmaBufferSegmentSet = 1;
    /* Textured MRT is the largest draw packet. GPU push data still fits
     * the existing one-page encoder and semaphore layout. */
    enum { dma_buffer_size = 2 * PAGE_SIZE };
    C_ASSERT(sizeof(struct osvgpu_wddm_textured_mrt_draw) <= dma_buffer_size);
    args->ContextInfo.DmaBufferSize = dma_buffer_size;
    args->ContextInfo.DmaBufferPrivateDataSize =
        sizeof(osvgpu_wddm_dma_private);
    if (args->Flags.GdiContext) {
        args->ContextInfo.AllocationListSize =
            DXGK_ALLOCATION_LIST_SIZE_GDICONTEXT;
        args->ContextInfo.PatchLocationListSize =
            DXGK_ALLOCATION_LIST_SIZE_GDICONTEXT;
    } else {
        args->ContextInfo.AllocationListSize =
            OSVGPU_WDDM_ALLOCATION_LIST_SIZE;
        args->ContextInfo.PatchLocationListSize =
            OSVGPU_WDDM_PATCH_LIST_SIZE;
    }
    osvgpu_wddm_record_qword(L"CreateContextDmaBufferSizeTrace",
                             args->ContextInfo.DmaBufferSize);
    osvgpu_wddm_record_qword(L"CreateContextSegmentSetTrace",
                             args->ContextInfo.DmaBufferSegmentSet);
    osvgpu_wddm_record_qword(L"CreateContextAllocationListSizeTrace",
                             args->ContextInfo.AllocationListSize);
    osvgpu_wddm_record_qword(L"CreateContextPatchListSizeTrace",
                             args->ContextInfo.PatchLocationListSize);
    osvgpu_wddm_record_qword(L"CreateContextCapsTrace",
                             args->ContextInfo.Caps.Value);
    osvgpu_wddm_record_qword(L"CreateContextReservedTrace",
                             args->ContextInfo.Reserved);
    osvgpu_wddm_record_qword(L"CreateContextPagingNodeTrace",
                             args->ContextInfo.PagingCompanionNodeId);
#if OSVGPU_INTERNAL_GPUMMU
    uint32_t others = 0;
#if OSVGPU_INTERNAL_NVUMD_CONNECTIONS
    /* NVIDIA's CUDA context blob lists the context's other connections
     * (card #603); one that does not check gets no context. */
    if (args->Flags.VirtualAddressing &&
        osvgpu_nvumd_context_parse(args->pPrivateDriverData,
            args->PrivateDriverDataSize, &others) == OSVGPU_NVUMD_CONTEXT_BAD) {
        osvgpu_wddm_record_qword(L"GpuVaNvumdConnectionsTrace",
            (ULONG)STATUS_INVALID_PARAMETER);
        context->magic = 0;
        ExFreePoolWithTag(context, OSVGPU_WDDM_CONTEXT_TAG);
        return STATUS_INVALID_PARAMETER;
    }
#endif
    if (args->Flags.VirtualAddressing && !args->Flags.SystemContext &&
        !args->Flags.GdiContext && device->process != NULL &&
        !NT_SUCCESS(osvgpu_wddm_open_virtual_context(context, others))) {
        context->magic = 0;
        ExFreePoolWithTag(context, OSVGPU_WDDM_CONTEXT_TAG);
        return STATUS_NO_MEMORY;
    }
#endif
    args->hContext = context;
    return STATUS_SUCCESS;
}

#if OSVGPU_INTERNAL_GPUMMU && OSVGPU_INTERNAL_CTX_RECREATE
static VOID osvgpu_wddm_channel_freed(osvgpu_wddm_compute_channel *state);

static NTSTATUS osvgpu_wddm_retire_virtual_context(osvgpu_wddm_process *process)
{
    osvgpu_wddm_adapter *adapter = process->adapter;
    osvgpu_wddm_compute_channel *channel = &process->virtual_channel;
    if (--process->virtual_contexts || channel->stage < 6)
        return STATUS_SUCCESS;
#if OSVGPU_INTERNAL_NVUMD_CONNECTIONS
    if (!IsListEmpty(&process->nvumd_connections))
        return STATUS_DEVICE_BUSY;
#endif
    KIRQL irql;
    KeAcquireSpinLock(&adapter->graphics_submit_lock, &irql);
    BOOLEAN busy = FALSE;
    for (ULONG i = 0; i < adapter->graphics_queue_count; ++i) {
        ULONG index = (adapter->graphics_queue_head + i) % OSVGPU_WDDM_SUBMIT_QUEUE_SIZE;
        if (adapter->graphics_queue[index].compute_channel == channel)
            busy = TRUE;
    }
    KeReleaseSpinLock(&adapter->graphics_submit_lock, irql);
    if (busy || adapter->rpc_poisoned)
        return STATUS_DEVICE_BUSY;
    /* VidMm may populate the process space before its next CreateContext.
     * Release the whole hierarchy only when the mapping ledger is healthy
     * and empty. A partial free must prohibit reuse until process teardown. */
    if (!process->gpuva.runs && !process->gpuva.regions &&
        NT_SUCCESS(process->gpuva.failure) && NT_SUCCESS(process->gpuva.left_mapped)) {
        NTSTATUS status = osvgpu_wddm_destroy_virtual_channel(process);
        if (NT_SUCCESS(status)) {
            RtlZeroMemory(channel, sizeof(*channel));
            RtlZeroMemory(&process->gpuva, sizeof(process->gpuva));
        } else {
            process->gpuva.failure = status;
        }
        return status;
    }
    NTSTATUS status = osvgpu_wddm_free_rm_object(adapter, channel->tsg_handle,
                                                 channel->channel_handle);
    if (NT_SUCCESS(status))
        osvgpu_wddm_channel_freed(channel);
    return status;
}
#endif

static NTSTATUS APIENTRY osvgpu_wddm_destroy_context(HANDLE context_handle)
{
    osvgpu_wddm_context *context = (osvgpu_wddm_context *)context_handle;
    if (context == NULL || context->magic != OSVGPU_WDDM_CONTEXT_MAGIC)
        return STATUS_INVALID_PARAMETER;
#if OSVGPU_INTERNAL_GPUMMU
    if (context->virtual_process != NULL) {
#if OSVGPU_INTERNAL_NVUMD_SUBMIT
        osvgpu_wddm_busy_event(context->device->adapter, OsBusyDestroyContext,
            context->virtual_process->virtual_channel.vas_handle,
            context->virtual_process->virtual_channel.channel_handle);
        osvgpu_wddm_export_mapping_history(context->device->adapter);
#endif
        /* SubmitCommandVirtual can run above PASSIVE_LEVEL, so its counts
         * are recorded here. */
        const osvgpu_wddm_adapter *adapter = context->device->adapter;
#if OSVGPU_INTERNAL_NVUMD_SUBMIT_GUARD
        osvgpu_wddm_record_qword(L"NvUmdSubmitGuardRefusalsTrace",
                                 context->device->nvumd_guard_refusals);
#endif
        osvgpu_wddm_record_qword(L"GpuVaNvumdParsedEntriesTrace",
                                 adapter->gpuva_nvumd_parsed_entries);
        osvgpu_wddm_record_qword(L"GpuVaNvumdMultiConnectionTrace",
                                 adapter->gpuva_nvumd_multi_refusals);
        osvgpu_wddm_record_qword(L"GpuVaVirtualSubmitTrace",
                                 adapter->gpuva_virtual_submits);
        osvgpu_wddm_record_qword(L"GpuVaVirtualRefusedTrace",
                                 adapter->gpuva_virtual_refusals);
        osvgpu_wddm_record_qword(L"GpuVaVirtualRefusalTrace",
                                 adapter->gpuva_virtual_refusal);
        osvgpu_wddm_record_qword(L"NvUmdFixedAliasVaTrace",
                                 adapter->nvumd_fixed_alias_va);
        osvgpu_wddm_record_qword(L"NvUmdFixedAliasStatusTrace",
                                 adapter->nvumd_fixed_alias_status);
        /* Card #605, per PROVISIONAL escape: count << 32 | the first
         * request's +0x1C; its +0x30 | +0x34 << 32. */
        osvgpu_wddm_record_qword(L"NvUmdEscape0200001ETrace",
            ((ULONGLONG)(ULONG)adapter->nvumd_provisional_count[0] << 32) |
            adapter->nvumd_provisional_first[0][0]);
        osvgpu_wddm_record_qword(L"NvUmdEscape0200001EArgsTrace",
            ((ULONGLONG)adapter->nvumd_provisional_first[0][2] << 32) |
            adapter->nvumd_provisional_first[0][1]);
        osvgpu_wddm_record_qword(L"NvUmdEscape01000021Trace",
            ((ULONGLONG)(ULONG)adapter->nvumd_provisional_count[1] << 32) |
            adapter->nvumd_provisional_first[1][0]);
        osvgpu_wddm_record_qword(L"NvUmdEscape01000021ArgsTrace",
            ((ULONGLONG)adapter->nvumd_provisional_first[1][2] << 32) |
            adapter->nvumd_provisional_first[1][1]);
        /* Card #610: count << 32 | the first request's +0x30. */
        osvgpu_wddm_record_qword(L"NvUmdEscape01000140Trace",
            ((ULONGLONG)(ULONG)adapter->nvumd_provisional_count[2] << 32) |
            adapter->nvumd_provisional_first[2][1]);
#if OSVGPU_INTERNAL_VIRTUAL_CE
        /* Card #606: the copy-engine instance the host took for the
         * process's channel (0xffffffff if none) << 32 | its last answer. */
        {
            const osvgpu_wddm_compute_channel *channel =
                &context->virtual_process->virtual_channel;
            osvgpu_wddm_record_qword(L"GpuVaVirtualCopyEngineTrace",
                ((ULONGLONG)(channel->ce_state == OSVGPU_VIRTUAL_CE_BOUND ?
                    channel->ce_instance : OSVGPU_VIRTUAL_CE_NO_INSTANCE) << 32) |
                channel->ce_status);
        }
#endif
#if OSVGPU_INTERNAL_VIRTUAL_FAULTS
        /* Card #604: channel errors reported << 32 | heads past the deadline;
         * the notifier's info32 | info16 << 32 | status << 48 and the head's
         * GP_GET at the last of them. */
        osvgpu_wddm_record_qword(L"GpuVaVirtualFaultTrace",
            ((ULONGLONG)adapter->gpuva_virtual_faults << 32) |
            adapter->gpuva_virtual_overdue);
        osvgpu_wddm_record_qword(L"GpuVaVirtualErrorNotifierTrace",
                                 adapter->gpuva_error_seen);
        osvgpu_wddm_record_qword(L"GpuVaVirtualErrorGpGetTrace",
                                 adapter->gpuva_error_gpget);
#endif
    }
#endif
#if OSVGPU_INTERNAL_NVUMD_CONNECTIONS
    /* The OS has retired the context's packets. Its other channels go now; a
     * free the host refused leaves them listed in the process, which tries
     * again before it frees the TSG. */
    if (context->connections != NULL) {
        osvgpu_wddm_process *process = context->virtual_process;
        osvgpu_wddm_adapter *adapter = process->adapter;
        ExAcquireFastMutex(&adapter->escape_mutex);
        const NTSTATUS closed = osvgpu_wddm_nvumd_close_connections(process,
            context->connections);
        const ULONG routed = adapter->gpuva_nvumd_routed;
        osvgpu_wddm_escape_unlock(adapter);
        context->connections = NULL;
        osvgpu_wddm_record_qword(L"GpuVaNvumdRoutedTrace", routed);
        osvgpu_wddm_record_qword(L"GpuVaNvumdConnectionsCloseTrace",
                                 (ULONG)closed);
    }
#endif
#if OSVGPU_INTERNAL_GPUMMU && OSVGPU_INTERNAL_CTX_RECREATE
    if (context->virtual_process) {
        osvgpu_wddm_process *process = context->virtual_process;
        ExAcquireFastMutex(&process->adapter->escape_mutex);
        NTSTATUS retired = osvgpu_wddm_retire_virtual_context(process);
        osvgpu_wddm_escape_unlock(process->adapter);
        osvgpu_wddm_record_qword(L"NvUmdContextRetireStatusTrace", (ULONG)retired);
    }
#endif
    context->magic = 0;
    ExFreePoolWithTag(context, OSVGPU_WDDM_CONTEXT_TAG);
    return STATUS_SUCCESS;
}

/* Accept one bounded UMD clear command. The UMD supplies an allocation-list
 * index, never a GPU address. Emit a native NV9097 stream using the GPUVA
 * assigned to that KMD-owned allocation. */
/* Resolve an RTV slice from the private allocation and its pinned extent.
 * The existing single-target encoders receive only this layer's address. */
static BOOLEAN osvgpu_wddm_rg32_render_slice(const osvgpu_wddm_allocation *allocation,
    ULONG selector, ULONGLONG *address, ULONG *bytes)
{
    struct osvgpu_array_span span;
    const ULONGLONG base = allocation->gpu_virtual_address;
    if (!OSVGPU_INTERNAL_RG32_ARRAY_STORAGE || allocation->is_standard ||
        MmGetMdlByteCount(allocation->backing_mdl) != allocation->desc.allocation_bytes ||
        !base || base % OSVGPU_PAGE_BYTES || base >= OSVGPU_GPFIFO_GPU_VA_LIMIT ||
        allocation->desc.allocation_bytes > OSVGPU_GPFIFO_GPU_VA_LIMIT - base ||
        osvgpu_rg32_render_slice(&allocation->desc, selector, &span))
        return FALSE;
    *address = base + span.begin;
    *bytes = span.end - span.begin;
    return TRUE;
}

static NTSTATUS APIENTRY osvgpu_wddm_render_clear_only(
    HANDLE context_handle, INOUT_PDXGKARG_RENDER args)
{
    osvgpu_wddm_context *context = (osvgpu_wddm_context *)context_handle;
    osvgpu_wddm_adapter *adapter;
    osvgpu_wddm_command command;
    osvgpu_wddm_dma_private *dma_private;
    osvgpu_wddm_allocation *allocation = NULL;
    uint32_t push[OSVGPU_NV9097_CLEAR_DWORDS];
    size_t clear_dwords = 0;
    NTSTATUS status;

    osvgpu_wddm_record_qword(L"WddmRenderEntryTrace", 1u);
    if (context == NULL || context->magic != OSVGPU_WDDM_CONTEXT_MAGIC ||
        context->device == NULL ||
        context->device->magic != OSVGPU_WDDM_DEVICE_MAGIC || args == NULL ||
        args->pCommand == NULL ||
        args->CommandLength != sizeof(command) || args->pDmaBuffer == NULL ||
        args->pDmaBufferPrivateData == NULL ||
        args->DmaBufferPrivateDataSize < sizeof(*dma_private) ||
        args->pAllocationList == NULL || args->AllocationListSize != 1) {
        osvgpu_wddm_record_qword(L"WddmRenderRejectStageTrace", 1u);
        return STATUS_INVALID_PARAMETER;
    }
    adapter = context->device->adapter;
    if (adapter == NULL) {
        osvgpu_wddm_record_qword(L"WddmRenderRejectStageTrace", 2u);
        return STATUS_INVALID_PARAMETER;
    }

    __try {
        RtlCopyMemory(&command, args->pCommand, sizeof(command));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        osvgpu_wddm_record_qword(L"WddmRenderRejectStageTrace", 3u);
        return STATUS_INVALID_PARAMETER;
    }
    BOOLEAN depth = command.operation == OSVGPU_WDDM_COMMAND_CLEAR_DEPTH;
    BOOLEAN bgrx = command.format == OSVGPU_DXGI_FORMAT_BGRX8_UNORM;
    ULONG texel_bytes = depth ? osvgpu_depth_sample_bytes(command.format) :
        osvgpu_color_texel_bytes(command.format);
    if (command.magic != OSVGPU_WDDM_COMMAND_MAGIC ||
        command.version != OSVGPU_WDDM_COMMAND_VERSION ||
        command.size != sizeof(command) ||
        (!depth && command.operation != OSVGPU_WDDM_COMMAND_CLEAR_TARGET) ||
        (osvgpu_bgrx8_format(command.format) && (!bgrx || command.reserved)) ||
        command.allocation_index != 0 || (depth && command.reserved) ||
        command.width == 0 || command.height == 0 ||
        command.width > 0xffffu || command.height > 0xffffu ||
        !texel_bytes || command.pitch < (ULONGLONG)command.width * texel_bytes ||
        (ULONGLONG)command.pitch * command.height > MAXULONG ||
        (depth && command.rgba[3])) {
        osvgpu_wddm_record_qword(L"WddmRenderRejectStageTrace", 4u);
        return STATUS_INVALID_PARAMETER;
    }

    allocation = (osvgpu_wddm_allocation *)
        args->pAllocationList[command.allocation_index].hDeviceSpecificAllocation;
    if (!args->pAllocationList[command.allocation_index].WriteOperation ||
        allocation == NULL || allocation->magic !=
            OSVGPU_WDDM_ALLOCATION_MAGIC || allocation->backing_mdl == NULL ||
        allocation->gpu_virtual_address == 0 ||
        allocation->desc.width != command.width ||
        allocation->desc.height != command.height ||
        allocation->desc.pitch != command.pitch ||
        allocation->desc.format != command.format ||
        (bgrx && (allocation->is_standard || allocation->desc.flags)) ||
        (depth && allocation->desc.flags != OSVGPU_UMD_RESOURCE_DEPTH &&
         osvgpu_depth_samples(allocation->desc.flags) == 1) ||
        allocation->desc.allocation_bytes <
            (ULONGLONG)command.pitch * command.height)
    {
        osvgpu_wddm_record_qword(L"WddmRenderRejectStageTrace", 5u);
        return STATUS_INVALID_PARAMETER;
    }

    BOOLEAN tiled = !depth && allocation->desc.flags ==
        (OSVGPU_UMD_RESOURCE_TILED_MIPS | (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT));
    ULONGLONG target_address = allocation->gpu_virtual_address;
    ULONG target_bytes = allocation->desc.allocation_bytes;
    if (command.reserved) {
        if (!osvgpu_wddm_rg32_render_slice(allocation, command.reserved,
                &target_address, &target_bytes))
            return STATUS_INVALID_PARAMETER;
        tiled = TRUE;
    }
    const UINT samples = depth ? osvgpu_depth_samples(allocation->desc.flags) :
        osvgpu_color_samples(allocation->desc.flags);
    const BOOLEAN msaa = !depth && samples > 1;
    if (msaa && (allocation->is_standard ||
        !osvgpu_4x_color_format(command.format) ||
        !osvgpu_color_msaa_backing_matches(command.format, command.width, command.height,
            command.pitch, allocation->desc.allocation_bytes, samples)))
        return STATUS_INVALID_PARAMETER;
    if (!depth && !tiled && !msaa &&
        (allocation->desc.flags || texel_bytes != sizeof(ULONG)))
        return STATUS_INVALID_PARAMETER;

    const BOOLEAN depth_msaa = depth && samples > 1;
    if (depth_msaa && (allocation->is_standard ||
        (command.format != OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT &&
         !(OSVGPU_INTERNAL_D3D_MSAA_EXTENDED && command.format == OSVGPU_DXGI_FORMAT_D32_FLOAT))))
        return STATUS_INVALID_PARAMETER;
    if ((depth_msaa ? osvgpu_encode_c997_typed_depth_clear_msaa(target_address,
            command.width, command.height, command.pitch, target_bytes, command.format, samples,
            command.rgba[0], command.rgba[1], command.rgba[2],
            push, RTL_NUMBER_OF(push), &clear_dwords) :
         depth ? osvgpu_encode_c997_depth_clear(allocation->gpu_virtual_address,
            command.width, command.height, command.pitch, allocation->desc.allocation_bytes,
            command.format, command.rgba[0], command.rgba[1], command.rgba[2],
            push, RTL_NUMBER_OF(push), &clear_dwords) :
         msaa ? osvgpu_encode_c997_msaa_color_clear(allocation->gpu_virtual_address,
            command.pitch, command.width, command.height, allocation->desc.allocation_bytes,
            command.format, samples, command.rgba, push, RTL_NUMBER_OF(push), &clear_dwords) :
         tiled ? osvgpu_encode_c997_tiled_color_clear(target_address,
            command.pitch, command.width, command.height, target_bytes,
            command.format, command.rgba, push, RTL_NUMBER_OF(push), &clear_dwords) :
         osvgpu_encode_c997_linear_color_clear(
            allocation->gpu_virtual_address, command.pitch, command.width,
            command.height, command.format, command.rgba, push, RTL_NUMBER_OF(push),
            &clear_dwords)) != OSVGPU_OK ||
        clear_dwords == 0 || clear_dwords > RTL_NUMBER_OF(push))
    {
        osvgpu_wddm_record_qword(L"WddmRenderRejectStageTrace", 6u);
        return STATUS_DEVICE_PROTOCOL_ERROR;
    }

#if OSVGPU_EXPERIMENTAL_CLEAR_REFERENCE
    const BOOLEAN patch_clear = tiled && !command.reserved &&
        osvgpu_wddm_clear_reference_shape(allocation);
    if (patch_clear && (!allocation->clear_reference_id ||
        !osvgpu_wddm_clear_reference_fixed(allocation)))
        return STATUS_INVALID_PARAMETER;
    if (patch_clear && !args->PatchLocationListOutSize)
        return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
    if (patch_clear && (!args->pPatchLocationListOut || args->MultipassOffset))
        return STATUS_INVALID_PARAMETER;
#endif
    /* Translate into scratch first. A retry can supply a larger DMA
     * buffer without advancing either the command or DMA cursor. */
    if (clear_dwords * sizeof(ULONG) > args->DmaSize)
        return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;

    /* Encoders write the shared RPC page before rpc_exchange takes its
     * submission lock. Serialize construction, submission, and reply parsing
     * with allocation/map/free callers, not just the doorbell exchange. */
    ExAcquireFastMutex(&adapter->escape_mutex);
    status = osvgpu_wddm_setup_graphics_channel(adapter);
    osvgpu_wddm_escape_unlock(adapter);
    if (!NT_SUCCESS(status)) {
        osvgpu_wddm_record_qword(L"WddmRenderSetupStatusTrace",
                                 (ULONGLONG)(ULONG)status);
        return status;
    }

    RtlCopyMemory(args->pDmaBuffer, push, clear_dwords * sizeof(ULONG));
    args->pDmaBuffer = (PUCHAR)args->pDmaBuffer +
                      clear_dwords * sizeof(ULONG);

    dma_private = (osvgpu_wddm_dma_private *)args->pDmaBufferPrivateData;
    dma_private->magic = OSVGPU_WDDM_DMA_PRIVATE_MAGIC;
    dma_private->size = sizeof(*dma_private);
    dma_private->dma_buffer = (PUCHAR)args->pDmaBuffer -
                              clear_dwords * sizeof(ULONG);
    dma_private->dma_bytes = (ULONG)(clear_dwords * sizeof(ULONG));
    dma_private->reserved = 0;
    dma_private->has_textures = 0;
#if OSVGPU_EXPERIMENTAL_CLEAR_REFERENCE
    if (patch_clear) {
        dma_private->reserved = OSVGPU_WDDM_CLEAR_REFERENCE_KIND;
        dma_private->clear_reference.generation = allocation->clear_reference_id;
        dma_private->clear_reference.host_va = target_address;
        /* Submit has no DMA CPU pointer. Keep the exact prepatched clear
         * bytes in the private record, independent of DMA kernel mappings. */
        RtlCopyMemory(dma_private->clear_reference.dma, push,
                      sizeof(dma_private->clear_reference.dma));
        dma_private->clear_reference.patch_confirmed = 0;
        dma_private->dma_buffer = NULL;
        *args->pPatchLocationListOut++ = (D3DDDI_PATCHLOCATIONLIST){
            .AllocationIndex = 0,
            .SlotId = DXGK_PRESENT_DESTINATION_INDEX,
            .DriverId = OSVGPU_WDDM_CLEAR_PATCH_ID,
            .PatchOffset = OSVGPU_NV9097_CLEAR_ADDRESS_DWORD * sizeof(ULONG),
        };
    }
#endif

    osvgpu_wddm_record_qword(L"RenderClearAllocationGpuVaTrace",
                             allocation->gpu_virtual_address);
    osvgpu_wddm_record_qword(L"RenderClearDmaBytesTrace", args->DmaSize);
    osvgpu_wddm_record_qword(L"RenderClearDmaUsedBytesTrace",
                             clear_dwords * sizeof(ULONG));
    osvgpu_wddm_record_qword(L"RenderClearEmbeddedGpuVaTrace",
                             target_address);
    osvgpu_wddm_record_qword(L"WddmRenderRejectStageTrace", 0u);
    return STATUS_SUCCESS;
}

static NTSTATUS osvgpu_wddm_setup_twod(osvgpu_wddm_adapter *adapter);
static BOOLEAN osvgpu_wddm_copy_surface(const osvgpu_wddm_allocation *allocation,
    osvgpu_twod_surface *surface);

static NTSTATUS osvgpu_wddm_emit_draw(osvgpu_wddm_adapter *adapter,
    INOUT_PDXGKARG_RENDER args, const struct osvgpu_wddm_draw *draw,
    BOOLEAN batched, const uint32_t *push, size_t *words)
{
    if (!batched) {
        if (*words * sizeof(ULONG) > args->DmaSize)
            return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
        RtlCopyMemory(args->pDmaBuffer, push, *words * sizeof(ULONG));
        return STATUS_SUCCESS;
    }
    UINT linear_index = args->AllocationListSize - 1u;
    const osvgpu_wddm_allocation *linear_ref = args->pAllocationList[linear_index].hDeviceSpecificAllocation;
    osvgpu_twod_surface linear, tiled;
    if (!draw->depth_control || !args->pAllocationList[linear_index].WriteOperation ||
        !osvgpu_wddm_copy_surface(linear_ref, &linear) ||
        !osvgpu_wddm_copy_surface(args->pAllocationList[draw->target].hDeviceSpecificAllocation, &tiled))
        return STATUS_INVALID_PARAMETER;
    for (UINT i = 0; i < linear_index; ++i) {
        const osvgpu_wddm_allocation *ref = args->pAllocationList[i].hDeviceSpecificAllocation;
        if (ref->gpu_virtual_address == linear.gpu_va) return STATUS_INVALID_PARAMETER;
    }
    UINT x = 0, y = 0, width = draw->width, height = draw->height;
    if (draw->flags & OSVGPU_DRAW_SCISSOR) {
        x = (UINT)draw->scissor[0]; y = (UINT)draw->scissor[1];
        width = (UINT)draw->scissor[2] - x; height = (UINT)draw->scissor[3] - y;
    }
    size_t output_words;
    const size_t capacity = min(args->DmaSize, OSVGPU_GRAPHICS_SEMA_CPU_OFF) / sizeof(ULONG);
    int result = osvgpu_encode_c997_backed_draw(&linear, &tiled, x, y, width,
        height, push, *words, args->pDmaBuffer, capacity, &output_words);
    if (result == OSVGPU_DRAW_NO_SPACE)
        return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
    if (result != OSVGPU_OK)
        return STATUS_INVALID_PARAMETER;
    NTSTATUS status = osvgpu_wddm_setup_twod(adapter);
    if (!NT_SUCCESS(status)) return status;
    *words = output_words;
    return STATUS_SUCCESS;
}

/* Draw validation has checked that each referenced index is in bounds. */
static BOOLEAN osvgpu_wddm_draw_write_access(const struct osvgpu_wddm_draw *draw,
    const DXGK_ALLOCATIONLIST *allocations)
{
    if (!(draw->flags & OSVGPU_DRAW_DEPTH_ONLY) &&
        !allocations[draw->target].WriteOperation)
        return FALSE;
    const UINT depth_ref = draw->depth_control & OSVGPU_DRAW_DEPTH_INDEX_MASK;
    return !osvgpu_draw_writes_depth(draw) ||
        (depth_ref != 0 && allocations[depth_ref - 1u].WriteOperation);
}

/* Attachment ordinals have already been bounded by packet validation. */
static BOOLEAN osvgpu_wddm_mrt_write_access(const struct osvgpu_wddm_mrt_draw *mrt,
    const DXGK_ALLOCATIONLIST *allocations, UINT count)
{
    for (UINT slot = 1; slot < mrt->target_count; ++slot) {
        const UINT index = mrt->additional_targets[slot - 1] & ~OSVGPU_DRAW_TARGET_SRGB;
        if (index >= count || !allocations[index].WriteOperation) return FALSE;
    }
    return TRUE;
}

#if OSVGPU_INTERNAL_PLANE_VIEWS
static BOOLEAN osvgpu_wddm_draw_plane(struct osvgpu_draw_allocation *view,
    const struct osvgpu_wddm_draw *draw, UINT index, BOOLEAN write)
{
    if (osvgpu_plane_view_format(view->format) == view->format) return TRUE;
    if (index != draw->target) return !write && osvgpu_planar(view->format);
    return write && osvgpu_draw_plane_view(view, draw->format);
}
#endif

/* Resolve every address through the OS-owned allocation list before encoding
 * an experimental resource-free draw into the scheduler DMA buffer. */
static BOOLEAN osvgpu_wddm_draw_render_slice(struct osvgpu_draw_allocation *view,
    const osvgpu_wddm_allocation *allocation, ULONG selector)
{
    ULONGLONG address;
    ULONG bytes;
    if (!osvgpu_wddm_rg32_render_slice(allocation, selector, &address, &bytes))
        return FALSE;
    view->gpu_va = address;
    view->bytes = bytes;
    view->flags = OSVGPU_UMD_RESOURCE_TILED_MIPS | (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    return TRUE;
}

#if OSVGPU_INTERNAL_TESSELLATION_DRAW
/* The pair the encoder takes, from the command's values. Every field the
 * encoder does not get from the command is zero or a constant of this
 * profile. */
static void osvgpu_wddm_tessellation_program_from_command(struct osvgpu_compiled_program *program,
    uint32_t stage, const struct osvgpu_wddm_tessellation_program *command, void *not_read)
{
    program->size = sizeof(*program);
    program->abi = OSVGPU_COMPILER_ABI;
    program->stage = stage;
    program->sm = 89;
    program->code_bytes = command->code_bytes;
    program->gprs = command->gprs;
    RtlCopyMemory(program->sph, command->sph, sizeof(command->sph));
    /* The encoder only tests that code is not null: the GPU reads the image
     * from the allocation. */
    program->code = not_read;
}

static NTSTATUS osvgpu_wddm_encode_tessellation(const struct osvgpu_wddm_draw *draw,
    const struct osvgpu_wddm_tessellation_draw *command,
    const struct osvgpu_draw_allocation *views, UINT count, uint64_t write_mask,
    uint32_t *push, size_t *words, int *result)
{
    struct osvgpu_tessellation_pair *pair = ExAllocatePool2(POOL_FLAG_NON_PAGED,
        sizeof(*pair), OSVGPU_WDDM_CONTEXT_TAG);
    if (!pair) return STATUS_INSUFFICIENT_RESOURCES;
    RtlZeroMemory(pair, sizeof(*pair));
    osvgpu_wddm_tessellation_program_from_command(&pair->hull, OSVGPU_TESS_HULL,
        &command->hull, pair);
    osvgpu_wddm_tessellation_program_from_command(&pair->domain, OSVGPU_TESS_DOMAIN,
        &command->domain, pair);
    pair->input_control_points = command->input_control_points;
    pair->output_control_points = command->output_control_points;
    pair->control_point_register = command->control_point_register;
    pair->control_point_mask = command->control_point_mask;
    pair->outer_factor_count = command->outer_factor_count;
    pair->inner_factor_count = command->inner_factor_count;
    pair->tessellator_domain = command->tessellator_domain;
    pair->partitioning = command->partitioning;
    pair->output_primitive = command->output_primitive;
    *result = osvgpu_encode_c997_tessellation_draw(draw, pair, command->hs, command->ds,
        views, count, write_mask, push, OSVGPU_C997_DRAW_MAX_DWORDS, words);
    ExFreePoolWithTag(pair, OSVGPU_WDDM_CONTEXT_TAG);
    return STATUS_SUCCESS;
}
#endif

static NTSTATUS osvgpu_wddm_render_draw(HANDLE context_handle, INOUT_PDXGKARG_RENDER args, ULONG operation)
{
    osvgpu_wddm_context *context = context_handle;
    union {
        struct osvgpu_wddm_draw draw;
        struct osvgpu_wddm_indexed_mrt_draw indexed;
        struct osvgpu_wddm_geometry_draw geometry;
#if OSVGPU_INTERNAL_D3D11_DDI
        struct osvgpu_wddm_geometry_viewport_draw geometry_viewports;
#endif
        struct osvgpu_wddm_tessellation_draw tessellation;
    } packet;
    const BOOLEAN geometry = OSVGPU_INTERNAL_GEOMETRY_DRAW &&
        operation == OSVGPU_WDDM_COMMAND_GEOMETRY_DRAW;
    const BOOLEAN tessellation = OSVGPU_INTERNAL_TESSELLATION_DRAW &&
        operation == OSVGPU_WDDM_COMMAND_TESSELLATION_DRAW;
#if OSVGPU_INTERNAL_TESSELLATION_DRAW
    struct osvgpu_wddm_draw patches = {0};
#endif
    const BOOLEAN indexed_mrt = operation == OSVGPU_WDDM_COMMAND_INDEXED_MRT_DRAW;
    const BOOLEAN mrt = indexed_mrt || operation == OSVGPU_WDDM_COMMAND_MRT_DRAW;
    struct osvgpu_wddm_draw command;
    SIZE_T packet_bytes = tessellation ? sizeof(packet.tessellation) :
        geometry ? sizeof(packet.geometry) :
        indexed_mrt ? sizeof(packet.indexed) : mrt ? sizeof(packet.indexed.mrt) : sizeof(command);
#if OSVGPU_INTERNAL_D3D11_DDI
    if (geometry && args && args->CommandLength == sizeof(packet.geometry_viewports))
        packet_bytes = sizeof(packet.geometry_viewports);
#endif
    struct osvgpu_draw_allocation views[OSVGPU_DRAW_MAX_ALLOCATIONS];
    uint32_t reason = 0;
    int result;
    uint32_t *push;
    size_t words = 0;
    NTSTATUS status;
    osvgpu_wddm_adapter *adapter;
    osvgpu_wddm_dma_private *dma_private;
    C_ASSERT((OSVGPU_C997_4X_DRAW_MAX_DWORDS + OSVGPU_C997_SAMPLE_DWORDS) *
        sizeof(ULONG) <= OSVGPU_GRAPHICS_SEMA_CPU_OFF);
    C_ASSERT(OSVGPU_C997_BACKED_DRAW_MAX_DWORDS * sizeof(ULONG) <= OSVGPU_GRAPHICS_SEMA_CPU_OFF);
    C_ASSERT(OSVGPU_GRAPHICS_SEMA_CPU_OFF + 0x20u + OSVGPU_HOST_SEMA_DWORDS * sizeof(ULONG) <= PAGE_SIZE);
    if (!context || context->magic != OSVGPU_WDDM_CONTEXT_MAGIC ||
        !context->device || context->device->magic != OSVGPU_WDDM_DEVICE_MAGIC ||
        !context->device->adapter || !args || !args->pCommand ||
        args->CommandLength != packet_bytes || !args->pAllocationList ||
        !args->AllocationListSize || args->AllocationListSize > RTL_NUMBER_OF(views) ||
        !args->pDmaBuffer || !args->pDmaBufferPrivateData ||
        args->DmaBufferPrivateDataSize < sizeof(osvgpu_wddm_dma_private))
        return STATUS_INVALID_PARAMETER;
    __try {
        RtlCopyMemory(&packet, args->pCommand, packet_bytes);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return STATUS_INVALID_PARAMETER;
    }
    command = packet.draw;
    if (command.operation != operation) return STATUS_INVALID_PARAMETER;
    if (geometry || tessellation) {
        if (command.size != packet_bytes || args->AllocationListSize != (tessellation ? 6u : 5u) ||
            (command.flags & OSVGPU_DRAW_BATCHED_BACKING))
            return STATUS_INVALID_PARAMETER;
        command.size = sizeof(command);
        command.operation = OSVGPU_WDDM_COMMAND_DRAW;
    }
#if OSVGPU_INTERNAL_TESSELLATION_DRAW
    if (tessellation) {
        /* The encoder takes the command with its patch topology and checks it.
         * The checks below, which bound every allocation index before it is
         * used, take the same draw as a triangle list, as the encoder does. */
        patches = command;
        command.topology = 4;
    }
#endif
    if (mrt) {
        if (packet.indexed.mrt.target_count < 2 || packet.indexed.mrt.target_count > OSVGPU_DRAW_COLOR_TARGETS ||
            (command.flags & (OSVGPU_DRAW_DEPTH_ONLY | OSVGPU_DRAW_BATCHED_BACKING)))
            return STATUS_INVALID_PARAMETER;
        command.size = sizeof(command);
        command.operation = OSVGPU_WDDM_COMMAND_DRAW;
        if (indexed_mrt) {
            command.first = 0;
            command.count = 1;
        }
    }
    const BOOLEAN batched = (command.flags & OSVGPU_DRAW_BATCHED_BACKING) != 0;
    const UINT draw_allocations = args->AllocationListSize - (batched ? 1u : 0u);
    command.flags &= ~OSVGPU_DRAW_BATCHED_BACKING;
    uint64_t write_mask = 0;
    RtlZeroMemory(views, sizeof(views));
    for (UINT i = 0; i < args->AllocationListSize; ++i) {
        osvgpu_wddm_allocation *allocation =
            args->pAllocationList[i].hDeviceSpecificAllocation;
        if (!allocation || allocation->magic != OSVGPU_WDDM_ALLOCATION_MAGIC ||
            !allocation->backing_mdl)
            return STATUS_INVALID_PARAMETER;
        if ((geometry || tessellation) && args->pAllocationList[i].WriteOperation)
            write_mask |= UINT64_C(1) << i;
        views[i].gpu_va = allocation->gpu_virtual_address;
        views[i].bytes = allocation->desc.allocation_bytes;
        views[i].flags = allocation->desc.flags;
        views[i].width = allocation->desc.width;
        views[i].height = allocation->desc.height;
        views[i].pitch = allocation->desc.pitch;
        views[i].format = allocation->desc.format;
#if OSVGPU_INTERNAL_PLANE_VIEWS
        if (!osvgpu_wddm_draw_plane(&views[i], &command, i, args->pAllocationList[i].WriteOperation))
            return STATUS_INVALID_PARAMETER;
#endif
    }
    result = osvgpu_draw_validate(&command, views, draw_allocations, &reason);
    if (result) {
        osvgpu_wddm_record_qword(L"WddmDrawValidationStatusTrace", (ULONG)result);
        osvgpu_wddm_record_qword(L"WddmDrawValidationReasonTrace", reason);
        return result == OSVGPU_DRAW_UNSUPPORTED ?
            STATUS_NOT_SUPPORTED : STATUS_INVALID_PARAMETER;
    }
    if (!osvgpu_wddm_draw_write_access(&command, args->pAllocationList) ||
        (mrt && !osvgpu_wddm_mrt_write_access(&packet.indexed.mrt, args->pAllocationList, draw_allocations))) {
        osvgpu_wddm_record_qword(L"WddmDrawValidationStatusTrace", (ULONG)OSVGPU_DRAW_INVALID);
        osvgpu_wddm_record_qword(L"WddmDrawValidationReasonTrace", 10u);
        return STATUS_INVALID_PARAMETER;
    }
    const size_t capacity = operation == OSVGPU_WDDM_COMMAND_DRAW &&
        max(osvgpu_color_samples(views[command.target].flags), osvgpu_depth_samples(views[command.target].flags)) > 1 ?
        OSVGPU_C997_4X_DRAW_MAX_DWORDS : OSVGPU_C997_DRAW_MAX_DWORDS;
    push = ExAllocatePool2(POOL_FLAG_NON_PAGED,
        capacity * sizeof(ULONG), OSVGPU_WDDM_CONTEXT_TAG);
    if (!push) return STATUS_INSUFFICIENT_RESOURCES;
#if OSVGPU_INTERNAL_TESSELLATION_DRAW
    if (tessellation) {
        status = osvgpu_wddm_encode_tessellation(&patches, &packet.tessellation, views,
            draw_allocations, write_mask, push, &words, &result);
        if (!NT_SUCCESS(status)) {
            ExFreePoolWithTag(push, OSVGPU_WDDM_CONTEXT_TAG);
            return status;
        }
    } else
#endif
    result = geometry ?
        osvgpu_encode_c997_geometry_draw(&packet.geometry, packet_bytes, views, draw_allocations,
            write_mask, push, OSVGPU_C997_DRAW_MAX_DWORDS, &words) : indexed_mrt ?
        osvgpu_encode_c997_indexed_mrt_draw(&packet.indexed, packet_bytes, views, draw_allocations,
            push, OSVGPU_C997_DRAW_MAX_DWORDS, &words) : mrt ?
        osvgpu_encode_c997_mrt_draw(&packet.indexed.mrt, packet_bytes, views, draw_allocations,
            push, OSVGPU_C997_DRAW_MAX_DWORDS, &words) :
        osvgpu_encode_c997_draw(&command, views, draw_allocations,
            push, capacity, &words);
    if (result || !words || words > capacity) {
        ExFreePoolWithTag(push, OSVGPU_WDDM_CONTEXT_TAG);
        return result == OSVGPU_DRAW_UNSUPPORTED ? STATUS_NOT_SUPPORTED : STATUS_INVALID_PARAMETER;
    }
    if ((geometry || tessellation) && words * sizeof(ULONG) > args->DmaSize) {
        ExFreePoolWithTag(push, OSVGPU_WDDM_CONTEXT_TAG);
        return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
    }
    adapter = context->device->adapter;
    ExAcquireFastMutex(&adapter->escape_mutex);
    status = osvgpu_wddm_setup_graphics_channel(adapter);
    osvgpu_wddm_escape_unlock(adapter);
    if (!NT_SUCCESS(status)) {
        ExFreePoolWithTag(push, OSVGPU_WDDM_CONTEXT_TAG);
        return status;
    }
    status = osvgpu_wddm_emit_draw(adapter, args, &command, batched, push, &words);
    ExFreePoolWithTag(push, OSVGPU_WDDM_CONTEXT_TAG);
    if (!NT_SUCCESS(status)) return status;
    dma_private = args->pDmaBufferPrivateData;
    dma_private->magic = OSVGPU_WDDM_DMA_PRIVATE_MAGIC;
    dma_private->size = sizeof(*dma_private);
    dma_private->dma_buffer = args->pDmaBuffer;
    dma_private->dma_bytes = (ULONG)(words * sizeof(ULONG));
    dma_private->reserved = 0;
    dma_private->has_textures = 0;
    args->pDmaBuffer = (PUCHAR)args->pDmaBuffer + dma_private->dma_bytes;
    /* Completion belongs to SubmitCommand's hardware fence, not Render. */
    return STATUS_SUCCESS;
}

static NTSTATUS osvgpu_wddm_bc1_draw_allocation(const osvgpu_wddm_allocation *allocation)
{
    struct osvgpu_mip_layout layout;
    const BOOLEAN tiled = (allocation->desc.flags & OSVGPU_UMD_RESOURCE_TILED_BC1_SRGB) != 0;
    if (!OSVGPU_INTERNAL_BC1_SRGB_SAMPLE || (tiled && !OSVGPU_BC1_MIP_SAMPLE_BUILD))
        return STATUS_NOT_SUPPORTED;
    if (!allocation->backing_mdl ||
        MmGetMdlByteCount(allocation->backing_mdl) != allocation->desc.allocation_bytes ||
        osvgpu_bc_layout_from_resource(&allocation->desc, &layout) ||
        (!tiled && layout.count != 1))
        return STATUS_INVALID_PARAMETER;
    return STATUS_SUCCESS;
}

static BOOLEAN osvgpu_wddm_bc3_srgb_draw_allowed(const struct osvgpu_wddm_draw *draw,
    const struct osvgpu_draw_textures *textures, UINT index, UINT count, BOOLEAN write)
{
    return OSVGPU_INTERNAL_BC3_SRGB_DRAW && draw->operation == OSVGPU_WDDM_COMMAND_INDEXED_DRAW &&
        !(draw->flags & (OSVGPU_DRAW_BATCHED_BACKING | OSVGPU_DRAW_RT_LAYER_MASK | OSVGPU_DRAW_DEPTH_ONLY)) &&
        !draw->depth_control && draw->instances == 1 && !draw->first_instance &&
        draw->target < count && textures->allocations[1][0] == index && !write &&
        textures->views[1][0].format == OSVGPU_DXGI_FORMAT_BC3_UNORM_SRGB &&
        osvgpu_bc3_srgb_material_bindings(textures);
}

static NTSTATUS osvgpu_wddm_render_textured_private(HANDLE context_handle, INOUT_PDXGKARG_RENDER args,
    PVOID storage,struct osvgpu_draw_allocation *views,ULONG operation)
{
    const BOOLEAN indexed = operation == OSVGPU_WDDM_COMMAND_INDEXED_DRAW;
    const BOOLEAN mrt = operation == OSVGPU_WDDM_COMMAND_TEXTURED_MRT_DRAW;
#if OSVGPU_INTERNAL_D3D11_DDI
    const BOOLEAN viewports = !indexed && !mrt && args &&
        args->CommandLength == sizeof(struct osvgpu_wddm_viewport_draw);
#else
    const BOOLEAN viewports = FALSE;
#endif
    struct osvgpu_wddm_textured_draw *packet = storage;
    struct osvgpu_wddm_indexed_draw *index_packet = storage;
    struct osvgpu_wddm_textured_mrt_draw *mrt_packet = storage;
    SIZE_T packet_bytes = viewports ? sizeof(struct osvgpu_wddm_viewport_draw) :
        mrt ? sizeof(*mrt_packet) : indexed ? sizeof(*index_packet) : sizeof(*packet);
    struct osvgpu_wddm_draw *draw = mrt ? &mrt_packet->draw.mrt.draw :
        indexed ? &index_packet->draw : &packet->draw;
    struct osvgpu_draw_textures *textures = mrt ? &mrt_packet->textures :
        indexed ? &index_packet->textures : &packet->textures;
    osvgpu_wddm_context *context = context_handle;
    uint32_t reason = 0;
    int result;
    uint32_t *push;
    size_t words = 0;
    NTSTATUS status;
    osvgpu_wddm_adapter *adapter;
    osvgpu_wddm_dma_private *dma_private;
    C_ASSERT(OSVGPU_C997_BACKED_DRAW_MAX_DWORDS * sizeof(ULONG) <= OSVGPU_GRAPHICS_SEMA_CPU_OFF);
    C_ASSERT(OSVGPU_GRAPHICS_SEMA_CPU_OFF + 0x20u + OSVGPU_HOST_SEMA_DWORDS * sizeof(ULONG) <= PAGE_SIZE);
    if (!context || context->magic != OSVGPU_WDDM_CONTEXT_MAGIC ||
        !context->device || context->device->magic != OSVGPU_WDDM_DEVICE_MAGIC ||
        !context->device->adapter || !args || !args->pCommand ||
        args->CommandLength != packet_bytes || !args->pAllocationList ||
        !args->AllocationListSize || args->AllocationListSize > OSVGPU_DRAW_MAX_ALLOCATIONS ||
        !args->pDmaBuffer || !args->pDmaBufferPrivateData ||
        args->DmaBufferPrivateDataSize < sizeof(osvgpu_wddm_dma_private))
        return STATUS_INVALID_PARAMETER;
    __try {
        RtlCopyMemory(storage, args->pCommand, packet_bytes);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return STATUS_INVALID_PARAMETER;
    }
    const BOOLEAN batched = (draw->flags & OSVGPU_DRAW_BATCHED_BACKING) != 0;
    if (draw->operation != operation || (mrt && batched)) return STATUS_INVALID_PARAMETER;
#if !OSVGPU_INTERNAL_D3D9_HAL
    /* Views of one level of a linear chain belong to the D3D9 trial (card
     * #246): without its switch the miniport neither offers nor takes one. */
    for (UINT stage = 0; stage < 2; ++stage)
        for (UINT slot = 0; slot < 128; ++slot)
            if ((textures->srv_mask[stage][slot / 32] & (1u << (slot % 32))) &&
                textures->views[stage][slot].format == OSVGPU_TEXTURE_LINEAR_LEVEL_VIEW)
                return STATUS_NOT_SUPPORTED;
#endif
    const UINT draw_allocations = args->AllocationListSize - (batched ? 1u : 0u);
    const ULONG slice = (draw->flags & OSVGPU_DRAW_RT_LAYER_MASK) >> OSVGPU_DRAW_RT_LAYER_SHIFT;
    const UINT blur_slot = OSVGPU_RG32_HORIZONTAL_BLUR_SLOT;
    const BOOLEAN vertical_blur = textures->views[1][blur_slot].format ==
        OSVGPU_TEXTURE_RG32_VERTICAL_BLUR_VIEW;
    if (vertical_blur && (!OSVGPU_RG32_VERTICAL_BLUR_BUILD || !slice || indexed ||
        mrt || batched || draw->topology != 5 || draw->count != 4 || draw->first ||
        draw->instances != 1 || draw->first_instance ||
        !osvgpu_rg32_horizontal_blur_bindings(textures)))
        return STATUS_NOT_SUPPORTED;
    if (slice && ((!indexed && !vertical_blur) || batched || (draw->flags & OSVGPU_DRAW_DEPTH_ONLY) ||
                  draw->target >= draw_allocations))
        return STATUS_INVALID_PARAMETER;
    if (slice && !vertical_blur) {
        /* Array writes are admitted for texture-free geometry only. */
        for (UINT stage = 0; stage < 2; ++stage)
            for (UINT word = 0; word < 4; ++word)
                if (textures->srv_mask[stage][word])
                    return STATUS_NOT_SUPPORTED;
    }
    const BOOLEAN scene = (textures->sampler_mask[1] & (1u << 5)) &&
        textures->samplers[1][5].mip_filter == OSVGPU_SAMPLER_SCENE_SHADOW;
    const UINT shadow = textures->allocations[1][5];
    const UINT material = textures->allocations[1][0];
    if (scene && (!OSVGPU_RG32_SCENE_DRAW_BUILD || !indexed || slice ||
        (draw->flags & OSVGPU_DRAW_DEPTH_ONLY) || draw->topology != 4 ||
        draw->instances != 1 || draw->first_instance || shadow >= draw_allocations ||
        shadow == draw->target || args->pAllocationList[shadow].WriteOperation ||
        material >= draw_allocations || args->pAllocationList[material].WriteOperation ||
        !osvgpu_scene_sampler_bindings(textures)))
        return STATUS_NOT_SUPPORTED;
    const BOOLEAN bc3_scene = scene &&
        textures->views[1][0].format == OSVGPU_DXGI_FORMAT_BC3_UNORM_SRGB;
    if (bc3_scene && !OSVGPU_BC3_SCENE_DRAW_BUILD)
        return STATUS_NOT_SUPPORTED;
    BOOLEAN has_bc3_allocation = FALSE, has_bc3_srgb_allocation = FALSE;
    RtlZeroMemory(views, OSVGPU_DRAW_MAX_ALLOCATIONS*sizeof(*views));
    for (UINT i = 0; i < args->AllocationListSize; ++i) {
        osvgpu_wddm_allocation *allocation =
            args->pAllocationList[i].hDeviceSpecificAllocation;
        if (!allocation || allocation->magic != OSVGPU_WDDM_ALLOCATION_MAGIC ||
            !allocation->backing_mdl)
            return STATUS_INVALID_PARAMETER;
        /* An FP16 tiled array is the six-face cube class. With its storage
         * switch a textured draw may only read it, through the cube view
         * (card #335). */
        if ((allocation->desc.flags & OSVGPU_UMD_RESOURCE_TILED_ARRAY) &&
            allocation->desc.format == OSVGPU_DXGI_FORMAT_RGBA16_FLOAT &&
            (!OSVGPU_INTERNAL_FP16_CUBE_STORAGE || i >= draw_allocations ||
             args->pAllocationList[i].WriteOperation || !osvgpu_fp16_cube_binding(textures, i)))
            return STATUS_NOT_SUPPORTED;
        if ((allocation->desc.flags & OSVGPU_UMD_RESOURCE_TILED_ARRAY) &&
            allocation->desc.format == OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM &&
            (!OSVGPU_BGRA_SRGB_ARRAY_SAMPLE_BUILD || i >= draw_allocations ||
             args->pAllocationList[i].WriteOperation || !osvgpu_single_pixel_texture_binding(textures) ||
             textures->allocations[1][0] != i || textures->views[1][0].format != OSVGPU_TEXTURE_ARRAY_VIEW))
            return STATUS_NOT_SUPPORTED;
        if ((allocation->desc.flags & OSVGPU_UMD_RESOURCE_TILED_ARRAY) &&
            allocation->desc.format == OSVGPU_DXGI_FORMAT_RG32_FLOAT &&
            (!slice || i != draw->target)) {
            const UINT slot = OSVGPU_RG32_HORIZONTAL_BLUR_SLOT;
            if (!(scene && i == shadow) &&
                (!OSVGPU_RG32_HORIZONTAL_BLUR_BUILD || indexed || mrt || batched ||
                 draw->topology != 5 || draw->count != 4 || draw->first ||
                 draw->instances != 1 || draw->first_instance ||
                 i == draw->target || args->pAllocationList[i].WriteOperation ||
                 i >= draw_allocations || !osvgpu_rg32_horizontal_blur_bindings(textures) ||
                 textures->allocations[1][slot] != i ||
                 textures->views[1][slot].format != OSVGPU_TEXTURE_RG32_HORIZONTAL_BLUR_VIEW))
                return STATUS_NOT_SUPPORTED;
        }
        if ((allocation->desc.flags & OSVGPU_UMD_RESOURCE_TILED_ARRAY) &&
            (allocation->desc.version != OSVGPU_UMD_RESOURCE_TILED_ARRAY_VERSION ||
             MmGetMdlByteCount(allocation->backing_mdl) != allocation->desc.allocation_bytes))
            return STATUS_INVALID_PARAMETER;
        if (allocation->desc.flags & (OSVGPU_UMD_RESOURCE_LINEAR_BC1_SRGB |
                                      OSVGPU_UMD_RESOURCE_TILED_BC1_SRGB)) {
            if ((allocation->desc.flags & OSVGPU_UMD_RESOURCE_TILED_BC1_SRGB) &&
                (args->pAllocationList[i].WriteOperation || !osvgpu_single_pixel_texture_binding(textures) ||
                 textures->allocations[1][0] != i))
                return STATUS_NOT_SUPPORTED;
            if (!(allocation->desc.flags & OSVGPU_UMD_RESOURCE_TILED_BC1_SRGB)) {
                /* Any vertex or pixel slot may hold a linear BC1 view, UNORM
                 * or sRGB (cards #195, #260 and #294); a listed one is read
                 * through it. */
                BOOLEAN bound = FALSE;
                for (UINT stage = 0; stage < 2 && !bound; ++stage)
                    for (UINT slot = 0; slot < 128 && !bound; ++slot)
                        bound = (textures->srv_mask[stage][slot / 32] & (1u << (slot % 32))) &&
                            textures->allocations[stage][slot] == i &&
                            textures->views[stage][slot].format == allocation->desc.format;
                if (args->pAllocationList[i].WriteOperation || i >= draw_allocations || !bound)
                    return STATUS_NOT_SUPPORTED;
            }
            status = osvgpu_wddm_bc1_draw_allocation(allocation);
            if (!NT_SUCCESS(status))
                return status;
        }
        if (allocation->desc.flags & OSVGPU_UMD_RESOURCE_TILED_BC) {
            struct osvgpu_mip_layout layout;
            if (!OSVGPU_INTERNAL_TYPED_BC || i >= draw_allocations ||
                args->pAllocationList[i].WriteOperation ||
                MmGetMdlByteCount(allocation->backing_mdl) != allocation->desc.allocation_bytes ||
                osvgpu_bc_layout_from_resource(&allocation->desc, &layout))
                return STATUS_NOT_SUPPORTED;
        }
        const ULONG bc3_storage = allocation->desc.flags &
            (OSVGPU_UMD_RESOURCE_LINEAR_BC3 | OSVGPU_UMD_RESOURCE_TILED_BC3);
        if (bc3_storage) {
            if (allocation->desc.format == OSVGPU_DXGI_FORMAT_BC3_UNORM_SRGB) {
                if (bc3_scene ?
                    (i != material || !osvgpu_scene_bc3_resource(allocation->desc.format,
                        allocation->desc.width, allocation->desc.height, allocation->desc.flags)) :
                    !osvgpu_wddm_bc3_srgb_draw_allowed(draw, textures, i, draw_allocations,
                        args->pAllocationList[i].WriteOperation))
                    return STATUS_NOT_SUPPORTED;
                has_bc3_srgb_allocation = TRUE;
            } else if (allocation->desc.format != OSVGPU_DXGI_FORMAT_BC3_UNORM ||
                ((bc3_storage & OSVGPU_UMD_RESOURCE_TILED_BC3) ?
                 !OSVGPU_INTERNAL_BC3_MIP_SAMPLE : !OSVGPU_INTERNAL_BC3_SAMPLE)) {
                return STATUS_NOT_SUPPORTED;
            }
            if (allocation->desc.version != OSVGPU_UMD_RESOURCE_VERSION ||
                MmGetMdlByteCount(allocation->backing_mdl) != allocation->desc.allocation_bytes)
                return STATUS_INVALID_PARAMETER;
            has_bc3_allocation = TRUE;
        }
        views[i].gpu_va = allocation->gpu_virtual_address;
        views[i].bytes = allocation->desc.allocation_bytes;
        views[i].flags = allocation->desc.flags;
        views[i].width = allocation->desc.width;
        views[i].height = allocation->desc.height;
        views[i].pitch = allocation->desc.pitch;
        views[i].format = allocation->desc.format;
#if OSVGPU_INTERNAL_PLANE_VIEWS
        if (!osvgpu_wddm_draw_plane(&views[i], draw, i, args->pAllocationList[i].WriteOperation))
            return STATUS_INVALID_PARAMETER;
#endif
        if (slice && i == draw->target &&
            !osvgpu_wddm_draw_render_slice(&views[i], allocation, slice))
            return STATUS_INVALID_PARAMETER;
    }
    if (scene) {
        const UINT target = draw->target;
        if (target >= draw_allocations ||
            osvgpu_color_samples(views[target].flags) > 1)
            return STATUS_INVALID_PARAMETER;
        /* Include depth and copy-back destinations, even under another allocation index. */
        const ULONGLONG src = views[shadow].gpu_va;
        for (UINT i = 0; i < args->AllocationListSize; ++i) {
            if (i != target && !args->pAllocationList[i].WriteOperation)
                continue;
            const ULONGLONG dst = views[i].gpu_va;
            if (src < dst ? dst - src < views[shadow].bytes : src - dst < views[i].bytes)
                return STATUS_INVALID_PARAMETER;
            if (bc3_scene) {
                const ULONGLONG tex = views[material].gpu_va;
                if (tex < dst ? dst - tex < views[material].bytes : tex - dst < views[i].bytes)
                    return STATUS_INVALID_PARAMETER;
            }
        }
    }
    if (vertical_blur) {
        const UINT source = textures->allocations[1][blur_slot];
        const osvgpu_wddm_allocation *target =
            args->pAllocationList[draw->target].hDeviceSpecificAllocation;
        if (source >= draw_allocations || source == draw->target ||
            args->pAllocationList[source].WriteOperation ||
            !osvgpu_scene_shadow_resource(target->desc.format, target->desc.width,
                target->desc.height, target->desc.flags))
            return STATUS_INVALID_PARAMETER;
        const osvgpu_wddm_allocation *input =
            args->pAllocationList[source].hDeviceSpecificAllocation;
        if (MmGetMdlByteCount(input->backing_mdl) != input->desc.allocation_bytes)
            return STATUS_INVALID_PARAMETER;
        const ULONGLONG src = views[source].gpu_va, dst = target->gpu_virtual_address;
        if (src < dst ? dst - src < views[source].bytes :
                        src - dst < target->desc.allocation_bytes)
            return STATUS_INVALID_PARAMETER;
    }
    if (has_bc3_srgb_allocation &&
        osvgpu_color_samples(views[draw->target].flags) > 1)
        return STATUS_NOT_SUPPORTED;
    draw->flags &= ~(OSVGPU_DRAW_BATCHED_BACKING | OSVGPU_DRAW_RT_LAYER_MASK);
    result = mrt ? osvgpu_textured_mrt_draw_validate(mrt_packet,packet_bytes,views,draw_allocations,&reason) :
        indexed ? osvgpu_indexed_draw_validate(index_packet,packet_bytes,views,draw_allocations,&reason) :
        osvgpu_textured_draw_validate(packet,packet_bytes,views,draw_allocations,&reason);
    if (result) {
        osvgpu_wddm_record_qword(L"WddmDrawValidationStatusTrace", (ULONG)result);
        osvgpu_wddm_record_qword(L"WddmDrawValidationReasonTrace", reason);
        return result == OSVGPU_DRAW_UNSUPPORTED ?
            STATUS_NOT_SUPPORTED : STATUS_INVALID_PARAMETER;
    }
    if (!osvgpu_wddm_draw_write_access(draw, args->pAllocationList) ||
        (mrt && !osvgpu_wddm_mrt_write_access(&mrt_packet->draw.mrt, args->pAllocationList, draw_allocations))) {
        osvgpu_wddm_record_qword(L"WddmDrawValidationStatusTrace", (ULONG)OSVGPU_DRAW_INVALID);
        osvgpu_wddm_record_qword(L"WddmDrawValidationReasonTrace", 10u);
        return STATUS_INVALID_PARAMETER;
    }
    BOOLEAN bc3 = FALSE;
    /* A bound pixel slot with a BC3 view, for the traces below. The packet's
     * allocation index of an unbound slot is the caller's own value and is not
     * checked, so it must never index `views`. */
    UINT bc3_slot = 0;
    if (has_bc3_allocation) {
        for (UINT stage = 0; stage < 2; ++stage) {
            for (UINT slot = 0; slot < 128; ++slot) {
                if (!(textures->srv_mask[stage][slot / 32] & (1u << (slot % 32))) ||
                    (textures->views[stage][slot].format != OSVGPU_DXGI_FORMAT_BC3_UNORM &&
                     textures->views[stage][slot].format != OSVGPU_DXGI_FORMAT_BC3_UNORM_SRGB))
                    continue;
                if (textures->views[stage][slot].format == OSVGPU_DXGI_FORMAT_BC3_UNORM_SRGB &&
                    !(views[textures->allocations[stage][slot]].flags & OSVGPU_UMD_RESOURCE_TILED_BC) &&
                    (stage != 1 || slot != 0 || !(textures->sampler_mask[stage] & 1u)))
                    return STATUS_NOT_SUPPORTED;
                /* The traces below read the pixel pool only. */
                if (stage != 1)
                    continue;
                if (!bc3)
                    bc3_slot = slot;
                bc3 = TRUE;
            }
        }
    }
    const size_t capacity = !mrt &&
        max(osvgpu_color_samples(views[draw->target].flags), osvgpu_depth_samples(views[draw->target].flags)) > 1 ?
        OSVGPU_C997_4X_DRAW_MAX_DWORDS : OSVGPU_C997_DRAW_MAX_DWORDS;
    push = ExAllocatePool2(POOL_FLAG_NON_PAGED,
        capacity * sizeof(ULONG), OSVGPU_WDDM_CONTEXT_TAG);
    if (!push) return STATUS_INSUFFICIENT_RESOURCES;
    adapter = context->device->adapter;
    ExAcquireFastMutex(&adapter->escape_mutex);
    status = osvgpu_wddm_setup_graphics_channel(adapter);
    if(NT_SUCCESS(status))status=osvgpu_wddm_prepare_texture_backing(adapter);
    osvgpu_wddm_escape_unlock(adapter);
    /* Fast mutex raises IRQL to APC_LEVEL; record only after releasing it. */
    if(!NT_SUCCESS(status)){
        osvgpu_wddm_record_qword(L"TextureBackingStatusTrace",status);
        ExFreePoolWithTag(push,OSVGPU_WDDM_CONTEXT_TAG);return status;
    }
    dma_private=args->pDmaBufferPrivateData;
    if(mrt)
        result=osvgpu_textured_mrt_draw_prepare(mrt_packet,packet_bytes,views,draw_allocations,
            adapter->texture_backing->gpu_virtual_address,&dma_private->textures,
            push,capacity,&words,&reason);
    else if(indexed)
        result=osvgpu_indexed_draw_prepare(index_packet,packet_bytes,views,draw_allocations,
            adapter->texture_backing->gpu_virtual_address,&dma_private->textures,
            push,capacity,&words,&reason);
    else
        result=osvgpu_textured_draw_prepare(packet,packet_bytes,views,draw_allocations,
            adapter->texture_backing->gpu_virtual_address,&dma_private->textures,
            push,capacity,&words,&reason);
    if (result || !words || words > capacity) {
        ExFreePoolWithTag(push, OSVGPU_WDDM_CONTEXT_TAG);
        return result == OSVGPU_DRAW_UNSUPPORTED ? STATUS_NOT_SUPPORTED : STATUS_INVALID_PARAMETER;
    }
    status = osvgpu_wddm_emit_draw(adapter, args, draw, batched, push, &words);
    ExFreePoolWithTag(push, OSVGPU_WDDM_CONTEXT_TAG);
    if (!NT_SUCCESS(status)) return status;
    dma_private = args->pDmaBufferPrivateData;
    dma_private->magic = OSVGPU_WDDM_DMA_PRIVATE_MAGIC;
    dma_private->size = sizeof(*dma_private);
    dma_private->dma_buffer = args->pDmaBuffer;
    dma_private->dma_bytes = (ULONG)(words * sizeof(ULONG));
    dma_private->reserved = 0;
    dma_private->has_textures = 1;
    if (bc3) {
        /* Pixel slot n has pool entry 128 + n. The shared validator checked
         * the allocation index of every bound slot. */
        osvgpu_wddm_record_binary(L"Bc3DrawTicTrace", dma_private->textures.textures[128 + bc3_slot],
            sizeof(dma_private->textures.textures[0]));
        osvgpu_wddm_record_qword(L"Bc3DrawSourceVaTrace",
            views[textures->allocations[1][bc3_slot]].gpu_va);
        osvgpu_wddm_record_qword(L"Bc3DrawPidTrace", (ULONG_PTR)PsGetCurrentProcessId());
    }
    if ((textures->srv_mask[1][0] & 1u) &&
        textures->views[1][0].format == OSVGPU_DXGI_FORMAT_BC1_UNORM_SRGB) {
        osvgpu_wddm_record_binary(L"Bc1DrawTicTrace", dma_private->textures.textures[128],
            sizeof(dma_private->textures.textures[128]));
        osvgpu_wddm_record_qword(L"Bc1DrawSourceVaTrace", views[textures->allocations[1][0]].gpu_va);
        osvgpu_wddm_record_qword(L"Bc1DrawPidTrace", (ULONG_PTR)PsGetCurrentProcessId());
    }
    args->pDmaBuffer = (PUCHAR)args->pDmaBuffer + dma_private->dma_bytes;
    /* Completion belongs to SubmitCommand's hardware fence, not Render. */
    return STATUS_SUCCESS;
}

static NTSTATUS osvgpu_wddm_render_textured_draw(HANDLE context_handle, INOUT_PDXGKARG_RENDER args, ULONG operation)
{
    struct texture_render_work {
        union {
#if OSVGPU_INTERNAL_D3D11_DDI
            struct osvgpu_wddm_viewport_draw viewports;
#endif
            struct osvgpu_wddm_textured_draw textured;
            struct osvgpu_wddm_indexed_draw indexed;
            struct osvgpu_wddm_textured_mrt_draw mrt;
        } packet;
        struct osvgpu_draw_allocation views[OSVGPU_DRAW_MAX_ALLOCATIONS];
    };
    struct texture_render_work *work=ExAllocatePool2(POOL_FLAG_NON_PAGED,
        sizeof(*work),OSVGPU_WDDM_CONTEXT_TAG);
    if(!work)return STATUS_INSUFFICIENT_RESOURCES;
    NTSTATUS status=osvgpu_wddm_render_textured_private(context_handle,args,&work->packet,work->views,operation);
    ExFreePoolWithTag(work,OSVGPU_WDDM_CONTEXT_TAG);return status;
}

/* Caller holds escape_mutex. Also used to restore the class after TDR. */
static NTSTATUS osvgpu_wddm_setup_twod_locked(osvgpu_wddm_adapter *adapter)
{
    NTSTATUS status = osvgpu_wddm_setup_graphics_channel(adapter);
    if (NT_SUCCESS(status) && !adapter->twod_ready) {
        ULONG rpc_sequence = osvgpu_wddm_next_rpc_sequence(adapter);
        if (osvgpu_encode_alloc_twod(adapter->message_page, PAGE_SIZE, rpc_sequence) != OSVGPU_OK)
            status = STATUS_DATA_ERROR;
        else status = osvgpu_wddm_rpc_exchange(adapter, OSVGPU_FN_ALLOC_OBJECT,
            OSVGPU_ALLOC_OBJECT_MESSAGE, rpc_sequence);
        if (NT_SUCCESS(status)) adapter->twod_ready = TRUE;
    }
    return status;
}

#if !defined(OSVGPU_WDDM_REPLAY) || !defined(osvgpu_wddm_setup_twod)
static NTSTATUS osvgpu_wddm_setup_twod(osvgpu_wddm_adapter *adapter)
{
    ExAcquireFastMutex(&adapter->escape_mutex);
    const NTSTATUS status = osvgpu_wddm_setup_twod_locked(adapter);
    osvgpu_wddm_escape_unlock(adapter);
    return status;
}
#endif

static BOOLEAN osvgpu_wddm_twod_surface(const osvgpu_wddm_allocation *allocation,
    osvgpu_twod_surface *surface, BOOLEAN bgrx_fill)
{
    const ULONG tiled = OSVGPU_UMD_RESOURCE_TILED_MIPS |
        (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    if (!allocation || allocation->magic != OSVGPU_WDDM_ALLOCATION_MAGIC ||
        !allocation->backing_mdl || !allocation->gpu_virtual_address ||
        !allocation->desc.allocation_bytes ||
        (bgrx_fill ? (allocation->desc.format != OSVGPU_DXGI_FORMAT_BGRX8_UNORM &&
            allocation->desc.format != OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM) :
            !OSVGPU_ESCAPE_FORMAT_IS_RGBA8(allocation->desc.format)) ||
        (allocation->desc.flags && allocation->desc.flags != tiled))
        return FALSE;
    surface->gpu_va = allocation->gpu_virtual_address;
    surface->pitch = allocation->desc.pitch;
    surface->width = allocation->desc.width;
    surface->height = allocation->desc.height;
    surface->rgba_order = allocation->desc.format == OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM;
    surface->tiled = allocation->desc.flags == tiled;
    surface->backing_bytes = allocation->desc.allocation_bytes;
    return TRUE;
}

static BOOLEAN osvgpu_wddm_copy_surface(const osvgpu_wddm_allocation *allocation,
    osvgpu_twod_surface *surface)
{
    return osvgpu_wddm_twod_surface(allocation, surface, FALSE);
}

/* COPY_COLOR also takes two pitch-linear, single-level R8 or A8 surfaces of
 * the same format. NV902D Y8 copies their bytes without widening them; no other
 * one-byte shape is taken. */
static BOOLEAN osvgpu_wddm_byte_copy_surface(const osvgpu_wddm_allocation *allocation,
    osvgpu_twod_surface *surface)
{
    if (!allocation || allocation->magic != OSVGPU_WDDM_ALLOCATION_MAGIC ||
        !allocation->backing_mdl || !allocation->gpu_virtual_address ||
        !allocation->desc.allocation_bytes ||
        (allocation->desc.format != OSVGPU_ESCAPE_FORMAT_R8_UNORM &&
         allocation->desc.format != OSVGPU_ESCAPE_FORMAT_A8_UNORM) ||
        allocation->desc.flags || allocation->is_standard || allocation->is_primary)
        return FALSE;
    surface->gpu_va = allocation->gpu_virtual_address;
    surface->pitch = allocation->desc.pitch;
    surface->width = allocation->desc.width;
    surface->height = allocation->desc.height;
    surface->rgba_order = 0;
    surface->tiled = 0;
    surface->backing_bytes = allocation->desc.allocation_bytes;
    return TRUE;
}

/* A copy from a linear BGRA8 surface may also write a pitch-linear BGRX8
 * texture (OSVGPU_UMD_FEATURE3_BGRX_COLOR_COPY). The engine writes the bytes as
 * they are, as a write under a lock would; a sample reads the fourth byte as
 * one. */
static BOOLEAN osvgpu_wddm_bgrx_destination(
    const osvgpu_wddm_allocation *allocation, osvgpu_twod_surface *surface)
{
    if (!allocation || allocation->magic != OSVGPU_WDDM_ALLOCATION_MAGIC ||
        !allocation->backing_mdl || !allocation->gpu_virtual_address ||
        !allocation->desc.allocation_bytes ||
        !osvgpu_bgrx8_format(allocation->desc.format) || allocation->desc.flags ||
        allocation->is_standard || allocation->is_primary)
        return FALSE;
    surface->gpu_va = allocation->gpu_virtual_address;
    surface->pitch = allocation->desc.pitch;
    surface->width = allocation->desc.width;
    surface->height = allocation->desc.height;
    surface->rgba_order = 0; /* B8G8R8A8's */
    surface->tiled = 0;
    surface->backing_bytes = allocation->desc.allocation_bytes;
    return TRUE;
}

/* One level of a block-linear RGBA8 or BGRA8 mip chain or tiled array, or of
 * such a BGRX8 UNORM chain without array layers that is neither a primary nor
 * a standard allocation (OSVGPU_UMD_FEATURE3_BGRX_LEVEL_COPY); the caller's
 * source then has to be BGRA8. Its layout uses blocks of one GOB at every level,
 * so a level is a tiled surface of its own at the level's offset. An array's
 * level argument is its D3D subresource. */
static BOOLEAN osvgpu_wddm_level_surface(const osvgpu_wddm_allocation *allocation,
    ULONG level, osvgpu_twod_surface *surface)
{
    struct osvgpu_mip_layout layout;
    struct osvgpu_array_span span;
    ULONG mip = level, offset;
    if (!allocation || allocation->magic != OSVGPU_WDDM_ALLOCATION_MAGIC ||
        !allocation->backing_mdl || !allocation->gpu_virtual_address ||
        !(OSVGPU_ESCAPE_FORMAT_IS_RGBA8(allocation->desc.format) ||
          (allocation->desc.format == OSVGPU_DXGI_FORMAT_BGRX8_UNORM &&
           !allocation->is_standard && !allocation->is_primary)))
        return FALSE;
    if (allocation->desc.flags & OSVGPU_UMD_RESOURCE_TILED_ARRAY) {
        if (!OSVGPU_ESCAPE_FORMAT_IS_RGBA8(allocation->desc.format) ||
            osvgpu_array_layout_from_resource(&allocation->desc, &layout) ||
            osvgpu_array_span_make(&layout, osvgpu_umd_layer_count(allocation->desc.flags),
                allocation->desc.allocation_bytes, level, &span))
            return FALSE;
        mip = span.mip;
        offset = span.begin;
    } else {
        if (allocation->desc.version != OSVGPU_UMD_RESOURCE_VERSION ||
            osvgpu_umd_mip_count(allocation->desc.flags) < 2 ||
            osvgpu_mip_layout_from_resource(allocation->desc.format,
                allocation->desc.width, allocation->desc.height, allocation->desc.pitch,
                allocation->desc.allocation_bytes, allocation->desc.flags, &layout) ||
            level >= layout.count)
            return FALSE;
        offset = layout.levels[level].offset;
    }
    surface->gpu_va = allocation->gpu_virtual_address + offset;
    surface->pitch = layout.levels[mip].row_bytes;
    surface->width = layout.levels[mip].width;
    surface->height = layout.levels[mip].height;
    surface->rgba_order = allocation->desc.format == OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM;
    surface->tiled = 1;
    surface->backing_bytes = layout.levels[mip].bytes;
    return TRUE;
}

#if OSVGPU_INTERNAL_D3D9_HAL
/* Narrows `surface`, which osvgpu_wddm_copy_surface made of the whole
 * allocation (the caller has refused a tiled one, so it has no layout flag),
 * to smaller level `level` of the linear BGRA8 mip chain that
 * starts there: the layout Direct3D 9's user-mode driver gives a chain, the
 * same rule as the textured draw's linear level view (texture.h). How many
 * levels the chain was made with is not known here; a level the dimensions
 * allow is taken when it lies inside the allocation, which is the caller's own
 * memory either way. Not a primary or standard allocation. */
static BOOLEAN osvgpu_wddm_linear_level_source(const osvgpu_wddm_allocation *allocation,
    ULONG level, osvgpu_twod_surface *surface)
{
    uint64_t offset;
    uint32_t width, height, pitch;
    if (allocation->is_primary || allocation->is_standard ||
        allocation->desc.format != OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM || !level ||
        /* Level 0 has to be the chain's: rows rounded up the same way. */
        osvgpu_linear_level_make(allocation->desc.width, allocation->desc.height, 0,
            &offset, &width, &height, &pitch) || allocation->desc.pitch != pitch ||
        osvgpu_linear_level_make(allocation->desc.width, allocation->desc.height, level,
            &offset, &width, &height, &pitch) ||
        offset > allocation->desc.allocation_bytes ||
        (ULONGLONG)pitch * height > allocation->desc.allocation_bytes - offset)
        return FALSE;
    surface->gpu_va += offset;
    surface->pitch = pitch;
    surface->width = width;
    surface->height = height;
    surface->backing_bytes = (ULONGLONG)pitch * height;
    return TRUE;
}
#endif

/* A Present blit may also read BGRX8, through the engine's X8R8G8B8 source
 * format. It is never a destination. */
static BOOLEAN osvgpu_wddm_present_source(const osvgpu_wddm_allocation *allocation,
    osvgpu_twod_surface *surface)
{
    if (osvgpu_wddm_copy_surface(allocation, surface))
        return TRUE;
    /* The only format this accepts that the call above refused is BGRX8. */
    if (!osvgpu_wddm_twod_surface(allocation, surface, TRUE))
        return FALSE;
    surface->rgba_order = 2;
    return TRUE;
}

static BOOLEAN osvgpu_wddm_buffer_view(const osvgpu_wddm_allocation *allocation,
    osvgpu_twod_buffer *view)
{
    if (!allocation || allocation->magic != OSVGPU_WDDM_ALLOCATION_MAGIC ||
        allocation->is_primary || allocation->is_standard || !allocation->backing_mdl ||
        allocation->desc.flags != OSVGPU_UMD_RESOURCE_BUFFER ||
        allocation->desc.format || allocation->desc.height != 1 ||
        !allocation->desc.width || allocation->desc.width > allocation->desc.pitch ||
        allocation->desc.pitch != allocation->desc.allocation_bytes ||
        !allocation->backing_system_address ||
        allocation->desc.allocation_bytes != MmGetMdlByteCount(allocation->backing_mdl) ||
        !allocation->desc.allocation_bytes ||
        (allocation->desc.allocation_bytes & (PAGE_SIZE - 1u)) ||
        allocation->desc.allocation_bytes > (OSVGPU_INTERNAL_LARGE_IMAGE_BACKING ?
            OSVGPU_TRANSPORT_MAX_BYTES : OSVGPU_RESOURCE_MAX_BYTES) ||
        (allocation->desc.user_address & (PAGE_SIZE - 1u)) || !view)
        return FALSE;
    *view = (osvgpu_twod_buffer){
        .gpu_va = allocation->gpu_virtual_address,
        .allocation_bytes = allocation->desc.allocation_bytes,
    };
    return TRUE;
}

static BOOLEAN osvgpu_wddm_d16_mapped(const osvgpu_wddm_allocation *a)
{
    return a && a->magic == OSVGPU_WDDM_ALLOCATION_MAGIC &&
        !a->is_primary && !a->is_standard && a->memory_registered &&
        a->virtual_reserved && a->gpu_virtual_address && a->backing_mdl &&
        !MmGetMdlByteOffset(a->backing_mdl) && a->page_count &&
        a->page_count <= OSVGPU_RESOURCE_MAX_PAGES &&
        a->desc.allocation_bytes == a->page_count * PAGE_SIZE &&
        a->desc.allocation_bytes == MmGetMdlByteCount(a->backing_mdl);
}

/* GPU VA and user VA can both differ for mappings of the same physical page.
 * Reject aliases across the whole backings, including the unused padding. */
static NTSTATUS osvgpu_wddm_d16_check_alias(const osvgpu_wddm_allocation *source,
    const osvgpu_wddm_allocation *destination)
{
    ULONG slots = 2;
    while (slots < 2u * source->page_count)
        slots *= 2u;
    const ULONG mask = slots - 1u;
    PFN_NUMBER *table = ExAllocatePool2(POOL_FLAG_NON_PAGED,
        slots * sizeof(*table), OSVGPU_WDDM_CONTEXT_TAG);
    if (!table)
        return STATUS_INSUFFICIENT_RESOURCES;
    const PPFN_NUMBER src = MmGetMdlPfnArray(source->backing_mdl);
    const PPFN_NUMBER dst = MmGetMdlPfnArray(destination->backing_mdl);
    for (ULONG i = 0; i < source->page_count; ++i) {
        const PFN_NUMBER key = src[i] + 1u;
        ULONG slot = (ULONG)(key ^ (key >> 16)) & mask;
        while (table[slot] && table[slot] != key)
            slot = (slot + 1u) & mask;
        table[slot] = key;
    }
    NTSTATUS status = STATUS_SUCCESS;
    for (ULONG i = 0; i < destination->page_count; ++i) {
        const PFN_NUMBER key = dst[i] + 1u;
        ULONG slot = (ULONG)(key ^ (key >> 16)) & mask;
        while (table[slot] && table[slot] != key)
            slot = (slot + 1u) & mask;
        if (table[slot] == key) {
            status = STATUS_INVALID_PARAMETER;
            break;
        }
    }
    ExFreePoolWithTag(table, OSVGPU_WDDM_CONTEXT_TAG);
    return status;
}

static NTSTATUS osvgpu_wddm_render_d16(HANDLE context_handle, INOUT_PDXGKARG_RENDER args,
    BOOLEAN readback)
{
    osvgpu_wddm_context *context = context_handle;
    osvgpu_wddm_d16_upload command;
    osvgpu_wddm_d16_batch batch = {0};
    osvgpu_twod_buffer buffer_view, image_view;
    if (!context || context->magic != OSVGPU_WDDM_CONTEXT_MAGIC ||
        !context->device || context->device->magic != OSVGPU_WDDM_DEVICE_MAGIC ||
        !context->device->adapter || args->CommandLength != sizeof(command) ||
        args->MultipassOffset || !args->pDmaBuffer || !args->pDmaBufferPrivateData ||
        args->DmaBufferPrivateDataSize < sizeof(osvgpu_wddm_dma_private) ||
        !args->pAllocationList || args->AllocationListSize != 2 ||
        args->pAllocationList[0].WriteOperation || !args->pAllocationList[1].WriteOperation)
        return STATUS_INVALID_PARAMETER;
    if (args->DmaSize < sizeof(batch) || !args->pPatchLocationListOut ||
        args->PatchLocationListOutSize < 2)
        return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;

    __try {
        RtlCopyMemory(&command, args->pCommand, sizeof(command));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return STATUS_INVALID_PARAMETER;
    }
    batch.source = args->pAllocationList[0].hDeviceSpecificAllocation;
    batch.destination = args->pAllocationList[1].hDeviceSpecificAllocation;
    const osvgpu_wddm_allocation *image = readback ? batch.source : batch.destination;
    const osvgpu_wddm_allocation *buffer = readback ? batch.destination : batch.source;
    const ULONG operation = readback ? OSVGPU_WDDM_COMMAND_READBACK_D16 :
        OSVGPU_WDDM_COMMAND_UPLOAD_D16;
    if (!osvgpu_wddm_d16_mapped(image)) return STATUS_INVALID_PARAMETER;
    const BOOLEAN packed = OSVGPU_D24S8_ENABLED &&
        image->desc.format == OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT;
    const BOOLEAN msaa = readback && (packed || OSVGPU_INTERNAL_D16_MSAA4) &&
        image->desc.flags == OSVGPU_UMD_RESOURCE_DEPTH_4X;
    if (command.magic != OSVGPU_WDDM_COMMAND_MAGIC ||
        command.version != OSVGPU_WDDM_COMMAND_VERSION ||
        command.size != sizeof(command) || command.operation != operation ||
        !osvgpu_wddm_d16_mapped(buffer) || !osvgpu_wddm_buffer_view(buffer, &buffer_view) ||
        (!msaa && image->desc.flags != OSVGPU_UMD_RESOURCE_DEPTH) ||
        (!packed && image->desc.format != OSVGPU_DXGI_FORMAT_D16_UNORM))
        return STATUS_INVALID_PARAMETER;
    struct osvgpu_mip_level layout;
    /* CE addresses D16 in sample coordinates, including the doubled
     * extents of the typed 2x2 allocation. The packet carries no GPU VA. */
    const ULONG sample_width = image->desc.width * (msaa ? 2u : 1u);
    const ULONG sample_height = image->desc.height * (msaa ? 2u : 1u);
    if (osvgpu_depth_layout_make(image->desc.format, sample_width,
            sample_height, &layout) || image->desc.pitch != layout.row_bytes)
        return STATUS_INVALID_PARAMETER;
    image_view = (osvgpu_twod_buffer){image->gpu_virtual_address, image->desc.allocation_bytes};
    const osvgpu_ce_d16_upload_region region = {
        command.buffer_offset_bytes, command.buffer_row_pitch_bytes,
        command.image_x, command.image_y, command.width, command.height
    };
    const uint64_t push_va = OSVGPU_CE_PUSH_GPU_OFFSET + OSVGPU_WDDM_D16_PUSH_OFF;
    const uint64_t completion_va = OSVGPU_CE_PUSH_GPU_OFFSET + OSVGPU_WDDM_D16_SEMA_OFF;
    const int encoded = packed ?
        osvgpu_encode_ce_d24s8_batch(&buffer_view, buffer->desc.width, &image_view,
            sample_width, sample_height, &region, push_va, completion_va,
            OSVGPU_WDDM_D16_RELEASE, batch.push, batch.entry, readback) :
        readback ? osvgpu_encode_ce_d16_readback_batch(&image_view, &buffer_view, buffer->desc.width,
            sample_width, sample_height, &region, push_va, completion_va,
            OSVGPU_WDDM_D16_RELEASE, batch.push, batch.entry) :
        osvgpu_encode_ce_d16_batch(&buffer_view, buffer->desc.width, &image_view,
            image->desc.width, image->desc.height, &region, push_va, completion_va,
            OSVGPU_WDDM_D16_RELEASE, batch.push, batch.entry);
    if (encoded != OSVGPU_OK)
        return STATUS_INVALID_PARAMETER;
    const NTSTATUS status = osvgpu_wddm_d16_check_alias(batch.source, batch.destination);
    if (!NT_SUCCESS(status))
        return status;

    /* Both allocation-list slots participate in VidMm submission lifetime.
     * Patch checks the references without modifying the fixed host VAs. */
    for (UINT i = 0; i < 2; ++i)
        *args->pPatchLocationListOut++ = (D3DDDI_PATCHLOCATIONLIST){
            .AllocationIndex = i, .PatchOffset = i * sizeof(ULONG),
            .DriverId = OSVGPU_WDDM_D16_PATCH_ID
        };
    osvgpu_wddm_dma_private *data = args->pDmaBufferPrivateData;
    RtlZeroMemory(data, sizeof(*data));
    data->magic = OSVGPU_WDDM_DMA_PRIVATE_MAGIC;
    data->size = sizeof(*data);
    data->reserved = OSVGPU_WDDM_D16_KIND;
    data->dma_bytes = sizeof(batch);
    data->d16 = batch;
    RtlZeroMemory(args->pDmaBuffer, data->dma_bytes);
    args->pDmaBuffer = (PUCHAR)args->pDmaBuffer + data->dma_bytes;
    args->pDmaBufferPrivateData = (PUCHAR)data + sizeof(*data);
    return STATUS_SUCCESS;
}

/* The Vulkan ICD supplies physical byte spans within block-linear backing.
 * The byte-copy engine sees the same mapped pages as a pitch-linear Y8 alias. */
static BOOLEAN osvgpu_wddm_copy_optimal_view(const osvgpu_wddm_allocation *a,
    osvgpu_twod_buffer *view)
{
    struct osvgpu_mip_layout layout;
    if (!a || a->magic != OSVGPU_WDDM_ALLOCATION_MAGIC || a->is_primary ||
        a->is_standard || !a->backing_mdl || !a->backing_system_address ||
        !a->gpu_virtual_address ||
        (!osvgpu_optimal_color_texel_bytes(a->desc.format) &&
         !(OSVGPU_SPIRV_OPTIMAL_RGBA8_TARGET_ENABLED &&
           OSVGPU_ESCAPE_FORMAT_IS_RGBA8(osvgpu_rgba8_storage_format(a->desc.format))) &&
         !(OSVGPU_SPIRV_OPTIMAL_16BIT_TARGET_ENABLED &&
           osvgpu_color_target_16bit(a->desc.format).texel_bytes) &&
         !(OSVGPU_SPIRV_OPTIMAL_32BIT_TARGET_ENABLED &&
           osvgpu_color_target_32bit(a->desc.format).texel_bytes) &&
         !(OSVGPU_SPIRV_OPTIMAL_PACKED_TARGET_ENABLED &&
           osvgpu_color_target_packed(a->desc.format).texel_bytes)) ||
        (!OSVGPU_INTERNAL_VULKAN_OPTIMAL_FORMATS &&
         a->desc.format != OSVGPU_ESCAPE_FORMAT_R8_UNORM &&
         a->desc.format != OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM) ||
        (!OSVGPU_INTERNAL_SPIRV_MIP_CHAINS &&
         a->desc.flags != (OSVGPU_UMD_RESOURCE_TILED_MIPS |
             (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT))) ||
        a->desc.allocation_bytes != MmGetMdlByteCount(a->backing_mdl))
        return FALSE;
    if (a->desc.version == OSVGPU_UMD_RESOURCE_TILED_VOLUME_VERSION) {
        if (osvgpu_volume_layout_from_resource(&a->desc, &layout))
            return FALSE;
    } else if (OSVGPU_INTERNAL_SPIRV_MIP_CHAINS &&
        a->desc.version == OSVGPU_UMD_RESOURCE_TILED_ARRAY_VERSION &&
        a->desc.format == OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM) {
        if (osvgpu_rgba8_cube_mip_layout_from_resource(&a->desc, &layout))
            return FALSE;
    } else if (osvgpu_mip_layout_from_resource(a->desc.format, a->desc.width,
            a->desc.height, a->desc.pitch, a->desc.allocation_bytes, a->desc.flags, &layout)) {
        return FALSE;
    }
    *view = (osvgpu_twod_buffer){a->gpu_virtual_address, a->desc.allocation_bytes};
    return TRUE;
}

static NTSTATUS osvgpu_wddm_render_copy(HANDLE context_handle,
    INOUT_PDXGKARG_RENDER args, BOOLEAN buffer_copy)
{
    osvgpu_wddm_context *context = context_handle;
    osvgpu_wddm_level_copy leveled;
    osvgpu_wddm_color_copy command;
    osvgpu_wddm_buffer_copy buffer;
    osvgpu_wddm_dma_private *private_data;
    osvgpu_twod_buffer src, dst;
    osvgpu_twod_surface color_src, color_dst;
    uint32_t push[OSVGPU_TWOD_BYTE_COPY_DWORDS];
    C_ASSERT(OSVGPU_TWOD_BYTE_COPY_DWORDS >= OSVGPU_TWOD_COPY_DWORDS);
    size_t words;
#if OSVGPU_INTERNAL_LEVEL_ZERO_UPLOAD_TRACE
    osvgpu_level_zero_copy traced = {0};
    const BOOLEAN trace_copy = !buffer_copy && args && args->CommandLength == sizeof(traced);
#endif
    /* The level copy is COPY_COLOR with a destination level behind it. The
     * operation word, read below, has to agree with the length. */
#if OSVGPU_INTERNAL_D3D9_HAL
    /* Longer by one word, it also names a level of the source (card #296). */
    osvgpu_wddm_level_source_copy from_level;
    const BOOLEAN level_source = !buffer_copy && args &&
        args->CommandLength == sizeof(from_level);
#endif
    const BOOLEAN level_copy =
#if OSVGPU_INTERNAL_LEVEL_ZERO_UPLOAD_TRACE
        trace_copy ||
#endif
#if OSVGPU_INTERNAL_D3D9_HAL
        level_source ||
#endif
        (!buffer_copy && args && args->CommandLength == sizeof(leveled));

    if (!context || context->magic != OSVGPU_WDDM_CONTEXT_MAGIC ||
        !context->device || context->device->magic != OSVGPU_WDDM_DEVICE_MAGIC ||
        !context->device->adapter ||
        args->CommandLength != (buffer_copy ? sizeof(buffer) :
#if OSVGPU_INTERNAL_LEVEL_ZERO_UPLOAD_TRACE
            trace_copy ? sizeof(traced) :
#endif
#if OSVGPU_INTERNAL_D3D9_HAL
            level_source ? sizeof(from_level) :
#endif
            level_copy ? sizeof(leveled) : sizeof(command)) ||
        (buffer_copy && args->MultipassOffset) || !args->pDmaBuffer || !args->pDmaBufferPrivateData ||
        args->DmaBufferPrivateDataSize < sizeof(*private_data) ||
        !args->pAllocationList || args->AllocationListSize != 2 ||
        args->pAllocationList[0].WriteOperation || !args->pAllocationList[1].WriteOperation) {
            if (buffer_copy) osvgpu_wddm_record_qword(L"RenderBufferCopyRejectStageTrace", 1u);
            return STATUS_INVALID_PARAMETER;
        }

    const osvgpu_wddm_allocation *source = args->pAllocationList[0].hDeviceSpecificAllocation;
    const osvgpu_wddm_allocation *destination = args->pAllocationList[1].hDeviceSpecificAllocation;
    __try {
        if (buffer_copy)
            RtlCopyMemory(&buffer, args->pCommand, sizeof(buffer));
#if OSVGPU_INTERNAL_LEVEL_ZERO_UPLOAD_TRACE
        else if (trace_copy) {
            RtlCopyMemory(&traced, args->pCommand, sizeof(traced));
            leveled = traced.level;
        }
#endif
#if OSVGPU_INTERNAL_D3D9_HAL
        else if (level_source) {
            RtlCopyMemory(&from_level, args->pCommand, sizeof(from_level));
            leveled = from_level.level;
        }
#endif
        else if (level_copy)
            RtlCopyMemory(&leveled, args->pCommand, sizeof(leveled));
        else
            RtlCopyMemory(&command, args->pCommand, sizeof(command));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return STATUS_INVALID_PARAMETER;
    }
    if (buffer_copy) {
        const BOOLEAN optimal = OSVGPU_INTERNAL_VULKAN_OPTIMAL_COLOR &&
            buffer.operation == OSVGPU_WDDM_COMMAND_COPY_OPTIMAL_COLOR;
        const BOOLEAN optimal_src = optimal && osvgpu_wddm_copy_optimal_view(source, &src);
        const BOOLEAN optimal_dst = optimal && osvgpu_wddm_copy_optimal_view(destination, &dst);
        if (buffer.magic != OSVGPU_WDDM_COMMAND_MAGIC ||
            buffer.version != OSVGPU_WDDM_COMMAND_VERSION ||
            buffer.size != sizeof(buffer) ||
            (optimal ? (!optimal_src && !optimal_dst) :
                buffer.operation != OSVGPU_WDDM_COMMAND_COPY_BUFFER) ||
            (!optimal_src && !osvgpu_wddm_buffer_view(source, &src)) ||
            (!optimal_dst && !osvgpu_wddm_buffer_view(destination, &dst)) ||
            !buffer.bytes ||
            buffer.source_offset > (optimal_src ? src.allocation_bytes : source->desc.width) ||
            buffer.bytes > (optimal_src ? src.allocation_bytes : source->desc.width) - buffer.source_offset ||
            buffer.destination_offset > (optimal_dst ? dst.allocation_bytes : destination->desc.width) ||
            buffer.bytes > (optimal_dst ? dst.allocation_bytes : destination->desc.width) - buffer.destination_offset ||
            source->desc.user_address > MAXULONGLONG - buffer.source_offset ||
            destination->desc.user_address > MAXULONGLONG - buffer.destination_offset) {
                if (buffer_copy) osvgpu_wddm_record_qword(L"RenderBufferCopyRejectStageTrace", 2u);
                return STATUS_INVALID_PARAMETER;
            }
        const ULONGLONG source_begin = source->desc.user_address + buffer.source_offset;
        const ULONGLONG destination_begin = destination->desc.user_address + buffer.destination_offset;
        if (source_begin > MAXULONGLONG - buffer.bytes ||
            destination_begin > MAXULONGLONG - buffer.bytes ||
            (source_begin < destination_begin + buffer.bytes &&
             destination_begin < source_begin + buffer.bytes)) {
                if (buffer_copy) osvgpu_wddm_record_qword(L"RenderBufferCopyRejectStageTrace", 3u);
                return STATUS_INVALID_PARAMETER;
            }
    } else if (level_copy) {
        command = leveled.copy;
        if (command.magic != OSVGPU_WDDM_COMMAND_MAGIC ||
            command.version != OSVGPU_WDDM_COMMAND_VERSION ||
#if OSVGPU_INTERNAL_LEVEL_ZERO_UPLOAD_TRACE
            (trace_copy ? command.size != sizeof(traced) || !traced.sequence || !traced.probe_pid :
#endif
#if OSVGPU_INTERNAL_D3D9_HAL
            command.size != (level_source ? sizeof(from_level) : sizeof(leveled))
#else
            command.size != sizeof(leveled)
#endif
#if OSVGPU_INTERNAL_LEVEL_ZERO_UPLOAD_TRACE
            )
#endif
            ||
            command.operation != OSVGPU_WDDM_COMMAND_COPY_COLOR_LEVEL ||
            source == destination ||
            !osvgpu_wddm_copy_surface(source, &color_src) || color_src.tiled ||
#if OSVGPU_INTERNAL_D3D9_HAL
            (level_source && !osvgpu_wddm_linear_level_source(source,
                from_level.source_level, &color_src)) ||
#endif
            !osvgpu_wddm_level_surface(destination, leveled.destination_level,
                &color_dst) ||
            color_src.rgba_order != color_dst.rgba_order)
            return STATUS_INVALID_PARAMETER;
    } else {
        const BOOLEAN byte_copy = osvgpu_wddm_byte_copy_surface(source, &color_src) &&
            osvgpu_wddm_byte_copy_surface(destination, &color_dst);
        if (command.magic != OSVGPU_WDDM_COMMAND_MAGIC ||
            command.version != OSVGPU_WDDM_COMMAND_VERSION ||
            command.size != sizeof(command) || command.operation != OSVGPU_WDDM_COMMAND_COPY_COLOR ||
            (byte_copy && source->desc.format != destination->desc.format) ||
            (!byte_copy && (!osvgpu_wddm_copy_surface(source, &color_src) ||
            (!osvgpu_wddm_copy_surface(destination, &color_dst) &&
             (color_src.tiled ||
              !osvgpu_wddm_bgrx_destination(destination, &color_dst))))) ||
            color_src.rgba_order != color_dst.rgba_order ||
            /* Never two tiled surfaces; two linear ones only on pages of
             * their own, each pitch times height long
             * (OSVGPU_UMD_FEATURE3_LINEAR_COLOR_COPY). */
            (color_src.tiled == color_dst.tiled &&
             (color_src.tiled || source == destination ||
              (color_src.gpu_va < color_dst.gpu_va +
                   (ULONGLONG)color_dst.pitch * color_dst.height &&
               color_dst.gpu_va < color_src.gpu_va +
                   (ULONGLONG)color_src.pitch * color_src.height))))
            return STATUS_INVALID_PARAMETER;
    }
    if (buffer_copy) {
        if (buffer.bytes > OSVGPU_TWOD_BYTE_COPY_MAX ||
            osvgpu_encode_twod_bytes(&src, &dst, buffer.source_offset,
                buffer.destination_offset, buffer.bytes, push,
                RTL_NUMBER_OF(push), &words) != OSVGPU_OK) {
                if (buffer_copy) osvgpu_wddm_record_qword(L"RenderBufferCopyRejectStageTrace", 4u);
                return STATUS_INVALID_PARAMETER;
            }
    } else {
        const int encoded = source->desc.format == OSVGPU_ESCAPE_FORMAT_R8_UNORM ||
            source->desc.format == OSVGPU_ESCAPE_FORMAT_A8_UNORM ?
            osvgpu_encode_twod_rect_y8(&color_src, &color_dst, command.source_x,
                command.source_y, command.destination_x, command.destination_y,
                command.width, command.height, push, RTL_NUMBER_OF(push), &words) :
            osvgpu_encode_twod_rect(&color_src, &color_dst, command.source_x,
                command.source_y, command.destination_x, command.destination_y,
                command.width, command.height, 0, push, RTL_NUMBER_OF(push), &words);
        if (encoded != OSVGPU_OK) return STATUS_INVALID_PARAMETER;
    }
    if (words * sizeof(ULONG) > args->DmaSize)
        return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;

    NTSTATUS status = osvgpu_wddm_setup_twod(context->device->adapter);
    if (!NT_SUCCESS(status)) {
        if (buffer_copy) osvgpu_wddm_record_qword(L"RenderBufferCopyRejectStageTrace", 5u);
        return status;
    }

    private_data = args->pDmaBufferPrivateData;
    private_data->magic = OSVGPU_WDDM_DMA_PRIVATE_MAGIC;
    private_data->size = sizeof(*private_data);
    private_data->dma_buffer = buffer_copy ? NULL : args->pDmaBuffer;
    private_data->dma_bytes = (ULONG)(words * sizeof(ULONG));
    private_data->reserved = buffer_copy ? OSVGPU_WDDM_BUFFER_COPY_KIND : 0;
    private_data->has_textures = 0;
    if (buffer_copy)
        RtlCopyMemory(private_data->buffer_copy_dma, push, private_data->dma_bytes);
    RtlCopyMemory(args->pDmaBuffer, push, private_data->dma_bytes);
    args->pDmaBuffer = (PUCHAR)args->pDmaBuffer + private_data->dma_bytes;
    /* SubmitCommand takes the copy's words from the private record and checks
     * that the record lies inside the submitted private-data range. DxgKrnl
     * derives that range from how far Render advanced this pointer; left
     * alone, the range is empty and the submission is refused. */
    if (buffer_copy)
        args->pDmaBufferPrivateData = (PUCHAR)args->pDmaBufferPrivateData + sizeof(*private_data);
    osvgpu_wddm_record_qword(L"WddmColorCopyDmaBytesTrace", private_data->dma_bytes);
#if OSVGPU_INTERNAL_LEVEL_ZERO_UPLOAD_TRACE && !defined(OSVGPU_OFFLINE_PROGRAM_CALLBACK_CHECK)
    /* Record only the ordinary level packet for the probe rectangle, after
     * validation and DMA encoding. The readback checks actual GPU results. */
    if (level_copy &&
#if OSVGPU_INTERNAL_D3D9_HAL
        !level_source &&
#endif
        !leveled.destination_level && !command.destination_x && !command.destination_y &&
        command.width == OSVGPU_LEVEL_ZERO_TRACE_WIDTH &&
        command.height == OSVGPU_LEVEL_ZERO_TRACE_HEIGHT &&
        destination->desc.width == command.width && destination->desc.height == command.height &&
        (destination->desc.format == OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM ||
         destination->desc.format == OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM)) {
        LARGE_INTEGER now;
        KeQuerySystemTimePrecise(&now);
        osvgpu_level_zero_render_trace receipt = {
            (ULONGLONG)now.QuadPart, OSVGPU_LEVEL_ZERO_TRACE_VERSION,
            (ULONG)(ULONG_PTR)PsGetCurrentProcessId(), (ULONG)(ULONG_PTR)PsGetCurrentThreadId(),
            command.operation, leveled.destination_level, destination->desc.format,
            command.destination_x, command.destination_y, command.width, command.height,
            traced.sequence, traced.probe_pid,
        };
        osvgpu_wddm_record_value(OSVGPU_LEVEL_ZERO_TRACE_VALUE, REG_BINARY,
            &receipt, sizeof(receipt));
    }
#endif
    return STATUS_SUCCESS;
}

#if OSVGPU_INTERNAL_SPIRV_SUBMIT
/* The longest inner SPIR-V packet and the largest reference list. With
 * sixteen textures they are too large to keep on the kernel stack. */
struct osvgpu_wddm_spirv_render_scratch {
    union {
        struct osvgpu_wddm_spirv_output_draw wide;
        struct osvgpu_wddm_spirv_instance_draw instance;
        struct osvgpu_wddm_spirv_depth_instance_draw depth_instance;
        struct osvgpu_wddm_spirv_sampled_draw sampled;
        struct osvgpu_wddm_spirv_depth_stencil_draw depth_stencil;
    } command;
    struct osvgpu_draw_allocation views[OSVGPU_SPIRV_SAMPLED_MAX_REFS];
};

static NTSTATUS osvgpu_wddm_render_spirv_with(HANDLE context_handle,
    INOUT_PDXGKARG_RENDER args, struct osvgpu_wddm_spirv_render_scratch *scratch)
{
    osvgpu_wddm_context *context = context_handle;
    struct osvgpu_wddm_spirv_output_draw *const packet = &scratch->command.wide;
    uint32_t header[4];
    UINT bytes = args->CommandLength;
    UINT refs = args->AllocationListSize;
    ULONGLONG report_va = 0;
    C_ASSERT(OSVGPU_SPIRV_SAMPLED_MAX_REFS >= OSVGPU_SPIRV_DEPTH_UNIFORM_MAX_REFS);
    C_ASSERT(OSVGPU_SPIRV_SAMPLED_MAX_REFS >= OSVGPU_SPIRV_DEPTH_INSTANCE_MAX_REFS);
    C_ASSERT(OSVGPU_SPIRV_SAMPLED_MAX_REFS >= OSVGPU_SPIRV_INSTANCE_MAX_REFS);
    C_ASSERT(OSVGPU_SPIRV_SAMPLED_MAX_REFS <= OSVGPU_WDDM_ALLOCATION_LIST_SIZE - 1u);
    C_ASSERT(sizeof(scratch->command.sampled) >= sizeof(scratch->command.wide));
    C_ASSERT(sizeof(scratch->command.sampled) >= sizeof(scratch->command.instance));
    C_ASSERT(sizeof(scratch->command.sampled) >= sizeof(scratch->command.depth_instance));
    uint64_t write_mask = 0;
    size_t words = 0;
    const size_t capacity = OSVGPU_C997_BACKED_DRAW_MAX_DWORDS +
        (OSVGPU_INTERNAL_VULKAN_OCCLUSION ? OSVGPU_OCCLUSION_METHOD_WORDS : 0);
    C_ASSERT(OSVGPU_C997_BACKED_DRAW_MAX_DWORDS * sizeof(ULONG) <= OSVGPU_GRAPHICS_SEMA_CPU_OFF);
    C_ASSERT(OSVGPU_C997_BACKED_DRAW_MAX_DWORDS >=
        OSVGPU_C997_DRAW_MAX_DWORDS + OSVGPU_NV9097_CLEAR_DWORDS);
    C_ASSERT(sizeof(scratch->command) >= sizeof(struct osvgpu_wddm_spirv_depth_uniform_draw));
    C_ASSERT(sizeof(scratch->command) >= sizeof(struct osvgpu_wddm_spirv_depth_bias_draw));
    C_ASSERT(sizeof(scratch->command) >= sizeof(struct osvgpu_wddm_spirv_depth_stencil_draw));
    C_ASSERT((OSVGPU_C997_DRAW_MAX_DWORDS + OSVGPU_NV9097_CLEAR_DWORDS) *
        sizeof(ULONG) <= OSVGPU_GRAPHICS_SEMA_CPU_OFF);
    if (!context || context->magic != OSVGPU_WDDM_CONTEXT_MAGIC ||
        !context->device || context->device->magic != OSVGPU_WDDM_DEVICE_MAGIC ||
        !context->device->adapter || args->CommandLength < offsetof(struct osvgpu_wddm_spirv_draw, vertex_bytes) ||
        bytes > sizeof(scratch->command) + OSVGPU_OCCLUSION_HEADER_BYTES ||
        !args->pAllocationList || !refs || refs > RTL_NUMBER_OF(scratch->views) + 1 ||
        !args->pDmaBuffer || !args->pDmaBufferPrivateData ||
        args->DmaBufferPrivateDataSize < sizeof(osvgpu_wddm_dma_private) ||
        args->MultipassOffset)
        return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(scratch, sizeof(*scratch));
    __try {
        const UCHAR *data = args->pCommand;
        RtlCopyMemory(header, data, sizeof(header));
        if (header[3] == OSVGPU_WDDM_COMMAND_OCCLUSION_DRAW) {
            if (!OSVGPU_INTERNAL_VULKAN_OCCLUSION ||
                header[0] != OSVGPU_WDDM_COMMAND_MAGIC ||
                header[1] != OSVGPU_WDDM_COMMAND_VERSION || header[2] != bytes ||
                bytes < sizeof(header) * 2 || refs < 2)
                return STATUS_INVALID_PARAMETER;
            bytes -= sizeof(header);
            data += sizeof(header);
            const DXGK_ALLOCATIONLIST *ref = &args->pAllocationList[--refs];
            const osvgpu_wddm_allocation *report = ref->hDeviceSpecificAllocation;
            if (!ref->WriteOperation || !report ||
                report->magic != OSVGPU_WDDM_ALLOCATION_MAGIC ||
                report->is_primary || report->is_standard || !report->backing_mdl ||
                report->desc.flags != OSVGPU_UMD_RESOURCE_BUFFER ||
                report->desc.width < OSVGPU_OCCLUSION_REPORT_BYTES ||
                !report->gpu_virtual_address ||
                report->gpu_virtual_address % OSVGPU_OCCLUSION_REPORT_BYTES ||
                report->gpu_virtual_address >
                    OSVGPU_GPFIFO_GPU_VA_LIMIT - OSVGPU_OCCLUSION_REPORT_BYTES ||
                MmGetMdlByteCount(report->backing_mdl) != report->desc.allocation_bytes)
                return STATUS_INVALID_PARAMETER;
            for (UINT i = 0; i < refs; ++i)
                if (args->pAllocationList[i].hDeviceSpecificAllocation == report)
                    return STATUS_INVALID_PARAMETER;
            report_va = report->gpu_virtual_address;
        }
        if (bytes < sizeof(header)) return STATUS_INVALID_PARAMETER;
        RtlCopyMemory(header, data, sizeof(header));
        if (!OSVGPU_D24S8_ENABLED &&
            (header[3] == OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_STENCIL_DRAW ||
             (header[3] == OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_CLEAR_RECT &&
              bytes == sizeof(struct osvgpu_wddm_spirv_depth_stencil_clear_rect))))
            return STATUS_INVALID_PARAMETER;
        if (bytes > sizeof(scratch->command) || refs > RTL_NUMBER_OF(scratch->views))
            return STATUS_INVALID_PARAMETER;
        RtlCopyMemory(&scratch->command, data, bytes);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return STATUS_INVALID_PARAMETER;
    }
    /* DxgKrnl supplies and retains these allocations for the submission.
     * No user-provided handles, addresses, or executable bytes enter DMA. */
    for (UINT i = 0; i < refs; ++i) {
        const DXGK_ALLOCATIONLIST *ref = &args->pAllocationList[i];
        const osvgpu_wddm_allocation *allocation = ref->hDeviceSpecificAllocation;
        if (!allocation || allocation->magic != OSVGPU_WDDM_ALLOCATION_MAGIC ||
            !allocation->backing_mdl || allocation->is_primary || allocation->is_standard ||
            MmGetMdlByteCount(allocation->backing_mdl) != allocation->desc.allocation_bytes)
            return STATUS_INVALID_PARAMETER;
        if (ref->WriteOperation) write_mask |= UINT64_C(1) << i;
        scratch->views[i] = (struct osvgpu_draw_allocation){
            allocation->gpu_virtual_address, allocation->desc.allocation_bytes,
            allocation->desc.flags |
                (allocation->desc.version == OSVGPU_UMD_RESOURCE_TILED_VOLUME_VERSION ?
                    allocation->desc.shared_format << OSVGPU_DRAW_VOLUME_DEPTH_SHIFT : 0),
            allocation->desc.width, allocation->desc.height,
            allocation->desc.pitch, allocation->desc.format,
        };
    }
    const ULONG operation = packet->draw.draw.work.pass.draw.operation;
    const BOOLEAN sampled = operation == OSVGPU_WDDM_COMMAND_SPIRV_SAMPLED_DRAW;
    /* A sampled draw also needs the texture pools its headers go into. */
    uint32_t *push = ExAllocatePool2(POOL_FLAG_NON_PAGED,
        capacity * sizeof(*push) + (sampled ? sizeof(struct osvgpu_texture_pools) : 0),
        OSVGPU_WDDM_CONTEXT_TAG);
    if (!push) return STATUS_INSUFFICIENT_RESOURCES;
    struct osvgpu_texture_pools *pools =
        sampled ? (struct osvgpu_texture_pools *)(push + capacity) : NULL;
    const size_t prefix_words = report_va ? 6 : 0;
    const size_t extra_words = report_va ? OSVGPU_OCCLUSION_METHOD_WORDS : 0;
    int result = OSVGPU_DRAW_INVALID;
    if (sampled) {
        /* The pool address goes into the pushbuffer, so it exists first. */
        osvgpu_wddm_adapter *adapter = context->device->adapter;
        ExAcquireFastMutex(&adapter->escape_mutex);
        NTSTATUS backed = osvgpu_wddm_prepare_texture_backing(adapter);
        osvgpu_wddm_escape_unlock(adapter);
        if (!NT_SUCCESS(backed)) {
            ExFreePoolWithTag(push, OSVGPU_WDDM_CONTEXT_TAG);
            return backed;
        }
        result = osvgpu_encode_c997_spirv_sampled_submission(&scratch->command.sampled,
            bytes, scratch->views, refs, write_mask, adapter->texture_backing->gpu_virtual_address,
            pools, push + prefix_words, capacity - extra_words, &words);
    } else {
        result = osvgpu_encode_c997_spirv_submission(&scratch->command,
            bytes, scratch->views, refs, write_mask, push + prefix_words, capacity - extra_words,
            &words);
    }
    if (result == OSVGPU_OK && report_va) {
        /* One pushbuffer owns the counter from reset through report. The
         * shared graphics channel can switch submitters between packets. */
        const uint32_t begin[] = {
            0x20010000u, 0xc997u, /* SET_OBJECT */
            0x2001054cu, 1,       /* CLEAR_REPORT_VALUE: ZPASS_PIXEL_CNT */
            0x20010545u, 1,       /* SET_ZPASS_PIXEL_COUNT: enable */
        };
        const uint32_t end[] = {
            0x20010044u, 0,       /* WAIT_FOR_IDLE */
            0x200406c0u, (uint32_t)(report_va >> 32), (uint32_t)report_va, 0,
            (0x15u << 23) | (0xfu << 12) | 2u, /* ZPASS_PIXEL_CNT64, ALL, REPORT_ONLY */
            0x20010545u, 0,       /* SET_ZPASS_PIXEL_COUNT: disable */
        };
        C_ASSERT(RTL_NUMBER_OF(begin) + RTL_NUMBER_OF(end) == OSVGPU_OCCLUSION_METHOD_WORDS);
        RtlCopyMemory(push, begin, sizeof(begin));
        words += prefix_words;
        RtlCopyMemory(push + words, end, sizeof(end));
        words += RTL_NUMBER_OF(end);
    }
    NTSTATUS status = STATUS_INVALID_PARAMETER;
    if (result == OSVGPU_OK) {
        if (words * sizeof(*push) > args->DmaSize ||
            words * sizeof(*push) > OSVGPU_GRAPHICS_SEMA_CPU_OFF) {
            status = STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
        } else {
            osvgpu_wddm_adapter *adapter = context->device->adapter;
            if (operation == OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_DRAW ||
                operation == OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_UNIFORM_DRAW ||
                operation == OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_BIAS_DRAW ||
                operation == OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_INSTANCE_DRAW ||
                operation == OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_STENCIL_DRAW) {
                status = osvgpu_wddm_setup_twod(adapter);
            } else {
                ExAcquireFastMutex(&adapter->escape_mutex);
                status = osvgpu_wddm_setup_graphics_channel(adapter);
                osvgpu_wddm_escape_unlock(adapter);
            }
            if (NT_SUCCESS(status)) {
                RtlCopyMemory(args->pDmaBuffer, push, words * sizeof(*push));
                osvgpu_wddm_dma_private *dma = args->pDmaBufferPrivateData;
                RtlZeroMemory(dma, sizeof(*dma));
                dma->magic = OSVGPU_WDDM_DMA_PRIVATE_MAGIC;
                dma->size = sizeof(*dma);
                dma->dma_buffer = args->pDmaBuffer;
                dma->dma_bytes = (ULONG)(words * sizeof(*push));
                if (sampled) {
                    /* SubmitCommand uploads the pools ahead of this DMA. */
                    RtlCopyMemory(&dma->textures, pools, sizeof(dma->textures));
                    dma->has_textures = 1;
                }
                args->pDmaBuffer = (PUCHAR)args->pDmaBuffer + dma->dma_bytes;
                /* Report the private record written by this Render call. */
                args->pDmaBufferPrivateData = (PUCHAR)dma + sizeof(*dma);
            }
        }
    }
    ExFreePoolWithTag(push, OSVGPU_WDDM_CONTEXT_TAG);
    return status;
}

static NTSTATUS osvgpu_wddm_render_spirv(HANDLE context_handle, INOUT_PDXGKARG_RENDER args)
{
    struct osvgpu_wddm_spirv_render_scratch *scratch = ExAllocatePool2(POOL_FLAG_NON_PAGED,
        sizeof(*scratch), OSVGPU_WDDM_CONTEXT_TAG);
    if (!scratch) return STATUS_INSUFFICIENT_RESOURCES;
    const NTSTATUS status = osvgpu_wddm_render_spirv_with(context_handle, args, scratch);
    ExFreePoolWithTag(scratch, OSVGPU_WDDM_CONTEXT_TAG);
    return status;
}

#endif

/* The GPU time packet: the D3D9 trial's timestamp queries, or Vulkan's. */
#if OSVGPU_TIMESTAMP_PACKET_ENABLED
/* A GPU time report into the one allocation of the list, on the graphics
 * channel. The channel's fence follows it like any other graphics packet. */
static NTSTATUS osvgpu_wddm_render_timestamp(HANDLE context_handle,
    INOUT_PDXGKARG_RENDER args)
{
    osvgpu_wddm_context *context = context_handle;
    struct osvgpu_wddm_timestamp packet;
    uint32_t push[OSVGPU_TIMESTAMP_METHOD_WORDS];
    size_t words = 0;
    if (!context || context->magic != OSVGPU_WDDM_CONTEXT_MAGIC ||
        !context->device || context->device->magic != OSVGPU_WDDM_DEVICE_MAGIC ||
        !context->device->adapter || args->CommandLength != sizeof(packet) ||
        !args->pAllocationList || args->AllocationListSize != 1 ||
        !args->pAllocationList[0].WriteOperation ||
        !args->pDmaBuffer || !args->pDmaBufferPrivateData ||
        args->DmaBufferPrivateDataSize < sizeof(osvgpu_wddm_dma_private) ||
        args->MultipassOffset)
        return STATUS_INVALID_PARAMETER;
    __try {
        RtlCopyMemory(&packet, args->pCommand, sizeof(packet));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return STATUS_INVALID_PARAMETER;
    }
    const osvgpu_wddm_allocation *report =
        args->pAllocationList[0].hDeviceSpecificAllocation;
    if (packet.magic != OSVGPU_WDDM_COMMAND_MAGIC ||
        packet.version != OSVGPU_WDDM_COMMAND_VERSION ||
        packet.size != sizeof(packet) ||
        packet.operation != OSVGPU_WDDM_COMMAND_TIMESTAMP || packet.reserved ||
        !report || report->magic != OSVGPU_WDDM_ALLOCATION_MAGIC ||
        report->is_primary || report->is_standard || !report->backing_mdl ||
        report->desc.flags != OSVGPU_UMD_RESOURCE_BUFFER ||
        report->desc.width < OSVGPU_TIMESTAMP_REPORT_BYTES ||
        MmGetMdlByteCount(report->backing_mdl) != report->desc.allocation_bytes ||
        osvgpu_encode_c997_timestamp(report->gpu_virtual_address, packet.marker,
            push, RTL_NUMBER_OF(push), &words) != OSVGPU_OK)
        return STATUS_INVALID_PARAMETER;
    if (words * sizeof(*push) > args->DmaSize)
        return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
    osvgpu_wddm_adapter *adapter = context->device->adapter;
    ExAcquireFastMutex(&adapter->escape_mutex);
    const NTSTATUS status = osvgpu_wddm_setup_graphics_channel(adapter);
    osvgpu_wddm_escape_unlock(adapter);
    if (!NT_SUCCESS(status))
        return status;
    RtlCopyMemory(args->pDmaBuffer, push, words * sizeof(*push));
    osvgpu_wddm_dma_private *dma = args->pDmaBufferPrivateData;
    RtlZeroMemory(dma, sizeof(*dma));
    dma->magic = OSVGPU_WDDM_DMA_PRIVATE_MAGIC;
    dma->size = sizeof(*dma);
    dma->dma_buffer = args->pDmaBuffer;
    dma->dma_bytes = (ULONG)(words * sizeof(*push));
    args->pDmaBuffer = (PUCHAR)args->pDmaBuffer + dma->dma_bytes;
    args->pDmaBufferPrivateData = (PUCHAR)dma + sizeof(*dma);
    return STATUS_SUCCESS;
}
#endif

#if OSVGPU_COUNTED_DRAW_ENABLED
/* A Direct3D occlusion query's draw. The draw behind the header goes through
 * its ordinary path, which writes into the DMA buffer past the counter's first
 * methods and within what is left for them at the end. */
static NTSTATUS osvgpu_wddm_render_counted_draw(HANDLE context_handle,
    INOUT_PDXGKARG_RENDER args)
{
    C_ASSERT((OSVGPU_C997_BACKED_DRAW_MAX_DWORDS + OSVGPU_C997_SAMPLE_DWORDS) *
        sizeof(ULONG) <= OSVGPU_GRAPHICS_SEMA_CPU_OFF);
    struct {
        struct osvgpu_wddm_counted_draw counted;
        uint32_t draw[4]; /* the draw's magic, version, size and operation */
    } packet;
    uint32_t begin[OSVGPU_C997_SAMPLE_BEGIN_DWORDS], end[OSVGPU_C997_SAMPLE_END_DWORDS];
    if (!args || !args->pCommand || args->CommandLength < sizeof(packet) ||
        !args->pAllocationList || args->AllocationListSize < 2 ||
        !args->pDmaBuffer || !args->pDmaBufferPrivateData ||
        args->DmaBufferPrivateDataSize < sizeof(osvgpu_wddm_dma_private) ||
        args->MultipassOffset)
        return STATUS_INVALID_PARAMETER;
    __try {
        RtlCopyMemory(&packet, args->pCommand, sizeof(packet));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return STATUS_INVALID_PARAMETER;
    }
    /* The draw path reads the draw again and refuses a changed operation. */
    const ULONG operation = packet.draw[3];
    const BOOLEAN textured = operation == OSVGPU_WDDM_COMMAND_TEXTURED_DRAW ||
        operation == OSVGPU_WDDM_COMMAND_INDEXED_DRAW ||
        operation == OSVGPU_WDDM_COMMAND_TEXTURED_MRT_DRAW;
    const BOOLEAN plain = operation == OSVGPU_WDDM_COMMAND_DRAW ||
        operation == OSVGPU_WDDM_COMMAND_MRT_DRAW ||
        operation == OSVGPU_WDDM_COMMAND_INDEXED_MRT_DRAW ||
        (OSVGPU_INTERNAL_GEOMETRY_DRAW && operation == OSVGPU_WDDM_COMMAND_GEOMETRY_DRAW);
    if (packet.counted.magic != OSVGPU_WDDM_COMMAND_MAGIC ||
        packet.counted.version != OSVGPU_WDDM_COMMAND_VERSION ||
        packet.counted.size != args->CommandLength ||
        packet.counted.operation != OSVGPU_WDDM_COMMAND_COUNTED_DRAW ||
        packet.counted.reserved ||
        packet.counted.report_offset % sizeof(struct osvgpu_sample_report) ||
        (!plain && !textured))
        return STATUS_INVALID_PARAMETER;
    const UINT draw_allocations = args->AllocationListSize - 1u;
    const DXGK_ALLOCATIONLIST *ref = &args->pAllocationList[draw_allocations];
    const osvgpu_wddm_allocation *report = ref->hDeviceSpecificAllocation;
    if (!ref->WriteOperation || !report ||
        report->magic != OSVGPU_WDDM_ALLOCATION_MAGIC ||
        report->is_primary || report->is_standard || !report->backing_mdl ||
        report->desc.flags != OSVGPU_UMD_RESOURCE_BUFFER ||
        MmGetMdlByteCount(report->backing_mdl) != report->desc.allocation_bytes ||
        report->desc.width > report->desc.allocation_bytes ||
        report->desc.width < sizeof(struct osvgpu_sample_report) ||
        packet.counted.report_offset >
            report->desc.width - sizeof(struct osvgpu_sample_report) ||
        !report->gpu_virtual_address ||
        report->gpu_virtual_address >
            OSVGPU_GPFIFO_GPU_VA_LIMIT - report->desc.allocation_bytes ||
        osvgpu_encode_c997_sample_count(
            report->gpu_virtual_address + packet.counted.report_offset,
            begin, end) != OSVGPU_OK)
        return STATUS_INVALID_PARAMETER;
    /* The draw must not name the report: it could overwrite its own count. */
    for (UINT i = 0; i < draw_allocations; ++i)
        if (args->pAllocationList[i].hDeviceSpecificAllocation == report)
            return STATUS_INVALID_PARAMETER;
    const UINT capacity = min(args->DmaSize, OSVGPU_GRAPHICS_SEMA_CPU_OFF);
    if (capacity < sizeof(begin) + sizeof(end))
        return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
    DXGKARG_RENDER draw = *args;
    draw.pCommand = (const UCHAR *)args->pCommand + sizeof(packet.counted);
    draw.CommandLength -= sizeof(packet.counted);
    draw.AllocationListSize = draw_allocations;
    draw.pDmaBuffer = (PUCHAR)args->pDmaBuffer + sizeof(begin);
    draw.DmaSize = capacity - (UINT)(sizeof(begin) + sizeof(end));
    const NTSTATUS status = textured ?
        osvgpu_wddm_render_textured_draw(context_handle, &draw, operation) :
        osvgpu_wddm_render_draw(context_handle, &draw, operation);
    if (!NT_SUCCESS(status))
        return status;
    /* The draw path advanced its pointer past its methods and filled the
     * record; SubmitCommand takes the whole range, counter included. */
    osvgpu_wddm_dma_private *dma = args->pDmaBufferPrivateData;
    RtlCopyMemory(args->pDmaBuffer, begin, sizeof(begin));
    RtlCopyMemory(draw.pDmaBuffer, end, sizeof(end));
    dma->dma_buffer = args->pDmaBuffer;
    dma->dma_bytes += (ULONG)(sizeof(begin) + sizeof(end));
    args->pDmaBuffer = (PUCHAR)draw.pDmaBuffer + sizeof(end);
    return STATUS_SUCCESS;
}
#endif

static NTSTATUS osvgpu_wddm_render_rect_fill(HANDLE context_handle,
    INOUT_PDXGKARG_RENDER args)
{
    osvgpu_wddm_context *context = context_handle;
    osvgpu_wddm_rect_fill command;
    osvgpu_wddm_dma_private *private_data;
    osvgpu_twod_surface dst = {0};
    uint32_t push[OSVGPU_TWOD_FILL_DWORDS];
    size_t words = 0;
    NTSTATUS status;

    if (!context || context->magic != OSVGPU_WDDM_CONTEXT_MAGIC ||
        !context->device || context->device->magic != OSVGPU_WDDM_DEVICE_MAGIC ||
        !context->device->adapter || !args->pCommand ||
        args->CommandLength != sizeof(command) || args->MultipassOffset ||
        !args->pDmaBuffer || !args->pDmaBufferPrivateData ||
        args->DmaBufferPrivateDataSize < sizeof(*private_data) ||
        !args->pAllocationList || args->AllocationListSize != 1 ||
        !args->pAllocationList[0].WriteOperation)
        return STATUS_INVALID_PARAMETER;
    __try {
        RtlCopyMemory(&command, args->pCommand, sizeof(command));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return STATUS_INVALID_PARAMETER;
    }
    const osvgpu_wddm_allocation *allocation =
        args->pAllocationList[0].hDeviceSpecificAllocation;
    if (command.magic != OSVGPU_WDDM_COMMAND_MAGIC ||
        command.version != OSVGPU_WDDM_COMMAND_VERSION ||
        command.size != sizeof(command) ||
        command.operation != OSVGPU_WDDM_COMMAND_FILL_RECT ||
        !allocation || allocation->is_standard || allocation->is_primary ||
        !osvgpu_wddm_twod_surface(allocation, &dst, TRUE) || dst.tiled ||
        command.left >= command.right || command.top >= command.bottom ||
        command.right > dst.width || command.bottom > dst.height ||
        osvgpu_encode_twod_rect(NULL, &dst, 0, 0, command.left, command.top,
            command.right - command.left, command.bottom - command.top,
            command.color, push, RTL_NUMBER_OF(push), &words) != OSVGPU_OK)
        return STATUS_INVALID_PARAMETER;
    if (words * sizeof(ULONG) > args->DmaSize)
        return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
    status = osvgpu_wddm_setup_twod(context->device->adapter);
    if (!NT_SUCCESS(status)) return status;
    private_data = args->pDmaBufferPrivateData;
    private_data->magic = OSVGPU_WDDM_DMA_PRIVATE_MAGIC;
    private_data->size = sizeof(*private_data);
    private_data->dma_buffer = args->pDmaBuffer;
    private_data->dma_bytes = (ULONG)(words * sizeof(ULONG));
    private_data->reserved = 0;
    private_data->has_textures = 0;
    RtlCopyMemory(args->pDmaBuffer, push, private_data->dma_bytes);
    args->pDmaBuffer = (PUCHAR)args->pDmaBuffer + private_data->dma_bytes;
    return STATUS_SUCCESS;
}

static NTSTATUS osvgpu_wddm_render_compute_prepare(
    HANDLE context_handle, INOUT_PDXGKARG_RENDER args, BOOLEAN tiled)
{
    osvgpu_wddm_context *context = context_handle;
    struct osvgpu_wddm_compute_tile tile = {0};
    const ULONG packet_bytes = tiled ? sizeof(tile) : sizeof(tile.physical);
    if (!context || context->magic != OSVGPU_WDDM_CONTEXT_MAGIC ||
        !context->device || context->device->magic != OSVGPU_WDDM_DEVICE_MAGIC ||
        !context->device->adapter || !args || !args->pCommand ||
        args->CommandLength != packet_bytes || args->MultipassOffset ||
        !args->pDmaBuffer || !args->pDmaBufferPrivateData ||
        args->DmaBufferPrivateDataSize < sizeof(osvgpu_wddm_dma_private) ||
        !args->pAllocationList || args->AllocationListSize != 2)
        return STATUS_INVALID_PARAMETER;
    osvgpu_wddm_seal_compute_binding(context->device);
    __try {
        RtlCopyMemory(&tile, args->pCommand, packet_bytes);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return STATUS_INVALID_PARAMETER;
    }
    const struct osvgpu_wddm_compute_prepare packet = tile.physical;
    const BOOLEAN grid = !tiled && OSVGPU_INTERNAL_SPIRV_COMPUTE && !packet.storage_offset &&
        packet.code_bytes == sizeof(osvgpu_compute_grid_fixture);
    if ((tiled ? osvgpu_validate_wddm_compute_tile(&tile) :
         osvgpu_validate_wddm_compute_prepare_profile(&packet, sizeof(packet), grid)) != OSVGPU_OK)
        return STATUS_INVALID_PARAMETER;

    osvgpu_wddm_allocation *code = args->pAllocationList[0].hDeviceSpecificAllocation;
    osvgpu_wddm_allocation *storage = args->pAllocationList[1].hDeviceSpecificAllocation;
    if (args->pAllocationList[0].WriteOperation ||
        !args->pAllocationList[1].WriteOperation || !code || !storage || code == storage ||
        code->magic != OSVGPU_WDDM_ALLOCATION_MAGIC ||
        storage->magic != OSVGPU_WDDM_ALLOCATION_MAGIC ||
        !code->backing_mdl || !storage->backing_mdl ||
        code->is_primary || code->is_standard || storage->is_primary || storage->is_standard ||
        code->desc.flags != OSVGPU_UMD_RESOURCE_BUFFER ||
        storage->desc.flags != OSVGPU_UMD_RESOURCE_BUFFER ||
        MmGetMdlByteCount(code->backing_mdl) != code->desc.allocation_bytes ||
        MmGetMdlByteCount(storage->backing_mdl) != storage->desc.allocation_bytes ||
        packet.code_bytes > code->desc.width ||
        ((uint64_t)packet.first_element + packet.element_count) * 4u >
            storage->desc.width ||
        !osvgpu_wddm_compute_validate_backing(&packet,
            (struct osvgpu_wddm_compute_range){
                code->gpu_virtual_address, code->desc.allocation_bytes},
            (struct osvgpu_wddm_compute_range){
                storage->gpu_virtual_address, storage->desc.allocation_bytes}))
        return STATUS_INVALID_PARAMETER;

    if (!OSVGPU_INTERNAL_SPIRV_COMPUTE) {
        osvgpu_wddm_adapter *adapter = context->device->adapter;
        ExAcquireFastMutex(&adapter->escape_mutex);
        const NTSTATUS status = osvgpu_wddm_setup_compute_channel(adapter);
        osvgpu_wddm_escape_unlock(adapter);
        return NT_SUCCESS(status) ? STATUS_NOT_SUPPORTED : status;
    }

    /* Retain only structural inputs from a scalar program. The queue never
     * points the QMD at the caller's writable upload. */
    uint32_t store_value = 0;
    if (tiled) {
        if (!osvgpu_wddm_compute_tiled_code_matches(code->backing_system_address,
                packet.code_bytes, packet.gprs) &&
            (!OSVGPU_INTERNAL_SUBGROUP_BASIC ||
             !osvgpu_wddm_compute_subgroup_code_matches(code->backing_system_address,
                packet.code_bytes, packet.gprs)))
            return STATUS_INVALID_PARAMETER;
    } else if (grid) {
        if (!osvgpu_wddm_compute_grid_code_matches(code->backing_system_address,
                packet.code_bytes, packet.gprs))
            return STATUS_INVALID_PARAMETER;
    } else {
        uint8_t snapshot[sizeof(osvgpu_compute_store_fixture)];
        if (packet.code_bytes != sizeof(snapshot) || !code->backing_system_address)
            return STATUS_INVALID_PARAMETER;
        RtlCopyMemory(snapshot, code->backing_system_address, sizeof(snapshot));
        if (!osvgpu_wddm_decode_static_store(snapshot, sizeof(snapshot),
                packet.gprs, packet.storage_offset, &store_value))
            return STATUS_INVALID_PARAMETER;
    }
    if (args->DmaSize < sizeof(struct osvgpu_wddm_compute_launch))
        return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;

    osvgpu_wddm_adapter *adapter = context->device->adapter;
    ExAcquireFastMutex(&adapter->escape_mutex);
    osvgpu_wddm_process *process = osvgpu_wddm_bound_compute_process(context->device);
    const BOOLEAN isolated = process != NULL;
    osvgpu_wddm_compute_channel *state = isolated ? &process->compute : &adapter->shared_compute;
    NTSTATUS status;
    ULONGLONG storage_va = storage->gpu_virtual_address;
    if (isolated) {
        status = code->compute_owner == process && storage->compute_owner == process ?
            osvgpu_wddm_setup_process_compute(process) : STATUS_INVALID_PARAMETER;
        if (NT_SUCCESS(status))
            status = osvgpu_wddm_get_compute_alias(process, code);
        if (NT_SUCCESS(status))
            status = osvgpu_wddm_get_compute_alias(process, storage);
        if (NT_SUCCESS(status))
            storage_va = storage->compute_alias_va;
    } else {
        status = osvgpu_wddm_setup_compute_channel(adapter);
    }
    BOOLEAN first_process_channel = FALSE;
    if (isolated && NT_SUCCESS(status)) {
        if (!adapter->first_process_compute_channel)
            adapter->first_process_compute_channel = state->channel_handle;
        first_process_channel = adapter->first_process_compute_channel == state->channel_handle;
    }
    const ULONG channel_handle = state->channel_handle;
    const ULONG stage = state->stage;
    const ULONG token = state->work_token;
    const ULONGLONG gpfifo_va = state->gpfifo_gpu_va;
    const ULONGLONG push_va = state->push_gpu_va;
    ULONG rpc_function = 0, rpc_result = 0;
    if (!NT_SUCCESS(status) && adapter->message_page) {
        const volatile ULONG *header = adapter->message_page;
        rpc_function = header[3];
        rpc_result = header[4];
    }
    osvgpu_wddm_escape_unlock(adapter);
    /* Registry writes require PASSIVE_LEVEL, restored when the mutex is released. */
    if (isolated && NT_SUCCESS(status))
        osvgpu_wddm_record_qword(first_process_channel ? L"ComputeFirstProcessChannelTrace" :
            L"ComputeOtherProcessChannelTrace", channel_handle);
    osvgpu_wddm_record_qword(L"ComputeChannelStageTrace", stage);
    osvgpu_wddm_record_qword(L"ComputeChannelTokenTrace", token);
    osvgpu_wddm_record_qword(L"ComputeGpfifoGpuVaTrace", gpfifo_va);
    osvgpu_wddm_record_qword(L"ComputePushGpuVaTrace", push_va);
    osvgpu_wddm_record_qword(L"ComputeChannelStatusTrace", (ULONG)status);
    if (!NT_SUCCESS(status)) {
        osvgpu_wddm_record_qword(L"ComputeChannelLastRpcTrace",
                                 ((ULONGLONG)rpc_function << 32) | rpc_result);
    }
    if (!NT_SUCCESS(status))
        return status;

    const struct osvgpu_wddm_compute_range storage_range = {
        storage_va, storage->desc.allocation_bytes};
    const struct osvgpu_wddm_compute_range private_push = {push_va, PAGE_SIZE};
    if (!osvgpu_wddm_compute_range_valid(private_push, PAGE_SIZE) ||
        osvgpu_wddm_compute_ranges_overlap(storage_range, private_push))
        return STATUS_INVALID_PARAMETER;

    osvgpu_wddm_dma_private *data = args->pDmaBufferPrivateData;
    const struct osvgpu_wddm_compute_range private_code = {
        push_va + OSVGPU_COMPUTE_PROGRAM_OFFSET, packet.code_bytes};
    const struct osvgpu_wddm_compute_range private_control = {
        push_va + OSVGPU_COMPUTE_CONTROL_OFFSET, sizeof(data->compute.control)};
    if ((tiled ? osvgpu_wddm_build_compute_tile(&tile, private_code, storage_range,
                private_control, OSVGPU_COMPUTE_RELEASE_VALUE, &data->compute) :
            osvgpu_wddm_build_compute_launch_profile(&packet, private_code, storage_range,
                private_control, OSVGPU_COMPUTE_RELEASE_VALUE, grid, &data->compute)) != OSVGPU_OK)
        return STATUS_INVALID_PARAMETER;
    data->compute.store_value = store_value;

    data->magic = OSVGPU_WDDM_DMA_PRIVATE_MAGIC;
    data->size = sizeof(*data);
    data->dma_buffer = NULL;
    data->dma_bytes = sizeof(data->compute);
    data->reserved = OSVGPU_WDDM_COMPUTE_KIND;
    data->has_textures = 0;
    RtlZeroMemory(args->pDmaBuffer, data->dma_bytes);
    args->pDmaBuffer = (PUCHAR)args->pDmaBuffer + data->dma_bytes;
    args->pDmaBufferPrivateData = (PUCHAR)data + sizeof(*data);
    return STATUS_SUCCESS;
}

/* Validate declared launch spans. RM gives each bound process its own VAS.
 * Native instruction decoding and compiler provenance are outside this gate. */
static NTSTATUS osvgpu_wddm_render_compute_general(
    HANDLE context_handle, INOUT_PDXGKARG_RENDER args)
{
    if (!OSVGPU_INTERNAL_SPIRV_COMPUTE || !OSVGPU_INTERNAL_PROCESS_COMPUTE)
        return STATUS_NOT_SUPPORTED;
    osvgpu_wddm_context *context = context_handle;
    if (!context || context->magic != OSVGPU_WDDM_CONTEXT_MAGIC ||
        !context->device || context->device->magic != OSVGPU_WDDM_DEVICE_MAGIC ||
        !args->pCommand || (args->CommandLength != OSVGPU_WDDM_COMPUTE_GENERAL_BASE_BYTES &&
            (!OSVGPU_INTERNAL_GENERAL_DISPATCH_BASE || args->CommandLength != sizeof(struct osvgpu_wddm_compute_general))) ||
        args->MultipassOffset || !args->pDmaBuffer || !args->pDmaBufferPrivateData ||
        args->DmaBufferPrivateDataSize < sizeof(osvgpu_wddm_dma_private) || !args->pAllocationList)
        return STATUS_INVALID_PARAMETER;
    osvgpu_wddm_seal_compute_binding(context->device);
    osvgpu_wddm_process *process = osvgpu_wddm_bound_compute_process(context->device);
    if (!process)
        return STATUS_NOT_SUPPORTED;


    struct osvgpu_wddm_compute_general packet = {0};
    __try {
        RtlCopyMemory(&packet, args->pCommand, args->CommandLength);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return STATUS_INVALID_PARAMETER;
    }
    if (osvgpu_validate_wddm_compute_general(&packet, args->CommandLength) != OSVGPU_OK ||
        args->AllocationListSize != packet.bindings + 1)
        return STATUS_INVALID_PARAMETER;
    if (args->DmaSize < sizeof(osvgpu_wddm_compute_general_dma))
        return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;

    osvgpu_wddm_adapter *adapter = context->device->adapter;
    osvgpu_wddm_allocation *code = NULL;
    struct osvgpu_wddm_compute_range aliases[OSVGPU_SPIRV_COMPUTE_STORAGE_SLOTS];
    NTSTATUS status = STATUS_INVALID_PARAMETER;
    ULONG stage = 1;
    ExAcquireFastMutex(&adapter->escape_mutex);
    for (UINT i = 0; i < args->AllocationListSize; ++i) {
        const DXGK_ALLOCATIONLIST *ref = &args->pAllocationList[i];
        osvgpu_wddm_allocation *allocation = ref->hDeviceSpecificAllocation;
        if (!allocation || allocation->magic != OSVGPU_WDDM_ALLOCATION_MAGIC ||
            allocation->compute_owner != process || !allocation->memory_registered ||
            !allocation->backing_mdl || !allocation->backing_system_address ||
            allocation->is_standard || allocation->is_primary ||
            MmGetMdlByteCount(allocation->backing_mdl) != allocation->desc.allocation_bytes)
            goto done;
        if (!i) {
            if (allocation->desc.flags != OSVGPU_UMD_RESOURCE_BUFFER ||
                ref->WriteOperation || packet.code_bytes > allocation->desc.width)
                goto done;
            code = allocation;
        } else {
            const struct osvgpu_wddm_compute_binding *binding = &packet.buffer[i - 1];
            const BOOLEAN write = (binding->access & OSVGPU_SPIRV_COMPUTE_WRITE) != 0;
            if (allocation == code || ref->WriteOperation != write)
                goto done;
            if (binding->access & OSVGPU_SPIRV_COMPUTE_IMAGE) {

                const unsigned format = binding->access >> OSVGPU_COMPUTE_IMAGE_FORMAT_SHIFT;
                const BOOLEAN atomic_format = OSVGPU_INTERNAL_COMPUTE_IMAGE_ATOMICS &&
                    osvgpu_storage_image_atomic_format(format);
                if (binding->access & OSVGPU_COMPUTE_IMAGE_TEXEL_BUFFER) {
                    if (!OSVGPU_INTERNAL_D3D11_COMPUTE || !OSVGPU_INTERNAL_COMPUTE_STORAGE_IMAGE ||
                        allocation->desc.flags != OSVGPU_UMD_RESOURCE_BUFFER ||
                        binding->offset > allocation->desc.width ||
                        binding->bytes > allocation->desc.width - binding->offset)
                        goto done;
                } else if ((!OSVGPU_INTERNAL_COMPUTE_STORAGE_IMAGE && !atomic_format) ||
                    ((binding->access & OSVGPU_SPIRV_COMPUTE_IMAGE_ATOMIC) && !atomic_format) ||
                    binding->bytes != allocation->desc.allocation_bytes) {
                    goto done;
                }
            } else if (allocation->desc.flags != OSVGPU_UMD_RESOURCE_BUFFER ||
                binding->offset > allocation->desc.width ||
                binding->bytes > allocation->desc.width - binding->offset) {
                goto done;
            }
        }
    }
    stage = 2;
    status = osvgpu_wddm_setup_process_compute(process);
    if (!NT_SUCCESS(status))
        goto done;
    stage = 3;
    for (UINT i = 0; i < packet.bindings; ++i) {
        osvgpu_wddm_allocation *allocation = args->pAllocationList[i + 1].hDeviceSpecificAllocation;
        status = osvgpu_wddm_get_compute_alias(process, allocation);
        if (!NT_SUCCESS(status))
            goto done;
        aliases[i] = (struct osvgpu_wddm_compute_range){
            allocation->compute_alias_va, allocation->desc.allocation_bytes,
        };
    }
    stage = 4;
    osvgpu_wddm_dma_private *data = args->pDmaBufferPrivateData;
    osvgpu_wddm_compute_general_dma *general = &data->general_compute;
    const struct osvgpu_wddm_compute_range program = {
        process->compute.push_gpu_va + OSVGPU_COMPUTE_PROGRAM_OFFSET, packet.code_bytes,
    };
    const struct osvgpu_wddm_compute_range control = {
        process->compute.push_gpu_va + OSVGPU_COMPUTE_CONTROL_OFFSET, sizeof(general->launch.control),
    };
    RtlZeroMemory(general, sizeof(*general));
    if (osvgpu_build_wddm_compute_general(&packet, aliases, packet.bindings, program, control,
            OSVGPU_COMPUTE_RELEASE_VALUE, &general->launch) != OSVGPU_OK) {
        status = STATUS_INVALID_PARAMETER;
        goto done;
    }
    stage = 5;
    for (UINT i = 0; i < packet.bindings; ++i) {
        const unsigned access = packet.buffer[i].access;
        if (!(access & OSVGPU_SPIRV_COMPUTE_IMAGE))
            continue;
        const osvgpu_wddm_allocation *a = args->pAllocationList[i + 1].hDeviceSpecificAllocation;
        const struct osvgpu_draw_allocation view = {
            .gpu_va = aliases[i].va, .bytes = aliases[i].bytes,
            .width = a->desc.width, .height = a->desc.height, .pitch = a->desc.pitch,
            .format = a->desc.format, .flags = a->desc.flags,
        };
        const struct osvgpu_wddm_compute_binding *binding = &packet.buffer[i];
        const int tic_status = access & OSVGPU_COMPUTE_IMAGE_TEXEL_BUFFER ?
            osvgpu_buffer_texture_header(&view, OSVGPU_COMPUTE_DXGI_FORMAT_R32_UINT,
                binding->offset / 4u, binding->bytes / 4u, general->image_tic[i + 1]) :
            osvgpu_encode_storage_image_tic(&view, access >> OSVGPU_COMPUTE_IMAGE_FORMAT_SHIFT,
                general->image_tic[i + 1]);
        if (tic_status != OSVGPU_OK) {
            status = STATUS_INVALID_PARAMETER;
            goto done;
        }
        general->image_count = i + 1;
    }
    if (general->image_count)
        osvgpu_wddm_compute_image_pool(&general->launch,
            process->compute.push_gpu_va + OSVGPU_COMPUTE_IMAGE_POOL_OFFSET, general->image_count);
    general->code_bytes = packet.code_bytes;
    RtlCopyMemory(general->code, code->backing_system_address, general->code_bytes);
    data->magic = OSVGPU_WDDM_DMA_PRIVATE_MAGIC;
    data->size = sizeof(*data);
    data->dma_buffer = NULL;
    data->dma_bytes = sizeof(*general);
    data->reserved = OSVGPU_WDDM_COMPUTE_GENERAL_KIND;
    data->has_textures = 0;
    RtlZeroMemory(args->pDmaBuffer, data->dma_bytes);
    args->pDmaBuffer = (PUCHAR)args->pDmaBuffer + data->dma_bytes;
    args->pDmaBufferPrivateData = (PUCHAR)data + sizeof(*data);
done:
    osvgpu_wddm_escape_unlock(adapter);
    if (NT_SUCCESS(status))
        osvgpu_wddm_record_qword(L"ComputeGeneralChannelTrace", process->compute.channel_handle);
    else
        osvgpu_wddm_record_qword(L"ComputeGeneralRejectStageTrace", stage);
    return status;
}

#if OSVGPU_SPIRV_RENDER_PASS_ENABLED
static NTSTATUS osvgpu_wddm_render_resolve(HANDLE context_handle, INOUT_PDXGKARG_RENDER args)
{
    const osvgpu_wddm_context *context = context_handle;
    struct osvgpu_wddm_rgba8_4x_resolve command;
    struct osvgpu_draw_allocation views[2];
    osvgpu_wddm_dma_private *data = args->pDmaBufferPrivateData;
    osvgpu_wddm_allocation *images[RTL_NUMBER_OF(views)];
    uint64_t write_mask = 0;
    size_t words;

    if (!context || context->magic != OSVGPU_WDDM_CONTEXT_MAGIC ||
        !context->device || context->device->magic != OSVGPU_WDDM_DEVICE_MAGIC ||
        !context->device->adapter || args->CommandLength != sizeof(command) ||
        !args->pDmaBuffer || !data || args->DmaBufferPrivateDataSize < sizeof(*data) ||
        args->MultipassOffset || !args->pAllocationList ||
        args->AllocationListSize != RTL_NUMBER_OF(views))
        return STATUS_INVALID_PARAMETER;
    __try {
        RtlCopyMemory(&command, args->pCommand, sizeof(command));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return STATUS_INVALID_PARAMETER;
    }

    osvgpu_wddm_adapter *adapter = context->device->adapter;
    ExAcquireFastMutex(&adapter->escape_mutex);
    NTSTATUS status = STATUS_INVALID_PARAMETER;
    for (UINT i = 0; i < RTL_NUMBER_OF(views); ++i) {
        const DXGK_ALLOCATIONLIST *ref = &args->pAllocationList[i];
        osvgpu_wddm_allocation *image = ref->hDeviceSpecificAllocation;
        if (!image || image->magic != OSVGPU_WDDM_ALLOCATION_MAGIC ||
            image->resolve_destroying || image->is_primary || image->is_standard ||
            !image->backing_mdl || !image->memory_registered || !image->virtual_reserved ||
            MmGetMdlByteCount(image->backing_mdl) != image->desc.allocation_bytes)
            goto out;
        if (ref->WriteOperation) write_mask |= UINT64_C(1) << i;
        images[i] = image;
        views[i] = (struct osvgpu_draw_allocation){
            image->gpu_virtual_address, image->desc.allocation_bytes,
            image->desc.flags, image->desc.width, image->desc.height,
            image->desc.pitch, image->desc.format,
        };
    }
    if (osvgpu_prepare_wddm_rgba8_4x_resolve(&command, sizeof(command), views,
            RTL_NUMBER_OF(views), write_mask, &data->resolve.upload))
        goto out;

    status = osvgpu_wddm_setup_graphics_channel(adapter);
    if (NT_SUCCESS(status))
        status = osvgpu_wddm_prepare_internal_backing(adapter,
            sizeof(struct osvgpu_rgba8_4x_resolve_storage), &adapter->resolve_backing,
            &adapter->resolve_backing_status);
    if (!NT_SUCCESS(status))
        goto out;

    if (osvgpu_encode_c997_rgba8_4x_resolve_push(&command, sizeof(command), views,
            RTL_NUMBER_OF(views), write_mask, adapter->resolve_backing->gpu_virtual_address,
            &data->resolve.upload, data->resolve.push,
            RTL_NUMBER_OF(data->resolve.push), &words)) {
        status = STATUS_INVALID_PARAMETER;
        goto out;
    }
    if (words * sizeof(ULONG) > args->DmaSize) {
        status = STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
        goto out;
    }

    for (UINT i = 0; i < RTL_NUMBER_OF(images); ++i) {
        data->resolve.images[i] = images[i];
        data->resolve.image_handles[i] = images[i]->memory_handle;
        data->resolve.image_serials[i] = images[i]->serial;
    }
    data->magic = OSVGPU_WDDM_DMA_PRIVATE_MAGIC;
    data->size = sizeof(*data);
    data->dma_buffer = NULL;
    data->dma_bytes = (ULONG)(words * sizeof(ULONG));
    data->reserved = OSVGPU_WDDM_RESOLVE_KIND;
    data->has_textures = 0;
    RtlCopyMemory(args->pDmaBuffer, data->resolve.push, data->dma_bytes);
    args->pDmaBuffer = (PUCHAR)args->pDmaBuffer + data->dma_bytes;
    args->pDmaBufferPrivateData = (PUCHAR)data + sizeof(*data);
out:
    osvgpu_wddm_escape_unlock(adapter);
    return status;
}
#endif

#if !defined(OSVGPU_WDDM_REPLAY) || !defined(osvgpu_wddm_render_clear)
static NTSTATUS APIENTRY osvgpu_wddm_render_clear(
    HANDLE context_handle, INOUT_PDXGKARG_RENDER args)
{
    ULONG header[4];
    if (!args || !args->pCommand || args->CommandLength < sizeof(header))
        return STATUS_INVALID_PARAMETER;
    __try {
        RtlCopyMemory(header, args->pCommand, sizeof(header));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return STATUS_INVALID_PARAMETER;
    }
#if OSVGPU_SPIRV_RENDER_PASS_ENABLED
    if (header[3] == OSVGPU_WDDM_COMMAND_RGBA8_4X_RESOLVE)
        return osvgpu_wddm_render_resolve(context_handle, args);
#endif
    if (header[3] == OSVGPU_WDDM_COMMAND_COMPUTE_GENERAL) {
        NTSTATUS status = osvgpu_wddm_render_compute_general(context_handle, args);
        osvgpu_wddm_record_qword(L"ComputeGeneralRenderStatusTrace", (ULONG)status);
        return status;
    }
    const BOOLEAN tiled = OSVGPU_INTERNAL_SPIRV_COMPUTE &&
        header[3] == OSVGPU_WDDM_COMMAND_COMPUTE_TILE;
    if (tiled || header[3] == OSVGPU_WDDM_COMMAND_COMPUTE_PREPARE) {
        if (!OSVGPU_INTERNAL_SPIRV_COMPUTE)
            return osvgpu_wddm_render_compute_prepare(context_handle, args, tiled);
        const BOOLEAN has_allocations = args->AllocationListSize != 0;
        osvgpu_wddm_record_qword(has_allocations ? L"ComputeRenderEntryTrace" :
            L"ComputeRenderEmptyListEntryTrace", args->AllocationListSize);
        NTSTATUS status = osvgpu_wddm_render_compute_prepare(context_handle, args, tiled);
        osvgpu_wddm_record_qword(has_allocations ? L"ComputeRenderStatusTrace" :
            L"ComputeRenderEmptyListStatusTrace", (ULONG)status);
        return status;
    }
    if (header[3] == OSVGPU_WDDM_COMMAND_TEXTURED_DRAW ||
        header[3] == OSVGPU_WDDM_COMMAND_INDEXED_DRAW ||
        header[3] == OSVGPU_WDDM_COMMAND_TEXTURED_MRT_DRAW)
        return osvgpu_wddm_render_textured_draw(context_handle,args,header[3]);
#if OSVGPU_TIMESTAMP_PACKET_ENABLED
    if (header[3] == OSVGPU_WDDM_COMMAND_TIMESTAMP)
        return osvgpu_wddm_render_timestamp(context_handle, args);
#endif
#if OSVGPU_COUNTED_DRAW_ENABLED
    if (header[3] == OSVGPU_WDDM_COMMAND_COUNTED_DRAW)
        return osvgpu_wddm_render_counted_draw(context_handle, args);
#endif
#if OSVGPU_INTERNAL_SPIRV_SUBMIT
    if (osvgpu_spirv_packet_size(header[3]) ||
        (OSVGPU_INTERNAL_VULKAN_OCCLUSION && header[3] == OSVGPU_WDDM_COMMAND_OCCLUSION_DRAW))
        return osvgpu_wddm_render_spirv(context_handle, args);
#endif
    if (OSVGPU_INTERNAL_VULKAN_BUFFER_COPY &&
        (header[3] == OSVGPU_WDDM_COMMAND_COPY_BUFFER ||
         (OSVGPU_INTERNAL_VULKAN_OPTIMAL_COLOR &&
          header[3] == OSVGPU_WDDM_COMMAND_COPY_OPTIMAL_COLOR))) {
        const NTSTATUS copy_status = osvgpu_wddm_render_copy(context_handle, args, TRUE);
        osvgpu_wddm_record_qword(L"RenderBufferCopyStatusTrace", (ULONG)copy_status);
        return copy_status;
    }
    if (OSVGPU_INTERNAL_D16_UPLOAD && header[3] == OSVGPU_WDDM_COMMAND_UPLOAD_D16)
        return osvgpu_wddm_render_d16(context_handle, args, FALSE);
    if (OSVGPU_INTERNAL_D16_READBACK && header[3] == OSVGPU_WDDM_COMMAND_READBACK_D16)
        return osvgpu_wddm_render_d16(context_handle, args, TRUE);
    if (header[3] == OSVGPU_WDDM_COMMAND_FILL_RECT)
        return osvgpu_wddm_render_rect_fill(context_handle, args);
    if (header[3] == OSVGPU_WDDM_COMMAND_COPY_COLOR ||
        header[3] == OSVGPU_WDDM_COMMAND_COPY_COLOR_LEVEL)
        return osvgpu_wddm_render_copy(context_handle, args, FALSE);
    if (header[3] == OSVGPU_WDDM_COMMAND_DRAW ||
        header[3] == OSVGPU_WDDM_COMMAND_MRT_DRAW ||
        header[3] == OSVGPU_WDDM_COMMAND_INDEXED_MRT_DRAW ||
        (OSVGPU_INTERNAL_GEOMETRY_DRAW && header[3] == OSVGPU_WDDM_COMMAND_GEOMETRY_DRAW) ||
        (OSVGPU_INTERNAL_TESSELLATION_DRAW &&
         header[3] == OSVGPU_WDDM_COMMAND_TESSELLATION_DRAW))
        return osvgpu_wddm_render_draw(context_handle, args, header[3]);
    return osvgpu_wddm_render_clear_only(context_handle, args);
}
#endif

#if OSVGPU_INTERNAL_SHARED_MAP_TRACE
#include "osvgpu_wddm_shared_trace.inc"
#endif

static BOOLEAN osvgpu_wddm_present_rect_valid(
    const RECT *rect, const osvgpu_wddm_allocation *allocation)
{
    return rect != NULL && allocation != NULL &&
        rect->left >= 0 && rect->top >= 0 &&
        rect->right > rect->left && rect->bottom > rect->top &&
        (ULONG)rect->right <= allocation->desc.width &&
        (ULONG)rect->bottom <= allocation->desc.height;
}

typedef struct osvgpu_wddm_present_operand {
    ULONGLONG gpu_va;
    ULONG width, height, pitch, bytes, format, layout;
} osvgpu_wddm_present_operand;

typedef struct osvgpu_wddm_present_event {
    LONGLONG begin_qpc, end_qpc;
    ULONG sequence, flags, status, src_count, dst_count;
    ULONG subrect_count, first, emitted;
    RECT src_rect, dst_rect, first_emitted_rect;
    osvgpu_wddm_present_operand src, dst;
} osvgpu_wddm_present_event;

static const GUID osvgpu_wddm_present_event_guid =
    {0x0d2ea40c, 0x525e, 0x4c64, {0xbd, 0x06, 0x36, 0xe9, 0x11, 0x26, 0x65, 0x9c}};

C_ASSERT(sizeof(osvgpu_wddm_present_event) == 160);

static osvgpu_wddm_present_operand osvgpu_wddm_present_describe(
    const osvgpu_wddm_allocation *allocation)
{
    if (!allocation || allocation->magic != OSVGPU_WDDM_ALLOCATION_MAGIC)
        return (osvgpu_wddm_present_operand){0};
    return (osvgpu_wddm_present_operand){allocation->gpu_virtual_address,
        allocation->desc.width, allocation->desc.height, allocation->desc.pitch,
        allocation->desc.allocation_bytes, allocation->desc.format, allocation->desc.flags};
}

enum osvgpu_wddm_present_rejection_reason {
    OSVGPU_PRESENT_REJECT_DEST_RECT = 1,
    OSVGPU_PRESENT_REJECT_PITCH,
    OSVGPU_PRESENT_REJECT_DIRTY_LIST,
    OSVGPU_PRESENT_REJECT_PATCH_LIST,
    OSVGPU_PRESENT_REJECT_SETUP,
    OSVGPU_PRESENT_REJECT_DIRTY_RECT,
    OSVGPU_PRESENT_REJECT_ENCODER,
};

/* Companion to the unchanged Present event, joined by its sequence.
 * Only an ordinary blit that returns STATUS_INVALID_PARAMETER emits it. */
typedef struct osvgpu_wddm_present_rejection {
    ULONG sequence, reason, status, src_kind, dst_kind, src_pitch, dst_pitch;
    LONG encoder_result;
    RECT dirty_rect;
} osvgpu_wddm_present_rejection;

C_ASSERT(sizeof(osvgpu_wddm_present_rejection) == 48);

static const GUID osvgpu_wddm_present_rejection_guid =
    {0xd4bb5f18, 0xec6d, 0x4c15, {0xab, 0x33, 0x56, 0x0b, 0x78, 0xe9, 0x46, 0x75}};

static ULONG osvgpu_wddm_present_kind(const osvgpu_wddm_allocation *allocation)
{
    /* The standard descriptor collapses GDI, shadow and staging into one
     * kind. Present cannot recover which GetStandardAllocation call made it. */
    return allocation->is_primary ? 3u : allocation->is_standard ? 2u : 1u;
}

/* Versioned Present route rejection event. Contains no operand pointers. */
typedef struct osvgpu_present_route_v1 {
    ULONGLONG begin_qpc, end_qpc;
    ULONG sequence, flags, status, pid, tid, guard_mask;
    USHORT version, bytes;
    ULONG path;
} osvgpu_present_route_v1;

C_ASSERT(sizeof(osvgpu_present_route_v1) == 48);
C_ASSERT(FIELD_OFFSET(osvgpu_present_route_v1, version) == 40);
C_ASSERT(FIELD_OFFSET(osvgpu_present_route_v1, path) == 44);

static const GUID osvgpu_present_route_guid =
    {0xb3bec531, 0x8a9d, 0x44d1, {0x8b, 0x2f, 0x5c, 0x70, 0xc9, 0x52, 0x03, 0x69}};

enum {
    OSVGPU_ROUTE_NO_DMA = 1,
    OSVGPU_ROUTE_NO_LIST = 2,
    OSVGPU_ROUTE_NO_PRIVATE = 4,
    OSVGPU_ROUTE_SHORT_PRIVATE = 8,
    OSVGPU_ROUTE_ENTRY_GUARD = 1,
    OSVGPU_ROUTE_FLIP_FLAGS = 2,
    OSVGPU_ROUTE_MMIO_FLIP = 3,
    OSVGPU_ROUTE_REDIRECTED_FLIP = 4
};

/* Present generates GPU 2D DMA. Execution and fence retirement happen on
 * the same ordered queue as Render; never copy pixels in this callback. */
/* An MMIO flip carries no DMA buffer: DxgkDdiSetVidPnSourceAddress performs
 * it. Present only validates the surface that call will scan. A no-op flip
 * names no source. */
static NTSTATUS osvgpu_wddm_present_mmio_flip(const DXGKARG_PRESENT *args)
{
    const osvgpu_wddm_allocation *source;

    if (args->pAllocationList == NULL || args->NumSrcAllocations == 0)
        return STATUS_SUCCESS;
    source = args->pAllocationList[DXGK_PRESENT_SOURCE_INDEX].hDeviceSpecificAllocation;
    if (source == NULL)
        return STATUS_SUCCESS;
    if (source->magic != OSVGPU_WDDM_ALLOCATION_MAGIC ||
        (source->desc.format != OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM &&
         !(source->is_primary && !source->desc.flags &&
           osvgpu_hdr_scanout_format(source->desc.format))) ||
        source->backing_system_address == NULL)
        return STATUS_INVALID_HANDLE;
    return STATUS_SUCCESS;
}

#if OSVGPU_INTERNAL_D3D12
/* For a composed flip DWM samples the submitted back buffer. The UMD already
 * resolved it on the application's queue. This packet orders the present
 * history token without changing the physical display's scanout address. */
static const ULONG osvgpu_redirected_dma[] = {0x20010000u, 0xc997, 0x20010040u, 0};
static inline BOOLEAN osvgpu_wddm_is_redirected_virtual_submit(const DXGKARG_SUBMITCOMMANDVIRTUAL *args)
{
    /* Only DxgkDdiPresent creates this record. The process channel emits its
     * normal ordered completion release with no application command fetch. */
    if (!args->DmaBufferUmdPrivateDataSize && args->pDmaBufferPrivateData &&
        args->DmaBufferPrivateDataSize >= sizeof(osvgpu_wddm_dma_private) &&
        (args->Flags.RedirectedPresent || args->Flags.Present || args->Flags.Flip)) {
        const osvgpu_wddm_dma_private *d = args->pDmaBufferPrivateData;
        return d->magic == OSVGPU_WDDM_DMA_PRIVATE_MAGIC && d->size == sizeof(*d) &&
            d->reserved == OSVGPU_WDDM_REDIRECTED_KIND && d->dma_bytes == 4 * sizeof(ULONG) &&
            d->dma_bytes == args->DmaBufferSize && !d->has_textures;
    }
    return FALSE;
}
static inline NTSTATUS osvgpu_wddm_redirected_present(DXGKARG_PRESENT *args)
{
    DXGK_PRESENTFLAGS allowed = {0};
    allowed.RedirectedFlip = allowed.Flip = allowed.FlipWithNoWait = 1;
    if ((args->Flags.Value & ~allowed.Value) || args->NumSrcAllocations != 1 ||
        args->NumDstAllocations || args->MultipassOffset || !args->pAllocationList)
        return STATUS_NOT_SUPPORTED;
    const osvgpu_wddm_allocation *a =
        args->pAllocationList[DXGK_PRESENT_SOURCE_INDEX].hDeviceSpecificAllocation;
    if (!a || a->magic != OSVGPU_WDDM_ALLOCATION_MAGIC || !a->is_standard ||
        a->desc.format != OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM)
        return STATUS_INVALID_HANDLE;
    if (!args->pDmaBuffer) return STATUS_SUCCESS;
    osvgpu_wddm_dma_private *d = args->pDmaBufferPrivateData;
    if (!d || args->DmaBufferPrivateDataSize < sizeof(*d)) return STATUS_INVALID_PARAMETER;
    if (args->DmaSize < sizeof(osvgpu_redirected_dma)) return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
    RtlZeroMemory(d, sizeof(*d));
    d->magic = OSVGPU_WDDM_DMA_PRIVATE_MAGIC;
    d->size = sizeof(*d);
    d->reserved = OSVGPU_WDDM_REDIRECTED_KIND;
    d->dma_bytes = sizeof(osvgpu_redirected_dma);
    RtlCopyMemory(args->pDmaBuffer, osvgpu_redirected_dma, sizeof(osvgpu_redirected_dma));
    args->pDmaBuffer = (PUCHAR)args->pDmaBuffer + sizeof(osvgpu_redirected_dma);
    args->pDmaBufferPrivateData = (PUCHAR)d + sizeof(*d);
    return STATUS_SUCCESS;
}
#endif

static BOOLEAN osvgpu_wddm_present_covers(const RECT *rect,
    const osvgpu_wddm_allocation *surface)
{
    return rect->left == 0 && rect->top == 0 &&
        (ULONG)rect->right == surface->desc.width &&
        (ULONG)rect->bottom == surface->desc.height;
}

/* For the framebuffer copy: which primary this packet draws on, and whether a
 * cached surface will hold the primary's whole picture once it has run. That
 * is a blit, in one pass, of all of a surface over all of a primary of the
 * same size, from the caller's own locked pages, which the processor caches. A
 * surface VidMm backs, as it does a primary, is not cached. */
static osvgpu_wddm_post_frame osvgpu_wddm_present_frame(
    const DXGKARG_PRESENT *args, osvgpu_wddm_allocation *source,
    osvgpu_wddm_allocation *destination)
{
    osvgpu_wddm_post_frame frame = {0};
    if (!destination->is_primary)
        return frame;
    frame.destination = destination;
    if (!args->Flags.ColorFill && source != destination &&
        args->MultipassOffset == 0 && args->SubRectCnt <= 1 &&
        !source->is_standard && !source->section_backed &&
        !source->owns_backing_pages &&
        source->desc.width == destination->desc.width &&
        source->desc.height == destination->desc.height &&
        osvgpu_wddm_present_covers(&args->SrcRect, source) &&
        osvgpu_wddm_present_covers(&args->DstRect, destination) &&
        (args->SubRectCnt == 0 ||
         osvgpu_wddm_present_covers(&args->pDstSubRects[0], destination)))
        frame.source = source;
    return frame;
}

static NTSTATUS APIENTRY osvgpu_wddm_present(
    HANDLE context_handle, INOUT_PDXGKARG_PRESENT args)
{
    osvgpu_wddm_context *context = context_handle;
    osvgpu_wddm_adapter *adapter;
    osvgpu_wddm_allocation *source = NULL, *destination = NULL;
    osvgpu_twod_surface src = {0}, dst = {0};
    osvgpu_wddm_dma_private *private_data;
    ULONG capacity, count, index, first, patch_count = 0;
    size_t used = 0, written = 0;
    NTSTATUS status = STATUS_INVALID_PARAMETER;
    DXGKCB_LOG_ETW_EVENT log_present = NULL;
    osvgpu_wddm_present_event event;
    DXGKCB_LOG_ETW_EVENT log_route = NULL;
    osvgpu_present_route_v1 route;
    ULONG reason = 0;
    LONG encoder_result = 0;
    const RECT *bad_rect = NULL;
    ULONG sequence = InterlockedIncrement(&osvgpu_wddm_present_call_count);
    if (context == NULL || context->magic != OSVGPU_WDDM_CONTEXT_MAGIC ||
        context->device == NULL || context->device->magic != OSVGPU_WDDM_DEVICE_MAGIC ||
        args == NULL) goto done;
    /* Context/device and the OS-owned top-level args have passed the same
     * guards as the original. Inspect only scalar fields/pointer presence.
     * In particular, no allocation-list element or DMA storage is read. */
    if (ReadAcquire(&osvgpu_wddm_informational_etw_enabled) &&
        (args->Flags.Flip || args->Flags.RedirectedFlip ||
         args->Flags.FlipWithMultiPlaneOverlay)) {
        osvgpu_wddm_adapter *route_adapter = context->device->adapter;
        if (route_adapter != NULL)
            log_route = route_adapter->dxgk.DxgkCbLogEtwEvent;
        if (log_route) {
            route = (osvgpu_present_route_v1){0};
            route.begin_qpc = KeQueryPerformanceCounter(NULL).QuadPart;
            route.sequence = sequence;
            route.flags = args->Flags.Value;
            route.version = 1;
            route.bytes = sizeof(route);
            route.pid = (ULONG)(ULONG_PTR)PsGetCurrentProcessId();
            route.tid = (ULONG)(ULONG_PTR)PsGetCurrentThreadId();
            if (args->pDmaBuffer == NULL) route.guard_mask |= OSVGPU_ROUTE_NO_DMA;
            if (args->pAllocationList == NULL) route.guard_mask |= OSVGPU_ROUTE_NO_LIST;
            if (args->pDmaBufferPrivateData == NULL) route.guard_mask |= OSVGPU_ROUTE_NO_PRIVATE;
            if (args->DmaBufferPrivateDataSize < sizeof(*private_data))
                route.guard_mask |= OSVGPU_ROUTE_SHORT_PRIVATE;
        }
    }
#if OSVGPU_INTERNAL_D3D12 && OSVGPU_INTERNAL_GPUMMU
    if (context->virtual_process && args->Flags.RedirectedFlip) {
        status = osvgpu_wddm_redirected_present(args);
        if (log_route) route.path = OSVGPU_ROUTE_REDIRECTED_FLIP;
        goto done;
    }
#endif
    if (args->pDmaBuffer == NULL && args->Flags.Flip && !args->Flags.Blt &&
        !args->Flags.ColorFill && !args->Flags.FlipStereo &&
        !args->Flags.FlipStereoTemporaryMono && !args->Flags.FlipStereoPreferRight &&
        !args->Flags.FlipWithMultiPlaneOverlay && !args->Flags.RedirectedFlip) {
        status = osvgpu_wddm_present_mmio_flip(args);
        if (log_route) route.path = OSVGPU_ROUTE_MMIO_FLIP;
        goto done;
    }
    if (args->pAllocationList == NULL || args->pDmaBuffer == NULL ||
        args->pDmaBufferPrivateData == NULL ||
        args->DmaBufferPrivateDataSize < sizeof(*private_data)) {
        if (log_route) route.path = OSVGPU_ROUTE_ENTRY_GUARD;
        goto done;
    }
    adapter = context->device->adapter;
    if (adapter == NULL) goto done;
    if (ReadAcquire(&osvgpu_wddm_informational_etw_enabled)) {
        log_present = adapter->dxgk.DxgkCbLogEtwEvent;
        if (log_present) {
            RtlZeroMemory(&event, sizeof(event));
            event.begin_qpc = KeQueryPerformanceCounter(NULL).QuadPart;
            event.first = args->MultipassOffset;
        }
    }
    osvgpu_wddm_record_qword(L"PresentSequenceTrace", sequence);
    osvgpu_wddm_record_qword(L"PresentFlagsTrace", args->Flags.Value);
    osvgpu_wddm_record_qword(L"PresentSourceCountTrace", args->NumSrcAllocations);
    osvgpu_wddm_record_qword(L"PresentDestinationCountTrace", args->NumDstAllocations);
    if (args->Flags.Flip || args->Flags.RedirectedFlip ||
        args->Flags.FlipWithMultiPlaneOverlay) {
        /* Preserve the rejected request even if DWM submits a blit afterward. */
        osvgpu_wddm_record_qword(L"PresentRejectedFlipFlagsTrace", args->Flags.Value);
        osvgpu_wddm_record_qword(L"PresentRejectedFlipSequenceTrace", sequence);
    }
    if ((!args->Flags.Blt && !args->Flags.ColorFill) || args->Flags.Flip ||
        args->Flags.Rotate || args->Flags.SrcColorKey || args->Flags.DstColorKey ||
        args->Flags.LinearToSrgb || args->Flags.FlipStereo ||
        args->Flags.FlipStereoTemporaryMono || args->Flags.FlipStereoPreferRight ||
        args->Flags.BltStereoUseRight || args->Flags.FlipWithMultiPlaneOverlay ||
        args->Flags.RedirectedFlip) {
        status = STATUS_NOT_SUPPORTED;
        if (log_route) route.path = OSVGPU_ROUTE_FLIP_FLAGS;
        goto done;
    }
    source = args->pAllocationList[DXGK_PRESENT_SOURCE_INDEX].hDeviceSpecificAllocation;
    destination = args->pAllocationList[DXGK_PRESENT_DESTINATION_INDEX].hDeviceSpecificAllocation;
    if (!osvgpu_wddm_copy_surface(destination, &dst) || dst.tiled) {
        status = STATUS_INVALID_HANDLE; goto done;
    }
    if (!args->Flags.ColorFill && (!osvgpu_wddm_present_source(source, &src) || src.tiled)) {
        status = STATUS_INVALID_HANDLE; goto done;
    }
    if ((args->Flags.ColorFill && source != NULL) ||
        !osvgpu_wddm_present_rect_valid(&args->DstRect, destination)) {
        reason = OSVGPU_PRESENT_REJECT_DEST_RECT;
        goto done;
    }
    if (!args->Flags.ColorFill &&
        !osvgpu_wddm_present_rect_valid(&args->SrcRect, source)) {
        status = STATUS_NOT_SUPPORTED; goto done;
    }
    /* A Blt whose rectangles differ in size, as a windowed application's back
     * buffer and client area may, is stretched by the 2D engine, point
     * sampled. */
    osvgpu_twod_stretch stretch = {0};
    BOOLEAN stretched = FALSE;
    if (!args->Flags.ColorFill) {
        stretch = (osvgpu_twod_stretch){
            args->SrcRect.left, args->SrcRect.top,
            args->SrcRect.right - args->SrcRect.left,
            args->SrcRect.bottom - args->SrcRect.top,
            args->DstRect.left, args->DstRect.top,
            args->DstRect.right - args->DstRect.left,
            args->DstRect.bottom - args->DstRect.top,
        };
        stretched = stretch.source_width != stretch.destination_width ||
            stretch.source_height != stretch.destination_height;
        if (stretched &&
            (!osvgpu_twod_stretch_valid(&stretch) || src.gpu_va == dst.gpu_va)) {
            status = STATUS_NOT_SUPPORTED; goto done;
        }
    }
    /* NV902D protects overlap inside one blit. A clipped in-place move
     * needs the original source for every rectangle, including later DMA
     * passes, so an earlier rectangle must never overwrite that source. */
    if (OSVGPU_INTERNAL_DESKTOP_DUPLICATION && !args->Flags.ColorFill &&
        src.gpu_va == dst.gpu_va && args->SubRectCnt > 1 &&
        (args->SrcRect.left != args->DstRect.left || args->SrcRect.top != args->DstRect.top) &&
        args->SrcRect.left < args->DstRect.right && args->DstRect.left < args->SrcRect.right &&
        args->SrcRect.top < args->DstRect.bottom && args->DstRect.top < args->SrcRect.bottom) {
        status = STATUS_NOT_SUPPORTED;
        goto done;
    }
    /* Opened and shared-primary allocations can have a fixed stride.
     * Reject an incompatible layout before DMA sizing or 2D setup can
     * mask the error. The encoded pitch must describe the actual pages. */
    if ((src.pitch | dst.pitch) & (OSVGPU_TWOD_PITCH_ALIGNMENT - 1u)) {
        reason = OSVGPU_PRESENT_REJECT_PITCH;
        goto done;
    }
    osvgpu_wddm_record_qword(L"PresentSourceGpuVaTrace", src.gpu_va);
    osvgpu_wddm_record_qword(L"PresentDestinationGpuVaTrace", dst.gpu_va);
    count = args->SubRectCnt != 0 ? args->SubRectCnt : 1;
    first = args->MultipassOffset;
    if (first >= count || (args->SubRectCnt != 0 && args->pDstSubRects == NULL)) {
        reason = OSVGPU_PRESENT_REJECT_DIRTY_LIST;
        goto done;
    }
    capacity = min(args->DmaSize, OSVGPU_GRAPHICS_SEMA_CPU_OFF) / sizeof(ULONG);
    const BOOLEAN fill = args->Flags.ColorFill;
    const ULONG patches_per_rect = fill ? 1u : 2u;
    const ULONG dwords_per_rect = fill ? OSVGPU_TWOD_FILL_DWORDS : OSVGPU_TWOD_COPY_DWORDS;
    D3DDDI_PATCHLOCATIONLIST *patches = args->pPatchLocationListOut;
    if (capacity < dwords_per_rect ||
        args->PatchLocationListOutSize < patches_per_rect) {
        status = STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER; goto done;
    }
    if (patches == NULL) {
        reason = OSVGPU_PRESENT_REJECT_PATCH_LIST;
        goto done;
    }
    status = osvgpu_wddm_setup_twod(adapter);
    osvgpu_wddm_record_qword(L"PresentTwodSetupStatusTrace", (ULONG)status);
    if (!NT_SUCCESS(status)) {
        reason = OSVGPU_PRESENT_REJECT_SETUP;
        goto done;
    }
    for (index = first; index < count; ++index) {
        const RECT *r = args->SubRectCnt != 0 ? &args->pDstSubRects[index] : &args->DstRect;
        ULONG sx = 0, sy = 0;
        if (capacity - used < dwords_per_rect ||
            args->PatchLocationListOutSize - patch_count < patches_per_rect) break;
        if (!osvgpu_wddm_present_rect_valid(r, destination) ||
            r->left < args->DstRect.left || r->top < args->DstRect.top ||
            r->right > args->DstRect.right || r->bottom > args->DstRect.bottom) {
            reason = OSVGPU_PRESENT_REJECT_DIRTY_RECT;
            bad_rect = r;
            status = STATUS_INVALID_PARAMETER;
            goto done;
        }
        if (!args->Flags.ColorFill) {
            sx = args->SrcRect.left + r->left - args->DstRect.left;
            sy = args->SrcRect.top + r->top - args->DstRect.top;
        }
        encoder_result = stretched ?
            osvgpu_encode_twod_stretch(&src, &dst, &stretch, r->left, r->top,
                r->right - r->left, r->bottom - r->top,
                (uint32_t *)args->pDmaBuffer + used, capacity - used, &written) :
            osvgpu_encode_twod_rect(args->Flags.ColorFill ? NULL : &src, &dst,
                sx, sy, r->left, r->top, r->right - r->left, r->bottom - r->top,
                args->Color, (uint32_t *)args->pDmaBuffer + used, capacity - used,
                &written);
        if (encoder_result != OSVGPU_OK) {
            reason = OSVGPU_PRESENT_REJECT_ENCODER;
            bad_rect = r;
            status = STATUS_INVALID_PARAMETER;
            goto done;
        }
        patches[patch_count++] = (D3DDDI_PATCHLOCATIONLIST){
            .AllocationIndex = DXGK_PRESENT_DESTINATION_INDEX,
            .SlotId = DXGK_PRESENT_DESTINATION_INDEX,
            .PatchOffset = (ULONG)((used + OSVGPU_TWOD_RECT_DST_ADDRESS_DWORD) * sizeof(ULONG))
        };
        if (!fill) {
            patches[patch_count++] = (D3DDDI_PATCHLOCATIONLIST){
                .AllocationIndex = DXGK_PRESENT_SOURCE_INDEX,
                .SlotId = DXGK_PRESENT_SOURCE_INDEX,
                .PatchOffset = (ULONG)((used + OSVGPU_TWOD_RECT_SRC_ADDRESS_DWORD) * sizeof(ULONG))
            };
        }
        if (log_present && event.emitted++ == 0)
            event.first_emitted_rect = *r;
        used += written;
    }
    private_data = args->pDmaBufferPrivateData;
    private_data->magic = OSVGPU_WDDM_DMA_PRIVATE_MAGIC;
    private_data->size = sizeof(*private_data);
    private_data->dma_buffer = args->pDmaBuffer;
    private_data->dma_bytes = (ULONG)(used * sizeof(ULONG));
    private_data->has_textures = 0;
    private_data->reserved = 1; /* trusted KMD-generated GPU Present stream */
    private_data->present = osvgpu_wddm_present_frame(args, source, destination);
    args->pDmaBuffer = (PUCHAR)args->pDmaBuffer + private_data->dma_bytes;
    args->pPatchLocationListOut = patches + patch_count;
    args->MultipassOffset = index;
    osvgpu_wddm_record_qword(L"PresentDmaBytesTrace", private_data->dma_bytes);
    osvgpu_wddm_record_qword(L"PresentNextRectTrace", index);
    status = index == count ? STATUS_SUCCESS : STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
done:
    osvgpu_wddm_record_qword(L"PresentStatusTrace", (ULONG)status);
    if (log_present) {
        event.end_qpc = KeQueryPerformanceCounter(NULL).QuadPart;
        event.sequence = sequence;
        event.flags = args->Flags.Value;
        event.status = (ULONG)status;
        event.src_count = args->NumSrcAllocations;
        event.dst_count = args->NumDstAllocations;
        event.subrect_count = args->SubRectCnt;
        event.src_rect = args->SrcRect;
        event.dst_rect = args->DstRect;
        event.src = osvgpu_wddm_present_describe(source);
        event.dst = osvgpu_wddm_present_describe(destination);
        log_present(&osvgpu_wddm_present_event_guid, 1, sizeof(event), &event);
        if (reason && status == STATUS_INVALID_PARAMETER && args->Flags.Blt &&
            !args->Flags.ColorFill) {
            osvgpu_wddm_present_rejection rejection = {
                .sequence = sequence, .reason = reason, .status = (ULONG)status,
                .src_kind = osvgpu_wddm_present_kind(source),
                .dst_kind = osvgpu_wddm_present_kind(destination),
                .src_pitch = event.src.pitch, .dst_pitch = event.dst.pitch,
                .encoder_result = encoder_result,
                .dirty_rect = bad_rect ? *bad_rect : (RECT){0},
            };
            log_present(&osvgpu_wddm_present_rejection_guid, 1, sizeof(rejection), &rejection);
        }
    }
    if (log_route && route.path) {
        route.end_qpc = KeQueryPerformanceCounter(NULL).QuadPart;
        route.status = (ULONG)status;
        log_route(&osvgpu_present_route_guid, 1, sizeof(route), &route);
    }
    return status;
}

/* Rewrite adjacent high/low GPU address dwords inside the submitted range. */
static NTSTATUS APIENTRY osvgpu_wddm_patch_dma_buffer(
    HANDLE adapter_handle, IN_CONST_PDXGKARG_PATCH args)
{
    osvgpu_wddm_adapter *adapter = (osvgpu_wddm_adapter *)adapter_handle;
    ULONG i;

    if (adapter == NULL || args == NULL)
        return STATUS_INVALID_PARAMETER;
#if OSVGPU_INTERNAL_SHARED_MAP_TRACE
    osvgpu_shared_trace_patch(adapter, args);
#endif
    osvgpu_wddm_dma_private *data = args->pDmaBufferPrivateData;
    const BOOLEAN d16 = (OSVGPU_INTERNAL_D16_UPLOAD || OSVGPU_INTERNAL_D16_READBACK) &&
        data && args->DmaBufferPrivateDataSize >= sizeof(*data) &&
        data->magic == OSVGPU_WDDM_DMA_PRIVATE_MAGIC && data->size == sizeof(*data) &&
        data->reserved == OSVGPU_WDDM_D16_KIND;
    if (d16)
        data->d16.patch_rejected = TRUE; /* until every check below passes */
#if OSVGPU_EXPERIMENTAL_CLEAR_REFERENCE
    const BOOLEAN clear_reference =
        data && args->DmaBufferPrivateDataSize >= sizeof(*data) &&
        data->magic == OSVGPU_WDDM_DMA_PRIVATE_MAGIC && data->size == sizeof(*data) &&
        data->reserved == OSVGPU_WDDM_CLEAR_REFERENCE_KIND;
    /* Invalidate a recognized record before any retry validation can return. */
    if (clear_reference)
        data->clear_reference.patch_confirmed = 0;
#endif
    if (args->PatchLocationListSubmissionStart > args->PatchLocationListSize ||
        args->PatchLocationListSubmissionLength >
            args->PatchLocationListSize -
                args->PatchLocationListSubmissionStart ||
        args->DmaBufferSubmissionStartOffset >
            args->DmaBufferSubmissionEndOffset ||
        args->DmaBufferSubmissionEndOffset > args->DmaBufferSize ||
        (args->DmaBufferSubmissionStartOffset !=
             args->DmaBufferSubmissionEndOffset && args->pDmaBuffer == NULL) ||
        (args->PatchLocationListSubmissionLength != 0 &&
             (args->pDmaBuffer == NULL || args->pPatchLocationList == NULL ||
              args->pAllocationList == NULL)))
        return STATUS_INVALID_PARAMETER;
    if (d16) {
        if (args->Flags.Paging || args->PatchLocationListSubmissionLength != 2 ||
            args->AllocationListSize != 2 || args->DmaBufferSubmissionStartOffset != 0 ||
            args->DmaBufferPrivateDataSubmissionStartOffset != 0 ||
            args->DmaBufferPrivateDataSubmissionEndOffset < sizeof(*data) ||
            args->DmaBufferPrivateDataSubmissionEndOffset > args->DmaBufferPrivateDataSize ||
            args->DmaBufferSubmissionEndOffset != sizeof(data->d16) ||
            args->pAllocationList[0].hDeviceSpecificAllocation != data->d16.source ||
            args->pAllocationList[1].hDeviceSpecificAllocation != data->d16.destination ||
            args->pAllocationList[0].WriteOperation || !args->pAllocationList[1].WriteOperation)
            return STATUS_INVALID_PARAMETER;
        const D3DDDI_PATCHLOCATIONLIST *patch = args->pPatchLocationList +
            args->PatchLocationListSubmissionStart;
        for (UINT i = 0; i < 2; ++i) {
            if (patch[i].AllocationIndex != i || patch[i].PatchOffset != i * sizeof(ULONG) ||
                patch[i].DriverId != OSVGPU_WDDM_D16_PATCH_ID || patch[i].AllocationOffset ||
                patch[i].SplitOffset || patch[i].SlotId)
                return STATUS_INVALID_PARAMETER;
        }
        data->d16.patch_rejected = FALSE;
        return STATUS_SUCCESS;
    }
#if OSVGPU_EXPERIMENTAL_CLEAR_REFERENCE
    if (clear_reference) {
        const UINT start = args->DmaBufferSubmissionStartOffset;
        const UINT private_end = args->DmaBufferPrivateDataSubmissionEndOffset;
        if (args->Flags.Paging || args->PatchLocationListSubmissionLength != 1 ||
            args->AllocationListSize != 1 || start % sizeof(ULONG) ||
            args->DmaBufferPrivateDataSubmissionStartOffset != 0 ||
            private_end < sizeof(*data) || private_end > args->DmaBufferPrivateDataSize ||
            args->DmaBufferSubmissionEndOffset - start != sizeof(data->clear_reference.dma))
            return STATUS_INVALID_PARAMETER;
        const ULONG offset = start + OSVGPU_NV9097_CLEAR_ADDRESS_DWORD * sizeof(ULONG);
        if (RtlCompareMemory((const UCHAR *)args->pDmaBuffer + start,
                             data->clear_reference.dma, sizeof(data->clear_reference.dma)) !=
                sizeof(data->clear_reference.dma))
            return STATUS_INVALID_PARAMETER;
        const D3DDDI_PATCHLOCATIONLIST *entry =
            &args->pPatchLocationList[args->PatchLocationListSubmissionStart];
        const DXGK_ALLOCATIONLIST *ref = args->pAllocationList;
        if (entry->AllocationIndex || entry->SlotId != DXGK_PRESENT_DESTINATION_INDEX ||
            entry->DriverId != OSVGPU_WDDM_CLEAR_PATCH_ID || entry->AllocationOffset ||
            entry->PatchOffset != offset || entry->SplitOffset || !ref->WriteOperation)
            return STATUS_INVALID_PARAMETER;
        KIRQL irql;
        KeAcquireSpinLock(&adapter->graphics_submit_lock, &irql);
        const osvgpu_wddm_allocation *a = osvgpu_wddm_clear_reference_lookup(adapter, data);
        const BOOLEAN valid = a && ref->hDeviceSpecificAllocation == a;
        KeReleaseSpinLock(&adapter->graphics_submit_lock, irql);
        /* VidMm placement has no bearing on this fixed host VA. Record that
         * this exact private record passed the real Patch callback. */
        if (valid)
            data->clear_reference.patch_confirmed = OSVGPU_WDDM_CLEAR_PATCH_CONFIRMED;
        return valid ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
    }
#endif
    for (i = 0; i < args->PatchLocationListSubmissionLength; ++i) {
        const D3DDDI_PATCHLOCATIONLIST *patch =
            &args->pPatchLocationList[
                args->PatchLocationListSubmissionStart + i];
        osvgpu_wddm_allocation *allocation;
        ULONG offset = patch->PatchOffset;
        ULONGLONG gpu_va;
        if (patch->AllocationIndex >= args->AllocationListSize ||
            offset % sizeof(ULONG) != 0 ||
            offset < args->DmaBufferSubmissionStartOffset ||
            offset > args->DmaBufferSubmissionEndOffset ||
            args->DmaBufferSubmissionEndOffset - offset < 2u * sizeof(ULONG) ||
            patch->AllocationOffset != 0 ||
            patch->SplitOffset != 0 || patch->DriverId != 0)
            return STATUS_INVALID_PARAMETER;
        allocation = (osvgpu_wddm_allocation *)
            args->pAllocationList[patch->AllocationIndex].hDeviceSpecificAllocation;
        if (allocation == NULL || allocation->magic !=
                OSVGPU_WDDM_ALLOCATION_MAGIC ||
            allocation->backing_mdl == NULL ||
            allocation->gpu_virtual_address == 0)
            return STATUS_INVALID_PARAMETER;
        gpu_va = allocation->gpu_virtual_address;
        ((volatile ULONG *)args->pDmaBuffer)[offset / sizeof(ULONG)] =
            (ULONG)(gpu_va >> 32);
        ((volatile ULONG *)args->pDmaBuffer)[offset / sizeof(ULONG) + 1u] =
            (ULONG)gpu_va;
    }
    return STATUS_SUCCESS;
}

/* One atomic word per phase. Kind 0 means no observation, 1 means Render,
 * and 2 means the KMD-generated Present stream. DMA size fits in 16 bits. */
C_ASSERT(OSVGPU_GRAPHICS_SEMA_CPU_OFF <= 0xffffu);
static LONG64 osvgpu_wddm_packet_breadcrumb(const osvgpu_wddm_submit_packet *packet)
{
    return (LONG64)(((ULONGLONG)packet->diagnostic_kind << 48) |
                    ((ULONGLONG)packet->dma_bytes << 32) | packet->fence_id);
}

/* Caller holds graphics_submit_lock. Only the queue head owns the mapped push
 * page. Queued DMA bytes live in nonpaged adapter storage. */
static ULONGLONG osvgpu_wddm_head_time(void)
{
    ULONGLONG qpc;
    return KeQueryInterruptTimePrecise(&qpc);
}

static VOID osvgpu_wddm_begin_graphics_head(osvgpu_wddm_adapter *adapter)
{
    InterlockedExchange(&adapter->graphics_submit_poll_count, 0);
    if (adapter->graphics_report_deadline == 0) {
        adapter->graphics_escalation_attempts = 0;
        adapter->graphics_escalation_delivered = FALSE;
    }
}

#if OSVGPU_SPIRV_RENDER_PASS_ENABLED
static NTSTATUS osvgpu_wddm_upload_resolve(osvgpu_wddm_adapter *adapter,
    const osvgpu_wddm_submit_packet *packet)
{
    const osvgpu_wddm_allocation *backing = adapter->resolve_backing;
    if (!backing || !NT_SUCCESS(adapter->resolve_backing_status) ||
        !backing->backing_system_address ||
        backing->desc.allocation_bytes != sizeof(struct osvgpu_rgba8_4x_resolve_storage))
        return STATUS_DEVICE_NOT_READY;
    osvgpu_write_rgba8_4x_resolve_storage(backing->backing_system_address,
        &packet->resolve_upload);
    KeMemoryBarrier();
    return STATUS_SUCCESS;
}

/* Only live allocations on this adapter can be pinned. Pool addresses and host
 * handles are both reused, so also match the allocation's serial number. */
static BOOLEAN osvgpu_wddm_pin_resolve_images(osvgpu_wddm_adapter *adapter,
    const osvgpu_wddm_resolve_dma *resolve, osvgpu_wddm_submit_packet *packet)
{
    osvgpu_wddm_allocation *images[2] = {NULL, NULL};
    for (LIST_ENTRY *entry = adapter->allocations.Flink;
         entry != &adapter->allocations; entry = entry->Flink) {
        osvgpu_wddm_allocation *image =
            CONTAINING_RECORD(entry, osvgpu_wddm_allocation, adapter_link);
        for (UINT i = 0; i < RTL_NUMBER_OF(images); ++i) {
            if (image == resolve->images[i] && !image->resolve_destroying &&
                image->memory_handle == resolve->image_handles[i] &&
                image->serial == resolve->image_serials[i])
                images[i] = image;
        }
        if (images[0] && images[1])
            break;
    }
    if (!images[0] || !images[1] || images[0] == images[1])
        return FALSE;
    for (UINT i = 0; i < RTL_NUMBER_OF(images); ++i) {
        ++images[i]->resolve_pins;
        packet->resolve_images[i] = images[i];
    }
    packet->resolve_upload = resolve->upload;
    return TRUE;
}
#endif

/* Caller holds graphics_submit_lock and has just posted the queue head. */
static VOID osvgpu_wddm_kick_graphics_completion(osvgpu_wddm_adapter *adapter)
{
    const ULONGLONG now = osvgpu_wddm_head_time();
    if (now - adapter->graphics_kick_last >= OSVGPU_KICK_IDLE_100NS)
        adapter->graphics_kick_burst_start = now;
    adapter->graphics_kick_last = now;
    if (now - adapter->graphics_kick_burst_start >= OSVGPU_KICK_BURST_100NS)
        return;
    /* The next processor, so that the wait runs beside the thread that
     * published and not in front of the rest of its work. */
    const ULONG processor = adapter->graphics_kick_processors > 1u ?
        (KeGetCurrentProcessorNumberEx(NULL) + 1u) % adapter->graphics_kick_processors : 0u;
    (void)KeInsertQueueDpc(&adapter->graphics_kick_dpc[processor], NULL, NULL);
}

#if OSVGPU_INTERNAL_GPUMMU
#include "osvgpu_wddm_virtual.inc"
#endif

static NTSTATUS osvgpu_wddm_start_graphics_packet(
    osvgpu_wddm_adapter *adapter, const osvgpu_wddm_submit_packet *packet)
{
    uint32_t fence_push[OSVGPU_HOST_SEMA_DWORDS];
    uint32_t dma_entry[2], fence_entry[2];
    ULONG gp_get, gp_put, dword_count;
    uint32_t next_put;
    uint64_t dma_gpu_va;
    NTSTATUS status = STATUS_SUCCESS;
    InterlockedExchange(&adapter->graphics_submit_active, 1);
    if (!adapter->graphics_completion_timer || adapter->graphics_userd_page == NULL ||
        adapter->graphics_gpfifo_page == NULL ||
        adapter->graphics_push_page == NULL ||
        adapter->graphics_work_token == 0 || adapter->bar0 == NULL) {
        status = STATUS_DEVICE_NOT_READY;
        goto submit_done;
    }
    const BOOLEAN compute = packet->diagnostic_kind == OSVGPU_WDDM_COMPUTE_KIND;
    const BOOLEAN d16 = packet->diagnostic_kind == OSVGPU_WDDM_D16_KIND;
    PUCHAR userd = adapter->graphics_userd_page;
    ULONG token = adapter->graphics_work_token;
#if OSVGPU_INTERNAL_GPUMMU
    if (packet->diagnostic_kind == OSVGPU_WDDM_VIRTUAL_KIND) {
        status = osvgpu_wddm_virtual_start(adapter, packet, &userd, &token,
                                           &next_put);
        if (!NT_SUCCESS(status))
            goto submit_done;
        goto publish;
    }
#endif
    if (d16) {
        osvgpu_wddm_d16_batch batch;
        RtlCopyMemory(&batch, packet->dma, sizeof(batch));
        userd = adapter->ce_userd_page;
        token = adapter->ce_work_token;
        if (!userd || !token || adapter->ce_stage != 10 ||
            !adapter->ce_push_page || !adapter->ce_gpfifo_page || adapter->rpc_poisoned) {
            status = STATUS_DEVICE_NOT_READY;
            goto submit_done;
        }
        /* Submit already reserved COPY0 against the legacy copy escape. */
        gp_get = *(volatile ULONG *)(userd + OSVGPU_USERD_GPGET_OFF);
        gp_put = *(volatile ULONG *)(userd + OSVGPU_USERD_GPPUT_OFF);
        if (gp_get != gp_put || osvgpu_gpfifo_ring_reserve(gp_put, gp_get,
                OSVGPU_CHANNEL_ENTRIES, 1, &next_put) != OSVGPU_OK) {
            status = STATUS_DEVICE_BUSY;
            goto submit_done;
        }
        PUCHAR push = adapter->ce_push_page;
        *(volatile ULONG *)(push + OSVGPU_WDDM_D16_SEMA_OFF) = 0;
        RtlCopyMemory(push + OSVGPU_WDDM_D16_PUSH_OFF, batch.push, sizeof(batch.push));
        RtlCopyMemory((PUCHAR)adapter->ce_gpfifo_page + gp_put * sizeof(ULONGLONG),
            batch.entry, sizeof(batch.entry));
        adapter->d16_active_source = batch.source;
        adapter->d16_active_destination = batch.destination;
        InterlockedExchange64(&adapter->graphics_last_submit_gpu_va,
            OSVGPU_CE_PUSH_GPU_OFFSET + OSVGPU_WDDM_D16_PUSH_OFF);
        InterlockedExchange(&adapter->graphics_last_submit_dwords, OSVGPU_CE_D16_BATCH_DWORDS);
        goto publish;
    }
    if (compute) {
        osvgpu_wddm_compute_channel *state = packet->compute_channel;
        struct osvgpu_wddm_compute_launch launch;
        RtlCopyMemory(&launch, packet->dma, sizeof(launch));
        if (!state || state->stage != 9 || !state->push_page ||
            !state->gpfifo_page || !state->userd_page ||
            !state->work_token) {
            status = STATUS_DEVICE_NOT_READY;
            goto submit_done;
        }
        dword_count = (ULONG)launch.push_dwords;
        if (osvgpu_encode_gpfifo_entry(state->push_gpu_va,
                dword_count, dma_entry) != OSVGPU_OK) {
            status = STATUS_INVALID_PARAMETER;
            goto submit_done;
        }
        userd = state->userd_page;
        token = state->work_token;
        gp_get = *(volatile ULONG *)(userd + OSVGPU_USERD_GPGET_OFF);
        gp_put = *(volatile ULONG *)(userd + OSVGPU_USERD_GPPUT_OFF);
        if (osvgpu_gpfifo_ring_reserve(gp_put, gp_get,
                OSVGPU_CHANNEL_ENTRIES, 1, &next_put) != OSVGPU_OK) {
            status = STATUS_DEVICE_BUSY;
            goto submit_done;
        }
        PUCHAR push = state->push_page;
        RtlCopyMemory(push, launch.push, dword_count * sizeof(ULONG));
        RtlCopyMemory(push + OSVGPU_COMPUTE_CONTROL_OFFSET,
                      &launch.control, sizeof(launch.control));
        if (packet->dma_bytes == sizeof(osvgpu_wddm_compute_general_dma)) {
            ULONG code_bytes;
            RtlCopyMemory(&code_bytes, packet->dma +
                FIELD_OFFSET(osvgpu_wddm_compute_general_dma, code_bytes), sizeof(code_bytes));
            if (!state->vas_handle || !code_bytes || (code_bytes & 15u) ||
                code_bytes > OSVGPU_COMPUTE_GENERAL_MAX_CODE_BYTES) {
                status = STATUS_INVALID_PARAMETER;
                goto submit_done;
            }
            RtlZeroMemory(push + OSVGPU_COMPUTE_PROGRAM_OFFSET, PAGE_SIZE - OSVGPU_COMPUTE_PROGRAM_OFFSET);
            RtlCopyMemory(push + OSVGPU_COMPUTE_PROGRAM_OFFSET, packet->dma +
                FIELD_OFFSET(osvgpu_wddm_compute_general_dma, code), code_bytes);
            ULONG image_count;
            RtlCopyMemory(&image_count, packet->dma +
                FIELD_OFFSET(osvgpu_wddm_compute_general_dma, image_count), sizeof(image_count));
            if (image_count) {
                if (image_count > OSVGPU_SPIRV_COMPUTE_STORAGE_SLOTS) {
                    status = STATUS_INVALID_PARAMETER;
                    goto submit_done;
                }
                RtlCopyMemory(push + OSVGPU_COMPUTE_IMAGE_POOL_OFFSET, packet->dma +
                    FIELD_OFFSET(osvgpu_wddm_compute_general_dma, image_tic),
                    (image_count + 1) * sizeof(uint32_t) * 8);
            }
        } else if (launch.tiled_image == 3)
            RtlCopyMemory(push + OSVGPU_COMPUTE_PROGRAM_OFFSET,
                osvgpu_compute_subgroup_basic_image, sizeof(osvgpu_compute_subgroup_basic_image));
        else if (launch.tiled_image == 2)
            RtlCopyMemory(push + OSVGPU_COMPUTE_PROGRAM_OFFSET,
                osvgpu_compute_subgroup_image, sizeof(osvgpu_compute_subgroup_image));
        else if (launch.tiled_image)
            RtlCopyMemory(push + OSVGPU_COMPUTE_PROGRAM_OFFSET,
                osvgpu_compute_tiled_grid_image, sizeof(osvgpu_compute_tiled_grid_image));
        else if (launch.grid_image)
            RtlCopyMemory(push + OSVGPU_COMPUTE_PROGRAM_OFFSET, osvgpu_compute_grid_fixture,
                sizeof(osvgpu_compute_grid_fixture));
        else
            osvgpu_wddm_emit_static_store(push + OSVGPU_COMPUTE_PROGRAM_OFFSET,
                launch.store_value, launch.storage_offset);
        RtlCopyMemory((PUCHAR)state->gpfifo_page +
                      gp_put * sizeof(ULONGLONG), dma_entry, sizeof(dma_entry));
        InterlockedExchange64(&adapter->graphics_last_submit_gpu_va,
                              (LONG64)state->push_gpu_va);
        InterlockedExchange(&adapter->graphics_last_submit_dwords, (LONG)dword_count);
        goto publish;
    }
    dword_count = packet->dma_bytes / sizeof(ULONG);
    dma_gpu_va = adapter->graphics_push_gpu_va;
    if (dma_gpu_va < adapter->graphics_push_gpu_va ||
        osvgpu_encode_gpfifo_entry(dma_gpu_va, dword_count, dma_entry) !=
            OSVGPU_OK) {
        status = STATUS_INVALID_PARAMETER;
        goto submit_done;
    }
    InterlockedExchange64(&adapter->graphics_last_submit_gpu_va,
                          (LONG64)dma_gpu_va);
    InterlockedExchange(&adapter->graphics_last_submit_dwords,
                        (LONG)dword_count);

    if (osvgpu_encode_graphics_fence(fence_push, fence_entry) != OSVGPU_OK) {
        status = STATUS_DEVICE_PROTOCOL_ERROR;
        goto submit_done;
    }
    {
        uint64_t fence_gpu_va = adapter->graphics_push_gpu_va +
            OSVGPU_GRAPHICS_SEMA_CPU_OFF + 0x20u;
        if (fence_gpu_va < adapter->graphics_push_gpu_va ||
            (fence_gpu_va >> 32) > 0xffu) {
            status = STATUS_DEVICE_PROTOCOL_ERROR;
            goto submit_done;
        }
        fence_push[1] = (ULONG)(fence_gpu_va >> 32);
        fence_push[2] = (ULONG)fence_gpu_va;
        if (osvgpu_encode_gpfifo_entry(fence_gpu_va,
                OSVGPU_HOST_SEMA_DWORDS, fence_entry) != OSVGPU_OK) {
            status = STATUS_DEVICE_PROTOCOL_ERROR;
            goto submit_done;
        }
    }
    gp_get = *(volatile ULONG *)((PUCHAR)adapter->graphics_userd_page +
                                  OSVGPU_USERD_GPGET_OFF);
    gp_put = *(volatile ULONG *)((PUCHAR)adapter->graphics_userd_page +
                                  OSVGPU_USERD_GPPUT_OFF);
    if (osvgpu_gpfifo_ring_reserve(gp_put, gp_get,
            OSVGPU_CHANNEL_ENTRIES, 2, &next_put) != OSVGPU_OK) {
        status = STATUS_DEVICE_BUSY;
        goto submit_done;
    }

    *(volatile ULONG *)((PUCHAR)adapter->graphics_push_page +
        OSVGPU_GRAPHICS_SEMA_CPU_OFF + 0x20u) = 0;
    if (packet->has_textures) {
        status = osvgpu_wddm_upload_texture_pool(adapter, &packet->textures,
            sizeof(packet->textures));
        if (!NT_SUCCESS(status))
            goto submit_done;
    }
#if OSVGPU_SPIRV_RENDER_PASS_ENABLED
    if (packet->diagnostic_kind == OSVGPU_WDDM_RESOLVE_KIND) {
        status = osvgpu_wddm_upload_resolve(adapter, packet);
        if (!NT_SUCCESS(status))
            goto submit_done;
    }
#endif
    RtlCopyMemory(adapter->graphics_push_page, packet->dma, packet->dma_bytes);
    RtlCopyMemory((PUCHAR)adapter->graphics_push_page +
        OSVGPU_GRAPHICS_SEMA_CPU_OFF + 0x20u, fence_push,
        sizeof(fence_push));
    RtlCopyMemory((PUCHAR)adapter->graphics_gpfifo_page +
        ((SIZE_T)gp_put * sizeof(ULONGLONG)), dma_entry, sizeof(dma_entry));
    RtlCopyMemory((PUCHAR)adapter->graphics_gpfifo_page +
        ((SIZE_T)((gp_put + 1u) % OSVGPU_CHANNEL_ENTRIES) *
            sizeof(ULONGLONG)), fence_entry, sizeof(fence_entry));
publish:
    /* All fallible preparation is done. Record the attempt before either
     * GPPUT or the doorbell can expose it to the host. */
    adapter->graphics_publication = (osvgpu_wddm_publication){
        .attempt = ++adapter->graphics_completion_generation,
        .state = OSVGPU_PUBLICATION_UNCERTAIN,
        .fence = packet->fence_id,
        .expected_gpget = next_put,
    };
    KeMemoryBarrier();
    *(volatile ULONG *)(userd + OSVGPU_USERD_GPPUT_OFF) = next_put;
    KeMemoryBarrier();
    WRITE_REGISTER_ULONG((PULONG)((PUCHAR)adapter->bar0 + OSVGPU_USERMODE_DOORBELL),
        token);
    /* Last doorbell write recorded by software. A dump taken between the
     * MMIO write and this record can still show the preceding packet. The
     * pending fence, active flag and acceptance record are sampled separately. */
    InterlockedExchange64(&adapter->graphics_last_published_packet,
                          osvgpu_wddm_packet_breadcrumb(packet));
    InterlockedExchange64(&adapter->graphics_pending_fence_id,
                          packet->fence_id);
    InterlockedExchange(&adapter->graphics_submit_expected_gpget,
                        (LONG)next_put);
    adapter->graphics_publication.state = OSVGPU_PUBLICATION_POSTED;
    const BOOLEAN reuse_idle_arm =
        adapter->graphics_completion_state == OSVGPU_COMPLETION_PREEMPT_ARMED;
    adapter->graphics_completion_state = OSVGPU_COMPLETION_POLLING;
    InterlockedExchange(&adapter->graphics_submit_poll_count, 0);
    /* SubmitCommand may run at DISPATCH_LEVEL. Poll completion from a timer
     * callback instead of waiting here. Keep the single-flight gate set
     * until both the host semaphore and GPGET are visible. */
    if (!reuse_idle_arm && !adapter->graphics_timer_running)
        (void)ExSetTimer(adapter->graphics_completion_timer, -10000, 0, NULL);
    osvgpu_wddm_kick_graphics_completion(adapter);
    /* SubmitCommand can run above PASSIVE_LEVEL. Start the independent
     * observer now so it captures the first completion polls, even if the
     * GPU never consumes the submitted packet. */
    osvgpu_wddm_queue_graphics_snapshot(adapter);
    InterlockedExchange(&adapter->graphics_last_submit_status, status);
    return status;

submit_done:
    InterlockedExchange(&adapter->graphics_last_submit_status, status);
    InterlockedExchange(&adapter->graphics_submit_active, 0);
    return status;
}

static NTSTATUS osvgpu_wddm_submit_rejected(osvgpu_wddm_adapter *adapter,
    const DXGKARG_SUBMITCOMMAND *args, LONG stage)
{
    if (adapter != NULL &&
        InterlockedCompareExchange(&adapter->submit_first_reject_stage, stage, 0) == 0) {
        if (args != NULL) {
            adapter->submit_reject_flags = args->Flags.Value;
            adapter->submit_reject_start = args->DmaBufferSubmissionStartOffset;
            adapter->submit_reject_end = args->DmaBufferSubmissionEndOffset;
            adapter->submit_reject_private_size = args->DmaBufferPrivateDataSize;
        }
        KeMemoryBarrier();
        osvgpu_wddm_queue_graphics_snapshot(adapter);
    }
    return STATUS_INVALID_PARAMETER;
}

static NTSTATUS APIENTRY osvgpu_wddm_submit_command(
    HANDLE adapter_handle, IN_CONST_PDXGKARG_SUBMITCOMMAND args)
{
    osvgpu_wddm_adapter *adapter = (osvgpu_wddm_adapter *)adapter_handle;
    osvgpu_wddm_context *context;
    osvgpu_wddm_dma_private *dma_private;
    osvgpu_wddm_submit_packet *packet;
    KIRQL old_irql;
    NTSTATUS status = STATUS_SUCCESS;
    if (adapter == NULL || args == NULL || args->hContext == NULL) {
        osvgpu_wddm_record_qword(L"WddmSubmitRejectStageTrace", 1u);
        return osvgpu_wddm_submit_rejected(adapter, args, 1);
    }
    InterlockedIncrement(&adapter->graphics_submit_count);
#if OSVGPU_INTERNAL_SHARED_MAP_TRACE
    InterlockedIncrement(&adapter->shared_trace.submit_calls);
#endif
    context = (osvgpu_wddm_context *)args->hContext;
    if (context->magic != OSVGPU_WDDM_CONTEXT_MAGIC ||
        context->device == NULL ||
        context->device->magic != OSVGPU_WDDM_DEVICE_MAGIC ||
        context->device->adapter != adapter || args->NodeOrdinal != 0 ||
        args->EngineOrdinal != 0 || args->Flags.Paging ||
        args->DmaBufferSubmissionEndOffset <=
            args->DmaBufferSubmissionStartOffset ||
        args->DmaBufferSubmissionStartOffset % sizeof(ULONG) != 0 ||
        args->DmaBufferSubmissionEndOffset % sizeof(ULONG) != 0 ||
        args->DmaBufferSubmissionEndOffset > args->DmaBufferSize ||
        args->pDmaBufferPrivateData == NULL ||
        args->DmaBufferPrivateDataSize < sizeof(*dma_private)) {
        osvgpu_wddm_record_qword(L"WddmSubmitRejectStageTrace", 2u);
        return osvgpu_wddm_submit_rejected(adapter, args, 2);
    }
    osvgpu_wddm_seal_compute_binding(context->device);
    /* Serialize with Stop before inspecting private DMA or adapter backing.
     * Keep the lock through acceptance and any immediate GPPUT publication. */
    KeAcquireSpinLock(&adapter->graphics_submit_lock, &old_irql);
    if (!adapter->graphics_accepting_submissions) {
        KeReleaseSpinLock(&adapter->graphics_submit_lock, old_irql);
        return STATUS_DEVICE_NOT_READY;
    }
    dma_private = (osvgpu_wddm_dma_private *)args->pDmaBufferPrivateData;
    const BOOLEAN general = OSVGPU_INTERNAL_PROCESS_COMPUTE && OSVGPU_INTERNAL_SPIRV_COMPUTE &&
        dma_private->reserved == OSVGPU_WDDM_COMPUTE_GENERAL_KIND &&
        osvgpu_wddm_bound_compute_process(context->device) != NULL;
    const BOOLEAN compute = general || (OSVGPU_INTERNAL_SPIRV_COMPUTE &&
        dma_private->reserved == OSVGPU_WDDM_COMPUTE_KIND);
    const BOOLEAN buffer_copy = OSVGPU_INTERNAL_VULKAN_BUFFER_COPY &&
        dma_private->reserved == OSVGPU_WDDM_BUFFER_COPY_KIND;
#if OSVGPU_SPIRV_RENDER_PASS_ENABLED
    const BOOLEAN resolve = dma_private->reserved == OSVGPU_WDDM_RESOLVE_KIND;
#else
    const BOOLEAN resolve = FALSE;
#endif
    const BOOLEAN d16 = (OSVGPU_INTERNAL_D16_UPLOAD || OSVGPU_INTERNAL_D16_READBACK) &&
        dma_private->reserved == OSVGPU_WDDM_D16_KIND;
    const BOOLEAN redirected = OSVGPU_INTERNAL_D3D12 &&
        dma_private->reserved == OSVGPU_WDDM_REDIRECTED_KIND &&
        (args->Flags.Present || args->Flags.RedirectedPresent || args->Flags.Flip) &&
        args->DmaBufferSubmissionStartOffset == 0 &&
        args->DmaBufferPrivateDataSubmissionStartOffset == 0 &&
        args->DmaBufferPrivateDataSubmissionEndOffset >= sizeof(*dma_private) &&
        args->DmaBufferPrivateDataSubmissionEndOffset <= args->DmaBufferPrivateDataSize &&
        dma_private->dma_bytes == 4 * sizeof(ULONG) && !dma_private->has_textures;
    if (dma_private->magic != OSVGPU_WDDM_DMA_PRIVATE_MAGIC ||
        dma_private->size != sizeof(*dma_private) ||
        (!redirected && (args->Flags.Flip || args->Flags.FlipWithNoWait)) ||
#if OSVGPU_EXPERIMENTAL_CLEAR_REFERENCE
        (!redirected && !compute && !buffer_copy && !resolve && !d16 && dma_private->reserved > OSVGPU_WDDM_CLEAR_REFERENCE_KIND) ||
#else
        (!redirected && !compute && !buffer_copy && !resolve && !d16 && dma_private->reserved > 1) ||
#endif
        dma_private->has_textures > 1 ||
        (dma_private->has_textures && (dma_private->reserved || !adapter->texture_backing ||
         !NT_SUCCESS(adapter->texture_backing_status))) ||
        (!redirected && (args->Flags.Present || args->Flags.RedirectedPresent) && dma_private->reserved != 1) ||
        args->DmaBufferSubmissionEndOffset - args->DmaBufferSubmissionStartOffset !=
            dma_private->dma_bytes ||
        dma_private->dma_bytes == 0 ||
        dma_private->dma_bytes > OSVGPU_GRAPHICS_SEMA_CPU_OFF ||
        dma_private->dma_bytes > args->DmaBufferSize) {
        KeReleaseSpinLock(&adapter->graphics_submit_lock, old_irql);
        osvgpu_wddm_record_qword(L"WddmSubmitRejectStageTrace", 3u);
        return osvgpu_wddm_submit_rejected(adapter, args, 3);
    }

    const void *dma = dma_private->dma_buffer;
#if OSVGPU_INTERNAL_D3D12
    if (redirected) dma = osvgpu_redirected_dma;
#endif
#if OSVGPU_SPIRV_RENDER_PASS_ENABLED
    if (resolve) {
        if (args->DmaBufferSubmissionStartOffset != 0 ||
            args->DmaBufferPrivateDataSubmissionStartOffset != 0 ||
            args->DmaBufferPrivateDataSubmissionEndOffset < sizeof(*dma_private) ||
            args->DmaBufferPrivateDataSubmissionEndOffset > args->DmaBufferPrivateDataSize ||
            dma_private->dma_bytes > sizeof(dma_private->resolve.push)) {
            KeReleaseSpinLock(&adapter->graphics_submit_lock, old_irql);
            return osvgpu_wddm_submit_rejected(adapter, args, 3);
        }
        dma = dma_private->resolve.push;
    } else
#endif
    if (compute || d16) {
        const size_t expected = d16 ? sizeof(dma_private->d16) :
            general ? sizeof(dma_private->general_compute) : sizeof(dma_private->compute);
        if (args->DmaBufferSubmissionStartOffset != 0 ||
            args->DmaBufferPrivateDataSubmissionStartOffset != 0 ||
            args->DmaBufferPrivateDataSubmissionEndOffset < sizeof(*dma_private) ||
            args->DmaBufferPrivateDataSubmissionEndOffset > args->DmaBufferPrivateDataSize ||
            dma_private->dma_bytes != expected || (d16 && dma_private->d16.patch_rejected)) {
            KeReleaseSpinLock(&adapter->graphics_submit_lock, old_irql);
            return osvgpu_wddm_submit_rejected(adapter, args, 3);
        }
        dma = d16 ? (const void *)&dma_private->d16 : general ?
            (const void *)&dma_private->general_compute : (const void *)&dma_private->compute;
    } else if (buffer_copy) {
        /* One or two rectangles. The size was already matched against the
         * submitted DMA range above; read it once for the range checks. */
        const UINT copy_bytes = dma_private->dma_bytes;
        const UINT copy_end = FIELD_OFFSET(osvgpu_wddm_dma_private, buffer_copy_dma) +
            copy_bytes;
        if ((copy_bytes != OSVGPU_TWOD_COPY_DWORDS * sizeof(ULONG) &&
             copy_bytes != sizeof(dma_private->buffer_copy_dma)) ||
            args->DmaBufferSubmissionStartOffset != 0 ||
            args->DmaBufferPrivateDataSubmissionStartOffset != 0 ||
            args->DmaBufferPrivateDataSubmissionEndOffset < copy_end ||
            args->DmaBufferPrivateDataSubmissionEndOffset > args->DmaBufferPrivateDataSize) {
            KeReleaseSpinLock(&adapter->graphics_submit_lock, old_irql);
            osvgpu_wddm_record_qword(L"SubmitBufferCopyRejectPrivateRangeTrace",
                ((ULONGLONG)args->DmaBufferPrivateDataSubmissionStartOffset << 32) |
                args->DmaBufferPrivateDataSubmissionEndOffset);
            osvgpu_wddm_record_qword(L"SubmitBufferCopyRejectDmaBytesTrace", dma_private->dma_bytes);
            return osvgpu_wddm_submit_rejected(adapter, args, 3);
        }
        dma = dma_private->buffer_copy_dma;
    } else
#if OSVGPU_EXPERIMENTAL_CLEAR_REFERENCE
    if (dma_private->reserved == OSVGPU_WDDM_CLEAR_REFERENCE_KIND) {
        if (args->DmaBufferPrivateDataSubmissionStartOffset != 0 ||
            args->DmaBufferPrivateDataSubmissionEndOffset < sizeof(*dma_private) ||
            args->DmaBufferPrivateDataSubmissionEndOffset > args->DmaBufferPrivateDataSize) {
            KeReleaseSpinLock(&adapter->graphics_submit_lock, old_irql);
            return osvgpu_wddm_submit_rejected(adapter, args, 3);
        }
        dma = dma_private->clear_reference.dma;
    } else
#endif
    if (!dma || args->DmaBufferSubmissionStartOffset != 0) {
        KeReleaseSpinLock(&adapter->graphics_submit_lock, old_irql);
        return osvgpu_wddm_submit_rejected(adapter, args, 3);
    }

#if OSVGPU_EXPERIMENTAL_CLEAR_REFERENCE
    if (dma_private->reserved == OSVGPU_WDDM_CLEAR_REFERENCE_KIND &&
        (dma_private->clear_reference.patch_confirmed !=
             OSVGPU_WDDM_CLEAR_PATCH_CONFIRMED ||
         !osvgpu_wddm_clear_reference_lookup(adapter, dma_private))) {
        KeReleaseSpinLock(&adapter->graphics_submit_lock, old_irql);
        return osvgpu_wddm_submit_rejected(adapter, args, 3);
    }
#endif
    if (adapter->graphics_queue_count == OSVGPU_WDDM_SUBMIT_QUEUE_SIZE) {
        KeReleaseSpinLock(&adapter->graphics_submit_lock, old_irql);
        osvgpu_wddm_record_qword(L"WddmSubmitRejectStageTrace", 4u);
        return STATUS_DEVICE_BUSY;
    }
    if (d16 && adapter->d16_queued == 0) {
        if (InterlockedCompareExchange(&adapter->ce_busy, 1, 0) != 0) {
            KeReleaseSpinLock(&adapter->graphics_submit_lock, old_irql);
            return STATUS_DEVICE_BUSY;
        }
        if (adapter->ce_stage != 10 || !adapter->ce_work_token || adapter->rpc_poisoned ||
            !adapter->ce_userd_page || !adapter->ce_push_page || !adapter->ce_gpfifo_page) {
            InterlockedExchange(&adapter->ce_busy, 0);
            KeReleaseSpinLock(&adapter->graphics_submit_lock, old_irql);
            return STATUS_DEVICE_NOT_READY;
        }
        PUCHAR userd = adapter->ce_userd_page;
        if (*(volatile ULONG *)(userd + OSVGPU_USERD_GPGET_OFF) !=
            *(volatile ULONG *)(userd + OSVGPU_USERD_GPPUT_OFF)) {
            InterlockedExchange(&adapter->ce_busy, 0);
            KeReleaseSpinLock(&adapter->graphics_submit_lock, old_irql);
            return STATUS_DEVICE_BUSY;
        }
    }
    if (d16)
        ++adapter->d16_queued;
    packet = &adapter->graphics_queue[(adapter->graphics_queue_head +
        adapter->graphics_queue_count) % OSVGPU_WDDM_SUBMIT_QUEUE_SIZE];
    packet->compute_channel = NULL;
#if OSVGPU_INTERNAL_GPUMMU
    packet->skipped_fence = 0;
#endif
    if (compute) {
        osvgpu_wddm_process *process = osvgpu_wddm_bound_compute_process(context->device);
        packet->compute_channel = process ? &process->compute : &adapter->shared_compute;
    }
    packet->deadline = osvgpu_wddm_head_time() + OSVGPU_HEAD_TIMEOUT_100NS;
    packet->fence_id = args->SubmissionFenceId;
    packet->dma_epoch = dma_private->dma_epoch;
    packet->dma_bytes = dma_private->dma_bytes;
    packet->has_textures = dma_private->has_textures;
    packet->diagnostic_kind = dma_private->reserved == 1 ? 2u : 1u;
    packet->frame = dma_private->reserved == 1 ?
        dma_private->present : (osvgpu_wddm_post_frame){0};
    if (compute)
        packet->diagnostic_kind = OSVGPU_WDDM_COMPUTE_KIND;
    if (d16)
        packet->diagnostic_kind = OSVGPU_WDDM_D16_KIND;
    if(packet->has_textures)RtlCopyMemory(&packet->textures,&dma_private->textures,sizeof(packet->textures));
#if OSVGPU_SPIRV_RENDER_PASS_ENABLED
    if (resolve) {
        if (!osvgpu_wddm_pin_resolve_images(adapter, &dma_private->resolve, packet)) {
            KeReleaseSpinLock(&adapter->graphics_submit_lock, old_irql);
            return osvgpu_wddm_submit_rejected(adapter, args, 3);
        }
        packet->diagnostic_kind = OSVGPU_WDDM_RESOLVE_KIND;
    }
#endif
    RtlCopyMemory(packet->dma, dma, packet->dma_bytes);
    ++adapter->graphics_queue_count;
    if (adapter->graphics_queue_count > adapter->graphics_queue_high_water)
        adapter->graphics_queue_high_water = adapter->graphics_queue_count;
    if (adapter->graphics_queue_count == 1) {
        osvgpu_wddm_begin_graphics_head(adapter);
        status = osvgpu_wddm_start_graphics_packet(adapter, packet);
        if (!NT_SUCCESS(status)) {
#if OSVGPU_SPIRV_RENDER_PASS_ENABLED
            osvgpu_wddm_release_resolve_images(packet);
#endif
            --adapter->graphics_queue_count;
            if (d16 && --adapter->d16_queued == 0)
                InterlockedExchange(&adapter->ce_busy, 0);
        }
    }
    if (NT_SUCCESS(status)) {
        adapter->graphics_last_submitted_fence = packet->fence_id;
        InterlockedExchange64(&adapter->graphics_last_accepted_packet,
                              osvgpu_wddm_packet_breadcrumb(packet));
    }
    KeReleaseSpinLock(&adapter->graphics_submit_lock, old_irql);
    if (!NT_SUCCESS(status))
        osvgpu_wddm_record_qword(L"WddmSubmitRejectStageTrace", 5u);
    return status;
}

typedef struct osvgpu_wddm_fault_report {
    osvgpu_wddm_adapter *adapter;
    UINT fence_id;
    NTSTATUS status;
    BOOLEAN engine_timeout;
} osvgpu_wddm_fault_report;

static BOOLEAN osvgpu_wddm_report_graphics_fault(PVOID context)
{
    const osvgpu_wddm_fault_report *fault = context;
    osvgpu_wddm_adapter *adapter = fault->adapter;
    DXGKARGCB_NOTIFY_INTERRUPT_DATA data = {0};
    if (fault->engine_timeout) {
        data.InterruptType = DXGK_INTERRUPT_GPU_ENGINE_TIMEOUT;
        data.GpuEngineTimeout.NodeOrdinal = 0;
        data.GpuEngineTimeout.EngineOrdinal = 0;
    } else {
        data.InterruptType = DXGK_INTERRUPT_DMA_FAULTED;
        data.DmaFaulted.FaultedFenceId = fault->fence_id;
        data.DmaFaulted.Status = fault->status;
        data.DmaFaulted.NodeOrdinal = 0;
        data.DmaFaulted.EngineOrdinal = 0;
    }
    adapter->dxgk.DxgkCbNotifyInterrupt(adapter->dxgk.DeviceHandle, &data);
    InterlockedExchange(&adapter->graphics_dpc_queue_status,
        adapter->dxgk.DxgkCbQueueDpc(adapter->dxgk.DeviceHandle));
    return TRUE;
}

typedef struct osvgpu_wddm_completion_markers {
    ULONG semaphore, gp_get, expected_gpget;
} osvgpu_wddm_completion_markers;

/* Caller holds graphics_submit_lock and has verified an active head and a
 * live timer. Stop detaches the timer under this lock before unmapping. */
static VOID osvgpu_wddm_release_d16_head(osvgpu_wddm_adapter *adapter, BOOLEAN discard_queue)
{
    if (adapter->d16_queued == 0)
        return;
    adapter->d16_active_source = NULL;
    adapter->d16_active_destination = NULL;
    adapter->d16_queued = discard_queue ? 0 : adapter->d16_queued - 1;
    if (adapter->d16_queued == 0)
        InterlockedExchange(&adapter->ce_busy, 0);
}

static BOOLEAN osvgpu_wddm_sample_graphics_completion(
    osvgpu_wddm_adapter *adapter, osvgpu_wddm_completion_markers *markers)
{
    const osvgpu_wddm_submit_packet *packet =
        &adapter->graphics_queue[adapter->graphics_queue_head];
    const osvgpu_wddm_compute_channel *state = packet->compute_channel;
    const BOOLEAN compute = state != NULL;
    const BOOLEAN d16 = packet->diagnostic_kind == OSVGPU_WDDM_D16_KIND;
    PUCHAR push = d16 ? adapter->ce_push_page :
        (compute ? state->push_page : adapter->graphics_push_page);
    PUCHAR userd = d16 ? adapter->ce_userd_page :
        (compute ? state->userd_page : adapter->graphics_userd_page);
    ULONG semaphore_offset = d16 ? OSVGPU_WDDM_D16_SEMA_OFF : compute ? OSVGPU_COMPUTE_CONTROL_OFFSET +
        FIELD_OFFSET(struct osvgpu_wddm_compute_control, completion) :
        OSVGPU_GRAPHICS_SEMA_CPU_OFF + 0x20u;
    ULONG expected_semaphore = d16 ? OSVGPU_WDDM_D16_RELEASE :
        (compute ? OSVGPU_COMPUTE_RELEASE_VALUE : OSVGPU_HOST_SEMA_C);
#if OSVGPU_INTERNAL_GPUMMU
    if (packet->diagnostic_kind == OSVGPU_WDDM_VIRTUAL_KIND) {
        /* On the process's channel, with the driver's host semaphore. */
        semaphore_offset = OSVGPU_WDDM_VIRTUAL_FENCE_VALUE_OFFSET;
        expected_semaphore = OSVGPU_HOST_SEMA_C;
    }
#endif
    KeMemoryBarrier();
    markers->semaphore = *(volatile ULONG *)(push + semaphore_offset);
    markers->gp_get = *(volatile ULONG *)(userd + OSVGPU_USERD_GPGET_OFF);
    KeMemoryBarrier();
    InterlockedExchange(&adapter->graphics_completion_last_semaphore,
                        (LONG)markers->semaphore);
    InterlockedExchange(&adapter->graphics_completion_last_gpget,
                        (LONG)markers->gp_get);
    markers->expected_gpget = (ULONG)InterlockedCompareExchange(
        &adapter->graphics_submit_expected_gpget, 0, 0);
    osvgpu_wddm_publication *publication = &adapter->graphics_publication;
    BOOLEAN complete = markers->semaphore == expected_semaphore &&
        markers->gp_get == markers->expected_gpget;
#if OSVGPU_INTERNAL_NVUMD_CONNECTIONS
    if (complete && packet->diagnostic_kind == OSVGPU_WDDM_VIRTUAL_KIND && packet->connections) {
        const osvgpu_wddm_nvumd_connections *block = packet->connections;
        for (ULONG k = 0; k < block->count; ++k) {
            const osvgpu_wddm_compute_channel *other = &block->extra[k];
            const PUCHAR push_bytes = other->push_page, userd_bytes = other->userd_page;
            if (*(volatile ULONG *)(push_bytes + OSVGPU_WDDM_VIRTUAL_FENCE_VALUE_OFFSET) != OSVGPU_HOST_SEMA_C ||
                *(volatile ULONG *)(userd_bytes + OSVGPU_USERD_GPGET_OFF) != block->expected_get[k]) {
                complete = FALSE;
                break;
            }
        }
        KeMemoryBarrier();
    }
#endif
    /* Keep matched evidence sticky for this attempt. A later sample must
     * not replace the pair that already proved retirement. */
    if (!publication->matched) {
        publication->sampled = TRUE;
        publication->semaphore = markers->semaphore;
        publication->gpget = markers->gp_get;
        publication->matched = complete;
    }
    if (!complete) {
#if OSVGPU_INTERNAL_VIRTUAL_FAULTS
        /* The host faulted the channel: the head is overdue now, and the
         * timer reports DMA_FAULTED for it (card #604). */
        if (packet->diagnostic_kind == OSVGPU_WDDM_VIRTUAL_KIND &&
            adapter->graphics_submit_active &&
            !adapter->gpuva_head_channel_error &&
            osvgpu_wddm_virtual_error_written(adapter)) {
            adapter->gpuva_head_channel_error = TRUE;
            adapter->gpuva_error_gpget = markers->gp_get;
#if OSVGPU_INTERNAL_NVUMD_SUBMIT
            osvgpu_wddm_busy_event_locked(adapter, OsBusyChannelError,
                packet->fence_id, markers->gp_get);
#endif
            adapter->graphics_queue[adapter->graphics_queue_head].deadline = 0;
        }
#endif
        return FALSE;
    }

    /* Publish marker proof for this head before releasing the submit lock.
     * A query that sampled earlier can report this fence during synchronization. */
    if (adapter->graphics_completion_state == OSVGPU_COMPLETION_POLLING)
        adapter->graphics_completion_state = OSVGPU_COMPLETION_MARKERS_MATCHED;
    InterlockedExchange64(&adapter->graphics_completed_fence_id,
        InterlockedCompareExchange64(&adapter->graphics_pending_fence_id, 0, 0));
    InterlockedExchange64(&adapter->graphics_last_completed_packet,
        InterlockedCompareExchange64(&adapter->graphics_last_published_packet, 0, 0));
    return TRUE;
}

static BOOLEAN osvgpu_wddm_graphics_report_overdue(osvgpu_wddm_adapter *adapter,
    ULONGLONG now, LONG64 reported)
{
    return adapter->graphics_report_deadline != 0 &&
        now >= adapter->graphics_report_deadline &&
        reported != adapter->graphics_report_fence &&
        reported != adapter->graphics_completed_fence_id;
}

static BOOLEAN osvgpu_wddm_graphics_head_overdue(osvgpu_wddm_adapter *adapter)
{
    const ULONGLONG now = osvgpu_wddm_head_time();
    const LONG64 reported = InterlockedCompareExchange64(
        &adapter->graphics_last_reported_fence_id, 0, 0);
    return (adapter->graphics_queue_count != 0 &&
            now >= adapter->graphics_queue[adapter->graphics_queue_head].deadline &&
            (!adapter->graphics_submit_active || !adapter->graphics_publication.matched ||
             reported != adapter->graphics_pending_fence_id)) ||
        osvgpu_wddm_graphics_report_overdue(adapter, now, reported);
}

/* Reconcile the watermark and the active head under graphics_submit_lock.
 * Only the timer retires packets, so no query can change the queue head. */
static VOID osvgpu_wddm_reconcile_graphics_completion(osvgpu_wddm_adapter *adapter,
    BOOLEAN retire_unreported)
{
    const LONG64 reported = InterlockedCompareExchange64(
        &adapter->graphics_last_reported_fence_id, 0, 0);
    if (adapter->graphics_report_deadline != 0 &&
        (reported == adapter->graphics_report_fence ||
         reported == adapter->graphics_completed_fence_id)) {
        adapter->graphics_report_deadline = 0;
        adapter->graphics_escalation_attempts = 0;
        adapter->graphics_escalation_delivered = FALSE;
    }
    if (!adapter->graphics_submit_active || !adapter->graphics_publication.matched)
        return;

    osvgpu_wddm_submit_packet *head =
        &adapter->graphics_queue[adapter->graphics_queue_head];
    if (reported != adapter->graphics_pending_fence_id) {
        if (!retire_unreported || osvgpu_wddm_head_time() < head->deadline)
            return;
        /* A cumulative report covers all older fences. Keep the oldest
         * unpaid deadline while the successor uses the now-idle push page. */
        if (adapter->graphics_report_deadline == 0)
            adapter->graphics_report_deadline = head->deadline;
        adapter->graphics_report_fence = adapter->graphics_pending_fence_id;
    }
#if OSVGPU_SPIRV_RENDER_PASS_ENABLED
    osvgpu_wddm_release_resolve_images(head);
#endif
    if (head->diagnostic_kind == OSVGPU_WDDM_D16_KIND)
        osvgpu_wddm_release_d16_head(adapter, FALSE);
    InterlockedIncrement(&adapter->graphics_completion_success_count);
    osvgpu_wddm_post_retired(&adapter->post, &head->frame); /* tells the copy */
#if OSVGPU_INTERNAL_GPUMMU
    if (head->skipped_fence != 0)
        osvgpu_wddm_virtual_complete_skipped(adapter, head->skipped_fence);
#if OSVGPU_INTERNAL_NVUMD_SUBMIT
    if (head->diagnostic_kind == OSVGPU_WDDM_VIRTUAL_KIND &&
        head->timing_ordinal - 1u < OSVGPU_PACKET_TIMING_RECORDS)
        adapter->packet_timings.records[head->timing_ordinal - 1u].retire_time =
            osvgpu_wddm_head_time();
#endif
#endif
    adapter->graphics_queue_head = (adapter->graphics_queue_head + 1u) %
        OSVGPU_WDDM_SUBMIT_QUEUE_SIZE;
    --adapter->graphics_queue_count;
    InterlockedExchange(&adapter->graphics_submit_active, 0);
    osvgpu_wddm_begin_graphics_head(adapter);
    if (adapter->graphics_queue_count != 0) {
        const osvgpu_wddm_submit_packet *next =
            &adapter->graphics_queue[adapter->graphics_queue_head];
        const NTSTATUS start = osvgpu_wddm_start_graphics_packet(adapter, next);
        if (!NT_SUCCESS(start)) {
#if OSVGPU_INTERNAL_GPUMMU
            if (next->diagnostic_kind == OSVGPU_WDDM_VIRTUAL_KIND)
                adapter->graphics_queue[adapter->graphics_queue_head].dma_epoch =
                    OSVGPU_WDDM_DMA_EPOCH_NEVER_STARTED;
#endif
            adapter->graphics_queued_fault_fence = (LONG)next->fence_id;
            adapter->graphics_queued_fault_status = start;
        }
    }
}

static VOID osvgpu_wddm_graphics_completion_timer(PEX_TIMER timer, PVOID context)
{
    osvgpu_wddm_adapter *adapter = context;
    osvgpu_wddm_completion_markers markers = {0};
    KIRQL old_irql;
    BOOLEAN retry = FALSE;
    BOOLEAN finish_preempt = FALSE;

    if (adapter == NULL)
        return;
    KeAcquireSpinLock(&adapter->graphics_submit_lock, &old_irql);
    if (adapter->graphics_completion_timer != timer ||
        adapter->graphics_timer_running ||
        adapter->graphics_completion_state == OSVGPU_COMPLETION_TERMINAL ||
        adapter->graphics_completion_state == OSVGPU_COMPLETION_RESETTING)
        goto unlock;
    if (adapter->graphics_completion_state == OSVGPU_COMPLETION_PREEMPT_ARMED) {
        adapter->graphics_completion_state = OSVGPU_COMPLETION_POLLING;
        finish_preempt = TRUE;
        goto unlock;
    }
    adapter->graphics_timer_running = TRUE;
    const ULONG polls = (ULONG)InterlockedIncrement(&adapter->graphics_submit_poll_count);
    const BOOLEAN matched = adapter->graphics_submit_active &&
        (osvgpu_wddm_sample_graphics_completion(adapter, &markers) ||
         adapter->graphics_publication.matched);
    if (matched || adapter->graphics_report_deadline != 0) {
        KeReleaseSpinLock(&adapter->graphics_submit_lock, old_irql);
        (void)osvgpu_wddm_notify_completed_fence(adapter, NULL);
        KeAcquireSpinLock(&adapter->graphics_submit_lock, &old_irql);
        if (adapter->graphics_completion_timer != timer ||
            adapter->graphics_completion_state == OSVGPU_COMPLETION_RESETTING)
            goto done;
        if (adapter->graphics_fence_queries || adapter->preempt_report_inflight)
            goto rearm;
        osvgpu_wddm_reconcile_graphics_completion(adapter, TRUE);
    }

    if (!osvgpu_wddm_graphics_head_overdue(adapter) ||
        adapter->graphics_fence_queries || adapter->preempt_report_inflight)
        goto rearm;
    if (adapter->graphics_escalation_delivered ||
        adapter->graphics_escalation_attempts >= OSVGPU_HEAD_ESCALATION_ATTEMPTS)
        goto terminal;

    const BOOLEAN report_debt = osvgpu_wddm_graphics_report_overdue(
        adapter, osvgpu_wddm_head_time(), InterlockedCompareExchange64(
            &adapter->graphics_last_reported_fence_id, 0, 0));
    const ULONG head_index = adapter->graphics_queue_head;
    /* Every overdue obligation comes through this fixed escalation budget.
     * Failed or unavailable interrupt synchronization cannot extend it. */
    if (adapter->graphics_escalation_attempts == 0) {
        const ULONG count = (ULONG)InterlockedIncrement(&adapter->graphics_completion_timeout_count);
#if OSVGPU_INTERNAL_GPUMMU && OSVGPU_INTERNAL_NVUMD_SUBMIT
        if (osvgpu_wddm_busy_head(adapter, NULL) != NULL)
            osvgpu_wddm_busy_event_locked(adapter, OsBusyOverdue,
                adapter->graphics_queue[head_index].fence_id, markers.gp_get);
#endif
        osvgpu_wddm_queue_graphics_timeout_snapshot(adapter, polls, markers.semaphore,
            markers.gp_get, markers.expected_gpget, count);
    }
    ++adapter->graphics_escalation_attempts;
    const BOOLEAN unpublished = !report_debt && !adapter->graphics_submit_active;
    osvgpu_wddm_fault_report fault = {
        .adapter = adapter,
        .fence_id = (UINT)adapter->graphics_queued_fault_fence,
        .status = adapter->graphics_queued_fault_status,
        .engine_timeout = !unpublished,
    };
#if OSVGPU_INTERNAL_VIRTUAL_FAULTS
    /* A virtual head the host faulted is reported as such, with its own fence;
     * one past the deadline stays an engine timeout. Either way the notifier
     * and GP_GET as they were are kept for the trace (card #604). */
    if (!report_debt && adapter->graphics_submit_active &&
        adapter->graphics_queue[head_index].diagnostic_kind ==
            OSVGPU_WDDM_VIRTUAL_KIND) {
        if (adapter->gpuva_head_channel_error) {
            fault.engine_timeout = FALSE;
            fault.fence_id = adapter->graphics_queue[head_index].fence_id;
            fault.status = STATUS_DEVICE_HARDWARE_ERROR;
            if (adapter->graphics_escalation_attempts == 1u)
                ++adapter->gpuva_virtual_faults;
        } else if (adapter->graphics_escalation_attempts == 1u) {
            ++adapter->gpuva_virtual_overdue;
            (void)osvgpu_wddm_virtual_error_written(adapter);
            adapter->gpuva_error_gpget = markers.gp_get;
        }
    }
#endif
    BOOLEAN reported = FALSE;
    NTSTATUS status = STATUS_NOT_SUPPORTED;
    KeReleaseSpinLock(&adapter->graphics_submit_lock, old_irql);
    if (adapter->dxgk.DxgkCbSynchronizeExecution != NULL &&
        adapter->dxgk.DxgkCbNotifyInterrupt != NULL &&
        adapter->dxgk.DxgkCbQueueDpc != NULL)
        status = adapter->dxgk.DxgkCbSynchronizeExecution(adapter->dxgk.DeviceHandle,
            osvgpu_wddm_report_graphics_fault, &fault, 0, &reported);
    KeAcquireSpinLock(&adapter->graphics_submit_lock, &old_irql);
    if (adapter->graphics_completion_timer != timer ||
        adapter->graphics_completion_state == OSVGPU_COMPLETION_RESETTING)
        goto done;
    osvgpu_wddm_reconcile_graphics_completion(adapter, FALSE);
    if ((report_debt ? adapter->graphics_report_deadline == 0 :
                       adapter->graphics_queue_head != head_index) ||
        !osvgpu_wddm_graphics_head_overdue(adapter))
        goto rearm;

    if (unpublished)
        adapter->graphics_queued_fault_notify =
            NT_SUCCESS(status) && !reported ? STATUS_UNSUCCESSFUL : status;
    adapter->graphics_escalation_delivered = reported;
    /* A query that already entered can still report outside the spin lock.
     * Reconcile again on the next tick once those callbacks have drained. */
    if (adapter->graphics_fence_queries || adapter->preempt_report_inflight ||
        (!reported && adapter->graphics_escalation_attempts < OSVGPU_HEAD_ESCALATION_ATTEMPTS))
        goto rearm;

terminal:
    adapter->graphics_accepting_submissions = FALSE;
    adapter->graphics_completion_state = OSVGPU_COMPLETION_TERMINAL;
    goto done;
rearm:
    retry = adapter->graphics_queue_count != 0 || adapter->graphics_report_deadline != 0;
    finish_preempt = !retry;
done:
    if (retry)
        (void)ExSetTimer(timer, adapter->graphics_escalation_attempts ? -1000000 : -10000, 0, NULL);
    adapter->graphics_timer_running = FALSE;
unlock:
    KeReleaseSpinLock(&adapter->graphics_submit_lock, old_irql);
    if (finish_preempt)
        (void)osvgpu_wddm_finish_preemption(adapter);
}

/* Waits for the packet just published and, once its markers are visible, runs
 * the timer callback's retirement path without waiting for a tick. It acts only
 * on an ordinary active head: preemption, reset, stop and fault handling stay
 * with the timer. Stop and Remove flush queued DPCs before freeing anything. */
static VOID osvgpu_wddm_completion_kick_dpc(PKDPC dpc, PVOID context,
    PVOID first, PVOID second)
{
    osvgpu_wddm_adapter *adapter = context;
    PEX_TIMER timer = NULL;
    KIRQL old_irql;

    UNREFERENCED_PARAMETER(dpc);
    UNREFERENCED_PARAMETER(first);
    UNREFERENCED_PARAMETER(second);
    if (adapter == NULL)
        return;
    KeAcquireSpinLock(&adapter->graphics_submit_lock, &old_irql);
    if (adapter->graphics_completion_timer != NULL &&
        adapter->graphics_submit_active && !adapter->graphics_timer_running &&
        !adapter->graphics_fence_queries &&
        (adapter->graphics_completion_state == OSVGPU_COMPLETION_POLLING ||
         adapter->graphics_completion_state == OSVGPU_COMPLETION_MARKERS_MATCHED)) {
        const ULONGLONG limit = osvgpu_wddm_head_time() + OSVGPU_KICK_SPIN_100NS;
        osvgpu_wddm_completion_markers markers;
        while (!osvgpu_wddm_sample_graphics_completion(adapter, &markers) &&
               !adapter->graphics_publication.matched &&
               osvgpu_wddm_head_time() < limit)
            KeStallExecutionProcessor(1);
        if (adapter->graphics_publication.matched)
            timer = adapter->graphics_completion_timer;
    }
    KeReleaseSpinLock(&adapter->graphics_submit_lock, old_irql);
    if (timer != NULL)
        osvgpu_wddm_graphics_completion_timer(timer, adapter);
}

#if !OSVGPU_INTERNAL_GPUMMU
static NTSTATUS APIENTRY osvgpu_wddm_submit_virtual_unavailable(
    HANDLE adapter_handle, IN_CONST_PDXGKARG_SUBMITCOMMANDVIRTUAL args)
{
    UNREFERENCED_PARAMETER(adapter_handle);
    if (args == NULL)
        return STATUS_INVALID_PARAMETER;
    return STATUS_NOT_SUPPORTED;
}
#endif

/* Bounded DMA buffers finish in order before a preemption fence is reported.
 * Never discard an executing stream or claim its completion without GPU proof. */
static NTSTATUS APIENTRY osvgpu_wddm_preempt_command(
    HANDLE adapter_handle, IN_CONST_PDXGKARG_PREEMPTCOMMAND args)
{
    osvgpu_wddm_adapter *adapter = adapter_handle;
    KIRQL old_irql;
    if (adapter == NULL || args == NULL || args->NodeOrdinal != 0 ||
        args->EngineOrdinal != 0 || args->Flags.Value != 0)
        return STATUS_INVALID_PARAMETER;
    KeAcquireSpinLock(&adapter->graphics_submit_lock, &old_irql);
    if (!adapter->graphics_accepting_submissions) {
        KeReleaseSpinLock(&adapter->graphics_submit_lock, old_irql);
        /* Stop closed this queue. An error return would bugcheck the scheduler. */
        return STATUS_SUCCESS;
    }
    adapter->preempt_pending = TRUE;
    adapter->preempt_fence_id = args->PreemptionFenceId;
    if (adapter->preempt_generation == ~(ULONGLONG)0) {
        InterlockedExchange(&adapter->preempt_capture.overflow, 1);
        InterlockedExchange(&adapter->preempt_capture.enabled, 0);
    } else {
        ++adapter->preempt_generation;
    }
    InterlockedIncrement(&adapter->preempt_requests);
    osvgpu_wddm_preempt_event(adapter, OSVGPU_PRE_ACCEPT,
        adapter->preempt_generation, args->PreemptionFenceId, 0, 0, 0);
    KeReleaseSpinLock(&adapter->graphics_submit_lock, old_irql);
    osvgpu_wddm_queue_graphics_snapshot(adapter);
    return osvgpu_wddm_finish_preemption(adapter);
}

/* Section-backed primaries must use VidMm's pages, not the placeholder
 * pages allocated during CreateAllocation. Take independent page locks before
 * replacing backing so uncertain host ownership cannot outlive those pages. */
static NTSTATUS osvgpu_wddm_bind_primary_pages(osvgpu_wddm_adapter *adapter,
    osvgpu_wddm_allocation *allocation, PMDL mdl, ULONG mdl_offset,
    SIZE_T count)
{
    PVOID mapped;
    PMDL pinned;
    PVOID pinned_address;
    NTSTATUS status;
    SIZE_T i;
    osvgpu_wddm_record_qword(L"PrimaryBindRequestedPagesTrace", count);
    osvgpu_wddm_record_qword(L"PrimaryBindMdlBytesTrace", mdl->ByteCount);
    osvgpu_wddm_record_qword(L"PrimaryBindMdlOffsetTrace", mdl_offset);
    if (count != allocation->page_count || mdl->ByteOffset != 0 ||
        (SIZE_T)mdl_offset * PAGE_SIZE > mdl->ByteCount ||
        allocation->desc.allocation_bytes >
            mdl->ByteCount - (SIZE_T)mdl_offset * PAGE_SIZE)
        return STATUS_INVALID_PARAMETER;
    if (allocation->backing_mdl != NULL && allocation->memory_registered &&
        !allocation->owns_backing_pages) {
        for (i = 0; i < count; ++i)
            if (MmGetMdlPfnArray(allocation->backing_mdl)[i] !=
                MmGetMdlPfnArray(mdl)[mdl_offset + i])
                break;
        if (i == count) {
            osvgpu_wddm_record_qword(L"PrimaryBindReusedTrace", 1);
            return STATUS_SUCCESS;
        }
    }
    mapped = MmGetSystemAddressForMdlSafe(mdl,
        NormalPagePriority | MdlMappingNoExecute);
    if (mapped == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    pinned = IoAllocateMdl((PUCHAR)mapped + (SIZE_T)mdl_offset * PAGE_SIZE,
        allocation->desc.allocation_bytes, FALSE, FALSE, NULL);
    if (pinned == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    __try {
        MmProbeAndLockPages(pinned, KernelMode, IoModifyAccess);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        IoFreeMdl(pinned);
        return GetExceptionCode();
    }
    pinned_address = MmGetSystemAddressForMdlSafe(pinned,
        NormalPagePriority | MdlMappingNoExecute);
    if (pinned_address == NULL) {
        MmUnlockPages(pinned);
        IoFreeMdl(pinned);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    osvgpu_wddm_drain_va_users(adapter, (ULONGLONG)InterlockedCompareExchange64(
        &allocation->last_dma_epoch, 0, 0));
    ExAcquireFastMutex(&adapter->escape_mutex);
    status = osvgpu_wddm_free_gpu_backing(adapter, allocation);
    if (NT_SUCCESS(status)) {
        ExAcquireFastMutex(&adapter->post.mutex); /* may be the primary */
        osvgpu_wddm_release_allocation_backing(allocation);
        allocation->backing_mdl = pinned;
        allocation->backing_system_address = pinned_address;
        ExReleaseFastMutex(&adapter->post.mutex);
        allocation->owns_backing_pages = FALSE;
        allocation->desc.user_address = 0;
        allocation->gpu_virtual_address = 0;
        pinned = NULL; /* allocation retains locks even on uncertain RPC failure */
        status = osvgpu_wddm_allocate_gpu_backing(adapter, allocation);
        allocation->desc.gpu_virtual_address = allocation->gpu_virtual_address;
    }
    osvgpu_wddm_escape_unlock(adapter);
    if (pinned != NULL) {
        MmUnlockPages(pinned);
        IoFreeMdl(pinned);
    }
    osvgpu_wddm_record_qword(L"PrimaryBindStatusTrace", (ULONG)status);
    osvgpu_wddm_record_qword(L"PrimaryBindPagesTrace", count);
    osvgpu_wddm_record_qword(L"PrimaryBindGpuVaTrace", allocation->gpu_virtual_address);
    if (allocation->backing_mdl != NULL)
        osvgpu_wddm_record_qword(L"PrimaryBindFirstPfnTrace",
            MmGetMdlPfnArray(allocation->backing_mdl)[0]);
    return status;
}

static NTSTATUS APIENTRY osvgpu_wddm_build_paging_buffer(
    HANDLE adapter_handle, IN_PDXGKARG_BUILDPAGINGBUFFER args)
{
    osvgpu_wddm_adapter *adapter = adapter_handle;

    if (adapter == NULL || args == NULL)
        return osvgpu_wddm_mode_result(4, STATUS_INVALID_PARAMETER);
    if (args->Operation == DXGK_OPERATION_MAP_APERTURE_SEGMENT) {
        SIZE_T first = args->MapApertureSegment.OffsetInPages;
        SIZE_T count = args->MapApertureSegment.NumberOfPages;
        PMDL mdl = args->MapApertureSegment.pMdl;
        SIZE_T mdl_pages;
        SIZE_T i;
        KIRQL old_irql;

        if (args->MapApertureSegment.SegmentId !=
                OSVGPU_APERTURE_SEGMENT_ID ||
            count == 0 || first > OSVGPU_APERTURE_PAGE_COUNT ||
            count > OSVGPU_APERTURE_PAGE_COUNT - first || mdl == NULL)
            return osvgpu_wddm_mode_result(4, STATUS_INVALID_PARAMETER);
        mdl_pages = ((SIZE_T)mdl->ByteOffset + mdl->ByteCount + PAGE_SIZE - 1) /
                    PAGE_SIZE;
        if ((SIZE_T)args->MapApertureSegment.MdlOffset > mdl_pages ||
            count > mdl_pages - args->MapApertureSegment.MdlOffset)
            return osvgpu_wddm_mode_result(4, STATUS_INVALID_PARAMETER);
        {
            osvgpu_wddm_allocation *allocation = args->MapApertureSegment.hAllocation;
            osvgpu_wddm_record_qword(L"ApertureMapAllocationTrace",
                (ULONGLONG)(ULONG_PTR)allocation);
            osvgpu_wddm_record_qword(L"ApertureMapMdlOffsetTrace",
                args->MapApertureSegment.MdlOffset);
            if (allocation != NULL && allocation->magic == OSVGPU_WDDM_ALLOCATION_MAGIC &&
                (allocation->is_standard || allocation->section_backed)) {
                NTSTATUS status = osvgpu_wddm_bind_primary_pages(adapter, allocation,
                    mdl, args->MapApertureSegment.MdlOffset, count);
                if (!NT_SUCCESS(status))
                    return osvgpu_wddm_mode_result(4, status);
#if OSVGPU_INTERNAL_SHARED_MAP_TRACE
                osvgpu_shared_trace_map(adapter, allocation);
#endif
            }
        }
        KeAcquireSpinLock(&adapter->aperture_lock, &old_irql);
        for (i = 0; i < count; ++i) {
            adapter->aperture_pfns[first + i] =
                MmGetMdlPfnArray(mdl)[args->MapApertureSegment.MdlOffset + i];
        }
        KeReleaseSpinLock(&adapter->aperture_lock, old_irql);
        osvgpu_wddm_record_qword(L"ApertureMapCallCountTrace",
            (ULONG)InterlockedIncrement(&adapter->aperture_map_calls));
        osvgpu_wddm_record_qword(L"ApertureMapPagesTrace", count);
        {   /* Trace only (card #607): the most aperture pages mapped at once. */
            const LONG mapped = InterlockedAdd(&adapter->aperture_mapped_pages, (LONG)count);
            if (mapped > InterlockedCompareExchange(&adapter->aperture_mapped_peak, 0, 0)) {
                InterlockedExchange(&adapter->aperture_mapped_peak, mapped);
                osvgpu_wddm_record_qword(L"ApertureMappedPagesPeakTrace", (ULONG)mapped);
            }
        }
        return osvgpu_wddm_mode_result(4, STATUS_SUCCESS);
    }
#if OSVGPU_INTERNAL_GPUMMU
    if (args->Operation == DXGK_OPERATION_UPDATE_PAGE_TABLE) {
        const NTSTATUS status = osvgpu_gpummu_update(&args->UpdatePageTable);
        /* Nothing executes at these addresses yet (virtual submission is card
         * #100), so a mapping the host refuses is recorded and VidMm's update
         * still succeeds. */
        if (NT_SUCCESS(status) && args->UpdatePageTable.PageTableLevel == 0)
            osvgpu_wddm_gpuva_leaf(adapter, &args->UpdatePageTable);
        return osvgpu_wddm_mode_result(4, status);
    }
    /* Nothing caches a translation yet, so there is nothing to flush. */
    if (args->Operation == DXGK_OPERATION_FLUSH_TLB)
        return osvgpu_wddm_mode_result(4, STATUS_SUCCESS);
    osvgpu_wddm_record_qword(L"GpuMmuPagingOperationTrace", args->Operation);
#endif
    if (args->Operation == DXGK_OPERATION_UNMAP_APERTURE_SEGMENT) {
        SIZE_T first = args->UnmapApertureSegment.OffsetInPages;
        SIZE_T count = args->UnmapApertureSegment.NumberOfPages;
        SIZE_T i;
        KIRQL old_irql;

        if (args->UnmapApertureSegment.SegmentId !=
                OSVGPU_APERTURE_SEGMENT_ID ||
            count == 0 || first > OSVGPU_APERTURE_PAGE_COUNT ||
            count > OSVGPU_APERTURE_PAGE_COUNT - first)
            return osvgpu_wddm_mode_result(4, STATUS_INVALID_PARAMETER);
        {
            osvgpu_wddm_allocation *allocation = args->UnmapApertureSegment.hAllocation;
            if (allocation != NULL && allocation->magic == OSVGPU_WDDM_ALLOCATION_MAGIC &&
                (allocation->is_standard || allocation->section_backed)) {
                NTSTATUS status;
                if (count != allocation->page_count)
                    return osvgpu_wddm_mode_result(4, STATUS_INVALID_PARAMETER);
#if OSVGPU_INTERNAL_SHARED_MAP_TRACE
                osvgpu_shared_trace_unmap(adapter, allocation);
#endif
                osvgpu_wddm_drain_va_users(adapter, (ULONGLONG)InterlockedCompareExchange64(
                    &allocation->last_dma_epoch, 0, 0));
                ExAcquireFastMutex(&adapter->escape_mutex);
                status = osvgpu_wddm_free_gpu_backing(adapter, allocation);
                if (NT_SUCCESS(status)) {
                    ExAcquireFastMutex(&adapter->post.mutex);
                    osvgpu_wddm_release_allocation_backing(allocation);
                    ExReleaseFastMutex(&adapter->post.mutex);
                    allocation->gpu_virtual_address = 0;
                    allocation->desc.gpu_virtual_address = 0;
                }
                osvgpu_wddm_escape_unlock(adapter);
                osvgpu_wddm_record_qword(L"PrimaryUnbindStatusTrace", (ULONG)status);
                osvgpu_wddm_export_va_free_queued(adapter);
                if (!NT_SUCCESS(status))
                    return osvgpu_wddm_mode_result(4, status);
            }
        }
        KeAcquireSpinLock(&adapter->aperture_lock, &old_irql);
        for (i = 0; i < count; ++i)
            adapter->aperture_pfns[first + i] = args->UnmapApertureSegment.DummyPage.QuadPart >> PAGE_SHIFT;
        KeReleaseSpinLock(&adapter->aperture_lock, old_irql);
        osvgpu_wddm_record_qword(L"ApertureUnmapCallCountTrace",
            (ULONG)InterlockedIncrement(&adapter->aperture_unmap_calls));
        InterlockedAdd(&adapter->aperture_mapped_pages, -(LONG)count);
        osvgpu_wddm_record_qword(L"ApertureUnmapPagesTrace", count);
        return osvgpu_wddm_mode_result(4, STATUS_SUCCESS);
    }
    return osvgpu_wddm_mode_result(4, STATUS_NOT_SUPPORTED);
}

typedef struct osvgpu_wddm_fence_report_context {
    osvgpu_wddm_adapter *adapter;
    UINT fence_id;
} osvgpu_wddm_fence_report_context;

static BOOLEAN osvgpu_wddm_report_completed_fence(PVOID context)
{
    osvgpu_wddm_fence_report_context *report = context;
    DXGKARGCB_NOTIFY_INTERRUPT_DATA interrupt_data;
    osvgpu_wddm_adapter *adapter;
    ULONGLONG call_id;
    BOOLEAN queued;

    if (report == NULL || report->adapter == NULL)
        return FALSE;
    adapter = report->adapter;
    if (adapter->dxgk.DxgkCbNotifyInterrupt == NULL ||
        adapter->dxgk.DxgkCbQueueDpc == NULL)
        return FALSE;
    /* Sample and compare inside the interrupt serialization shared by
     * the timer and QueryCurrentFence. A caller's earlier sample may
     * already have been superseded by another notification. */
    report->fence_id = (UINT)InterlockedCompareExchange64(
        &adapter->graphics_completed_fence_id, 0, 0);
    osvgpu_wddm_preempt_event(adapter, OSVGPU_PRE_DMA_SAMPLE, 0, 0,
        report->fence_id, 0, 0);
    if (report->fence_id == 0 || (UINT)InterlockedCompareExchange64(
            &adapter->graphics_last_reported_fence_id, 0, 0) == report->fence_id)
        return TRUE;
    RtlZeroMemory(&interrupt_data, sizeof(interrupt_data));
    interrupt_data.InterruptType = DXGK_INTERRUPT_DMA_COMPLETED;
    interrupt_data.DmaCompleted.SubmissionFenceId = report->fence_id;
    interrupt_data.DmaCompleted.NodeOrdinal = 0;
    interrupt_data.DmaCompleted.EngineOrdinal = 0;
    call_id = (ULONGLONG)InterlockedIncrement64(
        &adapter->preempt_capture.next_call_id);
    osvgpu_wddm_preempt_event(adapter, OSVGPU_PRE_DMA_NOTIFY_BEFORE,
        0, 0, report->fence_id, 0, call_id);
    adapter->dxgk.DxgkCbNotifyInterrupt(adapter->dxgk.DeviceHandle,
                                        &interrupt_data);
    osvgpu_wddm_preempt_event(adapter, OSVGPU_PRE_DMA_NOTIFY_AFTER,
        0, 0, report->fence_id, 0, call_id);
    InterlockedExchange64(&adapter->graphics_last_reported_fence_id,
                          (LONG64)report->fence_id);
    /* Pair the notification with its DPC even when QueryCurrentFence wins.
     * FALSE means dxgkrnl already has a DPC queued for this adapter. */
    queued = adapter->dxgk.DxgkCbQueueDpc(adapter->dxgk.DeviceHandle);
    InterlockedExchange(&adapter->graphics_dpc_queue_status, queued);
    osvgpu_wddm_preempt_event(adapter, OSVGPU_PRE_DMA_QUEUE_DPC,
        0, 0, report->fence_id, queued, call_id);
    return TRUE;
}

typedef struct osvgpu_wddm_preempt_report_context {
    osvgpu_wddm_adapter *adapter;
    UINT fence_id;
    ULONGLONG generation;
} osvgpu_wddm_preempt_report_context;

static BOOLEAN osvgpu_wddm_report_preemption(PVOID context)
{
    osvgpu_wddm_preempt_report_context *report = context;
    osvgpu_wddm_fence_report_context completed;
    DXGKARGCB_NOTIFY_INTERRUPT_DATA data = {0};
    osvgpu_wddm_adapter *adapter = report->adapter;
    ULONGLONG call_id;
    BOOLEAN queued;
    /* Select and publish the completed DMA fence inside the same
     * interrupt serialization as the preemption notification. A query
     * can publish a newer fence after we select the preemption request. */
    completed.adapter = adapter;
    completed.fence_id = 0;
    if (!osvgpu_wddm_report_completed_fence(&completed))
        return FALSE;
    data.InterruptType = DXGK_INTERRUPT_DMA_PREEMPTED;
    data.DmaPreempted.PreemptionFenceId = report->fence_id;
    data.DmaPreempted.LastCompletedFenceId = completed.fence_id;
    data.DmaPreempted.NodeOrdinal = 0;
    data.DmaPreempted.EngineOrdinal = 0;
    call_id = (ULONGLONG)InterlockedIncrement64(
        &adapter->preempt_capture.next_call_id);
    osvgpu_wddm_preempt_event(adapter, OSVGPU_PRE_NOTIFY_BEFORE,
        report->generation, report->fence_id, completed.fence_id, 0, call_id);
    adapter->dxgk.DxgkCbNotifyInterrupt(adapter->dxgk.DeviceHandle, &data);
    osvgpu_wddm_preempt_event(adapter, OSVGPU_PRE_NOTIFY_AFTER,
        report->generation, report->fence_id, completed.fence_id, 0, call_id);
    InterlockedIncrement(&adapter->preempt_reports);
    queued = adapter->dxgk.DxgkCbQueueDpc(adapter->dxgk.DeviceHandle);
    osvgpu_wddm_preempt_event(adapter, OSVGPU_PRE_QUEUE_DPC,
        report->generation, report->fence_id, completed.fence_id, queued, call_id);
    return TRUE;
}

#if !defined(OSVGPU_WDDM_REPLAY) || !defined(osvgpu_wddm_finish_preemption)
static NTSTATUS osvgpu_wddm_finish_preemption(osvgpu_wddm_adapter *adapter)
{
    osvgpu_wddm_preempt_report_context report;
    KIRQL old_irql;
    BOOLEAN callback_ran = FALSE;
    NTSTATUS status;
    KeAcquireSpinLock(&adapter->graphics_submit_lock, &old_irql);
    /* An idle DDI can report synchronously even without a timer. Only
     * deferred retries below require a live timer owner. */
    if (adapter->graphics_completion_state == OSVGPU_COMPLETION_RESETTING ||
        adapter->graphics_completion_state == OSVGPU_COMPLETION_TERMINAL ||
        adapter->graphics_report_deadline != 0 || !adapter->preempt_pending ||
        adapter->graphics_completion_state == OSVGPU_COMPLETION_PREEMPT_ARMED ||
        adapter->graphics_queue_count != 0 ||
        adapter->graphics_submit_active != 0 || adapter->preempt_report_inflight != 0) {
        KeReleaseSpinLock(&adapter->graphics_submit_lock, old_irql);
        return STATUS_SUCCESS;
    }
    /* Select the report under the queue lock: an idle request must not be
     * stranded behind a concurrent completion helper that found no request. */
    InterlockedExchange(&adapter->preempt_report_inflight, 1);
    report.adapter = adapter;
    report.fence_id = adapter->preempt_fence_id;
    report.generation = adapter->preempt_generation;
    adapter->preempt_report_fence_id = report.fence_id;
    KeReleaseSpinLock(&adapter->graphics_submit_lock, old_irql);
    osvgpu_wddm_preempt_event(adapter, OSVGPU_PRE_SELECT,
        report.generation, report.fence_id, 0, 0, 0);
    if (adapter->dxgk.DxgkCbSynchronizeExecution == NULL ||
        adapter->dxgk.DxgkCbNotifyInterrupt == NULL) {
        status = STATUS_DEVICE_NOT_READY;
    } else {
        status = adapter->dxgk.DxgkCbSynchronizeExecution(
            adapter->dxgk.DeviceHandle, osvgpu_wddm_report_preemption,
            &report, 0, &callback_ran);
        if (NT_SUCCESS(status) && !callback_ran)
            status = STATUS_UNSUCCESSFUL;
    }
    osvgpu_wddm_preempt_event(adapter, OSVGPU_PRE_SYNC_RETURN,
        report.generation, report.fence_id, 0, (ULONG)status, 0);
    InterlockedExchange(&adapter->preempt_notify_status, status);
    KeAcquireSpinLock(&adapter->graphics_submit_lock, &old_irql);
    if (NT_SUCCESS(status) && adapter->preempt_fence_id == report.fence_id)
        adapter->preempt_pending = FALSE;
    InterlockedExchange(&adapter->preempt_report_inflight, 0);
    adapter->preempt_report_fence_id = 0;
    if (adapter->graphics_completion_timer != NULL && adapter->preempt_pending) {
        if (adapter->graphics_completion_state == OSVGPU_COMPLETION_RESETTING ||
            adapter->graphics_completion_state == OSVGPU_COMPLETION_TERMINAL) {
            KeReleaseSpinLock(&adapter->graphics_submit_lock, old_irql);
            return STATUS_SUCCESS;
        }
        /* DMA (including a parked head) retains its timer ownership.
         * Retry only at idle, without replacing a live DMA arm. */
        if (adapter->graphics_submit_active == 0 && adapter->graphics_queue_count == 0) {
            adapter->graphics_completion_state = OSVGPU_COMPLETION_PREEMPT_ARMED;
            (void)ExSetTimer(adapter->graphics_completion_timer, -100000, 0, NULL);
        }
        status = STATUS_SUCCESS;
    }
    KeReleaseSpinLock(&adapter->graphics_submit_lock, old_irql);
    return status;
}
#endif

static NTSTATUS osvgpu_wddm_notify_completed_fence(
    osvgpu_wddm_adapter *adapter, UINT *completed_fence)
{
    osvgpu_wddm_fence_report_context report;
    BOOLEAN callback_ran = FALSE;
    NTSTATUS status;

    if (adapter == NULL ||
        adapter->dxgk.DxgkCbSynchronizeExecution == NULL ||
        adapter->dxgk.DxgkCbNotifyInterrupt == NULL ||
        adapter->dxgk.DxgkCbQueueDpc == NULL)
        return STATUS_NOT_SUPPORTED;
    report.adapter = adapter;
    report.fence_id = 0;
    status = adapter->dxgk.DxgkCbSynchronizeExecution(
        adapter->dxgk.DeviceHandle, osvgpu_wddm_report_completed_fence,
        &report, 0, &callback_ran);
    InterlockedExchange(&adapter->graphics_fence_notify_status, status);
    InterlockedExchange(&adapter->graphics_fence_notify_result,
                        callback_ran ? 1 : 0);
    if (!NT_SUCCESS(status))
        return status;
    if (!callback_ran)
        return STATUS_UNSUCCESSFUL;
    if (completed_fence != NULL)
        *completed_fence = report.fence_id;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY osvgpu_wddm_query_fence(
    HANDLE adapter_handle, INOUT_PDXGKARG_QUERYCURRENTFENCE args)
{
    osvgpu_wddm_adapter *adapter = (osvgpu_wddm_adapter *)adapter_handle;
    osvgpu_wddm_completion_markers markers;
    KIRQL old_irql;
    NTSTATUS status;

    if (adapter == NULL || args == NULL || args->NodeOrdinal != 0 ||
        args->EngineOrdinal != 0)
        return STATUS_INVALID_PARAMETER;
    KeAcquireSpinLock(&adapter->graphics_submit_lock, &old_irql);
    if (adapter->graphics_completion_state == OSVGPU_COMPLETION_RESETTING) {
        args->CurrentFence = (UINT)InterlockedCompareExchange64(
            &adapter->graphics_last_reported_fence_id, 0, 0);
        KeReleaseSpinLock(&adapter->graphics_submit_lock, old_irql);
        return STATUS_SUCCESS;
    }
    ++adapter->graphics_fence_queries;
    if (adapter->graphics_completion_timer != NULL && adapter->graphics_submit_active)
        (void)osvgpu_wddm_sample_graphics_completion(adapter, &markers);
    KeReleaseSpinLock(&adapter->graphics_submit_lock, old_irql);
    status = osvgpu_wddm_notify_completed_fence(adapter, &args->CurrentFence);
    KeAcquireSpinLock(&adapter->graphics_submit_lock, &old_irql);
    --adapter->graphics_fence_queries;
    KeReleaseSpinLock(&adapter->graphics_submit_lock, old_irql);
    if (!NT_SUCCESS(status))
        return status;
    InterlockedIncrement(&adapter->graphics_fence_query_count);
    osvgpu_wddm_record_qword(L"QueryCurrentFenceResultTrace",
                             args->CurrentFence);
    osvgpu_wddm_record_qword(L"WddmSubmitCountTrace",
        (ULONG)InterlockedCompareExchange(&adapter->graphics_submit_count,
                                          0, 0));
    osvgpu_wddm_record_qword(L"WddmLastSubmitGpuVaTrace",
        (ULONGLONG)InterlockedCompareExchange64(
            &adapter->graphics_last_submit_gpu_va, 0, 0));
    osvgpu_wddm_record_qword(L"WddmLastSubmitDwordCountTrace",
        (ULONG)InterlockedCompareExchange(&adapter->graphics_last_submit_dwords,
                                          0, 0));
    osvgpu_wddm_record_qword(L"WddmLastSubmitStatusTrace",
        (ULONG)InterlockedCompareExchange(&adapter->graphics_last_submit_status,
                                          0, 0));
    osvgpu_wddm_record_qword(L"WddmCompletionPollCountTrace",
        (ULONG)InterlockedCompareExchange(&adapter->graphics_submit_poll_count,
                                          0, 0));
    osvgpu_wddm_record_qword(L"WddmCompletionSuccessCountTrace",
        (ULONG)InterlockedCompareExchange(
            &adapter->graphics_completion_success_count, 0, 0));
    osvgpu_wddm_record_qword(L"WddmCompletionTimeoutCountTrace",
        (ULONG)InterlockedCompareExchange(
            &adapter->graphics_completion_timeout_count, 0, 0));
    osvgpu_wddm_record_qword(L"WddmCompletionSemaphoreTrace",
        (ULONG)InterlockedCompareExchange(
            &adapter->graphics_completion_last_semaphore, 0, 0));
    osvgpu_wddm_record_qword(L"WddmCompletionGpGetTrace",
        (ULONG)InterlockedCompareExchange(
            &adapter->graphics_completion_last_gpget, 0, 0));
    osvgpu_wddm_record_qword(L"WddmCompletionExpectedGpGetTrace",
        (ULONG)InterlockedCompareExchange(
            &adapter->graphics_submit_expected_gpget, 0, 0));
    osvgpu_wddm_record_qword(L"WddmCompletedFenceTrace", args->CurrentFence);
    osvgpu_wddm_record_qword(L"WddmReportedFenceTrace",
        (ULONGLONG)InterlockedCompareExchange64(
            &adapter->graphics_last_reported_fence_id, 0, 0));
    osvgpu_wddm_record_qword(L"WddmFenceQueryCountTrace",
        (ULONG)InterlockedCompareExchange(&adapter->graphics_fence_query_count,
                                          0, 0));
    osvgpu_wddm_record_qword(L"WddmFenceNotifyStatusTrace",
        (ULONG)InterlockedCompareExchange(
            &adapter->graphics_fence_notify_status, 0, 0));
    osvgpu_wddm_record_qword(L"WddmFenceNotifyResultTrace",
        (ULONG)InterlockedCompareExchange(
            &adapter->graphics_fence_notify_result, 0, 0));
    osvgpu_wddm_record_qword(L"WddmDpcNotifyCountTrace",
        (ULONG)InterlockedCompareExchange(&adapter->graphics_dpc_notify_count,
                                          0, 0));
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY osvgpu_wddm_get_standard_allocation_driver_data(
    HANDLE adapter_handle,
    INOUT_PDXGKARG_GETSTANDARDALLOCATIONDRIVERDATA args)
{
    ULONG width = 0, height = 0, format = D3DDDIFMT_X8R8G8B8;
    UINT *pitch_out = NULL;
    ULONG texel_bytes = 4, storage_format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM;
    ULONG magic = OSVGPU_WDDM_STANDARD_MAGIC;
    ULONGLONG pitch, bytes;
    LONG call_number;
    NTSTATUS status = STATUS_SUCCESS;
    osvgpu_wddm_primary_desc *desc;
    if (adapter_handle == NULL || args == NULL)
        return osvgpu_wddm_mode_result(3, STATUS_INVALID_PARAMETER);
    call_number = InterlockedIncrement(&osvgpu_wddm_standard_allocation_call_count);
    args->AllocationPrivateDriverDataSize = 0;
    args->ResourcePrivateDriverDataSize = 0;
    osvgpu_wddm_record_qword(L"StandardAllocationTypeTrace", args->StandardAllocationType);
    osvgpu_wddm_record_qword(L"StandardAllocationCallCountTrace", call_number);
    osvgpu_wddm_record_qword(L"StandardAllocationPhysicalAdapterTrace", args->PhysicalAdapterIndex);
    if (args->PhysicalAdapterIndex != 0) { status = STATUS_INVALID_PARAMETER; goto done; }
    switch (args->StandardAllocationType) {
    case D3DKMDT_STANDARDALLOCATION_SHAREDPRIMARYSURFACE:
        if (args->pCreateSharedPrimarySurfaceData == NULL ||
            args->pCreateSharedPrimarySurfaceData->VidPnSourceId != 0) {
            status = STATUS_INVALID_PARAMETER; goto done;
        }
        width = args->pCreateSharedPrimarySurfaceData->Width;
        height = args->pCreateSharedPrimarySurfaceData->Height;
        format = args->pCreateSharedPrimarySurfaceData->Format;
        magic = OSVGPU_WDDM_PRIMARY_MAGIC;
        osvgpu_wddm_record_qword(L"StandardPrimaryRequestedFormatTrace", format);
        osvgpu_wddm_record_qword(L"StandardPrimaryDimensionsTrace", ((ULONGLONG)width << 32) | height);
        break;
    case D3DKMDT_STANDARDALLOCATION_SHADOWSURFACE:
        if (args->pCreateShadowSurfaceData == NULL) { status = STATUS_INVALID_PARAMETER; goto done; }
        width = args->pCreateShadowSurfaceData->Width;
        height = args->pCreateShadowSurfaceData->Height;
        format = args->pCreateShadowSurfaceData->Format;
        pitch_out = &args->pCreateShadowSurfaceData->Pitch;
        break;
    case D3DKMDT_STANDARDALLOCATION_STAGINGSURFACE:
        if (args->pCreateStagingSurfaceData == NULL) { status = STATUS_INVALID_PARAMETER; goto done; }
        width = args->pCreateStagingSurfaceData->Width;
        height = args->pCreateStagingSurfaceData->Height;
        pitch_out = &args->pCreateStagingSurfaceData->Pitch;
        break;
    case D3DKMDT_STANDARDALLOCATION_GDISURFACE:
        if (args->pCreateGdiSurfaceData == NULL) { status = STATUS_INVALID_PARAMETER; goto done; }
        width = args->pCreateGdiSurfaceData->Width;
        height = args->pCreateGdiSurfaceData->Height;
        format = args->pCreateGdiSurfaceData->Format;
        osvgpu_wddm_record_qword(L"StandardGdiSurfaceTypeTrace", args->pCreateGdiSurfaceData->Type);
        /* Existing-system-memory and cross-adapter resources require a
         * different ownership contract. Do not accept them as owned pages. */
        switch (args->pCreateGdiSurfaceData->Type) {
        case D3DKMDT_GDISURFACE_TEXTURE:
        case D3DKMDT_GDISURFACE_STAGING_CPUVISIBLE:
        case D3DKMDT_GDISURFACE_STAGING:
        case D3DKMDT_GDISURFACE_TEXTURE_CPUVISIBLE:
            break;
        default: status = STATUS_NOT_SUPPORTED; goto done;
        }
        pitch_out = &args->pCreateGdiSurfaceData->Pitch;
        break;
    default: status = STATUS_NOT_SUPPORTED; goto done;
    }
    if ((OSVGPU_INTERNAL_DESKTOP_DUPLICATION || OSVGPU_INTERNAL_HDR_SCANOUT) &&
        magic == OSVGPU_WDDM_PRIMARY_MAGIC && format == D3DDDIFMT_A16B16G16R16F) {
        texel_bytes = 8;
        storage_format = OSVGPU_DXGI_FORMAT_RGBA16_FLOAT;
    } else if (OSVGPU_INTERNAL_HDR_SCANOUT && magic == OSVGPU_WDDM_PRIMARY_MAGIC &&
               format == D3DDDIFMT_A2B10G10R10) {
        storage_format = OSVGPU_DXGI_FORMAT_RGB10A2_UNORM;
    }
    if (width == 0 || height == 0 || width > MAXULONG / texel_bytes) {
        status = STATUS_INVALID_PARAMETER; goto done;
    }
    if (storage_format == OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM &&
        format != D3DDDIFMT_A8R8G8B8 && format != D3DDDIFMT_X8R8G8B8) {
        status = STATUS_NOT_SUPPORTED; goto done;
    }
    pitch = (ULONGLONG)width * texel_bytes;
    /* Shadow, staging and GDI surfaces report their pitch to Dxgkrnl.
     * Use the 2D engine's linear pitch alignment for their backing. */
    if (pitch_out != NULL)
        pitch = (pitch + OSVGPU_TWOD_PITCH_ALIGNMENT - 1u) &
                ~(ULONGLONG)(OSVGPU_TWOD_PITCH_ALIGNMENT - 1u);
    if (pitch > MAXULONG) {
        status = STATUS_GRAPHICS_NO_VIDEO_MEMORY; goto done;
    }
    bytes = (pitch * height + PAGE_SIZE - 1u) & ~(ULONGLONG)(PAGE_SIZE - 1u);
    if (bytes > MAXULONG || bytes / PAGE_SIZE > OSVGPU_WDDM_MAX_ALLOC_PAGES) {
        status = STATUS_GRAPHICS_NO_VIDEO_MEMORY; goto done;
    }
    args->AllocationPrivateDriverDataSize = sizeof(*desc);
    desc = args->pAllocationPrivateDriverData;
    /* Size-only calls must not modify the union's surface description. */
    if (desc != NULL) {
        RtlZeroMemory(desc, sizeof(*desc));
        desc->magic = magic;
        desc->version = OSVGPU_WDDM_PRIMARY_VERSION;
        desc->size = sizeof(*desc);
        desc->width = width;
        desc->height = height;
        desc->pitch = (ULONG)pitch;
        desc->format = storage_format;
        desc->allocation_bytes = (ULONG)bytes;
        if (pitch_out != NULL) *pitch_out = (UINT)pitch;
    }
done:
    osvgpu_wddm_record_qword(L"StandardAllocationWidthTrace", width);
    osvgpu_wddm_record_qword(L"StandardAllocationHeightTrace", height);
    osvgpu_wddm_record_qword(L"StandardAllocationFormatTrace", format);
    osvgpu_wddm_record_qword(L"StandardAllocationPrivateSizeTrace", args->AllocationPrivateDriverDataSize);
    osvgpu_wddm_record_qword(L"StandardAllocationResultTrace", (ULONG)status);
    return osvgpu_wddm_mode_result(3, status);
}

static NTSTATUS APIENTRY osvgpu_wddm_cancel_command(
    HANDLE adapter_handle, IN_CONST_PDXGKARG_CANCELCOMMAND args)
{
    UNREFERENCED_PARAMETER(adapter_handle);
    if (args == NULL)
        return STATUS_INVALID_PARAMETER;
    /* No submission callback queues work yet, so nothing remains to cancel. */
    return STATUS_SUCCESS;
}

/* Keep this dump payload pointer-free and readable without kernel symbols. */
typedef struct osvgpu_wddm_debug_snapshot {
    CHAR signature[8];
    ULONG version, size, reason;
    ULONG submit_status, submit_dwords, submit_active;
    ULONGLONG pending_fence, completed_fence, reported_fence;
    ULONG expected_gpget, last_gpget, last_semaphore, completion_timeouts;
    ULONG queue_depth, preempt_pending, preempt_fence, preempt_inflight;
    ULONGLONG accepted_packet, published_packet, completed_packet;
} osvgpu_wddm_debug_snapshot;

#define OSVGPU_WDDM_DEBUG_V1_SIZE FIELD_OFFSET(osvgpu_wddm_debug_snapshot, queue_depth)
C_ASSERT(OSVGPU_WDDM_DEBUG_V1_SIZE == 72);
#define OSVGPU_WDDM_DEBUG_V2_SIZE FIELD_OFFSET(osvgpu_wddm_debug_snapshot, accepted_packet)
C_ASSERT(OSVGPU_WDDM_DEBUG_V2_SIZE == 88);
C_ASSERT(sizeof(osvgpu_wddm_debug_snapshot) == 112);
C_ASSERT(FIELD_OFFSET(osvgpu_wddm_debug_snapshot, pending_fence) == 32);

static NTSTATUS APIENTRY osvgpu_wddm_collect_debug_info(
    HANDLE adapter_handle, IN_CONST_PDXGKARG_COLLECTDBGINFO args)
{
    osvgpu_wddm_adapter *adapter = adapter_handle;

    if (args == NULL)
        return STATUS_INVALID_PARAMETER;
    if (args->pExtension != NULL)
        RtlZeroMemory(args->pExtension, sizeof(*args->pExtension));
    if (args->pBuffer == NULL || args->BufferSize == 0)
        return STATUS_SUCCESS;
    RtlZeroMemory(args->pBuffer, args->BufferSize);
    if (adapter == NULL || args->BufferSize < OSVGPU_WDDM_DEBUG_V1_SIZE)
        return STATUS_SUCCESS;

    /* Best-effort counters only. A timeout may leave the submission lock
     * held, so collection does not acquire it or access the device. */
    const BOOLEAN full = args->BufferSize >= sizeof(osvgpu_wddm_debug_snapshot);
    const BOOLEAN queue_info = args->BufferSize >= OSVGPU_WDDM_DEBUG_V2_SIZE;
    osvgpu_wddm_debug_snapshot snapshot = {
        .signature = {'O', 'S', 'V', 'G', 'P', 'U', 'D', 'B'},
        .version = full ? 3 : (queue_info ? 2 : 1),
        .size = full ? sizeof(snapshot) :
            (queue_info ? OSVGPU_WDDM_DEBUG_V2_SIZE : OSVGPU_WDDM_DEBUG_V1_SIZE),
        .reason = args->Reason,
        .submit_status = (ULONG)InterlockedCompareExchange(
            &adapter->graphics_last_submit_status, 0, 0),
        .submit_dwords = (ULONG)InterlockedCompareExchange(
            &adapter->graphics_last_submit_dwords, 0, 0),
        .submit_active = (ULONG)InterlockedCompareExchange(
            &adapter->graphics_submit_active, 0, 0),
        .pending_fence = (ULONGLONG)InterlockedCompareExchange64(
            &adapter->graphics_pending_fence_id, 0, 0),
        .completed_fence = (ULONGLONG)InterlockedCompareExchange64(
            &adapter->graphics_completed_fence_id, 0, 0),
        .reported_fence = (ULONGLONG)InterlockedCompareExchange64(
            &adapter->graphics_last_reported_fence_id, 0, 0),
        .expected_gpget = (ULONG)InterlockedCompareExchange(
            &adapter->graphics_submit_expected_gpget, 0, 0),
        .last_gpget = (ULONG)InterlockedCompareExchange(
            &adapter->graphics_completion_last_gpget, 0, 0),
        .last_semaphore = (ULONG)InterlockedCompareExchange(
            &adapter->graphics_completion_last_semaphore, 0, 0),
        .completion_timeouts = (ULONG)InterlockedCompareExchange(
            &adapter->graphics_completion_timeout_count, 0, 0),
        .queue_depth = ReadULongNoFence(&adapter->graphics_queue_count),
        .preempt_pending = ReadUCharNoFence(&adapter->preempt_pending),
        .preempt_fence = ReadULongNoFence(&adapter->preempt_fence_id),
        .preempt_inflight = (ULONG)InterlockedCompareExchange(
            &adapter->preempt_report_inflight, 0, 0),
        .accepted_packet = (ULONGLONG)InterlockedCompareExchange64(
            &adapter->graphics_last_accepted_packet, 0, 0),
        .published_packet = (ULONGLONG)InterlockedCompareExchange64(
            &adapter->graphics_last_published_packet, 0, 0),
        .completed_packet = (ULONGLONG)InterlockedCompareExchange64(
            &adapter->graphics_last_completed_packet, 0, 0),
    };
    RtlCopyMemory(args->pBuffer, &snapshot, snapshot.size);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY osvgpu_wddm_get_node_metadata(
    HANDLE adapter_handle, UINT node_and_adapter,
    OUT_PDXGKARG_GETNODEMETADATA metadata)
{
    ULONG calls = (ULONG)InterlockedIncrement(
        &osvgpu_wddm_node_metadata_call_count);
    UNREFERENCED_PARAMETER(adapter_handle);
    osvgpu_wddm_record_qword(L"NodeMetadataCallCountTrace", calls);
    osvgpu_wddm_record_qword(L"NodeMetadataNodeAndAdapterTrace",
                             node_and_adapter);
    if (metadata == NULL ||
        DXGKNODEMETADATA_GETPHYSICALADAPTERINDEX(node_and_adapter) != 0 ||
        DXGKNODEMETADATA_GETNODEORDINAL(node_and_adapter) != 0) {
        osvgpu_wddm_record_qword(L"NodeMetadataStatusTrace",
                                 STATUS_INVALID_PARAMETER);
        return STATUS_INVALID_PARAMETER;
    }
    RtlZeroMemory(metadata, sizeof(*metadata));
    metadata->EngineType = DXGK_ENGINE_TYPE_3D;
    RtlCopyMemory(metadata->FriendlyName, L"OSVGPU GR Engine",
                  sizeof(L"OSVGPU GR Engine"));
    metadata->GpuMmuSupported = OSVGPU_INTERNAL_GPUMMU;
    metadata->IoMmuSupported = FALSE;
    osvgpu_wddm_record_qword(L"NodeMetadataGpuMmuSupportedTrace",
                             metadata->GpuMmuSupported);
    osvgpu_wddm_record_qword(L"NodeMetadataStatusTrace", STATUS_SUCCESS);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY osvgpu_wddm_query_dependent_engine_group(
    HANDLE adapter_handle,
    INOUT_DXGKARG_QUERYDEPENDENTENGINEGROUP args)
{
    ULONG calls = (ULONG)InterlockedIncrement(
        &osvgpu_wddm_engine_group_call_count);
    UNREFERENCED_PARAMETER(adapter_handle);
    osvgpu_wddm_record_qword(L"EngineGroupCallCountTrace", calls);
    if (args == NULL || args->NodeOrdinal != 0 || args->EngineOrdinal != 0) {
        osvgpu_wddm_record_qword(L"EngineGroupStatusTrace",
                                 STATUS_INVALID_PARAMETER);
        return STATUS_INVALID_PARAMETER;
    }
    args->DependentNodeOrdinalMask = 1;
    osvgpu_wddm_record_qword(L"EngineGroupStatusTrace", STATUS_SUCCESS);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY osvgpu_wddm_query_engine_status(
    HANDLE adapter_handle, INOUT_PDXGKARG_QUERYENGINESTATUS args)
{
    osvgpu_wddm_adapter *adapter = adapter_handle;
    KIRQL old_irql;
    if (adapter == NULL || args == NULL || args->NodeOrdinal != 0 ||
        args->EngineOrdinal != 0)
        return STATUS_INVALID_PARAMETER;
    InterlockedIncrement(&osvgpu_wddm_engine_status_call_count);
    KeAcquireSpinLock(&adapter->graphics_submit_lock, &old_irql);
    args->EngineStatus.Responsive = !osvgpu_wddm_graphics_head_overdue(adapter);
    KeReleaseSpinLock(&adapter->graphics_submit_lock, old_irql);
    return STATUS_SUCCESS;
}

/* A process channel the host has freed: its pages stay, to be made again. */
static VOID osvgpu_wddm_channel_freed(osvgpu_wddm_compute_channel *state)
{
    RtlZeroMemory(state->userd_page, PAGE_SIZE);
    RtlZeroMemory(state->gpfifo_page, PAGE_SIZE);
    RtlZeroMemory(state->push_page, PAGE_SIZE);
    state->work_token = 0;
    state->stage = 5;
#if OSVGPU_INTERNAL_GPUMMU
    /* Its objects went with the channel; copy_wanted brings the copy
     * object back when the channel is made again. */
    state->copy_state = 0;
#if OSVGPU_INTERNAL_COMPUTE_BIND
    state->compute_bind = 0;
#endif
#if OSVGPU_INTERNAL_VIRTUAL_CE
    state->ce_state = 0;
#endif
#endif
}

/* Keep mappings and backing even on successful FREE. Only the channel and
 * its children are replaced. An unsuccessful FREE proves no quiescence. */
static NTSTATUS osvgpu_wddm_quiesce_scheduled_channel(osvgpu_wddm_adapter *adapter,
    const osvgpu_wddm_submit_packet *packet)
{
    osvgpu_wddm_compute_channel *state = packet->compute_channel;
    const BOOLEAN compute = state != NULL;
    const BOOLEAN d16 = packet->diagnostic_kind == OSVGPU_WDDM_D16_KIND;
    const osvgpu_free_object channel = {
        .h_client = 0xc1d00001u,
        .h_parent = d16 ? OSVGPU_CE_TSG_H_OBJECT :
            (compute ? state->tsg_handle : OSVGPU_TSG_H_OBJECT),
        .h_object = d16 ? OSVGPU_CE_CHANNEL_H_OBJECT :
            (compute ? state->channel_handle : OSVGPU_CHANNEL_H_OBJECT),
    };
    if (adapter->message_page == NULL || adapter->rpc_poisoned)
        return STATUS_DEVICE_NOT_READY;
    const ULONG sequence = osvgpu_wddm_next_rpc_sequence(adapter);
    if (osvgpu_encode_free_object(adapter->message_page, PAGE_SIZE, &channel, sequence)
        != OSVGPU_OK)
        return STATUS_DATA_ERROR;
    KeMemoryBarrier();
    const NTSTATUS status = osvgpu_wddm_rpc_exchange(adapter, OSVGPU_FN_FREE,
        OSVGPU_FREE_MESSAGE, sequence);
    if (!NT_SUCCESS(status))
        return status;
    if (d16) {
        /* Keep the retired channel disabled. Graphics can restart without
         * recycling COPY0 control pages or the legacy copy channel. */
        adapter->ce_work_token = 0;
        return STATUS_SUCCESS;
    }
    if (compute) {
#if OSVGPU_INTERNAL_GPUMMU && OSVGPU_INTERNAL_NVUMD_SUBMIT
        if (packet->diagnostic_kind == OSVGPU_WDDM_VIRTUAL_KIND)
            osvgpu_wddm_busy_event(adapter, OsBusyResetFree, packet->fence_id,
                                   state->channel_handle);
#endif
        osvgpu_wddm_channel_freed(state);
        if (state == &adapter->shared_compute)
            adapter->graphics_restore_compute = TRUE;
#if OSVGPU_INTERNAL_VIRTUAL_FAULTS
        /* The process's contexts made so far lost what ran on this channel,
         * its GR context with it; none of them runs again (card #604). */
        if (packet->diagnostic_kind == OSVGPU_WDDM_VIRTUAL_KIND)
            InterlockedIncrement((volatile LONG *)&CONTAINING_RECORD(state,
                osvgpu_wddm_process, virtual_channel)->virtual_generation);
#endif
#if OSVGPU_INTERNAL_NVUMD_CONNECTIONS
        /* The packet's other entries ran on its context's other channels
         * (card #603); those go too. They are made again with the context. */
        osvgpu_wddm_nvumd_connections *block =
            packet->diagnostic_kind == OSVGPU_WDDM_VIRTUAL_KIND ?
                packet->connections : NULL;
        for (ULONG k = 0; block != NULL && k < block->count; ++k) {
            osvgpu_wddm_compute_channel *extra = &block->extra[k];
            if (extra->stage < 6)
                continue;
            const NTSTATUS freed = osvgpu_wddm_free_rm_object(adapter,
                extra->tsg_handle, extra->channel_handle);
            if (!NT_SUCCESS(freed))
                return freed;
            osvgpu_wddm_channel_freed(extra);
        }
#endif
        return STATUS_SUCCESS;
    }
    RtlZeroMemory(adapter->graphics_userd_page, PAGE_SIZE);
    RtlZeroMemory(adapter->graphics_gpfifo_page, PAGE_SIZE);
    RtlZeroMemory(adapter->graphics_push_page, PAGE_SIZE);
    adapter->graphics_work_token = 0;
    adapter->graphics_stage = 7; /* Mapped control pages remain owned. */
    adapter->graphics_restore_twod |= adapter->twod_ready;
    adapter->twod_ready = FALSE;
    return STATUS_SUCCESS;
}

static NTSTATUS osvgpu_wddm_reset_scheduled_queue(osvgpu_wddm_adapter *adapter,
    UINT *last_aborted)
{
    KIRQL old_irql;
    NTSTATUS status = STATUS_SUCCESS;
    ExAcquireFastMutex(&adapter->escape_mutex);
    KeAcquireSpinLock(&adapter->graphics_submit_lock, &old_irql);
    if (adapter->graphics_completion_timer == NULL) {
        status = STATUS_DEVICE_NOT_READY;
        goto out;
    }
    adapter->graphics_accepting_submissions = FALSE;
    adapter->graphics_completion_state = OSVGPU_COMPLETION_RESETTING;
    /* Synchronization with the OS callbacks alone does not drain our timer. */
    while (adapter->graphics_timer_running || adapter->graphics_fence_queries ||
           adapter->preempt_report_inflight) {
        LARGE_INTEGER delay = {.QuadPart = -10000};
        KeReleaseSpinLock(&adapter->graphics_submit_lock, old_irql);
        (void)KeDelayExecutionThread(KernelMode, FALSE, &delay);
        KeAcquireSpinLock(&adapter->graphics_submit_lock, &old_irql);
    }
    const BOOLEAN active = adapter->graphics_submit_active != 0;
    osvgpu_wddm_completion_markers markers;
    const BOOLEAN quiesced = !active ||
        osvgpu_wddm_sample_graphics_completion(adapter, &markers) ||
        adapter->graphics_publication.matched;
#if OSVGPU_INTERNAL_GPUMMU && OSVGPU_INTERNAL_NVUMD_SUBMIT
    if (osvgpu_wddm_busy_head(adapter, NULL) != NULL)
        osvgpu_wddm_busy_event_locked(adapter, OsBusyReset,
            adapter->graphics_queue[adapter->graphics_queue_head].fence_id,
            quiesced);
#endif
    KeReleaseSpinLock(&adapter->graphics_submit_lock, old_irql);
    if (!quiesced)
        status = osvgpu_wddm_quiesce_scheduled_channel(adapter,
            &adapter->graphics_queue[adapter->graphics_queue_head]);
    KeAcquireSpinLock(&adapter->graphics_submit_lock, &old_irql);
    if (!NT_SUCCESS(status))
        goto out;

    osvgpu_wddm_release_d16_head(adapter, TRUE);
    UINT fence = (UINT)adapter->graphics_completed_fence_id;
    if (last_aborted == NULL)
        fence = adapter->graphics_last_submitted_fence;
    else if (!quiesced)
        fence = adapter->graphics_queue[adapter->graphics_queue_head].fence_id;
    /* VidSch reconciles the returned fence or adapter reset baseline. A
     * subsequent QueryCurrentFence must not interrupt for that fence again. */
    if (last_aborted != NULL)
        *last_aborted = fence;
    else
        InterlockedExchange64(&adapter->graphics_completed_fence_id, fence);
    InterlockedExchange64(&adapter->graphics_last_reported_fence_id,
        adapter->graphics_completed_fence_id);
    InterlockedExchange64(&adapter->graphics_pending_fence_id, 0);
    InterlockedExchange(&adapter->graphics_submit_active, 0);
#if OSVGPU_SPIRV_RENDER_PASS_ENABLED
    osvgpu_wddm_discard_resolves(adapter, FALSE);
#endif
    adapter->graphics_queue_head = 0;
    adapter->graphics_queue_count = 0;
    adapter->graphics_report_deadline = 0;
    adapter->graphics_escalation_attempts = 0;
    adapter->graphics_escalation_delivered = FALSE;
    adapter->preempt_pending = FALSE;
    adapter->graphics_restart_pending = TRUE;
out:
    KeReleaseSpinLock(&adapter->graphics_submit_lock, old_irql);
    osvgpu_wddm_escape_unlock(adapter);
    return status;
}

static NTSTATUS APIENTRY osvgpu_wddm_restart_from_timeout(HANDLE adapter_handle)
{
    osvgpu_wddm_adapter *adapter = adapter_handle;
    if (adapter == NULL)
        return STATUS_INVALID_PARAMETER;
    ExAcquireFastMutex(&adapter->escape_mutex);
    NTSTATUS status = STATUS_DEVICE_NOT_READY;
    if (adapter->graphics_restart_pending) {
        status = adapter->graphics_restore_twod ? osvgpu_wddm_setup_twod_locked(adapter) :
            osvgpu_wddm_setup_graphics_channel(adapter);
        if (NT_SUCCESS(status) && adapter->graphics_restore_compute)
            status = osvgpu_wddm_setup_compute_channel(adapter);
        if (NT_SUCCESS(status)) {
            KIRQL old_irql;
            KeAcquireSpinLock(&adapter->graphics_submit_lock, &old_irql);
            if (adapter->graphics_completion_timer != NULL) {
                adapter->graphics_restart_pending = FALSE;
                adapter->graphics_restore_twod = FALSE;
                adapter->graphics_restore_compute = FALSE;
                adapter->graphics_completion_state = OSVGPU_COMPLETION_POLLING;
                adapter->graphics_accepting_submissions = TRUE;
            } else {
                status = STATUS_DEVICE_NOT_READY;
            }
            KeReleaseSpinLock(&adapter->graphics_submit_lock, old_irql);
        }
    }
    osvgpu_wddm_escape_unlock(adapter);
    return status;
}

static NTSTATUS APIENTRY osvgpu_wddm_reset_from_timeout(HANDLE adapter_handle)
{
    return adapter_handle != NULL ?
        osvgpu_wddm_reset_scheduled_queue(adapter_handle, NULL) : STATUS_INVALID_PARAMETER;
}

static NTSTATUS APIENTRY osvgpu_wddm_reset_engine(
    HANDLE adapter_handle, INOUT_PDXGKARG_RESETENGINE args)
{
    if (adapter_handle == NULL || args == NULL ||
        args->NodeOrdinal != 0 || args->EngineOrdinal != 0)
        return STATUS_INVALID_PARAMETER;
    const NTSTATUS status =
        osvgpu_wddm_reset_scheduled_queue(adapter_handle, &args->LastAbortedFenceId);
    return NT_SUCCESS(status) ? osvgpu_wddm_restart_from_timeout(adapter_handle) : status;
}

#if OSVGPU_INTERNAL_GPUMMU
static SIZE_T APIENTRY osvgpu_wddm_get_root_page_table_size(
    HANDLE adapter_handle, INOUT_PDXGKARG_GETROOTPAGETABLESIZE args)
{
    UNREFERENCED_PARAMETER(adapter_handle);
    return args == NULL ? 0 : osvgpu_gpummu_root_bytes(args->NumberOfPte);
}

/* No hardware walks VidMm's tables. A context's address space is its
 * process's, chosen when the context is made (CreateContext), so the root
 * table's address has no use here. */
static VOID APIENTRY osvgpu_wddm_set_root_page_table(
    IN_CONST_HANDLE adapter_handle, IN_CONST_PDXGKARG_SETROOTPAGETABLE args)
{
    UNREFERENCED_PARAMETER(adapter_handle);
    if (args != NULL)
        osvgpu_wddm_record_qword(L"GpuMmuRootEntriesTrace", args->NumEntries);
}
#endif

static NTSTATUS APIENTRY osvgpu_wddm_create_process(
    HANDLE adapter_handle, INOUT_PDXGKARG_CREATEPROCESS args)
{
    osvgpu_wddm_process *process;
    if (adapter_handle == NULL || args == NULL || args->hDxgkProcess == NULL)
        return STATUS_INVALID_PARAMETER;
    process = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*process),
                              OSVGPU_WDDM_PROCESS_TAG);
    if (process == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    process->magic = OSVGPU_WDDM_PROCESS_MAGIC;
    process->dxgk_process = args->hDxgkProcess;
    process->adapter = adapter_handle;
    process->references = 1;
    InitializeListHead(&process->compute_aliases);
#if OSVGPU_INTERNAL_NVUMD_CONNECTIONS
    InitializeListHead(&process->nvumd_connections);
#endif
    args->hKmdProcess = process;
#if OSVGPU_INTERNAL_GPUMMU
    /* The paging process's updates are not mirrored on the host. */
    if (!args->Flags.SystemProcess)
        osvgpu_wddm_gpuva_list(process->adapter, process);
#endif
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY osvgpu_wddm_destroy_process(
    HANDLE adapter_handle, IN_CONST_HANDLE process_handle)
{
    osvgpu_wddm_process *process = (osvgpu_wddm_process *)process_handle;
    if (process == NULL || process->magic != OSVGPU_WDDM_PROCESS_MAGIC ||
        process->adapter != adapter_handle)
        return STATUS_INVALID_PARAMETER;
#if OSVGPU_INTERNAL_GPUMMU
    /* The handle may be given to a new process; the space goes with the last
     * reference. */
    ExAcquireFastMutex(&process->adapter->escape_mutex);
#if OSVGPU_INTERNAL_NVUMD_SUBMIT
    if (process->gpuva_listed)
        osvgpu_wddm_busy_event(process->adapter, OsBusyDestroyProcess,
            process->virtual_channel.vas_handle, process->gpuva.runs);
#endif
    osvgpu_wddm_gpuva_unlist(process);
    osvgpu_wddm_escape_unlock(process->adapter);
#endif
#if OSVGPU_INTERNAL_GPUMMU && OSVGPU_INTERNAL_NVUMD_SUBMIT
    osvgpu_wddm_adapter *adapter = process->adapter;
#endif
    osvgpu_wddm_release_process(process);
#if OSVGPU_INTERNAL_GPUMMU && OSVGPU_INTERNAL_NVUMD_SUBMIT
    /* After the last reference closed the space, if this was it. */
    osvgpu_wddm_export_busy_trace(adapter);
#endif
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY osvgpu_wddm_calibrate_gpu_clock(
    HANDLE adapter_handle, UINT32 node_ordinal, UINT32 engine_ordinal,
    OUT_PDXGKARG_CALIBRATEGPUCLOCK calibration)
{
    UNREFERENCED_PARAMETER(adapter_handle);
    if (node_ordinal != 0 || engine_ordinal != 0 || calibration == NULL)
        return STATUS_INVALID_PARAMETER;
    return STATUS_NOT_SUPPORTED;
}

static VOID APIENTRY osvgpu_wddm_set_stable_power_state(
    HANDLE adapter_handle, IN_CONST_PDXGKARG_SETSTABLEPOWERSTATE args)
{
    UNREFERENCED_PARAMETER(adapter_handle);
    UNREFERENCED_PARAMETER(args);
}

/* DxgkDdiRender and DxgkDdiPresent: note which allocations each DMA buffer
 * lists. Present's list has a source and, for a copy or a fill, a destination;
 * a flip names its source alone. The private data pointer and size are read
 * before the call, which may move them on. */
static osvgpu_wddm_adapter *osvgpu_wddm_tracked_adapter(HANDLE context_handle)
{
    const osvgpu_wddm_context *context = context_handle;
    return context != NULL && context->magic == OSVGPU_WDDM_CONTEXT_MAGIC &&
        context->device != NULL &&
        context->device->magic == OSVGPU_WDDM_DEVICE_MAGIC ?
        context->device->adapter : NULL;
}

static NTSTATUS APIENTRY osvgpu_wddm_render_tracked(
    HANDLE context_handle, INOUT_PDXGKARG_RENDER args)
{
    osvgpu_wddm_adapter *adapter = osvgpu_wddm_tracked_adapter(context_handle);
    if (adapter == NULL || args == NULL)
        return osvgpu_wddm_render_clear(context_handle, args);
    PVOID private_data = args->pDmaBufferPrivateData;
    const UINT bytes = args->DmaBufferPrivateDataSize;
    osvgpu_wddm_track_dma_begin(private_data, bytes);
#if OSVGPU_INTERNAL_SHARED_MAP_TRACE
    const NTSTATUS status = osvgpu_wddm_render_traced(context_handle, args);
#else
    const NTSTATUS status = osvgpu_wddm_render_clear(context_handle, args);
#endif
    osvgpu_wddm_track_dma(adapter, args->pAllocationList, 0,
        args->AllocationListSize, private_data, bytes);
    return status;
}

static NTSTATUS APIENTRY osvgpu_wddm_present_tracked(
    HANDLE context_handle, INOUT_PDXGKARG_PRESENT args)
{
    osvgpu_wddm_adapter *adapter = osvgpu_wddm_tracked_adapter(context_handle);
    /* An MMIO flip has no DMA buffer. */
    if (adapter == NULL || args == NULL || args->pDmaBuffer == NULL)
        return osvgpu_wddm_present(context_handle, args);
    PVOID private_data = args->pDmaBufferPrivateData;
    const UINT bytes = args->DmaBufferPrivateDataSize;
    osvgpu_wddm_track_dma_begin(private_data, bytes);
    const NTSTATUS status = osvgpu_wddm_present(context_handle, args);
    osvgpu_wddm_track_dma(adapter, args->pAllocationList,
        DXGK_PRESENT_SOURCE_INDEX,
        args->Flags.Blt || args->Flags.ColorFill ?
            DXGK_PRESENT_DESTINATION_INDEX + 1 : DXGK_PRESENT_SOURCE_INDEX + 1,
        private_data, bytes);
    return status;
}

static NTSTATUS APIENTRY osvgpu_wddm_stop_and_release_post_display_logged(
    PVOID adapter, D3DDDI_VIDEO_PRESENT_TARGET_ID target_id,
    PDXGK_DISPLAY_INFORMATION display_info)
{
    osvgpu_ringlog_append(OSVGPU_RINGLOG_STOP_ENTER, 1, 0);
    const NTSTATUS status =
        osvgpu_wddm_stop_and_release_post_display(adapter, target_id, display_info);
    osvgpu_ringlog_append(OSVGPU_RINGLOG_STOP_RETURN, 1, (ULONG)status);
    return status;
}

static NTSTATUS APIENTRY osvgpu_wddm_submit_command_logged(
    HANDLE adapter, IN_CONST_PDXGKARG_SUBMITCOMMAND args)
{
    if (adapter != NULL && args != NULL && args->hContext != NULL)
        osvgpu_ringlog_append(OSVGPU_RINGLOG_SUBMIT, args->SubmissionFenceId, 0);
    return osvgpu_wddm_submit_command(adapter, args);
}

#if OSVGPU_INTERNAL_GPUMMU
static NTSTATUS APIENTRY osvgpu_wddm_submit_virtual_logged(
    HANDLE adapter, IN_CONST_PDXGKARG_SUBMITCOMMANDVIRTUAL args)
{
    if (adapter != NULL && args != NULL)
        osvgpu_ringlog_append(OSVGPU_RINGLOG_SUBMIT, args->SubmissionFenceId, 1);
    return osvgpu_wddm_submit_command_virtual(adapter, args);
}
#endif

static NTSTATUS APIENTRY osvgpu_wddm_reset_from_timeout_logged(HANDLE adapter)
{
    osvgpu_ringlog_append(OSVGPU_RINGLOG_RESET, 0, 0);
    return osvgpu_wddm_reset_from_timeout(adapter);
}

static NTSTATUS APIENTRY osvgpu_wddm_reset_engine_logged(
    HANDLE adapter, INOUT_PDXGKARG_RESETENGINE args)
{
    osvgpu_ringlog_append(OSVGPU_RINGLOG_RESET, 1, 0);
    return osvgpu_wddm_reset_engine(adapter, args);
}

#ifdef OSVGPU_WDDM_REPLAY
static __attribute__((unused))
#endif
NTSTATUS NTAPI DriverEntry(
    PDRIVER_OBJECT driver_object,
    PUNICODE_STRING registry_path)
{
    DRIVER_INITIALIZATION_DATA initialization = {0};

    KeInitializeSpinLock(&osvgpu_ringlog_lock);

#if OSVGPU_INTERNAL_SAME_BOOT_ADOPT
    KeInitializeMutex(&osvgpu_wddm_unload_mutex, 0);
#endif
    initialization.Version = DXGKDDI_INTERFACE_VERSION;
    initialization.DxgkDdiAddDevice = osvgpu_wddm_add_device;
    initialization.DxgkDdiStartDevice = osvgpu_wddm_start_device;
    initialization.DxgkDdiStopDevice = osvgpu_wddm_stop_device_logged;
    initialization.DxgkDdiRemoveDevice = osvgpu_wddm_remove_device;
    initialization.DxgkDdiDispatchIoRequest = osvgpu_wddm_dispatch_io_request;
    initialization.DxgkDdiInterruptRoutine = osvgpu_wddm_interrupt;
    initialization.DxgkDdiDpcRoutine = osvgpu_wddm_dpc;
    initialization.DxgkDdiQueryChildRelations = osvgpu_wddm_query_child_relations;
    initialization.DxgkDdiQueryChildStatus = osvgpu_wddm_query_child_status;
    initialization.DxgkDdiQueryDeviceDescriptor =
        osvgpu_wddm_query_device_descriptor;
    initialization.DxgkDdiSetPowerState = osvgpu_wddm_set_power_state;
    initialization.DxgkDdiNotifyAcpiEvent = osvgpu_wddm_notify_acpi_event;
    initialization.DxgkDdiResetDevice = osvgpu_wddm_reset_device;
    initialization.DxgkDdiUnload = osvgpu_wddm_unload;
    initialization.DxgkDdiQueryInterface = osvgpu_wddm_query_interface;
    initialization.DxgkDdiControlEtwLogging =
        osvgpu_wddm_control_etw_logging;
    initialization.DxgkDdiEscape = osvgpu_wddm_escape;
    initialization.DxgkDdiQueryAdapterInfo = osvgpu_wddm_query_adapter_info;
    initialization.DxgkDdiGetStandardAllocationDriverData =
        osvgpu_wddm_get_standard_allocation_driver_data;
    initialization.DxgkDdiPatch = osvgpu_wddm_patch_dma_buffer;
    initialization.DxgkDdiSubmitCommand = osvgpu_wddm_submit_command_logged;
#if OSVGPU_INTERNAL_GPUMMU
    initialization.DxgkDdiSubmitCommandVirtual =
        osvgpu_wddm_submit_virtual_logged;
#else
    initialization.DxgkDdiSubmitCommandVirtual =
        osvgpu_wddm_submit_virtual_unavailable;
#endif
    initialization.DxgkDdiPreemptCommand = osvgpu_wddm_preempt_command;
    initialization.DxgkDdiBuildPagingBuffer = osvgpu_wddm_build_paging_buffer;
    initialization.DxgkDdiResetFromTimeout =
        osvgpu_wddm_reset_from_timeout_logged;
    initialization.DxgkDdiRestartFromTimeout =
        osvgpu_wddm_restart_from_timeout;
    initialization.DxgkDdiCollectDbgInfo =
        osvgpu_wddm_collect_debug_info;
    initialization.DxgkDdiQueryCurrentFence = osvgpu_wddm_query_fence;
    initialization.DxgkDdiCancelCommand = osvgpu_wddm_cancel_command;
    initialization.DxgkDdiQueryDependentEngineGroup =
        osvgpu_wddm_query_dependent_engine_group;
    initialization.DxgkDdiQueryEngineStatus =
        osvgpu_wddm_query_engine_status;
    initialization.DxgkDdiResetEngine = osvgpu_wddm_reset_engine_logged;
    initialization.DxgkDdiGetNodeMetadata = osvgpu_wddm_get_node_metadata;
#if OSVGPU_INTERNAL_GPUMMU
    initialization.DxgkDdiGetRootPageTableSize =
        osvgpu_wddm_get_root_page_table_size;
    initialization.DxgkDdiSetRootPageTable = osvgpu_wddm_set_root_page_table;
#endif
    initialization.DxgkDdiCreateProcess = osvgpu_wddm_create_process;
    initialization.DxgkDdiDestroyProcess = osvgpu_wddm_destroy_process;
    initialization.DxgkDdiCalibrateGpuClock =
        osvgpu_wddm_calibrate_gpu_clock;
    initialization.DxgkDdiSetStablePowerState =
        osvgpu_wddm_set_stable_power_state;
    initialization.DxgkDdiSetPowerComponentFState =
        osvgpu_wddm_set_power_component_fstate;
    initialization.DxgkDdiPowerRuntimeControlRequest =
        osvgpu_wddm_power_runtime_control_request;
    initialization.DxgkDdiCreateDevice = osvgpu_wddm_create_device;
#ifdef OSVGPU_OFFLINE_PROGRAM_CALLBACK_CHECK
    initialization.DxgkDdiCreateAllocation = osvgpu_wddm_create_program_allocation;
    initialization.DxgkDdiDestroyAllocation = osvgpu_wddm_destroy_program_allocation;
#else
    initialization.DxgkDdiCreateAllocation = osvgpu_wddm_create_allocation;
    initialization.DxgkDdiDestroyAllocation = osvgpu_wddm_destroy_allocation;
#endif
    initialization.DxgkDdiDescribeAllocation = osvgpu_wddm_describe_allocation;
    initialization.DxgkDdiDestroyDevice = osvgpu_wddm_destroy_device;
    initialization.DxgkDdiOpenAllocation = osvgpu_wddm_open_allocation;
    initialization.DxgkDdiCloseAllocation = osvgpu_wddm_close_allocation;
    initialization.DxgkDdiCreateContext = osvgpu_wddm_create_context;
    initialization.DxgkDdiDestroyContext = osvgpu_wddm_destroy_context;
    /* DMA numbering (#201) outermost; with OSVGPU_INTERNAL_SHARED_MAP_TRACE
       the #96 shared-map counters run inside it (osvgpu_wddm_render_tracked). */
    initialization.DxgkDdiRender = osvgpu_wddm_render_tracked;
    initialization.DxgkDdiPresent = osvgpu_wddm_present_tracked;
    initialization.DxgkDdiIsSupportedVidPn = osvgpu_wddm_is_supported_vidpn;
    initialization.DxgkDdiRecommendFunctionalVidPn =
        osvgpu_wddm_recommend_functional_vidpn;
    initialization.DxgkDdiEnumVidPnCofuncModality =
        osvgpu_wddm_enum_vidpn_cofunc_modality;
    initialization.DxgkDdiSetVidPnSourceVisibility =
        osvgpu_wddm_set_vidpn_source_visibility;
    initialization.DxgkDdiSetVidPnSourceAddress =
        osvgpu_wddm_set_vidpn_source_address;
    initialization.DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay3 =
        osvgpu_wddm_set_source_address_mpo3;
    initialization.DxgkDdiCommitVidPn = osvgpu_wddm_commit_vidpn;
#if OSVGPU_INTERNAL_HDR_SCANOUT
    initialization.DxgkDdiSetTargetAdjustedColorimetry = osvgpu_wddm_set_target_colorimetry;
#endif
    initialization.DxgkDdiUpdateActiveVidPnPresentPath =
        osvgpu_wddm_update_active_vidpn_present_path;
    initialization.DxgkDdiRecommendMonitorModes =
        osvgpu_wddm_recommend_monitor_modes;
#if DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_1
    initialization.DxgkDdiUpdateMonitorLinkInfo =
        osvgpu_wddm_update_monitor_link_info;
#endif
    initialization.DxgkDdiGetScanLine = osvgpu_wddm_get_scanline;
    initialization.DxgkDdiControlInterrupt =
        osvgpu_wddm_control_interrupt;
    initialization.DxgkDdiSetPalette = osvgpu_wddm_set_palette;
    initialization.DxgkDdiSetPointerPosition =
        osvgpu_wddm_set_pointer_position;
    initialization.DxgkDdiSetPointerShape = osvgpu_wddm_set_pointer_shape;
    initialization.DxgkDdiQueryVidPnHWCapability =
        osvgpu_wddm_query_vidpn_hw_capability;
    initialization.DxgkDdiStopDeviceAndReleasePostDisplayOwnership =
        osvgpu_wddm_stop_and_release_post_display_logged;
    initialization.DxgkDdiSystemDisplayEnable =
        osvgpu_wddm_system_display_enable;
    initialization.DxgkDdiSystemDisplayWrite =
        osvgpu_wddm_system_display_write;
    osvgpu_wddm_record_qword(L"ModeFailureCountTrace", 0);
    osvgpu_wddm_record_qword(L"ModeFirstFailureTagTrace", 0);
    osvgpu_wddm_record_qword(L"ModeFirstFailureStatusTrace", 0);
#ifdef OSVGPU_OFFLINE_PROGRAM_CALLBACK_CHECK
    /* Compile-check the DDI table, but never register the offline callbacks
     * with VidMm before their output allocation policy is established. */
    return STATUS_NOT_SUPPORTED;
#else
    LARGE_INTEGER time;
    KeQuerySystemTimePrecise(&time);
    osvgpu_wddm_record_qword(L"DriverEntryTime100nsTrace", (ULONGLONG)time.QuadPart);
    const NTSTATUS status = DxgkInitialize(driver_object, registry_path, &initialization);
    osvgpu_wddm_record_qword(L"DriverEntryStatusTrace", (ULONG)status);
    return status;
#endif
}
