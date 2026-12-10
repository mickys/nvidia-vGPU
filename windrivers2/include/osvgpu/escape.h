#ifndef OSVGPU_ESCAPE_H
#define OSVGPU_ESCAPE_H

#include <stdint.h>

#define OSVGPU_ESCAPE_MAGIC 0x4556474fu
#define OSVGPU_ESCAPE_VERSION 1u
#define OSVGPU_ESCAPE_COPY16 1u
#define OSVGPU_ESCAPE_COPY_PAGE 2u
#define OSVGPU_ESCAPE_GRAPHICS_INIT 3u
#define OSVGPU_ESCAPE_GRAPHICS_CLEAR 4u
#define OSVGPU_ESCAPE_PAGE_BYTES 4096u
#define OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM 87u
#define OSVGPU_ESCAPE_FORMAT_R8_UNORM 61u
#define OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM 28u
/* One byte per texel, sampled only: Direct2D masks and DirectWrite glyphs. */
#define OSVGPU_ESCAPE_FORMAT_A8_UNORM 65u
/* Private storage-only format IDs. The VkFormat stays in the ICD. */
#define OSVGPU_STORAGE_FORMAT_TEXEL_2  0x10002u
#define OSVGPU_STORAGE_FORMAT_TEXEL_8  0x10008u
#define OSVGPU_STORAGE_FORMAT_TEXEL_16 0x10010u

static inline uint32_t osvgpu_optimal_color_texel_bytes(uint32_t format)
{
    switch (format) {
    case OSVGPU_ESCAPE_FORMAT_R8_UNORM: return 1;
    case OSVGPU_STORAGE_FORMAT_TEXEL_2: return 2;
    case OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM:
    case OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM: return 4;
    case OSVGPU_STORAGE_FORMAT_TEXEL_8: return 8;
    case OSVGPU_STORAGE_FORMAT_TEXEL_16: return 16;
    default: return 0;
    }
}

#define OSVGPU_DXGI_FORMAT_RGB10A2_UNORM 24u

#define OSVGPU_DXGI_FORMAT_RGBA32_FLOAT 2u
#define OSVGPU_RGBA32_FLOAT_TEXEL_BYTES 16u
#define OSVGPU_DXGI_FORMAT_RGBA16_FLOAT 10u
#define OSVGPU_DXGI_FORMAT_RG32_FLOAT 16u
#define OSVGPU_DXGI_FORMAT_RGBA8_TYPELESS 27u
#define OSVGPU_DXGI_FORMAT_RGBA8_SRGB 29u
#define OSVGPU_DXGI_FORMAT_BGRX8_UNORM 88u
#define OSVGPU_DXGI_FORMAT_BGRA8_TYPELESS 90u
#define OSVGPU_DXGI_FORMAT_BGRA8_SRGB 91u
#define OSVGPU_DXGI_FORMAT_BGRX8_SRGB 93u

static inline int osvgpu_bgrx8_format(uint32_t format)
{
    return format == OSVGPU_DXGI_FORMAT_BGRX8_UNORM ||
        format == OSVGPU_DXGI_FORMAT_BGRX8_SRGB;
}

static inline uint32_t osvgpu_rgba8_storage_format(uint32_t format)
{
    switch (format) {
    case OSVGPU_DXGI_FORMAT_RGBA8_TYPELESS:
    case OSVGPU_DXGI_FORMAT_RGBA8_SRGB:
        return OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM;
    case OSVGPU_DXGI_FORMAT_BGRA8_TYPELESS:
    case OSVGPU_DXGI_FORMAT_BGRA8_SRGB:
        return OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM;
    default:
        return format;
    }
}

static inline int osvgpu_rgba8_is_srgb(uint32_t format)
{
    return format == OSVGPU_DXGI_FORMAT_RGBA8_SRGB ||
        format == OSVGPU_DXGI_FORMAT_BGRA8_SRGB;
}

#define OSVGPU_ESCAPE_FORMAT_IS_RGBA8(format) \
    ((format) == OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM || \
     (format) == OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM)

/* Formats with a single pitch-linear allocation that DXGI can share. */
static inline int osvgpu_shared_color_format(uint32_t format)
{
    return OSVGPU_ESCAPE_FORMAT_IS_RGBA8(format) ||
        format == OSVGPU_DXGI_FORMAT_BGRX8_UNORM || format == OSVGPU_DXGI_FORMAT_RGBA16_FLOAT;
}

static inline int osvgpu_color_is_offscreen_float(uint32_t format)
{
    return format == OSVGPU_DXGI_FORMAT_RGBA16_FLOAT ||
        format == OSVGPU_DXGI_FORMAT_RG32_FLOAT;
}

/* One byte a texel: A8 and R8. Sampled and staged textures have linear rows
 * (card #141); a render target has block-linear backing (card #170). */
static inline int osvgpu_byte_color_format(uint32_t format)
{
    return format == OSVGPU_ESCAPE_FORMAT_A8_UNORM ||
        format == OSVGPU_ESCAPE_FORMAT_R8_UNORM;
}

#define OSVGPU_DXGI_FORMAT_RGBA8_UINT 30u
#define OSVGPU_DXGI_FORMAT_R16_FLOAT 54u

#define OSVGPU_DXGI_FORMAT_R32_FLOAT 41u

#if OSVGPU_INTERNAL_PLANE_VIEWS
#include "plane_views.h"
#endif
#define OSVGPU_DXGI_FORMAT_R11G11B10_FLOAT 26u
#define OSVGPU_DXGI_FORMAT_R9G9B9E5_SHAREDEXP 67u
#define OSVGPU_DXGI_FORMAT_B5G6R5_UNORM 85u
#define OSVGPU_DXGI_FORMAT_B5G5R5A1_UNORM 86u
#define OSVGPU_DXGI_FORMAT_B4G4R4A4_UNORM 115u

static inline uint32_t osvgpu_packed_sample_texel_bytes(uint32_t format)
{
    switch (format) {
    case OSVGPU_DXGI_FORMAT_R11G11B10_FLOAT:
    case OSVGPU_DXGI_FORMAT_R9G9B9E5_SHAREDEXP: return 4;
    case OSVGPU_DXGI_FORMAT_B5G6R5_UNORM:
    case OSVGPU_DXGI_FORMAT_B5G5R5A1_UNORM:
    case OSVGPU_DXGI_FORMAT_B4G4R4A4_UNORM: return 2;
    default: return 0;
    }
}

/* Native offscreen storage formats. The escape and present paths remain RGBA8. */
static inline uint32_t osvgpu_color_texel_bytes(uint32_t format)
{
    if (osvgpu_color_is_offscreen_float(format)) return 8u;
    if (format == OSVGPU_DXGI_FORMAT_R16_FLOAT) return 2u;
    if (format == OSVGPU_DXGI_FORMAT_R32_FLOAT) return 4u;
    if (osvgpu_byte_color_format(format)) return 1u;
    const uint32_t packed = osvgpu_packed_sample_texel_bytes(format);
    if (packed) return packed;
    return (OSVGPU_ESCAPE_FORMAT_IS_RGBA8(format) || format == OSVGPU_DXGI_FORMAT_RGBA8_UINT ||
        format == OSVGPU_DXGI_FORMAT_RGB10A2_UNORM ||
        osvgpu_bgrx8_format(format)) ? 4u : 0u;
}

/* C997 render selectors for the typed 16-bit component allocations.
 * The storage identifiers are the matching DXGI format numbers. */
typedef struct osvgpu_typed_color_target {
    uint32_t method, texel_bytes;
    int integer;
} osvgpu_typed_color_target;

static inline osvgpu_typed_color_target osvgpu_color_target_16bit(uint32_t format)
{
    switch (format) {
    case 54: return (osvgpu_typed_color_target){0xf2u, 2, 0}; /* R16_FLOAT */
    case 57: return (osvgpu_typed_color_target){0xf1u, 2, 1}; /* R16_UINT */
    case 59: return (osvgpu_typed_color_target){0xf0u, 2, 1}; /* R16_SINT */
    case 34: return (osvgpu_typed_color_target){0xdeu, 4, 0}; /* RG16_FLOAT */
    case 36: return (osvgpu_typed_color_target){0xddu, 4, 1}; /* RG16_UINT */
    case 38: return (osvgpu_typed_color_target){0xdcu, 4, 1}; /* RG16_SINT */
    case OSVGPU_DXGI_FORMAT_RGBA16_FLOAT: return (osvgpu_typed_color_target){0xcau, 8, 0};
    case 12: return (osvgpu_typed_color_target){0xc9u, 8, 1}; /* RGBA16_UINT */
    case 14: return (osvgpu_typed_color_target){0xc8u, 8, 1}; /* RGBA16_SINT */
    default: return (osvgpu_typed_color_target){0, 0, 0};
    }
}

/* Separate block-linear identities for the Vulkan 32-bit targets. */
#define OSVGPU_STORAGE_FORMAT_R32_FLOAT_TARGET 0x20029u
#define OSVGPU_STORAGE_FORMAT_R32_UINT_TARGET 0x2002au
#define OSVGPU_STORAGE_FORMAT_R32_SINT_TARGET 0x2002bu
#define OSVGPU_STORAGE_FORMAT_RG32_FLOAT_TARGET 0x20010u
#define OSVGPU_STORAGE_FORMAT_RG32_UINT_TARGET 0x20011u
#define OSVGPU_STORAGE_FORMAT_RG32_SINT_TARGET 0x20012u
#define OSVGPU_STORAGE_FORMAT_RGBA32_FLOAT_TARGET 0x20002u
#define OSVGPU_STORAGE_FORMAT_RGBA32_UINT_TARGET 0x20003u
#define OSVGPU_STORAGE_FORMAT_RGBA32_SINT_TARGET 0x20004u

static inline osvgpu_typed_color_target osvgpu_color_target_32bit(uint32_t format)
{
    switch (format) {
    case OSVGPU_STORAGE_FORMAT_R32_FLOAT_TARGET: return (osvgpu_typed_color_target){0xe5u, 4, 0};
    case OSVGPU_STORAGE_FORMAT_R32_UINT_TARGET: return (osvgpu_typed_color_target){0xe4u, 4, 1};
    case OSVGPU_STORAGE_FORMAT_R32_SINT_TARGET: return (osvgpu_typed_color_target){0xe3u, 4, 1};
    case OSVGPU_STORAGE_FORMAT_RG32_FLOAT_TARGET: return (osvgpu_typed_color_target){0xcbu, 8, 0};
    case OSVGPU_STORAGE_FORMAT_RG32_UINT_TARGET: return (osvgpu_typed_color_target){0xcdu, 8, 1};
    case OSVGPU_STORAGE_FORMAT_RG32_SINT_TARGET: return (osvgpu_typed_color_target){0xccu, 8, 1};
    case OSVGPU_STORAGE_FORMAT_RGBA32_FLOAT_TARGET: return (osvgpu_typed_color_target){0xc0u, 16, 0};
    case OSVGPU_STORAGE_FORMAT_RGBA32_UINT_TARGET: return (osvgpu_typed_color_target){0xc2u, 16, 1};
    case OSVGPU_STORAGE_FORMAT_RGBA32_SINT_TARGET: return (osvgpu_typed_color_target){0xc1u, 16, 1};
    default: return (osvgpu_typed_color_target){0, 0, 0};
    }
}

/* Vulkan packed and narrow targets, separate from the D3D surface IDs. */
#define OSVGPU_STORAGE_FORMAT_RGB565_UNORM_TARGET 0x201e8u
#define OSVGPU_STORAGE_FORMAT_A1RGB555_UNORM_TARGET 0x201e9u
#define OSVGPU_STORAGE_FORMAT_RGB10A2_UNORM_TARGET 0x201d1u
#define OSVGPU_STORAGE_FORMAT_RGB10A2_UINT_TARGET 0x201d2u
#define OSVGPU_STORAGE_FORMAT_R8_UNORM_TARGET 0x201f3u
#define OSVGPU_STORAGE_FORMAT_R8_UINT_TARGET 0x201f6u
#define OSVGPU_STORAGE_FORMAT_R8_SINT_TARGET 0x201f5u
#define OSVGPU_STORAGE_FORMAT_RG8_UNORM_TARGET 0x201eau
#define OSVGPU_STORAGE_FORMAT_RG8_UINT_TARGET 0x201edu
#define OSVGPU_STORAGE_FORMAT_RG8_SINT_TARGET 0x201ecu
#define OSVGPU_STORAGE_FORMAT_RGBA8_UINT_TARGET 0x201d9u
#define OSVGPU_STORAGE_FORMAT_RGBA8_SINT_TARGET 0x201d8u

static inline osvgpu_typed_color_target osvgpu_color_target_packed(uint32_t format)
{
    switch (format) {
    case OSVGPU_STORAGE_FORMAT_RGB565_UNORM_TARGET: return (osvgpu_typed_color_target){0xe8u, 2, 0};
    case OSVGPU_STORAGE_FORMAT_A1RGB555_UNORM_TARGET: return (osvgpu_typed_color_target){0xe9u, 2, 0};
    case OSVGPU_STORAGE_FORMAT_RGB10A2_UNORM_TARGET: return (osvgpu_typed_color_target){0xd1u, 4, 0};
    case OSVGPU_STORAGE_FORMAT_RGB10A2_UINT_TARGET: return (osvgpu_typed_color_target){0xd2u, 4, 1};
    case OSVGPU_STORAGE_FORMAT_R8_UNORM_TARGET: return (osvgpu_typed_color_target){0xf3u, 1, 0};
    case OSVGPU_STORAGE_FORMAT_R8_UINT_TARGET: return (osvgpu_typed_color_target){0xf6u, 1, 1};
    case OSVGPU_STORAGE_FORMAT_R8_SINT_TARGET: return (osvgpu_typed_color_target){0xf5u, 1, 1};
    case OSVGPU_STORAGE_FORMAT_RG8_UNORM_TARGET: return (osvgpu_typed_color_target){0xeau, 2, 0};
    case OSVGPU_STORAGE_FORMAT_RG8_UINT_TARGET: return (osvgpu_typed_color_target){0xedu, 2, 1};
    case OSVGPU_STORAGE_FORMAT_RG8_SINT_TARGET: return (osvgpu_typed_color_target){0xecu, 2, 1};
    case OSVGPU_STORAGE_FORMAT_RGBA8_UINT_TARGET: return (osvgpu_typed_color_target){0xd9u, 4, 1};
    case OSVGPU_STORAGE_FORMAT_RGBA8_SINT_TARGET: return (osvgpu_typed_color_target){0xd8u, 4, 1};
    default: return (osvgpu_typed_color_target){0, 0, 0};
    }
}

static inline osvgpu_typed_color_target osvgpu_color_target_typed(uint32_t format)
{
    const osvgpu_typed_color_target typed16 = osvgpu_color_target_16bit(format);
    if (typed16.method) return typed16;
    const osvgpu_typed_color_target typed32 = osvgpu_color_target_32bit(format);
    return typed32.method ? typed32 : osvgpu_color_target_packed(format);
}

static inline uint32_t osvgpu_color_target_format(uint32_t format)
{
    /* NVIDIA clc597.h SET_COLOR_TARGET_FORMAT_V. */
    switch (format) {
    case OSVGPU_DXGI_FORMAT_R32_FLOAT: return 0xe5u;
    case OSVGPU_DXGI_FORMAT_R16_FLOAT: return 0xf2u;
    case OSVGPU_DXGI_FORMAT_RGB10A2_UNORM: return 0xd1u; /* A2B10G10R10 */
    case OSVGPU_DXGI_FORMAT_RG32_FLOAT: return 0xcbu; /* RF32_GF32 */
    case OSVGPU_DXGI_FORMAT_RGBA16_FLOAT: return 0xcau; /* RF16_GF16_BF16_AF16 */
    case OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM: return 0xd5u;
    case OSVGPU_DXGI_FORMAT_RGBA8_SRGB: return 0xd6u;
    case OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM: return 0xcfu;
    case OSVGPU_DXGI_FORMAT_BGRA8_SRGB: return 0xd0u;
    case OSVGPU_ESCAPE_FORMAT_R8_UNORM: return 0xf3u; /* R8 */
    case OSVGPU_ESCAPE_FORMAT_A8_UNORM: return 0xf7u; /* A8 */
    default: return 0;
    }
}

/* Video encoder channel. The miniport owns the NVENC0 channel and GPU-mapped
 * system-memory buffers; user mode fills them and submits method segments.
 * Every request starts with osvgpu_escape_nvenc; WRITE and SUBMIT carry
 * `count` bytes or dwords of data after it, READ returns `count` bytes. */
#define OSVGPU_ESCAPE_NVENC_INFO 5u    /* out: value = encoder class, count = setup stage, offset = buffer slots */
#define OSVGPU_ESCAPE_NVENC_ALLOC 6u   /* in: count = bytes; out: buffer, offset = GPU VA */
#define OSVGPU_ESCAPE_NVENC_WRITE 7u   /* in: buffer, offset, count bytes, data */
#define OSVGPU_ESCAPE_NVENC_READ 8u    /* in: buffer, offset, count bytes; out: data */
#define OSVGPU_ESCAPE_NVENC_SUBMIT 9u  /* in: count dwords, data; out: value = GPGET after submit */
#define OSVGPU_ESCAPE_NVENC_RESET 10u  /* release every buffer */
#define OSVGPU_ESCAPE_BIND_COMPUTE_PROCESS 11u
/* Test-only (miniport switch OSVGPU_INTERNAL_VA_REMAP_PROBE, off by default).
 * On the live copy channel: reserve GPU VA at gpu_va, map page A inside it,
 * read it with a GPU copy, unmap, map page B at the same address and read it,
 * then A again, then release everything. */
#define OSVGPU_ESCAPE_VA_REMAP_PROBE 12u
#define OSVGPU_ESCAPE_CAPTURE_SETUP_PROBE 13u
/* Miniport built with OSVGPU_INTERNAL_GPUMMU (card #264): give the process
 * of the escape's context (else of its device) a FERMI_TWOD_A object on its
 * virtual channel, made first if need be, so that the commands of its virtual
 * contexts may copy with that class on subchannel 3. osvgpu_escape_packet with
 * a zero status and payload; out: status, and payload[0] = the class once it
 * is bound. A refusal leaves the channel and its contexts as they were. */
#define OSVGPU_ESCAPE_BIND_PROCESS_COPY 14u
#define OSVGPU_CAPTURE_PROBE_ABI 1u
#define OSVGPU_CAPTURE_PROBE_RPC_COUNT 12u
#define OSVGPU_CAPTURE_PROBE_INSTANCE_CHARS 200u

typedef struct osvgpu_escape_capture_setup {
    uint32_t magic, version, operation, abi;
    uint64_t expected_start, expected_pid;
    uint16_t instance[OSVGPU_CAPTURE_PROBE_INSTANCE_CHARS];
    uint32_t completed, final_status, setup_status, setup_stage;
    uint32_t transport_poisoned, rpc_count;
    struct {
        uint32_t function, sequence, failure_step, sampled;
        uint32_t header[8];
    } rpc[OSVGPU_CAPTURE_PROBE_RPC_COUNT];
} osvgpu_escape_capture_setup;

#define OSVGPU_VA_PROBE_MEMORY    0x001u /* both pages registered */
#define OSVGPU_VA_PROBE_RESERVED  0x002u /* reservation placed at gpu_va */
#define OSVGPU_VA_PROBE_MAP_A     0x004u
#define OSVGPU_VA_PROBE_READ_A    0x008u
#define OSVGPU_VA_PROBE_UNMAP_A   0x010u
#define OSVGPU_VA_PROBE_MAP_B     0x020u /* same address */
#define OSVGPU_VA_PROBE_READ_B    0x040u
#define OSVGPU_VA_PROBE_UNMAP_B   0x080u
#define OSVGPU_VA_PROBE_READ_A2   0x100u /* A mapped there again and read */
#define OSVGPU_VA_PROBE_RELEASED  0x200u /* unmapped and every object freed */
#define OSVGPU_VA_PROBE_ALL       0x3ffu
#define OSVGPU_VA_PROBE_MAP_OFFSET 0x3000u /* map address inside the reservation */

typedef struct osvgpu_escape_va_remap {
    uint32_t magic;
    uint32_t version;
    uint32_t operation;
    uint32_t status;        /* out: NTSTATUS of the first failing step */
    uint64_t gpu_va;        /* in: 64 KiB aligned address to reserve */
    uint64_t reserved_va;   /* out: where the host placed the reservation */
    uint64_t mapped_va;     /* out: address the host reported for the last map */
    uint32_t stages;        /* out: OSVGPU_VA_PROBE_* bits completed */
    uint32_t host_result;   /* out: result word of a refused host RPC */
    uint32_t read_word[3];  /* out: dword 1 read through the address: A, B, A */
    uint32_t refused_function; /* out: RPC function of that refusal */
} osvgpu_escape_va_remap;

#define OSVGPU_ESCAPE_NVENC_BUFFERS 32u
#define OSVGPU_ESCAPE_NVENC_MAX_BUFFER_BYTES (16u * 1024u * 1024u)
#define OSVGPU_ESCAPE_NVENC_MAX_IO_BYTES (4u * 1024u * 1024u)
#define OSVGPU_ESCAPE_NVENC_MAX_SUBMIT_DWORDS 1000u

typedef struct osvgpu_escape_nvenc {
    uint32_t magic;
    uint32_t version;
    uint32_t operation;
    uint32_t status;
    uint32_t buffer;
    uint32_t count;
    uint64_t offset;
    uint32_t value;
    uint32_t reserved;
} osvgpu_escape_nvenc;

typedef struct osvgpu_escape_packet {
    uint32_t magic;
    uint32_t version;
    uint32_t operation;
    uint32_t status;
    uint32_t payload[4];
} osvgpu_escape_packet;

/* Bounded private request for clearing a tracked, system-memory render
 * allocation through the Ada graphics channel. rgba contains float bit
 * patterns, matching the D3D10 ClearRenderTargetView argument. */
typedef struct osvgpu_escape_graphics_clear {
    uint32_t magic;
    uint32_t version;
    uint32_t operation;
    uint32_t status;
    uint64_t target_gpu_va;
    uint32_t width;
    uint32_t height;
    uint32_t pitch;
    uint32_t format;
    float rgba[4];
} osvgpu_escape_graphics_clear;

typedef struct osvgpu_escape_page_packet {
    uint32_t magic;
    uint32_t version;
    uint32_t operation;
    uint32_t status;
    uint8_t payload[OSVGPU_ESCAPE_PAGE_BYTES];
} osvgpu_escape_page_packet;

#if defined(__cplusplus)
static_assert(sizeof(osvgpu_escape_packet) == 32, "escape packet ABI");
static_assert(sizeof(osvgpu_escape_nvenc) == 40, "nvenc escape ABI");
static_assert(sizeof(osvgpu_escape_va_remap) == 64, "VA probe escape ABI");
static_assert(sizeof(osvgpu_escape_page_packet) == 4112, "page escape packet ABI");
#else
_Static_assert(sizeof(osvgpu_escape_packet) == 32, "escape packet ABI");
_Static_assert(sizeof(osvgpu_escape_nvenc) == 40, "nvenc escape ABI");
_Static_assert(sizeof(osvgpu_escape_va_remap) == 64, "VA probe escape ABI");
_Static_assert(sizeof(osvgpu_escape_graphics_clear) == 56,
               "graphics clear escape ABI");
_Static_assert(sizeof(osvgpu_escape_page_packet) == 4112, "page escape packet ABI");
#endif

#endif
