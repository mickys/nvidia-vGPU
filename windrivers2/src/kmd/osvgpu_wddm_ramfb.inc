/* SPDX-License-Identifier: MIT */
#ifndef OSVGPU_WDDM_RAMFB_INC
#define OSVGPU_WDDM_RAMFB_INC

/* QEMU's ramfb, set from the guest through fw_cfg (QEMU docs/specs/fw_cfg and
 * hw/display/ramfb.c).
 *
 * ramfb shows whatever guest memory the last description written to the file
 * etc/ramfb names, at any size. The firmware sets its modes that way, but
 * OVMF's ramfb driver offers only 640x480, 800x600 and 1024x768, and the vGPU
 * has no EDID region for QEMU's xres and yres. So a larger framebuffer has to
 * be asked for from here.
 *
 * Nothing serialises these accesses with another driver. Windows has no driver
 * for fw_cfg's ACPI device unless virtio-win's fwcfg.sys is added, which must
 * not be done to a guest that runs this path: it shares the selector and the DMA
 * address register (notes/ramfb-display-20261130.md, card #121). */
/* The x86 I/O ports. The WDK's port functions need compiler intrinsics that
 * this toolchain does not provide. */
#ifndef OSVGPU_FWCFG_IN8
static __forceinline UCHAR osvgpu_fwcfg_in8(USHORT port)
{
    UCHAR value;
    __asm__ volatile("inb %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}
static __forceinline VOID osvgpu_fwcfg_out16(USHORT port, USHORT value)
{
    __asm__ volatile("outw %0, %1" : : "a"(value), "Nd"(port) : "memory");
}
static __forceinline VOID osvgpu_fwcfg_out32(USHORT port, ULONG value)
{
    __asm__ volatile("outl %0, %1" : : "a"(value), "Nd"(port) : "memory");
}
#define OSVGPU_FWCFG_IN8(port) osvgpu_fwcfg_in8((USHORT)(port))
#define OSVGPU_FWCFG_OUT16(port, value) \
    osvgpu_fwcfg_out16((USHORT)(port), (value))
#define OSVGPU_FWCFG_OUT32(port, value) \
    osvgpu_fwcfg_out32((USHORT)(port), (value))
#endif

#define OSVGPU_FWCFG_PORT_SELECT 0x510u
#define OSVGPU_FWCFG_PORT_DATA   0x511u
#define OSVGPU_FWCFG_PORT_DMA    0x514u /* high word; the low word follows */
#define OSVGPU_FWCFG_ITEM_SIGNATURE 0x0000u
#define OSVGPU_FWCFG_ITEM_FEATURES  0x0001u
#define OSVGPU_FWCFG_ITEM_FILE_DIR  0x0019u
#define OSVGPU_FWCFG_FEATURE_DMA 2u
#define OSVGPU_FWCFG_DMA_ERROR  0x01u
#define OSVGPU_FWCFG_DMA_SELECT 0x08u
#define OSVGPU_FWCFG_DMA_WRITE  0x10u
#define OSVGPU_FWCFG_MAX_FILES 1024u
#define OSVGPU_RAMFB_FOURCC_XRGB8888 0x34325258u /* DRM "XR24" */

/* Every field is big endian. */
#pragma pack(push, 1)
typedef struct osvgpu_fwcfg_dma {
    ULONG control, length;
    ULONGLONG address;
} osvgpu_fwcfg_dma;
typedef struct osvgpu_ramfb_config {
    ULONGLONG address;
    ULONG fourcc, flags, width, height, stride;
} osvgpu_ramfb_config;
#pragma pack(pop)
C_ASSERT(sizeof(osvgpu_fwcfg_dma) == 16);
C_ASSERT(sizeof(osvgpu_ramfb_config) == 28);

/* Where the description sits in the scratch page, after the DMA header. */
#define OSVGPU_RAMFB_CONFIG_OFFSET 64u

static VOID osvgpu_fwcfg_read(UCHAR *bytes, ULONG count)
{
    ULONG i;
    for (i = 0; i < count; ++i)
        bytes[i] = OSVGPU_FWCFG_IN8(OSVGPU_FWCFG_PORT_DATA);
}

static ULONG osvgpu_fwcfg_be32(const UCHAR *bytes)
{
    return ((ULONG)bytes[0] << 24) | ((ULONG)bytes[1] << 16) |
        ((ULONG)bytes[2] << 8) | bytes[3];
}

/* The item number of etc/ramfb, or 0: not QEMU's fw_cfg, no DMA (the only way
 * to write), or no ramfb. */
static USHORT osvgpu_ramfb_find(void)
{
    static const char name[] = "etc/ramfb";
    UCHAR bytes[64];
    ULONG files, i, c;

    OSVGPU_FWCFG_OUT16(OSVGPU_FWCFG_PORT_SELECT, OSVGPU_FWCFG_ITEM_SIGNATURE);
    osvgpu_fwcfg_read(bytes, 4);
    if (bytes[0] != 'Q' || bytes[1] != 'E' || bytes[2] != 'M' ||
        bytes[3] != 'U')
        return 0;
    OSVGPU_FWCFG_OUT16(OSVGPU_FWCFG_PORT_SELECT, OSVGPU_FWCFG_ITEM_FEATURES);
    osvgpu_fwcfg_read(bytes, 4); /* little endian, unlike the directory */
    if (!(bytes[0] & OSVGPU_FWCFG_FEATURE_DMA))
        return 0;
    OSVGPU_FWCFG_OUT16(OSVGPU_FWCFG_PORT_SELECT, OSVGPU_FWCFG_ITEM_FILE_DIR);
    osvgpu_fwcfg_read(bytes, 4);
    files = osvgpu_fwcfg_be32(bytes);
    if (files > OSVGPU_FWCFG_MAX_FILES)
        return 0;
    for (i = 0; i < files; ++i) {
        /* size, item, reserved, 56 bytes of name */
        osvgpu_fwcfg_read(bytes, sizeof(bytes));
        for (c = 0; c < sizeof(name) && bytes[8 + c] == (UCHAR)name[c]; ++c)
            ;
        if (c == sizeof(name))
            return osvgpu_fwcfg_be32(bytes) == sizeof(osvgpu_ramfb_config) ?
                (USHORT)((bytes[4] << 8) | bytes[5]) : 0;
    }
    return 0;
}

/* Tells ramfb to show the framebuffer `info` describes. `scratch` is one
 * nonpaged, physically contiguous page at `scratch_physical`. TRUE when fw_cfg
 * took the write; QEMU does not report whether it could show the result. */
static BOOLEAN osvgpu_ramfb_write(USHORT item, PVOID scratch,
    ULONGLONG scratch_physical, const DXGK_DISPLAY_INFORMATION *info)
{
    osvgpu_fwcfg_dma *dma = scratch;
    osvgpu_ramfb_config *config = (osvgpu_ramfb_config *)
        ((PUCHAR)scratch + OSVGPU_RAMFB_CONFIG_OFFSET);
    ULONG attempt;

    config->address = RtlUlonglongByteSwap(
        (ULONGLONG)info->PhysicAddress.QuadPart);
    config->fourcc = RtlUlongByteSwap(OSVGPU_RAMFB_FOURCC_XRGB8888);
    config->flags = 0;
    config->width = RtlUlongByteSwap(info->Width);
    config->height = RtlUlongByteSwap(info->Height);
    config->stride = RtlUlongByteSwap(info->Pitch);
    dma->length = RtlUlongByteSwap(sizeof(*config));
    dma->address = RtlUlonglongByteSwap(
        scratch_physical + OSVGPU_RAMFB_CONFIG_OFFSET);
    dma->control = RtlUlongByteSwap(((ULONG)item << 16) |
        OSVGPU_FWCFG_DMA_SELECT | OSVGPU_FWCFG_DMA_WRITE);
    KeMemoryBarrier();
    /* Writing the low half starts the transfer. */
    OSVGPU_FWCFG_OUT32(OSVGPU_FWCFG_PORT_DMA,
        RtlUlongByteSwap((ULONG)(scratch_physical >> 32)));
    OSVGPU_FWCFG_OUT32(OSVGPU_FWCFG_PORT_DMA + 4u,
        RtlUlongByteSwap((ULONG)scratch_physical));
    for (attempt = 0; attempt < 1000u; ++attempt) {
        const ULONG control = RtlUlongByteSwap(
            *(volatile const ULONG *)&dma->control);
        if (control & OSVGPU_FWCFG_DMA_ERROR)
            return FALSE;
        if (control == 0)
            return TRUE;
        KeStallExecutionProcessor(10);
    }
    return FALSE;
}

#endif
