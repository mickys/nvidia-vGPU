/*
 * Experimental D3D10 UMD for the OSVGPU WDDM miniport.
 *
 * The first hardware operation is intentionally small: a single-sample,
 * linear RGBA8 texture can be allocated, cleared through WDDM Render/Submit,
 * copied to a staging texture, and mapped for readback. Byte buffers also
 * support initial uploads, default updates and dynamic/staging maps. The
 * experimental resource-free VS/PS Draw path constructs allocation-index
 * packets; hardware execution and general pipeline support remain unverified.
 */
#ifndef OSVGPU_INTERNAL_D3D11_FL11
#define OSVGPU_INTERNAL_D3D11_FL11 0
#endif
#define WIN32_LEAN_AND_MEAN
#include "osvgpu/interop_backing.h"
#include <windows.h>
#include <evntprov.h>
#include <wchar.h>
#ifdef OSVGPU_WOW64_UMD
#include <d3d10umddi.h>
#else
#include <d3d12umddi.h>
#endif
#include <string.h>
#include <stdio.h>
#include <math.h>

#include "osvgpu/escape.h"
#include "osvgpu/umd_protocol.h"
#include "osvgpu/wire.h"
#include "osvgpu/shader.h"
#include "osvgpu/compiler.h"
#include "osvgpu/draw.h"
#include "osvgpu/spirv_graphics.h"
#include "osvgpu/texture.h"
#include "osvgpu/video_layout.h"
_Static_assert(D3D10_SB_OPCODE_CUSTOMDATA == 53, "SM4 custom-data opcode ABI");
_Static_assert(D3D10_SB_TOKENIZED_PROGRAM_TYPE_MASK == 0xffff0000u, "SM4 stage ABI");

#ifndef OSVGPU_ENABLE_D3D10_CLEAR
#define OSVGPU_ENABLE_D3D10_CLEAR 0
#endif
#ifndef OSVGPU_INTERNAL_STREAM_OUTPUT
#define OSVGPU_INTERNAL_STREAM_OUTPUT 0
#endif
#ifndef OSVGPU_INTERNAL_GEOMETRY_DRAW
#define OSVGPU_INTERNAL_GEOMETRY_DRAW 0
#endif
#ifndef OSVGPU_DDI_TRACE
#define OSVGPU_DDI_TRACE 0
#endif

/* Dedicated ETW provider for opt-in, app-process presentation records. */
static const GUID osvgpu_present_provider =
    {0x922f7743, 0xa85b, 0x4eb7, {0x8e, 0xed, 0x91, 0x86, 0x18, 0xc4, 0x60, 0x65}};
static INIT_ONCE osvgpu_present_trace_once = INIT_ONCE_STATIC_INIT;
static REGHANDLE osvgpu_present_trace_handle;

static BOOL CALLBACK osvgpu_register_present_trace(PINIT_ONCE once, PVOID arg, PVOID *context)
{
    (void)once;
    (void)arg;
    (void)context;
    (void)EventRegister(&osvgpu_present_provider, NULL, NULL, &osvgpu_present_trace_handle);
    return TRUE;
}

/* What the driver drops or fails without being able to tell the application why:
 * a draw it cannot express, and a shader it cannot compile. In every build, each
 * such site writes one line to the debugger and one event from this provider
 * when its count in the process is 1, 2, 4, 8 and so on. The provider is
 * registered by the first report. */
static const GUID osvgpu_report_provider =
    {0xbf351d43, 0x6f0d, 0x405a, {0x93, 0x55, 0xfa, 0x1f, 0x39, 0x0d, 0xd3, 0xc9}};
static INIT_ONCE osvgpu_report_once = INIT_ONCE_STATIC_INIT;
static REGHANDLE osvgpu_report_handle;

static BOOL CALLBACK osvgpu_register_report(PINIT_ONCE once, PVOID arg, PVOID *context)
{
    (void)once;
    (void)arg;
    (void)context;
    (void)EventRegister(&osvgpu_report_provider, NULL, NULL, &osvgpu_report_handle);
    return TRUE;
}

#define OSVGPU_REPORT_SITES 128u
#define OSVGPU_REPORT_DRAW 0x10000000
#define OSVGPU_REPORT_SHADER 0x20000000
static struct { volatile LONG key, count; } osvgpu_report_sites[OSVGPU_REPORT_SITES];

/* How often this site has been hit, or 0 if the table has no room for it. */
static LONG osvgpu_report_count(LONG key)
{
    for (UINT i = 0; i < OSVGPU_REPORT_SITES; ++i) {
        const UINT slot = ((UINT)key + i) % OSVGPU_REPORT_SITES;
        const LONG found = InterlockedCompareExchange(&osvgpu_report_sites[slot].key, key, 0);
        if (!found || found == key)
            return InterlockedIncrement(&osvgpu_report_sites[slot].count);
    }
    return 0;
}

static void osvgpu_report_line(const char *line)
{
    WCHAR wide[256];
    OutputDebugStringA(line);
    InitOnceExecuteOnce(&osvgpu_report_once, osvgpu_register_report, NULL, NULL);
    if (osvgpu_report_handle &&
        MultiByteToWideChar(CP_UTF8, 0, line, -1, wide, ARRAYSIZE(wide)))
        (void)EventWriteString(osvgpu_report_handle, 3, 0, wide);
}

/* source_line is the check in osvgpu_umd_draw.inc that refused the draw, or 0
 * when the refusal came from somewhere without one. */
static void osvgpu_report_dropped_draw(unsigned source_line, const char *reason, HRESULT status)
{
    const LONG count = osvgpu_report_count(OSVGPU_REPORT_DRAW | (LONG)source_line);
    char line[200];
    if (!count || (count & (count - 1))) return;
    _snprintf(line, sizeof(line) - 1,
        "osvgpu: dropped draw site=osvgpu_umd_draw.inc:%u status=0x%08lx count=%ld%s%s\n",
        source_line, (unsigned long)status, (long)count,
        reason ? " reason=" : "", reason ? reason : "");
    line[sizeof(line) - 1] = '\0';
    osvgpu_report_line(line);
}

static void osvgpu_report_failed_shader(unsigned stage, HRESULT cause)
{
    const LONG count = osvgpu_report_count(
        OSVGPU_REPORT_SHADER | (LONG)((stage & 0xfu) << 20) | (LONG)((ULONG)cause & 0xfffffu));
    char line[200];
    if (!count || (count & (count - 1))) return;
    _snprintf(line, sizeof(line) - 1,
        "osvgpu: shader not created stage=%u status=0x%08lx count=%ld\n",
        stage, (unsigned long)cause, (long)count);
    line[sizeof(line) - 1] = '\0';
    osvgpu_report_line(line);
}

#if OSVGPU_DDI_TRACE

/* The GPU process may be unable to open the legacy file trace. ETW records
 * the process and thread in the event header without a writable log path. */
static const GUID osvgpu_ddi_provider =
    {0xe8ee0453, 0x1648, 0x43f0, {0x8c, 0x79, 0x28, 0x57, 0x76, 0x02, 0xa9, 0x0c}};
static INIT_ONCE osvgpu_ddi_trace_once = INIT_ONCE_STATIC_INIT;
static REGHANDLE osvgpu_ddi_trace_handle;

static BOOL CALLBACK osvgpu_register_ddi_trace(PINIT_ONCE once, PVOID arg, PVOID *context)
{
    (void)once;
    (void)arg;
    (void)context;
    (void)EventRegister(&osvgpu_ddi_provider, NULL, NULL, &osvgpu_ddi_trace_handle);
    return TRUE;
}

static void osvgpu_trace_ddi(const char *message, DWORD length)
{
    InitOnceExecuteOnce(&osvgpu_ddi_trace_once, osvgpu_register_ddi_trace, NULL, NULL);
    if (osvgpu_ddi_trace_handle != 0 && EventProviderEnabled(osvgpu_ddi_trace_handle, 4, 0)) {
        WCHAR wide[256];
        int count = MultiByteToWideChar(CP_UTF8, 0, message, length, wide, ARRAYSIZE(wide) - 1);
        if (count > 0) {
            wide[count] = L'\0';
            if (EventWriteString(osvgpu_ddi_trace_handle, 4, 0, wide) == ERROR_SUCCESS)
                return;
        }
    }
    /* The legacy log when ETW is off, its folder made if missing (card #29). With
     * osvgpu\trace there, a process writes <exe>-<pid>.log (logon_ddi_trace.py). */
    (void)CreateDirectoryA("C:\\ProgramData\\osvgpu", NULL);
    char path[MAX_PATH * 2] = "C:\\ProgramData\\osvgpu\\umd-ddi-trace.txt";
    const DWORD directory = GetFileAttributesA("C:\\ProgramData\\osvgpu\\trace");
    if (directory != INVALID_FILE_ATTRIBUTES && (directory & FILE_ATTRIBUTE_DIRECTORY)) {
        char exe[MAX_PATH] = "";
        const DWORD got = GetModuleFileNameA(NULL, exe, sizeof(exe) - 1);
        const char *name = got ? strrchr(exe, '\\') : NULL;
        _snprintf(path, sizeof(path) - 1, "C:\\ProgramData\\osvgpu\\trace\\%s-%lu.log",
            name ? name + 1 : "unknown", (unsigned long)GetCurrentProcessId());
        path[sizeof(path) - 1] = '\0';
    }
    HANDLE file = CreateFileA(path,
        FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
        OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file != INVALID_HANDLE_VALUE) {
        DWORD written;
        (void)WriteFile(file, message, length, &written, NULL);
        CloseHandle(file);
    }
}

static void osvgpu_trace_format(UINT format)
{
    static const char digits[] = "0123456789abcdef";
    char line[] = "CheckFormatSupport format=0x00000000\r\n";
    UINT i;
    for (i = 0; i < 8; ++i)
        line[28 + i] = digits[(format >> ((7u - i) * 4u)) & 0xfu];
    osvgpu_trace_ddi(line, sizeof(line) - 1);
}

static void osvgpu_trace_status(const char *label, HRESULT status)
{
    static const char digits[] = "0123456789abcdef";
    char line[352];
    DWORD n = 0;
    DWORD i;
    while (n < sizeof(line) - 32 && label[n] != '\0') {
        line[n] = label[n];
        ++n;
    }
    line[n++] = ' ';
    line[n++] = '0';
    line[n++] = 'x';
    for (i = 0; i < 8; ++i)
        line[n++] = digits[((UINT)status >> ((7u - i) * 4u)) & 0xfu];
    const char pid_label[] = " PID=0x";
    for (i = 0; i < sizeof(pid_label)-1; ++i) line[n++] = pid_label[i];
    DWORD pid = GetCurrentProcessId();
    for (i = 0; i < 8; ++i)
        line[n++] = digits[(pid >> ((7u - i) * 4u)) & 0xfu];
    line[n++] = '\r';
    line[n++] = '\n';
    osvgpu_trace_ddi(line, n);
}

/* "label word word ...", hex, for descriptors worth recording. */
static void osvgpu_trace_words(const char *label, const UINT *words, UINT count)
{
    static const char digits[] = "0123456789abcdef";
    char line[220];
    DWORD n = 0;
    while (label[n] != '\0' && n < 32) {
        line[n] = label[n];
        ++n;
    }
    for (UINT w = 0; w < count && n + 11 < sizeof(line); ++w) {
        line[n++] = ' ';
        for (UINT i = 0; i < 8; ++i)
            line[n++] = digits[(words[w] >> ((7u - i) * 4u)) & 0xfu];
    }
    const char pid_label[] = " PID=0x";
    const DWORD pid = GetCurrentProcessId();
    if (n + 16 < sizeof(line)) {
        memcpy(line + n, pid_label, sizeof(pid_label) - 1);
        n += sizeof(pid_label) - 1;
        for (UINT i = 0; i < 8; ++i)
            line[n++] = digits[(pid >> ((7u - i) * 4u)) & 0xfu];
    }
    line[n++] = '\r';
    line[n++] = '\n';
    osvgpu_trace_ddi(line, n);
}

void osvgpu_d3d9_trace(const char *label, const UINT *words, UINT count)
{
    osvgpu_trace_words(label, words, count);
}

/* A refused CalcPrivate*Size reaches the application as E_OUTOFMEMORY with no
 * pfnSetErrorCb, so the trace names the refusing source line. */
static SIZE_T osvgpu_refused_size_at(const char *file, int source_line)
{
    char label[70];
    const char *name = file;
    for (; *file; ++file)
        if (*file == '/' || *file == '\\') name = file + 1;
    _snprintf(label, sizeof(label) - 1, "Refused size %s line", name);
    label[sizeof(label) - 1] = '\0';
    osvgpu_trace_status(label, (HRESULT)source_line);
    return (SIZE_T)-1;
}
#define OSVGPU_REFUSED_SIZE osvgpu_refused_size_at(__FILE__, __LINE__)

/* Every error the driver hands the runtime goes through pfnSetErrorCb; a
 * removed device in DWM or a shell process starts here. The caller is logged
 * as an offset into this DLL (resolve it with addr2line on the trace build). */
extern IMAGE_DOS_HEADER __ImageBase;
static D3D10DDI_CORELAYER_DEVICECALLBACKS osvgpu_traced_core;
static PFND3D10DDI_SETERROR_CB osvgpu_runtime_set_error;

static VOID APIENTRY osvgpu_traced_set_error(D3D10DDI_HRTCORELAYER core, HRESULT status)
{
    const UINT_PTR caller = (UINT_PTR)__builtin_return_address(0) - (UINT_PTR)&__ImageBase;
    osvgpu_trace_status("SetErrorCb status", status);
    osvgpu_trace_status("SetErrorCb caller", (HRESULT)(UINT)caller);
    osvgpu_runtime_set_error(core, status);
}
#else
#define OSVGPU_REFUSED_SIZE ((SIZE_T)-1)
#endif

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, LPVOID reserved)
{
    (void)module;
    if (reason == DLL_PROCESS_DETACH && reserved == NULL) {
        if (osvgpu_present_trace_handle != 0)
            (void)EventUnregister(osvgpu_present_trace_handle);
        if (osvgpu_report_handle != 0)
            (void)EventUnregister(osvgpu_report_handle);
#if OSVGPU_DDI_TRACE
        if (osvgpu_ddi_trace_handle != 0)
            (void)EventUnregister(osvgpu_ddi_trace_handle);
#endif
    }
    return TRUE;
}

#define OSVGPU_UMD_RESOURCE_HANDLE_MAGIC 0x55475652u
#define OSVGPU_UMD_VIEW_HANDLE_MAGIC     0x55475654u
#define OSVGPU_UMD_DEVICE_HANDLE_MAGIC   0x55475644u
#define OSVGPU_UMD_MAX_RESOURCE_BYTES OSVGPU_RESOURCE_MAX_BYTES

typedef struct osvgpu_umd_adapter {
    D3D10DDI_HRTADAPTER runtime_adapter;
    UINT interface_version;
    UINT runtime_version;
    osvgpu_umd_adapter_info adapter_info;
    UINT features4;
} osvgpu_umd_adapter;

typedef struct osvgpu_umd_resource osvgpu_umd_resource;
typedef struct osvgpu_umd_shader osvgpu_umd_shader;
typedef struct osvgpu_umd_layout osvgpu_umd_layout;
typedef struct osvgpu_umd_rtv osvgpu_umd_rtv;
typedef struct osvgpu_umd_dsv osvgpu_umd_dsv;
typedef struct osvgpu_umd_blend osvgpu_umd_blend;
typedef struct osvgpu_umd_depth osvgpu_umd_depth;
typedef struct osvgpu_umd_raster osvgpu_umd_raster;

typedef struct osvgpu_umd_sampler osvgpu_umd_sampler;
typedef struct osvgpu_umd_srv osvgpu_umd_srv;
typedef struct osvgpu_umd_uav osvgpu_umd_uav;
typedef struct osvgpu_umd_compute_program osvgpu_umd_compute_program;

/* The surfaces uploads into GPU-used textures pass through
 * (osvgpu_umd_upload_ring.inc): one ring for each channel order and one for
 * one-byte formats. */
#define OSVGPU_UPLOAD_SLOTS 8u
#define OSVGPU_UPLOAD_WIDTH 512u
#define OSVGPU_UPLOAD_HEIGHT 256u
typedef struct osvgpu_umd_upload_slot {
    osvgpu_umd_resource *surface;
    HANDLE retired;
    BOOL waiting; /* The event behind its last copy has not been seen. */
} osvgpu_umd_upload_slot;
typedef struct osvgpu_umd_upload_ring {
    osvgpu_umd_upload_slot slot[OSVGPU_UPLOAD_SLOTS];
    UINT next; /* The oldest copy: slots are used in turn. */
} osvgpu_umd_upload_ring;

/* Keep compute's native stage ID reserved. Compute has its own program and UAV state. */
#if OSVGPU_INTERNAL_D3D11_DDI
enum {
    OSVGPU_UMD_STAGE_HULL = OSVGPU_SHADER_COMPUTE + 1,
    OSVGPU_UMD_STAGE_DOMAIN,
    OSVGPU_UMD_GRAPHICS_STAGE_SLOTS
};
#else
#define OSVGPU_UMD_GRAPHICS_STAGE_SLOTS 3
#endif

#ifndef OSVGPU_INTERNAL_D3D11_COMPUTE
#define OSVGPU_INTERNAL_D3D11_COMPUTE 0
#endif
#if OSVGPU_INTERNAL_D3D11_COMPUTE && !OSVGPU_INTERNAL_D3D11_DDI
#error OSVGPU_INTERNAL_D3D11_COMPUTE needs OSVGPU_INTERNAL_D3D11_DDI
#endif

typedef struct osvgpu_umd_device {
    ULONG magic;
    osvgpu_umd_adapter *adapter;
    D3D10DDI_HRTDEVICE runtime_device;
    const D3DDDI_DEVICECALLBACKS *callbacks;
    D3D10DDI_DEVICEFUNCS *device_functions;
    D3D10DDI_HRTCORELAYER runtime_core;
    const D3D10DDI_CORELAYER_DEVICECALLBACKS *core_callbacks;
    PFNDDXGIDDI_PRESENTCB present_callback;
    HANDLE context;
    D3DKMT_HANDLE paging_queue;
    D3DKMT_HANDLE paging_sync_object;
    volatile UINT64 *paging_fence_cpu;
    void *command_buffer;
    UINT command_buffer_size;
    D3DDDI_ALLOCATIONLIST *allocation_list;
    UINT allocation_list_size;
    D3DDDI_PATCHLOCATIONLIST *patch_list;
    UINT patch_list_size;
    BOOL context_created;
    BOOL paging_queue_created;
    BOOL render_pending;
#if OSVGPU_INTERNAL_D3D11_DDI
    BOOL d3d11_viewport_draws;
#endif
    BOOL trace_present;
    BOOL gpu_color_copy;
    BOOL flip_copy; /* Flip primaries are copied by the 2D engine. */
    BOOL direct_upload; /* CPU access without LockCb: osvgpu_cpu_owned. */
    BOOL flip_wait; /* A flip of a primary waits for its 2D-engine writes here. */
    UINT64 gpu_copies; /* 2D-engine copy packets submitted. */
    BOOL batched_color_copy;
    BOOL flip_primaries;
    UINT pending_command_bytes, pending_allocations;
    osvgpu_umd_blend *blend_state;
    osvgpu_umd_depth *depth_state;
    osvgpu_umd_raster *raster_state;
    FLOAT blend_factor[4];
    UINT sample_mask, stencil_ref;
    osvgpu_umd_layout *input_layout;
    osvgpu_umd_srv *srv_list;
    osvgpu_umd_uav *uav_list;
    osvgpu_umd_uav *cs_uavs[8];
    BOOL fl11_trial_device;
    osvgpu_umd_compute_program *cs_program;
    BOOL qualify_compute_prepare;
    BOOL public_compute;
#if OSVGPU_INTERNAL_D3D11_COMPUTE
    BOOL compute_bound;
    osvgpu_umd_compute_program *compute_programs;
    osvgpu_umd_uav *compute_uavs[8];
    int (*compile_compute)(const UINT *, UINT, struct osvgpu_spirv_compute_profile *,
        char *, UINT);
#endif
    osvgpu_umd_srv *shader_resources[OSVGPU_UMD_GRAPHICS_STAGE_SLOTS][128];
    osvgpu_umd_sampler *samplers[OSVGPU_UMD_GRAPHICS_STAGE_SLOTS][16];
    osvgpu_umd_resource *stream_outputs[4];
    UINT stream_output_offsets[4];
    osvgpu_umd_resource *vertex_buffers[32];
    UINT vertex_strides[32], vertex_offsets[32];
    osvgpu_umd_resource *index_buffer;
    DXGI_FORMAT index_format;
    UINT index_offset;
    osvgpu_umd_resource *constant_buffers[OSVGPU_UMD_GRAPHICS_STAGE_SLOTS][OSVGPU_DRAW_CBUF_SLOTS];
    struct osvgpu_umd_event_query *active_queries;
    osvgpu_umd_resource *query_report;
    HRESULT query_report_status;
    UINT timestamp_marker;
    UINT64 last_timestamp, timestamp_epoch;
    BOOL predicate_skip;
    UINT text_filter_width, text_filter_height;
    osvgpu_umd_resource *zero_cbuf;
    HRESULT zero_cbuf_status;
    osvgpu_umd_upload_ring upload_rings[3];
    /* Stands in for an empty Texture2D slot that a shader reads. */
    D3D10_DDI_PRIMITIVE_TOPOLOGY topology;
    D3D10_DDI_VIEWPORT viewports[16];
    D3D10_DDI_RECT scissors[16];
    UINT viewport_count, scissor_count;
    osvgpu_umd_rtv *render_targets[8], *rtv_list;
    UINT render_target_count;
    osvgpu_umd_dsv *depth_view, *depth_views;
    BOOL depth_4x_bind_rejected;
    /* Draws dropped because the driver cannot express them. */
    UINT refused_draws;
    /* The check that refused the draw being built, for its report. */
    unsigned refusal_line;
    const char *refusal_reason;
    /* Submissions made, and how many of them are known to have retired. */
    UINT64 submitted_serial, retired_serial;
    /* Backing pages of destroyed allocations, waiting for that work. */
    struct osvgpu_umd_deferred *deferred_head, *deferred_tail;
    UINT deferred_count;
    SIZE_T deferred_bytes;
    DWORD deferred_drain_ms; /* Zero: the default. */
    BOOL retirement_lost; /* A retirement event could not be queued. */
    osvgpu_umd_shader *shaders[OSVGPU_UMD_GRAPHICS_STAGE_SLOTS];
    osvgpu_umd_shader *shader_list;
    BOOL qualify_rgba8_4x;
#ifdef OSVGPU_WOW64_UMD
    BOOL wow64_draw_receipts;
#endif
    HMODULE compiler_module;
    BOOL compiler_attempted;
    HRESULT compiler_status;
    osvgpu_compiler_compile_fn compile_native;
    osvgpu_compiler_compile_array_fn compile_array;
    osvgpu_compiler_compile_cube_fn compile_cube;
    osvgpu_compiler_compile_1d_fn compile_1d;
    osvgpu_compiler_free_fn free_native;
    volatile HRESULT last_error;
#if OSVGPU_INTERNAL_GEOMETRY_DRAW
    /* Keep the common prefix identical for loaded-DLL callback tests. */
    BOOL qualify_geometry_draw;
    BOOL geometry_receipts;
#endif
#if OSVGPU_INTERNAL_SPIRV_SUBMIT
    BOOL qualify_spirv;
    UINT64 spirv_device_id;
    UINT64 spirv_receipt_thread;
    BOOL spirv_receipt_ambiguous;
    struct osvgpu_umd_device *spirv_receipt_next;
    osvgpu_umd_shader *spirv_programs;
#endif
} osvgpu_umd_device;

struct osvgpu_umd_srv {
    osvgpu_umd_device *device;
    osvgpu_umd_resource *resource;
    osvgpu_umd_srv *next;
    DXGI_FORMAT format;
    UINT first_element, element_count;
    UINT first_mip, mip_count;
    UINT first_layer, layer_count;
    D3D10DDIRESOURCE_TYPE dimension;
};

struct osvgpu_umd_uav {
    osvgpu_umd_device *device;
    osvgpu_umd_resource *resource;
    osvgpu_umd_uav *next;
    DXGI_FORMAT format;
    UINT first_element, element_count;
};

struct osvgpu_umd_sampler {
    osvgpu_umd_device *device;
    D3D10_DDI_SAMPLER_DESC desc;
    struct osvgpu_texture_sampler packet;
    BOOL packet_supported;
};

enum osvgpu_pitch_origin {
    OSVGPU_PITCH_UNKNOWN,
    OSVGPU_PITCH_CREATE,
    OSVGPU_PITCH_OPEN_UMD,
    OSVGPU_PITCH_OPEN_STANDARD,
    OSVGPU_PITCH_OPEN_PRIMARY
};

struct osvgpu_umd_resource {
    ULONG magic;
    osvgpu_umd_device *device;
    D3D10DDI_HRTRESOURCE runtime_resource;
    osvgpu_umd_resource *tiled_render_backing[OSVGPU_MAX_MIP_LEVELS];
    osvgpu_umd_resource_desc desc;
    enum osvgpu_pitch_origin pitch_origin;
    D3DKMT_HANDLE kernel_resource;
    D3DKMT_HANDLE allocation;
    void *pixels;
    UINT usage;
    UINT bind_flags;
    UINT so_vertices;
    UINT so_end; /* Next byte for APPEND_ALIGNED_ELEMENT stream-output binding. */
    UINT map_flags;
    UINT misc_flags;
    FLOAT resource_min_lod;
    UINT format;
#if OSVGPU_INTERNAL_PLANE_VIEWS
    BOOL plane_storage;
#endif
    BOOL texture_1d;
    BOOL presentable;
    BOOL auto_mips;
    BOOL allocated;
    UINT mapped; /* Bit per mapped subresource. */
    BOOL dynamic_discard_locked;
    UINT structured_stride;
    UINT linear_mip_count;
    UINT linear_array_size;
    void *staging_map_base;
    D3DKMT_HANDLE map_allocation;
    BOOL resident;
    BOOL residency_reference;
    UINT64 pending_paging_fence;
    BOOL gpu_copy_written;
    UINT so_filled; /* Keep resource private storage stable across stream-output builds. */
    BOOL stencil_snapshot_valid;
    struct osvgpu_umd_rename *rename; /* Further backings of a CPU-written buffer. */
    BOOL gpu_referenced; /* A submission may read the current backing. */
    BOOL scanout_primary; /* A miniport-described flip primary: linear, its own pages. */
    BOOL map_direct;     /* Mapped through the driver's pointer, without LockCb. */
};

#if OSVGPU_DDI_TRACE
/* A copy (1), update (2) or DXGI Blt (3) whose destination came from
 * OpenResource: operation, pitch origin, allocation, width, height, and whether
 * a copy packet was queued (the 2D engine or the upload ring) while it ran.
 * 0 means the CPU wrote it under the lock, or nothing was written. A Blt, with
 * or without Resolve, is logged on entry, before it is checked, and always says
 * 0. Not logged: Map, GenerateMips, ResolveSubresource, the CPU's unordered
 * access view clears, and the GPU's draws and clears. */
static void osvgpu_trace_opened_write(UINT operation,
    const osvgpu_umd_resource *resource, UINT width, UINT height, BOOL queued)
{
    if (!resource || (resource->pitch_origin != OSVGPU_PITCH_OPEN_UMD &&
            resource->pitch_origin != OSVGPU_PITCH_OPEN_STANDARD &&
            resource->pitch_origin != OSVGPU_PITCH_OPEN_PRIMARY))
        return;
    const UINT words[] = {operation, (UINT)resource->pitch_origin,
        (UINT)resource->allocation, width, height, (UINT)queued};
    osvgpu_trace_words("OpenedWrite", words, ARRAYSIZE(words));
}
#endif

struct osvgpu_umd_rtv {
    ULONG magic;
    osvgpu_umd_resource *resource;
    osvgpu_umd_rtv *next;
    UINT mip, layer;
    UINT format;
};

struct osvgpu_umd_dsv {
    osvgpu_umd_resource *resource;
    osvgpu_umd_dsv *next;
};

#if OSVGPU_INTERNAL_D3D9_HAL
/* Another UMD's linear BGRA8 surface seen as B8G8R8X8: what DWM asks for a
 * D3D9 flip chain's X8R8G8B8 back buffer, which the D3D9 side describes as
 * BGRA8 (cards #210, #269). */
static BOOL osvgpu_opaque_view_of_shared(const osvgpu_umd_resource *resource, UINT format)
{
    return format == OSVGPU_DXGI_FORMAT_BGRX8_UNORM &&
        resource->pitch_origin == OSVGPU_PITCH_OPEN_UMD && !resource->desc.flags &&
        resource->desc.format == OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM &&
        resource->format == OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM;
}
#endif

static BOOL osvgpu_color_view_compatible(const osvgpu_umd_resource *resource,
    UINT format, BOOL rtv)
{
#if OSVGPU_INTERNAL_D3D9_HAL
    if (osvgpu_opaque_view_of_shared(resource, format))
        return !rtv;
#endif
    if (format == OSVGPU_DXGI_FORMAT_RGBA32_FLOAT)
        return !rtv && resource->format == format && resource->desc.format == format;
    if ((!osvgpu_color_texel_bytes(format) && !osvgpu_rgba8_is_srgb(format)) ||
        osvgpu_rgba8_storage_format(format) != resource->desc.format)
        return FALSE;
    return resource->format == format ||
        resource->format == OSVGPU_DXGI_FORMAT_RGBA8_TYPELESS ||
        resource->format == OSVGPU_DXGI_FORMAT_BGRA8_TYPELESS ||
        (rtv && resource->presentable && resource->format == resource->desc.format &&
         osvgpu_rgba8_is_srgb(format));
}

static double osvgpu_srgb_to_linear(double value)
{
    return value <= 0.04045 ? value / 12.92 : pow((value + 0.055) / 1.055, 2.4);
}

static double osvgpu_linear_to_srgb(double value)
{
    if (!(value > 0.0)) return 0.0;
    if (value >= 1.0) return 1.0;
    return value <= 0.0031308 ? value * 12.92 : 1.055 * pow(value, 1.0 / 2.4) - 0.055;
}

/* A sampler's BORDER colour as the draw packet carries it. */
static struct osvgpu_border_color osvgpu_sampler_border(
    const D3D10_DDI_SAMPLER_DESC *d)
{
    struct osvgpu_border_color color = {{0}, 0};
    if (d) {
        memcpy(color.rgba, d->BorderColor, sizeof(color.rgba));
        for (UINT i = 0; i < 3; ++i)
            color.srgb |= (UINT)(osvgpu_linear_to_srgb(d->BorderColor[i]) *
                                 255.0 + 0.5) << (8 * i);
    }
    return color;
}

static void APIENTRY osvgpu_resolve_subresource(D3D10DDI_HDEVICE,
    D3D10DDI_HRESOURCE, UINT, D3D10DDI_HRESOURCE, UINT, DXGI_FORMAT);

static void APIENTRY osvgpu_gen_mips(D3D10DDI_HDEVICE,
    D3D10DDI_HSHADERRESOURCEVIEW);
static void APIENTRY osvgpu_update_buffer(D3D10DDI_HDEVICE,
    D3D10DDI_HRESOURCE, UINT, CONST D3D10_DDI_BOX *, CONST VOID *, UINT, UINT);

static SIZE_T APIENTRY osvgpu_calc_private_resource_size(
    D3D10DDI_HDEVICE, CONST D3D10DDIARG_CREATERESOURCE *);
static void APIENTRY osvgpu_create_resource(
    D3D10DDI_HDEVICE, CONST D3D10DDIARG_CREATERESOURCE *,
    D3D10DDI_HRESOURCE, D3D10DDI_HRTRESOURCE);
static SIZE_T APIENTRY osvgpu_calc_private_opened_resource_size(
    D3D10DDI_HDEVICE, CONST D3D10DDIARG_OPENRESOURCE *);
static void APIENTRY osvgpu_open_resource(
    D3D10DDI_HDEVICE, CONST D3D10DDIARG_OPENRESOURCE *,
    D3D10DDI_HRESOURCE, D3D10DDI_HRTRESOURCE);
static void APIENTRY osvgpu_destroy_resource(
    D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE);
static SIZE_T APIENTRY osvgpu_calc_private_rtv_size(
    D3D10DDI_HDEVICE, CONST D3D10DDIARG_CREATERENDERTARGETVIEW *);
static void APIENTRY osvgpu_create_rtv(
    D3D10DDI_HDEVICE, CONST D3D10DDIARG_CREATERENDERTARGETVIEW *,
    D3D10DDI_HRENDERTARGETVIEW, D3D10DDI_HRTRENDERTARGETVIEW);
static void APIENTRY osvgpu_destroy_rtv(
    D3D10DDI_HDEVICE, D3D10DDI_HRENDERTARGETVIEW);
static void APIENTRY osvgpu_clear_rtv(
    D3D10DDI_HDEVICE, D3D10DDI_HRENDERTARGETVIEW, FLOAT[4]);
static void APIENTRY osvgpu_set_render_targets(
    D3D10DDI_HDEVICE, CONST D3D10DDI_HRENDERTARGETVIEW *, UINT, UINT,
    D3D10DDI_HDEPTHSTENCILVIEW);
static void APIENTRY osvgpu_copy_resource(
    D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE, D3D10DDI_HRESOURCE);
static void APIENTRY osvgpu_copy_region(D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE,
    UINT, UINT, UINT, UINT, D3D10DDI_HRESOURCE, UINT, const D3D10_DDI_BOX *);
static void APIENTRY osvgpu_resource_map(
    D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE, UINT, D3D10_DDI_MAP, UINT,
    D3D10DDI_MAPPED_SUBRESOURCE *);
static BOOL APIENTRY osvgpu_resource_is_staging_busy(
    D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE);
static void APIENTRY osvgpu_dynamic_resource_map_discard(
    D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE, UINT, D3D10_DDI_MAP, UINT,
    D3D10DDI_MAPPED_SUBRESOURCE *);
static void APIENTRY osvgpu_dynamic_resource_unmap(
    D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE, UINT);
static void APIENTRY osvgpu_resource_unmap(
    D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE, UINT);
static void APIENTRY osvgpu_check_format_support(
    D3D10DDI_HDEVICE, DXGI_FORMAT, UINT *);
static void APIENTRY osvgpu_check_multisample(
    D3D10DDI_HDEVICE, DXGI_FORMAT, UINT, UINT *);
static void APIENTRY osvgpu_check_counter_info(
    D3D10DDI_HDEVICE, D3D10DDI_COUNTER_INFO *);
static void APIENTRY osvgpu_check_counter(
    D3D10DDI_HDEVICE, D3D10DDI_QUERY, D3D10DDI_COUNTER_TYPE *, UINT *,
    LPSTR, UINT *, LPSTR, UINT *, LPSTR, UINT *);
static SIZE_T APIENTRY osvgpu_calc_private_blend_state_size(
    D3D10DDI_HDEVICE, CONST D3D10_DDI_BLEND_DESC *);
static void APIENTRY osvgpu_create_blend_state(
    D3D10DDI_HDEVICE, CONST D3D10_DDI_BLEND_DESC *,
    D3D10DDI_HBLENDSTATE, D3D10DDI_HRTBLENDSTATE);
static void APIENTRY osvgpu_destroy_blend_10_1_state(
    D3D10DDI_HDEVICE, D3D10DDI_HBLENDSTATE);
static SIZE_T APIENTRY osvgpu_calc_private_depth_state_size(
    D3D10DDI_HDEVICE, CONST D3D10_DDI_DEPTH_STENCIL_DESC *);
static void APIENTRY osvgpu_create_depth_state(
    D3D10DDI_HDEVICE, CONST D3D10_DDI_DEPTH_STENCIL_DESC *,
    D3D10DDI_HDEPTHSTENCILSTATE, D3D10DDI_HRTDEPTHSTENCILSTATE);
static void APIENTRY osvgpu_destroy_depth_state(
    D3D10DDI_HDEVICE, D3D10DDI_HDEPTHSTENCILSTATE);
static SIZE_T APIENTRY osvgpu_calc_private_rasterizer_state_size(
    D3D10DDI_HDEVICE, CONST D3D10_DDI_RASTERIZER_DESC *);
static void APIENTRY osvgpu_create_rasterizer_state(
    D3D10DDI_HDEVICE, CONST D3D10_DDI_RASTERIZER_DESC *,
    D3D10DDI_HRASTERIZERSTATE, D3D10DDI_HRTRASTERIZERSTATE);
static void APIENTRY osvgpu_destroy_rasterizer_state(
    D3D10DDI_HDEVICE, D3D10DDI_HRASTERIZERSTATE);
static void APIENTRY osvgpu_vs_samplers(D3D10DDI_HDEVICE,UINT,UINT,CONST D3D10DDI_HSAMPLER *);
#if OSVGPU_INTERNAL_D3D11_DDI
static void APIENTRY osvgpu_cs_samplers(D3D10DDI_HDEVICE,UINT,UINT,CONST D3D10DDI_HSAMPLER *);
static void APIENTRY osvgpu_hs_samplers(D3D10DDI_HDEVICE,UINT,UINT,CONST D3D10DDI_HSAMPLER *);
static void APIENTRY osvgpu_ds_samplers(D3D10DDI_HDEVICE,UINT,UINT,CONST D3D10DDI_HSAMPLER *);
#endif
static void APIENTRY osvgpu_gs_samplers(D3D10DDI_HDEVICE,UINT,UINT,CONST D3D10DDI_HSAMPLER *);
static SIZE_T APIENTRY osvgpu_calc_private_sampler_size(
    D3D10DDI_HDEVICE, CONST D3D10_DDI_SAMPLER_DESC *);
static void APIENTRY osvgpu_create_sampler(
    D3D10DDI_HDEVICE, CONST D3D10_DDI_SAMPLER_DESC *, D3D10DDI_HSAMPLER,
    D3D10DDI_HRTSAMPLER);
static void APIENTRY osvgpu_destroy_sampler(
    D3D10DDI_HDEVICE, D3D10DDI_HSAMPLER);
static void APIENTRY osvgpu_set_samplers(
    D3D10DDI_HDEVICE, UINT, UINT, CONST D3D10DDI_HSAMPLER *);
static void APIENTRY osvgpu_set_blend_state(
    D3D10DDI_HDEVICE, D3D10DDI_HBLENDSTATE, CONST FLOAT *, UINT);
static void APIENTRY osvgpu_set_depth_state(
    D3D10DDI_HDEVICE, D3D10DDI_HDEPTHSTENCILSTATE, UINT);
static void APIENTRY osvgpu_set_rasterizer_state(
    D3D10DDI_HDEVICE, D3D10DDI_HRASTERIZERSTATE);
static void APIENTRY osvgpu_flush(D3D10DDI_HDEVICE);
static void APIENTRY osvgpu_destroy_device(D3D10DDI_HDEVICE);
static HRESULT osvgpu_create_context(osvgpu_umd_device *);
static void osvgpu_destroy_context(osvgpu_umd_device *);
static HRESULT osvgpu_submit_pending_render(osvgpu_umd_device *);
static void osvgpu_drain_retired(osvgpu_umd_device *);

static osvgpu_umd_adapter *osvgpu_adapter_from_handle(
    D3D10DDI_HADAPTER handle)
{
    return (osvgpu_umd_adapter *)handle.pDrvPrivate;
}

static osvgpu_umd_device *osvgpu_device_from_handle(
    D3D10DDI_HDEVICE handle)
{
    osvgpu_umd_device *device =
        (osvgpu_umd_device *)handle.pDrvPrivate;
    if (device == NULL || device->magic != OSVGPU_UMD_DEVICE_HANDLE_MAGIC)
        return NULL;
    return device;
}

static HRESULT osvgpu_create_context(osvgpu_umd_device *device)
{
    D3DDDICB_CREATECONTEXT create;
    HRESULT status;

    if (device == NULL || device->callbacks == NULL ||
        device->callbacks->pfnCreateContextCb == NULL ||
        device->callbacks->pfnDestroyContextCb == NULL)
        return DXGI_ERROR_UNSUPPORTED;
    memset(&create, 0, sizeof(create));
    create.NodeOrdinal = 0;
    create.EngineAffinity = 0;
    status = device->callbacks->pfnCreateContextCb(
        device->runtime_device.handle, &create);
    if (FAILED(status))
        return status;
    if (create.hContext == NULL || create.pCommandBuffer == NULL ||
        create.CommandBufferSize < sizeof(osvgpu_wddm_command) ||
        create.pAllocationList == NULL || create.AllocationListSize == 0 ||
        create.pPatchLocationList == NULL || create.PatchLocationListSize == 0) {
        D3DDDICB_DESTROYCONTEXT destroy;
        memset(&destroy, 0, sizeof(destroy));
        destroy.hContext = create.hContext;
        if (create.hContext != NULL) {
            status = device->callbacks->pfnDestroyContextCb(
                device->runtime_device.handle, &destroy);
            if (FAILED(status))
                device->last_error = status;
        }
        return E_FAIL;
    }
    device->context = create.hContext;
    device->command_buffer = create.pCommandBuffer;
    device->command_buffer_size = create.CommandBufferSize;
    device->allocation_list = create.pAllocationList;
    device->allocation_list_size = create.AllocationListSize;
    device->patch_list = create.pPatchLocationList;
    device->patch_list_size = create.PatchLocationListSize;
    device->context_created = TRUE;
    return S_OK;
}

static void osvgpu_destroy_context(osvgpu_umd_device *device)
{
    D3DDDICB_DESTROYCONTEXT destroy;
    if (device == NULL || !device->context_created ||
        device->callbacks == NULL ||
        device->callbacks->pfnDestroyContextCb == NULL)
        return;
    memset(&destroy, 0, sizeof(destroy));
    destroy.hContext = device->context;
    device->last_error = device->callbacks->pfnDestroyContextCb(
        device->runtime_device.handle, &destroy);
    device->context_created = FALSE;
    device->context = NULL;
    device->command_buffer = NULL;
    device->allocation_list = NULL;
    device->patch_list = NULL;
}

static HRESULT osvgpu_create_paging_queue(osvgpu_umd_device *device)
{
    D3DDDICB_CREATEPAGINGQUEUE create;
    HRESULT status;
    if (device == NULL || device->callbacks == NULL ||
        device->callbacks->pfnCreatePagingQueueCb == NULL ||
        device->callbacks->pfnDestroyPagingQueueCb == NULL ||
        device->callbacks->pfnMakeResidentCb == NULL ||
        device->callbacks->pfnEvictCb == NULL ||
        device->callbacks->pfnWaitForSynchronizationObjectFromCpuCb == NULL)
        return DXGI_ERROR_UNSUPPORTED;
    memset(&create, 0, sizeof(create));
    create.Priority = D3DDDI_PAGINGQUEUE_PRIORITY_NORMAL;
    create.PhysicalAdapterIndex = 0;
    status = device->callbacks->pfnCreatePagingQueueCb(
        device->runtime_device.handle, &create);
    if (FAILED(status))
        return status;
    if (create.hPagingQueue == 0 || create.hSyncObject == 0 ||
        create.FenceValueCPUVirtualAddress == NULL) {
        if (create.hPagingQueue != 0) {
            D3DDDI_DESTROYPAGINGQUEUE destroy;
            HRESULT destroy_status;
            memset(&destroy, 0, sizeof(destroy));
            destroy.hPagingQueue = create.hPagingQueue;
            destroy_status = device->callbacks->pfnDestroyPagingQueueCb(
                device->runtime_device.handle, &destroy);
            if (FAILED(destroy_status))
                device->last_error = destroy_status;
        }
        return E_FAIL;
    }
    device->paging_queue = create.hPagingQueue;
    device->paging_sync_object = create.hSyncObject;
    device->paging_fence_cpu = (volatile UINT64 *)
        create.FenceValueCPUVirtualAddress;
    device->paging_queue_created = TRUE;
    return S_OK;
}

static void osvgpu_destroy_paging_queue(osvgpu_umd_device *device)
{
    if (device == NULL || !device->paging_queue_created ||
        device->callbacks == NULL ||
        device->callbacks->pfnDestroyPagingQueueCb == NULL)
        return;
    {
        D3DDDI_DESTROYPAGINGQUEUE destroy;
        HRESULT status;
        memset(&destroy, 0, sizeof(destroy));
        destroy.hPagingQueue = device->paging_queue;
        status = device->callbacks->pfnDestroyPagingQueueCb(
            device->runtime_device.handle, &destroy);
        if (FAILED(status))
            device->last_error = status;
    }
    device->paging_queue_created = FALSE;
    device->paging_queue = 0;
    device->paging_sync_object = 0;
    device->paging_fence_cpu = NULL;
}

static HRESULT osvgpu_make_resource_resident(osvgpu_umd_resource *resource)
{
    osvgpu_umd_device *device;
    D3DDDI_MAKERESIDENT resident;
    HRESULT status;
    if (resource == NULL || resource->device == NULL)
        return E_INVALIDARG;
    /* Every path that hands an allocation to the GPU comes through here. */
    resource->gpu_referenced = TRUE;
    if (resource->resident)
        return S_OK;
    device = resource->device;
    if (!device->paging_queue_created || device->callbacks == NULL)
        return DXGI_ERROR_UNSUPPORTED;
    if (!resource->residency_reference) {
        memset(&resident, 0, sizeof(resident));
        resident.hPagingQueue = device->paging_queue;
        resident.NumAllocations = 1;
        resident.AllocationList = &resource->allocation;
        status = device->callbacks->pfnMakeResidentCb(
            device->runtime_device.handle, &resident);
#if OSVGPU_DDI_TRACE
        osvgpu_trace_status("MakeResidentCb", status);
#endif
        if (FAILED(status) && status != E_PENDING)
            return status;
        /* E_PENDING already acquired a residency reference. A failed wait
         * must leave it available for teardown and a retry of the same fence. */
        resource->residency_reference = TRUE;
        if (resident.NumAllocations != 1)
            return E_OUTOFMEMORY;
        resource->pending_paging_fence = resident.PagingFenceValue;
        if (status != E_PENDING && !resource->pending_paging_fence) {
            resource->resident = TRUE;
            return S_OK;
        }
    }
    if (!resource->pending_paging_fence)
        return E_FAIL;
    if (!device->paging_sync_object || !device->callbacks->pfnWaitForSynchronizationObjectFromCpuCb)
        return DXGI_ERROR_UNSUPPORTED;
    D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU wait = {0};
    wait.ObjectCount = 1;
    wait.ObjectHandleArray = &device->paging_sync_object;
    wait.FenceValueArray = &resource->pending_paging_fence;
    status = device->callbacks->pfnWaitForSynchronizationObjectFromCpuCb(
        device->runtime_device.handle, &wait);
#if OSVGPU_DDI_TRACE
    osvgpu_trace_status("WaitPagingFenceCb", status);
#endif
    if (FAILED(status))
        return status;
    resource->pending_paging_fence = 0;
    resource->resident = TRUE;
    return S_OK;
}

/* RenderCb owns accepted work. Only remove a local retry that would
 * otherwise reference an allocation after its UMD owner releases it. */
static void osvgpu_cancel_render_for_allocation(osvgpu_umd_device *device,
    D3DKMT_HANDLE allocation)
{
    if (!allocation || !device->render_pending || !device->allocation_list ||
        device->pending_allocations > device->allocation_list_size)
        return;
    for (UINT i = 0; i < device->pending_allocations; ++i) {
        if (device->allocation_list[i].hAllocation != allocation)
            continue;
        device->render_pending = FALSE;
        device->pending_command_bytes = 0;
        device->pending_allocations = 0;
        return;
    }
}

/* The miniport resolves addresses while it builds the command, so it refuses a
 * command that names a shared surface VidMm has taken out of the aperture. Ask
 * for the command's allocations again and wait until they are paged in. */
static HRESULT osvgpu_reassert_residency(osvgpu_umd_device *device)
{
    D3DKMT_HANDLE handles[OSVGPU_DRAW_MAX_ALLOCATIONS + 1];
    const UINT count = device->pending_allocations;
    if (!device->paging_queue_created || count > ARRAYSIZE(handles) ||
        !device->callbacks->pfnMakeResidentCb || !device->paging_sync_object ||
        !device->callbacks->pfnWaitForSynchronizationObjectFromCpuCb)
        return DXGI_ERROR_UNSUPPORTED;
    for (UINT i = 0; i < count; ++i)
        handles[i] = device->allocation_list[i].hAllocation;
    D3DDDI_MAKERESIDENT resident = {0};
    resident.hPagingQueue = device->paging_queue;
    resident.NumAllocations = count;
    resident.AllocationList = handles;
    HRESULT status = device->callbacks->pfnMakeResidentCb(
        device->runtime_device.handle, &resident);
    if ((FAILED(status) && status != E_PENDING) || resident.NumAllocations != count)
        return FAILED(status) ? status : E_OUTOFMEMORY;
    if (!resident.PagingFenceValue)
        return S_OK;
    D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU wait = {0};
    wait.ObjectCount = 1;
    wait.ObjectHandleArray = &device->paging_sync_object;
    wait.FenceValueArray = &resident.PagingFenceValue;
    return device->callbacks->pfnWaitForSynchronizationObjectFromCpuCb(
        device->runtime_device.handle, &wait);
}

static HRESULT osvgpu_submit_pending_render(osvgpu_umd_device *device)
{
    D3DDDICB_RENDER render;
    HRESULT status;
    if (device == NULL)
        return S_OK;
    osvgpu_drain_retired(device);
    if (!device->render_pending)
        return S_OK;
    if (!device->context_created || device->context == NULL ||
        device->command_buffer == NULL ||
        !device->pending_command_bytes ||
        device->command_buffer_size < device->pending_command_bytes ||
        !device->pending_allocations ||
        device->allocation_list_size < device->pending_allocations ||
        device->allocation_list == NULL || device->allocation_list_size == 0 ||
        device->callbacks == NULL || device->callbacks->pfnRenderCb == NULL)
        return DXGI_ERROR_UNSUPPORTED;
    memset(&render, 0, sizeof(render));
    render.CommandLength = device->pending_command_bytes;
    render.CommandOffset = 0;
    render.NumAllocations = device->pending_allocations;
    render.NumPatchLocations = 0;
    render.hContext = device->context;
    ++device->submitted_serial; /* Counted even if refused. */
    status = device->callbacks->pfnRenderCb(
        device->runtime_device.handle, &render);
    if (status == E_INVALIDARG && SUCCEEDED(osvgpu_reassert_residency(device))) {
        memset(&render, 0, sizeof(render));
        render.CommandLength = device->pending_command_bytes;
        render.NumAllocations = device->pending_allocations;
        render.hContext = device->context;
        status = device->callbacks->pfnRenderCb(
            device->runtime_device.handle, &render);
    }
#if OSVGPU_DDI_TRACE
    osvgpu_trace_status("RenderCb", status);
    osvgpu_trace_status("RenderQueuedBufferCount",
        (HRESULT)render.QueuedBufferCount);
    osvgpu_trace_status("RenderNewCommandBufferSize",
        (HRESULT)render.NewCommandBufferSize);
    osvgpu_trace_status("RenderNewAllocationListSize",
        (HRESULT)render.NewAllocationListSize);
    osvgpu_trace_status("RenderNewPatchLocationListSize",
        (HRESULT)render.NewPatchLocationListSize);
#endif
    if (FAILED(status)) {
        device->last_error = status;
        return status;
    }
    if (render.pNewCommandBuffer != NULL)
        device->command_buffer = render.pNewCommandBuffer;
    if (render.NewCommandBufferSize != 0)
        device->command_buffer_size = render.NewCommandBufferSize;
    if (render.pNewAllocationList != NULL)
        device->allocation_list = render.pNewAllocationList;
    if (render.NewAllocationListSize != 0)
        device->allocation_list_size = render.NewAllocationListSize;
    if (render.pNewPatchLocationList != NULL)
        device->patch_list = render.pNewPatchLocationList;
    if (render.NewPatchLocationListSize != 0)
        device->patch_list_size = render.NewPatchLocationListSize;
    device->render_pending = FALSE;
    device->last_error = S_OK;
    return S_OK;
}

#if D3D11DDI_MINOR_HEADER_VERSION >= 1
_Static_assert(sizeof(D3D10_DDI_QUERY_DATA_PIPELINE_STATISTICS) ==
    offsetof(D3D11_DDI_QUERY_DATA_PIPELINE_STATISTICS, HSInvocations),
    "D3D10 pipeline statistics are a prefix of D3D11 statistics");
#endif

typedef struct osvgpu_umd_event_query {
    HANDLE completion;
    osvgpu_umd_device *owner;
    D3D10_DDI_QUERY_DATA_SO_STATISTICS primitives;
    BOOL failed, active;
    D3D10DDI_QUERY type;
    struct osvgpu_umd_event_query *next;
    UINT64 samples, timestamp, timestamp_epoch;
    D3D10_DDI_QUERY_DATA_TIMESTAMP_DISJOINT disjoint;
#if D3D11DDI_MINOR_HEADER_VERSION >= 1
    D3D11_DDI_QUERY_DATA_PIPELINE_STATISTICS pipeline;
#else
    D3D10_DDI_QUERY_DATA_PIPELINE_STATISTICS pipeline;
#endif
} osvgpu_umd_event_query;

static HRESULT osvgpu_allocate_internal_buffer(osvgpu_umd_resource *);
static HRESULT osvgpu_release_internal_buffer(osvgpu_umd_resource *);

static BOOL osvgpu_query_counts_samples(D3D10DDI_QUERY type)
{
    return type == D3D10DDI_QUERY_OCCLUSION || type == D3D10DDI_QUERY_OCCLUSIONPREDICATE;
}

static BOOL osvgpu_query_is_pipeline(D3D10DDI_QUERY type)
{
#if D3D11DDI_MINOR_HEADER_VERSION >= 1
    if (type == D3D11DDI_QUERY_PIPELINESTATS) return TRUE;
#endif
    return type == D3D10DDI_QUERY_PIPELINESTATS;
}

static BOOL osvgpu_query_is_so_stats(D3D10DDI_QUERY type)
{
#if D3D11DDI_MINOR_HEADER_VERSION >= 1
    if (type >= D3D11DDI_QUERY_STREAMOUTPUTSTATS_STREAM0 &&
        type <= D3D11DDI_QUERY_STREAMOUTPUTSTATS_STREAM3) return TRUE;
#endif
    return type == D3D10DDI_QUERY_STREAMOUTPUTSTATS;
}

static BOOL osvgpu_query_is_overflow(D3D10DDI_QUERY type)
{
    return type == D3D10DDI_QUERY_STREAMOVERFLOWPREDICATE ||
        type == D3D11DDI_QUERY_STREAMOVERFLOWPREDICATE_STREAM0;
}

static void osvgpu_record_so_counts(osvgpu_umd_device *device, UINT64 needed, UINT64 written)
{
    for (osvgpu_umd_event_query *q = device->active_queries; q; q = q->next) {
        if (q->type == D3D10DDI_QUERY_STREAMOUTPUTSTATS ||
            q->type == D3D11DDI_QUERY_STREAMOUTPUTSTATS_STREAM0) {
            q->primitives.NumPrimitivesWritten += written;
            q->primitives.PrimitivesStorageNeeded += needed;
        } else if (osvgpu_query_is_overflow(q->type) && needed > written) {
            q->samples = 1;
        }
    }
}

static HRESULT osvgpu_ensure_query_report(osvgpu_umd_device *device)
{
    if (device->query_report) return device->query_report_status;
    if (!device->callbacks->pfnAllocateCb || !device->callbacks->pfnDeallocateCb ||
        !device->callbacks->pfnLockCb || !device->callbacks->pfnUnlockCb)
        return DXGI_ERROR_UNSUPPORTED;
    osvgpu_umd_resource *report = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*report));
    if (!report) return E_OUTOFMEMORY;
    report->pixels = VirtualAlloc(NULL, OSVGPU_PAGE_BYTES, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!report->pixels) {
        HeapFree(GetProcessHeap(), 0, report);
        return E_OUTOFMEMORY;
    }
    report->device = device;
    report->magic = OSVGPU_UMD_RESOURCE_HANDLE_MAGIC;
    report->desc = (osvgpu_umd_resource_desc){
        .magic = OSVGPU_UMD_RESOURCE_MAGIC, .version = OSVGPU_UMD_RESOURCE_VERSION,
        .size = sizeof(report->desc), .flags = OSVGPU_UMD_RESOURCE_BUFFER,
        .width = OSVGPU_PAGE_BYTES, .pitch = OSVGPU_PAGE_BYTES, .height = 1,
        .allocation_bytes = OSVGPU_PAGE_BYTES, .user_address = (UINT64)(ULONG_PTR)report->pixels,
    };
    device->query_report = report; /* Keep ownership on uncertain allocation failures. */
    device->query_report_status = osvgpu_allocate_internal_buffer(report);
    return device->query_report_status;
}

/* LOCK waits for the allocation's GPU writer before returning its contents.
 * This intentionally serializes counted draws and timestamps on this context. */
static HRESULT osvgpu_read_query_report(osvgpu_umd_device *device, void *data, SIZE_T bytes)
{
    D3DDDICB_LOCK lock = {0};
    lock.hAllocation = device->query_report->allocation;
    lock.Flags.LockEntire = TRUE;
    lock.Flags.ReadOnly = TRUE;
    HRESULT status = device->callbacks->pfnLockCb(device->runtime_device.handle, &lock);
    if (FAILED(status)) return status;
    if (lock.pData) memcpy(data, lock.pData, bytes);
    D3DDDICB_UNLOCK unlock = {0};
    unlock.NumAllocations = 1;
    unlock.phAllocations = &lock.hAllocation;
    status = device->callbacks->pfnUnlockCb(device->runtime_device.handle, &unlock);
    return FAILED(status) ? status : lock.pData ? S_OK : E_FAIL;
}

static void osvgpu_unlink_query(osvgpu_umd_device *device, osvgpu_umd_event_query *query)
{
    if (!query->active) return;
    osvgpu_umd_event_query **link = &device->active_queries;
    while (*link && *link != query) link = &(*link)->next;
    if (*link) *link = query->next;
    query->next = NULL;
    query->active = FALSE;
}

static HRESULT osvgpu_read_gpu_timestamp(osvgpu_umd_device *device, UINT64 *time)
{
    HRESULT status = osvgpu_submit_pending_render(device);
    if (FAILED(status)) return status;
    osvgpu_umd_resource *report = device->query_report;
    const UINT marker = ++device->timestamp_marker;
    if (!device->context_created || !device->command_buffer ||
        device->command_buffer_size < sizeof(struct osvgpu_wddm_timestamp) ||
        !device->allocation_list || !device->allocation_list_size)
        return E_FAIL;
    status = osvgpu_make_resource_resident(report);
    if (FAILED(status)) return status;
    const struct osvgpu_wddm_timestamp packet = {
        .magic = OSVGPU_WDDM_COMMAND_MAGIC, .version = OSVGPU_WDDM_COMMAND_VERSION,
        .size = sizeof(packet), .operation = OSVGPU_WDDM_COMMAND_TIMESTAMP,
        .marker = marker ? marker : ++device->timestamp_marker,
    };
    ((volatile struct osvgpu_timestamp_report *)report->pixels)->marker = ~packet.marker;
    MemoryBarrier();
    memcpy(device->command_buffer, &packet, sizeof(packet));
    memset(device->allocation_list, 0, sizeof(device->allocation_list[0]));
    device->allocation_list[0].hAllocation = report->allocation;
    device->allocation_list[0].WriteOperation = TRUE;
    device->pending_command_bytes = sizeof(packet);
    device->pending_allocations = 1;
    device->render_pending = TRUE;
    status = osvgpu_submit_pending_render(device);
    if (FAILED(status)) {
        device->render_pending = FALSE;
        return status;
    }
    struct osvgpu_timestamp_report result = {0};
    status = osvgpu_read_query_report(device, &result, sizeof(result));
    if (FAILED(status) || result.marker != packet.marker) {
        ++device->timestamp_epoch;
        return FAILED(status) ? status : E_FAIL;
    }
    if (result.nanoseconds < device->last_timestamp)
        ++device->timestamp_epoch;
    device->last_timestamp = *time = result.nanoseconds;
    return S_OK;
}

static void osvgpu_report_query_status(osvgpu_umd_device *device, HRESULT status)
{
    if (device == NULL)
        return;
    device->last_error = status;
    if (FAILED(status) && device->core_callbacks && device->core_callbacks->pfnSetErrorCb)
        device->core_callbacks->pfnSetErrorCb(device->runtime_core, status);
}

static SIZE_T APIENTRY osvgpu_calc_private_query_size(
    D3D10DDI_HDEVICE handle, const D3D10DDIARG_CREATEQUERY *args)
{
    (void)handle;
    (void)args;
    return sizeof(osvgpu_umd_event_query);
}

static void APIENTRY osvgpu_create_query(D3D10DDI_HDEVICE handle,
    const D3D10DDIARG_CREATEQUERY *args, D3D10DDI_HQUERY query, D3D10DDI_HRTQUERY runtime)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    osvgpu_umd_event_query *event = query.pDrvPrivate;
    (void)runtime;
    if (!device) return;
    if (event) memset(event, 0, sizeof(*event));
    if (!event || !args || !device->callbacks ||
        !device->callbacks->pfnSignalSynchronizationObject2Cb) {
        osvgpu_report_query_status(device, E_OUTOFMEMORY);
        return;
    }
    const D3D10DDI_QUERY type = args->Query;
    const BOOL samples = osvgpu_query_counts_samples(type);
    const BOOL time = type == D3D10DDI_QUERY_TIMESTAMP || type == D3D10DDI_QUERY_TIMESTAMPDISJOINT;
    const UINT allowed_flags = type == D3D10DDI_QUERY_OCCLUSIONPREDICATE ?
        D3D10DDI_QUERY_MISCFLAG_PREDICATEHINT : 0u;
    const UINT required = samples ? OSVGPU_UMD_FEATURE3_COUNTED_DRAW :
        time ? OSVGPU_UMD_FEATURE3_TIMESTAMP_PACKET : 0u;
    if ((args->MiscFlags & ~allowed_flags) ||
        (!required && type != D3D10DDI_QUERY_EVENT &&
         !osvgpu_query_is_pipeline(type) && !osvgpu_query_is_so_stats(type) && !osvgpu_query_is_overflow(type)) ||
        (required && (!device->adapter || !(device->adapter->adapter_info.features3 & required) ||
                      FAILED(osvgpu_ensure_query_report(device))))) {
        osvgpu_report_query_status(device, E_OUTOFMEMORY);
        return;
    }
    event->owner = device;
    event->type = type;
    osvgpu_report_query_status(device, S_OK);
}

static void APIENTRY osvgpu_query_begin(D3D10DDI_HDEVICE handle, D3D10DDI_HQUERY query)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    osvgpu_umd_event_query *event = query.pDrvPrivate;
    if (!device || !event || event->type == D3D10DDI_QUERY_EVENT ||
        event->type == D3D10DDI_QUERY_TIMESTAMP) return;
    osvgpu_unlink_query(device, event);
    if (event->completion) CloseHandle(event->completion);
    event->completion = NULL;
    event->failed = FALSE;
    event->samples = 0;
    memset(&event->primitives, 0, sizeof(event->primitives));
    memset(&event->pipeline, 0, sizeof(event->pipeline));
    if (event->type == D3D10DDI_QUERY_TIMESTAMPDISJOINT) {
        /* If a boundary report fails, the interval carries no reliability claim. */
        const HRESULT status = osvgpu_read_gpu_timestamp(device, &event->timestamp);
        event->disjoint.Disjoint = FAILED(status);
        event->timestamp_epoch = device->timestamp_epoch;
    }
    event->active = TRUE;
    event->next = device->active_queries;
    device->active_queries = event;
}

static void APIENTRY osvgpu_destroy_query(D3D10DDI_HDEVICE handle, D3D10DDI_HQUERY query)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    osvgpu_umd_event_query *event = query.pDrvPrivate;
    if (!event) return;
    if (device) osvgpu_unlink_query(device, event);
    if (event->completion) CloseHandle(event->completion);
}

static void APIENTRY osvgpu_query_end(D3D10DDI_HDEVICE handle, D3D10DDI_HQUERY query)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    osvgpu_umd_event_query *event = query.pDrvPrivate;
    D3DDDICB_SIGNALSYNCHRONIZATIONOBJECT2 signal = {0};
    if (device == NULL || event == NULL)
        return;
    const BOOL end_only = event->type == D3D10DDI_QUERY_EVENT ||
        event->type == D3D10DDI_QUERY_TIMESTAMP;
    if (!end_only && !event->active) return;
    osvgpu_unlink_query(device, event);
    HRESULT status = event->failed && !end_only ? E_FAIL : S_OK;
    if (event->type == D3D10DDI_QUERY_TIMESTAMP)
        status = osvgpu_read_gpu_timestamp(device, &event->timestamp);
    else if (event->type == D3D10DDI_QUERY_TIMESTAMPDISJOINT) {
        UINT64 end;
        const HRESULT timing = osvgpu_read_gpu_timestamp(device, &end);
        event->disjoint.Frequency = UINT64_C(1000000000);
        event->disjoint.Disjoint |= FAILED(timing) || event->timestamp_epoch != device->timestamp_epoch;
    }
    /* This End starts a new generation, even if submission fails. */
    HANDLE prior_completion = event->completion;
    event->completion = NULL;
    event->failed = TRUE;
    if (SUCCEEDED(status)) status = osvgpu_submit_pending_render(device);
    if (SUCCEEDED(status) && device->context_created) {
        /* Use a new event on each End so an earlier signal cannot satisfy it. */
        signal.CpuEventHandle = CreateEventW(NULL, TRUE, FALSE, NULL);
        if (signal.CpuEventHandle) {
            signal.hContext = device->context;
            signal.Flags.EnqueueCpuEvent = TRUE;
            status = device->callbacks->pfnSignalSynchronizationObject2Cb(
                device->runtime_device.handle, &signal);
            if (SUCCEEDED(status)) {
                event->completion = signal.CpuEventHandle;
                event->failed = FALSE;
                if (prior_completion)
                    CloseHandle(prior_completion);
                osvgpu_report_query_status(device, S_OK);
                return;
            }
            CloseHandle(signal.CpuEventHandle);
        }
    }
    if (prior_completion)
        CloseHandle(prior_completion);
    osvgpu_report_query_status(device, D3DDDIERR_DEVICEREMOVED);
}

static void APIENTRY osvgpu_query_get_data(D3D10DDI_HDEVICE handle,
    D3D10DDI_HQUERY query, void *data, UINT bytes, UINT flags)
{
    osvgpu_umd_event_query *event = query.pDrvPrivate;
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    (void)flags; /* End has already submitted the work and its completion event. */
    if (event && event->failed) {
        osvgpu_report_query_status(device, D3DDDIERR_DEVICEREMOVED);
        return;
    }
    DWORD wait = event && event->completion ?
        WaitForSingleObject(event->completion, 0) : WAIT_TIMEOUT;
    if (wait == WAIT_OBJECT_0) {
        const BOOL boolean = event->type == D3D10DDI_QUERY_EVENT || event->samples != 0;
        const void *result = NULL;
        SIZE_T size = 0;
        switch (event->type) {
        case D3D10DDI_QUERY_EVENT:
        case D3D10DDI_QUERY_STREAMOVERFLOWPREDICATE:
        case D3D11DDI_QUERY_STREAMOVERFLOWPREDICATE_STREAM0:
        case D3D10DDI_QUERY_OCCLUSIONPREDICATE:
            result = &boolean; size = sizeof(boolean); break;
        case D3D10DDI_QUERY_OCCLUSION:
            result = &event->samples; size = sizeof(event->samples); break;
        case D3D10DDI_QUERY_TIMESTAMP:
            result = &event->timestamp; size = sizeof(event->timestamp); break;
        case D3D10DDI_QUERY_TIMESTAMPDISJOINT:
            result = &event->disjoint; size = sizeof(event->disjoint); break;
        case D3D10DDI_QUERY_PIPELINESTATS:
            result = &event->pipeline; size = sizeof(D3D10_DDI_QUERY_DATA_PIPELINE_STATISTICS); break;
#if D3D11DDI_MINOR_HEADER_VERSION >= 1
        case D3D11DDI_QUERY_PIPELINESTATS:
            result = &event->pipeline; size = sizeof(event->pipeline); break;
#endif
        default:
            if (osvgpu_query_is_so_stats(event->type)) {
                result = &event->primitives;
                size = sizeof(event->primitives);
            }
            break;
        }
        if (data && result && bytes == size) memcpy(data, result, size);
        osvgpu_report_query_status(device, S_OK);
    } else {
        osvgpu_report_query_status(device, wait == WAIT_TIMEOUT ?
            DXGI_DDI_ERR_WASSTILLDRAWING : D3DDDIERR_DEVICEREMOVED);
    }
}

static osvgpu_umd_resource *osvgpu_resource_from_handle(
    D3D10DDI_HRESOURCE handle)
{
    osvgpu_umd_resource *resource =
        (osvgpu_umd_resource *)handle.pDrvPrivate;
    if (resource == NULL || resource->magic !=
            OSVGPU_UMD_RESOURCE_HANDLE_MAGIC)
        return NULL;
    return resource;
}

static SIZE_T APIENTRY osvgpu_calc_private_device_size(
    D3D10DDI_HADAPTER handle,
    CONST D3D10DDIARG_CALCPRIVATEDEVICESIZE *args)
{
    (void)handle;
    (void)args;
    return sizeof(osvgpu_umd_device);
}

static osvgpu_umd_device *osvgpu_dxgi_device(DXGI_DDI_HDEVICE handle)
{
    D3D10DDI_HDEVICE typed = {(void *)handle};
    return osvgpu_device_from_handle(typed);
}

/* The DXGI formats of a 4x colour render target in the qualification profile:
 * RGBA8 and BGRA8, each UNORM or sRGB. */
static BOOL osvgpu_extended_msaa_capable(const osvgpu_umd_device *device)
{
    return OSVGPU_INTERNAL_D3D_MSAA_EXTENDED && device->qualify_rgba8_4x && device->adapter &&
        (device->adapter->features4 & OSVGPU_UMD_FEATURE4_D3D_MSAA_EXTENDED);
}

static BOOL osvgpu_4x_color_dxgi_format(DXGI_FORMAT format)
{
    return format == DXGI_FORMAT_R8G8B8A8_UNORM ||
        format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ||
        format == DXGI_FORMAT_B8G8R8A8_UNORM ||
        format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
}

/* RGBA8_UINT, SNORM and SINT. The driver renders none of them. */
static BOOL osvgpu_4x_family_only_format(DXGI_FORMAT format)
{
    return format == DXGI_FORMAT_R8G8B8A8_UINT ||
        format == DXGI_FORMAT_R8G8B8A8_SNORM ||
        format == DXGI_FORMAT_R8G8B8A8_SINT;
}

/* The formats that answer one 4x quality level in the qualification profile:
 * the colour formats above, D24S8, their typeless parents, and the rest of the
 * RGBA8 family. The runtime checks these while it creates a device and fails it
 * with DXGI_ERROR_DRIVER_INTERNAL_ERROR unless a parent answers like its typed
 * formats and every RGBA8 member says it is a 4x render target (cards #75,
 * #184, #155). An answer here does not make a resource creatable: 4x resources
 * of the typeless, UINT, SNORM and SINT formats are still refused. WARP answers
 * 4x for all of these, and 0 for the D24S8 family's two view formats. */
static BOOL osvgpu_4x_answered_format(DXGI_FORMAT format)
{
    return osvgpu_4x_color_dxgi_format(format) ||
        osvgpu_4x_family_only_format(format) ||
        format == DXGI_FORMAT_R8G8B8A8_TYPELESS ||
        format == DXGI_FORMAT_B8G8R8A8_TYPELESS ||
        format == DXGI_FORMAT_R24G8_TYPELESS ||
        format == DXGI_FORMAT_D24_UNORM_S8_UINT;
}

/* DXGI presentation operations take single-sample allocations.
 * Even a private optional discard primary is only render/resolve storage. */
static osvgpu_umd_resource *osvgpu_dxgi_resource(DXGI_DDI_HRESOURCE handle,
                                                osvgpu_umd_device *device)
{
    D3D10DDI_HRESOURCE typed = {(void *)handle};
    osvgpu_umd_resource *resource = osvgpu_resource_from_handle(typed);
    return resource != NULL && resource->device == device && resource->allocated &&
        !(resource->desc.flags & OSVGPU_UMD_RESOURCE_RGBA8_4X) ?
        resource : NULL;
}

#include "osvgpu_umd_upload_trace.inc"

/* Order Present's read after the last scheduler-tracked copy write.
 * The runtime lock waits for the allocation fence. No mapping is read. */
static HRESULT osvgpu_wait_present_copy_untimed(osvgpu_umd_resource *resource)
{
    osvgpu_umd_device *device = resource->device;
    D3DDDICB_LOCK lock = {0};
    lock.hAllocation = resource->allocation;
    lock.Flags.LockEntire = TRUE;
    lock.Flags.ReadOnly = TRUE;
    HRESULT status = device->callbacks->pfnLockCb(device->runtime_device.handle, &lock);
    if (FAILED(status)) return status;
    D3DDDICB_UNLOCK unlock = {0};
    unlock.NumAllocations = 1;
    unlock.phAllocations = &lock.hAllocation;
    status = device->callbacks->pfnUnlockCb(device->runtime_device.handle, &unlock);
    if (SUCCEEDED(status)) resource->gpu_copy_written = FALSE;
    return status;
}

static HRESULT osvgpu_wait_present_copy(osvgpu_umd_resource *resource)
{
    if (!resource->gpu_copy_written) return S_OK;
    const LONGLONG begin = osvgpu_upload_begin();
    const HRESULT status = osvgpu_wait_present_copy_untimed(resource);
    osvgpu_upload_end(begin, "present-wait", resource, TRUE, NULL, FALSE,
        resource->desc.width, resource->desc.height, status);
    return status;
}

static HRESULT osvgpu_dxgi_present_impl(DXGI_DDI_ARG_PRESENT *args, BOOL *runtime_called)
{
    osvgpu_umd_device *device;
    osvgpu_umd_resource *source, *destination = NULL;
    DXGIDDICB_PRESENT present = {0};
    HRESULT status;
#if OSVGPU_DDI_TRACE
    osvgpu_trace_ddi("DXGI Present entered\r\n", sizeof("DXGI Present entered\r\n") - 1);
    if (args != NULL) {
        osvgpu_trace_status("DXGI Present flags", (HRESULT)args->Flags.Value);
        osvgpu_trace_status("DXGI Present source index", (HRESULT)args->SrcSubResourceIndex);
        osvgpu_trace_status("DXGI Present destination index", (HRESULT)args->DstSubResourceIndex);
        osvgpu_trace_status("DXGI Present has destination", args->hDstResource != 0);
    }
#endif
    if (args == NULL || (device = osvgpu_dxgi_device(args->hDevice)) == NULL) {
#if OSVGPU_DDI_TRACE
        osvgpu_trace_ddi("DXGI Present invalid device\r\n", sizeof("DXGI Present invalid device\r\n") - 1);
#endif
        return E_INVALIDARG;
    }
    source = osvgpu_dxgi_resource(args->hSurfaceToPresent, device);
    if (source == NULL || args->SrcSubResourceIndex != 0 ||
        (args->hDstResource != 0 && args->DstSubResourceIndex != 0)) {
#if OSVGPU_DDI_TRACE
        osvgpu_trace_ddi("DXGI Present invalid source or subresource\r\n",
            sizeof("DXGI Present invalid source or subresource\r\n") - 1);
#endif
        return E_INVALIDARG;
    }
    if (device->present_callback == NULL || !device->context_created) {
#if OSVGPU_DDI_TRACE
        osvgpu_trace_ddi("DXGI Present missing callback or context\r\n",
            sizeof("DXGI Present missing callback or context\r\n") - 1);
#endif
        return DXGI_ERROR_UNSUPPORTED;
    }
    if (args->hDstResource != 0 &&
        (destination = osvgpu_dxgi_resource(args->hDstResource, device)) == NULL) {
#if OSVGPU_DDI_TRACE
        osvgpu_trace_ddi("DXGI Present invalid destination\r\n",
            sizeof("DXGI Present invalid destination\r\n") - 1);
        {
            osvgpu_umd_resource *raw = (osvgpu_umd_resource *)(ULONG_PTR)args->hDstResource;
            osvgpu_trace_status("DXGI destination magic", (HRESULT)raw->magic);
            if (raw->magic == OSVGPU_UMD_RESOURCE_HANDLE_MAGIC) {
                osvgpu_trace_status("DXGI destination device matches", raw->device == device);
                osvgpu_trace_status("DXGI destination allocated", raw->allocated);
            }
        }
#endif
        return E_INVALIDARG;
    }
    if (source->desc.format == OSVGPU_DXGI_FORMAT_RGBA32_FLOAT ||
        (osvgpu_color_is_offscreen_float(source->desc.format) &&
         !(destination == NULL && osvgpu_hdr_scanout_format(source->desc.format))) ||
        (destination && (destination->desc.format == OSVGPU_DXGI_FORMAT_RGBA32_FLOAT ||
                         osvgpu_color_is_offscreen_float(destination->desc.format))))
        return DXGI_ERROR_UNSUPPORTED;
    status = osvgpu_submit_pending_render(device);
    if (SUCCEEDED(status))
        status = osvgpu_make_resource_resident(source);
    if (SUCCEEDED(status) && destination != NULL)
        status = osvgpu_make_resource_resident(destination);
    /* A flip of a primary needs no wait here: its writers are queued before it
     * on this context, and Windows programs a flip only after the earlier
     * packets of its context have completed (measured with DxgKrnl captures,
     * card #72; the flip_order collector). A Present with a destination, and a
     * flip of any other surface, still waits. */
    const BOOL flip_of_primary = destination == NULL && source->scanout_primary;
    if (SUCCEEDED(status) && (device->flip_wait || !flip_of_primary))
        status = osvgpu_wait_present_copy(source);
    if (FAILED(status)) {
#if OSVGPU_DDI_TRACE
        osvgpu_trace_status("DXGI Present prepare failed", status);
#endif
        return status;
    }
#if OSVGPU_DDI_TRACE
    osvgpu_trace_status("DXGI Present source pitch", (HRESULT)source->desc.pitch);
    if (destination != NULL)
        osvgpu_trace_status("DXGI Present destination pitch", (HRESULT)destination->desc.pitch);
    osvgpu_trace_ddi("DXGI Present invoking runtime callback\r\n",
        sizeof("DXGI Present invoking runtime callback\r\n") - 1);
#endif
    present.hSrcAllocation = source->allocation;
    present.hDstAllocation = destination != NULL ? destination->allocation : 0;
    present.hContext = device->context;
    present.pDXGIContext = args->pDXGIContext;
    *runtime_called = TRUE;
    ++device->submitted_serial;
    status = device->present_callback(device->runtime_device.handle, &present);
#if OSVGPU_DDI_TRACE
    osvgpu_trace_status("DXGI PresentCb", status);
#endif
    device->last_error = status;
    return status;
}

static HRESULT APIENTRY osvgpu_dxgi_gamma(DXGI_DDI_ARG_GET_GAMMA_CONTROL_CAPS *args)
{
    (void)args;
    return DXGI_ERROR_UNSUPPORTED;
}

static HRESULT APIENTRY osvgpu_dxgi_set_mode(DXGI_DDI_ARG_SETDISPLAYMODE *args)
{
    osvgpu_umd_device *device;
    osvgpu_umd_resource *resource;
    D3DDDICB_SETDISPLAYMODE mode = {0};
    HRESULT status;
    if (args == NULL || (device = osvgpu_dxgi_device(args->hDevice)) == NULL ||
        (resource = osvgpu_dxgi_resource(args->hResource, device)) == NULL ||
        args->SubResourceIndex != 0)
        return E_INVALIDARG;
    if (resource->desc.format == OSVGPU_DXGI_FORMAT_RGBA32_FLOAT ||
        (osvgpu_color_is_offscreen_float(resource->desc.format) &&
         !(resource->scanout_primary && osvgpu_hdr_scanout_format(resource->desc.format))) ||
        device->callbacks->pfnSetDisplayModeCb == NULL)
        return DXGI_ERROR_UNSUPPORTED;
    status = osvgpu_submit_pending_render(device);
    if (FAILED(status))
        return status;
    mode.hPrimaryAllocation = resource->allocation;
    status = device->callbacks->pfnSetDisplayModeCb(device->runtime_device.handle, &mode);
#if OSVGPU_DDI_TRACE
    osvgpu_trace_status("DXGI SetDisplayModeCb", status);
#endif
    return status;
}

static HRESULT APIENTRY osvgpu_dxgi_priority(DXGI_DDI_ARG_SETRESOURCEPRIORITY *args)
{
    osvgpu_umd_device *device;
    osvgpu_umd_resource *resource;
    D3DDDICB_SETPRIORITY priority = {0};
    if (args == NULL || (device = osvgpu_dxgi_device(args->hDevice)) == NULL ||
        (resource = osvgpu_dxgi_resource(args->hResource, device)) == NULL)
        return E_INVALIDARG;
    if (device->callbacks->pfnSetPriorityCb == NULL)
        return DXGI_ERROR_UNSUPPORTED;
    priority.NumAllocations = 1;
    priority.HandleList = &resource->allocation;
    priority.pPriorities = &args->Priority;
    return device->callbacks->pfnSetPriorityCb(device->runtime_device.handle, &priority);
}

static HRESULT APIENTRY osvgpu_dxgi_residency(DXGI_DDI_ARG_QUERYRESOURCERESIDENCY *args)
{
    osvgpu_umd_device *device;
    SIZE_T i;
    HRESULT result = S_OK;
    if (args == NULL || (device = osvgpu_dxgi_device(args->hDevice)) == NULL ||
        (args->Resources != 0 && (args->pResources == NULL || args->pStatus == NULL)))
        return E_INVALIDARG;
    if (device->callbacks->pfnQueryResidencyCb == NULL)
        return DXGI_ERROR_UNSUPPORTED;
#if OSVGPU_DDI_TRACE
    osvgpu_trace_status("DXGI QueryResourceResidency count", (HRESULT)args->Resources);
#endif
    for (i = 0; i < args->Resources; ++i) {
        osvgpu_umd_resource *resource = osvgpu_dxgi_resource(args->pResources[i], device);
        D3DDDICB_QUERYRESIDENCY query = {0};
        D3DDDI_RESIDENCYSTATUS residency = D3DDDI_RESIDENCYSTATUS_NOTRESIDENT;
        HRESULT status;
        if (resource == NULL)
            return E_INVALIDARG;
        query.NumAllocations = 1;
        query.HandleList = &resource->allocation;
        query.pResidencyStatus = &residency;
        status = device->callbacks->pfnQueryResidencyCb(device->runtime_device.handle, &query);
#if OSVGPU_DDI_TRACE
        osvgpu_trace_status("DXGI QueryResidencyCb HRESULT", status);
        if (SUCCEEDED(status))
            osvgpu_trace_status("DXGI QueryResidencyCb residency", (HRESULT)residency);
#endif
        if (FAILED(status))
            return status;
        args->pStatus[i] = (DXGI_DDI_RESIDENCY)residency;
        if (residency == D3DDDI_RESIDENCYSTATUS_NOTRESIDENT)
            result = MAKE_HRESULT(0, 0x876, 2165); /* S_NOT_RESIDENT */
        else if (residency == D3DDDI_RESIDENCYSTATUS_RESIDENTINSHAREDMEMORY && result == S_OK)
            result = MAKE_HRESULT(0, 0x876, 2166); /* S_RESIDENT_IN_SHARED_MEMORY */
    }
#if OSVGPU_DDI_TRACE
    osvgpu_trace_status("DXGI QueryResourceResidency return", result);
#endif
    return result;
}

static HRESULT APIENTRY osvgpu_dxgi_rotate(DXGI_DDI_ARG_ROTATE_RESOURCE_IDENTITIES *args)
{
    osvgpu_umd_device *device;
    osvgpu_umd_resource saved;
    UINT i, j;
    HRESULT status;
    if (args == NULL || (device = osvgpu_dxgi_device(args->hDevice)) == NULL ||
        args->Resources == 0 || args->pResources == NULL)
        return E_INVALIDARG;
    for (i = 0; i < args->Resources; ++i) {
        osvgpu_umd_resource *resource = osvgpu_dxgi_resource(args->pResources[i], device);
        if (resource == NULL || resource->mapped)
            return E_INVALIDARG;
        for (j = 0; j < i; ++j)
            if (args->pResources[j] == args->pResources[i])
                return E_INVALIDARG;
    }
    /* Submit work against the old identities before moving the backing.
     * Views keep pointing to their logical slots, including offscreen RTVs. */
    status = osvgpu_submit_pending_render(device);
    if (FAILED(status))
        return status;
    saved = *osvgpu_dxgi_resource(args->pResources[0], device);
    for (i = 0; i < args->Resources; ++i) {
        osvgpu_umd_resource *resource = osvgpu_dxgi_resource(args->pResources[i], device);
        D3D10DDI_HRTRESOURCE runtime = resource->runtime_resource;
        *resource = i + 1 < args->Resources ?
            *osvgpu_dxgi_resource(args->pResources[i + 1], device) : saved;
        resource->runtime_resource = runtime;
    }
    return S_OK;
}

static BOOL osvgpu_shared_rgba16f(const osvgpu_umd_device *device)
{
    return OSVGPU_INTERNAL_WGC_SHARED_RGBA16F && device && device->adapter &&
        (device->adapter->features4 & OSVGPU_UMD_FEATURE4_SHARED_RGBA16F);
}

static BOOL osvgpu_shared_capture_fp16(const osvgpu_umd_device *device)
{
    return OSVGPU_INTERNAL_DESKTOP_DUPLICATION || osvgpu_shared_rgba16f(device);
}

static BOOL osvgpu_dxgi_blt_layout_valid(const osvgpu_umd_resource_desc *desc)
{
    const UINT texel_bytes = osvgpu_color_texel_bytes(desc->format);
    return texel_bytes && desc->width && desc->height &&
        (UINT64)desc->width * texel_bytes <= desc->pitch &&
        (UINT64)desc->height * desc->pitch <= desc->allocation_bytes;
}

#if OSVGPU_DDI_TRACE
/* Dedicated keyword on the diagnostic UMD provider. This capture is scoped to
 * the 192x192 BGRA flip probe and caps write attempts for each process. */
#define OSVGPU_BGRA_READ_KEYWORD 0x100ull
#define OSVGPU_BGRA_READ_LIMIT 128
static volatile LONG osvgpu_bgra_read_count;

static BOOL osvgpu_bgra_read_enabled(void)
{
    return osvgpu_ddi_trace_handle != 0 &&
        EventProviderEnabled(osvgpu_ddi_trace_handle, 4, OSVGPU_BGRA_READ_KEYWORD) &&
        InterlockedCompareExchange(&osvgpu_bgra_read_count, 0, 0) < OSVGPU_BGRA_READ_LIMIT;
}

static void osvgpu_trace_bgra_read(const WCHAR *operation,
    const osvgpu_umd_resource *source, const osvgpu_umd_resource *destination,
    D3DKMT_HANDLE allocation, UINT subresource, const osvgpu_umd_srv *view,
    UINT stage, UINT slot)
{
    const osvgpu_umd_resource_desc *desc = &source->desc;
    if (desc->format != OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM ||
        desc->width != 192 || desc->height != 192 || !osvgpu_bgra_read_enabled())
        return;

    LONG count = InterlockedCompareExchange(&osvgpu_bgra_read_count, 0, 0);
    while (count < OSVGPU_BGRA_READ_LIMIT) {
        LONG previous = InterlockedCompareExchange(&osvgpu_bgra_read_count, count + 1, count);
        if (previous == count)
            break;
        count = previous;
    }
    if (count >= OSVGPU_BGRA_READ_LIMIT)
        return;

    WCHAR line[384];
    int length = swprintf(line, ARRAYSIZE(line),
        L"osvgpu-bgra-read-v1 seq=%ld op=%ls context=0x%x src=0x%x dst=0x%x "
        L"sub=%u pitch=%u bytes=%u layout=0x%x origin=%u storage=%u format=%u "
        L"stage=%u slot=%u mip=%u,%u layer=%u,%u",
        count + 1, operation, source->device->context, allocation, destination ? destination->allocation : 0,
        subresource, desc->pitch, desc->allocation_bytes, desc->flags,
        (UINT)source->pitch_origin, desc->format, view ? (UINT)view->format : source->format,
        stage, slot, view ? view->first_mip : 0, view ? view->mip_count : 0,
        view ? view->first_layer : 0, view ? view->layer_count : 0);
    if (length > 0 && (size_t)length < ARRAYSIZE(line))
        (void)EventWriteString(osvgpu_ddi_trace_handle, 4, OSVGPU_BGRA_READ_KEYWORD, line);
}
#endif

static HRESULT osvgpu_dxgi_resolve_present(DXGI_DDI_ARG_BLT *args, osvgpu_umd_device *device);

/* Sample a packed, already rotated UNORM image at destination pixel centres. */
struct osvgpu_blt_axis {
    UINT first, second;
    double fraction;
};

static struct osvgpu_blt_axis osvgpu_blt_axis(UINT dst, UINT src_extent, UINT dst_extent)
{
    double position = ((double)dst + 0.5) * src_extent / dst_extent - 0.5;
    if (position < 0) position = 0;
    if (position > src_extent - 1) position = src_extent - 1;
    UINT first = (UINT)position;
    return (struct osvgpu_blt_axis){first, first + (first + 1 < src_extent), position - first};
}

static void osvgpu_blt_scaled_row(BYTE *dst, UINT width, const BYTE *snapshot,
    UINT src_width, struct osvgpu_blt_axis sy, BOOL swap_rb)
{
    const BYTE *top = snapshot + (SIZE_T)sy.first * src_width * 4;
    const BYTE *bottom = snapshot + (SIZE_T)sy.second * src_width * 4;
    for (UINT x = 0; x < width; ++x) {
        struct osvgpu_blt_axis sx = osvgpu_blt_axis(x, src_width, width);
        for (UINT c = 0; c < 4; ++c) {
            SIZE_T a = (SIZE_T)sx.first * 4 + c, b = (SIZE_T)sx.second * 4 + c;
            double upper = top[a] + (top[b] - top[a]) * sx.fraction;
            double lower = bottom[a] + (bottom[b] - bottom[a]) * sx.fraction;
            UINT channel = swap_rb && (c == 0 || c == 2) ? 2 - c : c;
            dst[4 * (SIZE_T)x + channel] = (BYTE)(upper + (lower - upper) * sy.fraction + 0.5);
        }
    }
}

static HRESULT osvgpu_dxgi_blt_impl(DXGI_DDI_ARG_BLT *args)
{
    osvgpu_umd_device *device;
    osvgpu_umd_resource *source, *destination;
    D3DDDICB_LOCK source_lock = {0}, destination_lock = {0};
    D3DDDICB_UNLOCK unlock = {0};
    HRESULT status, unlock_status;
    BYTE *snapshot;
    SIZE_T row_bytes;
    UINT x, y;
#if OSVGPU_DDI_TRACE
    osvgpu_trace_ddi("DXGI Blt entered\r\n", sizeof("DXGI Blt entered\r\n") - 1);
#endif
    if (args == NULL || (device = osvgpu_dxgi_device(args->hDevice)) == NULL)
        return E_INVALIDARG;
#if OSVGPU_DDI_TRACE
    {
        /* Before the Resolve branch, which writes a destination too. */
        const osvgpu_umd_resource *traced =
            osvgpu_dxgi_resource(args->hDstResource, device);
        if (traced)
            osvgpu_trace_opened_write(3, traced, args->DstRight - args->DstLeft,
                args->DstBottom - args->DstTop, FALSE);
    }
#endif
    if (args->Flags.Resolve)
        return osvgpu_dxgi_resolve_present(args, device);
    if ((source = osvgpu_dxgi_resource(args->hSrcResource, device)) == NULL ||
        (destination = osvgpu_dxgi_resource(args->hDstResource, device)) == NULL)
        return E_INVALIDARG;
    BOOL quarter_turn = args->Rotate == DXGI_DDI_MODE_ROTATION_ROTATE90 ||
                        args->Rotate == DXGI_DDI_MODE_ROTATION_ROTATE270;
    UINT width = quarter_turn ? source->desc.height : source->desc.width;
    UINT height = quarter_turn ? source->desc.width : source->desc.height;
    UINT dst_width = args->DstRight - args->DstLeft;
    UINT dst_height = args->DstBottom - args->DstTop;
    BOOL scale = dst_width != width || dst_height != height;
    const BOOL hdr_copy = (osvgpu_hdr_scanout_format(source->desc.format) ||
        (osvgpu_shared_capture_fp16(device) && source->desc.format == OSVGPU_DXGI_FORMAT_RGBA16_FLOAT)) &&
        destination->desc.format == source->desc.format &&
        !scale && args->Rotate == DXGI_DDI_MODE_ROTATION_IDENTITY;
    const UINT texel_bytes = hdr_copy ? osvgpu_color_texel_bytes(source->desc.format) : 4u;
    if (source == destination || source->mapped || destination->mapped ||
        (!hdr_copy && (!OSVGPU_ESCAPE_FORMAT_IS_RGBA8(source->desc.format) ||
                       !OSVGPU_ESCAPE_FORMAT_IS_RGBA8(destination->desc.format))) ||
        source->desc.flags != 0 || destination->desc.flags != 0 ||
        args->SrcSubresource != 0 || args->DstSubresource != 0 ||
        (args->Rotate != DXGI_DDI_MODE_ROTATION_IDENTITY &&
         args->Rotate != DXGI_DDI_MODE_ROTATION_ROTATE180 && !quarter_turn) ||
        (args->Flags.Value & ~0x0eu) != 0 ||
        args->DstRight <= args->DstLeft || args->DstBottom <= args->DstTop ||
        args->DstRight > destination->desc.width || args->DstBottom > destination->desc.height ||
        (scale && !args->Flags.Stretch))
        return DXGI_ERROR_UNSUPPORTED;
    if (!source->allocation || !destination->allocation ||
        source->allocation == destination->allocation ||
        !osvgpu_dxgi_blt_layout_valid(&source->desc) ||
        !osvgpu_dxgi_blt_layout_valid(&destination->desc))
        return E_INVALIDARG;

    /* Distinct runtime handles can refer to the same backing. Snapshot
     * the source before locking the destination, so no two runtime locks
     * are held together and destination writes cannot overwrite unread rows. */
    row_bytes = (SIZE_T)source->desc.width * texel_bytes;
    /* Layout validation bounds the packed size by allocation_bytes. */
    snapshot = HeapAlloc(GetProcessHeap(), 0, row_bytes * source->desc.height);
    if (!snapshot)
        return E_OUTOFMEMORY;

    status = osvgpu_submit_pending_render(device);
    if (FAILED(status))
        goto done;
    source_lock.hAllocation = source->allocation;
    source_lock.Flags.LockEntire = TRUE;
    source_lock.Flags.ReadOnly = TRUE;
    status = device->callbacks->pfnLockCb(device->runtime_device.handle, &source_lock);
    if (FAILED(status))
        goto done;
    if (!source_lock.pData) {
        status = E_FAIL;
    } else {
#if OSVGPU_DDI_TRACE
        osvgpu_trace_bgra_read(L"blt-cpu", source, destination, source_lock.hAllocation,
            args->SrcSubresource, NULL, 0, 0);
#endif
        for (y = 0; y < source->desc.height; ++y) {
            const BYTE *row = (const BYTE *)source_lock.pData + (SIZE_T)y * source->desc.pitch;
            if (args->Rotate == DXGI_DDI_MODE_ROTATION_ROTATE180) {
                BYTE *target = snapshot + (source->desc.height - 1 - y) * row_bytes;
                for (x = 0; x < source->desc.width; ++x)
                    memcpy(target + (source->desc.width - 1 - x) * sizeof(ULONG),
                           row + x * sizeof(ULONG), sizeof(ULONG));
            } else if (quarter_turn) {
                for (x = 0; x < source->desc.width; ++x) {
                    BOOL ccw = args->Rotate == DXGI_DDI_MODE_ROTATION_ROTATE90;
                    UINT dx = ccw ? y : width - 1 - y;
                    UINT dy = ccw ? height - 1 - x : x;
                    memcpy(snapshot + ((SIZE_T)dy * width + dx) * 4, row + (SIZE_T)x * 4, 4);
                }
            } else {
                memcpy(snapshot + y * row_bytes, row, row_bytes);
            }
        }
    }
    unlock.NumAllocations = 1;
    unlock.phAllocations = &source_lock.hAllocation;
    unlock_status = device->callbacks->pfnUnlockCb(device->runtime_device.handle, &unlock);
    if (SUCCEEDED(status))
        status = unlock_status;
    if (FAILED(status))
        goto done;

    destination_lock.hAllocation = destination->allocation;
    destination_lock.Flags.LockEntire = TRUE;
    destination_lock.Flags.WriteOnly = TRUE;
    status = device->callbacks->pfnLockCb(device->runtime_device.handle, &destination_lock);
    if (FAILED(status))
        goto done;
    if (!destination_lock.pData) {
        status = E_FAIL;
    } else {
        const SIZE_T packed_pitch = (SIZE_T)width * texel_bytes;
        for (y = 0; y < dst_height; ++y) {
            BYTE *dst = (BYTE *)destination_lock.pData +
                (SIZE_T)(args->DstTop + y) * destination->desc.pitch +
                (SIZE_T)args->DstLeft * texel_bytes;
            if (scale) {
                osvgpu_blt_scaled_row(dst, dst_width, snapshot, width,
                    osvgpu_blt_axis(y, height, dst_height), source->desc.format != destination->desc.format);
                continue;
            }
            const BYTE *src = snapshot + y * packed_pitch;
            if (source->desc.format == destination->desc.format)
                memcpy(dst, src, packed_pitch);
            else {
                for (x = 0; x < width; ++x, src += 4, dst += 4) {
                    dst[0] = src[2];
                    dst[1] = src[1];
                    dst[2] = src[0];
                    dst[3] = src[3];
                }
            }
        }
    }
    unlock.phAllocations = &destination_lock.hAllocation;
    unlock_status = device->callbacks->pfnUnlockCb(device->runtime_device.handle, &unlock);
    if (SUCCEEDED(status))
        status = unlock_status;
done:
    HeapFree(GetProcessHeap(), 0, snapshot);
#if OSVGPU_DDI_TRACE
    osvgpu_trace_status("DXGI Blt", status);
#endif
    return status;
}

struct osvgpu_present_surface {
    UINT width, height, pitch, format, layout;
    enum osvgpu_pitch_origin origin;
    D3DKMT_HANDLE allocation;
    UINT bytes;
    UINT64 gpu_va;
};

static struct osvgpu_present_surface osvgpu_present_surface(
    DXGI_DDI_HRESOURCE handle, osvgpu_umd_device *device)
{
    const osvgpu_umd_resource *resource = osvgpu_dxgi_resource(handle, device);
    if (resource == NULL)
        return (struct osvgpu_present_surface){0};
    const osvgpu_umd_resource_desc *desc = &resource->desc;
    return (struct osvgpu_present_surface){desc->width, desc->height, desc->pitch,
        desc->format, desc->flags, resource->pitch_origin, resource->allocation,
        desc->allocation_bytes, desc->gpu_virtual_address};
}

static osvgpu_umd_device *osvgpu_present_trace_device(DXGI_DDI_HDEVICE handle)
{
    osvgpu_umd_device *device = osvgpu_dxgi_device(handle);
    return device && device->trace_present && osvgpu_present_trace_handle &&
        EventProviderEnabled(osvgpu_present_trace_handle, 4, 0) ? device : NULL;
}

static void osvgpu_present_trace_write(const WCHAR *callback, LONGLONG begin, HRESULT status,
    struct osvgpu_present_surface src, struct osvgpu_present_surface dst,
    UINT flags, UINT src_sub, UINT dst_sub, BOOL runtime_called, BOOL dst_requested,
    const DXGI_DDI_ARG_BLT *blt)
{
    LARGE_INTEGER end;
    WCHAR line[512];
    if (!QueryPerformanceCounter(&end))
        return;
    int length = swprintf(line, ARRAYSIZE(line),
        L"osvgpu-present-v2 callback=%ls qpc=%lld,%lld hr=0x%08x flags=0x%x sub=%u,%u "
        L"src=%ux%u,%u,%u,%u,%u dst=%ux%u,%u,%u,%u,%u "
        L"runtime_called=%u dst_rect_present=%u dst_rect=%u,%u,%u,%u "
        L"dst_requested=%u alloc=0x%x,0x%x bytes=%u,%u gpu_va=0x%llx,0x%llx",
        callback, begin, end.QuadPart, (UINT)status, flags, src_sub, dst_sub,
        src.width, src.height, src.pitch, src.format, src.layout, (UINT)src.origin,
        dst.width, dst.height, dst.pitch, dst.format, dst.layout, (UINT)dst.origin,
        (UINT)runtime_called, (UINT)(blt != NULL), blt ? blt->DstLeft : 0,
        blt ? blt->DstTop : 0, blt ? blt->DstRight : 0, blt ? blt->DstBottom : 0,
        (UINT)dst_requested, src.allocation, dst.allocation, src.bytes, dst.bytes,
        (unsigned long long)src.gpu_va, (unsigned long long)dst.gpu_va);
    if (length > 0 && (size_t)length < ARRAYSIZE(line))
        (void)EventWriteString(osvgpu_present_trace_handle, 4, 0, line);
}

static HRESULT APIENTRY osvgpu_dxgi_present(DXGI_DDI_ARG_PRESENT *args)
{
    BOOL runtime_called = FALSE;
    osvgpu_umd_device *device = args ? osvgpu_present_trace_device(args->hDevice) : NULL;
    LARGE_INTEGER begin;
    if (device == NULL || !QueryPerformanceCounter(&begin))
        return osvgpu_dxgi_present_impl(args, &runtime_called);

    struct osvgpu_present_surface src = osvgpu_present_surface(args->hSurfaceToPresent, device);
    struct osvgpu_present_surface dst = osvgpu_present_surface(args->hDstResource, device);
    HRESULT status = osvgpu_dxgi_present_impl(args, &runtime_called);
    osvgpu_present_trace_write(L"Present", begin.QuadPart, status, src, dst,
        args->Flags.Value, args->SrcSubResourceIndex, args->DstSubResourceIndex,
        runtime_called, args->hDstResource != 0, NULL);
    return status;
}

static HRESULT APIENTRY osvgpu_dxgi_blt(DXGI_DDI_ARG_BLT *args)
{
    osvgpu_umd_device *device = args ? osvgpu_present_trace_device(args->hDevice) : NULL;
    LARGE_INTEGER begin;
    if (device == NULL || !QueryPerformanceCounter(&begin))
        return osvgpu_dxgi_blt_impl(args);

    struct osvgpu_present_surface src = osvgpu_present_surface(args->hSrcResource, device);
    struct osvgpu_present_surface dst = osvgpu_present_surface(args->hDstResource, device);
    HRESULT status = osvgpu_dxgi_blt_impl(args);
    osvgpu_present_trace_write(L"Blt", begin.QuadPart, status, src, dst,
        args->Flags.Value, args->SrcSubresource, args->DstSubresource, FALSE,
        args->hDstResource != 0, args);
    return status;
}

static HRESULT APIENTRY osvgpu_dxgi_resolve(DXGI_DDI_ARG_RESOLVESHAREDRESOURCE *args)
{
    osvgpu_umd_device *device;
    osvgpu_umd_resource *resource;
    if (args == NULL || (device = osvgpu_dxgi_device(args->hDevice)) == NULL ||
        (resource = osvgpu_dxgi_resource(args->hResource, device)) == NULL)
        return E_INVALIDARG;
    if (resource->desc.format == OSVGPU_DXGI_FORMAT_RGBA32_FLOAT ||
        (osvgpu_color_is_offscreen_float(resource->desc.format) &&
         !(osvgpu_shared_capture_fp16(device) &&
           resource->desc.format == OSVGPU_DXGI_FORMAT_RGBA16_FLOAT &&
           resource->desc.flags == 0)))
        return DXGI_ERROR_UNSUPPORTED;
    return osvgpu_submit_pending_render(device);
}

/* The runtime may move its driver dispatch table during Present. We retain
 * its current location; no function-entry pointers are cached elsewhere. */
static void APIENTRY osvgpu_relocate_device_funcs(D3D10DDI_HDEVICE handle,
    D3D10DDI_DEVICEFUNCS *functions)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    if (device == NULL || functions == NULL)
        return;
    device->device_functions = functions;
#if OSVGPU_DDI_TRACE
    osvgpu_trace_ddi("RelocateDeviceFuncs updated\r\n",
        sizeof("RelocateDeviceFuncs updated\r\n") - 1);
#endif
}

_Static_assert(offsetof(D3D10DDI_DEVICEFUNCS, pfnRelocateDeviceFuncs) == 55 * sizeof(void *),
    "D3D10 relocation callback ABI");

static BOOL osvgpu_array_sample_capable(const osvgpu_umd_device *device)
{
    const UINT required = OSVGPU_UMD_FEATURE_TILED_ARRAY | OSVGPU_UMD_FEATURE_ARRAY_SAMPLE;
    return device->adapter && (device->adapter->adapter_info.features & required) == required;
}

static BOOL osvgpu_bgra_srgb_array_capable(const osvgpu_umd_device *device)
{
    return OSVGPU_INTERNAL_BGRA_SRGB_ARRAY && osvgpu_array_sample_capable(device) &&
        (device->adapter->adapter_info.features & OSVGPU_UMD_FEATURE_BGRA_SRGB_ARRAY);
}

static BOOL osvgpu_bc3_sample_capable(const osvgpu_umd_device *device)
{
    return OSVGPU_INTERNAL_BC3_SAMPLE && device->adapter &&
        (device->adapter->adapter_info.features & OSVGPU_UMD_FEATURE_BC3_SAMPLE);
}

static BOOL osvgpu_rg32_float_capable(const osvgpu_umd_device *device)
{
    return device->adapter &&
        (device->adapter->adapter_info.features & OSVGPU_UMD_FEATURE_RG32_FLOAT);
}

static BOOL osvgpu_bc1_srgb_sample_capable(const osvgpu_umd_device *device)
{
    const UINT required = OSVGPU_UMD_FEATURE_BC1_SRGB_STORAGE |
        OSVGPU_UMD_FEATURE_BC1_SRGB_SAMPLE;
    return OSVGPU_INTERNAL_BC1_SRGB_SAMPLE && device->adapter &&
        (device->adapter->adapter_info.features & required) == required;
}

static BOOL osvgpu_bc1_mip_sample_capable(const osvgpu_umd_device *device)
{
    return OSVGPU_BC1_MIP_SAMPLE_BUILD && osvgpu_bc1_srgb_sample_capable(device) &&
        (device->adapter->adapter_info.features & OSVGPU_UMD_FEATURE_TILED_BC1_SRGB);
}

static BOOL osvgpu_bc3_mip_sample_capable(const osvgpu_umd_device *device)
{
    const UINT required = OSVGPU_UMD_FEATURE_TILED_BC3 | OSVGPU_UMD_FEATURE_BC3_MIP_SAMPLE;
    return OSVGPU_INTERNAL_BC3_MIP_SAMPLE && device->adapter &&
        (device->adapter->adapter_info.features & required) == required;
}

#include "osvgpu_umd_retire.inc"
#include "osvgpu_umd_shader.inc"
#include "osvgpu_umd_rename.inc"
#include "osvgpu_umd_pipeline.inc"
#include "osvgpu_umd_compute.inc"
#if OSVGPU_INTERNAL_D3D11_COMPUTE
#include "osvgpu_umd_compute_general.inc"
#endif
#if OSVGPU_INTERNAL_D3D11_DDI
#include "osvgpu_umd_compute_public.inc"
#endif
#include "osvgpu_umd_states.inc"
static HRESULT osvgpu_copy_region_now(osvgpu_umd_device *device,
    osvgpu_umd_resource *dst, UINT dst_sub, UINT x, UINT y, UINT z,
    osvgpu_umd_resource *src, UINT src_sub, const D3D10_DDI_BOX *box);

static HRESULT osvgpu_get_tiled_render_backing(osvgpu_umd_resource *target,
    UINT mip, osvgpu_umd_resource **out)
{
    if (mip >= OSVGPU_MAX_MIP_LEVELS) return E_INVALIDARG;
    if (target->tiled_render_backing[mip]) {
        *out = target->tiled_render_backing[mip];
        return S_OK;
    }
    struct osvgpu_mip_layout layout;
    if (osvgpu_color_mip_layout_make(target->desc.format, max(1u,target->desc.width >> mip),
            max(1u,target->desc.height >> mip),1,&layout))
        return DXGI_ERROR_UNSUPPORTED;
    osvgpu_umd_resource *backing = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*backing));
    if (!backing) return E_OUTOFMEMORY;
    backing->magic = OSVGPU_UMD_RESOURCE_HANDLE_MAGIC;
    backing->device = target->device;
    backing->usage = D3D10_DDI_USAGE_DEFAULT;
    backing->bind_flags = D3D10_DDI_BIND_RENDER_TARGET;
    backing->desc = target->desc;
    backing->desc.flags = OSVGPU_UMD_RESOURCE_TILED_MIPS | (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    backing->desc.width = layout.levels[0].width;
    backing->desc.height = layout.levels[0].height;
    backing->desc.pitch = layout.levels[0].row_bytes;
    backing->desc.allocation_bytes = (layout.bytes + 4095u) & ~4095u;
    backing->desc.gpu_virtual_address = 0;
    backing->pixels = VirtualAlloc(NULL, backing->desc.allocation_bytes,
        MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!backing->pixels) {
        HeapFree(GetProcessHeap(), 0, backing);
        return E_OUTOFMEMORY;
    }
    backing->desc.user_address = (UINT64)(ULONG_PTR)backing->pixels;
    HRESULT status = osvgpu_allocate_internal_buffer(backing);
    if (FAILED(status)) {
        osvgpu_release_internal_buffer(backing);
        HeapFree(GetProcessHeap(), 0, backing);
        return status;
    }
    target->tiled_render_backing[mip] = backing;
    *out = backing;
    return S_OK;
}

static BOOL osvgpu_aniso_unrestricted_lod(const D3D10_DDI_SAMPLER_DESC *d)
{
    return d->MipLODBias == 0 && d->MinLOD <= 0 && d->MaxLOD >= 15.99609375f;
}

#ifdef OSVGPU_WOW64_UMD
#include "osvgpu_wow64_draw_receipt.h"

static SRWLOCK osvgpu_wow64_receipt_lock = SRWLOCK_INIT;
static DWORD osvgpu_wow64_receipt_thread;
static UINT osvgpu_wow64_creates;
static struct osvgpu_wow64_draw_receipt osvgpu_wow64_receipt;

__declspec(dllexport) BOOL WINAPI OsvgpuWow64DrawReceipt(
    struct osvgpu_wow64_draw_receipt *receipt)
{
    AcquireSRWLockExclusive(&osvgpu_wow64_receipt_lock);
    const BOOL valid = osvgpu_wow64_creates == 1 &&
        osvgpu_wow64_receipt_thread == GetCurrentThreadId();
    if (valid) {
        *receipt = osvgpu_wow64_receipt;
        osvgpu_wow64_receipt.drawn = 0;
        osvgpu_wow64_receipt.draws = 0;
        osvgpu_wow64_receipt.compiler = NULL;
    }
    ReleaseSRWLockExclusive(&osvgpu_wow64_receipt_lock);
    return valid;
}

static void osvgpu_record_wow64_draw(osvgpu_umd_device *device, HMODULE compiler)
{
    AcquireSRWLockExclusive(&osvgpu_wow64_receipt_lock);
    if (osvgpu_wow64_receipt_thread == GetCurrentThreadId()) {
        osvgpu_wow64_receipt.drawn = (ULONG_PTR)device;
        if (osvgpu_wow64_receipt.draws < 2) ++osvgpu_wow64_receipt.draws;
        osvgpu_wow64_receipt.compiler = compiler;
    }
    ReleaseSRWLockExclusive(&osvgpu_wow64_receipt_lock);
}
#endif

#if OSVGPU_INTERNAL_GEOMETRY_DRAW
/* Private receipt for the single-threaded qualification probe. Consume each
 * draw receipt once. Multiple qualified device creations invalidate the run. */
static SRWLOCK osvgpu_geometry_receipt_lock = SRWLOCK_INIT;
static DWORD osvgpu_geometry_receipt_thread;
static ULONG_PTR osvgpu_geometry_created_device;
static ULONG_PTR osvgpu_geometry_draw_device;
static UINT osvgpu_geometry_creates, osvgpu_geometry_draws;
static BOOL osvgpu_geometry_draw_used_gs;

__declspec(dllexport) BOOL WINAPI OsvgpuGeometryQualificationReceipt(
    ULONG_PTR *created, ULONG_PTR *drawn, UINT *draws, BOOL *used_gs)
{
    AcquireSRWLockExclusive(&osvgpu_geometry_receipt_lock);
    const BOOL valid = osvgpu_geometry_creates == 1 &&
        osvgpu_geometry_receipt_thread == GetCurrentThreadId();
    if (valid) {
        *created = osvgpu_geometry_created_device;
        *drawn = osvgpu_geometry_draw_device;
        *draws = osvgpu_geometry_draws;
        *used_gs = osvgpu_geometry_draw_used_gs;
        osvgpu_geometry_draw_device = 0;
        osvgpu_geometry_draws = 0;
        osvgpu_geometry_draw_used_gs = FALSE;
    }
    ReleaseSRWLockExclusive(&osvgpu_geometry_receipt_lock);
    return valid;
}

static void osvgpu_record_qualified_draw(osvgpu_umd_device *device, BOOL used_gs)
{
    AcquireSRWLockExclusive(&osvgpu_geometry_receipt_lock);
    if (osvgpu_geometry_receipt_thread == GetCurrentThreadId()) {
        osvgpu_geometry_draw_device = (ULONG_PTR)device;
        if (osvgpu_geometry_draws < 2) ++osvgpu_geometry_draws;
        osvgpu_geometry_draw_used_gs = used_gs;
    }
    ReleaseSRWLockExclusive(&osvgpu_geometry_receipt_lock);
}
#endif

#if OSVGPU_INTERNAL_SPIRV_SUBMIT
#include "osvgpu_umd_spirv.inc"
#endif
#include "osvgpu_umd_draw.inc"

static osvgpu_umd_resource *osvgpu_dsv_resource(osvgpu_umd_device *device,
    D3D10DDI_HRESOURCE handle, DXGI_FORMAT format,
    const D3D10DDIARG_TEX2D_DEPTHSTENCILVIEW *subresource)
{
    if (!osvgpu_depth_sample_bytes(format) || subresource->MipSlice ||
        subresource->FirstArraySlice || subresource->ArraySize != 1)
        return NULL;
    osvgpu_umd_resource *resource = osvgpu_resource_from_handle(handle);
    if (!resource || resource->device != device || !resource->allocated ||
        (resource->desc.flags != OSVGPU_UMD_RESOURCE_DEPTH &&
         !osvgpu_depth_msaa_format(format, osvgpu_depth_samples(resource->desc.flags))) ||
        resource->desc.format != format)
        return NULL;
    return resource;
}

static osvgpu_umd_resource *osvgpu_dsv_resource_10(osvgpu_umd_device *device,
    const D3D10DDIARG_CREATEDEPTHSTENCILVIEW *args)
{
    if (!device || !args || args->ResourceDimension != D3D10DDIRESOURCE_TEXTURE2D)
        return NULL;
    return osvgpu_dsv_resource(device, args->hDrvResource, args->Format, &args->Tex2D);
}

static osvgpu_umd_resource *osvgpu_dsv_resource_11(osvgpu_umd_device *device,
    const D3D11DDIARG_CREATEDEPTHSTENCILVIEW *args)
{
    /* Draw and clear have no per-view read-only aspect enforcement. */
    if (!device || !args || args->Flags || args->ResourceDimension != D3D10DDIRESOURCE_TEXTURE2D)
        return NULL;
    osvgpu_umd_resource *resource =
        osvgpu_dsv_resource(device, args->hDrvResource, args->Format, &args->Tex2D);
    if (!resource || !(resource->bind_flags & D3D10_DDI_BIND_DEPTH_STENCIL) ||
        resource->texture_1d)
        return NULL;
    return resource;
}

static SIZE_T APIENTRY osvgpu_calc_dsv(D3D10DDI_HDEVICE handle,
    const D3D10DDIARG_CREATEDEPTHSTENCILVIEW *args)
{
    return osvgpu_dsv_resource_10(osvgpu_device_from_handle(handle), args) ?
        sizeof(osvgpu_umd_dsv) : OSVGPU_REFUSED_SIZE;
}

static SIZE_T APIENTRY osvgpu_calc_dsv_11(D3D10DDI_HDEVICE handle,
    const D3D11DDIARG_CREATEDEPTHSTENCILVIEW *args)
{
    return osvgpu_dsv_resource_11(osvgpu_device_from_handle(handle), args) ?
        sizeof(osvgpu_umd_dsv) : OSVGPU_REFUSED_SIZE;
}

static void osvgpu_init_dsv(osvgpu_umd_device *device, osvgpu_umd_dsv *view,
    osvgpu_umd_resource *resource)
{
    view->resource = resource;
    view->next = device->depth_views;
    device->depth_views = view;
}

static void APIENTRY osvgpu_create_dsv(D3D10DDI_HDEVICE handle,
    const D3D10DDIARG_CREATEDEPTHSTENCILVIEW *args, D3D10DDI_HDEPTHSTENCILVIEW view,
    D3D10DDI_HRTDEPTHSTENCILVIEW runtime)
{
    (void)runtime;
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    if (!device)
        return;
    osvgpu_umd_resource *resource = view.pDrvPrivate ?
        osvgpu_dsv_resource_10(device, args) : NULL;
    if (!resource) {
        osvgpu_shader_error(device);
        return;
    }
    osvgpu_init_dsv(device, view.pDrvPrivate, resource);
}

static void APIENTRY osvgpu_create_dsv_11(D3D10DDI_HDEVICE handle,
    const D3D11DDIARG_CREATEDEPTHSTENCILVIEW *args, D3D10DDI_HDEPTHSTENCILVIEW view,
    D3D10DDI_HRTDEPTHSTENCILVIEW runtime)
{
    (void)runtime;
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    if (!device)
        return;
    osvgpu_umd_resource *resource = view.pDrvPrivate ?
        osvgpu_dsv_resource_11(device, args) : NULL;
    if (!resource) {
        osvgpu_shader_error_at(device, E_INVALIDARG, __FILE__, __LINE__);
        return;
    }
    osvgpu_init_dsv(device, view.pDrvPrivate, resource);
}

/* Used by the ABI fixture until the rest of the 11.0 table is ready. */
static inline void osvgpu_set_dsv_callbacks_11(D3D11DDI_DEVICEFUNCS *funcs)
{
    funcs->pfnCalcPrivateDepthStencilViewSize = osvgpu_calc_dsv_11;
    funcs->pfnCreateDepthStencilView = osvgpu_create_dsv_11;
}

static void APIENTRY osvgpu_destroy_dsv(D3D10DDI_HDEVICE handle,
    D3D10DDI_HDEPTHSTENCILVIEW view_handle)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    if (!device || !view_handle.pDrvPrivate) return;
    osvgpu_umd_dsv **link = &device->depth_views;
    while (*link && *link != view_handle.pDrvPrivate) link = &(*link)->next;
    if (!*link) { osvgpu_shader_error(device); return; }
    osvgpu_umd_dsv *view = *link;
    *link = view->next;
    if (device->depth_view == view) device->depth_view = NULL;
    memset(view, 0, sizeof(*view));
}

static void APIENTRY osvgpu_clear_dsv(D3D10DDI_HDEVICE handle,
    D3D10DDI_HDEPTHSTENCILVIEW view_handle, UINT flags, FLOAT depth, UINT8 stencil);

#if OSVGPU_EXPERIMENTAL_D3D10_1
static BOOL osvgpu_is_10_1(UINT version)
{
    return version == D3D10_1_DDI_INTERFACE_VERSION ||
           version == D3D10_1_7_DDI_INTERFACE_VERSION;
}

static void APIENTRY osvgpu_relocate_10_1(D3D10DDI_HDEVICE handle,
    D3D10_1DDI_DEVICEFUNCS *functions)
{
    /* This field retains the table address without dereferencing it. */
    osvgpu_relocate_device_funcs(handle,(D3D10DDI_DEVICEFUNCS *)functions);
}

static BOOL osvgpu_translate_srv_10_1(const D3D10_1DDIARG_CREATESHADERRESOURCEVIEW *src,
    D3D10DDIARG_CREATESHADERRESOURCEVIEW *dst)
{
    if (!src) return FALSE;
    *dst = (D3D10DDIARG_CREATESHADERRESOURCEVIEW){0};
    dst->hDrvResource = src->hDrvResource;
    dst->Format = src->Format;
    dst->ResourceDimension = src->ResourceDimension;
    switch (src->ResourceDimension) {
    case D3D10DDIRESOURCE_BUFFER: dst->Buffer = src->Buffer; return TRUE;
    case D3D10DDIRESOURCE_TEXTURE1D: dst->Tex1D = src->Tex1D; return TRUE;
    case D3D10DDIRESOURCE_TEXTURE2D: dst->Tex2D = src->Tex2D; return TRUE;
    case D3D10DDIRESOURCE_TEXTURECUBE:
        if (src->TexCube.First2DArrayFace || src->TexCube.NumCubes != 1)
            return FALSE;
        dst->TexCube.MostDetailedMip = src->TexCube.MostDetailedMip;
        dst->TexCube.MipLevels = src->TexCube.MipLevels;
        return TRUE;
    default: return FALSE;
    }
}

static SIZE_T APIENTRY osvgpu_calc_srv_10_1(D3D10DDI_HDEVICE handle,
    const D3D10_1DDIARG_CREATESHADERRESOURCEVIEW *args)
{
    D3D10DDIARG_CREATESHADERRESOURCEVIEW desc;
    return osvgpu_translate_srv_10_1(args,&desc) ? osvgpu_calc_srv(handle,&desc) : OSVGPU_REFUSED_SIZE;
}

static void APIENTRY osvgpu_create_srv_10_1(D3D10DDI_HDEVICE handle,
    const D3D10_1DDIARG_CREATESHADERRESOURCEVIEW *args,
    D3D10DDI_HSHADERRESOURCEVIEW view, D3D10DDI_HRTSHADERRESOURCEVIEW runtime)
{
    D3D10DDIARG_CREATESHADERRESOURCEVIEW desc;
    osvgpu_create_srv(handle,osvgpu_translate_srv_10_1(args,&desc) ? &desc : NULL,
        view,runtime);
}

_Static_assert(offsetof(D3D10_1DDI_DEVICEFUNCS,pfnResourceConvert) ==
    sizeof(D3D10DDI_DEVICEFUNCS), "D3D10.1 conversion callbacks follow the common table");

static void osvgpu_init_10_1_table(D3D10_1DDI_DEVICEFUNCS *functions,
    const D3D10DDI_DEVICEFUNCS *common)
{
    memset(functions,0,sizeof(*functions));
    memcpy(functions,common,sizeof(*common));
    functions->pfnRelocateDeviceFuncs = osvgpu_relocate_10_1;
    functions->pfnCalcPrivateShaderResourceViewSize = osvgpu_calc_srv_10_1;
    functions->pfnCreateShaderResourceView = osvgpu_create_srv_10_1;
#define OSVGPU_DDI_COMMON(slot, callback)
#define OSVGPU_DDI_QUALIFIED(slot, callback)
#define OSVGPU_DDI_10_1(slot, callback) functions->slot = callback;
#include "osvgpu_umd_device_slots.inc"
#undef OSVGPU_DDI_10_1
#undef OSVGPU_DDI_QUALIFIED
#undef OSVGPU_DDI_COMMON
}
#endif

static inline void osvgpu_set_resource_callbacks_11(D3D11DDI_DEVICEFUNCS *funcs);
static inline void osvgpu_set_om_callbacks_11(D3D11DDI_DEVICEFUNCS *funcs);

/* The runtime supplies a D3D11 table only for a negotiated 11.0 interface.
 * CreateDevice builds it only with OSVGPU_INTERNAL_D3D11_DDI (card #284). With
 * that switch, default off, GetSupportedVersions also offers 11.0 at the 10.x
 * pipeline level (card #316). A default build offers none until all required
 * 11.0 callbacks and feature semantics have been qualified (card #282). */
static void APIENTRY osvgpu_relocate_11(D3D10DDI_HDEVICE handle,
    D3D11DDI_DEVICEFUNCS *functions)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    if (device != NULL && functions != NULL)
        device->device_functions = (D3D10DDI_DEVICEFUNCS *)functions;
}

#if OSVGPU_INTERNAL_D3D11_DDI
#include "osvgpu_umd_d3d11_stubs.inc"
#endif

static void __attribute__((used)) osvgpu_init_11_table(D3D11DDI_DEVICEFUNCS *functions,
    const osvgpu_umd_device *device)
{
    memset(functions, 0, sizeof(*functions));
#define OSVGPU_DDI_COMMON(slot, callback) functions->slot = callback;
#define OSVGPU_DDI_QUALIFIED(slot, callback) \
    if (device != NULL && device->qualify_rgba8_4x) functions->slot = callback;
#define OSVGPU_DDI_10_1(slot, callback) functions->slot = callback;
#include "osvgpu_umd_device_slots.inc"
#undef OSVGPU_DDI_10_1
#undef OSVGPU_DDI_QUALIFIED
#undef OSVGPU_DDI_COMMON
    functions->pfnRelocateDeviceFuncs = osvgpu_relocate_11;
    functions->pfnCalcPrivateBlendStateSize = osvgpu_calc_private_blend_10_1_state_size;
    functions->pfnCreateBlendState = osvgpu_create_blend_10_1_state;
#if OSVGPU_INTERNAL_STREAM_OUTPUT
    functions->pfnCalcPrivateGeometryShaderWithStreamOutput = osvgpu_calc_gs_so_11;
    functions->pfnCreateGeometryShaderWithStreamOutput = osvgpu_create_gs_so_11;
#endif
    osvgpu_set_srv_callbacks_11(functions);
    osvgpu_set_uav_callbacks_11(functions);
    if (device != NULL && device->qualify_compute_prepare)
        osvgpu_set_compute_prepare_callbacks_11(functions);
    osvgpu_set_dsv_callbacks_11(functions);
    osvgpu_set_resource_callbacks_11(functions);
    osvgpu_set_om_callbacks_11(functions);
    functions->pfnDrawInstancedIndirect = osvgpu_draw_instanced_indirect;
    functions->pfnDrawIndexedInstancedIndirect = osvgpu_draw_indexed_instanced_indirect;
#if OSVGPU_INTERNAL_D3D11_DDI
    functions->pfnCalcPrivateTessellationShaderSize = osvgpu_11_calc_tessellation_shader_size;
    functions->pfnCreateHullShader = osvgpu_11_create_hull_shader;
    functions->pfnCreateDomainShader = osvgpu_11_create_domain_shader;
    functions->pfnCsSetConstantBuffers = osvgpu_cs_cbufs;
    functions->pfnCsSetShaderResources = osvgpu_cs_resources;
    functions->pfnCsSetSamplers = osvgpu_cs_samplers;
    functions->pfnCalcPrivateGeometryShaderWithStreamOutput = osvgpu_calc_gs_so_11;
    functions->pfnCreateGeometryShaderWithStreamOutput = osvgpu_create_gs_so_11;
    if (device && device->public_compute) {
        functions->pfnCreateComputeShader = osvgpu_public_create_cs;
        functions->pfnCsSetShader = osvgpu_public_bind_cs;
        functions->pfnCsSetUnorderedAccessViews = osvgpu_cs_set_uav_11;
        functions->pfnDispatch = osvgpu_public_dispatch;
    }
    functions->pfnPsSetShaderWithIfaces = osvgpu_bind_ps_with_ifaces;
    functions->pfnVsSetShaderWithIfaces = osvgpu_bind_vs_with_ifaces;
    functions->pfnHsSetShader = osvgpu_bind_hs;
    functions->pfnHsSetShaderResources = osvgpu_hs_resources;
    functions->pfnHsSetSamplers = osvgpu_hs_samplers;
    functions->pfnHsSetConstantBuffers = osvgpu_hs_cbufs;
    functions->pfnDsSetShader = osvgpu_bind_ds;
    functions->pfnDsSetShaderResources = osvgpu_ds_resources;
    functions->pfnDsSetSamplers = osvgpu_ds_samplers;
    functions->pfnDsSetConstantBuffers = osvgpu_ds_cbufs;
    osvgpu_fill_11_stubs(functions); /* last: only what is still empty */
    /* Over the 10.x size query, which refuses compute (card #316). */
    functions->pfnCalcPrivateShaderSize = osvgpu_11_calc_shader_size;
#if OSVGPU_INTERNAL_D3D11_COMPUTE
    if (device && device->compute_bound)
        osvgpu_set_compute_general_callbacks_11(functions);
#endif
#endif
}

#if OSVGPU_INTERNAL_D3D11_DDI
/* Class instances need shader linkage. An empty instance list uses the
 * same shader and ownership checks as the ordinary stage setter. */
#define OSVGPU_11_STATIC_SHADER(stage, bind) \
static void APIENTRY osvgpu_11_static_##stage(D3D10DDI_HDEVICE h, D3D10DDI_HSHADER shader, \
    UINT count, CONST UINT *instances, CONST D3D11DDIARG_POINTERDATA *data) \
{ \
    (void)instances; (void)data; \
    if (count) osvgpu_11_refuse(h); else bind(h, shader); \
}
OSVGPU_11_STATIC_SHADER(vs, osvgpu_bind_vs)
OSVGPU_11_STATIC_SHADER(ps, osvgpu_bind_ps)
OSVGPU_11_STATIC_SHADER(gs, osvgpu_bind_gs)
OSVGPU_11_STATIC_SHADER(hs, osvgpu_bind_hs)
OSVGPU_11_STATIC_SHADER(ds, osvgpu_bind_ds)
OSVGPU_11_STATIC_SHADER(cs, osvgpu_public_bind_cs)
#undef OSVGPU_11_STATIC_SHADER

static void APIENTRY osvgpu_dispatch_11_0(D3D10DDI_HDEVICE h, UINT x, UINT y, UINT z)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(h);
    if (device && !device->predicate_skip) osvgpu_public_dispatch(h, x, y, z);
}

static void APIENTRY osvgpu_dispatch_indirect_11_0(D3D10DDI_HDEVICE h,
    D3D10DDI_HRESOURCE arguments, UINT offset)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(h);
    UINT groups[3];
    if (!device || device->predicate_skip) return;
    if (FAILED(osvgpu_read_indirect_args(device, arguments, offset, groups, sizeof(groups)))) {
        osvgpu_11_refuse(h);
        return;
    }
    osvgpu_public_dispatch(h, groups[0], groups[1], groups[2]);
}

static void osvgpu_init_11_0_table(D3D11DDI_DEVICEFUNCS *f, const osvgpu_umd_device *d)
{
    osvgpu_init_11_table(f, d);
#if OSVGPU_INTERNAL_STREAM_OUTPUT
    f->pfnDrawAuto = osvgpu_draw_auto;
#else
    f->pfnDrawAuto = osvgpu_draw_auto_10;
#endif
    f->pfnSetTextFilterSize = osvgpu_set_text_filter_size;
    f->pfnVsSetShaderWithIfaces = osvgpu_11_static_vs;
    f->pfnPsSetShaderWithIfaces = osvgpu_11_static_ps;
    f->pfnGsSetShaderWithIfaces = osvgpu_11_static_gs;
    f->pfnHsSetShaderWithIfaces = osvgpu_11_static_hs;
    f->pfnDsSetShaderWithIfaces = osvgpu_11_static_ds;
    if (d && d->public_compute) {
        f->pfnCsSetShaderWithIfaces = osvgpu_11_static_cs;
        f->pfnDispatch = osvgpu_dispatch_11_0;
        f->pfnDispatchIndirect = osvgpu_dispatch_indirect_11_0;
    }
}

#include "osvgpu_umd_d3d11_1.inc"

/* The 11.0 interfaces, whose device table is D3D11DDI_DEVICEFUNCS. */
static BOOL osvgpu_is_11(UINT version)
{
    return version == D3D11_0_DDI_INTERFACE_VERSION ||
           version == D3D11_0_7_DDI_INTERFACE_VERSION;
}
#endif

static BOOL osvgpu_supports_device_interface(UINT interface_version)
{
#if OSVGPU_EXPERIMENTAL_D3D10_1
    if (osvgpu_is_10_1(interface_version)) return TRUE;
#endif
#if OSVGPU_INTERNAL_D3D11_DDI
    if (interface_version == D3D11_1_DDI_INTERFACE_VERSION || osvgpu_is_11(interface_version)) return TRUE;
#endif
    return interface_version == D3D10_0_DDI_INTERFACE_VERSION ||
           interface_version == D3D10_0_7_DDI_INTERFACE_VERSION;
}

#if OSVGPU_INTERNAL_D3D11_DDI
static BOOL osvgpu_fl11_trial_available(const osvgpu_umd_adapter *adapter)
{
#if OSVGPU_INTERNAL_D3D11_COMPUTE
    if (osvgpu_d3d11_compute_capable(adapter)) return TRUE;
#endif
    return OSVGPU_INTERNAL_D3D11_FL11 && adapter &&
        (adapter->adapter_info.features3 & OSVGPU_UMD_FEATURE3_ISOLATED_GENERAL_COMPUTE);
}
#endif

static HRESULT APIENTRY osvgpu_create_device(
    D3D10DDI_HADAPTER adapter_handle, D3D10DDIARG_CREATEDEVICE *args)
{
    osvgpu_umd_adapter *adapter = osvgpu_adapter_from_handle(adapter_handle);
    osvgpu_umd_device *device;
    D3D10DDI_DEVICEFUNCS *funcs;
    HRESULT status;
#if OSVGPU_DDI_TRACE
    if (args != NULL) {
        UINT missing = 0;
        osvgpu_trace_status("CreateDevice requested interface", (HRESULT)args->Interface);
        osvgpu_trace_status("CreateDevice runtime version", (HRESULT)args->Version);
        osvgpu_trace_status("CreateDevice requested flags", (HRESULT)args->Flags);
        if (!osvgpu_supports_device_interface(args->Interface)) {
            missing = 0xfffffffeu; /* unsupported table: do not inspect it */
        } else if (args->pKTCallbacks == NULL) {
            missing = 0xffffffffu;
        } else {
            missing |= args->pKTCallbacks->pfnAllocateCb == NULL ? 1u : 0;
            missing |= args->pKTCallbacks->pfnDeallocateCb == NULL ? 2u : 0;
            missing |= args->pKTCallbacks->pfnEscapeCb == NULL ? 4u : 0;
            missing |= args->pKTCallbacks->pfnRenderCb == NULL ? 8u : 0;
            missing |= args->pKTCallbacks->pfnCreateContextCb == NULL ? 16u : 0;
            missing |= args->pKTCallbacks->pfnDestroyContextCb == NULL ? 32u : 0;
            missing |= args->pKTCallbacks->pfnLockCb == NULL ? 64u : 0;
            missing |= args->pKTCallbacks->pfnUnlockCb == NULL ? 128u : 0;
            missing |= args->pKTCallbacks->pfnCreatePagingQueueCb == NULL ? 256u : 0;
            missing |= args->pKTCallbacks->pfnDestroyPagingQueueCb == NULL ? 512u : 0;
            missing |= args->pKTCallbacks->pfnMakeResidentCb == NULL ? 1024u : 0;
            missing |= args->pKTCallbacks->pfnEvictCb == NULL ? 2048u : 0;
            missing |= args->pKTCallbacks->pfnWaitForSynchronizationObjectFromCpuCb == NULL ? 4096u : 0;
        }
        if (osvgpu_supports_device_interface(args->Interface) &&
            (args->pUMCallbacks == NULL || args->pUMCallbacks->pfnSetErrorCb == NULL))
            missing |= 8192u;
        osvgpu_trace_status("CreateDevice missing callback mask", (HRESULT)missing);
    }
#endif

    if (adapter == NULL || args == NULL ||
        !osvgpu_supports_device_interface(args->Interface) ||
        args->pKTCallbacks == NULL || args->pKTCallbacks->pfnAllocateCb == NULL ||
        args->pKTCallbacks->pfnDeallocateCb == NULL ||
        args->pKTCallbacks->pfnEscapeCb == NULL ||
        args->pKTCallbacks->pfnRenderCb == NULL ||
        args->pKTCallbacks->pfnCreateContextCb == NULL ||
        args->pKTCallbacks->pfnDestroyContextCb == NULL ||
        args->pKTCallbacks->pfnLockCb == NULL ||
        args->pKTCallbacks->pfnUnlockCb == NULL ||
        args->pKTCallbacks->pfnCreatePagingQueueCb == NULL ||
        args->pKTCallbacks->pfnDestroyPagingQueueCb == NULL ||
        args->pKTCallbacks->pfnMakeResidentCb == NULL ||
        args->pKTCallbacks->pfnEvictCb == NULL ||
        args->pKTCallbacks->pfnWaitForSynchronizationObjectFromCpuCb == NULL ||
        args->pUMCallbacks == NULL || args->pUMCallbacks->pfnSetErrorCb == NULL ||
        args->hDrvDevice.pDrvPrivate == NULL || args->pDeviceFuncs == NULL)
        return DXGI_ERROR_UNSUPPORTED;
#if OSVGPU_DDI_TRACE
    osvgpu_trace_ddi("CreateDevice entered\r\n",
                     sizeof("CreateDevice entered\r\n") - 1);
#endif

#if OSVGPU_INTERNAL_D3D11_DDI
    const BOOL fl11 = (osvgpu_is_11(args->Interface) || args->Interface == D3D11_1_DDI_INTERFACE_VERSION) &&
        D3D11DDI_EXTRACT_3DPIPELINELEVEL_FROM_FLAGS(args->Flags) == D3D11DDI_3DPIPELINELEVEL_11_0;
    if (fl11 && !osvgpu_fl11_trial_available(adapter)) return DXGI_ERROR_UNSUPPORTED;
#if OSVGPU_INTERNAL_D3D11_COMPUTE
    if (fl11 && args->Interface == D3D11_1_DDI_INTERFACE_VERSION &&
        !OSVGPU_INTERNAL_D3D11_FL11) return DXGI_ERROR_UNSUPPORTED;
#endif
#endif
    device = (osvgpu_umd_device *)args->hDrvDevice.pDrvPrivate;
    memset(device, 0, sizeof(*device));
    device->magic = OSVGPU_UMD_DEVICE_HANDLE_MAGIC;
    device->adapter = adapter;
#if OSVGPU_INTERNAL_D3D11_DDI
    device->fl11_trial_device = fl11;
#endif
    device->runtime_device = args->hRTDevice;
#if OSVGPU_INTERNAL_D3D11_DDI
    device->d3d11_viewport_draws = osvgpu_is_11(args->Interface);
#endif
    device->sample_mask = UINT_MAX;
    device->text_filter_width = device->text_filter_height = 1;
#if OSVGPU_INTERNAL_RGBA8_4X && OSVGPU_ENABLE_D3D10_CLEAR
    /* 4x admission is fixed at device creation. In this build every device
     * has it unless its process sets OSVGPU_RGBA8_4X_QUALIFY=0. A browser
     * cannot be given the variable, and without a multisample answer ANGLE
     * reports no sample counts and Skia finds no renderable format
     * (card #586, notes/edge-skia-msaa-20261130.md). */
    WCHAR qualify[2];
    const DWORD qualify_length = GetEnvironmentVariableW(
        L"OSVGPU_RGBA8_4X_QUALIFY", qualify, ARRAYSIZE(qualify));
    device->qualify_rgba8_4x = qualify_length == 0 ?
        GetLastError() == ERROR_ENVVAR_NOT_FOUND :
        qualify_length == 1 && qualify[0] == L'1';
#endif
#if OSVGPU_INTERNAL_SPIRV_SUBMIT
    WCHAR spirv_qualify[2];
    device->qualify_spirv =
        (adapter->adapter_info.features & OSVGPU_UMD_FEATURE_SPIRV_SUBMIT) &&
        GetEnvironmentVariableW(L"OSVGPU_SPIRV_DRAW_QUALIFY",
            spirv_qualify, ARRAYSIZE(spirv_qualify)) == 1 && spirv_qualify[0] == L'1';
#endif
#if OSVGPU_INTERNAL_GEOMETRY_DRAW
    WCHAR geometry_qualify[2];
    device->qualify_geometry_draw =
        (adapter->adapter_info.features & OSVGPU_UMD_FEATURE_GEOMETRY_DRAW) &&
        (device->fl11_trial_device ||
         (GetEnvironmentVariableW(L"OSVGPU_GEOMETRY_DRAW_QUALIFY",
             geometry_qualify, ARRAYSIZE(geometry_qualify)) == 1 && geometry_qualify[0] == L'1'));
    device->geometry_receipts = device->qualify_geometry_draw &&
        GetEnvironmentVariableW(L"OSVGPU_GEOMETRY_DRAW_RECEIPTS",
            geometry_qualify, ARRAYSIZE(geometry_qualify)) == 1 && geometry_qualify[0] == L'1';
#endif
#ifdef OSVGPU_WOW64_UMD
    WCHAR wow64_receipts[2];
    device->wow64_draw_receipts =
        GetEnvironmentVariableW(L"OSVGPU_WOW64_DRAW_RECEIPTS",
            wow64_receipts, ARRAYSIZE(wow64_receipts)) == 1 && wow64_receipts[0] == L'1';
#endif
    WCHAR trace_present[2];
    device->trace_present = GetEnvironmentVariableW(L"OSVGPU_PRESENT_TRACE",
        trace_present, ARRAYSIZE(trace_present)) == 1 && trace_present[0] == L'1';
    if (device->trace_present)
        InitOnceExecuteOnce(&osvgpu_present_trace_once, osvgpu_register_present_trace, NULL, NULL);
    /* A depth draw into a linear colour target (a swap-chain buffer or DWM
     * primary) renders to a tiled backing. By default the 2D engine fills it
     * and writes it back inside the draw's own GPU submission. For this
     * variable, 1 submits each GPU copy separately and 0 copies on the CPU
     * through runtime locks, which stalls on the GPU twice per draw. */
    device->gpu_color_copy = TRUE;
    device->batched_color_copy = TRUE;
    /* Set to 0 to copy between flip primaries on the CPU again. */
    WCHAR flip_copy[2];
    device->flip_copy = !(GetEnvironmentVariableW(L"OSVGPU_FLIP_COPY",
        flip_copy, ARRAYSIZE(flip_copy)) == 1 && flip_copy[0] == L'0');
    /* Set to 0 to lock allocations the GPU was never given (card #73). */
    WCHAR direct_upload[2];
    device->direct_upload = !(GetEnvironmentVariableW(L"OSVGPU_DIRECT_UPLOAD",
        direct_upload, ARRAYSIZE(direct_upload)) == 1 && direct_upload[0] == L'0');
    /* Set to 1 to make a flip wait on the CPU again. */
    WCHAR flip_wait[2];
    device->flip_wait = GetEnvironmentVariableW(L"OSVGPU_FLIP_WAIT",
        flip_wait, ARRAYSIZE(flip_wait)) == 1 && flip_wait[0] == L'1';
    /* Flipping to DXGI's optional primaries is off unless set to 1: with the
     * vGPU as the only display, one flip-on cold boot never logged on (card #45). */
    WCHAR flip_primaries[2];
    device->flip_primaries = GetEnvironmentVariableW(L"OSVGPU_FLIP_PRIMARIES",
        flip_primaries, ARRAYSIZE(flip_primaries)) == 1 && flip_primaries[0] == L'1';
    WCHAR gpu_copy[2];
    if (GetEnvironmentVariableW(L"OSVGPU_GPU_COLOR_COPY", gpu_copy, ARRAYSIZE(gpu_copy)) == 1) {
        device->gpu_color_copy = gpu_copy[0] == L'1' || gpu_copy[0] == L'2';
        device->batched_color_copy = gpu_copy[0] == L'2';
    }
    device->callbacks = args->pKTCallbacks;
    device->runtime_core = args->hRTCoreLayer;
    device->core_callbacks = args->pUMCallbacks;
#if OSVGPU_DDI_TRACE
    /* The runtime gives every device in a process the same callback code. */
    osvgpu_traced_core = *args->pUMCallbacks;
    osvgpu_runtime_set_error = args->pUMCallbacks->pfnSetErrorCb;
    osvgpu_traced_core.pfnSetErrorCb = osvgpu_traced_set_error;
    device->core_callbacks = &osvgpu_traced_core;
#endif
    device->device_functions = args->pDeviceFuncs;
    device->present_callback = args->DXGIBaseDDI.pDXGIBaseCallbacks != NULL ?
        args->DXGIBaseDDI.pDXGIBaseCallbacks->pfnPresentCb : NULL;
    device->last_error = S_OK;

#if OSVGPU_INTERNAL_D3D11_DDI
#if OSVGPU_INTERNAL_D3D11_COMPUTE
    if (osvgpu_is_11(args->Interface) && osvgpu_d3d11_compute_capable(adapter)) {
        device->compute_bound = osvgpu_d3d11_bind_compute(device);
        if (!device->compute_bound && fl11) {
            memset(device, 0, sizeof(*device));
            return DXGI_ERROR_UNSUPPORTED;
        }
    } else
#endif
    if ((osvgpu_is_11(args->Interface) || args->Interface == D3D11_1_DDI_INTERFACE_VERSION) &&
        (adapter->adapter_info.features3 & OSVGPU_UMD_FEATURE3_ISOLATED_GENERAL_COMPUTE)) {
        osvgpu_escape_packet packet = {.magic = OSVGPU_ESCAPE_MAGIC, .version = OSVGPU_ESCAPE_VERSION,
            .operation = OSVGPU_ESCAPE_BIND_COMPUTE_PROCESS};
        D3DDDICB_ESCAPE escape = {.hDevice = device->runtime_device.handle,
            .pPrivateDriverData = &packet, .PrivateDriverDataSize = sizeof(packet)};
        status = device->callbacks->pfnEscapeCb(adapter->runtime_adapter.handle, &escape);
        if (FAILED(status)) return status;
        device->public_compute = TRUE;
    }
#endif
    status = osvgpu_create_context(device);
    if (FAILED(status)) {
        memset(device, 0, sizeof(*device));
        return status;
    }
    status = osvgpu_create_paging_queue(device);
    if (FAILED(status)) {
        osvgpu_destroy_context(device);
        memset(device, 0, sizeof(*device));
        return status;
    }

    funcs = args->pDeviceFuncs;
#if OSVGPU_EXPERIMENTAL_D3D10_1
    D3D10DDI_DEVICEFUNCS common;
    const BOOL use_10_1 = osvgpu_is_10_1(args->Interface);
    if (use_10_1) funcs = &common;
#endif
    memset(funcs, 0, sizeof(*funcs));
#define OSVGPU_DDI_COMMON(slot, callback) funcs->slot = callback;
#define OSVGPU_DDI_QUALIFIED(slot, callback) \
    if (device->qualify_rgba8_4x) funcs->slot = callback;
#define OSVGPU_DDI_10_1(slot, callback)
#include "osvgpu_umd_device_slots.inc"
#undef OSVGPU_DDI_10_1
#undef OSVGPU_DDI_QUALIFIED
#undef OSVGPU_DDI_COMMON
#if OSVGPU_INTERNAL_STREAM_OUTPUT
    funcs->pfnCalcPrivateGeometryShaderWithStreamOutput = osvgpu_calc_gs_so_10;
    funcs->pfnCreateGeometryShaderWithStreamOutput = osvgpu_create_gs_so_10;
#endif
    funcs->pfnCalcPrivateResourceSize = osvgpu_calc_private_resource_size;
    funcs->pfnCalcPrivateShaderResourceViewSize = osvgpu_calc_srv;
    funcs->pfnCreateShaderResourceView = osvgpu_create_srv;
    funcs->pfnCreateResource = osvgpu_create_resource;
    funcs->pfnCalcPrivateDepthStencilViewSize = osvgpu_calc_dsv;
    funcs->pfnCreateDepthStencilView = osvgpu_create_dsv;
    funcs->pfnSetRenderTargets = osvgpu_set_render_targets;
    funcs->pfnSetTextFilterSize = osvgpu_set_text_filter_size;
#if OSVGPU_INTERNAL_STREAM_OUTPUT
    funcs->pfnDrawAuto = osvgpu_draw_auto;
#else
    funcs->pfnDrawAuto = osvgpu_draw_auto_10;
#endif
    funcs->pfnCalcPrivateGeometryShaderWithStreamOutput = osvgpu_calc_gs_so_10;
    funcs->pfnCreateGeometryShaderWithStreamOutput = osvgpu_create_gs_so_10;
    funcs->pfnCalcPrivateBlendStateSize =
        osvgpu_calc_private_blend_state_size;
    funcs->pfnCreateBlendState = osvgpu_create_blend_state;
#if OSVGPU_DDI_TRACE
    if (funcs->pfnCalcPrivateSamplerSize != NULL &&
        funcs->pfnCreateSampler != NULL && funcs->pfnDestroySampler != NULL)
        osvgpu_trace_ddi("Sampler table populated\r\n",
                         sizeof("Sampler table populated\r\n") - 1);
    else
        osvgpu_trace_ddi("Sampler table missing\r\n",
                         sizeof("Sampler table missing\r\n") - 1);
#endif
#if OSVGPU_DDI_TRACE
    osvgpu_trace_ddi("Resource and format callbacks populated\r\n",
        sizeof("Resource and format callbacks populated\r\n") - 1);
#endif
    funcs->pfnRelocateDeviceFuncs = osvgpu_relocate_device_funcs;
#if OSVGPU_EXPERIMENTAL_D3D10_1
    if (use_10_1) osvgpu_init_10_1_table(args->p10_1DeviceFuncs,&common);
#endif
#if OSVGPU_INTERNAL_D3D11_DDI
    /* For an 11.0 interface the runtime's table is a D3D11 one (card #284).
     * The builder clears all of it first, so none of the 10.0 layout written
     * through the same pointer above stays. */
    if (args->Interface == D3D11_1_DDI_INTERFACE_VERSION)
        osvgpu_init_11_1_table(args->p11_1DeviceFuncs, device);
    else if (osvgpu_is_11(args->Interface))
        osvgpu_init_11_0_table(args->p11DeviceFuncs, device);
#endif
#if OSVGPU_INTERNAL_D3D11_DDI
    if (args->Interface == D3D11_1_DDI_INTERFACE_VERSION && args->ppfnRetrieveSubObject)
        *args->ppfnRetrieveSubObject = osvgpu_subobject;
#endif
    if (args->DXGIBaseDDI.pDXGIDDIBaseFunctions != NULL) {
        DXGI_DDI_BASE_FUNCTIONS *dxgi = args->DXGIBaseDDI.pDXGIDDIBaseFunctions;
        dxgi->pfnPresent = osvgpu_dxgi_present;
        dxgi->pfnGetGammaCaps = osvgpu_dxgi_gamma;
        dxgi->pfnSetDisplayMode = osvgpu_dxgi_set_mode;
        dxgi->pfnSetResourcePriority = osvgpu_dxgi_priority;
        dxgi->pfnQueryResourceResidency = osvgpu_dxgi_residency;
        dxgi->pfnRotateResourceIdentities = osvgpu_dxgi_rotate;
        dxgi->pfnBlt = osvgpu_dxgi_blt;
        if (IS_DXGI1_1_BASE_FUNCTIONS(args->Interface, args->Version))
            args->DXGIBaseDDI.pDXGIDDIBaseFunctions2->pfnResolveSharedResource = osvgpu_dxgi_resolve;
#if OSVGPU_INTERNAL_D3D11_DDI
        if (IS_DXGI1_2_BASE_FUNCTIONS(args->Interface, args->Version)) {
            DXGI1_2_DDI_BASE_FUNCTIONS *base = args->DXGIBaseDDI.pDXGIDDIBaseFunctions3;
            base->pfnBlt1 = osvgpu_blt1;
            base->pfnOfferResources = osvgpu_offer;
            base->pfnReclaimResources = osvgpu_reclaim;
            if (IS_DXGI_MULTIPLANE_OVERLAY_FUNCTIONS(args->Interface, args->Version)) {
                base->pfnGetMultiplaneOverlayCaps = NULL;
                base->pfnGetMultiplaneOverlayFilterRange = NULL;
                base->pfnCheckMultiplaneOverlaySupport = NULL;
                base->pfnPresentMultiplaneOverlay = NULL;
            }
        }
#endif
    }
#if OSVGPU_INTERNAL_SPIRV_SUBMIT
    if (device->qualify_spirv && device->context_created)
        osvgpu_record_spirv_device(device);
#endif
#if OSVGPU_INTERNAL_GEOMETRY_DRAW
    if (device->geometry_receipts) {
        AcquireSRWLockExclusive(&osvgpu_geometry_receipt_lock);
        if (osvgpu_geometry_creates == 0) {
            osvgpu_geometry_created_device = (ULONG_PTR)device;
            osvgpu_geometry_receipt_thread = GetCurrentThreadId();
        }
        if (osvgpu_geometry_creates < 2) ++osvgpu_geometry_creates;
        ReleaseSRWLockExclusive(&osvgpu_geometry_receipt_lock);
    }
#endif
#ifdef OSVGPU_WOW64_UMD
    if (device->wow64_draw_receipts && device->context_created) {
        AcquireSRWLockExclusive(&osvgpu_wow64_receipt_lock);
        if (!osvgpu_wow64_creates) {
            osvgpu_wow64_receipt.created = (ULONG_PTR)device;
            osvgpu_wow64_receipt_thread = GetCurrentThreadId();
        }
        if (osvgpu_wow64_creates < 2) ++osvgpu_wow64_creates;
        ReleaseSRWLockExclusive(&osvgpu_wow64_receipt_lock);
    }
#endif
    /* Load the shader compiler now, not at the first shader (card #586). A
     * browser's GPU process makes its device first and then locks its sandbox
     * down; after that Windows refuses to load the compiler there
     * (ERROR_INVALID_IMAGE_HASH), the first shader fails and the device is
     * reported removed. A failed load here is kept for that shader to report. */
    (void)osvgpu_load_compiler(device);
#if OSVGPU_INTERNAL_D3D11_DDI
    InterlockedExchange(&osvgpu_last_created_ddi, args->Interface);
#endif
    return S_OK;
}

static HRESULT APIENTRY osvgpu_close_adapter(D3D10DDI_HADAPTER handle)
{
    osvgpu_umd_adapter *adapter = osvgpu_adapter_from_handle(handle);
    if (adapter == NULL)
        return E_INVALIDARG;
    HeapFree(GetProcessHeap(), 0, adapter);
    return S_OK;
}

static HRESULT APIENTRY osvgpu_get_supported_versions(
    D3D10DDI_HADAPTER handle, UINT32 *entry_count, UINT64 *versions)
{
    UINT32 capacity;
    (void)handle;
    if (entry_count == NULL)
        return E_INVALIDARG;
    capacity = *entry_count;
#if OSVGPU_DDI_TRACE
    osvgpu_trace_status("GetSupportedVersions capacity", (HRESULT)capacity);
    osvgpu_trace_status("GetSupportedVersions has output", versions != NULL);
#endif
#if !OSVGPU_ENABLE_D3D10_CLEAR
    *entry_count = 0;
    (void)capacity;
    (void)versions;
    return S_OK;
#else
#if OSVGPU_EXPERIMENTAL_D3D10_1
    *entry_count = 4;
#else
    *entry_count = 2;
#endif
#if OSVGPU_INTERNAL_D3D11_DDI
    /* Allow an 11.0 conformance probe on runtimes that prefer 11.1. */
    WCHAR limit[2];
    const UINT prefix = GetEnvironmentVariableW(L"OSVGPU_TEST_DDI_11_0", limit, 2) == 1 &&
        limit[0] == L'1' ? 2 : 3;
    *entry_count += prefix;
#endif
    if (versions == NULL)
        return S_OK;
    if (capacity < *entry_count)
        return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
    /* The Win7 runtime/scheduling version uses the D3D10 device table.
     * Keep the Vista entry for legacy D3D10 clients, with Win7 preferred. */
    versions[0] = D3D10_0_7_DDI_SUPPORTED;
    versions[1] = D3D10_0_DDI_SUPPORTED;
#if OSVGPU_EXPERIMENTAL_D3D10_1
    versions[0] = D3D10_1_7_DDI_SUPPORTED;
    versions[1] = D3D10_1_DDI_SUPPORTED;
    versions[2] = D3D10_0_7_DDI_SUPPORTED;
    versions[3] = D3D10_0_DDI_SUPPORTED;
#endif
#if OSVGPU_INTERNAL_D3D11_DDI
    /* GetCaps reports the available 3D pipeline levels. */
    memmove(versions + prefix, versions, (*entry_count - prefix) * sizeof(*versions));
    if (prefix == 3) versions[0] = D3D11_1_DDI_SUPPORTED;
    versions[prefix-2] = D3D11_0_7_DDI_SUPPORTED;
    versions[prefix-1] = D3D11_0_DDI_SUPPORTED;
#endif
#if OSVGPU_DDI_TRACE
    /* The whole list, in the order the runtime is given it (card #337). */
    for (UINT i = 0; i < *entry_count; ++i) {
        osvgpu_trace_status("GetSupportedVersions interface", (HRESULT)(versions[i] >> 32));
        osvgpu_trace_status("GetSupportedVersions build", (HRESULT)(UINT)versions[i]);
    }
#endif
    return S_OK;
#endif
}

static HRESULT APIENTRY osvgpu_get_caps(
    D3D10DDI_HADAPTER handle, CONST D3D10_2DDIARG_GETCAPS *args)
{
    (void)handle;
#if OSVGPU_DDI_TRACE
    if (args != NULL) {
        osvgpu_trace_status("GetCaps type", (HRESULT)args->Type);
        osvgpu_trace_status("GetCaps size", (HRESULT)args->DataSize);
        if (args->Type == D3D11DDICAPS_THREADING)
            osvgpu_trace_ddi("GetCaps threading\r\n",
                sizeof("GetCaps threading\r\n") - 1);
        else if (args->Type == D3D11DDICAPS_SHADER)
            osvgpu_trace_ddi("GetCaps shader\r\n",
                sizeof("GetCaps shader\r\n") - 1);
        else if (args->Type == D3D11DDICAPS_3DPIPELINESUPPORT)
            osvgpu_trace_ddi("GetCaps 3D pipeline\r\n",
                sizeof("GetCaps 3D pipeline\r\n") - 1);
        else
            osvgpu_trace_ddi("GetCaps other\r\n",
                sizeof("GetCaps other\r\n") - 1);
    }
#endif
    if (args == NULL || args->pData == NULL)
        return E_INVALIDARG;
#if OSVGPU_INTERNAL_D3D11_DDI
    SIZE_T size = 0;
    switch (args->Type) {
    case D3D11_1DDICAPS_D3D11_OPTIONS: size = sizeof(D3D11_1DDI_D3D11_OPTIONS_DATA); break;
    case D3D11_1DDICAPS_ARCHITECTURE_INFO: size = sizeof(D3D11_1DDI_ARCHITECTURE_INFO_DATA); break;
    case D3D11_1DDICAPS_SHADER_MIN_PRECISION_SUPPORT: size = sizeof(D3D11_DDI_SHADER_MIN_PRECISION_SUPPORT_DATA); break;
    default: break;
    }
    if (size) {
        if (args->DataSize < size) return E_INVALIDARG;
        memset(args->pData, 0, size);
        return S_OK;
    }
#endif
    if (args->Type == D3D11DDICAPS_THREADING &&
        args->DataSize >= sizeof(D3D11DDI_THREADING_CAPS)) {
        D3D11DDI_THREADING_CAPS *caps =
            (D3D11DDI_THREADING_CAPS *)args->pData;
        caps->Caps = 0;
        return S_OK;
    }
    if (args->Type == D3D11DDICAPS_SHADER &&
        args->DataSize >= sizeof(D3D11DDI_SHADER_CAPS)) {
        D3D11DDI_SHADER_CAPS *caps = (D3D11DDI_SHADER_CAPS *)args->pData;
        caps->Caps = 0;
#if OSVGPU_INTERNAL_D3D11_DDI
        osvgpu_umd_adapter *adapter = osvgpu_adapter_from_handle(handle);
        if (adapter && (adapter->adapter_info.features3 & OSVGPU_UMD_FEATURE3_ISOLATED_GENERAL_COMPUTE))
            caps->Caps = D3D11DDICAPS_SHADER_COMPUTE_PLUS_RAW_AND_STRUCTURED_BUFFERS_IN_SHADER_4_X;
#endif
        return S_OK;
    }
    if (args->Type == D3D11DDICAPS_3DPIPELINESUPPORT &&
        args->DataSize >= sizeof(D3D11DDI_3DPIPELINESUPPORT_CAPS)) {
        D3D11DDI_3DPIPELINESUPPORT_CAPS *caps =
            (D3D11DDI_3DPIPELINESUPPORT_CAPS *)args->pData;
        caps->Caps = D3D11DDI_ENCODE_3DPIPELINESUPPORT_CAP(
#if OSVGPU_EXPERIMENTAL_D3D10_1
            D3D11DDI_3DPIPELINELEVEL_10_1);
#else
            D3D11DDI_3DPIPELINELEVEL_10_0);
#endif
#if OSVGPU_INTERNAL_D3D11_DDI && OSVGPU_EXPERIMENTAL_D3D10_1
        /* The header's comment on Caps ORs one encoded bit per level. A driver
         * that offers the 11.0 DDI names the lower level too (card #337). */
        caps->Caps |= D3D11DDI_ENCODE_3DPIPELINESUPPORT_CAP(
            D3D11DDI_3DPIPELINELEVEL_10_0);
#endif
#if OSVGPU_INTERNAL_D3D11_DDI
        if (osvgpu_fl11_trial_available(osvgpu_adapter_from_handle(handle)))
            caps->Caps |= D3D11DDI_ENCODE_3DPIPELINESUPPORT_CAP(D3D11DDI_3DPIPELINELEVEL_11_0);
#endif
#if OSVGPU_DDI_TRACE
        osvgpu_trace_status("GetCaps 3D pipeline answer", (HRESULT)caps->Caps);
#endif
        return S_OK;
    }
    return DXGI_ERROR_UNSUPPORTED;
}

static HRESULT osvgpu_open_adapter(D3D10DDIARG_OPENADAPTER *args)
{
    osvgpu_umd_adapter *adapter;
    D3DDDICB_QUERYADAPTERINFO query;
    HRESULT status;

    if (args == NULL || args->pAdapterCallbacks == NULL ||
        args->pAdapterCallbacks->pfnQueryAdapterInfoCb == NULL ||
        args->pAdapterFuncs == NULL ||
        (args->Interface >> 16) < 10 || (args->Interface >> 16) > 11)
        return E_INVALIDARG;

    adapter = (osvgpu_umd_adapter *)HeapAlloc(
        GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*adapter));
    if (adapter == NULL)
        return E_OUTOFMEMORY;

    adapter->runtime_adapter = args->hRTAdapter;
    adapter->interface_version = args->Interface;
    adapter->runtime_version = args->Version;
    query.pPrivateDriverData = &adapter->adapter_info;
    query.PrivateDriverDataSize = sizeof(adapter->adapter_info);
    status = args->pAdapterCallbacks->pfnQueryAdapterInfoCb(
        args->hRTAdapter.handle, &query);
    if (FAILED(status) ||
        adapter->adapter_info.magic != OSVGPU_UMD_ADAPTER_INFO_MAGIC ||
        adapter->adapter_info.version != OSVGPU_UMD_ADAPTER_INFO_VERSION ||
        !osvgpu_umd_adapter_info_check_size(&adapter->adapter_info) ||
        adapter->adapter_info.device_id != 0x26b1u ||
        (adapter->adapter_info.features &
         OSVGPU_UMD_FEATURE_GRAPHICS_CLEAR) == 0) {
        HeapFree(GetProcessHeap(), 0, adapter);
        return FAILED(status) ? status : DXGI_ERROR_UNSUPPORTED;
    }
    if (OSVGPU_INTERNAL_WGC_SHARED_RGBA16F || OSVGPU_INTERNAL_TYPED_BC ||
        OSVGPU_INTERNAL_D3D_MSAA_EXTENDED || OSVGPU_INTERNAL_D3D11_COMPUTE) {
        osvgpu_umd_adapter_info_extended extended = {0};
        query.pPrivateDriverData = &extended;
        query.PrivateDriverDataSize = sizeof(extended);
        if (SUCCEEDED(args->pAdapterCallbacks->pfnQueryAdapterInfoCb(args->hRTAdapter.handle, &query)) &&
            extended.base.size == sizeof(extended) &&
            extended.base.magic == adapter->adapter_info.magic &&
            extended.base.version == adapter->adapter_info.version &&
            extended.base.device_id == adapter->adapter_info.device_id)
            adapter->features4 = extended.features4;
    }
    args->hAdapter.pDrvPrivate = adapter;
    return S_OK;
}

static BOOL osvgpu_try_tiled_array_layout(const osvgpu_umd_device *device,
    const D3D10DDIARG_CREATERESOURCE *args, struct osvgpu_mip_layout *layout, UINT *bytes)
{
    const UINT feature = args->ResourceDimension == D3D10DDIRESOURCE_TEXTURECUBE &&
        args->Format == DXGI_FORMAT_R16G16B16A16_FLOAT ?
        OSVGPU_UMD_FEATURE_FP16_CUBE_STORAGE : OSVGPU_UMD_FEATURE_TILED_ARRAY;
    return args->ArraySize > 1 && args->Usage == D3D10_DDI_USAGE_DEFAULT &&
        (args->Format != DXGI_FORMAT_R16G16B16A16_FLOAT ||
         args->ResourceDimension == D3D10DDIRESOURCE_TEXTURECUBE) &&
        (args->Format != DXGI_FORMAT_B8G8R8A8_UNORM_SRGB ||
         osvgpu_bgra_srgb_array_capable(device)) &&
        device->adapter && (device->adapter->adapter_info.features & feature) &&
        !osvgpu_color_array_layout_make(args->Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB ?
            OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM : args->Format, args->pMipInfoList[0].TexelWidth,
            args->pMipInfoList[0].TexelHeight,
            args->MipLevels, args->ArraySize, layout, bytes);
}

/* The resource map bitmap tracks one bit per CPU-mapped subresource. */
#define OSVGPU_LINEAR_MAX_SUBRESOURCES OSVGPU_UMD_MAX_ARRAY_SUBRESOURCES

static UINT osvgpu_linear_subresource_count(const osvgpu_umd_resource *resource)
{
    return resource->linear_mip_count * resource->linear_array_size;
}

/* Compute one slice of a private, unshared linear allocation.
 * The KMD pins the entire backing using the descriptor byte count. */
static BOOL osvgpu_linear_mip_layout(UINT texel_bytes, UINT width, UINT height, UINT count,
    UINT slices, struct osvgpu_mip_layout *layout)
{
    UINT bytes = 0;
    if (!texel_bytes || !width || !height || width > OSVGPU_UMD_MAX_TEXTURE_DIMENSION ||
        height > OSVGPU_UMD_MAX_TEXTURE_DIMENSION || !count || count > OSVGPU_MAX_MIP_LEVELS ||
        !slices || slices > OSVGPU_LINEAR_MAX_SUBRESOURCES / count)
        return FALSE;
    for (UINT mip = 0; mip < count; ++mip) {
        UINT pitch = (width * texel_bytes + OSVGPU_UMD_ROW_ALIGNMENT - 1u) &
            ~(OSVGPU_UMD_ROW_ALIGNMENT - 1u);
        UINT64 level_bytes = (UINT64)pitch * height;
        if (level_bytes > OSVGPU_UMD_MAX_RESOURCE_BYTES - bytes)
            return FALSE;
        layout->levels[mip] = (struct osvgpu_mip_level){
            width, height, pitch, bytes, (UINT)level_bytes
        };
        bytes += (UINT)level_bytes;
        if (width == 1 && height == 1 && mip + 1 < count)
            return FALSE;
        width = max(1u, width >> 1);
        height = max(1u, height >> 1);
    }
    layout->count = count;
    layout->bytes = bytes; /* One slice, with page rounding applied only to the full allocation. */
    return bytes <= OSVGPU_UMD_MAX_RESOURCE_BYTES / slices;
}

/* Whether source data with this many rows, or rows of blocks, can be read, for
 * creation and for an update. Row y starts y times the pitch after the first one
 * for any pitch, one shorter than a row or zero among them (Direct3D 11.3
 * functional specification 5.5, cards #249 and #276), so all that is left is
 * that the data's extent fits the address space. One row never uses its pitch
 * (cards #165, #173). */
static BOOL osvgpu_source_pitch_valid(UINT rows, UINT row_bytes, UINT pitch)
{
    return rows <= 1 || (UINT64)(rows - 1u) * pitch + row_bytes <= SIZE_MAX;
}

static BOOL osvgpu_typed_bc_capable(const osvgpu_umd_device *device)
{
    return device->adapter && (device->adapter->features4 & OSVGPU_UMD_FEATURE4_TYPED_BC);
}

static BOOL osvgpu_use_typed_bc(const osvgpu_umd_device *device,
    const D3D10DDIARG_CREATERESOURCE *args)
{
    return osvgpu_typed_bc_capable(device) &&
        !(args->Format == DXGI_FORMAT_BC3_UNORM_SRGB && OSVGPU_BC3_SCENE_DRAW_BUILD &&
          (device->adapter->adapter_info.features & OSVGPU_UMD_FEATURE_BC3_SCENE_DRAW)) &&
        args->BindFlags == D3D10_DDI_BIND_SHADER_RESOURCE &&
        (args->Usage == D3D10_DDI_USAGE_DEFAULT ||
         (args->Usage == D3D10_DDI_USAGE_IMMUTABLE && args->pInitialDataUP)) && !args->MapFlags;
}

static BOOL osvgpu_validate_bc_resource(const osvgpu_umd_device *device,
    const D3D10DDIARG_CREATERESOURCE *args)
{
    const UINT access = D3D10_DDI_CPU_ACCESS_READ | D3D10_DDI_CPU_ACCESS_WRITE;
    const BOOL typed_bc = osvgpu_use_typed_bc(device, args);
    const BOOL bc1_unorm = args->Format == DXGI_FORMAT_BC1_UNORM;
    const BOOL bc1 = bc1_unorm || args->Format == DXGI_FORMAT_BC1_UNORM_SRGB;
    const BOOL bc3 = args->Format == DXGI_FORMAT_BC3_UNORM;
    const UINT storage_feature = bc1 ? OSVGPU_UMD_FEATURE_BC1_SRGB_STORAGE :
        OSVGPU_UMD_FEATURE_BC3_SRGB_STORAGE;
    const UINT linear_storage = bc1 ? OSVGPU_UMD_RESOURCE_LINEAR_BC1_SRGB :
        OSVGPU_UMD_RESOURCE_LINEAR_BC3;
    const BOOL typed_upload = !bc3 && args->BindFlags == D3D10_DDI_BIND_SHADER_RESOURCE &&
        args->pInitialDataUP && !args->MapFlags &&
        (args->Usage == D3D10_DDI_USAGE_DEFAULT ||
         (bc1_unorm && args->Usage == D3D10_DDI_USAGE_IMMUTABLE));
    const BOOL sampled = bc3 && args->BindFlags == D3D10_DDI_BIND_SHADER_RESOURCE &&
        osvgpu_bc3_sample_capable(device) && args->MipLevels == 1 &&
        args->pInitialDataUP && !args->MapFlags &&
        (args->Usage == D3D10_DDI_USAGE_DEFAULT || args->Usage == D3D10_DDI_USAGE_IMMUTABLE);
    const BOOL sampled_mips = bc3 && args->BindFlags == D3D10_DDI_BIND_SHADER_RESOURCE &&
        osvgpu_bc3_mip_sample_capable(device) && args->MipLevels > 1 &&
        args->pInitialDataUP && !args->MapFlags && args->Usage == D3D10_DDI_USAGE_DEFAULT;
    struct osvgpu_mip_layout layout;
    if (args->ResourceDimension != D3D10DDIRESOURCE_TEXTURE2D ||
        !args->pMipInfoList || args->ArraySize != 1 ||
        args->SampleDesc.Count != 1 || args->SampleDesc.Quality ||
        args->MiscFlags || args->pPrimaryDesc)
        return FALSE;
    if (typed_bc) {
        if (osvgpu_bc_layout_make_storage(args->Format, args->pMipInfoList[0].TexelWidth,
            args->pMipInfoList[0].TexelHeight, args->MipLevels, OSVGPU_UMD_RESOURCE_TILED_BC, &layout))
            return FALSE;
    } else if ((bc1_unorm && (!typed_upload || args->MipLevels != 1 ||
                   !osvgpu_bc1_srgb_sample_capable(device))) ||
        (!bc3 && (!device->adapter ||
         !(device->adapter->adapter_info.features & storage_feature))) ||
        (!sampled && !sampled_mips && !typed_upload && (args->BindFlags || (args->Usage == D3D10_DDI_USAGE_STAGING ?
            (!args->MapFlags || (args->MapFlags & ~access)) :
            (args->Usage != D3D10_DDI_USAGE_DEFAULT || args->MapFlags)))) ||
        osvgpu_bc_layout_make_storage(args->Format, args->pMipInfoList[0].TexelWidth,
            args->pMipInfoList[0].TexelHeight, args->MipLevels, linear_storage, &layout) ||
        (sampled_mips && osvgpu_bc3_layout_make_storage(args->pMipInfoList[0].TexelWidth,
            args->pMipInfoList[0].TexelHeight, args->MipLevels, OSVGPU_UMD_RESOURCE_TILED_BC3, &layout)))
        return FALSE;

    for (UINT mip = 0; mip < layout.count; ++mip) {
        const struct osvgpu_mip_level *level = &layout.levels[mip];
        const D3D10DDI_MIPINFO *info = &args->pMipInfoList[mip];
        if (info->TexelWidth != level->width || info->TexelHeight != level->height ||
            info->TexelDepth != 1)
            return FALSE;
        if (args->pInitialDataUP) {
            const D3D10_DDIARG_SUBRESOURCE_UP *initial = &args->pInitialDataUP[mip];
            if (!initial->pSysMem || !osvgpu_source_pitch_valid(
                    osvgpu_bc3_blocks(level->height),
                    osvgpu_bc3_blocks(level->width) * osvgpu_bc_block_bytes(args->Format),
                    initial->SysMemPitch))
                return FALSE;
        }
    }
    return TRUE;
}

#ifndef OSVGPU_INTERNAL_D32_SHADOW_STORAGE
#define OSVGPU_INTERNAL_D32_SHADOW_STORAGE 0
#endif

/* The stock shadow writer uses the existing uncompressed D32 backing.
 * Shader-resource view admission still needs a qualified depth read path. */
static DXGI_FORMAT osvgpu_depth_storage_format(DXGI_FORMAT format)
{
    return format == DXGI_FORMAT_R32_TYPELESS ? DXGI_FORMAT_D32_FLOAT : format;
}

/* A typeless 24/8 depth buffer, as ANGLE creates a WebGL depth buffer: bound
 * for depth, optionally with the shader-resource flag. It is stored and treated
 * as D24_UNORM_S8_UINT; no shader view of it is offered. The staging resource
 * of the same format is the stencil readback and stays apart. */
static BOOL osvgpu_typeless_depth_buffer(CONST D3D10DDIARG_CREATERESOURCE *args)
{
    return args->Format == DXGI_FORMAT_R24G8_TYPELESS &&
        args->Usage == D3D10_DDI_USAGE_DEFAULT &&
        (args->BindFlags == D3D10_DDI_BIND_DEPTH_STENCIL ||
         args->BindFlags == (D3D10_DDI_BIND_DEPTH_STENCIL | D3D10_DDI_BIND_SHADER_RESOURCE));
}

static SIZE_T osvgpu_resource_admission(
    D3D10DDI_HDEVICE device_handle,
    CONST D3D10DDIARG_CREATERESOURCE *args)
{
    const osvgpu_umd_device *device = osvgpu_device_from_handle(device_handle);
    if (device == NULL || args == NULL) {
#if OSVGPU_DDI_TRACE
        osvgpu_trace_ddi("ResourceCalc rejected device or args\r\n",
                         sizeof("ResourceCalc rejected device or args\r\n") - 1);
#endif
        return OSVGPU_REFUSED_SIZE;
#if OSVGPU_DDI_TRACE
    }
    osvgpu_trace_ddi("ResourceCalc entered\r\n",
                     sizeof("ResourceCalc entered\r\n") - 1);
    osvgpu_trace_status("ResourceCalc dimension", (HRESULT)args->ResourceDimension);
    osvgpu_trace_status("ResourceCalc usage", (HRESULT)args->Usage);
    osvgpu_trace_status("ResourceCalc bind", (HRESULT)args->BindFlags);
    osvgpu_trace_status("ResourceCalc map", (HRESULT)args->MapFlags);
    osvgpu_trace_status("ResourceCalc misc", (HRESULT)args->MiscFlags);
    osvgpu_trace_status("ResourceCalc primary", args->pPrimaryDesc != NULL);
    if (args->pPrimaryDesc != NULL)
        osvgpu_trace_status("ResourceCalc primary flags", (HRESULT)args->pPrimaryDesc->Flags);
    osvgpu_trace_status("ResourceCalc format", (HRESULT)args->Format);
    osvgpu_trace_status("ResourceCalc mip levels", args->MipLevels);
    osvgpu_trace_status("ResourceCalc array size", args->ArraySize);
    osvgpu_trace_status("ResourceCalc sample count", args->SampleDesc.Count);
    osvgpu_trace_status("ResourceCalc sample quality", args->SampleDesc.Quality);
    if (args->pMipInfoList != NULL) {
        osvgpu_trace_status("ResourceCalc width", (HRESULT)args->pMipInfoList[0].TexelWidth);
        osvgpu_trace_status("ResourceCalc height", (HRESULT)args->pMipInfoList[0].TexelHeight);
    }
#else
    }
#endif
    if (args->ResourceDimension == D3D10DDIRESOURCE_BUFFER) {
        UINT bindings = D3D10_DDI_BIND_VERTEX_BUFFER |
            D3D10_DDI_BIND_INDEX_BUFFER | D3D10_DDI_BIND_CONSTANT_BUFFER |
            D3D10_DDI_BIND_SHADER_RESOURCE;
        /* Default SO buffers can also serve as vertex input for DrawAuto. */
        if (args->Usage == D3D10_DDI_USAGE_DEFAULT &&
            (args->BindFlags == D3D10_DDI_BIND_STREAM_OUTPUT ||
             args->BindFlags == (D3D10_DDI_BIND_VERTEX_BUFFER | D3D10_DDI_BIND_STREAM_OUTPUT)))
            bindings |= D3D10_DDI_BIND_STREAM_OUTPUT;
        if (args->pMipInfoList == NULL || args->MipLevels != 1 ||
            args->ArraySize != 1 || args->Format != DXGI_FORMAT_UNKNOWN ||
            args->SampleDesc.Count > 1 || args->SampleDesc.Quality ||
            args->MiscFlags != 0 || (args->BindFlags & ~bindings) != 0 ||
            args->pMipInfoList[0].TexelWidth == 0 ||
            args->pMipInfoList[0].TexelWidth > OSVGPU_UMD_MAX_RESOURCE_BYTES)
            return OSVGPU_REFUSED_SIZE;
        if (args->Usage == D3D10_DDI_USAGE_DYNAMIC) {
            if (args->MapFlags != D3D10_DDI_CPU_ACCESS_WRITE)
                return OSVGPU_REFUSED_SIZE;
        } else if (args->Usage == D3D10_DDI_USAGE_STAGING) {
            if (args->BindFlags != 0 || args->MapFlags == 0 ||
                (args->MapFlags & ~(D3D10_DDI_CPU_ACCESS_READ |
                    D3D10_DDI_CPU_ACCESS_WRITE)) != 0)
                return OSVGPU_REFUSED_SIZE;
        } else if (args->Usage == D3D10_DDI_USAGE_DEFAULT ||
                   args->Usage == D3D10_DDI_USAGE_IMMUTABLE) {
            if (args->MapFlags != 0 ||
                (args->Usage == D3D10_DDI_USAGE_IMMUTABLE &&
                 args->pInitialDataUP == NULL))
                return OSVGPU_REFUSED_SIZE;
        } else return OSVGPU_REFUSED_SIZE;
        return sizeof(osvgpu_umd_resource);
    }
    const BOOL cube = args->ResourceDimension == D3D10DDIRESOURCE_TEXTURECUBE;
    if (cube && ((args->Format != DXGI_FORMAT_R16G16B16A16_FLOAT &&
        args->Format != DXGI_FORMAT_R8G8B8A8_UNORM) || !args->pMipInfoList ||
        args->pMipInfoList[0].TexelWidth != args->pMipInfoList[0].TexelHeight ||
        args->Usage != D3D10_DDI_USAGE_DEFAULT || args->BindFlags != D3D10_DDI_BIND_SHADER_RESOURCE ||
        args->MapFlags || args->MiscFlags || args->pPrimaryDesc || !args->pInitialDataUP ||
        args->ArraySize != 6 || args->SampleDesc.Count != 1 || args->SampleDesc.Quality))
        return OSVGPU_REFUSED_SIZE;
    if (args->Format == DXGI_FORMAT_R8G8B8A8_UINT &&
        (args->ResourceDimension != D3D10DDIRESOURCE_TEXTURE2D || args->ArraySize != 1 ||
         args->MipLevels != 1 || args->SampleDesc.Count != 1 || args->MiscFlags || args->pPrimaryDesc ||
         !(args->Usage == D3D10_DDI_USAGE_STAGING ||
           ((args->Usage == D3D10_DDI_USAGE_DEFAULT || args->Usage == D3D10_DDI_USAGE_IMMUTABLE) &&
            args->BindFlags == D3D10_DDI_BIND_SHADER_RESOURCE && !args->MapFlags))))
        return OSVGPU_REFUSED_SIZE;
    const BOOL scalar_target = args->Format == DXGI_FORMAT_R16_FLOAT || args->Format == DXGI_FORMAT_R32_FLOAT;
    if (scalar_target && (args->ResourceDimension != D3D10DDIRESOURCE_TEXTURE2D ||
        args->MipLevels != 1 || args->ArraySize != 1 || args->SampleDesc.Count != 1 ||
        args->MiscFlags || args->pPrimaryDesc ||
        !(args->Usage == D3D10_DDI_USAGE_STAGING ||
          (args->Usage == D3D10_DDI_USAGE_DEFAULT &&
           args->BindFlags == D3D10_DDI_BIND_RENDER_TARGET && !args->MapFlags))))
        return OSVGPU_REFUSED_SIZE;
    const BOOL texture_1d = args->ResourceDimension == D3D10DDIRESOURCE_TEXTURE1D;
    if ((texture_1d && (args->Format != DXGI_FORMAT_R32G32B32A32_FLOAT ||
                        args->SampleDesc.Count != 1)) ||
        (!cube && !texture_1d && args->ResourceDimension != D3D10DDIRESOURCE_TEXTURE2D)) {
#if OSVGPU_DDI_TRACE
        osvgpu_trace_ddi("ResourceCalc rejected dimension\r\n",
                         sizeof("ResourceCalc rejected dimension\r\n") - 1);
#endif
        return OSVGPU_REFUSED_SIZE;
    }
    const UINT samples = args->SampleDesc.Count;
    const BOOL extended = osvgpu_extended_msaa_capable(device);
    const BOOL depth_msaa = args->Format == DXGI_FORMAT_D24_UNORM_S8_UINT ||
        (args->Format == DXGI_FORMAT_D32_FLOAT && extended);
    const BOOL float_color = args->Format == DXGI_FORMAT_R16G16B16A16_FLOAT && extended;
    if (samples == 8 && (!extended ||
        (!depth_msaa && !float_color && args->Format != DXGI_FORMAT_R8G8B8A8_UNORM &&
         args->Format != DXGI_FORMAT_R8G8B8A8_UNORM_SRGB)))
        return OSVGPU_REFUSED_SIZE;
    if ((samples == 4 || samples == 8) && !depth_msaa) {
        struct osvgpu_mip_layout layout;
        const UINT present_bind = D3D10_DDI_BIND_RENDER_TARGET | D3D10_DDI_BIND_PRESENT;
        const UINT optional_flags = DXGI_DDI_PRIMARY_OPTIONAL | DXGI_DDI_PRIMARY_NONPREROTATED;
        /* An optional discard primary uses ordinary render backing and
         * advertises NO_SCANOUT after a successful allocation. */
        const BOOL discard = samples == 4 && args->Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB &&
            args->BindFlags == present_bind &&
            (!args->pPrimaryDesc ||
             ((args->pPrimaryDesc->Flags & DXGI_DDI_PRIMARY_OPTIONAL) &&
              !(args->pPrimaryDesc->Flags & ~optional_flags) &&
              args->pPrimaryDesc->VidPnSourceId == 0));
        const BOOL offscreen = args->BindFlags == D3D10_DDI_BIND_RENDER_TARGET &&
            !args->pPrimaryDesc;
        const UINT allowed_misc = discard ? D3D10_DDI_RESOURCE_MISC_DISCARD_ON_PRESENT : 0u;
        if (!device->qualify_rgba8_4x || args->SampleDesc.Quality ||
            (!osvgpu_4x_color_dxgi_format(args->Format) && !float_color) ||
            args->Usage != D3D10_DDI_USAGE_DEFAULT ||
            (!offscreen && !discard) || args->MapFlags || (args->MiscFlags & ~allowed_misc) ||
            args->pInitialDataUP || args->MipLevels != 1 || args->ArraySize != 1 ||
            !args->pMipInfoList || args->pMipInfoList[0].TexelDepth != 1 ||
            osvgpu_color_msaa_layout_make(osvgpu_rgba8_storage_format(args->Format),
                args->pMipInfoList[0].TexelWidth, args->pMipInfoList[0].TexelHeight, samples, &layout))
            return OSVGPU_REFUSED_SIZE;
        return sizeof(osvgpu_umd_resource);
    }
    const BOOL typeless_depth = osvgpu_typeless_depth_buffer(args);
    if (args->Format == DXGI_FORMAT_R24G8_TYPELESS && !typeless_depth) {
        if (!args->pMipInfoList || args->MipLevels != 1 || args->ArraySize != 1 ||
            args->SampleDesc.Count != 1 || args->SampleDesc.Quality ||
            args->Usage != D3D10_DDI_USAGE_STAGING || args->BindFlags ||
            args->MapFlags != D3D10_DDI_CPU_ACCESS_READ ||
            args->MiscFlags || args->pPrimaryDesc || args->pInitialDataUP ||
            args->pMipInfoList[0].TexelDepth != 1 ||
            !args->pMipInfoList[0].TexelWidth || !args->pMipInfoList[0].TexelHeight ||
            args->pMipInfoList[0].TexelWidth > OSVGPU_UMD_MAX_TEXTURE_DIMENSION ||
            args->pMipInfoList[0].TexelHeight > OSVGPU_UMD_MAX_TEXTURE_DIMENSION)
            return OSVGPU_REFUSED_SIZE;
        return sizeof(osvgpu_umd_resource);
    }
    const DXGI_FORMAT depth_format = typeless_depth ? DXGI_FORMAT_D24_UNORM_S8_UINT :
        osvgpu_depth_storage_format(args->Format);
    if (osvgpu_depth_sample_bytes(depth_format)) {
        const BOOL shadow_storage = OSVGPU_INTERNAL_D32_SHADOW_STORAGE &&
            args->Format == DXGI_FORMAT_R32_TYPELESS && args->SampleDesc.Count == 1 &&
            args->BindFlags == (D3D10_DDI_BIND_DEPTH_STENCIL | D3D10_DDI_BIND_SHADER_RESOURCE);
        struct osvgpu_mip_level level;
        if (!args->pMipInfoList || args->MipLevels != 1 || args->ArraySize != 1 ||
            (args->SampleDesc.Count != 1 &&
             !((samples == 4 || samples == 8) && depth_msaa)) ||
            args->SampleDesc.Quality || args->Usage != D3D10_DDI_USAGE_DEFAULT ||
            (!shadow_storage && !typeless_depth &&
             args->BindFlags != D3D10_DDI_BIND_DEPTH_STENCIL) ||
            args->MapFlags || args->MiscFlags || args->pPrimaryDesc ||
            args->pInitialDataUP || args->pMipInfoList[0].TexelDepth != 1 ||
            (samples > 1 ?
                osvgpu_depth_msaa_layout_make(depth_format, args->pMipInfoList[0].TexelWidth,
                    args->pMipInfoList[0].TexelHeight, samples, &level) :
                osvgpu_depth_layout_make(depth_format, args->pMipInfoList[0].TexelWidth,
                    args->pMipInfoList[0].TexelHeight, &level)))
            return OSVGPU_REFUSED_SIZE;
        return sizeof(osvgpu_umd_resource);
    }
    if (osvgpu_bc_block_bytes(args->Format))
        return osvgpu_validate_bc_resource(device, args) ? sizeof(osvgpu_umd_resource) : OSVGPU_REFUSED_SIZE;
    /* BGRX uses typed, initialized 2D shader resources. UNORM may also
     * use the one-GOB mip layout; sRGB remains pitch-linear. */
    if (osvgpu_bgrx8_format(args->Format) &&
        (args->BindFlags != D3D10_DDI_BIND_SHADER_RESOURCE ||
         (args->Usage != D3D10_DDI_USAGE_DEFAULT && args->Usage != D3D10_DDI_USAGE_IMMUTABLE) ||
         args->MapFlags || args->MiscFlags || args->pPrimaryDesc ||
         (args->Format == DXGI_FORMAT_B8G8R8X8_UNORM_SRGB && args->MipLevels != 1) ||
         args->ArraySize != 1 || !args->pMipInfoList ||
         args->pMipInfoList[0].TexelDepth != 1 || !args->pInitialDataUP))
        return OSVGPU_REFUSED_SIZE;
    if (args->Format == DXGI_FORMAT_R32G32B32A32_FLOAT) {
        const D3D10DDI_MIPINFO *mip = args->pMipInfoList;
        const D3D10_DDIARG_SUBRESOURCE_UP *initial = args->pInitialDataUP;
        UINT pitch, bytes;
        /* A 1D or 2D texture is read back through a staging one, which may
         * come without creation data (cards #218 and #257). The sampled one
         * needs it. */
        const BOOL staging = args->Usage == D3D10_DDI_USAGE_STAGING &&
            !args->BindFlags && args->MapFlags &&
            !(args->MapFlags & ~(D3D10_DDI_CPU_ACCESS_READ | D3D10_DDI_CPU_ACCESS_WRITE));
        const BOOL sampled_default = args->Usage == D3D10_DDI_USAGE_DEFAULT &&
            args->BindFlags == D3D10_DDI_BIND_SHADER_RESOURCE && !args->MapFlags && initial;
        if ((!staging && !sampled_default) || args->MiscFlags || args->pPrimaryDesc ||
            args->SampleDesc.Count != 1 || args->SampleDesc.Quality ||
            args->MipLevels != 1 || args->ArraySize != 1 || !mip || mip->TexelDepth != 1 ||
            (texture_1d && mip->TexelHeight != 1) || (initial && !initial->pSysMem) ||
            osvgpu_rgba32_float_pitch_layout(mip->TexelWidth, mip->TexelHeight, &pitch, &bytes))
            return OSVGPU_REFUSED_SIZE;
        const UINT row_bytes = mip->TexelWidth * OSVGPU_RGBA32_FLOAT_TEXEL_BYTES;
        /* A 1D texture's data usually comes with pitch 0, which the runtime
         * passes on (card #173). */
        if (initial && !osvgpu_source_pitch_valid(mip->TexelHeight, row_bytes,
                initial->SysMemPitch))
            return OSVGPU_REFUSED_SIZE;
        return sizeof(osvgpu_umd_resource);
    }
    if (osvgpu_packed_sample_texel_bytes(args->Format) &&
        (args->ResourceDimension != D3D10DDIRESOURCE_TEXTURE2D || args->ArraySize != 1 ||
         args->MiscFlags || args->pPrimaryDesc ||
         (args->Usage != D3D10_DDI_USAGE_STAGING && args->BindFlags != D3D10_DDI_BIND_SHADER_RESOURCE)))
        return OSVGPU_REFUSED_SIZE;
    const UINT storage_format = osvgpu_rgba8_storage_format(args->Format);
    const UINT texel_bytes = osvgpu_color_texel_bytes(storage_format);
    if (!texel_bytes) {
#if OSVGPU_DDI_TRACE
        osvgpu_trace_ddi("ResourceCalc rejected format\r\n",
                         sizeof("ResourceCalc rejected format\r\n") - 1);
#endif
        return OSVGPU_REFUSED_SIZE;
    }
    /* A8 and R8 are textures to sample or to stage, or a single-level 2D
     * render target, which is also what feature level 10_1 tells the
     * application they can be (card #170). A sampled or staging one may be a
     * mip chain (card #248): the rules for chains below take it only to
     * sample or to stage. */
    const BOOL byte_target = args->ResourceDimension == D3D10DDIRESOURCE_TEXTURE2D &&
        args->Usage == D3D10_DDI_USAGE_DEFAULT &&
        (args->BindFlags & D3D10_DDI_BIND_RENDER_TARGET) &&
        !(args->BindFlags & ~(D3D10_DDI_BIND_RENDER_TARGET | D3D10_DDI_BIND_SHADER_RESOURCE));
    if (osvgpu_byte_color_format(args->Format) &&
        (args->ArraySize != 1 || args->MiscFlags || args->pPrimaryDesc ||
         (args->Usage != D3D10_DDI_USAGE_STAGING &&
          args->BindFlags != D3D10_DDI_BIND_SHADER_RESOURCE && !byte_target) ||
         (args->Usage != D3D10_DDI_USAGE_STAGING && args->MapFlags))) {
#if OSVGPU_DDI_TRACE
        osvgpu_trace_ddi("ResourceCalc rejected one-byte use\r\n",
                         sizeof("ResourceCalc rejected one-byte use\r\n") - 1);
#endif
        return (SIZE_T)-1;
    }
    if (args->pMipInfoList == NULL || !args->MipLevels ||
        !args->ArraySize ||
        (args->ArraySize != 1 && args->Usage != D3D10_DDI_USAGE_STAGING &&
         args->Usage != D3D10_DDI_USAGE_DEFAULT) ||
        args->SampleDesc.Count != 1 ||
        args->SampleDesc.Quality != 0) {
#if OSVGPU_DDI_TRACE
        osvgpu_trace_ddi("ResourceCalc rejected mip array or sample\r\n",
                         sizeof("ResourceCalc rejected mip array or sample\r\n") - 1);
#endif
        return OSVGPU_REFUSED_SIZE;
    }
    const BOOL hdr_present = osvgpu_hdr_scanout_format(args->Format) &&
        args->ResourceDimension == D3D10DDIRESOURCE_TEXTURE2D &&
        args->Usage == D3D10_DDI_USAGE_DEFAULT &&
        (args->BindFlags & D3D10_DDI_BIND_PRESENT) &&
        args->MipLevels == 1 && args->ArraySize == 1 && !args->MapFlags &&
        !args->pInitialDataUP &&
        !(args->MiscFlags & ~(D3DWDDM2_0DDI_RESOURCE_MISC_DISPLAYABLE_SURFACE |
            D3D10_DDI_RESOURCE_MISC_DISCARD_ON_PRESENT));
    if (args->Format == DXGI_FORMAT_R10G10B10A2_UNORM && args->MiscFlags && !hdr_present)
        return OSVGPU_REFUSED_SIZE;
    const BOOL rg32 = args->Format == DXGI_FORMAT_R32G32_FLOAT;
    if (rg32 && !osvgpu_rg32_float_capable(device))
        return OSVGPU_REFUSED_SIZE;
    const BOOL shared_hdr = osvgpu_shared_capture_fp16(device) &&
        args->Format == DXGI_FORMAT_R16G16B16A16_FLOAT &&
        args->MiscFlags == D3D10_DDI_RESOURCE_MISC_SHARED &&
        args->ResourceDimension == D3D10DDIRESOURCE_TEXTURE2D &&
        args->Usage == D3D10_DDI_USAGE_DEFAULT && args->ArraySize == 1 &&
        !args->pPrimaryDesc && !args->MapFlags;
    if (!cube && osvgpu_color_is_offscreen_float(args->Format) &&
        (args->MipLevels != 1 || (args->MiscFlags && !shared_hdr && !hdr_present) ||
         args->pMipInfoList[0].TexelDepth != 1 ||
         (args->Usage == D3D10_DDI_USAGE_DEFAULT && args->MapFlags)))
        return OSVGPU_REFUSED_SIZE;
    if (args->ArraySize > 1 ||
        (args->Usage == D3D10_DDI_USAGE_STAGING && args->MipLevels > 1)) {
        const UINT access = D3D10_DDI_CPU_ACCESS_READ | D3D10_DDI_CPU_ACCESS_WRITE;
        struct osvgpu_mip_layout layout;
        if (rg32) {
            const UINT binds = D3D10_DDI_BIND_SHADER_RESOURCE | D3D10_DDI_BIND_RENDER_TARGET;
            if (!osvgpu_array_sample_capable(device) ||
                !(device->adapter->adapter_info.features & OSVGPU_UMD_FEATURE_RG32_ARRAY_STORAGE) ||
                args->Usage != D3D10_DDI_USAGE_DEFAULT || args->BindFlags != binds ||
                args->MapFlags)
                return OSVGPU_REFUSED_SIZE;
        } else if (args->Usage == D3D10_DDI_USAGE_STAGING) {
            /* Typed sRGB uses the same linear allocation layout as UNORM. */
            if ((!OSVGPU_ESCAPE_FORMAT_IS_RGBA8(args->Format) &&
                 !osvgpu_rgba8_is_srgb(args->Format) &&
                 !osvgpu_byte_color_format(args->Format) &&
                 !osvgpu_packed_sample_texel_bytes(args->Format)) || args->BindFlags ||
                !args->MapFlags || (args->MapFlags & ~access))
                return OSVGPU_REFUSED_SIZE;
        } else if (!cube && ((args->Format != DXGI_FORMAT_R8G8B8A8_UNORM &&
                   args->Format != DXGI_FORMAT_B8G8R8A8_UNORM_SRGB) ||
                   args->BindFlags != D3D10_DDI_BIND_SHADER_RESOURCE || args->MapFlags)) {
            return OSVGPU_REFUSED_SIZE;
        }
        UINT array_bytes;
        const UINT width = args->pMipInfoList[0].TexelWidth;
        const UINT height = args->pMipInfoList[0].TexelHeight;
        if (args->MiscFlags || args->pPrimaryDesc ||
            (!osvgpu_try_tiled_array_layout(device, args, &layout, &array_bytes) &&
                (cube || rg32 || (args->Usage == D3D10_DDI_USAGE_DEFAULT &&
                    args->Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB) ||
                 !osvgpu_linear_mip_layout(texel_bytes, width, height, args->MipLevels,
                    args->ArraySize, &layout))))
            return OSVGPU_REFUSED_SIZE;
        for (UINT mip = 0; mip < layout.count; ++mip) {
            const D3D10DDI_MIPINFO *info = &args->pMipInfoList[mip];
            const struct osvgpu_mip_level *level = &layout.levels[mip];
            if (info->TexelWidth != level->width || info->TexelHeight != level->height ||
                info->TexelDepth != 1)
                return OSVGPU_REFUSED_SIZE;
        }
        if (args->pInitialDataUP) {
            /* Subresource order is mip + array slice * mip count. */
            for (UINT sub = 0; sub < args->ArraySize * layout.count; ++sub) {
                const struct osvgpu_mip_level *level = &layout.levels[sub % layout.count];
                const D3D10_DDIARG_SUBRESOURCE_UP *initial = &args->pInitialDataUP[sub];
                if (!initial->pSysMem || !osvgpu_source_pitch_valid(level->height,
                        level->width * texel_bytes, initial->SysMemPitch))
                    return OSVGPU_REFUSED_SIZE;
            }
        }
        return sizeof(osvgpu_umd_resource);
    }
    const BOOL auto_mips = args->Usage == D3D10_DDI_USAGE_DEFAULT &&
        args->BindFlags == (D3D10_DDI_BIND_SHADER_RESOURCE | D3D10_DDI_BIND_RENDER_TARGET) &&
        args->MiscFlags == D3D10_DDI_RESOURCE_AUTO_GEN_MIP_MAP;
    if (args->MipLevels > 1) {
        struct osvgpu_mip_layout layout;
        if ((args->Usage != D3D10_DDI_USAGE_DEFAULT &&
             args->Usage != D3D10_DDI_USAGE_IMMUTABLE) ||
            (!auto_mips && (args->BindFlags != D3D10_DDI_BIND_SHADER_RESOURCE || args->MiscFlags)) ||
            args->MapFlags || args->pPrimaryDesc ||
            (args->Usage == D3D10_DDI_USAGE_IMMUTABLE && !args->pInitialDataUP) ||
            osvgpu_resource_mip_layout_make(storage_format, args->pMipInfoList[0].TexelWidth,
                args->pMipInfoList[0].TexelHeight, args->MipLevels, &layout))
            return OSVGPU_REFUSED_SIZE;
        for (UINT i=0;i<layout.count;++i) {
            if (args->pMipInfoList[i].TexelWidth != layout.levels[i].width ||
                args->pMipInfoList[i].TexelHeight != layout.levels[i].height ||
                args->pMipInfoList[i].TexelDepth != 1 ||
                (args->pInitialDataUP && (!args->pInitialDataUP[i].pSysMem ||
                 !osvgpu_source_pitch_valid(layout.levels[i].height,
                    layout.levels[i].width * texel_bytes,
                    args->pInitialDataUP[i].SysMemPitch))))
                return OSVGPU_REFUSED_SIZE;
        }
        return sizeof(osvgpu_umd_resource);
    }
    if (args->Usage != D3D10_DDI_USAGE_DEFAULT &&
        args->Usage != D3D10_DDI_USAGE_IMMUTABLE &&
        args->Usage != D3D10_DDI_USAGE_STAGING) {
#if OSVGPU_DDI_TRACE
        osvgpu_trace_ddi("ResourceCalc rejected usage\r\n",
                         sizeof("ResourceCalc rejected usage\r\n") - 1);
#endif
        return OSVGPU_REFUSED_SIZE;
    }
    if (args->Usage == D3D10_DDI_USAGE_IMMUTABLE &&
        (args->BindFlags != D3D10_DDI_BIND_SHADER_RESOURCE || args->MapFlags != 0 ||
         args->pInitialDataUP == NULL || args->pInitialDataUP[0].pSysMem == NULL))
        return OSVGPU_REFUSED_SIZE;
    /* A plain RGBA8-family Texture2D can be a copy operand without views. */
    const BOOL copy_only = !args->BindFlags &&
        args->ResourceDimension == D3D10DDIRESOURCE_TEXTURE2D &&
        OSVGPU_ESCAPE_FORMAT_IS_RGBA8(storage_format) &&
        !args->MapFlags && (!args->MiscFlags ||
         (OSVGPU_INTERNAL_WGC_SHARED_RGBA16F && args->MiscFlags == D3D10_DDI_RESOURCE_MISC_SHARED)) &&
        !args->pPrimaryDesc && args->pMipInfoList[0].TexelDepth == 1;
    if (args->Usage == D3D10_DDI_USAGE_DEFAULT &&
        ((!args->BindFlags && !copy_only && !osvgpu_color_is_offscreen_float(args->Format)) ||
         (args->BindFlags &&
          !(args->BindFlags & (D3D10_DDI_BIND_RENDER_TARGET | D3D10_DDI_BIND_SHADER_RESOURCE))) ||
         (args->BindFlags & ~(D3D10_DDI_BIND_RENDER_TARGET | D3D10_DDI_BIND_SHADER_RESOURCE |
                              D3D10_DDI_BIND_PRESENT)) != 0)) {
#if OSVGPU_DDI_TRACE
        osvgpu_trace_ddi("ResourceCalc rejected default bind flags\r\n",
                         sizeof("ResourceCalc rejected default bind flags\r\n") - 1);
#endif
        return OSVGPU_REFUSED_SIZE;
    }
    /* Mandatory primaries, and the optional ones that may flip, use the
     * standard-allocation path with VidMm-owned scanout backing. Other
     * optional primaries are presented by copy. */
    if ((args->pPrimaryDesc != NULL || (args->BindFlags & D3D10_DDI_BIND_PRESENT)) &&
        !OSVGPU_ESCAPE_FORMAT_IS_RGBA8(args->Format) && !hdr_present) {
        /* A copy-presented sRGB buffer keeps its typed view and stores encoded
         * bytes in linear RGBA8 backing. Mandatory scanout stays UNORM. */
        if (!osvgpu_rgba8_is_srgb(args->Format) ||
            !(args->BindFlags & D3D10_DDI_BIND_RENDER_TARGET) ||
            (args->pPrimaryDesc != NULL &&
             !(args->pPrimaryDesc->Flags & DXGI_DDI_PRIMARY_OPTIONAL)))
            return OSVGPU_REFUSED_SIZE;
    }
    if (args->pPrimaryDesc != NULL &&
        (!(args->BindFlags & D3D10_DDI_BIND_PRESENT) ||
         args->Usage != D3D10_DDI_USAGE_DEFAULT ||
         args->pPrimaryDesc->VidPnSourceId != 0 ||
         (!(args->pPrimaryDesc->Flags & DXGI_DDI_PRIMARY_OPTIONAL) &&
          args->pInitialDataUP != NULL) ||
         (args->pPrimaryDesc->Flags & (DXGI_DDI_PRIMARY_STEREO | DXGI_DDI_PRIMARY_INDIRECT))))
        return OSVGPU_REFUSED_SIZE;
    if (args->Usage == D3D10_DDI_USAGE_STAGING &&
        (args->BindFlags != 0 ||
         (args->MapFlags & (D3D10_DDI_CPU_ACCESS_READ | D3D10_DDI_CPU_ACCESS_WRITE)) == 0 ||
         (args->MapFlags & ~(D3D10_DDI_CPU_ACCESS_READ | D3D10_DDI_CPU_ACCESS_WRITE)) != 0)) {
#if OSVGPU_DDI_TRACE
        osvgpu_trace_ddi("ResourceCalc rejected staging bind flags\r\n",
                         sizeof("ResourceCalc rejected staging bind flags\r\n") - 1);
#endif
        return OSVGPU_REFUSED_SIZE;
    }
    if (args->pMipInfoList[0].TexelWidth == 0 ||
        args->pMipInfoList[0].TexelHeight == 0 ||
        args->pMipInfoList[0].TexelWidth > OSVGPU_UMD_MAX_TEXTURE_DIMENSION ||
        args->pMipInfoList[0].TexelHeight > OSVGPU_UMD_MAX_TEXTURE_DIMENSION) {
#if OSVGPU_DDI_TRACE
        osvgpu_trace_ddi("ResourceCalc rejected dimensions\r\n",
                         sizeof("ResourceCalc rejected dimensions\r\n") - 1);
#endif
        return OSVGPU_REFUSED_SIZE;
    }
    if (args->pInitialDataUP != NULL &&
        (args->pInitialDataUP[0].pSysMem == NULL ||
         !osvgpu_source_pitch_valid(args->pMipInfoList[0].TexelHeight,
            args->pMipInfoList[0].TexelWidth * texel_bytes,
            args->pInitialDataUP[0].SysMemPitch)))
        return OSVGPU_REFUSED_SIZE;
#if OSVGPU_DDI_TRACE
    osvgpu_trace_ddi("ResourceCalc accepted\r\n",
                     sizeof("ResourceCalc accepted\r\n") - 1);
#endif
    return sizeof(osvgpu_umd_resource);
}

static SIZE_T APIENTRY osvgpu_calc_private_resource_size(
    D3D10DDI_HDEVICE device_handle,
    CONST D3D10DDIARG_CREATERESOURCE *args)
{
    const SIZE_T size = osvgpu_resource_admission(device_handle, args);
#if OSVGPU_DDI_TRACE
    /* dimension, format, width, height, mip levels, array size, samples,
     * usage, bind, map, misc, primary flags (or ffffffff), initial data,
     * accepted. Asked again by CreateResource when accepted. */
    if (args) {
        const D3D10DDI_MIPINFO *mip = args->pMipInfoList;
        const UINT words[] = {args->ResourceDimension, args->Format,
            mip ? mip->TexelWidth : 0, mip ? mip->TexelHeight : 0,
            args->MipLevels, args->ArraySize, args->SampleDesc.Count,
            args->Usage, args->BindFlags, args->MapFlags, args->MiscFlags,
            args->pPrimaryDesc ? args->pPrimaryDesc->Flags : 0xffffffffu,
            args->pInitialDataUP != NULL, size != (SIZE_T)-1};
        osvgpu_trace_words("ResAsk", words, ARRAYSIZE(words));
    }
#endif
    return size;
}

static int osvgpu_upload_tiled_bc(const struct osvgpu_mip_layout *layout, UINT block_bytes,
    UINT mip, BYTE *dst, const BYTE *src, UINT pitch,
    UINT left, UINT top, UINT width, UINT height)
{
    for (UINT y = 0; y < height; ++y)
        for (UINT x = 0; x < width; ++x) {
            UINT offset;
            if (osvgpu_bc_tiled_block_offset(layout, block_bytes, mip, left + x, top + y, &offset))
                return -1;
            memcpy(dst + offset, src + (SIZE_T)y * pitch + (SIZE_T)x * block_bytes, block_bytes);
        }
    return 0;
}

/* Initial data of a single-level surface that has no client pages. */
static HRESULT osvgpu_upload_through_lock(const osvgpu_umd_resource *resource,
    const D3D10_DDIARG_SUBRESOURCE_UP *initial)
{
    osvgpu_umd_device *device = resource->device;
    D3DDDICB_LOCK lock = {0};
    lock.hAllocation = resource->allocation;
    lock.Flags.LockEntire = TRUE;
    lock.Flags.WriteOnly = TRUE;
    const HRESULT status = device->callbacks->pfnLockCb(device->runtime_device.handle, &lock);
    if (FAILED(status)) return status;
    if (lock.pData != NULL) {
        for (UINT y = 0; y < resource->desc.height; ++y)
            memcpy((BYTE *)lock.pData + (SIZE_T)y * resource->desc.pitch,
                (const BYTE *)initial->pSysMem + (SIZE_T)y * initial->SysMemPitch,
                (SIZE_T)resource->desc.width * osvgpu_color_texel_bytes(resource->desc.format));
    }
    D3DDDICB_UNLOCK unlock = {0};
    unlock.NumAllocations = 1;
    unlock.phAllocations = &lock.hAllocation;
    const HRESULT released = device->callbacks->pfnUnlockCb(device->runtime_device.handle, &unlock);
    return lock.pData == NULL ? E_FAIL : released;
}

/* DXGI flips to a primary the miniport describes; for others it copies each
 * frame to such a primary. Describe the optional primaries a compositor asks
 * for: displayable, single BGRA8 images. A shared surface keeps its section
 * backing, and initial data needs client pages. */
static BOOL osvgpu_optional_primary_flips(const D3D10DDIARG_CREATERESOURCE *args,
    const osvgpu_umd_resource *resource)
{
    const DXGI_DDI_PRIMARY_DESC *primary = args->pPrimaryDesc;
    return primary && (primary->Flags & DXGI_DDI_PRIMARY_OPTIONAL) &&
        !(primary->Flags & ~(DXGI_DDI_PRIMARY_OPTIONAL | DXGI_DDI_PRIMARY_NONPREROTATED)) &&
        (args->MiscFlags & D3DWDDM2_0DDI_RESOURCE_MISC_DISPLAYABLE_SURFACE) &&
        !(args->MiscFlags & (D3D10_DDI_RESOURCE_MISC_SHARED |
                             D3D10_DDI_RESOURCE_MISC_DISCARD_ON_PRESENT)) &&
        args->ResourceDimension == D3D10DDIRESOURCE_TEXTURE2D &&
        args->Format == DXGI_FORMAT_B8G8R8A8_UNORM && !resource->desc.flags &&
        args->MipLevels == 1 && args->ArraySize == 1 && args->SampleDesc.Count == 1 &&
        !args->pInitialDataUP;
}

struct osvgpu_plane_span;
/* Size queries run the same layout preparation without allocating backing. */
static HRESULT osvgpu_prepare_or_create_resource(osvgpu_umd_device *device,
    const D3D10DDIARG_CREATERESOURCE *args, osvgpu_umd_resource *output,
    D3D10DDI_HRTRESOURCE runtime_resource, BOOL strict_layout, const struct osvgpu_plane_span *plane)
{
    (void)plane;
    osvgpu_umd_resource prepared;
    osvgpu_umd_resource *resource = strict_layout ? &prepared : output;
    D3DDDICB_ALLOCATE allocate;
    D3DDDI_ALLOCATIONINFO2 allocation_info;
    osvgpu_umd_standard_desc primary_desc;
    BOOL mandatory_primary;
    BOOL section_backed = FALSE;
    SIZE_T row_bytes;
    SIZE_T pitch;
    SIZE_T allocation_bytes;
    HRESULT status;

    memset(resource, 0, sizeof(*resource));
    resource->magic = OSVGPU_UMD_RESOURCE_HANDLE_MAGIC;
    resource->device = device;
    resource->runtime_resource = runtime_resource;
    resource->usage = args->Usage;
    resource->bind_flags = args->BindFlags;
    resource->map_flags = args->MapFlags;
    resource->misc_flags = args->MiscFlags;
    resource->auto_mips = !!(args->MiscFlags & D3D10_DDI_RESOURCE_AUTO_GEN_MIP_MAP);
    resource->desc.magic = OSVGPU_UMD_RESOURCE_MAGIC;
    resource->desc.version = OSVGPU_UMD_RESOURCE_VERSION;
    resource->desc.size = sizeof(resource->desc);
    resource->desc.width = args->pMipInfoList[0].TexelWidth;
    resource->desc.height = args->pMipInfoList[0].TexelHeight;
    resource->format = osvgpu_typeless_depth_buffer(args) ?
        DXGI_FORMAT_D24_UNORM_S8_UINT : args->Format;
    resource->texture_1d = args->ResourceDimension == D3D10DDIRESOURCE_TEXTURE1D;
    resource->presentable = args->pPrimaryDesc != NULL ||
        (args->BindFlags & D3D10_DDI_BIND_PRESENT) != 0;
    resource->desc.format = osvgpu_rgba8_storage_format(args->Format);
    /* Staging uses ordinary linear four-byte backing. The resource's DDI
     * format remains R24G8_TYPELESS and has no renderable or sampled views. */
    if (resource->format == DXGI_FORMAT_R24G8_TYPELESS)
        resource->desc.format = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM;
    if ((args->MiscFlags & D3D10_DDI_RESOURCE_MISC_SHARED) &&
        resource->format != resource->desc.format) {
        resource->desc.version = OSVGPU_UMD_RESOURCE_SHARED_FORMAT_VERSION;
        resource->desc.shared_format = resource->format;
    }

    if (args->ResourceDimension == D3D10DDIRESOURCE_BUFFER) {
        resource->desc.flags = OSVGPU_UMD_RESOURCE_BUFFER;
        resource->desc.height = 1;
    }
    const UINT texel_bytes = resource->desc.flags == OSVGPU_UMD_RESOURCE_BUFFER ? 1u :
        resource->desc.format == OSVGPU_DXGI_FORMAT_RGBA32_FLOAT ?
            OSVGPU_RGBA32_FLOAT_TEXEL_BYTES : osvgpu_color_texel_bytes(resource->desc.format);
    row_bytes = (SIZE_T)resource->desc.width * texel_bytes;
    pitch = (row_bytes + OSVGPU_UMD_ROW_ALIGNMENT - 1u) &
            ~(SIZE_T)(OSVGPU_UMD_ROW_ALIGNMENT - 1u);
    allocation_bytes = (pitch * resource->desc.height + 4095u) &
                       ~(SIZE_T)4095u;
    struct osvgpu_mip_layout mip_layout = {0};
    UINT tiled_array_bytes;
    /* Offscreen render targets can pair with a tiled depth target and be sampled.
     * Keep primary/present resources on the existing linear scanout path. */
    BOOL tiled_color = args->ResourceDimension == D3D10DDIRESOURCE_TEXTURE2D &&
        args->Usage == D3D10_DDI_USAGE_DEFAULT &&
        (args->BindFlags & D3D10_DDI_BIND_RENDER_TARGET) &&
        !(args->BindFlags & ~(D3D10_DDI_BIND_RENDER_TARGET | D3D10_DDI_BIND_SHADER_RESOURCE)) &&
        !args->pPrimaryDesc &&
        !(args->MiscFlags & ~D3D10_DDI_RESOURCE_AUTO_GEN_MIP_MAP);
#if OSVGPU_INTERNAL_SPIRV_SUBMIT
    /* The private packet requires a pitch-linear offscreen attachment. */
    if (device->qualify_spirv && tiled_color &&
        args->BindFlags == D3D10_DDI_BIND_RENDER_TARGET && !args->MiscFlags &&
        args->MipLevels == 1 && args->ArraySize == 1 && args->SampleDesc.Count == 1 &&
        args->Format == DXGI_FORMAT_R8G8B8A8_UNORM &&
        resource->desc.width == 32 && resource->desc.height == 24)
        tiled_color = FALSE;
#endif
    const BOOL bc3 = args->Format == DXGI_FORMAT_BC3_UNORM;
    const UINT block_bytes = osvgpu_bc_block_bytes(args->Format);
    const UINT linear_storage = block_bytes == OSVGPU_BC1_BLOCK_BYTES ?
        OSVGPU_UMD_RESOURCE_LINEAR_BC1_SRGB : OSVGPU_UMD_RESOURCE_LINEAR_BC3;
    UINT tiled_storage = 0;
#if OSVGPU_INTERNAL_PLANE_VIEWS
    if (plane) {
        resource->plane_storage = TRUE;
        resource->desc.format = args->Format;
        pitch = plane->pitch;
        allocation_bytes = plane->total;
        row_bytes = resource->desc.width * (osvgpu_planar(args->Format) ?
            1u + (args->Format == DXGI_FORMAT_P010) : osvgpu_plane_bpp(osvgpu_plane_view_format(args->Format)));
    } else
#endif
    if (block_bytes) {
        if (osvgpu_use_typed_bc(device, args)) {
            tiled_storage = OSVGPU_UMD_RESOURCE_TILED_BC;
        } else if (args->Usage == D3D10_DDI_USAGE_DEFAULT && args->MipLevels > 1 && device->adapter) {
            const UINT features = device->adapter->adapter_info.features;
            if (bc3 && (features & OSVGPU_UMD_FEATURE_TILED_BC3))
                tiled_storage = OSVGPU_UMD_RESOURCE_TILED_BC3;
            else if (args->Format == DXGI_FORMAT_BC1_UNORM_SRGB &&
                     osvgpu_bc1_mip_sample_capable(device) &&
                     args->BindFlags == D3D10_DDI_BIND_SHADER_RESOURCE && args->pInitialDataUP)
                tiled_storage = OSVGPU_UMD_RESOURCE_TILED_BC1_SRGB;
        }
        if (tiled_storage &&
            osvgpu_bc_layout_make_storage(args->Format, resource->desc.width,
                resource->desc.height, args->MipLevels, tiled_storage, &mip_layout))
            tiled_storage = 0;
        if (!tiled_storage) {
            if ((bc3 && args->BindFlags && args->MipLevels > 1) ||
                osvgpu_bc_layout_make_storage(args->Format, resource->desc.width,
                    resource->desc.height, args->MipLevels, linear_storage, &mip_layout)) {
                status = E_INVALIDARG;
                goto failed;
            }
            resource->linear_mip_count = mip_layout.count;
            resource->linear_array_size = 1;
        }
        resource->desc.flags = (tiled_storage ? tiled_storage : linear_storage) |
            (args->MipLevels << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
        pitch = mip_layout.levels[0].row_bytes;
        allocation_bytes = osvgpu_bc3_allocation_bytes(&mip_layout);
    } else if (args->SampleDesc.Count > 1 && osvgpu_depth_sample_bytes(args->Format)) {
        struct osvgpu_mip_level level;
        if (osvgpu_depth_msaa_layout_make(args->Format, resource->desc.width, resource->desc.height,
                args->SampleDesc.Count, &level)) {
            status = E_INVALIDARG;
            goto failed;
        }
        resource->desc.flags = args->SampleDesc.Count == 8 ?
            OSVGPU_UMD_RESOURCE_DEPTH_8X : OSVGPU_UMD_RESOURCE_DEPTH_4X;
        pitch = level.row_bytes;
        allocation_bytes = (level.bytes + 4095u) & ~(SIZE_T)4095u;
    } else if (args->SampleDesc.Count > 1) {
        if (osvgpu_color_msaa_layout_make(resource->desc.format, resource->desc.width,
                resource->desc.height, args->SampleDesc.Count, &mip_layout)) { status=E_INVALIDARG; goto failed; }
        resource->desc.flags = args->SampleDesc.Count == 8 ?
            OSVGPU_UMD_RESOURCE_COLOR_8X : OSVGPU_UMD_RESOURCE_RGBA8_4X;
        pitch = mip_layout.levels[0].row_bytes;
        allocation_bytes = (mip_layout.bytes + 4095u) & ~(SIZE_T)4095u;
    } else if (osvgpu_depth_sample_bytes(osvgpu_depth_storage_format(resource->format))) {
        struct osvgpu_mip_level level;
        resource->desc.format = osvgpu_depth_storage_format(resource->format);
        if (osvgpu_depth_layout_make(resource->desc.format, resource->desc.width,
                resource->desc.height, &level)) { status=E_INVALIDARG; goto failed; }
        resource->desc.flags = OSVGPU_UMD_RESOURCE_DEPTH;
        pitch = level.row_bytes;
        allocation_bytes = (level.bytes + 4095u) & ~(SIZE_T)4095u;
    } else if (resource->texture_1d && OSVGPU_INTERNAL_TILED_RGBA32_1D &&
               args->Usage == D3D10_DDI_USAGE_DEFAULT && device->adapter &&
               (device->adapter->adapter_info.features & OSVGPU_UMD_FEATURE_TILED_RGBA32_1D)) {
        if (osvgpu_rgba32_1d_layout_make(resource->desc.width, &mip_layout)) {
            status = E_INVALIDARG;
            goto failed;
        }
        resource->desc.flags = OSVGPU_UMD_RESOURCE_TILED_RGBA32_1D;
        pitch = mip_layout.levels[0].row_bytes;
        allocation_bytes = (mip_layout.bytes + 4095u) & ~(SIZE_T)4095u;
    } else if (osvgpu_try_tiled_array_layout(device, args, &mip_layout, &tiled_array_bytes)) {
        resource->desc.version = OSVGPU_UMD_RESOURCE_TILED_ARRAY_VERSION;
        resource->desc.flags = OSVGPU_UMD_RESOURCE_TILED_MIPS | OSVGPU_UMD_RESOURCE_TILED_ARRAY |
            (args->MipLevels << OSVGPU_UMD_RESOURCE_MIP_SHIFT) |
            (args->ArraySize << OSVGPU_UMD_RESOURCE_LAYER_SHIFT);
        pitch = mip_layout.levels[0].row_bytes;
        allocation_bytes = tiled_array_bytes;
    } else if (args->ArraySize > 1 ||
        (args->Usage == D3D10_DDI_USAGE_STAGING && args->MipLevels > 1)) {
        if (!osvgpu_linear_mip_layout(texel_bytes, resource->desc.width, resource->desc.height,
                args->MipLevels, args->ArraySize, &mip_layout)) { status = E_INVALIDARG; goto failed; }
        resource->linear_mip_count = mip_layout.count;
        resource->linear_array_size = args->ArraySize;
        pitch = mip_layout.levels[0].row_bytes;
        allocation_bytes = ((SIZE_T)mip_layout.bytes * args->ArraySize + 4095u) & ~(SIZE_T)4095u;
    } else if (args->MipLevels > 1 || tiled_color) {
        if (osvgpu_resource_mip_layout_make(resource->desc.format, resource->desc.width,
                resource->desc.height, args->MipLevels, &mip_layout)) { status=E_INVALIDARG; goto failed; }
        resource->desc.flags = OSVGPU_UMD_RESOURCE_TILED_MIPS |
            (args->MipLevels << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
        pitch = mip_layout.levels[0].row_bytes;
        allocation_bytes = (mip_layout.bytes + 4095u) & ~(SIZE_T)4095u;
    }
    const BOOL rg32_array = resource->desc.format == OSVGPU_DXGI_FORMAT_RG32_FLOAT &&
        (resource->desc.flags & OSVGPU_UMD_RESOURCE_TILED_ARRAY);
    if (pitch > UINT32_MAX ||
        allocation_bytes > (rg32_array ? OSVGPU_RG32_ARRAY_MAX_BYTES : OSVGPU_UMD_MAX_RESOURCE_BYTES) ||
        allocation_bytes > UINT32_MAX) {
        status = E_OUTOFMEMORY;
#if OSVGPU_DDI_TRACE
        osvgpu_trace_status("CreateResource allocation size limit", status);
#endif
        goto failed;
    }
    resource->pitch_origin = OSVGPU_PITCH_CREATE;
    resource->desc.pitch = (UINT)pitch;
    resource->desc.allocation_bytes = (UINT)allocation_bytes;
    if (!output)
        return S_OK;
    if (strict_layout) {
        *output = *resource;
        resource = output;
    }
    mandatory_primary = args->pPrimaryDesc != NULL &&
        (!(args->pPrimaryDesc->Flags & DXGI_DDI_PRIMARY_OPTIONAL) ||
         osvgpu_hdr_scanout_format(resource->desc.format) ||
         (device->flip_primaries && osvgpu_optional_primary_flips(args, resource)));
    resource->scanout_primary = mandatory_primary;
    memset(&allocate, 0, sizeof(allocate));
    memset(&allocation_info, 0, sizeof(allocation_info));
    if (mandatory_primary) {
        memset(&primary_desc, 0, sizeof(primary_desc));
        primary_desc.magic = OSVGPU_WDDM_PRIMARY_MAGIC;
        primary_desc.version = OSVGPU_WDDM_PRIMARY_VERSION;
        primary_desc.size = sizeof(primary_desc);
        primary_desc.width = resource->desc.width;
        primary_desc.height = resource->desc.height;
        primary_desc.pitch = resource->desc.pitch;
        primary_desc.format = resource->desc.format;
        primary_desc.allocation_bytes = resource->desc.allocation_bytes;
        allocation_info.pPrivateDriverData = &primary_desc;
        allocation_info.PrivateDriverDataSize = sizeof(primary_desc);
        allocation_info.Flags.Primary = TRUE;
        allocation_info.VidPnSourceId = args->pPrimaryDesc->VidPnSourceId;
        goto allocate_backing;
    }
    /* DWM and other applications open shared surfaces from their own process,
     * which cannot reach this process's pages (such an open fails). Pass no
     * pSystemMem and a zero user_address: the miniport then backs the surface
     * with VidMm's section pages, and CPU access goes through LockCb. */
    section_backed = ((args->MiscFlags & D3D10_DDI_RESOURCE_MISC_SHARED) ||
        (runtime_resource.handle != NULL && osvgpu_interop_section_candidate(
            args->Usage == D3D10_DDI_USAGE_DEFAULT &&
            args->Format == DXGI_FORMAT_B8G8R8A8_UNORM &&
            args->BindFlags == D3D10_DDI_BIND_SHADER_RESOURCE,
            args->MiscFlags, args->MipLevels, args->ArraySize, args->SampleDesc.Count,
            args->pPrimaryDesc != NULL))) &&
        args->ResourceDimension == D3D10DDIRESOURCE_TEXTURE2D && !resource->desc.flags &&
        (resource->desc.format == OSVGPU_DXGI_FORMAT_BGRX8_UNORM ||
         OSVGPU_ESCAPE_FORMAT_IS_RGBA8(resource->desc.format) ||
         (osvgpu_shared_capture_fp16(device) &&
          resource->desc.format == OSVGPU_DXGI_FORMAT_RGBA16_FLOAT));
    if (section_backed) {
        resource->desc.user_address = 0;
        allocation_info.pPrivateDriverData = &resource->desc;
        allocation_info.PrivateDriverDataSize = sizeof(resource->desc);
        goto allocate_backing;
    }
    resource->pixels = VirtualAlloc(NULL, allocation_bytes,
        MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (resource->pixels == NULL) {
        status = E_OUTOFMEMORY;
#if OSVGPU_DDI_TRACE
        osvgpu_trace_status("CreateResource VirtualAlloc", status);
#endif
        goto failed;
    }
    if (tiled_storage && args->pInitialDataUP) {
        for (UINT mip = 0; mip < mip_layout.count; ++mip) {
            const struct osvgpu_mip_level *level = &mip_layout.levels[mip];
            const D3D10_DDIARG_SUBRESOURCE_UP *initial = &args->pInitialDataUP[mip];
            if (osvgpu_upload_tiled_bc(&mip_layout, block_bytes, mip, resource->pixels,
                    initial->pSysMem, initial->SysMemPitch, 0, 0,
                    osvgpu_bc3_blocks(level->width), osvgpu_bc3_blocks(level->height))) {
                status = E_INVALIDARG;
                goto failed;
            }
        }
    } else if (block_bytes && args->pInitialDataUP) {
        for (UINT mip = 0; mip < mip_layout.count; ++mip) {
            const struct osvgpu_mip_level *level = &mip_layout.levels[mip];
            const D3D10_DDIARG_SUBRESOURCE_UP *initial = &args->pInitialDataUP[mip];
            const UINT copy_bytes = osvgpu_bc3_blocks(level->width) * block_bytes;
            for (UINT row = 0; row < osvgpu_bc3_blocks(level->height); ++row)
                memcpy((BYTE *)resource->pixels + level->offset + (SIZE_T)row * level->row_bytes,
                    (const BYTE *)initial->pSysMem + (SIZE_T)row * initial->SysMemPitch, copy_bytes);
        }
    } else if (resource->linear_mip_count && args->pInitialDataUP) {
        for (UINT sub = 0; sub < osvgpu_linear_subresource_count(resource); ++sub) {
            const struct osvgpu_mip_level *level = &mip_layout.levels[sub % mip_layout.count];
            const SIZE_T base = (sub / mip_layout.count) * mip_layout.bytes + level->offset;
            const D3D10_DDIARG_SUBRESOURCE_UP *initial = &args->pInitialDataUP[sub];
            for (UINT y = 0; y < level->height; ++y)
                memcpy((BYTE *)resource->pixels + base + (SIZE_T)y * level->row_bytes,
                    (const BYTE *)initial->pSysMem + (SIZE_T)y * initial->SysMemPitch,
                    level->width * texel_bytes);
        }
    } else if (mip_layout.count && args->pInitialDataUP) {
        const BOOL array = (resource->desc.flags & OSVGPU_UMD_RESOURCE_TILED_ARRAY) != 0;
        const UINT layers = array ? args->ArraySize : 1;
        for (UINT sub = 0; sub < layers * mip_layout.count; ++sub) {
            struct osvgpu_array_span span;
            if (osvgpu_array_span_make(&mip_layout, layers, resource->desc.allocation_bytes,
                    sub, &span)) {
                status = E_INVALIDARG;
                goto failed;
            }
            const struct osvgpu_mip_level *level = &mip_layout.levels[span.mip];
            const D3D10_DDIARG_SUBRESOURCE_UP *initial = &args->pInitialDataUP[sub];
            for (UINT y = 0; y < level->height; ++y)
                for (UINT x = 0; x < level->width; ++x) {
                    UINT offset;
                    if (osvgpu_array_texel_offset(&mip_layout, &span, x, y, &offset)) {
                        status = E_INVALIDARG;
                        goto failed;
                    }
                    memcpy((BYTE *)resource->pixels + offset,
                        (const BYTE *)initial->pSysMem + (SIZE_T)y * initial->SysMemPitch +
                        (SIZE_T)x * texel_bytes, texel_bytes);
                }
        }
    } else if (args->pInitialDataUP != NULL && args->pInitialDataUP[0].pSysMem != NULL) {
        UINT y;
        UINT rows = resource->desc.height;
#if OSVGPU_INTERNAL_PLANE_VIEWS
        if (osvgpu_planar(args->Format)) rows += rows / 2;
#endif
        for (y = 0; y < rows; ++y)
            memcpy((BYTE *)resource->pixels + y * pitch,
                (const BYTE *)args->pInitialDataUP[0].pSysMem +
                    (SIZE_T)y * args->pInitialDataUP[0].SysMemPitch, row_bytes);
    }
    resource->desc.user_address = (UINT64)(ULONG_PTR)resource->pixels;

    allocation_info.pSystemMem = resource->pixels;
    allocation_info.pPrivateDriverData = &resource->desc;
    allocation_info.PrivateDriverDataSize = sizeof(resource->desc);
allocate_backing:;
    /* The allocation record is in/out (the KMD may fill its GPU VA).
     * Keep an independent process-neutral copy as resource private data.
     * hResource and allocation slot zero establish the linkage in VidMm. */
    osvgpu_umd_resource_desc shared_layout;
    if (OSVGPU_INTERNAL_INTEROP_BACKING && section_backed && runtime_resource.handle &&
        resource->format == DXGI_FORMAT_B8G8R8A8_UNORM) {
        shared_layout = resource->desc;
        allocate.pPrivateDriverData = &shared_layout;
        allocate.PrivateDriverDataSize = sizeof(shared_layout);
    }
    allocate.hResource = runtime_resource.handle;
    allocate.NumAllocations = 1;
    allocate.pAllocationInfo2 = &allocation_info;
    status = device->callbacks->pfnAllocateCb(
        device->runtime_device.handle, &allocate);
#if OSVGPU_DDI_TRACE
    osvgpu_trace_status("CreateResource PID",(HRESULT)GetCurrentProcessId());
    osvgpu_trace_status("CreateResource AllocateCb",status);
    osvgpu_trace_status("CreateResource allocation",(HRESULT)allocation_info.hAllocation);
#endif
    if (FAILED(status))
        goto failed;
    if (mandatory_primary)
        resource->desc.gpu_virtual_address = primary_desc.gpu_virtual_address;
    if (args->pPrimaryDesc != NULL && !mandatory_primary)
        args->pPrimaryDesc->DriverFlags |= DXGI_DDI_PRIMARY_DRIVER_FLAG_NO_SCANOUT;
    resource->kernel_resource = allocate.hKMResource;
    resource->allocation = allocation_info.hAllocation;
    resource->allocated = TRUE;
    if (section_backed && args->pInitialDataUP != NULL &&
        args->pInitialDataUP[0].pSysMem != NULL) {
        status = osvgpu_upload_through_lock(resource, &args->pInitialDataUP[0]);
        if (FAILED(status)) {
            D3DDDICB_DEALLOCATE deallocate = {0};
            deallocate.hResource = runtime_resource.handle;
            const HRESULT released = device->callbacks->pfnDeallocateCb(
                device->runtime_device.handle, &deallocate);
            if (FAILED(released)) status = released;
            resource->allocated = FALSE;
            resource->allocation = 0;
            goto failed;
        }
    }
    return S_OK;
failed:
    if (resource->pixels != NULL)
        VirtualFree(resource->pixels, 0, MEM_RELEASE);
    resource->pixels = NULL;
    if (strict_layout && resource == output)
        memset(resource, 0, sizeof(*resource));
    return status;
}

static void osvgpu_report_resource_error(osvgpu_umd_device *device, HRESULT status)
{
    device->last_error = status;
#if OSVGPU_DDI_TRACE
    osvgpu_trace_status("Resource callback failed", status);
#endif
    if (device->core_callbacks && device->core_callbacks->pfnSetErrorCb)
        device->core_callbacks->pfnSetErrorCb(device->runtime_core, status);
}

static void APIENTRY osvgpu_create_resource(D3D10DDI_HDEVICE device_handle,
    const D3D10DDIARG_CREATERESOURCE *args, D3D10DDI_HRESOURCE resource_handle,
    D3D10DDI_HRTRESOURCE runtime_resource)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(device_handle);
#if OSVGPU_DDI_TRACE
    osvgpu_trace_ddi("CreateResource called\r\n",
                     sizeof("CreateResource called\r\n") - 1);
#endif
    if (!resource_handle.pDrvPrivate ||
        osvgpu_calc_private_resource_size(device_handle, args) == (SIZE_T)-1) {
#if OSVGPU_DDI_TRACE
        osvgpu_trace_ddi("CreateResource rejected input\r\n",
                         sizeof("CreateResource rejected input\r\n") - 1);
#endif
        return;
    }
    HRESULT status = osvgpu_prepare_or_create_resource(device, args,
        resource_handle.pDrvPrivate, runtime_resource, FALSE, NULL);
#if OSVGPU_DDI_TRACE
    if (FAILED(status) && args->pMipInfoList) {
        /* format, width, height, status */
        const UINT words[] = {args->Format, args->pMipInfoList[0].TexelWidth,
            args->pMipInfoList[0].TexelHeight, (UINT)status};
        osvgpu_trace_words("ResFailed", words, ARRAYSIZE(words));
    }
#endif
    if (FAILED(status))
        osvgpu_report_resource_error(device, status);
}

/* In a trace build each exit by which the 11.0 path refuses a resource before
 * the 10.x size query writes its source line (card #354). That query writes its
 * own line when it is the one that refuses. */
#if OSVGPU_DDI_TRACE
#define OSVGPU_11_REFUSED(result) \
    (osvgpu_trace_status("Refused11 check line", (HRESULT)__LINE__), (result))
#else
#define OSVGPU_11_REFUSED(result) (result)
#endif

static BOOL osvgpu_translate_resource_11(const D3D11DDIARG_CREATERESOURCE *args,
    D3D10DDIARG_CREATERESOURCE *legacy)
{
    const UINT clamp = D3D11_DDI_RESOURCE_MISC_RESOURCE_CLAMP;
    const UINT misc = D3D10_DDI_RESOURCE_AUTO_GEN_MIP_MAP |
        D3D10_DDI_RESOURCE_MISC_SHARED | D3D10_DDI_RESOURCE_MISC_DISCARD_ON_PRESENT |
        D3D11_DDI_RESOURCE_MISC_DRAWINDIRECT_ARGS | clamp | D3DWDDM2_0DDI_RESOURCE_MISC_DISPLAYABLE_SURFACE;
    /* The capture build also accepts a default buffer dedicated to SO. */
    const BOOL stream_buffer = args &&
        args->ResourceDimension == D3D10DDIRESOURCE_BUFFER &&
        args->Usage == D3D10_DDI_USAGE_DEFAULT &&
        (args->BindFlags == (D3D10_DDI_BIND_VERTEX_BUFFER | D3D10_DDI_BIND_STREAM_OUTPUT) ||
         (OSVGPU_INTERNAL_STREAM_OUTPUT && args->BindFlags == D3D10_DDI_BIND_STREAM_OUTPUT));
    const BOOL structured = args && args->MiscFlags == D3D11_DDI_RESOURCE_MISC_BUFFER_STRUCTURED &&
        args->ResourceDimension == D3D10DDIRESOURCE_BUFFER && args->ByteStride == 4 &&
        args->Usage == D3D10_DDI_USAGE_DEFAULT && args->BindFlags == D3D11_DDI_BIND_UNORDERED_ACCESS &&
        args->pMipInfoList && !(args->pMipInfoList[0].TexelWidth % 4);
    if (!args || (!structured && args->ByteStride) ||
        ((args->BindFlags & ~((D3D10_DDI_BIND_MASK & ~D3D10_DDI_BIND_STREAM_OUTPUT) |
            (args->ResourceDimension == D3D10DDIRESOURCE_BUFFER &&
             args->Usage == D3D10_DDI_USAGE_DEFAULT ? D3D11_DDI_BIND_UNORDERED_ACCESS : 0))) &&
         !stream_buffer) ||
        (args->MapFlags & ~D3D10_DDI_CPU_ACCESS_MASK) || (!structured && (args->MiscFlags & ~misc)) ||
        !args->pMipInfoList || !args->MipLevels || args->MipLevels > OSVGPU_MAX_MIP_LEVELS ||
        !args->ArraySize)
        return OSVGPU_11_REFUSED(FALSE);

    /* Card 354: DWM requests a displayable BGRA primary on the 11.x DDI.
     * Preserve the bit for the shared 10.x scanout/copy decision. */
    if ((args->MiscFlags & D3DWDDM2_0DDI_RESOURCE_MISC_DISPLAYABLE_SURFACE) &&
        (args->MiscFlags != D3DWDDM2_0DDI_RESOURCE_MISC_DISPLAYABLE_SURFACE ||
         !args->pPrimaryDesc || args->ResourceDimension != D3D10DDIRESOURCE_TEXTURE2D ||
         args->Format != DXGI_FORMAT_B8G8R8A8_UNORM || !(args->BindFlags & D3D10_DDI_BIND_PRESENT) ||
         args->Usage != D3D10_DDI_USAGE_DEFAULT || args->MipLevels != 1 || args->ArraySize != 1 ||
         args->SampleDesc.Count != 1 || args->SampleDesc.Quality || args->pInitialDataUP))
        return OSVGPU_11_REFUSED(FALSE);

    /* Keep the legacy backing path independent of the D3D11-only flag. */
    if ((args->MiscFlags & clamp) &&
        (args->MiscFlags != clamp || args->ResourceDimension != D3D10DDIRESOURCE_TEXTURE2D ||
         (args->Usage != D3D10_DDI_USAGE_DEFAULT && args->Usage != D3D10_DDI_USAGE_IMMUTABLE) ||
         args->BindFlags != D3D10_DDI_BIND_SHADER_RESOURCE ||
         args->ArraySize != 1 || args->SampleDesc.Count != 1 || args->pPrimaryDesc ||
         !OSVGPU_ESCAPE_FORMAT_IS_RGBA8(osvgpu_rgba8_storage_format(args->Format))))
        return OSVGPU_11_REFUSED(FALSE);

    const BOOL buffer = args->ResourceDimension == D3D10DDIRESOURCE_BUFFER;
    if (args->MiscFlags & D3D11_DDI_RESOURCE_MISC_DRAWINDIRECT_ARGS) {
        if (!buffer || args->MiscFlags != D3D11_DDI_RESOURCE_MISC_DRAWINDIRECT_ARGS ||
            args->Usage != D3D10_DDI_USAGE_DEFAULT ||
            (args->BindFlags & ~D3D11_DDI_BIND_UNORDERED_ACCESS) || args->MapFlags)
            return OSVGPU_11_REFUSED(FALSE);
    }
    switch (args->ResourceDimension) {
    case D3D10DDIRESOURCE_BUFFER:
        if (args->MipLevels != 1 || args->ArraySize != 1 || args->pPrimaryDesc ||
            (args->pInitialDataUP && !args->pInitialDataUP[0].pSysMem))
            return OSVGPU_11_REFUSED(FALSE);
        break;
    case D3D10DDIRESOURCE_TEXTURE1D:
    case D3D10DDIRESOURCE_TEXTURE2D:
    case D3D10DDIRESOURCE_TEXTURECUBE:
        if (!args->SampleDesc.Count)
            return OSVGPU_11_REFUSED(FALSE);
        break;
    default:
        return OSVGPU_11_REFUSED(FALSE);
    }

    if ((args->Usage == D3D10_DDI_USAGE_DEFAULT && args->MapFlags) ||
        ((args->MiscFlags & D3D10_DDI_RESOURCE_AUTO_GEN_MIP_MAP) &&
         (args->Usage != D3D10_DDI_USAGE_DEFAULT ||
          args->BindFlags != (D3D10_DDI_BIND_SHADER_RESOURCE | D3D10_DDI_BIND_RENDER_TARGET) ||
          args->MiscFlags != D3D10_DDI_RESOURCE_AUTO_GEN_MIP_MAP)) ||
        ((args->MiscFlags & D3D10_DDI_RESOURCE_MISC_SHARED) &&
         (args->Usage != D3D10_DDI_USAGE_DEFAULT || args->pPrimaryDesc ||
          args->SampleDesc.Count != 1 || args->MipLevels != 1 || args->ArraySize != 1)) ||
        ((args->MiscFlags & D3D10_DDI_RESOURCE_MISC_DISCARD_ON_PRESENT) &&
         !(args->BindFlags & D3D10_DDI_BIND_PRESENT)) ||
        (args->pPrimaryDesc &&
         (args->pPrimaryDesc->Flags & ~(DXGI_DDI_PRIMARY_OPTIONAL | DXGI_DDI_PRIMARY_NONPREROTATED))))
        return OSVGPU_11_REFUSED(FALSE);

    const BOOL bc = osvgpu_bc_block_bytes(args->Format) != 0;
    UINT width = args->pMipInfoList[0].TexelWidth;
    UINT height = args->pMipInfoList[0].TexelHeight;
    if (!width || !height || (!buffer &&
        (width > OSVGPU_UMD_MAX_TEXTURE_DIMENSION || height > OSVGPU_UMD_MAX_TEXTURE_DIMENSION)) ||
        ((buffer || args->ResourceDimension == D3D10DDIRESOURCE_TEXTURE1D) && height != 1))
        return OSVGPU_11_REFUSED(FALSE);

    for (UINT i = 0; i < args->MipLevels; ++i) {
        const D3D10DDI_MIPINFO *mip = &args->pMipInfoList[i];
        if (mip->TexelWidth != width || mip->TexelHeight != height || mip->TexelDepth != 1 ||
            mip->PhysicalDepth != 1 ||
            (mip->PhysicalWidth != width && (!bc || mip->PhysicalWidth != ((width + 3u) & ~3u))) ||
            (mip->PhysicalHeight != height && (!bc || mip->PhysicalHeight != ((height + 3u) & ~3u))) ||
            (i + 1 < args->MipLevels && width == 1 && height == 1))
            return OSVGPU_11_REFUSED(FALSE);
        if (width > 1)
            width >>= 1;
        if (height > 1)
            height >>= 1;
    }

    *legacy = (D3D10DDIARG_CREATERESOURCE){
        .pMipInfoList = args->pMipInfoList,
        .pInitialDataUP = args->pInitialDataUP,
        .ResourceDimension = args->ResourceDimension,
        .Usage = args->Usage,
        .BindFlags = args->BindFlags,
        .MapFlags = args->MapFlags,
        .MiscFlags = args->MiscFlags & ~(clamp | D3D11_DDI_RESOURCE_MISC_DRAWINDIRECT_ARGS | D3D11_DDI_RESOURCE_MISC_BUFFER_STRUCTURED),
        .Format = args->Format,
        .SampleDesc = args->SampleDesc,
        .MipLevels = args->MipLevels,
        .ArraySize = args->ArraySize,
        .pPrimaryDesc = args->pPrimaryDesc,
    };
    return TRUE;
}

static HRESULT osvgpu_resource_11(D3D10DDI_HDEVICE handle,
    const D3D11DDIARG_CREATERESOURCE *args, osvgpu_umd_resource *output,
    D3D10DDI_HRTRESOURCE runtime)
{
#if OSVGPU_INTERNAL_PLANE_VIEWS
    if (args && (osvgpu_plane_view_format(args->Format) != args->Format ||
        (osvgpu_plane_bpp(args->Format) && args->MipLevels == 1 && args->ArraySize == 1 &&
         args->SampleDesc.Count == 1 && (args->BindFlags == D3D10_DDI_BIND_RENDER_TARGET ||
         (args->Usage == D3D10_DDI_USAGE_STAGING && !args->BindFlags))))) {
        const D3D10DDI_MIPINFO *mip = args->pMipInfoList;
        const UINT first = osvgpu_plane_view_format(args->Format);
        const UINT bindings = D3D10_DDI_BIND_RENDER_TARGET |
            (osvgpu_planar(args->Format) ? D3D10_DDI_BIND_SHADER_RESOURCE : 0);
        struct osvgpu_plane_span plane;
        if (!osvgpu_device_from_handle(handle) || !mip || args->ResourceDimension != D3D10DDIRESOURCE_TEXTURE2D ||
            args->MipLevels != 1 || args->ArraySize != 1 || args->SampleDesc.Count != 1 ||
            args->SampleDesc.Quality || args->pPrimaryDesc || args->ByteStride || args->MiscFlags ||
            mip->TexelDepth != 1 || !osvgpu_plane_span(args->Format,first,mip->TexelWidth,mip->TexelHeight,&plane) ||
            (args->Usage == D3D10_DDI_USAGE_STAGING ?
             (args->BindFlags || !args->MapFlags || (args->MapFlags & ~D3D10_DDI_CPU_ACCESS_MASK)) :
             (args->Usage != D3D10_DDI_USAGE_DEFAULT || args->MapFlags ||
              (args->BindFlags & ~bindings)))) return E_INVALIDARG;
        UINT rows = plane.height + (osvgpu_planar(args->Format) ? plane.height / 2 : 0);
        const D3D10_DDIARG_SUBRESOURCE_UP *init = args->pInitialDataUP;
        if (init && (!init->pSysMem || !osvgpu_source_pitch_valid(rows,
            plane.width * osvgpu_plane_bpp(first), init->SysMemPitch))) return E_INVALIDARG;
        D3D10DDIARG_CREATERESOURCE linear = {.Format=args->Format,.pMipInfoList=mip,
            .pInitialDataUP=init,.ResourceDimension=args->ResourceDimension,.Usage=args->Usage,
            .BindFlags=args->BindFlags,.MapFlags=args->MapFlags,.SampleDesc=args->SampleDesc,
            .MipLevels=1,.ArraySize=1};
        return osvgpu_prepare_or_create_resource(osvgpu_device_from_handle(handle), &linear, output, runtime, TRUE, &plane);
    }
#elif OSVGPU_INTERNAL_D3D11_DDI
    if (args && args->Format == DXGI_FORMAT_NV12) {
        /* CPU-owned staging for video only. Generic draw/view operations require
         * a kernel allocation and cannot interpret this as an RGB texture. */
        const D3D10DDI_MIPINFO *mip = args->pMipInfoList;
        struct osvgpu_video_layout layout;
        if (!osvgpu_device_from_handle(handle) || !mip || args->ResourceDimension != D3D10DDIRESOURCE_TEXTURE2D ||
            args->MipLevels != 1 || args->ArraySize != 1 || args->SampleDesc.Count != 1 ||
            args->SampleDesc.Quality || args->pPrimaryDesc || args->ByteStride || args->MiscFlags ||
            mip->TexelDepth != 1 || mip->TexelWidth > OSVGPU_UMD_MAX_TEXTURE_DIMENSION ||
            mip->TexelHeight > OSVGPU_UMD_MAX_TEXTURE_DIMENSION ||
            !osvgpu_video_layout_init(&layout, OSVGPU_VIDEO_NV12, mip->TexelWidth, mip->TexelHeight,
                (mip->TexelWidth + 63u) & ~63u) || layout.size > UINT_MAX ||
            (args->Usage == D3D10_DDI_USAGE_STAGING ?
             (args->BindFlags || !args->MapFlags || (args->MapFlags & ~D3D10_DDI_CPU_ACCESS_MASK)) :
             (args->Usage != D3D10_DDI_USAGE_DEFAULT || args->MapFlags ||
              (args->BindFlags & ~D3D10_DDI_BIND_RENDER_TARGET)))) return E_INVALIDARG;
        const D3D10_DDIARG_SUBRESOURCE_UP *init=args->pInitialDataUP;
        if (init && (!init->pSysMem || !osvgpu_source_pitch_valid((UINT)(layout.luma_rows+layout.chroma_rows),
            mip->TexelWidth,init->SysMemPitch))) return E_INVALIDARG;
        if (!output) return S_OK;
        BYTE *pixels=VirtualAlloc(NULL,layout.size,MEM_COMMIT | MEM_RESERVE,PAGE_READWRITE);
        if (!pixels) return E_OUTOFMEMORY;
        *output=(osvgpu_umd_resource){.magic=OSVGPU_UMD_RESOURCE_HANDLE_MAGIC,
            .device=osvgpu_device_from_handle(handle),.format=DXGI_FORMAT_NV12,.usage=args->Usage,
            .bind_flags=args->BindFlags,.map_flags=args->MapFlags,.pixels=pixels,.runtime_resource=runtime};
        output->desc.width=mip->TexelWidth;
        output->desc.height=mip->TexelHeight;
        output->desc.pitch=(UINT)layout.row_pitch;
        output->desc.allocation_bytes=(UINT)layout.size;
        if (init) for (size_t y=0;y<layout.luma_rows+layout.chroma_rows;++y)
            memcpy(pixels+y*layout.row_pitch,(const BYTE *)init->pSysMem+y*init->SysMemPitch,layout.row_bytes);
        return S_OK;
    }
#endif
    D3D10DDIARG_CREATERESOURCE legacy;
#if OSVGPU_INTERNAL_D3D11_COMPUTE
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    if (device && device->compute_bound && args && args->Format == DXGI_FORMAT_R32_UINT &&
        args->ResourceDimension == D3D10DDIRESOURCE_TEXTURE2D &&
        args->MipLevels == 1 && args->ArraySize == 1 && !args->MiscFlags &&
        !args->pPrimaryDesc &&
        ((args->Usage == D3D10_DDI_USAGE_DEFAULT &&
          args->BindFlags == D3D11_DDI_BIND_UNORDERED_ACCESS) ||
         (args->Usage == D3D10_DDI_USAGE_STAGING && !args->BindFlags))) {
        /* Reuse one-GOB four-byte backing and its existing staging copy.
         * The UAV wire descriptor supplies the integer channel interpretation. */
        D3D11DDIARG_CREATERESOURCE backing = *args;
        backing.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        if (backing.BindFlags) backing.BindFlags = D3D10_DDI_BIND_RENDER_TARGET;
        if (!osvgpu_translate_resource_11(&backing, &legacy) ||
            osvgpu_calc_private_resource_size(handle, &legacy) == (SIZE_T)-1)
            return E_INVALIDARG;
        HRESULT status = osvgpu_prepare_or_create_resource(device, &legacy, output, runtime, TRUE, NULL);
        if (SUCCEEDED(status) && output) {
            output->format = args->Format;
            output->bind_flags = args->BindFlags;
        }
        return status;
    }
#endif
    if (!osvgpu_translate_resource_11(args, &legacy))
        return OSVGPU_11_REFUSED(E_INVALIDARG);
    osvgpu_umd_device *owner = osvgpu_device_from_handle(handle);
    if (args->ByteStride && (!owner || !owner->public_compute))
        return OSVGPU_11_REFUSED(E_INVALIDARG);
    D3D10DDIARG_CREATERESOURCE checked = legacy;
    if (legacy.BindFlags & D3D11_DDI_BIND_UNORDERED_ACCESS) {
        if (legacy.ResourceDimension != D3D10DDIRESOURCE_BUFFER ||
            legacy.Usage != D3D10_DDI_USAGE_DEFAULT ||
            (legacy.BindFlags & D3D10_DDI_BIND_CONSTANT_BUFFER))
            return OSVGPU_11_REFUSED(E_INVALIDARG);
        checked.BindFlags &= ~D3D11_DDI_BIND_UNORDERED_ACCESS;
    }
    if (osvgpu_calc_private_resource_size(handle, &checked) == (SIZE_T)-1)
        return OSVGPU_11_REFUSED(E_INVALIDARG);
    HRESULT status = osvgpu_prepare_or_create_resource(osvgpu_device_from_handle(handle),
        &legacy, output, runtime, TRUE, NULL);
    if (SUCCEEDED(status) && output) {
        output->misc_flags = args->MiscFlags;
        output->structured_stride = args->ByteStride;
    }
    return status;
}

static SIZE_T APIENTRY osvgpu_calc_private_resource_size_11(D3D10DDI_HDEVICE handle,
    const D3D11DDIARG_CREATERESOURCE *args)
{
    if (SUCCEEDED(osvgpu_resource_11(handle, args, NULL, (D3D10DDI_HRTRESOURCE){0})))
        return sizeof(osvgpu_umd_resource);
#if OSVGPU_DDI_TRACE
    if (args != NULL) {
        /* What was refused (card #354): dimension, format, usage, bind, map,
         * misc, samples, mips, array, byte stride, primary given, and the first
         * level's width and height. */
        const UINT words[] = {args->ResourceDimension, args->Format, args->Usage,
            args->BindFlags, args->MapFlags, args->MiscFlags, args->SampleDesc.Count,
            args->MipLevels, args->ArraySize, args->ByteStride, args->pPrimaryDesc != NULL,
            args->pMipInfoList ? args->pMipInfoList[0].TexelWidth : 0,
            args->pMipInfoList ? args->pMipInfoList[0].TexelHeight : 0};
        osvgpu_trace_words("Refused11 resource", words, ARRAYSIZE(words));
    }
#endif
    return OSVGPU_REFUSED_SIZE;
}

static void APIENTRY osvgpu_create_resource_11(D3D10DDI_HDEVICE handle,
    const D3D11DDIARG_CREATERESOURCE *args, D3D10DDI_HRESOURCE resource,
    D3D10DDI_HRTRESOURCE runtime)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    if (!device)
        return;
    HRESULT status = resource.pDrvPrivate ?
        osvgpu_resource_11(handle, args, resource.pDrvPrivate, runtime) : E_INVALIDARG;
    if (FAILED(status)) {
#if OSVGPU_DDI_TRACE
        osvgpu_trace_status("CreateResource11 failure", status);
#endif
        /* An internal validation or allocator HRESULT is critical to the runtime
         * if forwarded verbatim. This path does not negotiate rotated primaries. */
        const HRESULT reported = status == E_OUTOFMEMORY || status == D3DDDIERR_OUTOFVIDEOMEMORY ?
            E_OUTOFMEMORY : D3DDDIERR_DEVICEREMOVED;
        osvgpu_report_resource_error(device, reported);
    }
}

static void APIENTRY osvgpu_set_resource_min_lod(D3D10DDI_HDEVICE handle,
    D3D10DDI_HRESOURCE resource_handle, FLOAT min_lod)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    if (!device)
        return;
    osvgpu_umd_resource *resource = osvgpu_resource_from_handle(resource_handle);
    if (!resource || resource->device != device || !resource->allocated ||
        !(resource->misc_flags & D3D11_DDI_RESOURCE_MISC_RESOURCE_CLAMP) || isnan(min_lod)) {
        osvgpu_report_resource_error(device, E_INVALIDARG);
        return;
    }
    resource->resource_min_lod = min_lod > 0.0f ? min_lod : 0.0f;
}

/* Used by the ABI fixture until the rest of the 11.0 table is ready. */
static inline void osvgpu_set_resource_callbacks_11(D3D11DDI_DEVICEFUNCS *funcs)
{
    funcs->pfnCalcPrivateResourceSize = osvgpu_calc_private_resource_size_11;
    funcs->pfnCreateResource = osvgpu_create_resource_11;
    funcs->pfnSetResourceMinLOD = osvgpu_set_resource_min_lod;
}

static SIZE_T APIENTRY osvgpu_calc_private_opened_resource_size(
    D3D10DDI_HDEVICE device_handle,
    CONST D3D10DDIARG_OPENRESOURCE *args)
{
    (void)device_handle;
    (void)args;
    return sizeof(osvgpu_umd_resource);
}

static void APIENTRY osvgpu_open_resource(
    D3D10DDI_HDEVICE device_handle, CONST D3D10DDIARG_OPENRESOURCE *args,
    D3D10DDI_HRESOURCE resource_handle, D3D10DDI_HRTRESOURCE runtime_resource)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(device_handle);
    osvgpu_umd_resource *resource = resource_handle.pDrvPrivate;
    osvgpu_umd_resource_desc desc = {0};
    enum osvgpu_pitch_origin pitch_origin;
    const D3DDDI_OPENALLOCATIONINFO *info;
    if (resource != NULL)
        memset(resource, 0, sizeof(*resource));
    if (device == NULL)
        return;
    if (resource == NULL || args == NULL || args->NumAllocations != 1 ||
        args->pOpenAllocationInfo == NULL)
        goto invalid;
    info = args->pOpenAllocationInfo;
    if (info->hAllocation == 0 || info->pPrivateDriverData == NULL)
        goto invalid;
    if (info->PrivateDriverDataSize == sizeof(desc)) {
        pitch_origin = OSVGPU_PITCH_OPEN_UMD;
        memcpy(&desc, info->pPrivateDriverData, sizeof(desc));
        if (desc.magic != OSVGPU_UMD_RESOURCE_MAGIC ||
            desc.size != sizeof(desc) || !osvgpu_umd_resource_version_valid(&desc))
            goto invalid;
    } else if (info->PrivateDriverDataSize == sizeof(osvgpu_umd_standard_desc)) {
        osvgpu_umd_standard_desc standard;
        memcpy(&standard, info->pPrivateDriverData, sizeof(standard));
        if ((standard.magic != OSVGPU_WDDM_PRIMARY_MAGIC &&
             standard.magic != OSVGPU_WDDM_STANDARD_MAGIC) ||
            standard.version != OSVGPU_WDDM_PRIMARY_VERSION ||
            standard.size != sizeof(standard))
            goto invalid;
        desc.magic = OSVGPU_UMD_RESOURCE_MAGIC;
        desc.version = OSVGPU_UMD_RESOURCE_VERSION;
        desc.size = sizeof(desc);
        desc.width = standard.width;
        desc.height = standard.height;
        pitch_origin = standard.magic == OSVGPU_WDDM_PRIMARY_MAGIC ?
            OSVGPU_PITCH_OPEN_PRIMARY : OSVGPU_PITCH_OPEN_STANDARD;
        desc.pitch = standard.pitch;
        desc.format = standard.format;
        desc.allocation_bytes = standard.allocation_bytes;
        desc.gpu_virtual_address = standard.gpu_virtual_address;
    } else {
        goto invalid;
    }
    if (OSVGPU_INTERNAL_INTEROP_BACKING && args->pPrivateDriverData &&
        args->PrivateDriverDataSize == sizeof(desc)) {
        osvgpu_umd_resource_desc shared_layout;
        UINT magic;
        memcpy(&magic, args->pPrivateDriverData, sizeof(magic));
        if (magic == OSVGPU_UMD_RESOURCE_MAGIC &&
            (!args->hKMResource.handle || !osvgpu_interop_open_layout(args->pPrivateDriverData,
                args->PrivateDriverDataSize, info->pPrivateDriverData, info->PrivateDriverDataSize, &shared_layout)))
            goto invalid;
    }
    const BOOL hdr_primary = pitch_origin == OSVGPU_PITCH_OPEN_PRIMARY &&
        osvgpu_hdr_scanout_format(desc.format);
    const BOOL fp16 = desc.format == OSVGPU_DXGI_FORMAT_RGBA16_FLOAT &&
        !desc.flags && !(desc.pitch % 8u) && !desc.user_address &&
        (hdr_primary ||
         (pitch_origin == OSVGPU_PITCH_OPEN_UMD && osvgpu_shared_capture_fp16(device)) ||
         (pitch_origin == OSVGPU_PITCH_OPEN_PRIMARY && OSVGPU_INTERNAL_DESKTOP_DUPLICATION));
    if (desc.width == 0 || desc.height == 0 ||
        (desc.flags & (OSVGPU_UMD_RESOURCE_RGBA8_4X | OSVGPU_UMD_RESOURCE_COLOR_8X | OSVGPU_UMD_RESOURCE_TILED_ARRAY)) ||
        (!osvgpu_shared_color_format(desc.format) && !hdr_primary) ||
        (desc.format == OSVGPU_DXGI_FORMAT_RGBA16_FLOAT && !fp16) ||
        (!OSVGPU_ESCAPE_FORMAT_IS_RGBA8(desc.format) && desc.flags) ||
        (UINT64)desc.width * osvgpu_color_texel_bytes(desc.format) > desc.pitch ||
        (UINT64)desc.pitch * desc.height > desc.allocation_bytes)
        goto invalid;
    /* The creator's process VA is never valid backing in the opener. */
    desc.user_address = 0;
    resource->magic = OSVGPU_UMD_RESOURCE_HANDLE_MAGIC;
    resource->device = device;
    resource->runtime_resource = runtime_resource;
    resource->desc = desc;
    resource->pitch_origin = pitch_origin;
    resource->format = desc.shared_format ? desc.shared_format : desc.format;
    resource->misc_flags = D3D10_DDI_RESOURCE_MISC_SHARED;
    resource->kernel_resource = args->hKMResource.handle;
    resource->allocation = info->hAllocation;
    resource->usage = D3D10_DDI_USAGE_DEFAULT;
    resource->bind_flags = D3D10_DDI_BIND_RENDER_TARGET | D3D10_DDI_BIND_SHADER_RESOURCE;
    resource->allocated = TRUE;
#if OSVGPU_DDI_TRACE
    osvgpu_trace_status("OpenResource allocation", (HRESULT)resource->allocation);
    {
        /* typed format, storage format, width, height, pitch */
        const UINT words[] = {resource->format, desc.format, desc.width,
            desc.height, desc.pitch};
        osvgpu_trace_words("Opened", words, ARRAYSIZE(words));
        /* pitch origin (enum osvgpu_pitch_origin), allocation, width, height */
        const UINT origin[] = {(UINT)pitch_origin, (UINT)resource->allocation,
            desc.width, desc.height};
        osvgpu_trace_words("OpenedOrigin", origin, ARRAYSIZE(origin));
    }
#endif
    return;
invalid:
    device->last_error = D3DDDIERR_DEVICEREMOVED;
#if OSVGPU_DDI_TRACE
    osvgpu_trace_status("OpenResource rejected metadata", device->last_error);
#endif
    if (device->core_callbacks != NULL && device->core_callbacks->pfnSetErrorCb != NULL)
        device->core_callbacks->pfnSetErrorCb(device->runtime_core, device->last_error);
}

static void APIENTRY osvgpu_destroy_resource(
    D3D10DDI_HDEVICE device_handle, D3D10DDI_HRESOURCE resource_handle)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(device_handle);
    osvgpu_umd_resource *resource =
        osvgpu_resource_from_handle(resource_handle);
    if (device == NULL || resource == NULL || resource->device != device)
        return;
#if OSVGPU_INTERNAL_D3D11_DDI && !OSVGPU_INTERNAL_PLANE_VIEWS
    if (resource->format == DXGI_FORMAT_NV12) {
        VirtualFree(resource->pixels,0,MEM_RELEASE);
        memset(resource,0,sizeof(*resource));
        return;
    }
#endif
    osvgpu_cancel_render_for_allocation(device, resource->allocation);
    if ((resource->mapped || resource->dynamic_discard_locked) && !resource->map_direct) {
        D3DDDICB_UNLOCK unlock = {0};
        unlock.NumAllocations = 1;
        unlock.phAllocations = &resource->map_allocation;
        device->last_error = device->callbacks->pfnUnlockCb(
            device->runtime_device.handle, &unlock);
    }
    osvgpu_rename_release(resource);
    for (osvgpu_umd_rtv *view = device->rtv_list; view; view = view->next) {
        if (view->resource != resource) continue;
        for (UINT i = 0; i < 8; ++i)
            if (device->render_targets[i] == view) device->render_targets[i] = NULL;
        view->resource = NULL;
    }
    for (osvgpu_umd_dsv *view = device->depth_views; view; view = view->next) {
        if (view->resource != resource) continue;
        if (device->depth_view == view) device->depth_view = NULL;
        view->resource = NULL;
    }
    for(osvgpu_umd_srv *v=device->srv_list;v;v=v->next)
        if(v->resource==resource){
            for(UINT stage=0;stage<OSVGPU_UMD_GRAPHICS_STAGE_SLOTS;stage++)for(UINT slot=0;slot<128;slot++)
                if(device->shader_resources[stage][slot]==v)device->shader_resources[stage][slot]=NULL;
            v->resource=NULL;
        }
    for (osvgpu_umd_uav *view = device->uav_list; view; view = view->next)
        if (view->resource == resource) view->resource = NULL;
    for (UINT i=0;i<4;++i) if(device->stream_outputs[i]==resource){
        device->stream_outputs[i]=NULL;device->stream_output_offsets[i]=0;
    }
    for (UINT i=0;i<32;++i) if (device->vertex_buffers[i] == resource) {
        device->vertex_buffers[i] = NULL;
        device->vertex_strides[i] = device->vertex_offsets[i] = 0;
    }
    if (device->index_buffer == resource) {
        device->index_buffer = NULL;
        device->index_format = DXGI_FORMAT_UNKNOWN;
        device->index_offset = 0;
    }
    for (UINT stage=0;stage<OSVGPU_UMD_GRAPHICS_STAGE_SLOTS;stage++)for(UINT slot=0;slot<OSVGPU_DRAW_CBUF_SLOTS;slot++)
        if(device->constant_buffers[stage][slot]==resource)device->constant_buffers[stage][slot]=NULL;
    for (UINT mip = 0; mip < OSVGPU_MAX_MIP_LEVELS; mip++) {
        osvgpu_umd_resource *backing = resource->tiled_render_backing[mip];
        if (backing) {
            osvgpu_release_internal_buffer(backing);
            HeapFree(GetProcessHeap(), 0, backing);
        }
    }
    /* No EvictCb first. Submitted work may still reference the allocation, and
     * DxgKrnl then marks the device hung ("trying to evict an allocation with
     * a pending DMA reference"). Destroying it ends its residency, and the
     * destruction waits for queued work by default (AssumeNotInUse clear). */
    resource->resident = FALSE;
    if (resource->allocated) {
        /* This takes the pages: they are freed once no submitted work can
         * reach them, which may be after this call. */
        const HRESULT status = osvgpu_destroy_allocation(device,
            resource->runtime_resource.handle, NULL, resource->pixels,
            resource->desc.allocation_bytes);
        if (FAILED(status))
            device->last_error = status;
    } else if (resource->pixels != NULL) {
        VirtualFree(resource->pixels, 0, MEM_RELEASE);
    }
    memset(resource, 0, sizeof(*resource));
}

static SIZE_T osvgpu_rtv_admission(
    D3D10DDI_HDEVICE device_handle,
    CONST D3D10DDIARG_CREATERENDERTARGETVIEW *args)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(device_handle);
    osvgpu_umd_resource *resource;
    if (device == NULL || args == NULL)
        return OSVGPU_REFUSED_SIZE;
    resource = osvgpu_resource_from_handle(args->hDrvResource);
#if OSVGPU_INTERNAL_PLANE_VIEWS
    if (resource && resource->plane_storage) {
        struct osvgpu_plane_span plane;
        return resource->device == device && resource->allocated &&
            resource->usage == D3D10_DDI_USAGE_DEFAULT &&
            (resource->bind_flags & D3D10_DDI_BIND_RENDER_TARGET) &&
            args->ResourceDimension == D3D10DDIRESOURCE_TEXTURE2D && !args->Tex2D.MipSlice &&
            !args->Tex2D.FirstArraySlice && args->Tex2D.ArraySize == 1 &&
            osvgpu_plane_span(resource->format, args->Format, resource->desc.width, resource->desc.height, &plane) &&
            resource->desc.pitch == plane.pitch && resource->desc.allocation_bytes == plane.total ?
            sizeof(osvgpu_umd_rtv) : OSVGPU_REFUSED_SIZE;
    }
#endif
    if (resource == NULL || resource->device != device ||
        !resource->allocated || resource->usage != D3D10_DDI_USAGE_DEFAULT ||
        !osvgpu_color_texel_bytes(resource->desc.format) ||
        (resource->bind_flags & D3D10_DDI_BIND_RENDER_TARGET) == 0)
        return OSVGPU_REFUSED_SIZE;
    const UINT levels = max(1u, osvgpu_umd_mip_count(resource->desc.flags));
    UINT layers = 1;
    if (resource->desc.flags & OSVGPU_UMD_RESOURCE_TILED_ARRAY) {
        struct osvgpu_mip_layout layout;
        if (resource->desc.format != OSVGPU_DXGI_FORMAT_RG32_FLOAT ||
            osvgpu_array_layout_from_resource(&resource->desc, &layout))
            return OSVGPU_REFUSED_SIZE;
        layers = osvgpu_umd_layer_count(resource->desc.flags);
    }
    if (args->ResourceDimension != D3D10DDIRESOURCE_TEXTURE2D ||
        args->Tex2D.MipSlice >= levels || args->Tex2D.FirstArraySlice >= layers ||
        args->Tex2D.ArraySize != 1 || !osvgpu_color_view_compatible(resource, args->Format, TRUE))
        return OSVGPU_REFUSED_SIZE;
    return sizeof(osvgpu_umd_rtv);
}

static SIZE_T APIENTRY osvgpu_calc_private_rtv_size(
    D3D10DDI_HDEVICE device_handle,
    CONST D3D10DDIARG_CREATERENDERTARGETVIEW *args)
{
    const SIZE_T size = osvgpu_rtv_admission(device_handle, args);
#if OSVGPU_DDI_TRACE
    /* resource format, view format, dimension, mip, accepted */
    if (args) {
        const osvgpu_umd_resource *resource =
            osvgpu_resource_from_handle(args->hDrvResource);
        const UINT words[] = {resource ? resource->format : 0, args->Format,
            args->ResourceDimension, args->Tex2D.MipSlice, size != (SIZE_T)-1};
        osvgpu_trace_words("RtvAsk", words, ARRAYSIZE(words));
    }
#endif
    return size;
}

static void APIENTRY osvgpu_create_rtv(
    D3D10DDI_HDEVICE device_handle,
    CONST D3D10DDIARG_CREATERENDERTARGETVIEW *args,
    D3D10DDI_HRENDERTARGETVIEW view_handle,
    D3D10DDI_HRTRENDERTARGETVIEW runtime_view)
{
    osvgpu_umd_rtv *view = (osvgpu_umd_rtv *)view_handle.pDrvPrivate;
    (void)runtime_view;
    if (view == NULL || args == NULL ||
        osvgpu_calc_private_rtv_size(device_handle, args) == (SIZE_T)-1)
        return;
    view->magic = OSVGPU_UMD_VIEW_HANDLE_MAGIC;
    view->mip = args->Tex2D.MipSlice;
    view->layer = args->Tex2D.FirstArraySlice;
    view->format = args->Format;
    view->resource = osvgpu_resource_from_handle(args->hDrvResource);
    osvgpu_umd_device *device = view->resource->device;
    view->next = device->rtv_list;
    device->rtv_list = view;
}

static void APIENTRY osvgpu_destroy_rtv(
    D3D10DDI_HDEVICE device_handle, D3D10DDI_HRENDERTARGETVIEW view_handle)
{
    osvgpu_umd_rtv *view = (osvgpu_umd_rtv *)view_handle.pDrvPrivate;
    osvgpu_umd_device *device = osvgpu_device_from_handle(device_handle);
    if (!device || !view) return;
    osvgpu_umd_rtv **link = &device->rtv_list;
    while (*link && *link != view) link = &(*link)->next;
    if (!*link) return;
    *link = view->next;
    for (UINT i = 0; i < 8; ++i)
        if (device->render_targets[i] == view) device->render_targets[i] = NULL;
    memset(view, 0, sizeof(*view));
}

/* Publish one bounded clear using the WDDM allocation list. CPU readback
 * subsequently locks the source allocation so the runtime waits for its
 * scheduler-tracked write fence before exposing it to the CPU. */
static HRESULT osvgpu_submit_graphics_clear(
    osvgpu_umd_device *device, osvgpu_umd_resource *resource,
    const FLOAT color[4], UINT operation, UINT target_slice)
{
    osvgpu_wddm_command command;
    if (device == NULL || resource == NULL || color == NULL ||
        device->command_buffer == NULL ||
        device->command_buffer_size < sizeof(command) ||
        device->allocation_list == NULL || device->allocation_list_size == 0 ||
        !resource->allocated)
        return DXGI_ERROR_UNSUPPORTED;
    memset(&command, 0, sizeof(command));
    command.magic = OSVGPU_WDDM_COMMAND_MAGIC;
    command.version = OSVGPU_WDDM_COMMAND_VERSION;
    command.size = sizeof(command);
    command.operation = operation;
    command.allocation_index = 0;
    command.width = resource->desc.width;
    command.height = resource->desc.height;
    command.pitch = resource->desc.pitch;
    command.format = resource->desc.format;
    command.reserved = target_slice;
    memcpy(command.rgba, color, sizeof(command.rgba));
    memset(&device->allocation_list[0], 0, sizeof(device->allocation_list[0]));
    device->allocation_list[0].hAllocation = resource->allocation;
    device->allocation_list[0].WriteOperation = TRUE;
    memcpy(device->command_buffer, &command, sizeof(command));
    device->pending_command_bytes = sizeof(command);
    device->pending_allocations = 1;
    device->render_pending = TRUE;
    return osvgpu_submit_pending_render(device);
}

static void APIENTRY osvgpu_clear_dsv(D3D10DDI_HDEVICE handle,
    D3D10DDI_HDEPTHSTENCILVIEW view_handle, UINT flags, FLOAT depth, UINT8 stencil)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    if (device && device->predicate_skip) return;
    if (!device || !flags) return;
    osvgpu_umd_dsv *view = device->depth_views;
    while (view && view != view_handle.pDrvPrivate) view = view->next;
    if (!view || !view->resource ||
        (view->resource->desc.flags != OSVGPU_UMD_RESOURCE_DEPTH &&
         osvgpu_depth_samples(view->resource->desc.flags) == 1) ||
        (flags & ~(D3D10_DDI_CLEAR_DEPTH | D3D10_DDI_CLEAR_STENCIL)) ||
        ((flags & D3D10_DDI_CLEAR_STENCIL) &&
         !osvgpu_depth_has_stencil(view->resource->desc.format)) ||
        ((flags & D3D10_DDI_CLEAR_DEPTH) && !(depth >= 0.0f && depth <= 1.0f))) {
        osvgpu_shader_error(device);
        return;
    }
    HRESULT status = osvgpu_submit_pending_render(device);
    if (SUCCEEDED(status)) status = osvgpu_make_resource_resident(view->resource);
    FLOAT value[4] = {0};
    if ((flags & D3D10_DDI_CLEAR_DEPTH) && depth != 0.0f) value[0] = depth;
    if (flags & D3D10_DDI_CLEAR_STENCIL) {
        const UINT stencil_value = stencil;
        const UINT aspects = OSVGPU_CLEAR_STENCIL_ASPECT |
            ((flags & D3D10_DDI_CLEAR_DEPTH) ? OSVGPU_CLEAR_DEPTH_ASPECT : 0);
        memcpy(&value[1], &stencil_value, sizeof(stencil_value));
        memcpy(&value[2], &aspects, sizeof(aspects));
    }
    if (SUCCEEDED(status))
        status = osvgpu_submit_graphics_clear(device, view->resource, value, OSVGPU_WDDM_COMMAND_CLEAR_DEPTH, 0);
    if (FAILED(status)) osvgpu_shader_error(device);
}

#if OSVGPU_INTERNAL_PLANE_VIEWS
#include "osvgpu_umd_planes.inc"
#endif

static void APIENTRY osvgpu_clear_rtv(
    D3D10DDI_HDEVICE device_handle, D3D10DDI_HRENDERTARGETVIEW view_handle,
    FLOAT color[4])
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(device_handle);
    if (device && device->predicate_skip) return;
    osvgpu_umd_rtv *view = (osvgpu_umd_rtv *)view_handle.pDrvPrivate;
    osvgpu_umd_resource *resource;
    HRESULT status;

#if OSVGPU_DDI_TRACE
    osvgpu_trace_ddi("ClearRenderTargetView entered\r\n",
        sizeof("ClearRenderTargetView entered\r\n") - 1);
#endif
    if (device == NULL || view == NULL ||
        view->magic != OSVGPU_UMD_VIEW_HANDLE_MAGIC ||
        view->resource == NULL || view->resource->device != device ||
        !view->resource->allocated || color == NULL ||
        !device->context_created || device->context == NULL ||
        device->command_buffer == NULL ||
        device->command_buffer_size < sizeof(osvgpu_wddm_command) ||
        device->allocation_list == NULL || device->allocation_list_size == 0 ||
        device->callbacks == NULL ||
        device->callbacks->pfnRenderCb == NULL)
        return;
    resource = view->resource;
#if OSVGPU_INTERNAL_PLANE_VIEWS
    if (resource->plane_storage) {
        device->last_error = osvgpu_plane_clear(view,color);
        if (FAILED(device->last_error) && device->core_callbacks && device->core_callbacks->pfnSetErrorCb)
            device->core_callbacks->pfnSetErrorCb(device->runtime_core,device->last_error);
        return;
    }
#endif
    UINT target_slice = 0;
    if (resource->desc.flags & OSVGPU_UMD_RESOURCE_TILED_ARRAY) {
        struct osvgpu_array_span span;
        if (osvgpu_rg32_render_slice(&resource->desc, view->layer + 1, &span)) {
            device->last_error = DXGI_ERROR_UNSUPPORTED;
            if (device->core_callbacks && device->core_callbacks->pfnSetErrorCb)
                device->core_callbacks->pfnSetErrorCb(device->runtime_core, device->last_error);
            return;
        }
        target_slice = view->layer + 1;
    }
    status = osvgpu_submit_pending_render(device);
    if (FAILED(status)) {
        device->last_error = status;
        return;
    }
    osvgpu_umd_resource *clear_target = resource;
    if (osvgpu_umd_mip_count(resource->desc.flags) > 1)
        status = osvgpu_get_tiled_render_backing(resource, view->mip, &clear_target);
    if (SUCCEEDED(status)) status = osvgpu_make_resource_resident(clear_target);
    FLOAT encoded[4];
    const FLOAT *clear_color = color;
    if (osvgpu_rgba8_is_srgb(view->format)) {
        for (UINT i = 0; i < 3; ++i)
            encoded[i] = (FLOAT)osvgpu_linear_to_srgb(color[i]);
        encoded[3] = color[3];
        clear_color = encoded;
    }
    if (SUCCEEDED(status)) {
        status = osvgpu_submit_graphics_clear(device, clear_target, clear_color,
            OSVGPU_WDDM_COMMAND_CLEAR_TARGET, target_slice);
        /* A failed internal submission has no runtime fence to retain it. */
        if (FAILED(status) && osvgpu_color_samples(resource->desc.flags) > 1)
            device->render_pending = FALSE;
    }
    if (SUCCEEDED(status) && clear_target != resource)
        status = osvgpu_copy_region_now(device,resource,view->mip,0,0,0,clear_target,0,NULL);
    if (FAILED(status) && osvgpu_color_samples(resource->desc.flags) > 1 &&
        device->core_callbacks && device->core_callbacks->pfnSetErrorCb)
        device->core_callbacks->pfnSetErrorCb(device->runtime_core, status);
    device->last_error = status;
}

static void osvgpu_bind_render_targets(osvgpu_umd_device *device,
    CONST D3D10DDI_HRENDERTARGETVIEW *views, UINT count, UINT clear,
    D3D10DDI_HDEPTHSTENCILVIEW depth, BOOL legacy)
{
    osvgpu_umd_rtv *resolved[8];
    UINT samples = 1, depth_samples = 1;
    if (!device) return;
    osvgpu_umd_dsv *depth_view = NULL;
    if (depth.pDrvPrivate) {
        for (depth_view = device->depth_views; depth_view; depth_view = depth_view->next)
            if (depth_view == depth.pDrvPrivate) break;
        if (!depth_view || !depth_view->resource) goto rejected;
        if (!legacy && (!depth_view->resource->allocated || depth_view->resource->device != device))
            goto rejected;
        depth_samples = osvgpu_depth_samples(depth_view->resource->desc.flags);
    }
    if (count > 8 || clear > 8-count || (count && !views)) goto rejected;
    for (UINT i=0;i<count;++i) {
        resolved[i] = NULL;
        if (!views[i].pDrvPrivate) continue;
        for (resolved[i] = device->rtv_list; resolved[i]; resolved[i] = resolved[i]->next)
            if (resolved[i] == views[i].pDrvPrivate) break;
        if (!resolved[i] || resolved[i]->magic != OSVGPU_UMD_VIEW_HANDLE_MAGIC ||
            !resolved[i]->resource || resolved[i]->resource->device != device ||
            !resolved[i]->resource->allocated)
            goto rejected;
        const UINT color_samples = osvgpu_color_samples(resolved[i]->resource->desc.flags);
        if (!i) samples = color_samples;
        else if (color_samples != 1 || samples != 1) {
            goto rejected;
        }
    }
    if (depth_samples > 1 && (!count || !resolved[0]) && !osvgpu_extended_msaa_capable(device))
        goto rejected;
    if (count && resolved[0] && depth_view && (samples > 1 || depth_samples > 1)) {
        if (samples != depth_samples) goto rejected;
        const osvgpu_umd_resource_desc *color = &resolved[0]->resource->desc;
        const osvgpu_umd_resource *zs = depth_view->resource;
        if (!zs->allocated || zs->device != device ||
            !osvgpu_4x_color_format(color->format) ||
            resolved[0]->format != resolved[0]->resource->format ||
            (zs->desc.format != DXGI_FORMAT_D24_UNORM_S8_UINT &&
             !(osvgpu_extended_msaa_capable(device) && zs->desc.format == DXGI_FORMAT_D32_FLOAT)) ||
            color->width != zs->desc.width || color->height != zs->desc.height)
            goto rejected;
    }
    device->depth_4x_bind_rejected = FALSE;
    device->depth_view = depth_view;
    if (count) memcpy(device->render_targets,resolved,count*sizeof(*resolved));
    if (clear) memset(device->render_targets+count,0,clear*sizeof(*resolved));
    /* Null trailing slots do not make a slot-zero 4x target an MRT draw. */
    device->render_target_count = samples > 1 ? 1 : count;
    return;

rejected:
    /* A rejected paired bind leaves the old attachments intact. Suppress
     * drawing against them until the runtime binds a supported set. */
    if (legacy && (depth.pDrvPrivate ||
        (device->depth_view && device->depth_view->resource &&
         osvgpu_depth_samples(device->depth_view->resource->desc.flags) > 1)))
        device->depth_4x_bind_rejected = TRUE;
    osvgpu_shader_error(device);
}


static void APIENTRY osvgpu_set_render_targets(
    D3D10DDI_HDEVICE handle, CONST D3D10DDI_HRENDERTARGETVIEW *views,
    UINT count, UINT clear, D3D10DDI_HDEPTHSTENCILVIEW depth)
{
    osvgpu_bind_render_targets(osvgpu_device_from_handle(handle), views, count, clear, depth, TRUE);
}

/* The WDK uses the 64-slot D3D11.1 DDI bound for this shared ABI. */
enum { OSVGPU_OM_DDI_UAV_SLOT_COUNT = 64 };

static void APIENTRY osvgpu_set_render_targets_11(
    D3D10DDI_HDEVICE handle, CONST D3D10DDI_HRENDERTARGETVIEW *views,
    UINT count, UINT clear, D3D10DDI_HDEPTHSTENCILVIEW depth,
    CONST D3D11DDI_HUNORDEREDACCESSVIEW *uavs, CONST UINT *initial_counts,
    UINT uav_start, UINT uav_count, UINT range_start, UINT range_size)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    if (!device) return;

    /* Only append/counter UAV binds consume initial counts. The update range
     * is a hint, so inspect the full binding array even when the hint is empty. */
    (void)initial_counts;
    if (uav_start >= OSVGPU_OM_DDI_UAV_SLOT_COUNT ||
        uav_count > OSVGPU_OM_DDI_UAV_SLOT_COUNT - uav_start ||
        range_start >= OSVGPU_OM_DDI_UAV_SLOT_COUNT ||
        range_size > OSVGPU_OM_DDI_UAV_SLOT_COUNT - range_start ||
        uav_start < count || (uav_count && !uavs))
        goto rejected;
    for (UINT i = 0; i < uav_count; ++i)
        if (uavs[i].pDrvPrivate) goto rejected;

    osvgpu_bind_render_targets(device, views, count, clear, depth, FALSE);
    return;

rejected:
    osvgpu_shader_error(device);
}

static inline void osvgpu_set_om_callbacks_11(D3D11DDI_DEVICEFUNCS *funcs)
{
    funcs->pfnSetRenderTargets = osvgpu_set_render_targets_11;
}

/* Auto-generated mips, cube, indirect arguments, raw and structured buffers and
 * the LOD clamp: none lets anyone outside the device reach the allocation. */
#define OSVGPU_LOCAL_MISC_FLAGS (0x1u | 0x4u | 0x10u | 0x20u | 0x40u | 0x80u)

/* In osvgpu_umd_upload_ring.inc. */
static HRESULT osvgpu_upload_through_ring(osvgpu_umd_device *device,
    osvgpu_umd_resource *dst, UINT subresource, UINT x, UINT y, UINT width,
    UINT height, const BYTE *rows, SIZE_T row_pitch);

/* Whether the CPU may use the driver's own pointer to an allocation instead of
 * LockCb, which waits for all work the context has queued, whatever that work
 * uses. The pages must be the driver's, the GPU must never have been given the
 * allocation (or, for a renamed buffer, have finished with this backing), and
 * nothing outside this device may be able to reach it: not shared, opened,
 * presentable or a flip primary. OSVGPU_DIRECT_UPLOAD=0 brings the lock back. */
static BOOL osvgpu_cpu_owned(const osvgpu_umd_resource *resource)
{
    return resource->device->direct_upload &&
        resource->allocated && resource->pixels && !resource->gpu_referenced &&
        !resource->scanout_primary &&
        !(resource->misc_flags & ~OSVGPU_LOCAL_MISC_FLAGS) &&
        !(resource->bind_flags & D3D10_DDI_BIND_PRESENT);
}

#include "osvgpu_umd_mip.inc"
#include "osvgpu_umd_copy.inc"
#include "osvgpu_umd_upload_ring.inc"

/* CPU upload into the real runtime allocation, ordered against prior work. */
static void osvgpu_update_untimed(D3D10DDI_HDEVICE device_handle,
    D3D10DDI_HRESOURCE resource_handle, UINT subresource,
    CONST D3D10_DDI_BOX *box, CONST VOID *data, UINT row_pitch, UINT depth_pitch)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(device_handle);
    osvgpu_umd_resource *resource = osvgpu_resource_from_handle(resource_handle);
    D3DDDICB_LOCK lock;
    D3DDDICB_UNLOCK unlock;
    D3DKMT_HANDLE allocation;
    HRESULT status = E_INVALIDARG;
    UINT left, right, top, bottom, copy_bytes, y;
    struct osvgpu_copy_view view;
    SIZE_T source_pitch;
    (void)depth_pitch;
    if (device == NULL) return;
    if (resource && (resource->desc.flags &
            (OSVGPU_UMD_RESOURCE_TILED_MIPS | OSVGPU_UMD_RESOURCE_TILED_BC_MASK))) {
        status=osvgpu_update_mip_resource(device,resource,subresource,box,data,row_pitch);
        goto failed;
    }
    if (resource == NULL || resource->device != device ||
        resource->usage != D3D10_DDI_USAGE_DEFAULT ||
        !resource->allocated || resource->mapped || data == NULL ||
        !osvgpu_copy_view_make(resource, subresource, &view))
        goto failed;
    if (box != NULL && (box->left < 0 || box->right < 0 ||
        box->top < 0 || box->bottom < 0 || box->front != 0 || box->back != 1))
        goto failed;
    left = box ? (UINT)box->left : 0;
    right = box ? (UINT)box->right : view.width;
    top = box ? (UINT)box->top : 0;
    bottom = box ? (UINT)box->bottom : view.height;
    if (left > right || right > view.width || top > bottom || bottom > view.height)
        goto failed;
    if (left == right || top == bottom) { device->last_error = S_OK; return; }
    row_pitch = osvgpu_update_row_pitch(&view, right - left, bottom - top, row_pitch);
    if (view.compressed) {
        if (!osvgpu_bc3_axis_valid(left, right - left, view.width) ||
            !osvgpu_bc3_axis_valid(top, bottom - top, view.height))
            goto failed;
        left /= OSVGPU_BC3_BLOCK_EXTENT;
        top /= OSVGPU_BC3_BLOCK_EXTENT;
        right = osvgpu_bc3_blocks(right);
        bottom = osvgpu_bc3_blocks(bottom);
    }
    copy_bytes = (right - left) * view.bpp;
    /* Only a buffer ignores the pitch. A8 and R8 textures are one byte per
     * texel too, and their rows are row_pitch apart. */
    source_pitch = resource->desc.flags == OSVGPU_UMD_RESOURCE_BUFFER ? copy_bytes : row_pitch;
    /* A buffer's one row has no pitch to check. */
    if (!osvgpu_source_pitch_valid(bottom - top, copy_bytes, (UINT)source_pitch)) goto failed;
    status = osvgpu_submit_pending_render(device);
    if (FAILED(status)) goto failed;
    const BOOL renamable = osvgpu_buffer_renamable(resource);
    const BOOL whole = left == 0 && right == view.width;
    if (renamable && (!resource->gpu_referenced || whole ||
                      view.width <= OSVGPU_RENAME_PARTIAL_BYTES)) {
        /* A busy buffer moves to another backing instead of waiting. An update
         * of part of it carries the other bytes across. */
        const void *previous = resource->pixels;
        status = osvgpu_rename(resource, TRUE);
        if (FAILED(status)) goto failed;
        if (!whole && resource->pixels != previous)
            memcpy(resource->pixels, previous, view.width);
        for (y = top; y < bottom; ++y)
            memcpy((BYTE *)resource->pixels + view.base + (SIZE_T)y * view.pitch +
                       (SIZE_T)left * view.bpp,
                   (const BYTE *)data + (SIZE_T)(y - top) * source_pitch,
                   copy_bytes);
        device->last_error = S_OK;
        return;
    }
    if (!renamable && !view.compressed && (view.bpp == 4u || view.bpp == 1u)) {
        status = osvgpu_upload_through_ring(device, resource, subresource, left, top,
            right - left, bottom - top, data, source_pitch);
        if (status != S_FALSE) {
#if OSVGPU_DDI_TRACE
            osvgpu_trace_status("379 update ring status", status);
            osvgpu_trace_status("379 update ring gpu_referenced", resource->gpu_referenced);
#endif
            goto failed;
        }
    }
    memset(&lock, 0, sizeof(lock));
    lock.hAllocation = resource->allocation;
    lock.Flags.LockEntire = TRUE;
    lock.Flags.WriteOnly = TRUE;
    const BOOL owned = osvgpu_cpu_owned(resource);
#if OSVGPU_DDI_TRACE
    osvgpu_trace_status("379 update lock pre gpu_referenced", resource->gpu_referenced);
    osvgpu_trace_status("379 update cpu_owned", owned);
#endif
    if (owned) {
        lock.pData = resource->pixels;
        status = S_OK;
    } else {
        status = device->callbacks->pfnLockCb(device->runtime_device.handle, &lock);
    }
    if (FAILED(status)) goto failed;
    /* The lock waited, or none was needed: until the GPU is given the resource
     * again, the next update need not wait (card #300). */
    resource->gpu_referenced = FALSE;
#if OSVGPU_DDI_TRACE
    osvgpu_trace_status("379 update lock cleared gpu_referenced", resource->gpu_referenced);
#endif
    if (lock.pData != NULL)
        for (y = top; y < bottom; ++y)
            memcpy((BYTE *)lock.pData + view.base + (SIZE_T)y * view.pitch +
                       (SIZE_T)left * view.bpp,
                   (const BYTE *)data + (SIZE_T)(y - top) * source_pitch,
                   copy_bytes);
    allocation = lock.hAllocation;
    memset(&unlock, 0, sizeof(unlock));
    unlock.NumAllocations = 1;
    unlock.phAllocations = &allocation;
    status = owned ? S_OK :
        device->callbacks->pfnUnlockCb(device->runtime_device.handle, &unlock);
    if (SUCCEEDED(status) && lock.pData == NULL) status = E_FAIL;
failed:
    device->last_error = status;
    if (FAILED(status) && device->core_callbacks != NULL &&
        device->core_callbacks->pfnSetErrorCb != NULL)
        device->core_callbacks->pfnSetErrorCb(device->runtime_core, status);
}

static void APIENTRY osvgpu_update_buffer(D3D10DDI_HDEVICE device_handle,
    D3D10DDI_HRESOURCE resource_handle, UINT subresource,
    CONST D3D10_DDI_BOX *box, CONST VOID *data, UINT row_pitch, UINT depth_pitch)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(device_handle);
    if (device && device->predicate_skip) return;
    const osvgpu_umd_resource *resource = osvgpu_resource_from_handle(resource_handle);
    const LONGLONG begin = osvgpu_upload_begin();
    const BOOL used = resource && resource->gpu_referenced;
#if OSVGPU_DDI_TRACE
    const osvgpu_umd_device *traced = osvgpu_device_from_handle(device_handle);
    const UINT64 traced_copies = traced ? traced->gpu_copies : 0;
#endif
    osvgpu_update_untimed(device_handle, resource_handle, subresource, box, data,
        row_pitch, depth_pitch);
#if OSVGPU_DDI_TRACE
    if (resource)
        osvgpu_trace_opened_write(2, resource,
            box ? (UINT)(box->right - box->left) : resource->desc.width,
            box ? (UINT)(box->bottom - box->top) : resource->desc.height,
            traced && traced->gpu_copies != traced_copies);
#endif
    if (begin && resource) {
        const osvgpu_umd_device *device = osvgpu_device_from_handle(device_handle);
        osvgpu_upload_end(begin, "update", resource, used, NULL, FALSE,
            box ? (UINT)(box->right - box->left) : resource->desc.width,
            box ? (UINT)(box->bottom - box->top) : resource->desc.height,
            device ? device->last_error : E_FAIL);
    }
}

static BOOL APIENTRY osvgpu_resource_is_staging_busy(
    D3D10DDI_HDEVICE device_handle, D3D10DDI_HRESOURCE resource_handle)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(device_handle);
    const osvgpu_umd_resource *resource = osvgpu_resource_from_handle(resource_handle);
    if (!device)
        return TRUE;
#if OSVGPU_INTERNAL_D3D11_DDI && !OSVGPU_INTERNAL_PLANE_VIEWS
    if (resource && resource->device == device && resource->format == DXGI_FORMAT_NV12 &&
        resource->usage == D3D10_DDI_USAGE_STAGING) return FALSE;
#endif
    if (!resource || resource->device != device || !resource->allocated ||
        !resource->allocation || resource->usage != D3D10_DDI_USAGE_STAGING)
        goto critical_error;

    /* Check unsubmitted references locally. The runtime lock only sees
     * submitted work, and this query must not flush the command buffer. */
    if (device->render_pending) {
        if (!device->allocation_list ||
            device->pending_allocations > device->allocation_list_size)
            goto critical_error;
        for (UINT i = 0; i < device->pending_allocations; ++i)
            if (device->allocation_list[i].hAllocation == resource->allocation)
                return TRUE;
    }

    /* All staging mips share one allocation. A mapped allocation already
     * belongs to the CPU, so leave the application's lock alone. */
    if (resource->mapped)
        return FALSE;

    D3DDDICB_LOCK lock = {0};
    lock.hAllocation = resource->allocation;
    lock.Flags.LockEntire = TRUE;
    lock.Flags.DonotWait = TRUE;
    /* Use an exclusive, synchronized probe so GPU reads count as well as
     * writes. No CPU access is performed through the temporary mapping. */
    HRESULT status = device->callbacks->pfnLockCb(device->runtime_device.handle, &lock);
    if (status == D3DDDIERR_WASSTILLDRAWING)
        return TRUE;
    if (FAILED(status))
        goto critical_error;

    D3DDDICB_UNLOCK unlock = {0};
    unlock.NumAllocations = 1;
    unlock.phAllocations = &lock.hAllocation;
    status = device->callbacks->pfnUnlockCb(device->runtime_device.handle, &unlock);
    if (SUCCEEDED(status) && lock.pData)
        return FALSE;

critical_error:
    device->last_error = D3DDDIERR_DEVICEREMOVED;
    if (device->core_callbacks && device->core_callbacks->pfnSetErrorCb)
        device->core_callbacks->pfnSetErrorCb(device->runtime_core, device->last_error);
    return TRUE;
}

static void osvgpu_map_resource(
    D3D10DDI_HDEVICE device_handle, D3D10DDI_HRESOURCE resource_handle,
    UINT subresource, D3D10_DDI_MAP map_type, UINT flags,
    D3D10DDI_MAPPED_SUBRESOURCE *mapped, BOOL dynamic_discard,
    LONGLONG trace, LONGLONG *lock_ticks)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(device_handle);
    osvgpu_umd_resource *resource = osvgpu_resource_from_handle(resource_handle);
    D3DDDICB_LOCK lock = {0};
    HRESULT status = E_INVALIDARG;
    BOOL reads = map_type == D3D10_DDI_MAP_READ || map_type == D3D10_DDI_MAP_READWRITE;
    BOOL writes = map_type != D3D10_DDI_MAP_READ;
    if (!mapped || !device) return;
    memset(mapped, 0, sizeof(*mapped));
    if (dynamic_discard && (subresource != 0 || map_type != D3D10_DDI_MAP_WRITE_DISCARD ||
        !resource || resource->usage != D3D10_DDI_USAGE_DYNAMIC ||
        resource->desc.flags != OSVGPU_UMD_RESOURCE_BUFFER))
        goto failed;
#if OSVGPU_INTERNAL_D3D11_DDI && !OSVGPU_INTERNAL_PLANE_VIEWS
    if (resource && resource->format == DXGI_FORMAT_NV12) {
        if (resource->device != device || subresource || resource->mapped || dynamic_discard ||
            resource->usage != D3D10_DDI_USAGE_STAGING || (flags & ~D3D10_DDI_MAP_FLAG_DONOTWAIT) ||
            (map_type != D3D10_DDI_MAP_READ && map_type != D3D10_DDI_MAP_WRITE && map_type != D3D10_DDI_MAP_READWRITE) ||
            (reads && !(resource->map_flags & D3D10_DDI_CPU_ACCESS_READ)) ||
            (writes && !(resource->map_flags & D3D10_DDI_CPU_ACCESS_WRITE))) goto failed;
        resource->mapped=1;
        resource->map_direct=TRUE;
        *mapped=(D3D10DDI_MAPPED_SUBRESOURCE){resource->pixels,resource->desc.pitch,resource->desc.allocation_bytes};
        device->last_error=S_OK;
        return;
    }
#endif
    if (!resource || resource->device != device || resource->dynamic_discard_locked ||
        subresource >= max(1u, osvgpu_linear_subresource_count(resource)) ||
        !resource->allocated || (resource->mapped & (1u << subresource)) ||
        (flags & ~D3D10_DDI_MAP_FLAG_DONOTWAIT)) goto failed;
    if (resource->format == DXGI_FORMAT_R24G8_TYPELESS && !resource->stencil_snapshot_valid)
        goto failed;
    if (resource->usage == D3D10_DDI_USAGE_STAGING) {
        if (map_type != D3D10_DDI_MAP_READ && map_type != D3D10_DDI_MAP_WRITE &&
            map_type != D3D10_DDI_MAP_READWRITE) goto failed;
    } else if (resource->usage == D3D10_DDI_USAGE_DYNAMIC &&
               resource->desc.flags == OSVGPU_UMD_RESOURCE_BUFFER) {
        if (map_type != D3D10_DDI_MAP_WRITE && map_type != D3D10_DDI_MAP_WRITE_DISCARD &&
            map_type != D3D10_DDI_MAP_WRITE_NOOVERWRITE) goto failed;
    } else goto failed;
    if ((reads && !(resource->map_flags & D3D10_DDI_CPU_ACCESS_READ)) ||
        (writes && !(resource->map_flags & D3D10_DDI_CPU_ACCESS_WRITE))) goto failed;
    struct osvgpu_copy_view view;
    if (resource->linear_mip_count && !osvgpu_copy_view_make(resource, subresource, &view))
        goto failed;
    if (resource->mapped) {
        lock.pData = resource->staging_map_base;
        goto mapped_level;
    }
    BOOL direct = FALSE; /* Mapped through the driver's pointer. */
    const BOOL streamed = resource->usage == D3D10_DDI_USAGE_DYNAMIC &&
        osvgpu_buffer_renamable(resource) &&
        (map_type == D3D10_DDI_MAP_WRITE_NOOVERWRITE ||
         map_type == D3D10_DDI_MAP_WRITE_DISCARD);
    /* No-overwrite leaves bytes in use by the GPU untouched, so neither
     * pending nor submitted work has to finish first. */
    if (!streamed || map_type != D3D10_DDI_MAP_WRITE_NOOVERWRITE) {
        status = osvgpu_submit_pending_render(device);
        if (FAILED(status)) goto failed;
    }
    if (streamed) {
        status = map_type == D3D10_DDI_MAP_WRITE_DISCARD ?
            osvgpu_rename(resource, !(flags & D3D10_DDI_MAP_FLAG_DONOTWAIT)) : S_OK;
        lock.hAllocation = resource->allocation;
        lock.pData = resource->pixels;
        direct = TRUE;
        goto locked;
    }
    lock.hAllocation = resource->allocation;
    /* A write-only map of a staging resource the GPU was never given: nothing
     * to wait for, so with DONOTWAIT it is not busy either. */
    if (resource->usage == D3D10_DDI_USAGE_STAGING && !reads && !resource->linear_mip_count &&
        osvgpu_cpu_owned(resource)) {
        lock.pData = resource->pixels;
        status = S_OK;
        direct = TRUE;
        goto locked;
    }
    lock.Flags.LockEntire = TRUE;
    /* One lock backs all mapped subresources. Select access for the allocation
     * so later Maps can use any allowed access mode. */
    lock.Flags.ReadOnly = resource->linear_mip_count ?
        !(resource->map_flags & D3D10_DDI_CPU_ACCESS_WRITE) : reads && !writes;
    lock.Flags.WriteOnly = resource->linear_mip_count ?
        !(resource->map_flags & D3D10_DDI_CPU_ACCESS_READ) : writes && !reads;
    lock.Flags.DonotWait = (flags & D3D10_DDI_MAP_FLAG_DONOTWAIT) != 0;
    /* LockCb waits for WDDM's last write to this allocation, including a
     * staging copy. DONOTWAIT keeps the scheduler's busy result recoverable. */
    const LONGLONG lock_begin = osvgpu_upload_sample(trace);
    status = device->callbacks->pfnLockCb(device->runtime_device.handle, &lock);
    if (lock_ticks)
        *lock_ticks = osvgpu_upload_sample(lock_begin) - lock_begin;
locked:
#if OSVGPU_DDI_TRACE
    osvgpu_trace_status("ResourceMap flags", flags);
    osvgpu_trace_status("ResourceMap LockCb", status);
#endif
    /* LockCb and the D3D10 DDI use different busy HRESULTs. Only the
     * nonblocking Map contract permits this recoverable SetErrorCb result. */
    if (status == D3DDDIERR_WASSTILLDRAWING &&
        (flags & D3D10_DDI_MAP_FLAG_DONOTWAIT))
        status = DXGI_DDI_ERR_WASSTILLDRAWING;
    if (FAILED(status)) goto failed;
    if (!lock.pData || (dynamic_discard && lock.hAllocation != resource->allocation)) {
        D3DDDICB_UNLOCK unlock = {0};
        unlock.NumAllocations = 1; unlock.phAllocations = &lock.hAllocation;
        status = device->callbacks->pfnUnlockCb(device->runtime_device.handle, &unlock);
        if (dynamic_discard && FAILED(status)) {
            resource->map_allocation = lock.hAllocation;
            resource->dynamic_discard_locked = TRUE;
        }
        if (dynamic_discard || SUCCEEDED(status)) status = E_FAIL;
        goto failed;
    }
    resource->map_allocation = lock.hAllocation;
    resource->staging_map_base = lock.pData;
    resource->dynamic_discard_locked = dynamic_discard;
    resource->map_direct = direct;
mapped_level:
    resource->mapped |= 1u << subresource;
    if (resource->linear_mip_count) {
        mapped->pData = (BYTE *)lock.pData + view.base;
        mapped->RowPitch = view.pitch;
        mapped->DepthPitch = view.pitch * (view.compressed ? osvgpu_bc3_blocks(view.height) : view.height);
    } else {
        mapped->pData = lock.pData;
        mapped->RowPitch = resource->desc.pitch;
        mapped->DepthPitch = resource->desc.allocation_bytes;
    }
    device->last_error = S_OK;
    return;
failed:
    if (dynamic_discard && (status != DXGI_DDI_ERR_WASSTILLDRAWING ||
        !(flags & D3D10_DDI_MAP_FLAG_DONOTWAIT)))
        status = D3DDDIERR_DEVICEREMOVED;
    device->last_error = status;
    if (device->core_callbacks && device->core_callbacks->pfnSetErrorCb)
        device->core_callbacks->pfnSetErrorCb(device->runtime_core, status);
}

static void APIENTRY osvgpu_resource_map(
    D3D10DDI_HDEVICE device, D3D10DDI_HRESOURCE resource, UINT subresource,
    D3D10_DDI_MAP map_type, UINT flags, D3D10DDI_MAPPED_SUBRESOURCE *mapped)
{
    const osvgpu_umd_resource *target = osvgpu_resource_from_handle(resource);
    const LONGLONG begin = target && target->usage == D3D10_DDI_USAGE_STAGING ?
        osvgpu_upload_begin() : 0;
    const BOOL used = target && target->gpu_referenced;
    LONGLONG lock_ticks = 0;
    osvgpu_map_resource(device, resource, subresource, map_type, flags, mapped, FALSE, begin, &lock_ticks);
    if (begin) {
        const osvgpu_umd_device *owner = osvgpu_device_from_handle(device);
        const char *op = map_type == D3D10_DDI_MAP_READ ?
            (flags & D3D10_DDI_MAP_FLAG_DONOTWAIT ? "map-read-nowait" : "map-read") :
            map_type == D3D10_DDI_MAP_WRITE ?
            (flags & D3D10_DDI_MAP_FLAG_DONOTWAIT ? "map-write-nowait" : "map-write") :
            "map-readwrite";
        osvgpu_upload_end_timed(begin, op, target, used, NULL, FALSE, target->desc.width,
            target->desc.height, owner ? owner->last_error : E_FAIL, lock_ticks, 0);
    }
}

static void APIENTRY osvgpu_dynamic_resource_map_discard(
    D3D10DDI_HDEVICE device, D3D10DDI_HRESOURCE resource, UINT subresource,
    D3D10_DDI_MAP map_type, UINT flags, D3D10DDI_MAPPED_SUBRESOURCE *mapped)
{
    osvgpu_map_resource(device, resource, subresource, map_type, flags, mapped, TRUE, 0, NULL);
}

static void APIENTRY osvgpu_dynamic_resource_unmap(
    D3D10DDI_HDEVICE device_handle, D3D10DDI_HRESOURCE resource_handle, UINT subresource)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(device_handle);
    osvgpu_umd_resource *resource = osvgpu_resource_from_handle(resource_handle);
    if (!device || !resource || resource->device != device ||
        subresource != 0 || !resource->dynamic_discard_locked || !resource->mapped)
        return;
    const D3DDDICB_UNLOCK unlock = {1, &resource->map_allocation};
    if (!resource->map_direct &&
        FAILED(device->callbacks->pfnUnlockCb(device->runtime_device.handle, &unlock))) {
        /* The runtime may switch directly to destruction after device loss. */
        osvgpu_report_resource_error(device, D3DDDIERR_DEVICEREMOVED);
        return;
    }
    resource->mapped = 0;
    resource->map_direct = FALSE;
    resource->dynamic_discard_locked = FALSE;
    resource->staging_map_base = NULL;
    resource->map_allocation = 0;
    device->last_error = S_OK;
}

static void APIENTRY osvgpu_resource_unmap(
    D3D10DDI_HDEVICE device_handle, D3D10DDI_HRESOURCE resource_handle,
    UINT subresource)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(device_handle);
    osvgpu_umd_resource *resource =
        osvgpu_resource_from_handle(resource_handle);
    D3DDDICB_UNLOCK unlock;
    D3DKMT_HANDLE allocation;
    HRESULT status;
    if (device == NULL || resource == NULL || resource->device != device ||
        resource->dynamic_discard_locked ||
        subresource >= max(1u, osvgpu_linear_subresource_count(resource)) ||
        !(resource->mapped & (1u << subresource)))
        return;
    const UINT remaining = resource->mapped & ~(1u << subresource);
    if (remaining) {
        resource->mapped = remaining;
        device->last_error = S_OK;
        return;
    }
    allocation = resource->map_allocation;
    memset(&unlock, 0, sizeof(unlock));
    unlock.NumAllocations = 1;
    unlock.phAllocations = &allocation;
    status = resource->map_direct ? S_OK : device->callbacks->pfnUnlockCb(
        device->runtime_device.handle, &unlock);
    resource->map_direct = FALSE;
    device->last_error = status;
    if (SUCCEEDED(status) || !resource->linear_mip_count) {
        resource->mapped = 0;
        resource->staging_map_base = NULL;
    }
#if OSVGPU_DDI_TRACE
    osvgpu_trace_status("ResourceUnmap UnlockCb", status);
#endif
}

/* Desktop SDK format identities, distinct from resource support. */
static BOOL osvgpu_known_dxgi_format(DXGI_FORMAT format)
{
    const UINT value = (UINT)format;
    return (value >= 1 && value <= 115) ||
        (value >= 130 && value <= 132) || (value >= 189 && value <= 191);
}

static void APIENTRY osvgpu_check_format_support(
    D3D10DDI_HDEVICE device_handle, DXGI_FORMAT format, UINT *support)
{
#if OSVGPU_DDI_TRACE
    osvgpu_trace_format((UINT)format);
    if (osvgpu_device_from_handle(device_handle) == NULL)
        osvgpu_trace_ddi("CheckFormatSupport invalid device\r\n",
            sizeof("CheckFormatSupport invalid device\r\n") - 1);
    else if (format == DXGI_FORMAT_B8G8R8A8_UNORM)
        osvgpu_trace_ddi("CheckFormatSupport BGRA8\r\n",
            sizeof("CheckFormatSupport BGRA8\r\n") - 1);
    else
        osvgpu_trace_ddi("CheckFormatSupport other format\r\n",
            sizeof("CheckFormatSupport other format\r\n") - 1);
#endif
    osvgpu_umd_device *device = osvgpu_device_from_handle(device_handle);
    if (!device) {
        if (support) *support = 0;
        return;
    }
    if (!support) {
        osvgpu_report_query_status(device, E_INVALIDARG);
        return;
    }
    *support = 0;
    if (!osvgpu_known_dxgi_format(format)) {
        osvgpu_report_query_status(device, E_FAIL);
        return;
    }
    device->last_error = S_OK;
    if (device && osvgpu_color_target_format(format) &&
        (format != DXGI_FORMAT_R32G32_FLOAT || osvgpu_rg32_float_capable(device)))
        *support = D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE |
                   D3D10_DDI_FORMAT_SUPPORT_RENDERTARGET |
                   D3D10_DDI_FORMAT_SUPPORT_BLENDABLE;
    if (osvgpu_packed_sample_texel_bytes(format))
        *support = D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE;
    if (osvgpu_bc_block_bytes(format) && osvgpu_typed_bc_capable(device))
        *support = D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE;
#if OSVGPU_INTERNAL_PLANE_VIEWS
    if (osvgpu_plane_bpp(osvgpu_plane_view_format(format))) {
        *support |= D3D10_DDI_FORMAT_SUPPORT_RENDERTARGET;
        if (osvgpu_planar(format)) *support |= D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE;
    }
#endif
    if (osvgpu_hdr_scanout_format(format))
        *support |= D3D11_1DDI_FORMAT_SUPPORT_DISPLAY;
    if (device && format == DXGI_FORMAT_BC1_UNORM_SRGB &&
        osvgpu_bc1_srgb_sample_capable(device))
        *support = D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE;
    /* FL10 applications take BC1/BC3 UNORM sampling for granted (card #195). */
    if (device && format == DXGI_FORMAT_BC1_UNORM &&
        osvgpu_bc1_srgb_sample_capable(device))
        *support = D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE;
    if (device && format == DXGI_FORMAT_BC3_UNORM &&
        osvgpu_bc3_sample_capable(device))
        *support = D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE;
    /* D24S8 has to say it too, or the runtime fails the device (card #155). */
    if (device && device->qualify_rgba8_4x &&
        (osvgpu_4x_color_dxgi_format(format) ||
         format == DXGI_FORMAT_D24_UNORM_S8_UINT ||
         (osvgpu_extended_msaa_capable(device) &&
          (format == DXGI_FORMAT_D32_FLOAT || format == DXGI_FORMAT_R16G16B16A16_FLOAT))))
        *support |= D3D10_DDI_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET;
    if (format == DXGI_FORMAT_R16_FLOAT || format == DXGI_FORMAT_R32_FLOAT) {
        *support = D3D10_DDI_FORMAT_SUPPORT_RENDERTARGET | D3D10_DDI_FORMAT_SUPPORT_BLENDABLE;
        return;
    }
    /* Said only so that the runtime creates a qualification device. */
    if (device && device->qualify_rgba8_4x && osvgpu_4x_family_only_format(format))
        *support |= D3D10_DDI_FORMAT_SUPPORT_RENDERTARGET |
                    D3D10_DDI_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET;
#if OSVGPU_DDI_TRACE
    osvgpu_trace_status("CheckFormatSupport answer", (HRESULT)*support);
#endif
}

static void APIENTRY osvgpu_check_multisample(
    D3D10DDI_HDEVICE device_handle, DXGI_FORMAT format, UINT sample_count,
    UINT *quality_levels)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(device_handle);
    if (!device) {
        if (quality_levels) *quality_levels = 0;
        return;
    }
    if (!quality_levels || !osvgpu_known_dxgi_format(format)) {
        if (quality_levels) *quality_levels = 0;
        osvgpu_report_query_status(device, E_INVALIDARG);
        return;
    }
    *quality_levels = sample_count == 1 ? 1 : 0;
    device->last_error = S_OK;
    /* 4x is a qualification-only profile. The runtime checks the answers while
     * it creates a device: 4x for D24S8 alone, without a 4x colour format,
     * fails every D3D hardware device with DXGI_ERROR_DRIVER_INTERNAL_ERROR. */
    const BOOL extended = osvgpu_extended_msaa_capable(device);
    const BOOL float_format = format == DXGI_FORMAT_D32_FLOAT || format == DXGI_FORMAT_R16G16B16A16_FLOAT;
    if ((sample_count == 4 && device->qualify_rgba8_4x &&
         (osvgpu_4x_answered_format(format) || (extended && float_format))) ||
        (sample_count == 8 && extended && (float_format || format == DXGI_FORMAT_D24_UNORM_S8_UINT ||
         format == DXGI_FORMAT_R8G8B8A8_UNORM || format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB)))
        *quality_levels = 1;
#if OSVGPU_DDI_TRACE
    osvgpu_trace_status("CheckMultisample format", (HRESULT)format);
    osvgpu_trace_status("CheckMultisample count", (HRESULT)sample_count);
    osvgpu_trace_status("CheckMultisample answer", (HRESULT)*quality_levels);
#endif
}

static void APIENTRY osvgpu_check_counter_info(
    D3D10DDI_HDEVICE device_handle, D3D10DDI_COUNTER_INFO *info)
{
    (void)device_handle;
    if (info != NULL)
        memset(info, 0, sizeof(*info));
}

static void APIENTRY osvgpu_check_counter(
    D3D10DDI_HDEVICE device_handle, D3D10DDI_QUERY query,
    D3D10DDI_COUNTER_TYPE *type, UINT *active_counters,
    LPSTR name, UINT *name_length, LPSTR units, UINT *units_length,
    LPSTR description, UINT *description_length)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(device_handle);
    (void)type;
    (void)active_counters;
    (void)name;
    (void)name_length;
    (void)units;
    (void)units_length;
    (void)description;
    (void)description_length;
    /* No counters are advertised. Runtime-defined counters are optional;
     * out-of-range device-dependent identifiers are invalid arguments.
     * Check functions must remain answerable after device removal. */
    osvgpu_report_query_status(device,
        query >= D3D10DDI_COUNTER_GPU_IDLE &&
        query <= D3D10DDI_COUNTER_TEXTURE_CACHE_HIT_RATE ?
        DXGI_DDI_ERR_UNSUPPORTED : E_INVALIDARG);
}

static UINT osvgpu_aniso_packet_mode(UINT ratio)
{
    switch (ratio) {
    case 1: return OSVGPU_SAMPLER_ANISO_BASE;
    case 2: return OSVGPU_SAMPLER_ANISO_BASE + 1;
    case 4: return OSVGPU_SAMPLER_ANISO_BASE + 2;
    case 6: return OSVGPU_SAMPLER_ANISO_BASE + 3;
    case 8: return OSVGPU_SAMPLER_ANISO_BASE + 4;
    case 10: return OSVGPU_SAMPLER_ANISO_BASE + 5;
    case 12: return OSVGPU_SAMPLER_ANISO_BASE + 6;
    case 16: return OSVGPU_SAMPLER_MIP_LINEAR_ANISO_16;
    default: return 0;
    }
}

/* Conversion is deliberately separate from state creation: unsupported state
 * may be retained, but must never silently change meaning during a draw. */
static BOOL osvgpu_sampler_packet(const D3D10_DDI_SAMPLER_DESC *d,
    struct osvgpu_texture_sampler *out)
{
    struct osvgpu_texture_sampler candidate={0};
    uint32_t header[8];
    const BOOL aniso = d && d->Filter == D3D10_DDI_FILTER_ANISOTROPIC;
    const UINT mode = aniso ? osvgpu_aniso_packet_mode(d->MaxAnisotropy) : 0;
    if(!d || !out || (aniso ? !mode : ((UINT)d->Filter & ~0x15u) != 0) ||
       (mode >= OSVGPU_SAMPLER_ANISO_BASE && !osvgpu_aniso_unrestricted_lod(d)) ||
       !(d->MipLODBias>=-16.0f && d->MipLODBias<=15.99609375f) ||
       !(d->MinLOD<=d->MaxLOD))return FALSE;
    /* Transparent black (Direct2D), opaque black and opaque white have address
     * modes of their own. Any other colour goes into the draw's table: the
     * packet names it as entry 0 here, and the draw gives it its entry. */
    uint32_t border = OSVGPU_ADDRESS_BORDER;
    if(d->AddressU == D3D10_DDI_TEXTURE_ADDRESS_BORDER ||
       d->AddressV == D3D10_DDI_TEXTURE_ADDRESS_BORDER ||
       d->AddressW == D3D10_DDI_TEXTURE_ADDRESS_BORDER) {
        const FLOAT *c = d->BorderColor;
        if(c[0] == 0 && c[1] == 0 && c[2] == 0 && c[3] == 0)
            border = OSVGPU_ADDRESS_BORDER;
        else if(c[0] == 0 && c[1] == 0 && c[2] == 0 && c[3] == 1)
            border = OSVGPU_ADDRESS_BORDER_OPAQUE_BLACK;
        else if(c[0] == 1 && c[1] == 1 && c[2] == 1 && c[3] == 1)
            border = OSVGPU_ADDRESS_BORDER_OPAQUE_WHITE;
        else
            border = OSVGPU_ADDRESS_BORDER_CUSTOM;
    }
    FLOAT min_lod=d->MinLOD<0.0f?0.0f:d->MinLOD>15.99609375f?15.99609375f:d->MinLOD;
    FLOAT max_lod=d->MaxLOD<0.0f?0.0f:d->MaxLOD>15.99609375f?15.99609375f:d->MaxLOD;
    /* Preserve binary32 neighbors of the first half-step through rounding. */
    candidate.min_lod=(UINT)(min_lod*256.0+0.5);
    candidate.max_lod=(UINT)(max_lod*256.0+0.5);
    candidate.lod_bias=(INT)(d->MipLODBias*256.0+(d->MipLODBias<0.0f?-0.5:0.5));
    candidate.mip_filter = aniso ? mode :
        (((UINT)d->Filter & 1u) ? 2u : 1u);
    candidate.min_linear=((UINT)d->Filter>>4)&1u;
    candidate.mag_linear=((UINT)d->Filter>>2)&1u;
    candidate.address_u=d->AddressU == D3D10_DDI_TEXTURE_ADDRESS_BORDER ? border : (UINT)d->AddressU;
    candidate.address_v=d->AddressV == D3D10_DDI_TEXTURE_ADDRESS_BORDER ? border : (UINT)d->AddressV;
    candidate.address_w=d->AddressW == D3D10_DDI_TEXTURE_ADDRESS_BORDER ? border : (UINT)d->AddressW;
    if (mode == OSVGPU_SAMPLER_MIP_LINEAR_ANISO_16 &&
        d->AddressU == D3D10_DDI_TEXTURE_ADDRESS_CLAMP &&
        d->AddressV == D3D10_DDI_TEXTURE_ADDRESS_CLAMP &&
        d->AddressW == D3D10_DDI_TEXTURE_ADDRESS_BORDER &&
        d->ComparisonFunc == D3D10_DDI_COMPARISON_NEVER &&
        d->MipLODBias == 0 && d->MinLOD == 0 && d->MaxLOD == 0 &&
        d->BorderColor[0] == 0 && d->BorderColor[1] == 0 &&
        d->BorderColor[2] == 0 && d->BorderColor[3] == 0)
        candidate.mip_filter = OSVGPU_SAMPLER_SCENE_SHADOW;
    const struct osvgpu_border_color colors[OSVGPU_BORDER_COLORS] = {
        osvgpu_sampler_border(d)};
    if(osvgpu_sampler_header_borders(&candidate,colors,header))return FALSE;
    *out=candidate;return TRUE;
}

static SIZE_T APIENTRY osvgpu_calc_private_sampler_size(
    D3D10DDI_HDEVICE h, CONST D3D10_DDI_SAMPLER_DESC *desc)
{ (void)h; (void)desc; return sizeof(osvgpu_umd_sampler); }

static void APIENTRY osvgpu_create_sampler(D3D10DDI_HDEVICE h,
    CONST D3D10_DDI_SAMPLER_DESC *desc,D3D10DDI_HSAMPLER handle,
    D3D10DDI_HRTSAMPLER runtime)
{
    osvgpu_umd_device *d=osvgpu_device_from_handle(h);
    osvgpu_umd_sampler *s=handle.pDrvPrivate;(void)runtime;
    if(!d)return;
    if(!s || !desc){osvgpu_shader_error(d);return;}
    memset(s,0,sizeof(*s));s->device=d;s->desc=*desc;
#if OSVGPU_DDI_TRACE
    {
        /* filter, address U V W, comparison, max anisotropy, border bits */
        UINT words[10] = {desc->Filter,desc->AddressU,desc->AddressV,desc->AddressW,
            desc->ComparisonFunc,desc->MaxAnisotropy};
        memcpy(&words[6],desc->BorderColor,sizeof(desc->BorderColor));
        osvgpu_trace_words("SamplerState",words,ARRAYSIZE(words));
    }
#endif
    if (!osvgpu_sampler_packet(desc, &s->packet))
        return;
    const UINT features = d->adapter ? d->adapter->adapter_info.features : 0;
    const UINT mode = s->packet.mip_filter;
    if (mode == OSVGPU_SAMPLER_SCENE_SHADOW) {
        s->packet_supported = (features & OSVGPU_UMD_FEATURE_SCENE_SAMPLER) != 0;
        return;
    }
    s->packet_supported = mode < OSVGPU_SAMPLER_MIP_LINEAR_ANISO_16 ||
        (mode == OSVGPU_SAMPLER_MIP_LINEAR_ANISO_16 ?
            (features & OSVGPU_UMD_FEATURE_PITCH_2D_ANISO_16) != 0 :
            (features & OSVGPU_UMD_FEATURE_TEXTURE_2D_ANISO) != 0);
}
static void APIENTRY osvgpu_destroy_sampler(D3D10DDI_HDEVICE h,D3D10DDI_HSAMPLER handle)
{
    osvgpu_umd_device *d=osvgpu_device_from_handle(h);
    osvgpu_umd_sampler *s=handle.pDrvPrivate;
    if(!d || !s)return;
    if(s->device!=d){osvgpu_shader_error(d);return;}
    for(UINT stage=0;stage<OSVGPU_UMD_GRAPHICS_STAGE_SLOTS;stage++)for(UINT i=0;i<16;i++)
        if(d->samplers[stage][i]==s)d->samplers[stage][i]=NULL;
    memset(s,0,sizeof(*s));
}
static void osvgpu_bind_samplers(D3D10DDI_HDEVICE h,UINT stage,UINT first,
    UINT count,CONST D3D10DDI_HSAMPLER *handles)
{
    osvgpu_umd_device *d=osvgpu_device_from_handle(h);
    osvgpu_umd_sampler *resolved[16];
    if(!d)return;
    if(stage>=ARRAYSIZE(d->samplers) || first>16 || count>16-first || (count && !handles)){
        osvgpu_shader_error(d);return;
    }
    for(UINT i=0;i<count;i++){
        resolved[i]=handles[i].pDrvPrivate;
        if(resolved[i] && resolved[i]->device!=d){osvgpu_shader_error(d);return;}
    }
    for(UINT i=0;i<count;i++)d->samplers[stage][first+i]=resolved[i];
}
static void APIENTRY osvgpu_set_samplers(D3D10DDI_HDEVICE h,UINT f,UINT n,CONST D3D10DDI_HSAMPLER *s)
{osvgpu_bind_samplers(h,1,f,n,s);}
static void APIENTRY osvgpu_vs_samplers(D3D10DDI_HDEVICE h,UINT f,UINT n,CONST D3D10DDI_HSAMPLER *s)
{osvgpu_bind_samplers(h,0,f,n,s);}
static void APIENTRY osvgpu_gs_samplers(D3D10DDI_HDEVICE h,UINT f,UINT n,CONST D3D10DDI_HSAMPLER *s)
{osvgpu_bind_samplers(h,2,f,n,s);}

#if OSVGPU_INTERNAL_D3D11_DDI
static void APIENTRY osvgpu_cs_samplers(D3D10DDI_HDEVICE h, UINT first, UINT count,
    CONST D3D10DDI_HSAMPLER *samplers)
{
    osvgpu_bind_samplers(h, OSVGPU_SHADER_COMPUTE, first, count, samplers);
}
static void APIENTRY osvgpu_hs_samplers(D3D10DDI_HDEVICE h, UINT first, UINT count,
    CONST D3D10DDI_HSAMPLER *samplers)
{
    osvgpu_bind_samplers(h, OSVGPU_UMD_STAGE_HULL, first, count, samplers);
}

static void APIENTRY osvgpu_ds_samplers(D3D10DDI_HDEVICE h, UINT first, UINT count,
    CONST D3D10DDI_HSAMPLER *samplers)
{
    osvgpu_bind_samplers(h, OSVGPU_UMD_STAGE_DOMAIN, first, count, samplers);
}
#endif

static void APIENTRY osvgpu_flush(D3D10DDI_HDEVICE device_handle)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(device_handle);
    HRESULT status = osvgpu_submit_pending_render(device);
    if (device != NULL && FAILED(status))
        device->last_error = status;
}

static void APIENTRY osvgpu_destroy_device(D3D10DDI_HDEVICE device_handle)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(device_handle);
    if (device != NULL) {
        if (device->query_report) {
            osvgpu_release_internal_buffer(device->query_report);
            HeapFree(GetProcessHeap(), 0, device->query_report);
        }
        if(device->zero_cbuf){
            osvgpu_release_internal_buffer(device->zero_cbuf);
            HeapFree(GetProcessHeap(),0,device->zero_cbuf);device->zero_cbuf=NULL;
        }
        osvgpu_upload_release(device);
#if OSVGPU_INTERNAL_SPIRV_SUBMIT
        osvgpu_forget_spirv_device(device);
        osvgpu_release_spirv_programs(device);
#endif
#if OSVGPU_INTERNAL_D3D11_COMPUTE
        while (device->compute_programs)
            osvgpu_destroy_compute_11(device_handle,
                (D3D10DDI_HSHADER){device->compute_programs});
#endif
        osvgpu_destroy_shader_compiler(device);
        osvgpu_drain_at_device_destroy(device);
        osvgpu_destroy_paging_queue(device);
        osvgpu_destroy_context(device);
        memset(device, 0, sizeof(*device));
    }
}

__declspec(dllexport) HRESULT APIENTRY OpenAdapter10(
    D3D10DDIARG_OPENADAPTER *args)
{
    D3D10DDI_ADAPTERFUNCS funcs;
    HRESULT status;
    if (args == NULL || args->pAdapterFuncs == NULL)
        return E_INVALIDARG;
    status = osvgpu_open_adapter(args);
    if (FAILED(status))
        return status;
    memset(&funcs, 0, sizeof(funcs));
    funcs.pfnCalcPrivateDeviceSize = osvgpu_calc_private_device_size;
    funcs.pfnCreateDevice = osvgpu_create_device;
    funcs.pfnCloseAdapter = osvgpu_close_adapter;
    *args->pAdapterFuncs = funcs;
    return S_OK;
}

__declspec(dllexport) HRESULT APIENTRY OpenAdapter10_2(
    D3D10DDIARG_OPENADAPTER *args)
{
    D3D10_2DDI_ADAPTERFUNCS funcs;
    HRESULT status;
    if (args == NULL || args->pAdapterFuncs_2 == NULL)
        return E_INVALIDARG;
#if OSVGPU_DDI_TRACE
    osvgpu_trace_status("OpenAdapter10_2 interface", (HRESULT)args->Interface);
    osvgpu_trace_status("OpenAdapter10_2 version", (HRESULT)args->Version);
#endif
    status = osvgpu_open_adapter(args);
    if (FAILED(status))
        return status;
    memset(&funcs, 0, sizeof(funcs));
    funcs.pfnCalcPrivateDeviceSize = osvgpu_calc_private_device_size;
    funcs.pfnCreateDevice = osvgpu_create_device;
    funcs.pfnCloseAdapter = osvgpu_close_adapter;
    funcs.pfnGetSupportedVersions = osvgpu_get_supported_versions;
    funcs.pfnGetCaps = osvgpu_get_caps;
    *args->pAdapterFuncs_2 = funcs;
    return S_OK;
}

#ifndef OSVGPU_WOW64_UMD
#include "osvgpu_umd_d3d12.inc"
#endif
