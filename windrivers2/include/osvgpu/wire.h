/* Open-source guest wire for the NVIDIA vGPU RPC the host plugin already serves.
 * Layouts follow the 535.309.01 open headers and the checked legacy PV notes.
 * This file does not copy those headers. Nothing here touches a device.
 */
#ifndef OSVGPU_WIRE_H
#define OSVGPU_WIRE_H

#include <stddef.h>
#include <stdint.h>

#define OSVGPU_OK 0
#define OSVGPU_ERR_RANGE 1
#define OSVGPU_ERR_FORMAT 2
#define OSVGPU_ERR_ARGUMENT 3

#define OSVGPU_PCI_VENDOR_NVIDIA 0x10deu
#define OSVGPU_PCI_DEVICE_W11_04 0x26b1u
#define OSVGPU_PCI_SUBSYS_W11_04 0x170eu

#define OSVGPU_BAR0_BYTES 0x01000000u
#define OSVGPU_BAR0_RPC 0x0008f000u
#define OSVGPU_RPC_SEND_LO 0x00u
#define OSVGPU_RPC_SEND_HI 0x04u
#define OSVGPU_RPC_SEND_PUT 0x08u
#define OSVGPU_RPC_SEND_GET 0x0cu
#define OSVGPU_RPC_RECV_LO 0x10u
#define OSVGPU_RPC_RECV_HI 0x14u
#define OSVGPU_RPC_RECV_PUT 0x18u
#define OSVGPU_RPC_RECV_GET 0x1cu
#define OSVGPU_RPC_DOORBELL 0x50u

#define OSVGPU_RING_BYTES 4096u
#define OSVGPU_RING_ENTRY_BYTES 8u

#define OSVGPU_DESC_VALID 0x8u
#define OSVGPU_DESC_BASIC 0xbu
#define OSVGPU_DESC_IN_PAGE 0x800u
#define OSVGPU_DESC_REJECT_SIZE 0x30u

#define OSVGPU_RPC_HEADER_BYTES 32u
#define OSVGPU_RPC_VERSION_V03_00 0x03000000u
#define OSVGPU_RPC_SIGNATURE 0x43505256u
#define OSVGPU_RPC_RESULT_PENDING 0xffffffffu
#define OSVGPU_RPC_RESULT_MISMATCH 0x0000006au

#define OSVGPU_VGX_MAJOR_535 0x23u
#define OSVGPU_VGX_MINOR_535 0x05u
#define OSVGPU_GUEST_INFO_FIELD 256u
#define OSVGPU_GUEST_INFO_BYTES (24u + 3u * OSVGPU_GUEST_INFO_FIELD)
#define OSVGPU_GUEST_INFO_MESSAGE (OSVGPU_RPC_HEADER_BYTES + OSVGPU_GUEST_INFO_BYTES)

/* Function 2. The 535 plugin handler accepts one length: the version-3
 * header size plus 0x6c. Payload dword 0 is the client, dword 1 is the
 * process id, and the name starts at byte 8 for the remaining 100 bytes.
 * Encoding this does not post it. */
#define OSVGPU_PROC_NAME_BYTES 100u
#define OSVGPU_ALLOC_ROOT_PAYLOAD (8u + OSVGPU_PROC_NAME_BYTES)
#define OSVGPU_ALLOC_ROOT_MESSAGE (OSVGPU_RPC_HEADER_BYTES + OSVGPU_ALLOC_ROOT_PAYLOAD)

/* Function 32. _nv005008vgpu continues only when the message length is
 * the version-3 header plus 0x40. Payload+0 is the client, payload+4 is
 * the new device handle, and payload+8 must be class 0x80. Payload+0x18
 * is an optional existing client; zero skips that lookup. Payload+0x1c,
 * +0x20, +0x24, the qword at +0x28, and the dword at +0x30 are what the
 * handler copies into hTargetClient, hTargetDevice, flags, vaSpaceSize,
 * and vaMode. The plugin then forces flag bit 13 and clears bit 14.
 * Bytes +0x0c, +0x10, +0x14, and +0x34 through +0x3f are not read. */
#define OSVGPU_NV01_DEVICE_0 0x80u
#define OSVGPU_SHARE_DEVICE_PAYLOAD 0x40u
#define OSVGPU_SHARE_DEVICE_MESSAGE (OSVGPU_RPC_HEADER_BYTES + OSVGPU_SHARE_DEVICE_PAYLOAD)

/* Function 19. The handler at file 0xa30e0 continues only when the
 * message length is the version-3 header plus 0x28. Payload+0 is the
 * subdevice id and has to be 0..7. Payload+8 is the client. Payload+0xc
 * is the device handle from function 32; when it differs from the client
 * the handler looks it up in that client's list. Payload+0x10 is the new
 * subdevice handle. Payload+0x14 must be class 0x2080. Payload+4 and
 * bytes +0x18 through +0x27 are not read. */
#define OSVGPU_NV20_SUBDEVICE_0 0x2080u
#define OSVGPU_SUBDEVICE_PAYLOAD 0x28u
#define OSVGPU_SUBDEVICE_MESSAGE (OSVGPU_RPC_HEADER_BYTES + OSVGPU_SUBDEVICE_PAYLOAD)

/* Function 51. The live 535.309.01 plugin has HAL slot +0x3b0 set to the
 * handler at file 0xf7c70. That handler continues only when the message
 * length is the version-3 header plus 0xf60. It writes the static-info
 * body from plugin context and returns 0. The payload is not an input. */
#define OSVGPU_STATIC_INFO_PAYLOAD 0xf60u
#define OSVGPU_STATIC_INFO_MESSAGE (OSVGPU_RPC_HEADER_BYTES + OSVGPU_STATIC_INFO_PAYLOAD)

/* Function 80, VGX 0x23.05. Read the two framebuffer profile qwords
 * from the consolidated static-info blob. The reply starts after the
 * request's offset and byte count. */
#define OSVGPU_FB_PROFILE_OFFSET 0x1458u
#define OSVGPU_FB_PROFILE_BYTES 0x10u
#define OSVGPU_FB_PROFILE_MESSAGE (OSVGPU_RPC_HEADER_BYTES + 8u + OSVGPU_FB_PROFILE_BYTES)
/* Function 80 or 156, any window of the consolidated (GR) static-info blob
 * (card #601): {u32 offset, u32 bytes, data[bytes]}. The host refuses bytes == 0 and a
 * window past the blob's end; the window must fit one message page. */
#define OSVGPU_STATIC_WINDOW_MAX_BYTES 0xf00u
#define OSVGPU_STATIC_WINDOW_MESSAGE(bytes) (OSVGPU_RPC_HEADER_BYTES + 8u + (bytes))

/* Function 4. The live handler at file 0xe3590 accepts only length 0x58.
 * The first page number is the qword at message offset 0x58, past that
 * length and inside the 0x1000-byte copy the dispatcher makes for
 * function code 4. pteDesc.idr is the low 2 bits of payload+0x30.
 * pteDesc.length is the uint16 at payload+0x32. With idr 0 the page
 * helper reads pteDesc+8. One 4 KiB page is pageCount 1 and length
 * 0x1000. The node class is NV01_MEMORY_SYSTEM (0x3e). */
#define OSVGPU_NV01_MEMORY_SYSTEM 0x3eu
#define OSVGPU_PAGE_BYTES 0x1000u
#define OSVGPU_ALLOC_MEMORY_PAYLOAD 0x38u
#define OSVGPU_ALLOC_MEMORY_MESSAGE (OSVGPU_RPC_HEADER_BYTES + OSVGPU_ALLOC_MEMORY_PAYLOAD)
#define OSVGPU_ALLOC_MEMORY_WIRE (OSVGPU_ALLOC_MEMORY_MESSAGE + 8u)
#define OSVGPU_ALLOC_INLINE_PAGES ((OSVGPU_PAGE_BYTES - OSVGPU_ALLOC_MEMORY_MESSAGE) / 8u)
/* Uncompressed PTE kinds for Turing and later depth surfaces. */
#define OSVGPU_PTE_KIND_Z16 0x01u
#define OSVGPU_PTE_KIND_S8Z24 0x03u
#define OSVGPU_PTE_KIND_ZF32_X24S8 0x04u
#define OSVGPU_PTE_KIND_Z24S8 0x05u
#define OSVGPU_PTE_KIND_GENERIC_MEMORY 0x06u
#define OSVGPU_PFN_TABLE_ENTRIES (OSVGPU_PAGE_BYTES / 8u)
#define OSVGPU_RESOURCE_MAX_PAGES 4096u
#define OSVGPU_RESOURCE_MAX_BYTES (OSVGPU_RESOURCE_MAX_PAGES * OSVGPU_PAGE_BYTES)
/* Transport envelope for the opt-in three-layer 1024² RG32F resource.
 * Ordinary resource admission retains the 16 MiB limit above. */
#define OSVGPU_RG32_ARRAY_MAX_PAGES 6144u
#define OSVGPU_RG32_ARRAY_MAX_BYTES (OSVGPU_RG32_ARRAY_MAX_PAGES * OSVGPU_PAGE_BYTES)
#ifndef OSVGPU_INTERNAL_LARGE_IMAGE_BACKING
#define OSVGPU_INTERNAL_LARGE_IMAGE_BACKING 0
#endif
#ifndef OSVGPU_INTERNAL_FULL_CUBE_BACKING
#define OSVGPU_INTERNAL_FULL_CUBE_BACKING 0
#endif
#define OSVGPU_FULL_CUBE_MAX_BYTES (384u * 1024u * 1024u)
#define OSVGPU_FULL_CUBE_MAX_PAGES (OSVGPU_FULL_CUBE_MAX_BYTES / OSVGPU_PAGE_BYTES)
#define OSVGPU_LARGE_IMAGE_MAX_BYTES (64u * 1024u * 1024u)
#define OSVGPU_LARGE_IMAGE_MAX_PAGES (OSVGPU_LARGE_IMAGE_MAX_BYTES / OSVGPU_PAGE_BYTES)
/* Linear RGBA8 colour targets above 1024 need the large backing. */
#ifndef OSVGPU_INTERNAL_LARGE_RENDER_TARGET
#define OSVGPU_INTERNAL_LARGE_RENDER_TARGET 0
#endif
#define OSVGPU_LARGE_RENDER_TARGET_ENABLED \
    (OSVGPU_INTERNAL_LARGE_RENDER_TARGET && OSVGPU_INTERNAL_LARGE_IMAGE_BACKING)
#define OSVGPU_LARGE_RENDER_MAX_DIMENSION 4096u
#ifndef OSVGPU_INTERNAL_GPUMMU
#define OSVGPU_INTERNAL_GPUMMU 0
#endif
/* NVIDIA's CUDA allocations (GPU-MMU builds only): up to 64 MiB. Card #602
 * sized it for the library's default 32 MiB push buffer; card #607 found the
 * library asks 58 MiB (0x3a00000, device kind) after its 10th submit. 64 MiB
 * goes to the host as one indirect ALLOC_MEMORY message with 32 PFN table
 * pages, the size the large-image build already sends. Overridable only for
 * the host test's revert control. */
#ifndef OSVGPU_NVUMD_ALLOC_MAX_PAGES
#define OSVGPU_NVUMD_ALLOC_MAX_PAGES 16384u
#endif
#define OSVGPU_TRANSPORT_MAX_PAGES (OSVGPU_INTERNAL_FULL_CUBE_BACKING ? OSVGPU_FULL_CUBE_MAX_PAGES : \
    OSVGPU_INTERNAL_LARGE_IMAGE_BACKING ? OSVGPU_LARGE_IMAGE_MAX_PAGES : \
    OSVGPU_INTERNAL_GPUMMU ? OSVGPU_NVUMD_ALLOC_MAX_PAGES : OSVGPU_RG32_ARRAY_MAX_PAGES)
#ifndef OSVGPU_INTERNAL_NVUMD_BIG_ALLOC
#define OSVGPU_INTERNAL_NVUMD_BIG_ALLOC 0
#endif
#define OSVGPU_NVUMD_MAX_TOTAL_PAGES (OSVGPU_INTERNAL_NVUMD_BIG_ALLOC ? 262144u : OSVGPU_NVUMD_ALLOC_MAX_PAGES)
#define OSVGPU_TRANSPORT_MAX_BYTES (OSVGPU_TRANSPORT_MAX_PAGES * OSVGPU_PAGE_BYTES)
#define OSVGPU_RESOURCE_PFN_TABLES (OSVGPU_TRANSPORT_MAX_PAGES / OSVGPU_PFN_TABLE_ENTRIES)


/* Function 5. The live handler at file 0xe3e50 accepts only length 0x58.
 * Client is payload+4. The context handle is payload+8. With the plugin
 * index dword at 0, handles in [0xff0000, 0xffffff] return 0xff100007.
 * Class is payload+0xc and is NV01_CONTEXT_DMA (2). hMemory is
 * payload+0x18. Offset is the qword at +0x20. Limit is the qword at
 * +0x28; the handler stores limit+1, so a 4 KiB page sends 0xfff. */
#define OSVGPU_NV01_CONTEXT_DMA 2u
#define OSVGPU_CTX_DMA_LIMIT 0xfffu
/* Bit 29 is HASH_TABLE_DISABLE. Zero in that bit is HASH_TABLE_ENABLE,
 * which ctxdmaConstruct rejects as NV_ERR_INVALID_FLAGS (0x29).
 * Bit 20 is TYPE_NOTIFIER. The live handler clears it when the
 * function-4 memory node has 1 at +0x18. */
#define OSVGPU_CTX_DMA_FLAGS 0x20100000u
#define OSVGPU_CTX_DMA_PAYLOAD 0x38u
#define OSVGPU_CTX_DMA_MESSAGE (OSVGPU_RPC_HEADER_BYTES + OSVGPU_CTX_DMA_PAYLOAD)

/* Function 9 ALLOC_OBJECT, class FERMI_VASPACE_A. The live gate at
 * file 0xc46e3 rejects a message shorter than the header plus 0x50,
 * so this message is 0x70. param_len is 0x20. The deserializer at
 * 0x777d0 reads index, flags, the vaSize qword, bigPageSize at
 * params+0x10, and the vaBase qword at params+0x18. Index 0 asks
 * for a new VA space. Flags 0 leaves the page tables with the host. */
#define OSVGPU_FERMI_VASPACE_A 0x90f1u
#define OSVGPU_VAS_H_OBJECT 0xc1d60001u
#define OSVGPU_VAS_PARAM_LEN 0x20u
/* The base of the GPU-MMU mapping layer's spaces: VidMm's first mapping is at
 * 64 KiB, and in a space with the host's default base nothing maps below 1 MiB
 * (card #182). The only nonzero base the encoder takes. */
#define OSVGPU_VAS_BASE_64K 0x10000u
/* An NV01_MEMORY_VIRTUAL object over a whole address space. The parameters are
 * NV_MEMORY_VIRTUAL_ALLOCATION_PARAMS {offset, limit, hVASpace}, padded to 8. */
#define OSVGPU_NV01_MEMORY_VIRTUAL 0x70u
#define OSVGPU_MEMORY_VIRTUAL_PARAM_LEN 0x18u
#define OSVGPU_ALLOC_OBJECT_PAYLOAD 0x50u
#define OSVGPU_ALLOC_OBJECT_MESSAGE (OSVGPU_RPC_HEADER_BYTES + OSVGPU_ALLOC_OBJECT_PAYLOAD)

/* Function 52 ALLOC_VIRTMEM. The live handler at file 0xe6f90 accepts
 * only length 0x80 and then allocates class 0x50a0. Byte payload+0x16
 * bit 3 is NVOS32_ALLOC_FLAGS_VIRTUAL (0x80000). Clear, the handler
 * returns 0x1f and does not call RM. MAP_NOT_REQUIRED (0x8000) matches
 * the Linux guest: the object is a VA reservation, and function 14
 * maps into it. Attr bits 24:23 equal 1 select a 4 KiB page. hVASpace
 * is payload+8 and must be the live FERMI_VASPACE_A. The new handle
 * is payload+0xc. The RM parent is the device. Size is the qword at
 * payload+0x30. The host writes the GPU offset back at payload+0x40. */
#define OSVGPU_NV50_MEMORY_VIRTUAL 0x50a0u
#define OSVGPU_VIRT_H_MEMORY 0xc1d90001u
#define OSVGPU_PUSH_VIRT_H_MEMORY 0xc1d90002u
/* Host-selected VA reservation for the graphics-channel GPFIFO. */
#define OSVGPU_GPFIFO_VIRT_H_MEMORY 0xc1d90019u
/* Virtual page for the COPY0 GPFIFO. Not either graphics mapping. */
#define OSVGPU_CE_VIRT_H_MEMORY 0xc1d90003u
/* GPU memory object allocated for the GR render-target/readback probe. */
#define OSVGPU_GRAPHICS_TARGET_H_MEMORY 0xc1d3001cu
/* Graphics-specific VA for the GR render-target/readback probe. */
#define OSVGPU_GRAPHICS_TARGET_VIRT_H_MEMORY 0xc1d9001au
/* Virtual page for the COPY0 pushbuffer. Not the GPFIFO reservation. */
#define OSVGPU_CE_PUSH_VIRT_H_MEMORY 0xc1d90004u
#define OSVGPU_VIRT_FLAGS 0x00088000u
#define OSVGPU_VIRT_ATTR 0x00800000u
#define OSVGPU_VIRT_SIZE 0x1000u
#define OSVGPU_VIRTMEM_PAYLOAD 0x60u
#define OSVGPU_VIRTMEM_MESSAGE (OSVGPU_RPC_HEADER_BYTES + OSVGPU_VIRTMEM_PAYLOAD)

/* Function 14 MAP_MEMORY_DMA. The live handler at file 0xe8140 accepts
 * only length 0x58. hDma is the 0x50a0 object. hMemory is the first
 * function-4 system page. Offset 0 and length 0x1000 cover that page.
 * Flags 0x8110 are DMA_OFFSET_FIXED, CACHE_SNOOP, and PAGE_SIZE_4KB.
 * dmaOffset is an absolute GPU address inside the function-52 reservation.
 * The handler writes the mapped address back at payload+0x28. */
#define OSVGPU_SYSTEM_H_MEMORY 0xc1d30001u
#define OSVGPU_USERD_H_MEMORY 0xc1d30002u
/* USERD for the COPY0 channel. Not the graphics USERD page. */
#define OSVGPU_CE_USERD_H_MEMORY 0xc1d30005u
#define OSVGPU_CE_USERD_PFN 0x27fe3bu
/* GPFIFO for the COPY0 channel. Not the graphics GPFIFO page. */
#define OSVGPU_CE_GPFIFO_H_MEMORY 0xc1d30006u
#define OSVGPU_CE_GPFIFO_PFN 0x27fe3au
/* Pushbuffer for the COPY0 channel. Not the graphics push page. */
#define OSVGPU_CE_PUSH_H_MEMORY 0xc1d30007u
#define OSVGPU_CE_PUSH_PFN 0x27fe39u
/* Function 4 for a destination page that is not the pushbuffer.
 * The allocator chooses the PFN. 0xc1d30007 stays the push page. */
#define OSVGPU_CE_DST_H_MEMORY 0xc1d30008u
/* Function 4 for a second system page. 0xc1d30008 stays mapped. */
#define OSVGPU_CE_DST2_H_MEMORY 0xc1d30009u
/* Function 4 for a second COPY0 push page. 0xc1d30007 stays the
 * first push page. 0xc1d30009 stays the second system page. */
#define OSVGPU_CE_PUSH2_H_MEMORY 0xc1d3000au
/* Function 4 for a third system page. 0xc1d3000a stays the full
 * second push page. The allocator chooses the PFN. */
#define OSVGPU_CE_PUSH3_H_MEMORY 0xc1d3000bu
/* Function 4 for a fourth system page. 0xc1d3000b stays the full
 * third system page. The allocator chooses the PFN. 0x27fe35 is
 * rejected. */
#define OSVGPU_CE_PUSH4_H_MEMORY 0xc1d3000cu
/* Function 4 for a fifth system page. 0xc1d3000c stays the full
 * fourth system page. The allocator chooses the PFN. 0x27fe34 and
 * 0x27fe35 are rejected. */
#define OSVGPU_CE_PUSH5_H_MEMORY 0xc1d3000du
/* Function 4 for a sixth system page. 0xc1d3000d stays the full
 * fifth system page. The allocator chooses the PFN. 0x27fe33,
 * 0x27fe34, and 0x27fe35 are rejected. */
#define OSVGPU_CE_PUSH6_H_MEMORY 0xc1d3000eu
/* Function 4 for a seventh system page. 0xc1d3000e stays the full
 * sixth system page. The allocator chooses the PFN. 0x27fe32,
 * 0x27fe33, 0x27fe34, and 0x27fe35 are rejected. */
#define OSVGPU_CE_PUSH7_H_MEMORY 0xc1d3000fu
/* Function 4 for an eighth system page. 0xc1d3000f stays the full
 * seventh system page. The allocator chooses the PFN. 0x27fe31,
 * 0x27fe32, 0x27fe33, 0x27fe34, and 0x27fe35 are rejected. */
#define OSVGPU_CE_PUSH8_H_MEMORY 0xc1d30010u
/* Function 4 for a ninth system page. 0xc1d30010 stays the full
 * eighth system page. The allocator chooses the PFN. 0x27fc4d,
 * 0x27fe31, 0x27fe32, 0x27fe33, 0x27fe34, and 0x27fe35 are rejected. */
#define OSVGPU_CE_PUSH9_H_MEMORY 0xc1d30011u
/* Function 4 for a tenth system page. 0xc1d30011 stays the full
 * ninth system page. The allocator chooses the PFN. 0x27fc44,
 * 0x27fc4d, 0x27fe31, 0x27fe32, 0x27fe33, 0x27fe34, and 0x27fe35
 * are rejected. */
#define OSVGPU_CE_PUSH10_H_MEMORY 0xc1d30012u
/* Function 4 for an eleventh system page. 0xc1d30012 stays the full
 * tenth system page. The allocator chooses the PFN. 0x27fc43,
 * 0x27fc44, 0x27fc4d, 0x27fe31, 0x27fe32, 0x27fe33, 0x27fe34, and
 * 0x27fe35 are rejected. */
#define OSVGPU_CE_PUSH11_H_MEMORY 0xc1d30013u
/* Function 4 for a twelfth system page. 0xc1d30013 stays the full
 * eleventh system page. The allocator chooses the PFN. 0x27fc42,
 * 0x27fc43, 0x27fc44, 0x27fc4d, 0x27fe31, 0x27fe32, 0x27fe33,
 * 0x27fe34, and 0x27fe35 are rejected. */
#define OSVGPU_CE_PUSH12_H_MEMORY 0xc1d30014u
/* Function 4 for a thirteenth system page. 0xc1d30014 stays the full
 * twelfth system page. The allocator chooses the PFN. 0x27fc41,
 * 0x27fc42, 0x27fc43, 0x27fc44, 0x27fc4d, 0x27fe31, 0x27fe32,
 * 0x27fe33, 0x27fe34, and 0x27fe35 are rejected. */
#define OSVGPU_CE_PUSH13_H_MEMORY 0xc1d30015u
/* Function 4 for a fourteenth system page. 0xc1d30015 stays the full
 * thirteenth system page. The allocator chooses the PFN. 0x27fc40,
 * 0x27fc41, 0x27fc42, 0x27fc43, 0x27fc44, 0x27fc4d, 0x27fe31,
 * 0x27fe32, 0x27fe33, 0x27fe34, and 0x27fe35 are rejected. */
#define OSVGPU_CE_PUSH14_H_MEMORY 0xc1d30016u
/* Function 4 for a nineteenth system page. 0xc1d3001a stays the full
 * eighteenth system page. The allocator chooses the PFN. 0x27fc3b,
 * 0x27fc3c, 0x27fc3d, 0x27fc3e, 0x27fc3f, 0x27fc40, 0x27fc41,
 * 0x27fc42, 0x27fc43, 0x27fc44, 0x27fc4d, 0x27fe31, 0x27fe32,
 * 0x27fe33, 0x27fe34, and 0x27fe35 are rejected. */
#define OSVGPU_CE_PUSH19_H_MEMORY 0xc1d3001bu
/* Function 4 for an eighteenth system page. 0xc1d30019 stays the full
 * seventeenth system page. The allocator chooses the PFN. 0x27fc3c,
 * 0x27fc3d, 0x27fc3e, 0x27fc3f, 0x27fc40, 0x27fc41, 0x27fc42,
 * 0x27fc43, 0x27fc44, 0x27fc4d, 0x27fe31, 0x27fe32, 0x27fe33,
 * 0x27fe34, and 0x27fe35 are rejected. */
#define OSVGPU_CE_PUSH18_H_MEMORY 0xc1d3001au
/* Function 4 for a seventeenth system page. 0xc1d30018 stays the full
 * sixteenth system page. The allocator chooses the PFN. 0x27fc3d,
 * 0x27fc3e, 0x27fc3f, 0x27fc40, 0x27fc41, 0x27fc42, 0x27fc43,
 * 0x27fc44, 0x27fc4d, 0x27fe31, 0x27fe32, 0x27fe33, 0x27fe34, and
 * 0x27fe35 are rejected. */
#define OSVGPU_CE_PUSH17_H_MEMORY 0xc1d30019u
/* Function 4 for a sixteenth system page. 0xc1d30017 stays the full
 * fifteenth system page. The allocator chooses the PFN. 0x27fc3e,
 * 0x27fc3f, 0x27fc40, 0x27fc41, 0x27fc42, 0x27fc43, 0x27fc44,
 * 0x27fc4d, 0x27fe31, 0x27fe32, 0x27fe33, 0x27fe34, and 0x27fe35
 * are rejected. */
#define OSVGPU_CE_PUSH16_H_MEMORY 0xc1d30018u
/* Function 4 for a fifteenth system page. 0xc1d30016 stays the full
 * fourteenth system page. The allocator chooses the PFN. 0x27fc3f,
 * 0x27fc40, 0x27fc41, 0x27fc42, 0x27fc43, 0x27fc44, 0x27fc4d,
 * 0x27fe31, 0x27fe32, 0x27fe33, 0x27fe34, and 0x27fe35 are rejected. */
#define OSVGPU_CE_PUSH15_H_MEMORY 0xc1d30017u
/* Function 52 object for the fifth system page. The host chooses
 * the GPU offset. 0xc1d90009 stays the fourth system page. */
#define OSVGPU_CE_PUSH5_VIRT_H_MEMORY 0xc1d9000au
/* Function 52 object for the sixth system page. The host chooses
 * the GPU offset. 0xc1d9000a stays the fifth system page. */
#define OSVGPU_CE_PUSH6_VIRT_H_MEMORY 0xc1d9000bu
/* Function 52 object for the seventh system page. The host chooses
 * the GPU offset. 0xc1d9000b stays the sixth system page. */
#define OSVGPU_CE_PUSH7_VIRT_H_MEMORY 0xc1d9000cu
/* Function 52 object for the eighth system page. The host chooses
 * the GPU offset. 0xc1d9000c stays the seventh system page. */
#define OSVGPU_CE_PUSH8_VIRT_H_MEMORY 0xc1d9000du
/* Function 52 object for the ninth system page. The host chooses
 * the GPU offset. 0xc1d9000d stays the eighth system page. */
#define OSVGPU_CE_PUSH9_VIRT_H_MEMORY 0xc1d9000eu
/* Function 52 object for the tenth system page. The host chooses
 * the GPU offset. 0xc1d9000e stays the ninth system page. */
#define OSVGPU_CE_PUSH10_VIRT_H_MEMORY 0xc1d9000fu
/* Function 52 object for the eleventh system page. The host chooses
 * the GPU offset. 0xc1d9000f stays the tenth system page. */
#define OSVGPU_CE_PUSH11_VIRT_H_MEMORY 0xc1d90010u
/* Function 52 object for the twelfth system page. The host chooses
 * the GPU offset. 0xc1d90010 stays the eleventh system page. */
#define OSVGPU_CE_PUSH12_VIRT_H_MEMORY 0xc1d90011u
/* Function 52 object for the thirteenth system page. The host chooses
 * the GPU offset. 0xc1d90011 stays the twelfth system page. */
#define OSVGPU_CE_PUSH13_VIRT_H_MEMORY 0xc1d90012u
/* Function 52 object for the fourteenth system page. The host
 * chooses the GPU offset. 0xc1d90012 stays the thirteenth page. */
#define OSVGPU_CE_PUSH14_VIRT_H_MEMORY 0xc1d90013u
/* Function 52 object for the nineteenth system page. The host
 * chooses the GPU offset. 0xc1d90017 stays the eighteenth page. */
#define OSVGPU_CE_PUSH19_VIRT_H_MEMORY 0xc1d90018u
/* Function 52 object for the eighteenth system page. The host
 * chooses the GPU offset. 0xc1d90016 stays the seventeenth page. */
#define OSVGPU_CE_PUSH18_VIRT_H_MEMORY 0xc1d90017u
/* Function 52 object for the seventeenth system page. The host
 * chooses the GPU offset. 0xc1d90015 stays the sixteenth page. */
#define OSVGPU_CE_PUSH17_VIRT_H_MEMORY 0xc1d90016u
/* Function 52 object for the sixteenth system page. The host
 * chooses the GPU offset. 0xc1d90014 stays the fifteenth page. */
#define OSVGPU_CE_PUSH16_VIRT_H_MEMORY 0xc1d90015u
/* Function 52 object for the fifteenth system page. The host
 * chooses the GPU offset. 0xc1d90013 stays the fourteenth page. */
#define OSVGPU_CE_PUSH15_VIRT_H_MEMORY 0xc1d90014u
/* Function 52 object for that destination page. The host chooses
 * the GPU offset. 0xc1d90004 stays the pushbuffer reservation. */
#define OSVGPU_CE_DST_VIRT_H_MEMORY 0xc1d90005u
/* Function 52 object for the second system page. The host chooses
 * the GPU offset. 0xc1d90005 stays the first destination. */
#define OSVGPU_CE_DST2_VIRT_H_MEMORY 0xc1d90006u
/* Function 52 object for the second COPY0 push page. The host
 * chooses the GPU offset. 0xc1d90006 stays the second system page. */
#define OSVGPU_CE_PUSH2_VIRT_H_MEMORY 0xc1d90007u
/* Function 52 object for the third system page. The host chooses
 * the GPU offset. 0xc1d90007 stays the second push reservation. */
#define OSVGPU_CE_PUSH3_VIRT_H_MEMORY 0xc1d90008u
/* Function 52 object for the fourth system page. The host chooses
 * the GPU offset. 0xc1d90008 stays the third system page. */
#define OSVGPU_CE_PUSH4_VIRT_H_MEMORY 0xc1d90009u
#define OSVGPU_GPFIFO_H_MEMORY 0xc1d30003u
#define OSVGPU_PUSH_H_MEMORY 0xc1d30004u
#define OSVGPU_MAP_DMA_FLAGS 0x8110u
#define OSVGPU_MAP_DMA_LENGTH 0x1000u
#define OSVGPU_MAP_DMA_GPU_OFFSET 0x100000000ull
#define OSVGPU_PUSH_GPU_OFFSET 0x100040000ull
/* Function 52 returned this offset for hMemory 0xc1d90003. */
#define OSVGPU_CE_GPFIFO_GPU_OFFSET 0x100080000ull
/* Function 52 returned this offset for hMemory 0xc1d90004. */
#define OSVGPU_CE_PUSH_GPU_OFFSET 0x1000c0000ull
/* Function 52 returned this offset for hMemory 0xc1d90005. */
#define OSVGPU_CE_DST_GPU_OFFSET 0x100100000ull
/* Function 52 returned this offset for hMemory 0xc1d90006. */
#define OSVGPU_CE_DST2_GPU_OFFSET 0x100140000ull
/* Function 52 returned this offset for hMemory 0xc1d90007. */
#define OSVGPU_CE_PUSH2_GPU_OFFSET 0x100180000ull
/* Function 52 returned this offset for hMemory 0xc1d90008. */
#define OSVGPU_CE_PUSH3_GPU_OFFSET 0x1001c0000ull
/* Function 52 returned this offset for hMemory 0xc1d90009. */
#define OSVGPU_CE_PUSH4_GPU_OFFSET 0x100200000ull
/* Function 52 returned this offset for hMemory 0xc1d9000a. */
#define OSVGPU_CE_PUSH5_GPU_OFFSET 0x100240000ull
/* Function 52 returned this offset for hMemory 0xc1d9000b. */
#define OSVGPU_CE_PUSH6_GPU_OFFSET 0x100380000ull
/* Function 52 returned this offset for hMemory 0xc1d9000c. */
#define OSVGPU_CE_PUSH7_GPU_OFFSET 0x1003c0000ull
/* Host-chosen GPU VA for the eighth system page. */
#define OSVGPU_CE_PUSH8_GPU_OFFSET 0x100400000ull
/* Function 52 returned this offset for hMemory 0xc1d9000e. */
#define OSVGPU_CE_PUSH9_GPU_OFFSET 0x100440000ull
/* Function 52 returned this offset for hMemory 0xc1d9000f. */
#define OSVGPU_CE_PUSH10_GPU_OFFSET 0x100480000ull
/* Function 52 returned this offset for hMemory 0xc1d90010. */
#define OSVGPU_CE_PUSH11_GPU_OFFSET 0x1004c0000ull
/* Function 52 returned this offset for hMemory 0xc1d90011. */
#define OSVGPU_CE_PUSH12_GPU_OFFSET 0x100500000ull
/* Function 52 returned this offset for hMemory 0xc1d90012. */
#define OSVGPU_CE_PUSH13_GPU_OFFSET 0x100540000ull
/* Function 52 returned this offset for hMemory 0xc1d90013. */
#define OSVGPU_CE_PUSH14_GPU_OFFSET 0x100580000ull
/* Function 52 returned this offset for hMemory 0xc1d90014. */
#define OSVGPU_CE_PUSH15_GPU_OFFSET 0x1005c0000ull
/* Function 52 returned this offset for hMemory 0xc1d90018. */
#define OSVGPU_CE_PUSH19_GPU_OFFSET 0x1006c0000ull
/* Function 52 returned this offset for hMemory 0xc1d90017. */
#define OSVGPU_CE_PUSH18_GPU_OFFSET 0x100680000ull
/* Function 52 returned this offset for hMemory 0xc1d90016. */
#define OSVGPU_CE_PUSH17_GPU_OFFSET 0x100640000ull
/* Function 52 returned this offset for hMemory 0xc1d90015. */
#define OSVGPU_CE_PUSH16_GPU_OFFSET 0x100600000ull
/* One host release on the fourth system page. Methods sit at byte 0
 * of PFN 0x27fe34. The release writes 0x53515563 at byte 0x40.
 * GPFIFO slot 34 points at GPU VA 0x100200000. GPPut becomes 35. */
#define OSVGPU_CE_PUSH4_SEMA_B 0x00200040u
#define OSVGPU_CE_PUSH4_SEMA_C 0x53515563u
#define OSVGPU_CE_PUSH4_SEMA_CPU 0x40u
#define OSVGPU_CE_PUSH4_SEMA_GP0 0x00200000u
#define OSVGPU_CE_PUSH4_SEMA_GP1 0x00001401u
#define OSVGPU_CE_PUSH4_SEMA_GPPUT 35u
/* One host release on the fifth system page. Methods sit at byte 0
 * of PFN 0x27fe33. The release writes 0x5351556b at byte 0x40.
 * GPFIFO slot 42 points at GPU VA 0x100240000. GPPut becomes 43. */
#define OSVGPU_CE_PUSH5_SEMA_B 0x00240040u
#define OSVGPU_CE_PUSH5_SEMA_C 0x5351556bu
#define OSVGPU_CE_PUSH5_SEMA_CPU 0x40u
#define OSVGPU_CE_PUSH5_SEMA_GP0 0x00240000u
#define OSVGPU_CE_PUSH5_SEMA_GP1 0x00001401u
#define OSVGPU_CE_PUSH5_SEMA_GPPUT 43u
/* One host release on the sixth system page. Methods sit at byte 0
 * of PFN 0x27fe32. The release writes 0x53515573 at byte 0x40.
 * GPFIFO slot 50 points at GPU VA 0x100380000. GPPut becomes 51. */
#define OSVGPU_CE_PUSH6_SEMA_B 0x00380040u
#define OSVGPU_CE_PUSH6_SEMA_C 0x53515573u
#define OSVGPU_CE_PUSH6_SEMA_CPU 0x40u
#define OSVGPU_CE_PUSH6_SEMA_GP0 0x00380000u
#define OSVGPU_CE_PUSH6_SEMA_GP1 0x00001401u
#define OSVGPU_CE_PUSH6_SEMA_GPPUT 51u
/* Sixteen bytes from GPU VA 0x100100000 to GPU VA 0x100380100.
 * Methods sit at byte 0x60 of PFN 0x27fe32. The release writes
 * 0x53515574 at byte 0xe0. GPFIFO slot 51. GPPut becomes 52. */
#define OSVGPU_CE_PUSH6_DMA_OFF 0x60u
#define OSVGPU_CE_PUSH6_DMA_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH6_DMA_OUT_LO 0x00380100u
#define OSVGPU_CE_PUSH6_DMA_DST_CPU 0x100u
#define OSVGPU_CE_PUSH6_DMA_PITCH 16u
#define OSVGPU_CE_PUSH6_DMA_LENGTH 16u
#define OSVGPU_CE_PUSH6_DMA_SEMA_CPU 0xe0u
#define OSVGPU_CE_PUSH6_DMA_SEMA_B 0x003800e0u
#define OSVGPU_CE_PUSH6_DMA_SEMA_C 0x53515574u
#define OSVGPU_CE_PUSH6_DMA_GP0 0x00380060u
#define OSVGPU_CE_PUSH6_DMA_GP1 0x00004801u
#define OSVGPU_CE_PUSH6_DMA_GPPUT 52u
/* Sixty-four bytes from GPU VA 0x100100000 to GPU VA 0x100380200.
 * Methods sit at byte 0x110 of PFN 0x27fe32. The release writes
 * 0x53515575 at byte 0x180. GPFIFO slot 52. GPPut becomes 53. */
#define OSVGPU_CE_PUSH6_DMA64_OFF 0x110u
#define OSVGPU_CE_PUSH6_DMA64_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH6_DMA64_OUT_LO 0x00380200u
#define OSVGPU_CE_PUSH6_DMA64_DST_CPU 0x200u
#define OSVGPU_CE_PUSH6_DMA64_PITCH 64u
#define OSVGPU_CE_PUSH6_DMA64_LENGTH 64u
#define OSVGPU_CE_PUSH6_DMA64_SEMA_CPU 0x180u
#define OSVGPU_CE_PUSH6_DMA64_SEMA_B 0x00380180u
#define OSVGPU_CE_PUSH6_DMA64_SEMA_C 0x53515575u
#define OSVGPU_CE_PUSH6_DMA64_GP0 0x00380110u
#define OSVGPU_CE_PUSH6_DMA64_GP1 0x00004801u
#define OSVGPU_CE_PUSH6_DMA64_GPPUT 53u
/* 256 bytes from GPU VA 0x100100000 to GPU VA 0x100380300.
 * Methods sit at byte 0x240 of PFN 0x27fe32. The release writes
 * 0x53515576 at byte 0x2c0. GPFIFO slot 53. GPPut becomes 54. */
#define OSVGPU_CE_PUSH6_DMA256_OFF 0x240u
#define OSVGPU_CE_PUSH6_DMA256_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH6_DMA256_OUT_LO 0x00380300u
#define OSVGPU_CE_PUSH6_DMA256_DST_CPU 0x300u
#define OSVGPU_CE_PUSH6_DMA256_PITCH 256u
#define OSVGPU_CE_PUSH6_DMA256_LENGTH 256u
#define OSVGPU_CE_PUSH6_DMA256_SEMA_CPU 0x2c0u
#define OSVGPU_CE_PUSH6_DMA256_SEMA_B 0x003802c0u
#define OSVGPU_CE_PUSH6_DMA256_SEMA_C 0x53515576u
#define OSVGPU_CE_PUSH6_DMA256_GP0 0x00380240u
#define OSVGPU_CE_PUSH6_DMA256_GP1 0x00004801u
#define OSVGPU_CE_PUSH6_DMA256_GPPUT 54u
/* 1024 bytes from GPU VA 0x100100000 to GPU VA 0x100380500.
 * Methods sit at byte 0x400 of PFN 0x27fe32. The release writes
 * 0x53515577 at byte 0x480. GPFIFO slot 54. GPPut becomes 55. */
#define OSVGPU_CE_PUSH6_DMA1024_OFF 0x400u
#define OSVGPU_CE_PUSH6_DMA1024_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH6_DMA1024_OUT_LO 0x00380500u
#define OSVGPU_CE_PUSH6_DMA1024_DST_CPU 0x500u
#define OSVGPU_CE_PUSH6_DMA1024_PITCH 1024u
#define OSVGPU_CE_PUSH6_DMA1024_LENGTH 1024u
#define OSVGPU_CE_PUSH6_DMA1024_SEMA_CPU 0x480u
#define OSVGPU_CE_PUSH6_DMA1024_SEMA_B 0x00380480u
#define OSVGPU_CE_PUSH6_DMA1024_SEMA_C 0x53515577u
#define OSVGPU_CE_PUSH6_DMA1024_GP0 0x00380400u
#define OSVGPU_CE_PUSH6_DMA1024_GP1 0x00004801u
#define OSVGPU_CE_PUSH6_DMA1024_GPPUT 55u
/* 512-byte read of the 1024-byte destination. Methods sit at byte
 * 0x900 of PFN 0x27fe32. The source is GPU VA 0x100380500. The
 * destination is GPU VA 0x100380a00. The release writes 0x53515578
 * at byte 0x980. GPFIFO slot 55. GPPut becomes 56. */
#define OSVGPU_CE_PUSH6_SRC512_OFF 0x900u
#define OSVGPU_CE_PUSH6_SRC512_IN_LO 0x00380500u
#define OSVGPU_CE_PUSH6_SRC512_OUT_LO 0x00380a00u
#define OSVGPU_CE_PUSH6_SRC512_DST_CPU 0xa00u
#define OSVGPU_CE_PUSH6_SRC512_PITCH 512u
#define OSVGPU_CE_PUSH6_SRC512_LENGTH 512u
#define OSVGPU_CE_PUSH6_SRC512_SEMA_CPU 0x980u
#define OSVGPU_CE_PUSH6_SRC512_SEMA_B 0x00380980u
#define OSVGPU_CE_PUSH6_SRC512_SEMA_C 0x53515578u
#define OSVGPU_CE_PUSH6_SRC512_GP0 0x00380900u
#define OSVGPU_CE_PUSH6_SRC512_GP1 0x00004801u
#define OSVGPU_CE_PUSH6_SRC512_GPPUT 56u
/* 256-byte read of the 512-byte destination. Methods sit at byte
 * 0xc00 of PFN 0x27fe32. The source is GPU VA 0x100380a00. The
 * destination is GPU VA 0x100380d00. The release writes 0x53515579
 * at byte 0xc80. GPFIFO slot 56. GPPut becomes 57. */
#define OSVGPU_CE_PUSH6_SRC256_OFF 0xc00u
#define OSVGPU_CE_PUSH6_SRC256_IN_LO 0x00380a00u
#define OSVGPU_CE_PUSH6_SRC256_OUT_LO 0x00380d00u
#define OSVGPU_CE_PUSH6_SRC256_DST_CPU 0xd00u
#define OSVGPU_CE_PUSH6_SRC256_PITCH 256u
#define OSVGPU_CE_PUSH6_SRC256_LENGTH 256u
#define OSVGPU_CE_PUSH6_SRC256_SEMA_CPU 0xc80u
#define OSVGPU_CE_PUSH6_SRC256_SEMA_B 0x00380c80u
#define OSVGPU_CE_PUSH6_SRC256_SEMA_C 0x53515579u
#define OSVGPU_CE_PUSH6_SRC256_GP0 0x00380c00u
#define OSVGPU_CE_PUSH6_SRC256_GP1 0x00004801u
#define OSVGPU_CE_PUSH6_SRC256_GPPUT 57u
/* 256-byte tail. Methods sit at byte 0xe00 of PFN 0x27fe32. The
 * source is GPU VA 0x100380d00. The destination is GPU VA
 * 0x100380f00 and ends at byte 0xfff. The release writes 0x5351557a
 * at byte 0xe80. GPFIFO slot 57. GPPut becomes 58. */
#define OSVGPU_CE_PUSH6_TAIL_OFF 0xe00u
#define OSVGPU_CE_PUSH6_TAIL_IN_LO 0x00380d00u
#define OSVGPU_CE_PUSH6_TAIL_OUT_LO 0x00380f00u
#define OSVGPU_CE_PUSH6_TAIL_DST_CPU 0xf00u
#define OSVGPU_CE_PUSH6_TAIL_PITCH 256u
#define OSVGPU_CE_PUSH6_TAIL_LENGTH 256u
#define OSVGPU_CE_PUSH6_TAIL_SEMA_CPU 0xe80u
#define OSVGPU_CE_PUSH6_TAIL_SEMA_B 0x00380e80u
#define OSVGPU_CE_PUSH6_TAIL_SEMA_C 0x5351557au
#define OSVGPU_CE_PUSH6_TAIL_GP0 0x00380e00u
#define OSVGPU_CE_PUSH6_TAIL_GP1 0x00004801u
#define OSVGPU_CE_PUSH6_TAIL_GPPUT 58u
/* One host release on the seventh system page. Methods sit at byte 0
 * of PFN 0x27fe31. The release writes 0x5351557b at byte 0x40.
 * GPFIFO slot 58 points at GPU VA 0x1003c0000. GPPut becomes 59. */
#define OSVGPU_CE_PUSH7_SEMA_B 0x003c0040u
#define OSVGPU_CE_PUSH7_SEMA_C 0x5351557bu
#define OSVGPU_CE_PUSH7_SEMA_CPU 0x40u
#define OSVGPU_CE_PUSH7_SEMA_GP0 0x003c0000u
#define OSVGPU_CE_PUSH7_SEMA_GP1 0x00001401u
#define OSVGPU_CE_PUSH7_SEMA_GPPUT 59u
/* One host release on the eighth system page. Methods sit at byte 0
 * of PFN 0x27fc4d. The release writes 0x53515583 at byte 0x40.
 * GPFIFO slot 66 points at GPU VA 0x100400000. GPPut becomes 67. */
#define OSVGPU_CE_PUSH8_SEMA_B 0x00400040u
#define OSVGPU_CE_PUSH8_SEMA_C 0x53515583u
#define OSVGPU_CE_PUSH8_SEMA_CPU 0x40u
#define OSVGPU_CE_PUSH8_SEMA_GP0 0x00400000u
#define OSVGPU_CE_PUSH8_SEMA_GP1 0x00001401u
#define OSVGPU_CE_PUSH8_SEMA_GPPUT 67u
/* One host release on the ninth system page. Methods sit at byte 0
 * of PFN 0x27fc44. The release writes 0x5351558b at byte 0x40.
 * GPFIFO slot 74 points at GPU VA 0x100440000. GPPut becomes 75. */
#define OSVGPU_CE_PUSH9_SEMA_B 0x00440040u
#define OSVGPU_CE_PUSH9_SEMA_C 0x5351558bu
#define OSVGPU_CE_PUSH9_SEMA_CPU 0x40u
#define OSVGPU_CE_PUSH9_SEMA_GP0 0x00440000u
#define OSVGPU_CE_PUSH9_SEMA_GP1 0x00001401u
#define OSVGPU_CE_PUSH9_SEMA_GPPUT 75u
/* One host release on the tenth system page. Methods sit at byte 0
 * of PFN 0x27fc43. The release writes 0x53515593 at byte 0x40.
 * GPFIFO slot 82 points at GPU VA 0x100480000. GPPut becomes 83. */
#define OSVGPU_CE_PUSH10_SEMA_B 0x00480040u
#define OSVGPU_CE_PUSH10_SEMA_C 0x53515593u
#define OSVGPU_CE_PUSH10_SEMA_CPU 0x40u
#define OSVGPU_CE_PUSH10_SEMA_GP0 0x00480000u
#define OSVGPU_CE_PUSH10_SEMA_GP1 0x00001401u
#define OSVGPU_CE_PUSH10_SEMA_GPPUT 83u
/* One host release on the eleventh system page. Methods sit at byte 0
 * of PFN 0x27fc42. The release writes 0x5351559b at byte 0x40.
 * GPFIFO slot 90 points at GPU VA 0x1004c0000. GPPut becomes 91. */
#define OSVGPU_CE_PUSH11_SEMA_B 0x004c0040u
#define OSVGPU_CE_PUSH11_SEMA_C 0x5351559bu
#define OSVGPU_CE_PUSH11_SEMA_CPU 0x40u
#define OSVGPU_CE_PUSH11_SEMA_GP0 0x004c0000u
#define OSVGPU_CE_PUSH11_SEMA_GP1 0x00001401u
#define OSVGPU_CE_PUSH11_SEMA_GPPUT 91u
/* One host release on the twelfth system page. Methods sit at byte 0
 * of PFN 0x27fc41. The release writes 0x535155a3 at byte 0x40.
 * GPFIFO slot 98 points at GPU VA 0x100500000. GPPut becomes 99. */
#define OSVGPU_CE_PUSH12_SEMA_B 0x00500040u
#define OSVGPU_CE_PUSH12_SEMA_C 0x535155a3u
#define OSVGPU_CE_PUSH12_SEMA_CPU 0x40u
#define OSVGPU_CE_PUSH12_SEMA_GP0 0x00500000u
#define OSVGPU_CE_PUSH12_SEMA_GP1 0x00001401u
#define OSVGPU_CE_PUSH12_SEMA_GPPUT 99u
/* One host release on the thirteenth system page. Methods sit at byte
 * 0 of PFN 0x27fc40. The release writes 0x535155ab at byte 0x40.
 * GPFIFO slot 106 points at GPU VA 0x100540000. GPPut becomes 107. */
#define OSVGPU_CE_PUSH13_SEMA_B 0x00540040u
#define OSVGPU_CE_PUSH13_SEMA_C 0x535155abu
#define OSVGPU_CE_PUSH13_SEMA_CPU 0x40u
#define OSVGPU_CE_PUSH13_SEMA_GP0 0x00540000u
#define OSVGPU_CE_PUSH13_SEMA_GP1 0x00001401u
#define OSVGPU_CE_PUSH13_SEMA_GPPUT 107u
/* One host release on the fourteenth system page. Methods sit at
 * byte 0 of PFN 0x27fc3f. The release writes 0x535155b3 at byte
 * 0x40. GPFIFO slot 114 points at GPU VA 0x100580000. GPPut
 * becomes 115. */
#define OSVGPU_CE_PUSH14_SEMA_B 0x00580040u
#define OSVGPU_CE_PUSH14_SEMA_C 0x535155b3u
#define OSVGPU_CE_PUSH14_SEMA_CPU 0x40u
#define OSVGPU_CE_PUSH14_SEMA_GP0 0x00580000u
#define OSVGPU_CE_PUSH14_SEMA_GP1 0x00001401u
#define OSVGPU_CE_PUSH14_SEMA_GPPUT 115u
/* One host release on the fifteenth system page. Methods sit at
 * byte 0 of PFN 0x27fc3e. The release writes 0x535155bb at byte
 * 0x40. GPFIFO slot 122 points at GPU VA 0x1005c0000. GPPut
 * becomes 123. */
#define OSVGPU_CE_PUSH15_SEMA_B 0x005c0040u
#define OSVGPU_CE_PUSH15_SEMA_C 0x535155bbu
#define OSVGPU_CE_PUSH15_SEMA_CPU 0x40u
#define OSVGPU_CE_PUSH15_SEMA_GP0 0x005c0000u
#define OSVGPU_CE_PUSH15_SEMA_GP1 0x00001401u
#define OSVGPU_CE_PUSH15_SEMA_GPPUT 123u
/* One host release on the nineteenth system page. Methods sit at
 * byte 0 of PFN 0x27fc3a. The release writes 0x535155db at byte
 * 0x40. GPFIFO slot 154 points at GPU VA 0x1006c0000. GPPut
 * becomes 155. */
#define OSVGPU_CE_PUSH19_SEMA_B 0x006c0040u
#define OSVGPU_CE_PUSH19_SEMA_C 0x535155dbu
#define OSVGPU_CE_PUSH19_SEMA_CPU 0x40u
#define OSVGPU_CE_PUSH19_SEMA_GP0 0x006c0000u
#define OSVGPU_CE_PUSH19_SEMA_GP1 0x00001401u
#define OSVGPU_CE_PUSH19_SEMA_GPPUT 155u
/* One host release on the eighteenth system page. Methods sit at
 * byte 0 of PFN 0x27fc3b. The release writes 0x535155d3 at byte
 * 0x40. GPFIFO slot 146 points at GPU VA 0x100680000. GPPut
 * becomes 147. */
#define OSVGPU_CE_PUSH18_SEMA_B 0x00680040u
#define OSVGPU_CE_PUSH18_SEMA_C 0x535155d3u
#define OSVGPU_CE_PUSH18_SEMA_CPU 0x40u
#define OSVGPU_CE_PUSH18_SEMA_GP0 0x00680000u
#define OSVGPU_CE_PUSH18_SEMA_GP1 0x00001401u
#define OSVGPU_CE_PUSH18_SEMA_GPPUT 147u
/* One host release on the seventeenth system page. Methods sit at
 * byte 0 of PFN 0x27fc3c. The release writes 0x535155cb at byte
 * 0x40. GPFIFO slot 138 points at GPU VA 0x100640000. GPPut
 * becomes 139. */
#define OSVGPU_CE_PUSH17_SEMA_B 0x00640040u
#define OSVGPU_CE_PUSH17_SEMA_C 0x535155cbu
#define OSVGPU_CE_PUSH17_SEMA_CPU 0x40u
#define OSVGPU_CE_PUSH17_SEMA_GP0 0x00640000u
#define OSVGPU_CE_PUSH17_SEMA_GP1 0x00001401u
#define OSVGPU_CE_PUSH17_SEMA_GPPUT 139u
/* One host release on the sixteenth system page. Methods sit at
 * byte 0 of PFN 0x27fc3d. The release writes 0x535155c3 at byte
 * 0x40. GPFIFO slot 130 points at GPU VA 0x100600000. GPPut
 * becomes 131. */
#define OSVGPU_CE_PUSH16_SEMA_B 0x00600040u
#define OSVGPU_CE_PUSH16_SEMA_C 0x535155c3u
#define OSVGPU_CE_PUSH16_SEMA_CPU 0x40u
#define OSVGPU_CE_PUSH16_SEMA_GP0 0x00600000u
#define OSVGPU_CE_PUSH16_SEMA_GP1 0x00001401u
#define OSVGPU_CE_PUSH16_SEMA_GPPUT 131u
/* Sixteen bytes from GPU VA 0x100100000 to GPU VA 0x100580100.
 * Methods sit at byte 0x60 of PFN 0x27fc3f. The release writes
 * 0x535155b4 at byte 0xe0. GPFIFO slot 115. GPPut becomes 116. */
#define OSVGPU_CE_PUSH14_DMA_OFF 0x60u
#define OSVGPU_CE_PUSH14_DMA_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH14_DMA_OUT_LO 0x00580100u
#define OSVGPU_CE_PUSH14_DMA_DST_CPU 0x100u
#define OSVGPU_CE_PUSH14_DMA_PITCH 16u
#define OSVGPU_CE_PUSH14_DMA_LENGTH 16u
#define OSVGPU_CE_PUSH14_DMA_SEMA_CPU 0xe0u
#define OSVGPU_CE_PUSH14_DMA_SEMA_B 0x005800e0u
#define OSVGPU_CE_PUSH14_DMA_SEMA_C 0x535155b4u
#define OSVGPU_CE_PUSH14_DMA_GP0 0x00580060u
#define OSVGPU_CE_PUSH14_DMA_GP1 0x00004801u
#define OSVGPU_CE_PUSH14_DMA_GPPUT 116u
/* Sixteen bytes from GPU VA 0x100100000 to GPU VA 0x1005c0100.
 * Methods sit at byte 0x60 of PFN 0x27fc3e. The release writes
 * 0x535155bc at byte 0xe0. GPFIFO slot 123. GPPut becomes 124. */
#define OSVGPU_CE_PUSH15_DMA_OFF 0x60u
#define OSVGPU_CE_PUSH15_DMA_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH15_DMA_OUT_LO 0x005c0100u
#define OSVGPU_CE_PUSH15_DMA_DST_CPU 0x100u
#define OSVGPU_CE_PUSH15_DMA_PITCH 16u
#define OSVGPU_CE_PUSH15_DMA_LENGTH 16u
#define OSVGPU_CE_PUSH15_DMA_SEMA_CPU 0xe0u
#define OSVGPU_CE_PUSH15_DMA_SEMA_B 0x005c00e0u
#define OSVGPU_CE_PUSH15_DMA_SEMA_C 0x535155bcu
#define OSVGPU_CE_PUSH15_DMA_GP0 0x005c0060u
#define OSVGPU_CE_PUSH15_DMA_GP1 0x00004801u
#define OSVGPU_CE_PUSH15_DMA_GPPUT 124u
/* Sixteen bytes from GPU VA 0x100100000 to GPU VA 0x1006c0100.
 * Methods sit at byte 0x60 of PFN 0x27fc3a. The release writes
 * 0x535155dc at byte 0xe0. GPFIFO slot 155. GPPut becomes 156. */
#define OSVGPU_CE_PUSH19_DMA_OFF 0x60u
#define OSVGPU_CE_PUSH19_DMA_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH19_DMA_OUT_LO 0x006c0100u
#define OSVGPU_CE_PUSH19_DMA_DST_CPU 0x100u
#define OSVGPU_CE_PUSH19_DMA_PITCH 16u
#define OSVGPU_CE_PUSH19_DMA_LENGTH 16u
#define OSVGPU_CE_PUSH19_DMA_SEMA_CPU 0xe0u
#define OSVGPU_CE_PUSH19_DMA_SEMA_B 0x006c00e0u
#define OSVGPU_CE_PUSH19_DMA_SEMA_C 0x535155dcu
#define OSVGPU_CE_PUSH19_DMA_GP0 0x006c0060u
#define OSVGPU_CE_PUSH19_DMA_GP1 0x00004801u
#define OSVGPU_CE_PUSH19_DMA_GPPUT 156u
/* Sixteen bytes from GPU VA 0x100100000 to GPU VA 0x100680100.
 * Methods sit at byte 0x60 of PFN 0x27fc3b. The release writes
 * 0x535155d4 at byte 0xe0. GPFIFO slot 147. GPPut becomes 148. */
#define OSVGPU_CE_PUSH18_DMA_OFF 0x60u
#define OSVGPU_CE_PUSH18_DMA_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH18_DMA_OUT_LO 0x00680100u
#define OSVGPU_CE_PUSH18_DMA_DST_CPU 0x100u
#define OSVGPU_CE_PUSH18_DMA_PITCH 16u
#define OSVGPU_CE_PUSH18_DMA_LENGTH 16u
#define OSVGPU_CE_PUSH18_DMA_SEMA_CPU 0xe0u
#define OSVGPU_CE_PUSH18_DMA_SEMA_B 0x006800e0u
#define OSVGPU_CE_PUSH18_DMA_SEMA_C 0x535155d4u
#define OSVGPU_CE_PUSH18_DMA_GP0 0x00680060u
#define OSVGPU_CE_PUSH18_DMA_GP1 0x00004801u
#define OSVGPU_CE_PUSH18_DMA_GPPUT 148u
/* Sixteen bytes from GPU VA 0x100100000 to GPU VA 0x100640100.
 * Methods sit at byte 0x60 of PFN 0x27fc3c. The release writes
 * 0x535155cc at byte 0xe0. GPFIFO slot 139. GPPut becomes 140. */
#define OSVGPU_CE_PUSH17_DMA_OFF 0x60u
#define OSVGPU_CE_PUSH17_DMA_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH17_DMA_OUT_LO 0x00640100u
#define OSVGPU_CE_PUSH17_DMA_DST_CPU 0x100u
#define OSVGPU_CE_PUSH17_DMA_PITCH 16u
#define OSVGPU_CE_PUSH17_DMA_LENGTH 16u
#define OSVGPU_CE_PUSH17_DMA_SEMA_CPU 0xe0u
#define OSVGPU_CE_PUSH17_DMA_SEMA_B 0x006400e0u
#define OSVGPU_CE_PUSH17_DMA_SEMA_C 0x535155ccu
#define OSVGPU_CE_PUSH17_DMA_GP0 0x00640060u
#define OSVGPU_CE_PUSH17_DMA_GP1 0x00004801u
#define OSVGPU_CE_PUSH17_DMA_GPPUT 140u
/* Sixteen bytes from GPU VA 0x100100000 to GPU VA 0x100600100.
 * Methods sit at byte 0x60 of PFN 0x27fc3d. The release writes
 * 0x535155c4 at byte 0xe0. GPFIFO slot 131. GPPut becomes 132. */
#define OSVGPU_CE_PUSH16_DMA_OFF 0x60u
#define OSVGPU_CE_PUSH16_DMA_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH16_DMA_OUT_LO 0x00600100u
#define OSVGPU_CE_PUSH16_DMA_DST_CPU 0x100u
#define OSVGPU_CE_PUSH16_DMA_PITCH 16u
#define OSVGPU_CE_PUSH16_DMA_LENGTH 16u
#define OSVGPU_CE_PUSH16_DMA_SEMA_CPU 0xe0u
#define OSVGPU_CE_PUSH16_DMA_SEMA_B 0x006000e0u
#define OSVGPU_CE_PUSH16_DMA_SEMA_C 0x535155c4u
#define OSVGPU_CE_PUSH16_DMA_GP0 0x00600060u
#define OSVGPU_CE_PUSH16_DMA_GP1 0x00004801u
#define OSVGPU_CE_PUSH16_DMA_GPPUT 132u
/* Sixteen bytes from GPU VA 0x100100000 to GPU VA 0x100540100.
 * Methods sit at byte 0x60 of PFN 0x27fc40. The release writes
 * 0x535155ac at byte 0xe0. GPFIFO slot 107. GPPut becomes 108. */
#define OSVGPU_CE_PUSH13_DMA_OFF 0x60u
#define OSVGPU_CE_PUSH13_DMA_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH13_DMA_OUT_LO 0x00540100u
#define OSVGPU_CE_PUSH13_DMA_DST_CPU 0x100u
#define OSVGPU_CE_PUSH13_DMA_PITCH 16u
#define OSVGPU_CE_PUSH13_DMA_LENGTH 16u
#define OSVGPU_CE_PUSH13_DMA_SEMA_CPU 0xe0u
#define OSVGPU_CE_PUSH13_DMA_SEMA_B 0x005400e0u
#define OSVGPU_CE_PUSH13_DMA_SEMA_C 0x535155acu
#define OSVGPU_CE_PUSH13_DMA_GP0 0x00540060u
#define OSVGPU_CE_PUSH13_DMA_GP1 0x00004801u
#define OSVGPU_CE_PUSH13_DMA_GPPUT 108u
/* Sixty-four bytes from GPU VA 0x100100000 to GPU VA 0x100580200.
 * Methods sit at byte 0x110 of PFN 0x27fc3f. The release writes
 * 0x535155b5 at byte 0x180. GPFIFO slot 116. GPPut becomes 117. */
#define OSVGPU_CE_PUSH14_DMA64_OFF 0x110u
#define OSVGPU_CE_PUSH14_DMA64_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH14_DMA64_OUT_LO 0x00580200u
#define OSVGPU_CE_PUSH14_DMA64_DST_CPU 0x200u
#define OSVGPU_CE_PUSH14_DMA64_PITCH 64u
#define OSVGPU_CE_PUSH14_DMA64_LENGTH 64u
#define OSVGPU_CE_PUSH14_DMA64_SEMA_CPU 0x180u
#define OSVGPU_CE_PUSH14_DMA64_SEMA_B 0x00580180u
#define OSVGPU_CE_PUSH14_DMA64_SEMA_C 0x535155b5u
#define OSVGPU_CE_PUSH14_DMA64_GP0 0x00580110u
#define OSVGPU_CE_PUSH14_DMA64_GP1 0x00004801u
#define OSVGPU_CE_PUSH14_DMA64_GPPUT 117u
/* Sixty-four bytes from GPU VA 0x100100000 to GPU VA 0x1005c0200.
 * Methods sit at byte 0x110 of PFN 0x27fc3e. The release writes
 * 0x535155bd at byte 0x180. GPFIFO slot 124. GPPut becomes 125. */
#define OSVGPU_CE_PUSH15_DMA64_OFF 0x110u
#define OSVGPU_CE_PUSH15_DMA64_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH15_DMA64_OUT_LO 0x005c0200u
#define OSVGPU_CE_PUSH15_DMA64_DST_CPU 0x200u
#define OSVGPU_CE_PUSH15_DMA64_PITCH 64u
#define OSVGPU_CE_PUSH15_DMA64_LENGTH 64u
#define OSVGPU_CE_PUSH15_DMA64_SEMA_CPU 0x180u
#define OSVGPU_CE_PUSH15_DMA64_SEMA_B 0x005c0180u
#define OSVGPU_CE_PUSH15_DMA64_SEMA_C 0x535155bdu
#define OSVGPU_CE_PUSH15_DMA64_GP0 0x005c0110u
#define OSVGPU_CE_PUSH15_DMA64_GP1 0x00004801u
#define OSVGPU_CE_PUSH15_DMA64_GPPUT 125u
/* Read 256 bytes from GPU VA 0x1006c0d00 to GPU VA 0x1006c0f00.
 * Methods sit at byte 0xe00 of PFN 0x27fc3a. The release writes
 * 0x535155e2 at byte 0xe80. GPFIFO slot 161. GPPut becomes 162.
 * page_300 stays 0. */
#define OSVGPU_CE_PUSH19_TAIL_OFF 0xe00u
#define OSVGPU_CE_PUSH19_TAIL_IN_LO 0x006c0d00u
#define OSVGPU_CE_PUSH19_TAIL_OUT_LO 0x006c0f00u
#define OSVGPU_CE_PUSH19_TAIL_DST_CPU 0xf00u
#define OSVGPU_CE_PUSH19_TAIL_PITCH 256u
#define OSVGPU_CE_PUSH19_TAIL_LENGTH 256u
#define OSVGPU_CE_PUSH19_TAIL_SEMA_CPU 0xe80u
#define OSVGPU_CE_PUSH19_TAIL_SEMA_B 0x006c0e80u
#define OSVGPU_CE_PUSH19_TAIL_SEMA_C 0x535155e2u
#define OSVGPU_CE_PUSH19_TAIL_GP0 0x006c0e00u
#define OSVGPU_CE_PUSH19_TAIL_GP1 0x00004801u
#define OSVGPU_CE_PUSH19_TAIL_GPPUT 162u
/* Read 256 bytes from GPU VA 0x1006c0a00 to GPU VA 0x1006c0d00.
 * Methods sit at byte 0xc00 of PFN 0x27fc3a. The release writes
 * 0x535155e1 at byte 0xc80. GPFIFO slot 160. GPPut becomes 161.
 * page_300 stays 0. */
#define OSVGPU_CE_PUSH19_SRC256_OFF 0xc00u
#define OSVGPU_CE_PUSH19_SRC256_IN_LO 0x006c0a00u
#define OSVGPU_CE_PUSH19_SRC256_OUT_LO 0x006c0d00u
#define OSVGPU_CE_PUSH19_SRC256_DST_CPU 0xd00u
#define OSVGPU_CE_PUSH19_SRC256_PITCH 256u
#define OSVGPU_CE_PUSH19_SRC256_LENGTH 256u
#define OSVGPU_CE_PUSH19_SRC256_SEMA_CPU 0xc80u
#define OSVGPU_CE_PUSH19_SRC256_SEMA_B 0x006c0c80u
#define OSVGPU_CE_PUSH19_SRC256_SEMA_C 0x535155e1u
#define OSVGPU_CE_PUSH19_SRC256_GP0 0x006c0c00u
#define OSVGPU_CE_PUSH19_SRC256_GP1 0x00004801u
#define OSVGPU_CE_PUSH19_SRC256_GPPUT 161u
/* Read 512 bytes from GPU VA 0x1006c0500 to GPU VA 0x1006c0a00.
 * Methods sit at byte 0x900 of PFN 0x27fc3a. The release writes
 * 0x535155e0 at byte 0x980. GPFIFO slot 159. GPPut becomes 160. */
#define OSVGPU_CE_PUSH19_SRC512_OFF 0x900u
#define OSVGPU_CE_PUSH19_SRC512_IN_LO 0x006c0500u
#define OSVGPU_CE_PUSH19_SRC512_OUT_LO 0x006c0a00u
#define OSVGPU_CE_PUSH19_SRC512_DST_CPU 0xa00u
#define OSVGPU_CE_PUSH19_SRC512_PITCH 512u
#define OSVGPU_CE_PUSH19_SRC512_LENGTH 512u
#define OSVGPU_CE_PUSH19_SRC512_SEMA_CPU 0x980u
#define OSVGPU_CE_PUSH19_SRC512_SEMA_B 0x006c0980u
#define OSVGPU_CE_PUSH19_SRC512_SEMA_C 0x535155e0u
#define OSVGPU_CE_PUSH19_SRC512_GP0 0x006c0900u
#define OSVGPU_CE_PUSH19_SRC512_GP1 0x00004801u
#define OSVGPU_CE_PUSH19_SRC512_GPPUT 160u
/* 1024 bytes from GPU VA 0x100100000 to GPU VA 0x1006c0500.
 * Methods sit at byte 0x400 of PFN 0x27fc3a. The release writes
 * 0x535155df at byte 0x480. GPFIFO slot 158. GPPut becomes 159. */
#define OSVGPU_CE_PUSH19_DMA1024_OFF 0x400u
#define OSVGPU_CE_PUSH19_DMA1024_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH19_DMA1024_OUT_LO 0x006c0500u
#define OSVGPU_CE_PUSH19_DMA1024_DST_CPU 0x500u
#define OSVGPU_CE_PUSH19_DMA1024_PITCH 1024u
#define OSVGPU_CE_PUSH19_DMA1024_LENGTH 1024u
#define OSVGPU_CE_PUSH19_DMA1024_SEMA_CPU 0x480u
#define OSVGPU_CE_PUSH19_DMA1024_SEMA_B 0x006c0480u
#define OSVGPU_CE_PUSH19_DMA1024_SEMA_C 0x535155dfu
#define OSVGPU_CE_PUSH19_DMA1024_GP0 0x006c0400u
#define OSVGPU_CE_PUSH19_DMA1024_GP1 0x00004801u
#define OSVGPU_CE_PUSH19_DMA1024_GPPUT 159u
/* 256 bytes from GPU VA 0x100100000 to GPU VA 0x1006c0300.
 * Methods sit at byte 0x240 of PFN 0x27fc3a. The release writes
 * 0x535155de at byte 0x2c0. GPFIFO slot 157. GPPut becomes 158. */
#define OSVGPU_CE_PUSH19_DMA256_OFF 0x240u
#define OSVGPU_CE_PUSH19_DMA256_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH19_DMA256_OUT_LO 0x006c0300u
#define OSVGPU_CE_PUSH19_DMA256_DST_CPU 0x300u
#define OSVGPU_CE_PUSH19_DMA256_PITCH 256u
#define OSVGPU_CE_PUSH19_DMA256_LENGTH 256u
#define OSVGPU_CE_PUSH19_DMA256_SEMA_CPU 0x2c0u
#define OSVGPU_CE_PUSH19_DMA256_SEMA_B 0x006c02c0u
#define OSVGPU_CE_PUSH19_DMA256_SEMA_C 0x535155deu
#define OSVGPU_CE_PUSH19_DMA256_GP0 0x006c0240u
#define OSVGPU_CE_PUSH19_DMA256_GP1 0x00004801u
#define OSVGPU_CE_PUSH19_DMA256_GPPUT 158u
/* Sixty-four bytes from GPU VA 0x100100000 to GPU VA 0x1006c0200.
 * Methods sit at byte 0x110 of PFN 0x27fc3a. The release writes
 * 0x535155dd at byte 0x180. GPFIFO slot 156. GPPut becomes 157. */
#define OSVGPU_CE_PUSH19_DMA64_OFF 0x110u
#define OSVGPU_CE_PUSH19_DMA64_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH19_DMA64_OUT_LO 0x006c0200u
#define OSVGPU_CE_PUSH19_DMA64_DST_CPU 0x200u
#define OSVGPU_CE_PUSH19_DMA64_PITCH 64u
#define OSVGPU_CE_PUSH19_DMA64_LENGTH 64u
#define OSVGPU_CE_PUSH19_DMA64_SEMA_CPU 0x180u
#define OSVGPU_CE_PUSH19_DMA64_SEMA_B 0x006c0180u
#define OSVGPU_CE_PUSH19_DMA64_SEMA_C 0x535155ddu
#define OSVGPU_CE_PUSH19_DMA64_GP0 0x006c0110u
#define OSVGPU_CE_PUSH19_DMA64_GP1 0x00004801u
#define OSVGPU_CE_PUSH19_DMA64_GPPUT 157u
/* Sixty-four bytes from GPU VA 0x100100000 to GPU VA 0x100680200.
 * Methods sit at byte 0x110 of PFN 0x27fc3b. The release writes
 * 0x535155d5 at byte 0x180. GPFIFO slot 148. GPPut becomes 149. */
#define OSVGPU_CE_PUSH18_DMA64_OFF 0x110u
#define OSVGPU_CE_PUSH18_DMA64_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH18_DMA64_OUT_LO 0x00680200u
#define OSVGPU_CE_PUSH18_DMA64_DST_CPU 0x200u
#define OSVGPU_CE_PUSH18_DMA64_PITCH 64u
#define OSVGPU_CE_PUSH18_DMA64_LENGTH 64u
#define OSVGPU_CE_PUSH18_DMA64_SEMA_CPU 0x180u
#define OSVGPU_CE_PUSH18_DMA64_SEMA_B 0x00680180u
#define OSVGPU_CE_PUSH18_DMA64_SEMA_C 0x535155d5u
#define OSVGPU_CE_PUSH18_DMA64_GP0 0x00680110u
#define OSVGPU_CE_PUSH18_DMA64_GP1 0x00004801u
#define OSVGPU_CE_PUSH18_DMA64_GPPUT 149u
/* Sixty-four bytes from GPU VA 0x100100000 to GPU VA 0x100640200.
 * Methods sit at byte 0x110 of PFN 0x27fc3c. The release writes
 * 0x535155cd at byte 0x180. GPFIFO slot 140. GPPut becomes 141. */
#define OSVGPU_CE_PUSH17_DMA64_OFF 0x110u
#define OSVGPU_CE_PUSH17_DMA64_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH17_DMA64_OUT_LO 0x00640200u
#define OSVGPU_CE_PUSH17_DMA64_DST_CPU 0x200u
#define OSVGPU_CE_PUSH17_DMA64_PITCH 64u
#define OSVGPU_CE_PUSH17_DMA64_LENGTH 64u
#define OSVGPU_CE_PUSH17_DMA64_SEMA_CPU 0x180u
#define OSVGPU_CE_PUSH17_DMA64_SEMA_B 0x00640180u
#define OSVGPU_CE_PUSH17_DMA64_SEMA_C 0x535155cdu
#define OSVGPU_CE_PUSH17_DMA64_GP0 0x00640110u
#define OSVGPU_CE_PUSH17_DMA64_GP1 0x00004801u
#define OSVGPU_CE_PUSH17_DMA64_GPPUT 141u
/* Sixty-four bytes from GPU VA 0x100100000 to GPU VA 0x100600200.
 * Methods sit at byte 0x110 of PFN 0x27fc3d. The release writes
 * 0x535155c5 at byte 0x180. GPFIFO slot 132. GPPut becomes 133. */
#define OSVGPU_CE_PUSH16_DMA64_OFF 0x110u
#define OSVGPU_CE_PUSH16_DMA64_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH16_DMA64_OUT_LO 0x00600200u
#define OSVGPU_CE_PUSH16_DMA64_DST_CPU 0x200u
#define OSVGPU_CE_PUSH16_DMA64_PITCH 64u
#define OSVGPU_CE_PUSH16_DMA64_LENGTH 64u
#define OSVGPU_CE_PUSH16_DMA64_SEMA_CPU 0x180u
#define OSVGPU_CE_PUSH16_DMA64_SEMA_B 0x00600180u
#define OSVGPU_CE_PUSH16_DMA64_SEMA_C 0x535155c5u
#define OSVGPU_CE_PUSH16_DMA64_GP0 0x00600110u
#define OSVGPU_CE_PUSH16_DMA64_GP1 0x00004801u
#define OSVGPU_CE_PUSH16_DMA64_GPPUT 133u
/* Sixty-four bytes from GPU VA 0x100100000 to GPU VA 0x100540200.
 * Methods sit at byte 0x110 of PFN 0x27fc40. The release writes
 * 0x535155ad at byte 0x180. GPFIFO slot 108. GPPut becomes 109. */
#define OSVGPU_CE_PUSH13_DMA64_OFF 0x110u
#define OSVGPU_CE_PUSH13_DMA64_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH13_DMA64_OUT_LO 0x00540200u
#define OSVGPU_CE_PUSH13_DMA64_DST_CPU 0x200u
#define OSVGPU_CE_PUSH13_DMA64_PITCH 64u
#define OSVGPU_CE_PUSH13_DMA64_LENGTH 64u
#define OSVGPU_CE_PUSH13_DMA64_SEMA_CPU 0x180u
#define OSVGPU_CE_PUSH13_DMA64_SEMA_B 0x00540180u
#define OSVGPU_CE_PUSH13_DMA64_SEMA_C 0x535155adu
#define OSVGPU_CE_PUSH13_DMA64_GP0 0x00540110u
#define OSVGPU_CE_PUSH13_DMA64_GP1 0x00004801u
#define OSVGPU_CE_PUSH13_DMA64_GPPUT 109u
/* 256 bytes from GPU VA 0x100100000 to GPU VA 0x1005c0300.
 * Methods sit at byte 0x240 of PFN 0x27fc3e. The release writes
 * 0x535155be at byte 0x2c0. GPFIFO slot 125. GPPut becomes 126. */
#define OSVGPU_CE_PUSH15_DMA256_OFF 0x240u
#define OSVGPU_CE_PUSH15_DMA256_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH15_DMA256_OUT_LO 0x005c0300u
#define OSVGPU_CE_PUSH15_DMA256_DST_CPU 0x300u
#define OSVGPU_CE_PUSH15_DMA256_PITCH 256u
#define OSVGPU_CE_PUSH15_DMA256_LENGTH 256u
#define OSVGPU_CE_PUSH15_DMA256_SEMA_CPU 0x2c0u
#define OSVGPU_CE_PUSH15_DMA256_SEMA_B 0x005c02c0u
#define OSVGPU_CE_PUSH15_DMA256_SEMA_C 0x535155beu
#define OSVGPU_CE_PUSH15_DMA256_GP0 0x005c0240u
#define OSVGPU_CE_PUSH15_DMA256_GP1 0x00004801u
#define OSVGPU_CE_PUSH15_DMA256_GPPUT 126u
/* 256 bytes from GPU VA 0x100100000 to GPU VA 0x100680300.
 * Methods sit at byte 0x240 of PFN 0x27fc3b. The release writes
 * 0x535155d6 at byte 0x2c0. GPFIFO slot 149. GPPut becomes 150. */
#define OSVGPU_CE_PUSH18_DMA256_OFF 0x240u
#define OSVGPU_CE_PUSH18_DMA256_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH18_DMA256_OUT_LO 0x00680300u
#define OSVGPU_CE_PUSH18_DMA256_DST_CPU 0x300u
#define OSVGPU_CE_PUSH18_DMA256_PITCH 256u
#define OSVGPU_CE_PUSH18_DMA256_LENGTH 256u
#define OSVGPU_CE_PUSH18_DMA256_SEMA_CPU 0x2c0u
#define OSVGPU_CE_PUSH18_DMA256_SEMA_B 0x006802c0u
#define OSVGPU_CE_PUSH18_DMA256_SEMA_C 0x535155d6u
#define OSVGPU_CE_PUSH18_DMA256_GP0 0x00680240u
#define OSVGPU_CE_PUSH18_DMA256_GP1 0x00004801u
#define OSVGPU_CE_PUSH18_DMA256_GPPUT 150u
/* 256 bytes from GPU VA 0x100100000 to GPU VA 0x100640300.
 * Methods sit at byte 0x240 of PFN 0x27fc3c. The release writes
 * 0x535155ce at byte 0x2c0. GPFIFO slot 141. GPPut becomes 142. */
#define OSVGPU_CE_PUSH17_DMA256_OFF 0x240u
#define OSVGPU_CE_PUSH17_DMA256_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH17_DMA256_OUT_LO 0x00640300u
#define OSVGPU_CE_PUSH17_DMA256_DST_CPU 0x300u
#define OSVGPU_CE_PUSH17_DMA256_PITCH 256u
#define OSVGPU_CE_PUSH17_DMA256_LENGTH 256u
#define OSVGPU_CE_PUSH17_DMA256_SEMA_CPU 0x2c0u
#define OSVGPU_CE_PUSH17_DMA256_SEMA_B 0x006402c0u
#define OSVGPU_CE_PUSH17_DMA256_SEMA_C 0x535155ceu
#define OSVGPU_CE_PUSH17_DMA256_GP0 0x00640240u
#define OSVGPU_CE_PUSH17_DMA256_GP1 0x00004801u
#define OSVGPU_CE_PUSH17_DMA256_GPPUT 142u
/* 256 bytes from GPU VA 0x100100000 to GPU VA 0x100600300.
 * Methods sit at byte 0x240 of PFN 0x27fc3d. The release writes
 * 0x535155c6 at byte 0x2c0. GPFIFO slot 133. GPPut becomes 134. */
#define OSVGPU_CE_PUSH16_DMA256_OFF 0x240u
#define OSVGPU_CE_PUSH16_DMA256_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH16_DMA256_OUT_LO 0x00600300u
#define OSVGPU_CE_PUSH16_DMA256_DST_CPU 0x300u
#define OSVGPU_CE_PUSH16_DMA256_PITCH 256u
#define OSVGPU_CE_PUSH16_DMA256_LENGTH 256u
#define OSVGPU_CE_PUSH16_DMA256_SEMA_CPU 0x2c0u
#define OSVGPU_CE_PUSH16_DMA256_SEMA_B 0x006002c0u
#define OSVGPU_CE_PUSH16_DMA256_SEMA_C 0x535155c6u
#define OSVGPU_CE_PUSH16_DMA256_GP0 0x00600240u
#define OSVGPU_CE_PUSH16_DMA256_GP1 0x00004801u
#define OSVGPU_CE_PUSH16_DMA256_GPPUT 134u
/* 256 bytes from GPU VA 0x100100000 to GPU VA 0x100580300.
 * Methods sit at byte 0x240 of PFN 0x27fc3f. The release writes
 * 0x535155b6 at byte 0x2c0. GPFIFO slot 117. GPPut becomes 118. */
#define OSVGPU_CE_PUSH14_DMA256_OFF 0x240u
#define OSVGPU_CE_PUSH14_DMA256_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH14_DMA256_OUT_LO 0x00580300u
#define OSVGPU_CE_PUSH14_DMA256_DST_CPU 0x300u
#define OSVGPU_CE_PUSH14_DMA256_PITCH 256u
#define OSVGPU_CE_PUSH14_DMA256_LENGTH 256u
#define OSVGPU_CE_PUSH14_DMA256_SEMA_CPU 0x2c0u
#define OSVGPU_CE_PUSH14_DMA256_SEMA_B 0x005802c0u
#define OSVGPU_CE_PUSH14_DMA256_SEMA_C 0x535155b6u
#define OSVGPU_CE_PUSH14_DMA256_GP0 0x00580240u
#define OSVGPU_CE_PUSH14_DMA256_GP1 0x00004801u
#define OSVGPU_CE_PUSH14_DMA256_GPPUT 118u
/* 256 bytes from GPU VA 0x100100000 to GPU VA 0x100540300.
 * Methods sit at byte 0x240 of PFN 0x27fc40. The release writes
 * 0x535155ae at byte 0x2c0. GPFIFO slot 109. GPPut becomes 110. */
#define OSVGPU_CE_PUSH13_DMA256_OFF 0x240u
#define OSVGPU_CE_PUSH13_DMA256_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH13_DMA256_OUT_LO 0x00540300u
#define OSVGPU_CE_PUSH13_DMA256_DST_CPU 0x300u
#define OSVGPU_CE_PUSH13_DMA256_PITCH 256u
#define OSVGPU_CE_PUSH13_DMA256_LENGTH 256u
#define OSVGPU_CE_PUSH13_DMA256_SEMA_CPU 0x2c0u
#define OSVGPU_CE_PUSH13_DMA256_SEMA_B 0x005402c0u
#define OSVGPU_CE_PUSH13_DMA256_SEMA_C 0x535155aeu
#define OSVGPU_CE_PUSH13_DMA256_GP0 0x00540240u
#define OSVGPU_CE_PUSH13_DMA256_GP1 0x00004801u
#define OSVGPU_CE_PUSH13_DMA256_GPPUT 110u
/* 1024 bytes from GPU VA 0x100100000 to GPU VA 0x1005c0500.
 * Methods sit at byte 0x400 of PFN 0x27fc3e. The release writes
 * 0x535155bf at byte 0x480. GPFIFO slot 126. GPPut becomes 127. */
#define OSVGPU_CE_PUSH15_DMA1024_OFF 0x400u
#define OSVGPU_CE_PUSH15_DMA1024_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH15_DMA1024_OUT_LO 0x005c0500u
#define OSVGPU_CE_PUSH15_DMA1024_DST_CPU 0x500u
#define OSVGPU_CE_PUSH15_DMA1024_PITCH 1024u
#define OSVGPU_CE_PUSH15_DMA1024_LENGTH 1024u
#define OSVGPU_CE_PUSH15_DMA1024_SEMA_CPU 0x480u
#define OSVGPU_CE_PUSH15_DMA1024_SEMA_B 0x005c0480u
#define OSVGPU_CE_PUSH15_DMA1024_SEMA_C 0x535155bfu
#define OSVGPU_CE_PUSH15_DMA1024_GP0 0x005c0400u
#define OSVGPU_CE_PUSH15_DMA1024_GP1 0x00004801u
#define OSVGPU_CE_PUSH15_DMA1024_GPPUT 127u
/* 1024 bytes from GPU VA 0x100100000 to GPU VA 0x100680500.
 * Methods sit at byte 0x400 of PFN 0x27fc3b. The release writes
 * 0x535155d7 at byte 0x480. GPFIFO slot 150. GPPut becomes 151. */
#define OSVGPU_CE_PUSH18_DMA1024_OFF 0x400u
#define OSVGPU_CE_PUSH18_DMA1024_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH18_DMA1024_OUT_LO 0x00680500u
#define OSVGPU_CE_PUSH18_DMA1024_DST_CPU 0x500u
#define OSVGPU_CE_PUSH18_DMA1024_PITCH 1024u
#define OSVGPU_CE_PUSH18_DMA1024_LENGTH 1024u
#define OSVGPU_CE_PUSH18_DMA1024_SEMA_CPU 0x480u
#define OSVGPU_CE_PUSH18_DMA1024_SEMA_B 0x00680480u
#define OSVGPU_CE_PUSH18_DMA1024_SEMA_C 0x535155d7u
#define OSVGPU_CE_PUSH18_DMA1024_GP0 0x00680400u
#define OSVGPU_CE_PUSH18_DMA1024_GP1 0x00004801u
#define OSVGPU_CE_PUSH18_DMA1024_GPPUT 151u
/* 1024 bytes from GPU VA 0x100100000 to GPU VA 0x100640500.
 * Methods sit at byte 0x400 of PFN 0x27fc3c. The release writes
 * 0x535155cf at byte 0x480. GPFIFO slot 142. GPPut becomes 143. */
#define OSVGPU_CE_PUSH17_DMA1024_OFF 0x400u
#define OSVGPU_CE_PUSH17_DMA1024_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH17_DMA1024_OUT_LO 0x00640500u
#define OSVGPU_CE_PUSH17_DMA1024_DST_CPU 0x500u
#define OSVGPU_CE_PUSH17_DMA1024_PITCH 1024u
#define OSVGPU_CE_PUSH17_DMA1024_LENGTH 1024u
#define OSVGPU_CE_PUSH17_DMA1024_SEMA_CPU 0x480u
#define OSVGPU_CE_PUSH17_DMA1024_SEMA_B 0x00640480u
#define OSVGPU_CE_PUSH17_DMA1024_SEMA_C 0x535155cfu
#define OSVGPU_CE_PUSH17_DMA1024_GP0 0x00640400u
#define OSVGPU_CE_PUSH17_DMA1024_GP1 0x00004801u
#define OSVGPU_CE_PUSH17_DMA1024_GPPUT 143u
/* 1024 bytes from GPU VA 0x100100000 to GPU VA 0x100600500.
 * Methods sit at byte 0x400 of PFN 0x27fc3d. The release writes
 * 0x535155c7 at byte 0x480. GPFIFO slot 134. GPPut becomes 135. */
#define OSVGPU_CE_PUSH16_DMA1024_OFF 0x400u
#define OSVGPU_CE_PUSH16_DMA1024_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH16_DMA1024_OUT_LO 0x00600500u
#define OSVGPU_CE_PUSH16_DMA1024_DST_CPU 0x500u
#define OSVGPU_CE_PUSH16_DMA1024_PITCH 1024u
#define OSVGPU_CE_PUSH16_DMA1024_LENGTH 1024u
#define OSVGPU_CE_PUSH16_DMA1024_SEMA_CPU 0x480u
#define OSVGPU_CE_PUSH16_DMA1024_SEMA_B 0x00600480u
#define OSVGPU_CE_PUSH16_DMA1024_SEMA_C 0x535155c7u
#define OSVGPU_CE_PUSH16_DMA1024_GP0 0x00600400u
#define OSVGPU_CE_PUSH16_DMA1024_GP1 0x00004801u
#define OSVGPU_CE_PUSH16_DMA1024_GPPUT 135u
/* 1024 bytes from GPU VA 0x100100000 to GPU VA 0x100580500.
 * Methods sit at byte 0x400 of PFN 0x27fc3f. The release writes
 * 0x535155b7 at byte 0x480. GPFIFO slot 118. GPPut becomes 119. */
#define OSVGPU_CE_PUSH14_DMA1024_OFF 0x400u
#define OSVGPU_CE_PUSH14_DMA1024_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH14_DMA1024_OUT_LO 0x00580500u
#define OSVGPU_CE_PUSH14_DMA1024_DST_CPU 0x500u
#define OSVGPU_CE_PUSH14_DMA1024_PITCH 1024u
#define OSVGPU_CE_PUSH14_DMA1024_LENGTH 1024u
#define OSVGPU_CE_PUSH14_DMA1024_SEMA_CPU 0x480u
#define OSVGPU_CE_PUSH14_DMA1024_SEMA_B 0x00580480u
#define OSVGPU_CE_PUSH14_DMA1024_SEMA_C 0x535155b7u
#define OSVGPU_CE_PUSH14_DMA1024_GP0 0x00580400u
#define OSVGPU_CE_PUSH14_DMA1024_GP1 0x00004801u
#define OSVGPU_CE_PUSH14_DMA1024_GPPUT 119u
/* 1024 bytes from GPU VA 0x100100000 to GPU VA 0x100540500.
 * Methods sit at byte 0x400 of PFN 0x27fc40. The release writes
 * 0x535155af at byte 0x480. GPFIFO slot 110. GPPut becomes 111. */
#define OSVGPU_CE_PUSH13_DMA1024_OFF 0x400u
#define OSVGPU_CE_PUSH13_DMA1024_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH13_DMA1024_OUT_LO 0x00540500u
#define OSVGPU_CE_PUSH13_DMA1024_DST_CPU 0x500u
#define OSVGPU_CE_PUSH13_DMA1024_PITCH 1024u
#define OSVGPU_CE_PUSH13_DMA1024_LENGTH 1024u
#define OSVGPU_CE_PUSH13_DMA1024_SEMA_CPU 0x480u
#define OSVGPU_CE_PUSH13_DMA1024_SEMA_B 0x00540480u
#define OSVGPU_CE_PUSH13_DMA1024_SEMA_C 0x535155afu
#define OSVGPU_CE_PUSH13_DMA1024_GP0 0x00540400u
#define OSVGPU_CE_PUSH13_DMA1024_GP1 0x00004801u
#define OSVGPU_CE_PUSH13_DMA1024_GPPUT 111u
/* 512 bytes from the 1024-byte destination at GPU VA 0x1005c0500
 * to GPU VA 0x1005c0a00. Methods sit at byte 0x900 of PFN 0x27fc3e.
 * The release writes 0x535155c0 at byte 0x980. GPFIFO slot 127.
 * GPPut becomes 128. */
#define OSVGPU_CE_PUSH15_SRC512_OFF 0x900u
#define OSVGPU_CE_PUSH15_SRC512_IN_LO 0x005c0500u
#define OSVGPU_CE_PUSH15_SRC512_OUT_LO 0x005c0a00u
#define OSVGPU_CE_PUSH15_SRC512_DST_CPU 0xa00u
#define OSVGPU_CE_PUSH15_SRC512_PITCH 512u
#define OSVGPU_CE_PUSH15_SRC512_LENGTH 512u
#define OSVGPU_CE_PUSH15_SRC512_SEMA_CPU 0x980u
#define OSVGPU_CE_PUSH15_SRC512_SEMA_B 0x005c0980u
#define OSVGPU_CE_PUSH15_SRC512_SEMA_C 0x535155c0u
#define OSVGPU_CE_PUSH15_SRC512_GP0 0x005c0900u
#define OSVGPU_CE_PUSH15_SRC512_GP1 0x00004801u
#define OSVGPU_CE_PUSH15_SRC512_GPPUT 128u
/* Read 512 bytes from GPU VA 0x100680500 to GPU VA 0x100680a00.
 * Methods sit at byte 0x900 of PFN 0x27fc3b. The release writes
 * 0x535155d8 at byte 0x980. GPFIFO slot 151. GPPut becomes 152. */
#define OSVGPU_CE_PUSH18_SRC512_OFF 0x900u
#define OSVGPU_CE_PUSH18_SRC512_IN_LO 0x00680500u
#define OSVGPU_CE_PUSH18_SRC512_OUT_LO 0x00680a00u
#define OSVGPU_CE_PUSH18_SRC512_DST_CPU 0xa00u
#define OSVGPU_CE_PUSH18_SRC512_PITCH 512u
#define OSVGPU_CE_PUSH18_SRC512_LENGTH 512u
#define OSVGPU_CE_PUSH18_SRC512_SEMA_CPU 0x980u
#define OSVGPU_CE_PUSH18_SRC512_SEMA_B 0x00680980u
#define OSVGPU_CE_PUSH18_SRC512_SEMA_C 0x535155d8u
#define OSVGPU_CE_PUSH18_SRC512_GP0 0x00680900u
#define OSVGPU_CE_PUSH18_SRC512_GP1 0x00004801u
#define OSVGPU_CE_PUSH18_SRC512_GPPUT 152u
/* Read 512 bytes from GPU VA 0x100640500 to GPU VA 0x100640a00.
 * Methods sit at byte 0x900 of PFN 0x27fc3c. The release writes
 * 0x535155d0 at byte 0x980. GPFIFO slot 143. GPPut becomes 144. */
#define OSVGPU_CE_PUSH17_SRC512_OFF 0x900u
#define OSVGPU_CE_PUSH17_SRC512_IN_LO 0x00640500u
#define OSVGPU_CE_PUSH17_SRC512_OUT_LO 0x00640a00u
#define OSVGPU_CE_PUSH17_SRC512_DST_CPU 0xa00u
#define OSVGPU_CE_PUSH17_SRC512_PITCH 512u
#define OSVGPU_CE_PUSH17_SRC512_LENGTH 512u
#define OSVGPU_CE_PUSH17_SRC512_SEMA_CPU 0x980u
#define OSVGPU_CE_PUSH17_SRC512_SEMA_B 0x00640980u
#define OSVGPU_CE_PUSH17_SRC512_SEMA_C 0x535155d0u
#define OSVGPU_CE_PUSH17_SRC512_GP0 0x00640900u
#define OSVGPU_CE_PUSH17_SRC512_GP1 0x00004801u
#define OSVGPU_CE_PUSH17_SRC512_GPPUT 144u
/* Read 512 bytes from GPU VA 0x100600500 to GPU VA 0x100600a00.
 * Methods sit at byte 0x900 of PFN 0x27fc3d. The release writes
 * 0x535155c8 at byte 0x980. GPFIFO slot 135. GPPut becomes 136. */
#define OSVGPU_CE_PUSH16_SRC512_OFF 0x900u
#define OSVGPU_CE_PUSH16_SRC512_IN_LO 0x00600500u
#define OSVGPU_CE_PUSH16_SRC512_OUT_LO 0x00600a00u
#define OSVGPU_CE_PUSH16_SRC512_DST_CPU 0xa00u
#define OSVGPU_CE_PUSH16_SRC512_PITCH 512u
#define OSVGPU_CE_PUSH16_SRC512_LENGTH 512u
#define OSVGPU_CE_PUSH16_SRC512_SEMA_CPU 0x980u
#define OSVGPU_CE_PUSH16_SRC512_SEMA_B 0x00600980u
#define OSVGPU_CE_PUSH16_SRC512_SEMA_C 0x535155c8u
#define OSVGPU_CE_PUSH16_SRC512_GP0 0x00600900u
#define OSVGPU_CE_PUSH16_SRC512_GP1 0x00004801u
#define OSVGPU_CE_PUSH16_SRC512_GPPUT 136u
/* 512 bytes from the 1024-byte destination at GPU VA 0x100580500
 * to GPU VA 0x100580a00. Methods sit at byte 0x900 of PFN 0x27fc3f.
 * The release writes 0x535155b8 at byte 0x980. GPFIFO slot 119.
 * GPPut becomes 120. */
#define OSVGPU_CE_PUSH14_SRC512_OFF 0x900u
#define OSVGPU_CE_PUSH14_SRC512_IN_LO 0x00580500u
#define OSVGPU_CE_PUSH14_SRC512_OUT_LO 0x00580a00u
#define OSVGPU_CE_PUSH14_SRC512_DST_CPU 0xa00u
#define OSVGPU_CE_PUSH14_SRC512_PITCH 512u
#define OSVGPU_CE_PUSH14_SRC512_LENGTH 512u
#define OSVGPU_CE_PUSH14_SRC512_SEMA_CPU 0x980u
#define OSVGPU_CE_PUSH14_SRC512_SEMA_B 0x00580980u
#define OSVGPU_CE_PUSH14_SRC512_SEMA_C 0x535155b8u
#define OSVGPU_CE_PUSH14_SRC512_GP0 0x00580900u
#define OSVGPU_CE_PUSH14_SRC512_GP1 0x00004801u
#define OSVGPU_CE_PUSH14_SRC512_GPPUT 120u
/* 512 bytes from the 1024-byte destination at GPU VA 0x100540500
 * to GPU VA 0x100540a00. Methods sit at byte 0x900 of PFN 0x27fc40.
 * The release writes 0x535155b0 at byte 0x980. GPFIFO slot 111.
 * GPPut becomes 112. */
#define OSVGPU_CE_PUSH13_SRC512_OFF 0x900u
#define OSVGPU_CE_PUSH13_SRC512_IN_LO 0x00540500u
#define OSVGPU_CE_PUSH13_SRC512_OUT_LO 0x00540a00u
#define OSVGPU_CE_PUSH13_SRC512_DST_CPU 0xa00u
#define OSVGPU_CE_PUSH13_SRC512_PITCH 512u
#define OSVGPU_CE_PUSH13_SRC512_LENGTH 512u
#define OSVGPU_CE_PUSH13_SRC512_SEMA_CPU 0x980u
#define OSVGPU_CE_PUSH13_SRC512_SEMA_B 0x00540980u
#define OSVGPU_CE_PUSH13_SRC512_SEMA_C 0x535155b0u
#define OSVGPU_CE_PUSH13_SRC512_GP0 0x00540900u
#define OSVGPU_CE_PUSH13_SRC512_GP1 0x00004801u
#define OSVGPU_CE_PUSH13_SRC512_GPPUT 112u
/* 256 bytes from the 512-byte read at GPU VA 0x1005c0a00 to GPU VA
 * 0x1005c0d00. Methods sit at byte 0xc00 of PFN 0x27fc3e. The
 * release writes 0x535155c1 at byte 0xc80. GPFIFO slot 128.
 * GPPut becomes 129. page_300 stays 0. */
#define OSVGPU_CE_PUSH15_SRC256_OFF 0xc00u
#define OSVGPU_CE_PUSH15_SRC256_IN_LO 0x005c0a00u
#define OSVGPU_CE_PUSH15_SRC256_OUT_LO 0x005c0d00u
#define OSVGPU_CE_PUSH15_SRC256_DST_CPU 0xd00u
#define OSVGPU_CE_PUSH15_SRC256_PITCH 256u
#define OSVGPU_CE_PUSH15_SRC256_LENGTH 256u
#define OSVGPU_CE_PUSH15_SRC256_SEMA_CPU 0xc80u
#define OSVGPU_CE_PUSH15_SRC256_SEMA_B 0x005c0c80u
#define OSVGPU_CE_PUSH15_SRC256_SEMA_C 0x535155c1u
#define OSVGPU_CE_PUSH15_SRC256_GP0 0x005c0c00u
#define OSVGPU_CE_PUSH15_SRC256_GP1 0x00004801u
#define OSVGPU_CE_PUSH15_SRC256_GPPUT 129u
/* Read 256 bytes from GPU VA 0x100680a00 to GPU VA 0x100680d00.
 * Methods sit at byte 0xc00 of PFN 0x27fc3b. The release writes
 * 0x535155d9 at byte 0xc80. GPFIFO slot 152. GPPut becomes 153.
 * page_300 stays 0. */
#define OSVGPU_CE_PUSH18_SRC256_OFF 0xc00u
#define OSVGPU_CE_PUSH18_SRC256_IN_LO 0x00680a00u
#define OSVGPU_CE_PUSH18_SRC256_OUT_LO 0x00680d00u
#define OSVGPU_CE_PUSH18_SRC256_DST_CPU 0xd00u
#define OSVGPU_CE_PUSH18_SRC256_PITCH 256u
#define OSVGPU_CE_PUSH18_SRC256_LENGTH 256u
#define OSVGPU_CE_PUSH18_SRC256_SEMA_CPU 0xc80u
#define OSVGPU_CE_PUSH18_SRC256_SEMA_B 0x00680c80u
#define OSVGPU_CE_PUSH18_SRC256_SEMA_C 0x535155d9u
#define OSVGPU_CE_PUSH18_SRC256_GP0 0x00680c00u
#define OSVGPU_CE_PUSH18_SRC256_GP1 0x00004801u
#define OSVGPU_CE_PUSH18_SRC256_GPPUT 153u
/* Read 256 bytes from GPU VA 0x100640a00 to GPU VA 0x100640d00.
 * Methods sit at byte 0xc00 of PFN 0x27fc3c. The release writes
 * 0x535155d1 at byte 0xc80. GPFIFO slot 144. GPPut becomes 145.
 * page_300 stays 0. */
#define OSVGPU_CE_PUSH17_SRC256_OFF 0xc00u
#define OSVGPU_CE_PUSH17_SRC256_IN_LO 0x00640a00u
#define OSVGPU_CE_PUSH17_SRC256_OUT_LO 0x00640d00u
#define OSVGPU_CE_PUSH17_SRC256_DST_CPU 0xd00u
#define OSVGPU_CE_PUSH17_SRC256_PITCH 256u
#define OSVGPU_CE_PUSH17_SRC256_LENGTH 256u
#define OSVGPU_CE_PUSH17_SRC256_SEMA_CPU 0xc80u
#define OSVGPU_CE_PUSH17_SRC256_SEMA_B 0x00640c80u
#define OSVGPU_CE_PUSH17_SRC256_SEMA_C 0x535155d1u
#define OSVGPU_CE_PUSH17_SRC256_GP0 0x00640c00u
#define OSVGPU_CE_PUSH17_SRC256_GP1 0x00004801u
#define OSVGPU_CE_PUSH17_SRC256_GPPUT 145u
/* Read 256 bytes from GPU VA 0x100600a00 to GPU VA 0x100600d00.
 * Methods sit at byte 0xc00 of PFN 0x27fc3d. The release writes
 * 0x535155c9 at byte 0xc80. GPFIFO slot 136. GPPut becomes 137. */
#define OSVGPU_CE_PUSH16_SRC256_OFF 0xc00u
#define OSVGPU_CE_PUSH16_SRC256_IN_LO 0x00600a00u
#define OSVGPU_CE_PUSH16_SRC256_OUT_LO 0x00600d00u
#define OSVGPU_CE_PUSH16_SRC256_DST_CPU 0xd00u
#define OSVGPU_CE_PUSH16_SRC256_PITCH 256u
#define OSVGPU_CE_PUSH16_SRC256_LENGTH 256u
#define OSVGPU_CE_PUSH16_SRC256_SEMA_CPU 0xc80u
#define OSVGPU_CE_PUSH16_SRC256_SEMA_B 0x00600c80u
#define OSVGPU_CE_PUSH16_SRC256_SEMA_C 0x535155c9u
#define OSVGPU_CE_PUSH16_SRC256_GP0 0x00600c00u
#define OSVGPU_CE_PUSH16_SRC256_GP1 0x00004801u
#define OSVGPU_CE_PUSH16_SRC256_GPPUT 137u
/* Read 256 bytes from GPU VA 0x100680d00 to GPU VA 0x100680f00.
 * Methods sit at byte 0xe00 of PFN 0x27fc3b. The release writes
 * 0x535155da at byte 0xe80. GPFIFO slot 153. GPPut becomes 154.
 * page_300 stays 0. */
#define OSVGPU_CE_PUSH18_TAIL_OFF 0xe00u
#define OSVGPU_CE_PUSH18_TAIL_IN_LO 0x00680d00u
#define OSVGPU_CE_PUSH18_TAIL_OUT_LO 0x00680f00u
#define OSVGPU_CE_PUSH18_TAIL_DST_CPU 0xf00u
#define OSVGPU_CE_PUSH18_TAIL_PITCH 256u
#define OSVGPU_CE_PUSH18_TAIL_LENGTH 256u
#define OSVGPU_CE_PUSH18_TAIL_SEMA_CPU 0xe80u
#define OSVGPU_CE_PUSH18_TAIL_SEMA_B 0x00680e80u
#define OSVGPU_CE_PUSH18_TAIL_SEMA_C 0x535155dau
#define OSVGPU_CE_PUSH18_TAIL_GP0 0x00680e00u
#define OSVGPU_CE_PUSH18_TAIL_GP1 0x00004801u
#define OSVGPU_CE_PUSH18_TAIL_GPPUT 154u
/* Read 256 bytes from GPU VA 0x100640d00 to GPU VA 0x100640f00.
 * Methods sit at byte 0xe00 of PFN 0x27fc3c. The release writes
 * 0x535155d2 at byte 0xe80. GPFIFO slot 145. GPPut becomes 146.
 * page_300 stays 0. */
#define OSVGPU_CE_PUSH17_TAIL_OFF 0xe00u
#define OSVGPU_CE_PUSH17_TAIL_IN_LO 0x00640d00u
#define OSVGPU_CE_PUSH17_TAIL_OUT_LO 0x00640f00u
#define OSVGPU_CE_PUSH17_TAIL_DST_CPU 0xf00u
#define OSVGPU_CE_PUSH17_TAIL_PITCH 256u
#define OSVGPU_CE_PUSH17_TAIL_LENGTH 256u
#define OSVGPU_CE_PUSH17_TAIL_SEMA_CPU 0xe80u
#define OSVGPU_CE_PUSH17_TAIL_SEMA_B 0x00640e80u
#define OSVGPU_CE_PUSH17_TAIL_SEMA_C 0x535155d2u
#define OSVGPU_CE_PUSH17_TAIL_GP0 0x00640e00u
#define OSVGPU_CE_PUSH17_TAIL_GP1 0x00004801u
#define OSVGPU_CE_PUSH17_TAIL_GPPUT 146u
/* Read 256 bytes from GPU VA 0x100600d00 to GPU VA 0x100600f00.
 * Methods sit at byte 0xe00 of PFN 0x27fc3d. The release writes
 * 0x535155ca at byte 0xe80. GPFIFO slot 137. GPPut becomes 138.
 * page_300 stays 0. */
#define OSVGPU_CE_PUSH16_TAIL_OFF 0xe00u
#define OSVGPU_CE_PUSH16_TAIL_IN_LO 0x00600d00u
#define OSVGPU_CE_PUSH16_TAIL_OUT_LO 0x00600f00u
#define OSVGPU_CE_PUSH16_TAIL_DST_CPU 0xf00u
#define OSVGPU_CE_PUSH16_TAIL_PITCH 256u
#define OSVGPU_CE_PUSH16_TAIL_LENGTH 256u
#define OSVGPU_CE_PUSH16_TAIL_SEMA_CPU 0xe80u
#define OSVGPU_CE_PUSH16_TAIL_SEMA_B 0x00600e80u
#define OSVGPU_CE_PUSH16_TAIL_SEMA_C 0x535155cau
#define OSVGPU_CE_PUSH16_TAIL_GP0 0x00600e00u
#define OSVGPU_CE_PUSH16_TAIL_GP1 0x00004801u
#define OSVGPU_CE_PUSH16_TAIL_GPPUT 138u
/* 256 bytes from the 512-byte read at GPU VA 0x100580a00 to GPU VA
 * 0x100580d00. Methods sit at byte 0xc00 of PFN 0x27fc3f. The
 * release writes 0x535155b9 at byte 0xc80. GPFIFO slot 120.
 * GPPut becomes 121. page_300 stays 0. */
#define OSVGPU_CE_PUSH14_SRC256_OFF 0xc00u
#define OSVGPU_CE_PUSH14_SRC256_IN_LO 0x00580a00u
#define OSVGPU_CE_PUSH14_SRC256_OUT_LO 0x00580d00u
#define OSVGPU_CE_PUSH14_SRC256_DST_CPU 0xd00u
#define OSVGPU_CE_PUSH14_SRC256_PITCH 256u
#define OSVGPU_CE_PUSH14_SRC256_LENGTH 256u
#define OSVGPU_CE_PUSH14_SRC256_SEMA_CPU 0xc80u
#define OSVGPU_CE_PUSH14_SRC256_SEMA_B 0x00580c80u
#define OSVGPU_CE_PUSH14_SRC256_SEMA_C 0x535155b9u
#define OSVGPU_CE_PUSH14_SRC256_GP0 0x00580c00u
#define OSVGPU_CE_PUSH14_SRC256_GP1 0x00004801u
#define OSVGPU_CE_PUSH14_SRC256_GPPUT 121u
/* 256 bytes from the 512-byte read at GPU VA 0x100540a00 to GPU VA
 * 0x100540d00. Methods sit at byte 0xc00 of PFN 0x27fc40. The
 * release writes 0x535155b1 at byte 0xc80. GPFIFO slot 112.
 * GPPut becomes 113. */
#define OSVGPU_CE_PUSH13_SRC256_OFF 0xc00u
#define OSVGPU_CE_PUSH13_SRC256_IN_LO 0x00540a00u
#define OSVGPU_CE_PUSH13_SRC256_OUT_LO 0x00540d00u
#define OSVGPU_CE_PUSH13_SRC256_DST_CPU 0xd00u
#define OSVGPU_CE_PUSH13_SRC256_PITCH 256u
#define OSVGPU_CE_PUSH13_SRC256_LENGTH 256u
#define OSVGPU_CE_PUSH13_SRC256_SEMA_CPU 0xc80u
#define OSVGPU_CE_PUSH13_SRC256_SEMA_B 0x00540c80u
#define OSVGPU_CE_PUSH13_SRC256_SEMA_C 0x535155b1u
#define OSVGPU_CE_PUSH13_SRC256_GP0 0x00540c00u
#define OSVGPU_CE_PUSH13_SRC256_GP1 0x00004801u
#define OSVGPU_CE_PUSH13_SRC256_GPPUT 113u
/* 256 bytes from the 256-byte read at GPU VA 0x1005c0d00 to GPU
 * VA 0x1005c0f00. Methods sit at byte 0xe00 of PFN 0x27fc3e.
 * The release writes 0x535155c2 at byte 0xe80. GPFIFO slot 129.
 * GPPut becomes 130. page_300 stays 0. */
#define OSVGPU_CE_PUSH15_TAIL_OFF 0xe00u
#define OSVGPU_CE_PUSH15_TAIL_IN_LO 0x005c0d00u
#define OSVGPU_CE_PUSH15_TAIL_OUT_LO 0x005c0f00u
#define OSVGPU_CE_PUSH15_TAIL_DST_CPU 0xf00u
#define OSVGPU_CE_PUSH15_TAIL_PITCH 256u
#define OSVGPU_CE_PUSH15_TAIL_LENGTH 256u
#define OSVGPU_CE_PUSH15_TAIL_SEMA_CPU 0xe80u
#define OSVGPU_CE_PUSH15_TAIL_SEMA_B 0x005c0e80u
#define OSVGPU_CE_PUSH15_TAIL_SEMA_C 0x535155c2u
#define OSVGPU_CE_PUSH15_TAIL_GP0 0x005c0e00u
#define OSVGPU_CE_PUSH15_TAIL_GP1 0x00004801u
#define OSVGPU_CE_PUSH15_TAIL_GPPUT 130u
/* 256 bytes from the 256-byte read at GPU VA 0x100580d00 to GPU
 * VA 0x100580f00. Methods sit at byte 0xe00 of PFN 0x27fc3f.
 * The release writes 0x535155ba at byte 0xe80. GPFIFO slot 121.
 * GPPut becomes 122. page_300 stays 0. */
#define OSVGPU_CE_PUSH14_TAIL_OFF 0xe00u
#define OSVGPU_CE_PUSH14_TAIL_IN_LO 0x00580d00u
#define OSVGPU_CE_PUSH14_TAIL_OUT_LO 0x00580f00u
#define OSVGPU_CE_PUSH14_TAIL_DST_CPU 0xf00u
#define OSVGPU_CE_PUSH14_TAIL_PITCH 256u
#define OSVGPU_CE_PUSH14_TAIL_LENGTH 256u
#define OSVGPU_CE_PUSH14_TAIL_SEMA_CPU 0xe80u
#define OSVGPU_CE_PUSH14_TAIL_SEMA_B 0x00580e80u
#define OSVGPU_CE_PUSH14_TAIL_SEMA_C 0x535155bau
#define OSVGPU_CE_PUSH14_TAIL_GP0 0x00580e00u
#define OSVGPU_CE_PUSH14_TAIL_GP1 0x00004801u
#define OSVGPU_CE_PUSH14_TAIL_GPPUT 122u
/* 256 bytes from the 256-byte read at GPU VA 0x100540d00 to GPU
 * VA 0x100540f00. Methods sit at byte 0xe00 of PFN 0x27fc40.
 * The release writes 0x535155b2 at byte 0xe80. GPFIFO slot 113.
 * GPPut becomes 114. */
#define OSVGPU_CE_PUSH13_TAIL_OFF 0xe00u
#define OSVGPU_CE_PUSH13_TAIL_IN_LO 0x00540d00u
#define OSVGPU_CE_PUSH13_TAIL_OUT_LO 0x00540f00u
#define OSVGPU_CE_PUSH13_TAIL_DST_CPU 0xf00u
#define OSVGPU_CE_PUSH13_TAIL_PITCH 256u
#define OSVGPU_CE_PUSH13_TAIL_LENGTH 256u
#define OSVGPU_CE_PUSH13_TAIL_SEMA_CPU 0xe80u
#define OSVGPU_CE_PUSH13_TAIL_SEMA_B 0x00540e80u
#define OSVGPU_CE_PUSH13_TAIL_SEMA_C 0x535155b2u
#define OSVGPU_CE_PUSH13_TAIL_GP0 0x00540e00u
#define OSVGPU_CE_PUSH13_TAIL_GP1 0x00004801u
#define OSVGPU_CE_PUSH13_TAIL_GPPUT 114u
/* Sixteen bytes from GPU VA 0x100100000 to GPU VA 0x100500100.
 * Methods sit at byte 0x60 of PFN 0x27fc41. The release writes
 * 0x535155a4 at byte 0xe0. GPFIFO slot 99. GPPut becomes 100. */
#define OSVGPU_CE_PUSH12_DMA_OFF 0x60u
#define OSVGPU_CE_PUSH12_DMA_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH12_DMA_OUT_LO 0x00500100u
#define OSVGPU_CE_PUSH12_DMA_DST_CPU 0x100u
#define OSVGPU_CE_PUSH12_DMA_PITCH 16u
#define OSVGPU_CE_PUSH12_DMA_LENGTH 16u
#define OSVGPU_CE_PUSH12_DMA_SEMA_CPU 0xe0u
#define OSVGPU_CE_PUSH12_DMA_SEMA_B 0x005000e0u
#define OSVGPU_CE_PUSH12_DMA_SEMA_C 0x535155a4u
#define OSVGPU_CE_PUSH12_DMA_GP0 0x00500060u
#define OSVGPU_CE_PUSH12_DMA_GP1 0x00004801u
#define OSVGPU_CE_PUSH12_DMA_GPPUT 100u
/* Sixty-four bytes from GPU VA 0x100100000 to GPU VA 0x100500200.
 * Methods sit at byte 0x110 of PFN 0x27fc41. The release writes
 * 0x535155a5 at byte 0x180. GPFIFO slot 100. GPPut becomes 101. */
#define OSVGPU_CE_PUSH12_DMA64_OFF 0x110u
#define OSVGPU_CE_PUSH12_DMA64_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH12_DMA64_OUT_LO 0x00500200u
#define OSVGPU_CE_PUSH12_DMA64_DST_CPU 0x200u
#define OSVGPU_CE_PUSH12_DMA64_PITCH 64u
#define OSVGPU_CE_PUSH12_DMA64_LENGTH 64u
#define OSVGPU_CE_PUSH12_DMA64_SEMA_CPU 0x180u
#define OSVGPU_CE_PUSH12_DMA64_SEMA_B 0x00500180u
#define OSVGPU_CE_PUSH12_DMA64_SEMA_C 0x535155a5u
#define OSVGPU_CE_PUSH12_DMA64_GP0 0x00500110u
#define OSVGPU_CE_PUSH12_DMA64_GP1 0x00004801u
#define OSVGPU_CE_PUSH12_DMA64_GPPUT 101u
/* 256 bytes from GPU VA 0x100100000 to GPU VA 0x100500300.
 * Methods sit at byte 0x240 of PFN 0x27fc41. The release writes
 * 0x535155a6 at byte 0x2c0. GPFIFO slot 101. GPPut becomes 102. */
#define OSVGPU_CE_PUSH12_DMA256_OFF 0x240u
#define OSVGPU_CE_PUSH12_DMA256_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH12_DMA256_OUT_LO 0x00500300u
#define OSVGPU_CE_PUSH12_DMA256_DST_CPU 0x300u
#define OSVGPU_CE_PUSH12_DMA256_PITCH 256u
#define OSVGPU_CE_PUSH12_DMA256_LENGTH 256u
#define OSVGPU_CE_PUSH12_DMA256_SEMA_CPU 0x2c0u
#define OSVGPU_CE_PUSH12_DMA256_SEMA_B 0x005002c0u
#define OSVGPU_CE_PUSH12_DMA256_SEMA_C 0x535155a6u
#define OSVGPU_CE_PUSH12_DMA256_GP0 0x00500240u
#define OSVGPU_CE_PUSH12_DMA256_GP1 0x00004801u
#define OSVGPU_CE_PUSH12_DMA256_GPPUT 102u
/* 1024 bytes from GPU VA 0x100100000 to GPU VA 0x100500500.
 * Methods sit at byte 0x400 of PFN 0x27fc41. The release writes
 * 0x535155a7 at byte 0x480. GPFIFO slot 102. GPPut becomes 103. */
#define OSVGPU_CE_PUSH12_DMA1024_OFF 0x400u
#define OSVGPU_CE_PUSH12_DMA1024_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH12_DMA1024_OUT_LO 0x00500500u
#define OSVGPU_CE_PUSH12_DMA1024_DST_CPU 0x500u
#define OSVGPU_CE_PUSH12_DMA1024_PITCH 1024u
#define OSVGPU_CE_PUSH12_DMA1024_LENGTH 1024u
#define OSVGPU_CE_PUSH12_DMA1024_SEMA_CPU 0x480u
#define OSVGPU_CE_PUSH12_DMA1024_SEMA_B 0x00500480u
#define OSVGPU_CE_PUSH12_DMA1024_SEMA_C 0x535155a7u
#define OSVGPU_CE_PUSH12_DMA1024_GP0 0x00500400u
#define OSVGPU_CE_PUSH12_DMA1024_GP1 0x00004801u
#define OSVGPU_CE_PUSH12_DMA1024_GPPUT 103u
/* 512 bytes from the 1024-byte destination at GPU VA 0x100500500
 * to GPU VA 0x100500a00. Methods sit at byte 0x900 of PFN 0x27fc41.
 * The release writes 0x535155a8 at byte 0x980. GPFIFO slot 103.
 * GPPut becomes 104. */
#define OSVGPU_CE_PUSH12_SRC512_OFF 0x900u
#define OSVGPU_CE_PUSH12_SRC512_IN_LO 0x00500500u
#define OSVGPU_CE_PUSH12_SRC512_OUT_LO 0x00500a00u
#define OSVGPU_CE_PUSH12_SRC512_DST_CPU 0xa00u
#define OSVGPU_CE_PUSH12_SRC512_PITCH 512u
#define OSVGPU_CE_PUSH12_SRC512_LENGTH 512u
#define OSVGPU_CE_PUSH12_SRC512_SEMA_CPU 0x980u
#define OSVGPU_CE_PUSH12_SRC512_SEMA_B 0x00500980u
#define OSVGPU_CE_PUSH12_SRC512_SEMA_C 0x535155a8u
#define OSVGPU_CE_PUSH12_SRC512_GP0 0x00500900u
#define OSVGPU_CE_PUSH12_SRC512_GP1 0x00004801u
#define OSVGPU_CE_PUSH12_SRC512_GPPUT 104u
/* 256 bytes from the 512-byte read at GPU VA 0x100500a00 to GPU VA
 * 0x100500d00. Methods sit at byte 0xc00 of PFN 0x27fc41. The
 * release writes 0x535155a9 at byte 0xc80. GPFIFO slot 104.
 * GPPut becomes 105. */
#define OSVGPU_CE_PUSH12_SRC256_OFF 0xc00u
#define OSVGPU_CE_PUSH12_SRC256_IN_LO 0x00500a00u
#define OSVGPU_CE_PUSH12_SRC256_OUT_LO 0x00500d00u
#define OSVGPU_CE_PUSH12_SRC256_DST_CPU 0xd00u
#define OSVGPU_CE_PUSH12_SRC256_PITCH 256u
#define OSVGPU_CE_PUSH12_SRC256_LENGTH 256u
#define OSVGPU_CE_PUSH12_SRC256_SEMA_CPU 0xc80u
#define OSVGPU_CE_PUSH12_SRC256_SEMA_B 0x00500c80u
#define OSVGPU_CE_PUSH12_SRC256_SEMA_C 0x535155a9u
#define OSVGPU_CE_PUSH12_SRC256_GP0 0x00500c00u
#define OSVGPU_CE_PUSH12_SRC256_GP1 0x00004801u
#define OSVGPU_CE_PUSH12_SRC256_GPPUT 105u
/* 256 bytes from the 256-byte read at GPU VA 0x100500d00 to GPU VA
 * 0x100500f00. Methods sit at byte 0xe00 of PFN 0x27fc41. The
 * release writes 0x535155aa at byte 0xe80. GPFIFO slot 105.
 * GPPut becomes 106. */
#define OSVGPU_CE_PUSH12_TAIL_OFF 0xe00u
#define OSVGPU_CE_PUSH12_TAIL_IN_LO 0x00500d00u
#define OSVGPU_CE_PUSH12_TAIL_OUT_LO 0x00500f00u
#define OSVGPU_CE_PUSH12_TAIL_DST_CPU 0xf00u
#define OSVGPU_CE_PUSH12_TAIL_PITCH 256u
#define OSVGPU_CE_PUSH12_TAIL_LENGTH 256u
#define OSVGPU_CE_PUSH12_TAIL_SEMA_CPU 0xe80u
#define OSVGPU_CE_PUSH12_TAIL_SEMA_B 0x00500e80u
#define OSVGPU_CE_PUSH12_TAIL_SEMA_C 0x535155aau
#define OSVGPU_CE_PUSH12_TAIL_GP0 0x00500e00u
#define OSVGPU_CE_PUSH12_TAIL_GP1 0x00004801u
#define OSVGPU_CE_PUSH12_TAIL_GPPUT 106u
/* Sixteen bytes from GPU VA 0x100100000 to GPU VA 0x1004c0100.
 * Methods sit at byte 0x60 of PFN 0x27fc42. The release writes
 * 0x5351559c at byte 0xe0. GPFIFO slot 91. GPPut becomes 92. */
#define OSVGPU_CE_PUSH11_DMA_OFF 0x60u
#define OSVGPU_CE_PUSH11_DMA_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH11_DMA_OUT_LO 0x004c0100u
#define OSVGPU_CE_PUSH11_DMA_DST_CPU 0x100u
#define OSVGPU_CE_PUSH11_DMA_PITCH 16u
#define OSVGPU_CE_PUSH11_DMA_LENGTH 16u
#define OSVGPU_CE_PUSH11_DMA_SEMA_CPU 0xe0u
#define OSVGPU_CE_PUSH11_DMA_SEMA_B 0x004c00e0u
#define OSVGPU_CE_PUSH11_DMA_SEMA_C 0x5351559cu
#define OSVGPU_CE_PUSH11_DMA_GP0 0x004c0060u
#define OSVGPU_CE_PUSH11_DMA_GP1 0x00004801u
#define OSVGPU_CE_PUSH11_DMA_GPPUT 92u
/* Sixty-four bytes from GPU VA 0x100100000 to GPU VA 0x1004c0200.
 * Methods sit at byte 0x110 of PFN 0x27fc42. The release writes
 * 0x5351559d at byte 0x180. GPFIFO slot 92. GPPut becomes 93. */
#define OSVGPU_CE_PUSH11_DMA64_OFF 0x110u
#define OSVGPU_CE_PUSH11_DMA64_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH11_DMA64_OUT_LO 0x004c0200u
#define OSVGPU_CE_PUSH11_DMA64_DST_CPU 0x200u
#define OSVGPU_CE_PUSH11_DMA64_PITCH 64u
#define OSVGPU_CE_PUSH11_DMA64_LENGTH 64u
#define OSVGPU_CE_PUSH11_DMA64_SEMA_CPU 0x180u
#define OSVGPU_CE_PUSH11_DMA64_SEMA_B 0x004c0180u
#define OSVGPU_CE_PUSH11_DMA64_SEMA_C 0x5351559du
#define OSVGPU_CE_PUSH11_DMA64_GP0 0x004c0110u
#define OSVGPU_CE_PUSH11_DMA64_GP1 0x00004801u
#define OSVGPU_CE_PUSH11_DMA64_GPPUT 93u
/* 256 bytes from GPU VA 0x100100000 to GPU VA 0x1004c0300.
 * Methods sit at byte 0x240 of PFN 0x27fc42. The release writes
 * 0x5351559e at byte 0x2c0. GPFIFO slot 93. GPPut becomes 94. */
#define OSVGPU_CE_PUSH11_DMA256_OFF 0x240u
#define OSVGPU_CE_PUSH11_DMA256_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH11_DMA256_OUT_LO 0x004c0300u
#define OSVGPU_CE_PUSH11_DMA256_DST_CPU 0x300u
#define OSVGPU_CE_PUSH11_DMA256_PITCH 256u
#define OSVGPU_CE_PUSH11_DMA256_LENGTH 256u
#define OSVGPU_CE_PUSH11_DMA256_SEMA_CPU 0x2c0u
#define OSVGPU_CE_PUSH11_DMA256_SEMA_B 0x004c02c0u
#define OSVGPU_CE_PUSH11_DMA256_SEMA_C 0x5351559eu
#define OSVGPU_CE_PUSH11_DMA256_GP0 0x004c0240u
#define OSVGPU_CE_PUSH11_DMA256_GP1 0x00004801u
#define OSVGPU_CE_PUSH11_DMA256_GPPUT 94u
/* 1024 bytes from GPU VA 0x100100000 to GPU VA 0x1004c0500.
 * Methods sit at byte 0x400 of PFN 0x27fc42. The release writes
 * 0x5351559f at byte 0x480. GPFIFO slot 94. GPPut becomes 95. */
#define OSVGPU_CE_PUSH11_DMA1024_OFF 0x400u
#define OSVGPU_CE_PUSH11_DMA1024_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH11_DMA1024_OUT_LO 0x004c0500u
#define OSVGPU_CE_PUSH11_DMA1024_DST_CPU 0x500u
#define OSVGPU_CE_PUSH11_DMA1024_PITCH 1024u
#define OSVGPU_CE_PUSH11_DMA1024_LENGTH 1024u
#define OSVGPU_CE_PUSH11_DMA1024_SEMA_CPU 0x480u
#define OSVGPU_CE_PUSH11_DMA1024_SEMA_B 0x004c0480u
#define OSVGPU_CE_PUSH11_DMA1024_SEMA_C 0x5351559fu
#define OSVGPU_CE_PUSH11_DMA1024_GP0 0x004c0400u
#define OSVGPU_CE_PUSH11_DMA1024_GP1 0x00004801u
#define OSVGPU_CE_PUSH11_DMA1024_GPPUT 95u
/* 512 bytes from GPU VA 0x1004c0500 to GPU VA 0x1004c0a00.
 * Methods sit at byte 0x900 of PFN 0x27fc42. The release writes
 * 0x535155a0 at byte 0x980. GPFIFO slot 95. GPPut becomes 96. */
#define OSVGPU_CE_PUSH11_SRC512_OFF 0x900u
#define OSVGPU_CE_PUSH11_SRC512_IN_LO 0x004c0500u
#define OSVGPU_CE_PUSH11_SRC512_OUT_LO 0x004c0a00u
#define OSVGPU_CE_PUSH11_SRC512_DST_CPU 0xa00u
#define OSVGPU_CE_PUSH11_SRC512_PITCH 512u
#define OSVGPU_CE_PUSH11_SRC512_LENGTH 512u
#define OSVGPU_CE_PUSH11_SRC512_SEMA_CPU 0x980u
#define OSVGPU_CE_PUSH11_SRC512_SEMA_B 0x004c0980u
#define OSVGPU_CE_PUSH11_SRC512_SEMA_C 0x535155a0u
#define OSVGPU_CE_PUSH11_SRC512_GP0 0x004c0900u
#define OSVGPU_CE_PUSH11_SRC512_GP1 0x00004801u
#define OSVGPU_CE_PUSH11_SRC512_GPPUT 96u
/* 256 bytes from GPU VA 0x1004c0a00 to GPU VA 0x1004c0d00.
 * Methods sit at byte 0xc00 of PFN 0x27fc42. The release writes
 * 0x535155a1 at byte 0xc80. GPFIFO slot 96. GPPut becomes 97. */
#define OSVGPU_CE_PUSH11_SRC256_OFF 0xc00u
#define OSVGPU_CE_PUSH11_SRC256_IN_LO 0x004c0a00u
#define OSVGPU_CE_PUSH11_SRC256_OUT_LO 0x004c0d00u
#define OSVGPU_CE_PUSH11_SRC256_DST_CPU 0xd00u
#define OSVGPU_CE_PUSH11_SRC256_PITCH 256u
#define OSVGPU_CE_PUSH11_SRC256_LENGTH 256u
#define OSVGPU_CE_PUSH11_SRC256_SEMA_CPU 0xc80u
#define OSVGPU_CE_PUSH11_SRC256_SEMA_B 0x004c0c80u
#define OSVGPU_CE_PUSH11_SRC256_SEMA_C 0x535155a1u
#define OSVGPU_CE_PUSH11_SRC256_GP0 0x004c0c00u
#define OSVGPU_CE_PUSH11_SRC256_GP1 0x00004801u
#define OSVGPU_CE_PUSH11_SRC256_GPPUT 97u
/* 256 bytes from GPU VA 0x1004c0d00 to GPU VA 0x1004c0f00.
 * Methods sit at byte 0xe00 of PFN 0x27fc42. The release writes
 * 0x535155a2 at byte 0xe80. GPFIFO slot 97. GPPut becomes 98. */
#define OSVGPU_CE_PUSH11_TAIL_OFF 0xe00u
#define OSVGPU_CE_PUSH11_TAIL_IN_LO 0x004c0d00u
#define OSVGPU_CE_PUSH11_TAIL_OUT_LO 0x004c0f00u
#define OSVGPU_CE_PUSH11_TAIL_DST_CPU 0xf00u
#define OSVGPU_CE_PUSH11_TAIL_PITCH 256u
#define OSVGPU_CE_PUSH11_TAIL_LENGTH 256u
#define OSVGPU_CE_PUSH11_TAIL_SEMA_CPU 0xe80u
#define OSVGPU_CE_PUSH11_TAIL_SEMA_B 0x004c0e80u
#define OSVGPU_CE_PUSH11_TAIL_SEMA_C 0x535155a2u
#define OSVGPU_CE_PUSH11_TAIL_GP0 0x004c0e00u
#define OSVGPU_CE_PUSH11_TAIL_GP1 0x00004801u
#define OSVGPU_CE_PUSH11_TAIL_GPPUT 98u
/* Sixteen bytes from GPU VA 0x100100000 to GPU VA 0x100480100.
 * Methods sit at byte 0x60 of PFN 0x27fc43. The release writes
 * 0x53515594 at byte 0xe0. GPFIFO slot 83. GPPut becomes 84. */
#define OSVGPU_CE_PUSH10_DMA_OFF 0x60u
#define OSVGPU_CE_PUSH10_DMA_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH10_DMA_OUT_LO 0x00480100u
#define OSVGPU_CE_PUSH10_DMA_DST_CPU 0x100u
#define OSVGPU_CE_PUSH10_DMA_PITCH 16u
#define OSVGPU_CE_PUSH10_DMA_LENGTH 16u
#define OSVGPU_CE_PUSH10_DMA_SEMA_CPU 0xe0u
#define OSVGPU_CE_PUSH10_DMA_SEMA_B 0x004800e0u
#define OSVGPU_CE_PUSH10_DMA_SEMA_C 0x53515594u
#define OSVGPU_CE_PUSH10_DMA_GP0 0x00480060u
#define OSVGPU_CE_PUSH10_DMA_GP1 0x00004801u
#define OSVGPU_CE_PUSH10_DMA_GPPUT 84u
/* Sixty-four bytes from GPU VA 0x100100000 to GPU VA 0x100480200.
 * Methods sit at byte 0x110 of PFN 0x27fc43. The release writes
 * 0x53515595 at byte 0x180. GPFIFO slot 84. GPPut becomes 85. */
#define OSVGPU_CE_PUSH10_DMA64_OFF 0x110u
#define OSVGPU_CE_PUSH10_DMA64_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH10_DMA64_OUT_LO 0x00480200u
#define OSVGPU_CE_PUSH10_DMA64_DST_CPU 0x200u
#define OSVGPU_CE_PUSH10_DMA64_PITCH 64u
#define OSVGPU_CE_PUSH10_DMA64_LENGTH 64u
#define OSVGPU_CE_PUSH10_DMA64_SEMA_CPU 0x180u
#define OSVGPU_CE_PUSH10_DMA64_SEMA_B 0x00480180u
#define OSVGPU_CE_PUSH10_DMA64_SEMA_C 0x53515595u
#define OSVGPU_CE_PUSH10_DMA64_GP0 0x00480110u
#define OSVGPU_CE_PUSH10_DMA64_GP1 0x00004801u
#define OSVGPU_CE_PUSH10_DMA64_GPPUT 85u
/* 256 bytes from GPU VA 0x100100000 to GPU VA 0x100480300.
 * Methods sit at byte 0x240 of PFN 0x27fc43. The release writes
 * 0x53515596 at byte 0x2c0. GPFIFO slot 85. GPPut becomes 86. */
#define OSVGPU_CE_PUSH10_DMA256_OFF 0x240u
#define OSVGPU_CE_PUSH10_DMA256_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH10_DMA256_OUT_LO 0x00480300u
#define OSVGPU_CE_PUSH10_DMA256_DST_CPU 0x300u
#define OSVGPU_CE_PUSH10_DMA256_PITCH 256u
#define OSVGPU_CE_PUSH10_DMA256_LENGTH 256u
#define OSVGPU_CE_PUSH10_DMA256_SEMA_CPU 0x2c0u
#define OSVGPU_CE_PUSH10_DMA256_SEMA_B 0x004802c0u
#define OSVGPU_CE_PUSH10_DMA256_SEMA_C 0x53515596u
#define OSVGPU_CE_PUSH10_DMA256_GP0 0x00480240u
#define OSVGPU_CE_PUSH10_DMA256_GP1 0x00004801u
#define OSVGPU_CE_PUSH10_DMA256_GPPUT 86u
/* 1024 bytes from GPU VA 0x100100000 to GPU VA 0x100480500.
 * Methods sit at byte 0x400 of PFN 0x27fc43. The release writes
 * 0x53515597 at byte 0x480. GPFIFO slot 86. GPPut becomes 87. */
#define OSVGPU_CE_PUSH10_DMA1024_OFF 0x400u
#define OSVGPU_CE_PUSH10_DMA1024_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH10_DMA1024_OUT_LO 0x00480500u
#define OSVGPU_CE_PUSH10_DMA1024_DST_CPU 0x500u
#define OSVGPU_CE_PUSH10_DMA1024_PITCH 1024u
#define OSVGPU_CE_PUSH10_DMA1024_LENGTH 1024u
#define OSVGPU_CE_PUSH10_DMA1024_SEMA_CPU 0x480u
#define OSVGPU_CE_PUSH10_DMA1024_SEMA_B 0x00480480u
#define OSVGPU_CE_PUSH10_DMA1024_SEMA_C 0x53515597u
#define OSVGPU_CE_PUSH10_DMA1024_GP0 0x00480400u
#define OSVGPU_CE_PUSH10_DMA1024_GP1 0x00004801u
#define OSVGPU_CE_PUSH10_DMA1024_GPPUT 87u
/* 512 bytes from the 1024-byte destination at GPU VA 0x100480500
 * to GPU VA 0x100480a00. Methods sit at byte 0x900 of PFN 0x27fc43.
 * The release writes 0x53515598 at byte 0x980. GPFIFO slot 87.
 * GPPut becomes 88. */
#define OSVGPU_CE_PUSH10_SRC512_OFF 0x900u
#define OSVGPU_CE_PUSH10_SRC512_IN_LO 0x00480500u
#define OSVGPU_CE_PUSH10_SRC512_OUT_LO 0x00480a00u
#define OSVGPU_CE_PUSH10_SRC512_DST_CPU 0xa00u
#define OSVGPU_CE_PUSH10_SRC512_PITCH 512u
#define OSVGPU_CE_PUSH10_SRC512_LENGTH 512u
#define OSVGPU_CE_PUSH10_SRC512_SEMA_CPU 0x980u
#define OSVGPU_CE_PUSH10_SRC512_SEMA_B 0x00480980u
#define OSVGPU_CE_PUSH10_SRC512_SEMA_C 0x53515598u
#define OSVGPU_CE_PUSH10_SRC512_GP0 0x00480900u
#define OSVGPU_CE_PUSH10_SRC512_GP1 0x00004801u
#define OSVGPU_CE_PUSH10_SRC512_GPPUT 88u
/* 256 bytes from the 512-byte read at GPU VA 0x100480a00 to GPU
 * VA 0x100480d00. Methods sit at byte 0xc00 of PFN 0x27fc43.
 * The release writes 0x53515599 at byte 0xc80. GPFIFO slot 88.
 * GPPut becomes 89. */
#define OSVGPU_CE_PUSH10_SRC256_OFF 0xc00u
#define OSVGPU_CE_PUSH10_SRC256_IN_LO 0x00480a00u
#define OSVGPU_CE_PUSH10_SRC256_OUT_LO 0x00480d00u
#define OSVGPU_CE_PUSH10_SRC256_DST_CPU 0xd00u
#define OSVGPU_CE_PUSH10_SRC256_PITCH 256u
#define OSVGPU_CE_PUSH10_SRC256_LENGTH 256u
#define OSVGPU_CE_PUSH10_SRC256_SEMA_CPU 0xc80u
#define OSVGPU_CE_PUSH10_SRC256_SEMA_B 0x00480c80u
#define OSVGPU_CE_PUSH10_SRC256_SEMA_C 0x53515599u
#define OSVGPU_CE_PUSH10_SRC256_GP0 0x00480c00u
#define OSVGPU_CE_PUSH10_SRC256_GP1 0x00004801u
#define OSVGPU_CE_PUSH10_SRC256_GPPUT 89u
/* 256 bytes from the 256-byte read at GPU VA 0x100480d00 to GPU
 * VA 0x100480f00. Methods sit at byte 0xe00 of PFN 0x27fc43.
 * The release writes 0x5351559a at byte 0xe80. GPFIFO slot 89.
 * GPPut becomes 90. */
#define OSVGPU_CE_PUSH10_TAIL_OFF 0xe00u
#define OSVGPU_CE_PUSH10_TAIL_IN_LO 0x00480d00u
#define OSVGPU_CE_PUSH10_TAIL_OUT_LO 0x00480f00u
#define OSVGPU_CE_PUSH10_TAIL_DST_CPU 0xf00u
#define OSVGPU_CE_PUSH10_TAIL_PITCH 256u
#define OSVGPU_CE_PUSH10_TAIL_LENGTH 256u
#define OSVGPU_CE_PUSH10_TAIL_SEMA_CPU 0xe80u
#define OSVGPU_CE_PUSH10_TAIL_SEMA_B 0x00480e80u
#define OSVGPU_CE_PUSH10_TAIL_SEMA_C 0x5351559au
#define OSVGPU_CE_PUSH10_TAIL_GP0 0x00480e00u
#define OSVGPU_CE_PUSH10_TAIL_GP1 0x00004801u
#define OSVGPU_CE_PUSH10_TAIL_GPPUT 90u
/* Sixteen bytes from GPU VA 0x100100000 to GPU VA 0x100440100.
 * Methods sit at byte 0x60 of PFN 0x27fc44. The release writes
 * 0x5351558c at byte 0xe0. GPFIFO slot 75. GPPut becomes 76. */
#define OSVGPU_CE_PUSH9_DMA_OFF 0x60u
#define OSVGPU_CE_PUSH9_DMA_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH9_DMA_OUT_LO 0x00440100u
#define OSVGPU_CE_PUSH9_DMA_DST_CPU 0x100u
#define OSVGPU_CE_PUSH9_DMA_PITCH 16u
#define OSVGPU_CE_PUSH9_DMA_LENGTH 16u
#define OSVGPU_CE_PUSH9_DMA_SEMA_CPU 0xe0u
#define OSVGPU_CE_PUSH9_DMA_SEMA_B 0x004400e0u
#define OSVGPU_CE_PUSH9_DMA_SEMA_C 0x5351558cu
#define OSVGPU_CE_PUSH9_DMA_GP0 0x00440060u
#define OSVGPU_CE_PUSH9_DMA_GP1 0x00004801u
#define OSVGPU_CE_PUSH9_DMA_GPPUT 76u
/* Sixty-four bytes from GPU VA 0x100100000 to GPU VA 0x100440200.
 * Methods sit at byte 0x110 of PFN 0x27fc44. The release writes
 * 0x5351558d at byte 0x180. GPFIFO slot 76. GPPut becomes 77. */
#define OSVGPU_CE_PUSH9_DMA64_OFF 0x110u
#define OSVGPU_CE_PUSH9_DMA64_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH9_DMA64_OUT_LO 0x00440200u
#define OSVGPU_CE_PUSH9_DMA64_DST_CPU 0x200u
#define OSVGPU_CE_PUSH9_DMA64_PITCH 64u
#define OSVGPU_CE_PUSH9_DMA64_LENGTH 64u
#define OSVGPU_CE_PUSH9_DMA64_SEMA_CPU 0x180u
#define OSVGPU_CE_PUSH9_DMA64_SEMA_B 0x00440180u
#define OSVGPU_CE_PUSH9_DMA64_SEMA_C 0x5351558du
#define OSVGPU_CE_PUSH9_DMA64_GP0 0x00440110u
#define OSVGPU_CE_PUSH9_DMA64_GP1 0x00004801u
#define OSVGPU_CE_PUSH9_DMA64_GPPUT 77u
/* 256 bytes from GPU VA 0x100100000 to GPU VA 0x100440300.
 * Methods sit at byte 0x240 of PFN 0x27fc44. The release writes
 * 0x5351558e at byte 0x2c0. GPFIFO slot 77. GPPut becomes 78. */
#define OSVGPU_CE_PUSH9_DMA256_OFF 0x240u
#define OSVGPU_CE_PUSH9_DMA256_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH9_DMA256_OUT_LO 0x00440300u
#define OSVGPU_CE_PUSH9_DMA256_DST_CPU 0x300u
#define OSVGPU_CE_PUSH9_DMA256_PITCH 256u
#define OSVGPU_CE_PUSH9_DMA256_LENGTH 256u
#define OSVGPU_CE_PUSH9_DMA256_SEMA_CPU 0x2c0u
#define OSVGPU_CE_PUSH9_DMA256_SEMA_B 0x004402c0u
#define OSVGPU_CE_PUSH9_DMA256_SEMA_C 0x5351558eu
#define OSVGPU_CE_PUSH9_DMA256_GP0 0x00440240u
#define OSVGPU_CE_PUSH9_DMA256_GP1 0x00004801u
#define OSVGPU_CE_PUSH9_DMA256_GPPUT 78u
/* 1024 bytes from GPU VA 0x100100000 to GPU VA 0x100440500.
 * Methods sit at byte 0x400 of PFN 0x27fc44. The release writes
 * 0x5351558f at byte 0x480. GPFIFO slot 78. GPPut becomes 79. */
#define OSVGPU_CE_PUSH9_DMA1024_OFF 0x400u
#define OSVGPU_CE_PUSH9_DMA1024_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH9_DMA1024_OUT_LO 0x00440500u
#define OSVGPU_CE_PUSH9_DMA1024_DST_CPU 0x500u
#define OSVGPU_CE_PUSH9_DMA1024_PITCH 1024u
#define OSVGPU_CE_PUSH9_DMA1024_LENGTH 1024u
#define OSVGPU_CE_PUSH9_DMA1024_SEMA_CPU 0x480u
#define OSVGPU_CE_PUSH9_DMA1024_SEMA_B 0x00440480u
#define OSVGPU_CE_PUSH9_DMA1024_SEMA_C 0x5351558fu
#define OSVGPU_CE_PUSH9_DMA1024_GP0 0x00440400u
#define OSVGPU_CE_PUSH9_DMA1024_GP1 0x00004801u
#define OSVGPU_CE_PUSH9_DMA1024_GPPUT 79u
/* Read 512 bytes from GPU VA 0x100440500 to GPU VA 0x100440a00.
 * Methods sit at byte 0x900 of PFN 0x27fc44. The release writes
 * 0x53515590 at byte 0x980. GPFIFO slot 79. GPPut becomes 80. */
#define OSVGPU_CE_PUSH9_SRC512_OFF 0x900u
#define OSVGPU_CE_PUSH9_SRC512_IN_LO 0x00440500u
#define OSVGPU_CE_PUSH9_SRC512_OUT_LO 0x00440a00u
#define OSVGPU_CE_PUSH9_SRC512_DST_CPU 0xa00u
#define OSVGPU_CE_PUSH9_SRC512_PITCH 512u
#define OSVGPU_CE_PUSH9_SRC512_LENGTH 512u
#define OSVGPU_CE_PUSH9_SRC512_SEMA_CPU 0x980u
#define OSVGPU_CE_PUSH9_SRC512_SEMA_B 0x00440980u
#define OSVGPU_CE_PUSH9_SRC512_SEMA_C 0x53515590u
#define OSVGPU_CE_PUSH9_SRC512_GP0 0x00440900u
#define OSVGPU_CE_PUSH9_SRC512_GP1 0x00004801u
#define OSVGPU_CE_PUSH9_SRC512_GPPUT 80u
/* Read 256 bytes from GPU VA 0x100440a00 to GPU VA 0x100440d00.
 * Methods sit at byte 0xc00 of PFN 0x27fc44. The release writes
 * 0x53515591 at byte 0xc80. GPFIFO slot 80. GPPut becomes 81. */
#define OSVGPU_CE_PUSH9_SRC256_OFF 0xc00u
#define OSVGPU_CE_PUSH9_SRC256_IN_LO 0x00440a00u
#define OSVGPU_CE_PUSH9_SRC256_OUT_LO 0x00440d00u
#define OSVGPU_CE_PUSH9_SRC256_DST_CPU 0xd00u
#define OSVGPU_CE_PUSH9_SRC256_PITCH 256u
#define OSVGPU_CE_PUSH9_SRC256_LENGTH 256u
#define OSVGPU_CE_PUSH9_SRC256_SEMA_CPU 0xc80u
#define OSVGPU_CE_PUSH9_SRC256_SEMA_B 0x00440c80u
#define OSVGPU_CE_PUSH9_SRC256_SEMA_C 0x53515591u
#define OSVGPU_CE_PUSH9_SRC256_GP0 0x00440c00u
#define OSVGPU_CE_PUSH9_SRC256_GP1 0x00004801u
#define OSVGPU_CE_PUSH9_SRC256_GPPUT 81u
/* Copy 256 bytes from GPU VA 0x100440d00 to GPU VA 0x100440f00.
 * Methods sit at byte 0xe00 of PFN 0x27fc44. The release writes
 * 0x53515592 at byte 0xe80. GPFIFO slot 81. GPPut becomes 82. */
#define OSVGPU_CE_PUSH9_TAIL_OFF 0xe00u
#define OSVGPU_CE_PUSH9_TAIL_IN_LO 0x00440d00u
#define OSVGPU_CE_PUSH9_TAIL_OUT_LO 0x00440f00u
#define OSVGPU_CE_PUSH9_TAIL_DST_CPU 0xf00u
#define OSVGPU_CE_PUSH9_TAIL_PITCH 256u
#define OSVGPU_CE_PUSH9_TAIL_LENGTH 256u
#define OSVGPU_CE_PUSH9_TAIL_SEMA_CPU 0xe80u
#define OSVGPU_CE_PUSH9_TAIL_SEMA_B 0x00440e80u
#define OSVGPU_CE_PUSH9_TAIL_SEMA_C 0x53515592u
#define OSVGPU_CE_PUSH9_TAIL_GP0 0x00440e00u
#define OSVGPU_CE_PUSH9_TAIL_GP1 0x00004801u
#define OSVGPU_CE_PUSH9_TAIL_GPPUT 82u
/* Sixteen bytes from GPU VA 0x100100000 to GPU VA 0x100400100.
 * Methods sit at byte 0x60 of PFN 0x27fc4d. The release writes
 * 0x53515584 at byte 0xe0. GPFIFO slot 67. GPPut becomes 68. */
#define OSVGPU_CE_PUSH8_DMA_OFF 0x60u
#define OSVGPU_CE_PUSH8_DMA_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH8_DMA_OUT_LO 0x00400100u
#define OSVGPU_CE_PUSH8_DMA_DST_CPU 0x100u
#define OSVGPU_CE_PUSH8_DMA_PITCH 16u
#define OSVGPU_CE_PUSH8_DMA_LENGTH 16u
#define OSVGPU_CE_PUSH8_DMA_SEMA_CPU 0xe0u
#define OSVGPU_CE_PUSH8_DMA_SEMA_B 0x004000e0u
#define OSVGPU_CE_PUSH8_DMA_SEMA_C 0x53515584u
#define OSVGPU_CE_PUSH8_DMA_GP0 0x00400060u
#define OSVGPU_CE_PUSH8_DMA_GP1 0x00004801u
#define OSVGPU_CE_PUSH8_DMA_GPPUT 68u
/* Sixty-four bytes from GPU VA 0x100100000 to GPU VA 0x100400200.
 * Methods sit at byte 0x110 of PFN 0x27fc4d. The release writes
 * 0x53515585 at byte 0x180. GPFIFO slot 68. GPPut becomes 69. */
#define OSVGPU_CE_PUSH8_DMA64_OFF 0x110u
#define OSVGPU_CE_PUSH8_DMA64_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH8_DMA64_OUT_LO 0x00400200u
#define OSVGPU_CE_PUSH8_DMA64_DST_CPU 0x200u
#define OSVGPU_CE_PUSH8_DMA64_PITCH 64u
#define OSVGPU_CE_PUSH8_DMA64_LENGTH 64u
#define OSVGPU_CE_PUSH8_DMA64_SEMA_CPU 0x180u
#define OSVGPU_CE_PUSH8_DMA64_SEMA_B 0x00400180u
#define OSVGPU_CE_PUSH8_DMA64_SEMA_C 0x53515585u
#define OSVGPU_CE_PUSH8_DMA64_GP0 0x00400110u
#define OSVGPU_CE_PUSH8_DMA64_GP1 0x00004801u
#define OSVGPU_CE_PUSH8_DMA64_GPPUT 69u
/* 256 bytes from GPU VA 0x100100000 to GPU VA 0x100400300.
 * Methods sit at byte 0x240 of PFN 0x27fc4d. The release writes
 * 0x53515586 at byte 0x2c0. GPFIFO slot 69. GPPut becomes 70. */
#define OSVGPU_CE_PUSH8_DMA256_OFF 0x240u
#define OSVGPU_CE_PUSH8_DMA256_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH8_DMA256_OUT_LO 0x00400300u
#define OSVGPU_CE_PUSH8_DMA256_DST_CPU 0x300u
#define OSVGPU_CE_PUSH8_DMA256_PITCH 256u
#define OSVGPU_CE_PUSH8_DMA256_LENGTH 256u
#define OSVGPU_CE_PUSH8_DMA256_SEMA_CPU 0x2c0u
#define OSVGPU_CE_PUSH8_DMA256_SEMA_B 0x004002c0u
#define OSVGPU_CE_PUSH8_DMA256_SEMA_C 0x53515586u
#define OSVGPU_CE_PUSH8_DMA256_GP0 0x00400240u
#define OSVGPU_CE_PUSH8_DMA256_GP1 0x00004801u
#define OSVGPU_CE_PUSH8_DMA256_GPPUT 70u
/* 1024 bytes from GPU VA 0x100100000 to GPU VA 0x100400500.
 * Methods sit at byte 0x400 of PFN 0x27fc4d. The release writes
 * 0x53515587 at byte 0x480. GPFIFO slot 70. GPPut becomes 71. */
#define OSVGPU_CE_PUSH8_DMA1024_OFF 0x400u
#define OSVGPU_CE_PUSH8_DMA1024_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH8_DMA1024_OUT_LO 0x00400500u
#define OSVGPU_CE_PUSH8_DMA1024_DST_CPU 0x500u
#define OSVGPU_CE_PUSH8_DMA1024_PITCH 1024u
#define OSVGPU_CE_PUSH8_DMA1024_LENGTH 1024u
#define OSVGPU_CE_PUSH8_DMA1024_SEMA_CPU 0x480u
#define OSVGPU_CE_PUSH8_DMA1024_SEMA_B 0x00400480u
#define OSVGPU_CE_PUSH8_DMA1024_SEMA_C 0x53515587u
#define OSVGPU_CE_PUSH8_DMA1024_GP0 0x00400400u
#define OSVGPU_CE_PUSH8_DMA1024_GP1 0x00004801u
#define OSVGPU_CE_PUSH8_DMA1024_GPPUT 71u
/* Read 512 bytes from GPU VA 0x100400500 to GPU VA 0x100400a00.
 * Methods sit at byte 0x900 of PFN 0x27fc4d. The release writes
 * 0x53515588 at byte 0x980. GPFIFO slot 71. GPPut becomes 72. */
#define OSVGPU_CE_PUSH8_SRC512_OFF 0x900u
#define OSVGPU_CE_PUSH8_SRC512_IN_LO 0x00400500u
#define OSVGPU_CE_PUSH8_SRC512_OUT_LO 0x00400a00u
#define OSVGPU_CE_PUSH8_SRC512_DST_CPU 0xa00u
#define OSVGPU_CE_PUSH8_SRC512_PITCH 512u
#define OSVGPU_CE_PUSH8_SRC512_LENGTH 512u
#define OSVGPU_CE_PUSH8_SRC512_SEMA_CPU 0x980u
#define OSVGPU_CE_PUSH8_SRC512_SEMA_B 0x00400980u
#define OSVGPU_CE_PUSH8_SRC512_SEMA_C 0x53515588u
#define OSVGPU_CE_PUSH8_SRC512_GP0 0x00400900u
#define OSVGPU_CE_PUSH8_SRC512_GP1 0x00004801u
#define OSVGPU_CE_PUSH8_SRC512_GPPUT 72u
/* Read 256 bytes from GPU VA 0x100400a00 to GPU VA 0x100400d00.
 * Methods sit at byte 0xc00 of PFN 0x27fc4d. The release writes
 * 0x53515589 at byte 0xc80. GPFIFO slot 72. GPPut becomes 73. */
#define OSVGPU_CE_PUSH8_SRC256_OFF 0xc00u
#define OSVGPU_CE_PUSH8_SRC256_IN_LO 0x00400a00u
#define OSVGPU_CE_PUSH8_SRC256_OUT_LO 0x00400d00u
#define OSVGPU_CE_PUSH8_SRC256_DST_CPU 0xd00u
#define OSVGPU_CE_PUSH8_SRC256_PITCH 256u
#define OSVGPU_CE_PUSH8_SRC256_LENGTH 256u
#define OSVGPU_CE_PUSH8_SRC256_SEMA_CPU 0xc80u
#define OSVGPU_CE_PUSH8_SRC256_SEMA_B 0x00400c80u
#define OSVGPU_CE_PUSH8_SRC256_SEMA_C 0x53515589u
#define OSVGPU_CE_PUSH8_SRC256_GP0 0x00400c00u
#define OSVGPU_CE_PUSH8_SRC256_GP1 0x00004801u
#define OSVGPU_CE_PUSH8_SRC256_GPPUT 73u
/* Copy 256 bytes from GPU VA 0x100400d00 to GPU VA 0x100400f00.
 * Methods sit at byte 0xe00 of PFN 0x27fc4d. The release writes
 * 0x5351558a at byte 0xe80. GPFIFO slot 73. GPPut becomes 74. */
#define OSVGPU_CE_PUSH8_TAIL_OFF 0xe00u
#define OSVGPU_CE_PUSH8_TAIL_IN_LO 0x00400d00u
#define OSVGPU_CE_PUSH8_TAIL_OUT_LO 0x00400f00u
#define OSVGPU_CE_PUSH8_TAIL_DST_CPU 0xf00u
#define OSVGPU_CE_PUSH8_TAIL_PITCH 256u
#define OSVGPU_CE_PUSH8_TAIL_LENGTH 256u
#define OSVGPU_CE_PUSH8_TAIL_SEMA_CPU 0xe80u
#define OSVGPU_CE_PUSH8_TAIL_SEMA_B 0x00400e80u
#define OSVGPU_CE_PUSH8_TAIL_SEMA_C 0x5351558au
#define OSVGPU_CE_PUSH8_TAIL_GP0 0x00400e00u
#define OSVGPU_CE_PUSH8_TAIL_GP1 0x00004801u
#define OSVGPU_CE_PUSH8_TAIL_GPPUT 74u
/* Sixteen bytes from GPU VA 0x100100000 to GPU VA 0x1003c0100.
 * Methods sit at byte 0x60 of PFN 0x27fe31. The release writes
 * 0x5351557c at byte 0xe0. GPFIFO slot 59. GPPut becomes 60. */
#define OSVGPU_CE_PUSH7_DMA_OFF 0x60u
#define OSVGPU_CE_PUSH7_DMA_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH7_DMA_OUT_LO 0x003c0100u
#define OSVGPU_CE_PUSH7_DMA_DST_CPU 0x100u
#define OSVGPU_CE_PUSH7_DMA_PITCH 16u
#define OSVGPU_CE_PUSH7_DMA_LENGTH 16u
#define OSVGPU_CE_PUSH7_DMA_SEMA_CPU 0xe0u
#define OSVGPU_CE_PUSH7_DMA_SEMA_B 0x003c00e0u
#define OSVGPU_CE_PUSH7_DMA_SEMA_C 0x5351557cu
#define OSVGPU_CE_PUSH7_DMA_GP0 0x003c0060u
#define OSVGPU_CE_PUSH7_DMA_GP1 0x00004801u
#define OSVGPU_CE_PUSH7_DMA_GPPUT 60u
/* Sixty-four bytes from GPU VA 0x100100000 to GPU VA 0x1003c0200.
 * Methods sit at byte 0x110 of PFN 0x27fe31. The release writes
 * 0x5351557d at byte 0x180. GPFIFO slot 60. GPPut becomes 61. */
#define OSVGPU_CE_PUSH7_DMA64_OFF 0x110u
#define OSVGPU_CE_PUSH7_DMA64_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH7_DMA64_OUT_LO 0x003c0200u
#define OSVGPU_CE_PUSH7_DMA64_DST_CPU 0x200u
#define OSVGPU_CE_PUSH7_DMA64_PITCH 64u
#define OSVGPU_CE_PUSH7_DMA64_LENGTH 64u
#define OSVGPU_CE_PUSH7_DMA64_SEMA_CPU 0x180u
#define OSVGPU_CE_PUSH7_DMA64_SEMA_B 0x003c0180u
#define OSVGPU_CE_PUSH7_DMA64_SEMA_C 0x5351557du
#define OSVGPU_CE_PUSH7_DMA64_GP0 0x003c0110u
#define OSVGPU_CE_PUSH7_DMA64_GP1 0x00004801u
#define OSVGPU_CE_PUSH7_DMA64_GPPUT 61u
/* 256 bytes from GPU VA 0x100100000 to GPU VA 0x1003c0300.
 * Methods sit at byte 0x240 of PFN 0x27fe31. The release writes
 * 0x5351557e at byte 0x2c0. GPFIFO slot 61. GPPut becomes 62. */
#define OSVGPU_CE_PUSH7_DMA256_OFF 0x240u
#define OSVGPU_CE_PUSH7_DMA256_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH7_DMA256_OUT_LO 0x003c0300u
#define OSVGPU_CE_PUSH7_DMA256_DST_CPU 0x300u
#define OSVGPU_CE_PUSH7_DMA256_PITCH 256u
#define OSVGPU_CE_PUSH7_DMA256_LENGTH 256u
#define OSVGPU_CE_PUSH7_DMA256_SEMA_CPU 0x2c0u
#define OSVGPU_CE_PUSH7_DMA256_SEMA_B 0x003c02c0u
#define OSVGPU_CE_PUSH7_DMA256_SEMA_C 0x5351557eu
#define OSVGPU_CE_PUSH7_DMA256_GP0 0x003c0240u
#define OSVGPU_CE_PUSH7_DMA256_GP1 0x00004801u
#define OSVGPU_CE_PUSH7_DMA256_GPPUT 62u
/* 1024 bytes from GPU VA 0x100100000 to GPU VA 0x1003c0500.
 * Methods sit at byte 0x400 of PFN 0x27fe31. The release writes
 * 0x5351557f at byte 0x480. GPFIFO slot 62. GPPut becomes 63. */
#define OSVGPU_CE_PUSH7_DMA1024_OFF 0x400u
#define OSVGPU_CE_PUSH7_DMA1024_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH7_DMA1024_OUT_LO 0x003c0500u
#define OSVGPU_CE_PUSH7_DMA1024_DST_CPU 0x500u
#define OSVGPU_CE_PUSH7_DMA1024_PITCH 1024u
#define OSVGPU_CE_PUSH7_DMA1024_LENGTH 1024u
#define OSVGPU_CE_PUSH7_DMA1024_SEMA_CPU 0x480u
#define OSVGPU_CE_PUSH7_DMA1024_SEMA_B 0x003c0480u
#define OSVGPU_CE_PUSH7_DMA1024_SEMA_C 0x5351557fu
#define OSVGPU_CE_PUSH7_DMA1024_GP0 0x003c0400u
#define OSVGPU_CE_PUSH7_DMA1024_GP1 0x00004801u
#define OSVGPU_CE_PUSH7_DMA1024_GPPUT 63u
/* 512 bytes from GPU VA 0x1003c0500 to GPU VA 0x1003c0a00.
 * Methods sit at byte 0x900 of PFN 0x27fe31. The release writes
 * 0x53515580 at byte 0x980. GPFIFO slot 63. GPPut becomes 64. */
#define OSVGPU_CE_PUSH7_SRC512_OFF 0x900u
#define OSVGPU_CE_PUSH7_SRC512_IN_LO 0x003c0500u
#define OSVGPU_CE_PUSH7_SRC512_OUT_LO 0x003c0a00u
#define OSVGPU_CE_PUSH7_SRC512_DST_CPU 0xa00u
#define OSVGPU_CE_PUSH7_SRC512_PITCH 512u
#define OSVGPU_CE_PUSH7_SRC512_LENGTH 512u
#define OSVGPU_CE_PUSH7_SRC512_SEMA_CPU 0x980u
#define OSVGPU_CE_PUSH7_SRC512_SEMA_B 0x003c0980u
#define OSVGPU_CE_PUSH7_SRC512_SEMA_C 0x53515580u
#define OSVGPU_CE_PUSH7_SRC512_GP0 0x003c0900u
#define OSVGPU_CE_PUSH7_SRC512_GP1 0x00004801u
#define OSVGPU_CE_PUSH7_SRC512_GPPUT 64u
/* 256 bytes from GPU VA 0x1003c0a00 to GPU VA 0x1003c0d00.
 * Methods sit at byte 0xc00 of PFN 0x27fe31. The release writes
 * 0x53515581 at byte 0xc80. GPFIFO slot 64. GPPut becomes 65. */
#define OSVGPU_CE_PUSH7_SRC256_OFF 0xc00u
#define OSVGPU_CE_PUSH7_SRC256_IN_LO 0x003c0a00u
#define OSVGPU_CE_PUSH7_SRC256_OUT_LO 0x003c0d00u
#define OSVGPU_CE_PUSH7_SRC256_DST_CPU 0xd00u
#define OSVGPU_CE_PUSH7_SRC256_PITCH 256u
#define OSVGPU_CE_PUSH7_SRC256_LENGTH 256u
#define OSVGPU_CE_PUSH7_SRC256_SEMA_CPU 0xc80u
#define OSVGPU_CE_PUSH7_SRC256_SEMA_B 0x003c0c80u
#define OSVGPU_CE_PUSH7_SRC256_SEMA_C 0x53515581u
#define OSVGPU_CE_PUSH7_SRC256_GP0 0x003c0c00u
#define OSVGPU_CE_PUSH7_SRC256_GP1 0x00004801u
#define OSVGPU_CE_PUSH7_SRC256_GPPUT 65u
/* 256 bytes from GPU VA 0x1003c0d00 to GPU VA 0x1003c0f00.
 * Methods sit at byte 0xe00 of PFN 0x27fe31. The release writes
 * 0x53515582 at byte 0xe80. GPFIFO slot 65. GPPut becomes 66. */
#define OSVGPU_CE_PUSH7_TAIL_OFF 0xe00u
#define OSVGPU_CE_PUSH7_TAIL_IN_LO 0x003c0d00u
#define OSVGPU_CE_PUSH7_TAIL_OUT_LO 0x003c0f00u
#define OSVGPU_CE_PUSH7_TAIL_DST_CPU 0xf00u
#define OSVGPU_CE_PUSH7_TAIL_PITCH 256u
#define OSVGPU_CE_PUSH7_TAIL_LENGTH 256u
#define OSVGPU_CE_PUSH7_TAIL_SEMA_CPU 0xe80u
#define OSVGPU_CE_PUSH7_TAIL_SEMA_B 0x003c0e80u
#define OSVGPU_CE_PUSH7_TAIL_SEMA_C 0x53515582u
#define OSVGPU_CE_PUSH7_TAIL_GP0 0x003c0e00u
#define OSVGPU_CE_PUSH7_TAIL_GP1 0x00004801u
#define OSVGPU_CE_PUSH7_TAIL_GPPUT 66u
/* Sixteen bytes from GPU VA 0x100100000 to GPU VA 0x100240100.
 * Methods sit at byte 0x60 of PFN 0x27fe33. The release writes
 * 0x5351556c at byte 0xe0. GPFIFO slot 43. GPPut becomes 44. */
#define OSVGPU_CE_PUSH5_DMA_OFF 0x60u
#define OSVGPU_CE_PUSH5_DMA_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH5_DMA_OUT_LO 0x00240100u
#define OSVGPU_CE_PUSH5_DMA_DST_CPU 0x100u
#define OSVGPU_CE_PUSH5_DMA_PITCH 16u
#define OSVGPU_CE_PUSH5_DMA_LENGTH 16u
#define OSVGPU_CE_PUSH5_DMA_SEMA_CPU 0xe0u
#define OSVGPU_CE_PUSH5_DMA_SEMA_B 0x002400e0u
#define OSVGPU_CE_PUSH5_DMA_SEMA_C 0x5351556cu
#define OSVGPU_CE_PUSH5_DMA_GP0 0x00240060u
#define OSVGPU_CE_PUSH5_DMA_GP1 0x00004801u
#define OSVGPU_CE_PUSH5_DMA_GPPUT 44u
/* Sixty-four bytes from GPU VA 0x100100000 to GPU VA 0x100240200.
 * Methods sit at byte 0x110 of PFN 0x27fe33. The release writes
 * 0x5351556d at byte 0x180. GPFIFO slot 44. GPPut becomes 45. */
#define OSVGPU_CE_PUSH5_DMA64_OFF 0x110u
#define OSVGPU_CE_PUSH5_DMA64_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH5_DMA64_OUT_LO 0x00240200u
#define OSVGPU_CE_PUSH5_DMA64_DST_CPU 0x200u
#define OSVGPU_CE_PUSH5_DMA64_PITCH 64u
#define OSVGPU_CE_PUSH5_DMA64_LENGTH 64u
#define OSVGPU_CE_PUSH5_DMA64_SEMA_CPU 0x180u
#define OSVGPU_CE_PUSH5_DMA64_SEMA_B 0x00240180u
#define OSVGPU_CE_PUSH5_DMA64_SEMA_C 0x5351556du
#define OSVGPU_CE_PUSH5_DMA64_GP0 0x00240110u
#define OSVGPU_CE_PUSH5_DMA64_GP1 0x00004801u
#define OSVGPU_CE_PUSH5_DMA64_GPPUT 45u
/* 256 bytes from GPU VA 0x100100000 to GPU VA 0x100240300.
 * Methods sit at byte 0x240 of PFN 0x27fe33. The release writes
 * 0x5351556e at byte 0x2c0. GPFIFO slot 45. GPPut becomes 46. */
#define OSVGPU_CE_PUSH5_DMA256_OFF 0x240u
#define OSVGPU_CE_PUSH5_DMA256_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH5_DMA256_OUT_LO 0x00240300u
#define OSVGPU_CE_PUSH5_DMA256_DST_CPU 0x300u
#define OSVGPU_CE_PUSH5_DMA256_PITCH 256u
#define OSVGPU_CE_PUSH5_DMA256_LENGTH 256u
#define OSVGPU_CE_PUSH5_DMA256_SEMA_CPU 0x2c0u
#define OSVGPU_CE_PUSH5_DMA256_SEMA_B 0x002402c0u
#define OSVGPU_CE_PUSH5_DMA256_SEMA_C 0x5351556eu
#define OSVGPU_CE_PUSH5_DMA256_GP0 0x00240240u
#define OSVGPU_CE_PUSH5_DMA256_GP1 0x00004801u
#define OSVGPU_CE_PUSH5_DMA256_GPPUT 46u
/* 1024 bytes from GPU VA 0x100100000 to GPU VA 0x100240500.
 * Methods sit at byte 0x400 of PFN 0x27fe33. The release writes
 * 0x5351556f at byte 0x480. GPFIFO slot 46. GPPut becomes 47. */
#define OSVGPU_CE_PUSH5_DMA1024_OFF 0x400u
#define OSVGPU_CE_PUSH5_DMA1024_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH5_DMA1024_OUT_LO 0x00240500u
#define OSVGPU_CE_PUSH5_DMA1024_DST_CPU 0x500u
#define OSVGPU_CE_PUSH5_DMA1024_PITCH 1024u
#define OSVGPU_CE_PUSH5_DMA1024_LENGTH 1024u
#define OSVGPU_CE_PUSH5_DMA1024_SEMA_CPU 0x480u
#define OSVGPU_CE_PUSH5_DMA1024_SEMA_B 0x00240480u
#define OSVGPU_CE_PUSH5_DMA1024_SEMA_C 0x5351556fu
#define OSVGPU_CE_PUSH5_DMA1024_GP0 0x00240400u
#define OSVGPU_CE_PUSH5_DMA1024_GP1 0x00004801u
#define OSVGPU_CE_PUSH5_DMA1024_GPPUT 47u
/* 512-byte read of the 1024-byte destination. Methods sit at byte
 * 0x900 of PFN 0x27fe33. The source is GPU VA 0x100240500. The
 * destination is GPU VA 0x100240a00. The release writes 0x53515570
 * at byte 0x980. GPFIFO slot 47. GPPut becomes 48. */
#define OSVGPU_CE_PUSH5_SRC512_OFF 0x900u
#define OSVGPU_CE_PUSH5_SRC512_IN_LO 0x00240500u
#define OSVGPU_CE_PUSH5_SRC512_OUT_LO 0x00240a00u
#define OSVGPU_CE_PUSH5_SRC512_DST_CPU 0xa00u
#define OSVGPU_CE_PUSH5_SRC512_PITCH 512u
#define OSVGPU_CE_PUSH5_SRC512_LENGTH 512u
#define OSVGPU_CE_PUSH5_SRC512_SEMA_CPU 0x980u
#define OSVGPU_CE_PUSH5_SRC512_SEMA_B 0x00240980u
#define OSVGPU_CE_PUSH5_SRC512_SEMA_C 0x53515570u
#define OSVGPU_CE_PUSH5_SRC512_GP0 0x00240900u
#define OSVGPU_CE_PUSH5_SRC512_GP1 0x00004801u
#define OSVGPU_CE_PUSH5_SRC512_GPPUT 48u
/* 256-byte read of the 512-byte destination. Methods sit at byte
 * 0xc00 of PFN 0x27fe33. The source is GPU VA 0x100240a00. The
 * destination is GPU VA 0x100240d00. The release writes 0x53515571
 * at byte 0xc80. GPFIFO slot 48. GPPut becomes 49. */
#define OSVGPU_CE_PUSH5_SRC256_OFF 0xc00u
#define OSVGPU_CE_PUSH5_SRC256_IN_LO 0x00240a00u
#define OSVGPU_CE_PUSH5_SRC256_OUT_LO 0x00240d00u
#define OSVGPU_CE_PUSH5_SRC256_DST_CPU 0xd00u
#define OSVGPU_CE_PUSH5_SRC256_PITCH 256u
#define OSVGPU_CE_PUSH5_SRC256_LENGTH 256u
#define OSVGPU_CE_PUSH5_SRC256_SEMA_CPU 0xc80u
#define OSVGPU_CE_PUSH5_SRC256_SEMA_B 0x00240c80u
#define OSVGPU_CE_PUSH5_SRC256_SEMA_C 0x53515571u
#define OSVGPU_CE_PUSH5_SRC256_GP0 0x00240c00u
#define OSVGPU_CE_PUSH5_SRC256_GP1 0x00004801u
#define OSVGPU_CE_PUSH5_SRC256_GPPUT 49u
/* 256-byte tail. Methods sit at byte 0xe00 of PFN 0x27fe33. The
 * source is GPU VA 0x100240d00. The destination is GPU VA
 * 0x100240f00 and ends at byte 0xfff. The release writes 0x53515572
 * at byte 0xe80. GPFIFO slot 49. GPPut becomes 50. */
#define OSVGPU_CE_PUSH5_TAIL_OFF 0xe00u
#define OSVGPU_CE_PUSH5_TAIL_IN_LO 0x00240d00u
#define OSVGPU_CE_PUSH5_TAIL_OUT_LO 0x00240f00u
#define OSVGPU_CE_PUSH5_TAIL_DST_CPU 0xf00u
#define OSVGPU_CE_PUSH5_TAIL_PITCH 256u
#define OSVGPU_CE_PUSH5_TAIL_LENGTH 256u
#define OSVGPU_CE_PUSH5_TAIL_SEMA_CPU 0xe80u
#define OSVGPU_CE_PUSH5_TAIL_SEMA_B 0x00240e80u
#define OSVGPU_CE_PUSH5_TAIL_SEMA_C 0x53515572u
#define OSVGPU_CE_PUSH5_TAIL_GP0 0x00240e00u
#define OSVGPU_CE_PUSH5_TAIL_GP1 0x00004801u
#define OSVGPU_CE_PUSH5_TAIL_GPPUT 50u
/* Sixteen bytes from GPU VA 0x100100000 to GPU VA 0x100200100.
 * Methods sit at byte 0x60 of PFN 0x27fe34. The release writes
 * 0x53515564 at byte 0xe0. GPFIFO slot 35. GPPut becomes 36. */
#define OSVGPU_CE_PUSH4_DMA_OFF 0x60u
#define OSVGPU_CE_PUSH4_DMA_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH4_DMA_OUT_LO 0x00200100u
#define OSVGPU_CE_PUSH4_DMA_DST_CPU 0x100u
#define OSVGPU_CE_PUSH4_DMA_PITCH 16u
#define OSVGPU_CE_PUSH4_DMA_LENGTH 16u
#define OSVGPU_CE_PUSH4_DMA_SEMA_CPU 0xe0u
#define OSVGPU_CE_PUSH4_DMA_SEMA_B 0x002000e0u
#define OSVGPU_CE_PUSH4_DMA_SEMA_C 0x53515564u
#define OSVGPU_CE_PUSH4_DMA_GP0 0x00200060u
#define OSVGPU_CE_PUSH4_DMA_GP1 0x00004801u
#define OSVGPU_CE_PUSH4_DMA_GPPUT 36u
/* Sixty-four bytes from GPU VA 0x100100000 to GPU VA 0x100200200.
 * Methods sit at byte 0x110 of PFN 0x27fe34. The release writes
 * 0x53515565 at byte 0x180. GPFIFO slot 36. GPPut becomes 37. */
#define OSVGPU_CE_PUSH4_DMA64_OFF 0x110u
#define OSVGPU_CE_PUSH4_DMA64_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH4_DMA64_OUT_LO 0x00200200u
#define OSVGPU_CE_PUSH4_DMA64_DST_CPU 0x200u
#define OSVGPU_CE_PUSH4_DMA64_PITCH 64u
#define OSVGPU_CE_PUSH4_DMA64_LENGTH 64u
#define OSVGPU_CE_PUSH4_DMA64_SEMA_CPU 0x180u
#define OSVGPU_CE_PUSH4_DMA64_SEMA_B 0x00200180u
#define OSVGPU_CE_PUSH4_DMA64_SEMA_C 0x53515565u
#define OSVGPU_CE_PUSH4_DMA64_GP0 0x00200110u
#define OSVGPU_CE_PUSH4_DMA64_GP1 0x00004801u
#define OSVGPU_CE_PUSH4_DMA64_GPPUT 37u
/* Two hundred fifty-six bytes from GPU VA 0x100100000 to GPU VA
 * 0x100200300. Methods sit at byte 0x240 of PFN 0x27fe34. The
 * release writes 0x53515566 at byte 0x2c0. GPFIFO slot 37.
 * GPPut becomes 38. */
#define OSVGPU_CE_PUSH4_DMA256_OFF 0x240u
#define OSVGPU_CE_PUSH4_DMA256_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH4_DMA256_OUT_LO 0x00200300u
#define OSVGPU_CE_PUSH4_DMA256_DST_CPU 0x300u
#define OSVGPU_CE_PUSH4_DMA256_PITCH 256u
#define OSVGPU_CE_PUSH4_DMA256_LENGTH 256u
#define OSVGPU_CE_PUSH4_DMA256_SEMA_CPU 0x2c0u
#define OSVGPU_CE_PUSH4_DMA256_SEMA_B 0x002002c0u
#define OSVGPU_CE_PUSH4_DMA256_SEMA_C 0x53515566u
#define OSVGPU_CE_PUSH4_DMA256_GP0 0x00200240u
#define OSVGPU_CE_PUSH4_DMA256_GP1 0x00004801u
#define OSVGPU_CE_PUSH4_DMA256_GPPUT 38u
/* One thousand twenty-four bytes from GPU VA 0x100100000 to GPU
 * VA 0x100200500. Methods sit at byte 0x400 of PFN 0x27fe34.
 * The release writes 0x53515567 at byte 0x480. GPFIFO slot 38.
 * GPPut becomes 39. */
#define OSVGPU_CE_PUSH4_DMA1024_OFF 0x400u
#define OSVGPU_CE_PUSH4_DMA1024_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH4_DMA1024_OUT_LO 0x00200500u
#define OSVGPU_CE_PUSH4_DMA1024_DST_CPU 0x500u
#define OSVGPU_CE_PUSH4_DMA1024_PITCH 1024u
#define OSVGPU_CE_PUSH4_DMA1024_LENGTH 1024u
#define OSVGPU_CE_PUSH4_DMA1024_SEMA_CPU 0x480u
#define OSVGPU_CE_PUSH4_DMA1024_SEMA_B 0x00200480u
#define OSVGPU_CE_PUSH4_DMA1024_SEMA_C 0x53515567u
#define OSVGPU_CE_PUSH4_DMA1024_GP0 0x00200400u
#define OSVGPU_CE_PUSH4_DMA1024_GP1 0x00004801u
#define OSVGPU_CE_PUSH4_DMA1024_GPPUT 39u
/* Read 512 bytes from GPU VA 0x100200500 to GPU VA 0x100200a00.
 * Methods sit at byte 0x900 of PFN 0x27fe34. The release writes
 * 0x53515568 at byte 0x980. GPFIFO slot 39. GPPut becomes 40. */
#define OSVGPU_CE_PUSH4_SRC512_OFF 0x900u
#define OSVGPU_CE_PUSH4_SRC512_IN_LO 0x00200500u
#define OSVGPU_CE_PUSH4_SRC512_OUT_LO 0x00200a00u
#define OSVGPU_CE_PUSH4_SRC512_DST_CPU 0xa00u
#define OSVGPU_CE_PUSH4_SRC512_PITCH 512u
#define OSVGPU_CE_PUSH4_SRC512_LENGTH 512u
#define OSVGPU_CE_PUSH4_SRC512_SEMA_CPU 0x980u
#define OSVGPU_CE_PUSH4_SRC512_SEMA_B 0x00200980u
#define OSVGPU_CE_PUSH4_SRC512_SEMA_C 0x53515568u
#define OSVGPU_CE_PUSH4_SRC512_GP0 0x00200900u
#define OSVGPU_CE_PUSH4_SRC512_GP1 0x00004801u
#define OSVGPU_CE_PUSH4_SRC512_GPPUT 40u
/* Read 256 bytes from GPU VA 0x100200a00 to GPU VA 0x100200d00.
 * Methods sit at byte 0xc00 of PFN 0x27fe34. The release writes
 * 0x53515569 at byte 0xc80. GPFIFO slot 40. GPPut becomes 41. */
#define OSVGPU_CE_PUSH4_SRC256_OFF 0xc00u
#define OSVGPU_CE_PUSH4_SRC256_IN_LO 0x00200a00u
#define OSVGPU_CE_PUSH4_SRC256_OUT_LO 0x00200d00u
#define OSVGPU_CE_PUSH4_SRC256_DST_CPU 0xd00u
#define OSVGPU_CE_PUSH4_SRC256_PITCH 256u
#define OSVGPU_CE_PUSH4_SRC256_LENGTH 256u
#define OSVGPU_CE_PUSH4_SRC256_SEMA_CPU 0xc80u
#define OSVGPU_CE_PUSH4_SRC256_SEMA_B 0x00200c80u
#define OSVGPU_CE_PUSH4_SRC256_SEMA_C 0x53515569u
#define OSVGPU_CE_PUSH4_SRC256_GP0 0x00200c00u
#define OSVGPU_CE_PUSH4_SRC256_GP1 0x00004801u
#define OSVGPU_CE_PUSH4_SRC256_GPPUT 41u
/* Copy 256 bytes from GPU VA 0x100200d00 to GPU VA 0x100200f00.
 * Methods sit at byte 0xe00 of PFN 0x27fe34. The release writes
 * 0x5351556a at byte 0xe80. GPFIFO slot 41. GPPut becomes 42.
 * The destination fills the page through byte 0xfff. */
#define OSVGPU_CE_PUSH4_TAIL_OFF 0xe00u
#define OSVGPU_CE_PUSH4_TAIL_IN_LO 0x00200d00u
#define OSVGPU_CE_PUSH4_TAIL_OUT_LO 0x00200f00u
#define OSVGPU_CE_PUSH4_TAIL_DST_CPU 0xf00u
#define OSVGPU_CE_PUSH4_TAIL_PITCH 256u
#define OSVGPU_CE_PUSH4_TAIL_LENGTH 256u
#define OSVGPU_CE_PUSH4_TAIL_SEMA_CPU 0xe80u
#define OSVGPU_CE_PUSH4_TAIL_SEMA_B 0x00200e80u
#define OSVGPU_CE_PUSH4_TAIL_SEMA_C 0x5351556au
#define OSVGPU_CE_PUSH4_TAIL_GP0 0x00200e00u
#define OSVGPU_CE_PUSH4_TAIL_GP1 0x00004801u
#define OSVGPU_CE_PUSH4_TAIL_GPPUT 42u
/* One host release on the third system page. Methods sit at byte 0
 * of PFN 0x27fe35. The release writes 0x5351555b at byte 0x40.
 * GPFIFO slot 26 points at GPU VA 0x1001c0000. GPPut becomes 27. */
#define OSVGPU_CE_PUSH3_SEMA_B 0x001c0040u
#define OSVGPU_CE_PUSH3_SEMA_C 0x5351555bu
#define OSVGPU_CE_PUSH3_SEMA_CPU 0x40u
#define OSVGPU_CE_PUSH3_SEMA_GP0 0x001c0000u
#define OSVGPU_CE_PUSH3_SEMA_GP1 0x00001401u
#define OSVGPU_CE_PUSH3_SEMA_GPPUT 27u
/* Sixteen bytes from GPU VA 0x100100000 to GPU VA 0x1001c0100.
 * Methods sit at byte 0x60. The release writes 0x5351555c at
 * byte 0xe0. GPFIFO slot 27. GPPut becomes 28. */
#define OSVGPU_CE_PUSH3_DMA_OFF 0x60u
#define OSVGPU_CE_PUSH3_DMA_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH3_DMA_OUT_LO 0x001c0100u
#define OSVGPU_CE_PUSH3_DMA_DST_CPU 0x100u
#define OSVGPU_CE_PUSH3_DMA_PITCH 16u
#define OSVGPU_CE_PUSH3_DMA_LENGTH 16u
#define OSVGPU_CE_PUSH3_DMA_SEMA_CPU 0xe0u
#define OSVGPU_CE_PUSH3_DMA_SEMA_B 0x001c00e0u
#define OSVGPU_CE_PUSH3_DMA_SEMA_C 0x5351555cu
#define OSVGPU_CE_PUSH3_DMA_GP0 0x001c0060u
#define OSVGPU_CE_PUSH3_DMA_GP1 0x00004801u
#define OSVGPU_CE_PUSH3_DMA_GPPUT 28u
/* Sixty-four bytes from GPU VA 0x100100000 to GPU VA 0x1001c0200.
 * Methods sit at byte 0x110. The release writes 0x5351555d at
 * byte 0x180. GPFIFO slot 28. GPPut becomes 29. */
#define OSVGPU_CE_PUSH3_DMA64_OFF 0x110u
#define OSVGPU_CE_PUSH3_DMA64_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH3_DMA64_OUT_LO 0x001c0200u
#define OSVGPU_CE_PUSH3_DMA64_DST_CPU 0x200u
#define OSVGPU_CE_PUSH3_DMA64_PITCH 64u
#define OSVGPU_CE_PUSH3_DMA64_LENGTH 64u
#define OSVGPU_CE_PUSH3_DMA64_SEMA_CPU 0x180u
#define OSVGPU_CE_PUSH3_DMA64_SEMA_B 0x001c0180u
#define OSVGPU_CE_PUSH3_DMA64_SEMA_C 0x5351555du
#define OSVGPU_CE_PUSH3_DMA64_GP0 0x001c0110u
#define OSVGPU_CE_PUSH3_DMA64_GP1 0x00004801u
#define OSVGPU_CE_PUSH3_DMA64_GPPUT 29u
/* Two hundred fifty-six bytes from GPU VA 0x100100000 to GPU VA
 * 0x1001c0300. Methods sit at byte 0x240. The release writes
 * 0x5351555e at byte 0x2c0. GPFIFO slot 29. GPPut becomes 30. */
#define OSVGPU_CE_PUSH3_DMA256_OFF 0x240u
#define OSVGPU_CE_PUSH3_DMA256_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH3_DMA256_OUT_LO 0x001c0300u
#define OSVGPU_CE_PUSH3_DMA256_DST_CPU 0x300u
#define OSVGPU_CE_PUSH3_DMA256_PITCH 256u
#define OSVGPU_CE_PUSH3_DMA256_LENGTH 256u
#define OSVGPU_CE_PUSH3_DMA256_SEMA_CPU 0x2c0u
#define OSVGPU_CE_PUSH3_DMA256_SEMA_B 0x001c02c0u
#define OSVGPU_CE_PUSH3_DMA256_SEMA_C 0x5351555eu
#define OSVGPU_CE_PUSH3_DMA256_GP0 0x001c0240u
#define OSVGPU_CE_PUSH3_DMA256_GP1 0x00004801u
#define OSVGPU_CE_PUSH3_DMA256_GPPUT 30u
/* One thousand twenty-four bytes from GPU VA 0x100100000 to GPU VA
 * 0x1001c0500. Methods sit at byte 0x400. The release writes
 * 0x5351555f at byte 0x480. GPFIFO slot 30. GPPut becomes 31. */
#define OSVGPU_CE_PUSH3_DMA1024_OFF 0x400u
#define OSVGPU_CE_PUSH3_DMA1024_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH3_DMA1024_OUT_LO 0x001c0500u
#define OSVGPU_CE_PUSH3_DMA1024_DST_CPU 0x500u
#define OSVGPU_CE_PUSH3_DMA1024_PITCH 1024u
#define OSVGPU_CE_PUSH3_DMA1024_LENGTH 1024u
#define OSVGPU_CE_PUSH3_DMA1024_SEMA_CPU 0x480u
#define OSVGPU_CE_PUSH3_DMA1024_SEMA_B 0x001c0480u
#define OSVGPU_CE_PUSH3_DMA1024_SEMA_C 0x5351555fu
#define OSVGPU_CE_PUSH3_DMA1024_GP0 0x001c0400u
#define OSVGPU_CE_PUSH3_DMA1024_GP1 0x00004801u
#define OSVGPU_CE_PUSH3_DMA1024_GPPUT 31u
/* Five hundred twelve bytes from GPU VA 0x1001c0500 to GPU VA
 * 0x1001c0a00. Methods sit at byte 0x900. The release writes
 * 0x53515560 at byte 0x980. GPFIFO slot 31. GPPut becomes 32. */
#define OSVGPU_CE_PUSH3_SRC512_OFF 0x900u
#define OSVGPU_CE_PUSH3_SRC512_IN_LO 0x001c0500u
#define OSVGPU_CE_PUSH3_SRC512_OUT_LO 0x001c0a00u
#define OSVGPU_CE_PUSH3_SRC512_DST_CPU 0xa00u
#define OSVGPU_CE_PUSH3_SRC512_PITCH 512u
#define OSVGPU_CE_PUSH3_SRC512_LENGTH 512u
#define OSVGPU_CE_PUSH3_SRC512_SEMA_CPU 0x980u
#define OSVGPU_CE_PUSH3_SRC512_SEMA_B 0x001c0980u
#define OSVGPU_CE_PUSH3_SRC512_SEMA_C 0x53515560u
#define OSVGPU_CE_PUSH3_SRC512_GP0 0x001c0900u
#define OSVGPU_CE_PUSH3_SRC512_GP1 0x00004801u
#define OSVGPU_CE_PUSH3_SRC512_GPPUT 32u
/* Two hundred fifty-six bytes from GPU VA 0x1001c0a00 to GPU VA
 * 0x1001c0d00. Methods sit at byte 0xc00. The release writes
 * 0x53515561 at byte 0xc80. GPFIFO slot 32. GPPut becomes 33. */
#define OSVGPU_CE_PUSH3_SRC256_OFF 0xc00u
#define OSVGPU_CE_PUSH3_SRC256_IN_LO 0x001c0a00u
#define OSVGPU_CE_PUSH3_SRC256_OUT_LO 0x001c0d00u
#define OSVGPU_CE_PUSH3_SRC256_DST_CPU 0xd00u
#define OSVGPU_CE_PUSH3_SRC256_PITCH 256u
#define OSVGPU_CE_PUSH3_SRC256_LENGTH 256u
#define OSVGPU_CE_PUSH3_SRC256_SEMA_CPU 0xc80u
#define OSVGPU_CE_PUSH3_SRC256_SEMA_B 0x001c0c80u
#define OSVGPU_CE_PUSH3_SRC256_SEMA_C 0x53515561u
#define OSVGPU_CE_PUSH3_SRC256_GP0 0x001c0c00u
#define OSVGPU_CE_PUSH3_SRC256_GP1 0x00004801u
#define OSVGPU_CE_PUSH3_SRC256_GPPUT 33u
/* Two hundred fifty-six bytes from GPU VA 0x1001c0d00 to GPU VA
 * 0x1001c0f00. Methods sit at byte 0xe00. The release writes
 * 0x53515562 at byte 0xe80. GPFIFO slot 33. GPPut becomes 34.
 * The destination ends at byte 0xfff. */
#define OSVGPU_CE_PUSH3_TAIL_OFF 0xe00u
#define OSVGPU_CE_PUSH3_TAIL_IN_LO 0x001c0d00u
#define OSVGPU_CE_PUSH3_TAIL_OUT_LO 0x001c0f00u
#define OSVGPU_CE_PUSH3_TAIL_DST_CPU 0xf00u
#define OSVGPU_CE_PUSH3_TAIL_PITCH 256u
#define OSVGPU_CE_PUSH3_TAIL_LENGTH 256u
#define OSVGPU_CE_PUSH3_TAIL_SEMA_CPU 0xe80u
#define OSVGPU_CE_PUSH3_TAIL_SEMA_B 0x001c0e80u
#define OSVGPU_CE_PUSH3_TAIL_SEMA_C 0x53515562u
#define OSVGPU_CE_PUSH3_TAIL_GP0 0x001c0e00u
#define OSVGPU_CE_PUSH3_TAIL_GP1 0x00004801u
#define OSVGPU_CE_PUSH3_TAIL_GPPUT 34u
/* One host release on the second COPY0 push page. Methods sit at
 * byte 0. The release writes 0x53515553 at byte 0x40. GPFIFO slot
 * 18 points at GPU VA 0x100180000. GPPut becomes 19. */
#define OSVGPU_CE_PUSH2_SEMA_B 0x00180040u
#define OSVGPU_CE_PUSH2_SEMA_C 0x53515553u
#define OSVGPU_CE_PUSH2_SEMA_CPU 0x40u
#define OSVGPU_CE_PUSH2_SEMA_GP0 0x00180000u
#define OSVGPU_CE_PUSH2_SEMA_GP1 0x00001401u
#define OSVGPU_CE_PUSH2_SEMA_GPPUT 19u
/* Sixteen bytes on the second COPY0 push page. Methods start at
 * byte 0x60. The source is GPU VA 0x100100000. The destination is
 * GPU VA 0x100180100. The host release writes 0x53515554 at byte
 * 0xe0. GPFIFO slot 19. GPPut becomes 20. */
#define OSVGPU_CE_PUSH2_DMA_OFF 0x60u
#define OSVGPU_CE_PUSH2_DMA_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH2_DMA_OUT_LO 0x00180100u
#define OSVGPU_CE_PUSH2_DMA_DST_CPU 0x100u
#define OSVGPU_CE_PUSH2_DMA_PITCH 16u
#define OSVGPU_CE_PUSH2_DMA_LENGTH 16u
#define OSVGPU_CE_PUSH2_DMA_SEMA_CPU 0xe0u
#define OSVGPU_CE_PUSH2_DMA_SEMA_B 0x001800e0u
#define OSVGPU_CE_PUSH2_DMA_SEMA_C 0x53515554u
#define OSVGPU_CE_PUSH2_DMA_GP0 0x00180060u
#define OSVGPU_CE_PUSH2_DMA_GP1 0x00004801u
#define OSVGPU_CE_PUSH2_DMA_GPPUT 20u
/* Sixty-four bytes on the second COPY0 push page. Methods start at
 * byte 0x110. The source is GPU VA 0x100100000. The destination is
 * GPU VA 0x100180200. The host release writes 0x53515555 at byte
 * 0x180. GPFIFO slot 20. GPPut becomes 21. */
#define OSVGPU_CE_PUSH2_DMA64_OFF 0x110u
#define OSVGPU_CE_PUSH2_DMA64_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH2_DMA64_OUT_LO 0x00180200u
#define OSVGPU_CE_PUSH2_DMA64_DST_CPU 0x200u
#define OSVGPU_CE_PUSH2_DMA64_PITCH 64u
#define OSVGPU_CE_PUSH2_DMA64_LENGTH 64u
#define OSVGPU_CE_PUSH2_DMA64_SEMA_CPU 0x180u
#define OSVGPU_CE_PUSH2_DMA64_SEMA_B 0x00180180u
#define OSVGPU_CE_PUSH2_DMA64_SEMA_C 0x53515555u
#define OSVGPU_CE_PUSH2_DMA64_GP0 0x00180110u
#define OSVGPU_CE_PUSH2_DMA64_GP1 0x00004801u
#define OSVGPU_CE_PUSH2_DMA64_GPPUT 21u
/* 256 bytes on the second COPY0 push page. Methods start at byte
 * 0x240. The source is GPU VA 0x100100000. The destination is GPU
 * VA 0x100180300. The host release writes 0x53515556 at byte 0x2c0.
 * GPFIFO slot 21. GPPut becomes 22. */
#define OSVGPU_CE_PUSH2_DMA256_OFF 0x240u
#define OSVGPU_CE_PUSH2_DMA256_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH2_DMA256_OUT_LO 0x00180300u
#define OSVGPU_CE_PUSH2_DMA256_DST_CPU 0x300u
#define OSVGPU_CE_PUSH2_DMA256_PITCH 256u
#define OSVGPU_CE_PUSH2_DMA256_LENGTH 256u
#define OSVGPU_CE_PUSH2_DMA256_SEMA_CPU 0x2c0u
#define OSVGPU_CE_PUSH2_DMA256_SEMA_B 0x001802c0u
#define OSVGPU_CE_PUSH2_DMA256_SEMA_C 0x53515556u
#define OSVGPU_CE_PUSH2_DMA256_GP0 0x00180240u
#define OSVGPU_CE_PUSH2_DMA256_GP1 0x00004801u
#define OSVGPU_CE_PUSH2_DMA256_GPPUT 22u
/* 1024 bytes on the second COPY0 push page. Methods start at byte
 * 0x400. The source is GPU VA 0x100100000. The destination is GPU
 * VA 0x100180500. The host release writes 0x53515557 at byte 0x480.
 * GPFIFO slot 22. GPPut becomes 23. */
#define OSVGPU_CE_PUSH2_DMA1024_OFF 0x400u
#define OSVGPU_CE_PUSH2_DMA1024_IN_LO 0x00100000u
#define OSVGPU_CE_PUSH2_DMA1024_OUT_LO 0x00180500u
#define OSVGPU_CE_PUSH2_DMA1024_DST_CPU 0x500u
#define OSVGPU_CE_PUSH2_DMA1024_PITCH 1024u
#define OSVGPU_CE_PUSH2_DMA1024_LENGTH 1024u
#define OSVGPU_CE_PUSH2_DMA1024_SEMA_CPU 0x480u
#define OSVGPU_CE_PUSH2_DMA1024_SEMA_B 0x00180480u
#define OSVGPU_CE_PUSH2_DMA1024_SEMA_C 0x53515557u
#define OSVGPU_CE_PUSH2_DMA1024_GP0 0x00180400u
#define OSVGPU_CE_PUSH2_DMA1024_GP1 0x00004801u
#define OSVGPU_CE_PUSH2_DMA1024_GPPUT 23u
/* 512 bytes read from the second COPY0 push page itself. Methods
 * start at byte 0x900. The source is GPU VA 0x100180500. The
 * destination is GPU VA 0x100180a00. The host release writes
 * 0x53515558 at byte 0x980. GPFIFO slot 23. GPPut becomes 24. */
#define OSVGPU_CE_PUSH2_SRC512_OFF 0x900u
#define OSVGPU_CE_PUSH2_SRC512_IN_LO 0x00180500u
#define OSVGPU_CE_PUSH2_SRC512_OUT_LO 0x00180a00u
#define OSVGPU_CE_PUSH2_SRC512_DST_CPU 0xa00u
#define OSVGPU_CE_PUSH2_SRC512_PITCH 512u
#define OSVGPU_CE_PUSH2_SRC512_LENGTH 512u
#define OSVGPU_CE_PUSH2_SRC512_SEMA_CPU 0x980u
#define OSVGPU_CE_PUSH2_SRC512_SEMA_B 0x00180980u
#define OSVGPU_CE_PUSH2_SRC512_SEMA_C 0x53515558u
#define OSVGPU_CE_PUSH2_SRC512_GP0 0x00180900u
#define OSVGPU_CE_PUSH2_SRC512_GP1 0x00004801u
#define OSVGPU_CE_PUSH2_SRC512_GPPUT 24u
/* 256 bytes read from the readback on the second COPY0 push page.
 * Methods start at byte 0xc00. The source is GPU VA 0x100180a00.
 * The destination is GPU VA 0x100180d00. The host release writes
 * 0x53515559 at byte 0xc80. GPFIFO slot 24. GPPut becomes 25. */
#define OSVGPU_CE_PUSH2_SRC256_OFF 0xc00u
#define OSVGPU_CE_PUSH2_SRC256_IN_LO 0x00180a00u
#define OSVGPU_CE_PUSH2_SRC256_OUT_LO 0x00180d00u
#define OSVGPU_CE_PUSH2_SRC256_DST_CPU 0xd00u
#define OSVGPU_CE_PUSH2_SRC256_PITCH 256u
#define OSVGPU_CE_PUSH2_SRC256_LENGTH 256u
#define OSVGPU_CE_PUSH2_SRC256_SEMA_CPU 0xc80u
#define OSVGPU_CE_PUSH2_SRC256_SEMA_B 0x00180c80u
#define OSVGPU_CE_PUSH2_SRC256_SEMA_C 0x53515559u
#define OSVGPU_CE_PUSH2_SRC256_GP0 0x00180c00u
#define OSVGPU_CE_PUSH2_SRC256_GP1 0x00004801u
#define OSVGPU_CE_PUSH2_SRC256_GPPUT 25u
/* 256 bytes that fill the second COPY0 push page. Methods start
 * at byte 0xe00. The source is GPU VA 0x100180d00. The destination
 * is GPU VA 0x100180f00. The host release writes 0x5351555a at
 * byte 0xe80. GPFIFO slot 25. GPPut becomes 26. */
#define OSVGPU_CE_PUSH2_TAIL_OFF 0xe00u
#define OSVGPU_CE_PUSH2_TAIL_IN_LO 0x00180d00u
#define OSVGPU_CE_PUSH2_TAIL_OUT_LO 0x00180f00u
#define OSVGPU_CE_PUSH2_TAIL_DST_CPU 0xf00u
#define OSVGPU_CE_PUSH2_TAIL_PITCH 256u
#define OSVGPU_CE_PUSH2_TAIL_LENGTH 256u
#define OSVGPU_CE_PUSH2_TAIL_SEMA_CPU 0xe80u
#define OSVGPU_CE_PUSH2_TAIL_SEMA_B 0x00180e80u
#define OSVGPU_CE_PUSH2_TAIL_SEMA_C 0x5351555au
#define OSVGPU_CE_PUSH2_TAIL_GP0 0x00180e00u
#define OSVGPU_CE_PUSH2_TAIL_GP1 0x00004801u
#define OSVGPU_CE_PUSH2_TAIL_GPPUT 26u
#define OSVGPU_MAP_DMA_PAYLOAD 0x38u
#define OSVGPU_MAP_DMA_MESSAGE (OSVGPU_RPC_HEADER_BYTES + OSVGPU_MAP_DMA_PAYLOAD)

/* Function 9 ALLOC_OBJECT, class KEPLER_CHANNEL_GROUP_A. Same 0x70
 * envelope as the VA space. Class 0xa06c in _nv009217vgpu lands at
 * file 0x77eb0. That copy allocates 0x14 bytes and writes guest
 * param +0 to RM hObjectError, param +4 to RM hVASpace, and param +8
 * to RM engineType. The ECC slot at RM +4 stays 0. engineType 0 is
 * rejected on this GPU with NV_ERR_INVALID_ARGUMENT (0x1f). Graphics
 * is 1. param_len stays 0xc. A zero param_len skips the copy and the
 * class arm then dereferences a null parameter block. */
#define OSVGPU_KEPLER_CHANNEL_GROUP_A 0xa06cu
#define OSVGPU_TSG_H_OBJECT 0xc1d70001u
#define OSVGPU_TSG_PARAM_LEN 0xcu
#define OSVGPU_ENGINE_TYPE_GRAPHICS 1u
/* NV2080_ENGINE_TYPE_COPY0. A copy class cannot be allocated on the
 * graphics channel group. This is a second group. */
#define OSVGPU_ENGINE_TYPE_COPY0 9u
#define OSVGPU_CE_TSG_H_OBJECT 0xc1d70002u

/* Third channel group, engine type NVENC0. The plugin's class classifier
 * (file 0x90a28) returns 0x1b plus the engine instance for the video
 * encoder classes, the same way it returns 9 plus the instance for copy.
 * NV2080_ENGINE_TYPE_NVENC0 is 0x1b in the R535 headers. */
#define OSVGPU_ENGINE_TYPE_NVENC0 0x1bu
#define OSVGPU_NVENC_TSG_H_OBJECT 0xc1d70003u
#define OSVGPU_NVENC_CHANNEL_H_OBJECT 0xc1d50003u
#define OSVGPU_NVENC_USERD_H_MEMORY 0xc1e30001u
#define OSVGPU_NVENC_GPFIFO_H_MEMORY 0xc1e30002u
#define OSVGPU_NVENC_PUSH_H_MEMORY 0xc1e30003u
#define OSVGPU_NVENC_GPFIFO_VIRT_H_MEMORY 0xc1e90001u
#define OSVGPU_NVENC_PUSH_VIRT_H_MEMORY 0xc1e90002u

/* Function 9 ALLOC_OBJECT, class NVC9B7_VIDEO_ENCODER, on the NVENC0
 * channel. The copier at file 0x786d0 rewrites 0xc9b7 to 0xd0b7 and the
 * arm at file 0x77828 asks for 0xc bytes and copies three dwords
 * unchanged: NV_MSENC_ALLOCATION_PARAMETERS size,
 * prohibitMultipleInstances and engineInstance. */
#define OSVGPU_NVC9B7_VIDEO_ENCODER 0xc9b7u
#define OSVGPU_NVENC_H_OBJECT 0xc1df0001u
#define OSVGPU_NVENC_PARAM_LEN 0xcu

/* Private Ada compute channel. It shares the graphics TSG/context-share
 * engine lifecycle but owns separate USERD, GPFIFO, push, and class handles. */
#define OSVGPU_COMPUTE_CHANNEL_H_OBJECT 0xc1d50004u
/* Fixed compute pages use the remaining IDs below the runtime resource range. */
#define OSVGPU_COMPUTE_USERD_H_MEMORY 0xc1d3001du
#define OSVGPU_COMPUTE_LEGACY_USERD_H_MEMORY 0xc1d30020u
/* The shared channel's GPFIFO and push pages without SPIR-V compute. */
#define OSVGPU_COMPUTE_LEGACY_GPFIFO_H_MEMORY 0xc1d30021u
#define OSVGPU_COMPUTE_LEGACY_PUSH_H_MEMORY 0xc1d30022u
#define OSVGPU_COMPUTE_GPFIFO_H_MEMORY 0xc1d3001eu
#define OSVGPU_COMPUTE_PUSH_H_MEMORY 0xc1d3001fu
#define OSVGPU_COMPUTE_GPFIFO_VIRT_H_MEMORY 0xc1d9001bu
#define OSVGPU_COMPUTE_PUSH_VIRT_H_MEMORY 0xc1d9001cu
#define OSVGPU_COMPUTE_CLASS_H_OBJECT 0xc1db0002u
/* The screen capture's compute channel (card #324): another channel in the
 * graphics TSG and context share, as the shared compute channel is, with its own
 * channel and class objects, USERD, GPFIFO and push memory, and their virtual
 * reservations. A family of its own: runtime resources take 0xc1d30000 and
 * 0xc1d90000 values from 0x21 up. With the switch below, the four compute
 * encoders take either the shared channel's fixed handles or these, never a
 * mixture. */
#define OSVGPU_CAPTURE_CHANNEL_H_OBJECT 0xc1de0001u
#define OSVGPU_CAPTURE_CLASS_H_OBJECT 0xc1de0002u
#define OSVGPU_CAPTURE_USERD_H_MEMORY 0xc1de0003u
#define OSVGPU_CAPTURE_GPFIFO_H_MEMORY 0xc1de0004u
#define OSVGPU_CAPTURE_PUSH_H_MEMORY 0xc1de0005u
#define OSVGPU_CAPTURE_GPFIFO_VIRT_H_MEMORY 0xc1de0006u
#define OSVGPU_CAPTURE_PUSH_VIRT_H_MEMORY 0xc1de0007u
/* The four compute encoders take the capture channel's handles only in builds
 * with this. */
#ifndef OSVGPU_INTERNAL_SCREEN_CAPTURE
#define OSVGPU_INTERNAL_SCREEN_CAPTURE 0
#endif
/* Probe on the NVENC0 channel: a host semaphore release, SET_OBJECT of
 * the encoder class on subchannel 4, then a second release. Both markers
 * land in the push page, clear of the methods at byte 0. */
#define OSVGPU_NVENC_PROBE_DWORDS 12u
#define OSVGPU_NVENC_PROBE_SEMA0_OFF 0x100u
#define OSVGPU_NVENC_PROBE_SEMA1_OFF 0x104u
#define OSVGPU_NVENC_PROBE_SEMA0 0x4e564531u
#define OSVGPU_NVENC_PROBE_SEMA1 0x4e564532u
#define OSVGPU_NVENC_SET_OBJECT_HDR 0x20018000u

/* Function 9 ALLOC_OBJECT, class FERMI_CONTEXT_SHARE_A. Same 0x70
 * envelope. _nv009217vgpu reaches file 0x77ae0 for class 0x9067.
 * That copy allocates 0xc bytes and writes guest param +0, +4, and +8
 * straight into the RM block. Those are hVASpace, flags, and subctxId.
 * The parent is the channel group: RM rejects any other parent before
 * it reads the block. Flags 0 is the synchronous subcontext. */
#define OSVGPU_FERMI_CONTEXT_SHARE_A 0x9067u
#define OSVGPU_CTXSHARE_H_OBJECT 0xc1d80001u
#define OSVGPU_CTXSHARE_PARAM_LEN 0xcu

/* Function 6 ALLOC_CHANNEL_DMA. Body file 0xa0bf0 accepts only length
 * 0x118. Class 0xc56f is in the accepted list. gpFifoEntries at
 * payload +0x28 must be a nonzero power of two. The parent is the
 * channel group. gpFifoOffset is the GPU address of the mapped
 * GPFIFO. Payload +0x48 is the engine type; the helper at 0x6ba30
 * leaves 1 unchanged. Payload +0x38 is hUserdMemory. Payload +0x30
 * is hContextShare. Payload +0x34 stays 0. Flags bit 6 delays
 * scheduling. Payload +0x4c stays 0 so the ECC lookup is skipped. */
#define OSVGPU_AMPERE_CHANNEL_GPFIFO_A 0xc56fu
#define OSVGPU_CHANNEL_H_OBJECT 0xc1d50001u
/* Channel under the COPY0 group. Not the graphics channel. */
#define OSVGPU_CE_CHANNEL_H_OBJECT 0xc1d50002u
#define OSVGPU_NOTIFIER_H_CTX 0xc1d40001u
#define OSVGPU_CHANNEL_ENTRIES 0x200u
#define OSVGPU_CHANNEL_FLAGS 0x40u
#define OSVGPU_CHANNEL_PAYLOAD 0xf8u
#define OSVGPU_CHANNEL_MESSAGE (OSVGPU_RPC_HEADER_BYTES + OSVGPU_CHANNEL_PAYLOAD)

/* Function 97 CTRL_GPFIFO_SCHEDULE. For guest version 0x23050000 the
 * filler stores file 0xa7190 at object+0x320, and the RPC switch calls
 * that slot for function 97. The handler accepts only length 0x30.
 * Payload +0 is hClient, +4 is hObject, +8 is the RM command, and +0xc
 * is one bEnable byte. It copies that byte into a 2-byte RM block whose
 * second byte stays 0, then issues the control with size 2. Command
 * 0xa06f0103 is the channel schedule. Any other command returns 0x1f.
 * A length other than 0x30 returns 0xff100002 before the lookup. */
#define OSVGPU_CTRL_CMD_GPFIFO_SCHEDULE 0xa06f0103u
#define OSVGPU_SCHEDULE_PAYLOAD 0x10u
#define OSVGPU_SCHEDULE_MESSAGE (OSVGPU_RPC_HEADER_BYTES + OSVGPU_SCHEDULE_PAYLOAD)

/* Function 186 CTRL_GPFIFO_GET_WORK_SUBMIT_TOKEN. For guest version
 * 0x23050000 the filler reaches file 0x152954 and stores 0xc01a0 at
 * object+0x420. The RPC switch calls that slot. The handler requires
 * length at least 0x2c. Payload +0 is hClient, +4 is hObject, and +8
 * is the token the host writes back. There is no command dword. The
 * looked-up object must have type 4, which function 6 stores on the
 * channel. The RM command issued inside the handler is 0xc36f0108
 * with a 4-byte token. */
#define OSVGPU_TOKEN_PAYLOAD 0x0cu
#define OSVGPU_TOKEN_MESSAGE (OSVGPU_RPC_HEADER_BYTES + OSVGPU_TOKEN_PAYLOAD)

/* One host semaphore release on the scheduled channel. The pushbuffer
 * GPU VA is 0x100040000. The release writes SEMAPHOREC to GPU VA
 * 0x100040100, which is byte 0x100 of that same page. The GPFIFO entry
 * covers the five dwords. GPPut is the entry index, not a byte offset.
 * The usermode doorbell is BAR0 0xbb0090. The value written there is
 * the token function 186 returned. */
#define OSVGPU_HOST_SEMA_DWORDS 5u
#define OSVGPU_GPFIFO_MAX_DWORDS 0x000fffffu
#define OSVGPU_GPFIFO_GPU_VA_LIMIT 0x0000010000000000ull
#define OSVGPU_NV9097_CLEAR_MME_DWORDS 45u
/* First address payload dword of SET_COLOR_TARGET_A. */
#define OSVGPU_NV9097_CLEAR_ADDRESS_DWORD (10u + OSVGPU_NV9097_CLEAR_MME_DWORDS)
#define OSVGPU_NV9097_DIAGNOSTIC_MME_DWORDS 9u
#define OSVGPU_NV9097_CLEAR_DWORDS 110u
#define OSVGPU_NV9097_PROBE_DWORDS \
    (OSVGPU_NV9097_CLEAR_DWORDS + OSVGPU_NV9097_REPORT_DWORDS)
#define OSVGPU_NV9097_CLASS_PROBE_DWORDS 11u
#define OSVGPU_NV9097_MME_LOAD_PROBE_DWORDS \
    (2u + 3u + 2u + OSVGPU_NV9097_DIAGNOSTIC_MME_DWORDS + 2u + \
     OSVGPU_NV9097_REPORT_DWORDS)
#define OSVGPU_NV9097_MME_CALL_PROBE_DWORDS \
    (2u + 3u + 2u + OSVGPU_NV9097_DIAGNOSTIC_MME_DWORDS + 3u + \
     OSVGPU_NV9097_REPORT_DWORDS)
#define OSVGPU_NV9097_REPORT_DWORDS 7u
#define OSVGPU_NV9097_REPORT_MARKER 0x53515231u
#define OSVGPU_NV9097_SUBCHANNEL 0u
#define OSVGPU_GPFIFO_LENGTH_SHIFT 10u
#define OSVGPU_HOST_SEMA_HDR 0x20040004u
#define OSVGPU_HOST_SEMA_A 0x00000001u
#define OSVGPU_HOST_SEMA_B 0x00040100u
#define OSVGPU_HOST_SEMA_C 0x53515531u
#define OSVGPU_HOST_SEMA_D 0x01100002u
#define OSVGPU_HOST_GP_ENTRY0 0x00040000u
#define OSVGPU_HOST_GP_ENTRY1 0x00001401u
#define OSVGPU_HOST_SEMA_GPU_VA 0x0000000100040000ull
#define OSVGPU_HOST_GPPUT 1u
#define OSVGPU_WORK_TOKEN 0x58u
/* Function 186 returned this token for channel 0xc1d50002. It is not
 * written to the usermode doorbell by the pushbuffer alloc. */
#define OSVGPU_CE_WORK_TOKEN 0x59u
#define OSVGPU_USERMODE_DOORBELL 0x00bb0090u
#define OSVGPU_USERD_GPGET_OFF 0x88u
#define OSVGPU_USERD_GPPUT_OFF 0x8cu
#define OSVGPU_SEMA_CPU_OFF 0x100u
/* The shared graphics push page reserves 0xe40 bytes for commands. Completion
 * data/commands follow at 0xe40/0xe60, inside the same 4 KiB mapping. */
#define OSVGPU_GRAPHICS_SEMA_CPU_OFF 0xe40u

/* Second release on the same channel. Methods sit at pushbuffer byte
 * 0x20 (GPU VA 0x100040020). The payload is written to GPU VA
 * 0x100040200, byte 0x200 of the same page. GPFIFO slot 1 is the next
 * 8 bytes after the first entry. GPPut becomes 2. The first release
 * at byte 0x100 and GPFIFO slot 0 stay where they are. */
#define OSVGPU_HOST_SEMA2_OFF 0x20u
#define OSVGPU_HOST_SEMA2_B 0x00040200u
#define OSVGPU_HOST_SEMA2_C 0x53515532u
#define OSVGPU_HOST_SEMA2_CPU 0x200u
#define OSVGPU_HOST_GP2_ENTRY0 0x00040020u
#define OSVGPU_HOST_GP2_ENTRY1 0x00001401u
#define OSVGPU_HOST_SEMA2_GPU_VA 0x0000000100040020ull
#define OSVGPU_HOST_GPPUT2 2u

/* Function 9 ALLOC_OBJECT, class KEPLER_INLINE_TO_MEMORY_B. The
 * engine classifier at file 0x90779 returns engine type 1 for this
 * class, the same graphics engine as the channel. param_len 0 skips
 * the class copier at file 0xc1d5f. The RM wrapper at file 0x2214a0
 * then takes the null-parameter ioctl instead of dereferencing a
 * block. The parent is the channel. */
#define OSVGPU_KEPLER_INLINE_TO_MEMORY_B 0xa140u
#define OSVGPU_I2M_H_OBJECT 0xc1da0001u
#define OSVGPU_I2M_PARAM_LEN 0u

/* Function 9 ALLOC_OBJECT, class ADA_A. The copier remaps 0xc997 to
 * 0xc197 and at file 0x77788 writes a 16-byte block from the guest
 * parameters. That block is NV_GR_ALLOCATION_PARAMETERS: version 2,
 * flags 0, size 0x10, caps 0. The parent is the channel. */
#define OSVGPU_ADA_A 0xc997u
#define OSVGPU_ADA_COMPUTE_A 0xc9c0u
#define OSVGPU_GR_H_OBJECT 0xc1db0001u
#define OSVGPU_GR_VERSION 2u
#define OSVGPU_GR_PARAM_LEN 0x10u
#define OSVGPU_GR_PARAM_SIZE 0x10u

/* Function 9 ALLOC_OBJECT, class AMPERE_DMA_COPY_B, on the COPY0
 * channel. The parameter copier entered at file 0x78100 rewrites
 * 0xc7b5 to 0xc0b5 and at file 0x77890 asks for 8 bytes. Those two
 * dwords are version and engineInstance. File 0xc2aff reads them:
 * version 1 subtracts 9 from engineInstance, any other version keeps
 * it. Version 0 and engineInstance 0 name COPY0. param_len 0 skips
 * the copier at file 0xc1d5f and that arm then dereferences a null
 * block. The parent is channel 0xc1d50002, not the graphics channel
 * and not either channel group. */
#define OSVGPU_AMPERE_DMA_COPY_B 0xc7b5u
#define OSVGPU_CE_COPY_H_OBJECT 0xc1dc0001u
#define OSVGPU_CE_COPY_PARAM_LEN 8u
#define OSVGPU_CE_COPY_VERSION 0u
#define OSVGPU_CE_COPY_ENGINE 0u

/* One host semaphore release on the COPY0 channel. Methods sit at
 * GPU VA 0x1000c0000. The release writes SEMAPHOREC to GPU VA
 * 0x1000c0100, byte 0x100 of that page. The GPFIFO entry covers the
 * five dwords. GPPut becomes 1. The doorbell value is token 0x59. */
#define OSVGPU_CE_SEMA_A 0x00000001u
#define OSVGPU_CE_SEMA_B 0x000c0100u
#define OSVGPU_CE_SEMA_C 0x53515541u
#define OSVGPU_CE_SEMA_CPU 0x100u
#define OSVGPU_CE_GP_ENTRY0 0x000c0000u
#define OSVGPU_CE_GP_ENTRY1 0x00001401u
#define OSVGPU_CE_GPPUT 1u

/* One AMPERE_DMA_COPY_B method sequence on COPY0 GPFIFO slot 1.
 * Methods start at byte 0x40 of the push page (GPU VA 0x1000c0040),
 * after the host semaphore at byte 0 and clear of the payload at
 * byte 0x100. NVC56F incrementing packets use opcode 1 in bits 31:29,
 * the dword count in bits 28:16, the subchannel in bits 15:13, and the
 * method byte offset shifted right by 2 in bits 11:0. Subchannel 4 is
 * the subchannel the plugin writes at file 0x177e13 (header 0x20018000).
 * SET_OBJECT data is NVC56F_SET_OBJECT_NVCLASS, the class id 0xc7b5.
 * The R535 GetClassEngineID path used by control 0xa06f0101 stores only
 * that class field. The RM object handle stays 0xc1dc0001 and is not
 * the method data. The eight dwords at method 0x400 are
 * OFFSET_IN_UPPER/LOWER, OFFSET_OUT_UPPER/LOWER, PITCH_IN, PITCH_OUT,
 * LINE_LENGTH_IN, and LINE_COUNT. Source is the semaphore payload at
 * GPU VA 0x1000c0100. Destination is GPU VA 0x1000c0200, byte 0x200.
 * LAUNCH_DMA is method 0x300. Its data is transfer type PIPELINED,
 * flush enabled, and both layouts PITCH. A host release with the same
 * semaphore D word then writes 0x53515542 at byte 0x300. The copy is
 * done only when byte 0x200 holds 0x53515541. GPPut becomes 2. */
#define OSVGPU_CE_DMA_DWORDS 18u
#define OSVGPU_CE_DMA_OFF 0x40u
#define OSVGPU_CE_DMA_SET_HDR 0x20018000u
#define OSVGPU_CE_DMA_SET_DATA 0x0000c7b5u
#define OSVGPU_CE_DMA_OFF_HDR 0x20088100u
#define OSVGPU_CE_DMA_IN_HI 0x00000001u
#define OSVGPU_CE_DMA_IN_LO 0x000c0100u
#define OSVGPU_CE_DMA_OUT_HI 0x00000001u
#define OSVGPU_CE_DMA_OUT_LO 0x000c0200u
#define OSVGPU_CE_DMA_PITCH 4u
#define OSVGPU_CE_DMA_LENGTH 4u
#define OSVGPU_CE_DMA_LINES 1u
#define OSVGPU_CE_DMA_LAUNCH_HDR 0x200180c0u
#define OSVGPU_CE_DMA_LAUNCH 0x00000185u
#define OSVGPU_CE_DMA_DST_CPU 0x200u
#define OSVGPU_CE_DMA_SEMA_CPU 0x300u
#define OSVGPU_CE_DMA_SEMA_B 0x000c0300u
#define OSVGPU_CE_DMA_SEMA_C 0x53515542u
#define OSVGPU_CE_DMA_GP0 0x000c0040u
#define OSVGPU_CE_DMA_GP1 0x00004801u
#define OSVGPU_CE_DMA_GPPUT 2u

/* A second 4-byte copy on COPY0 GPFIFO slot 2. Methods start at
 * byte 0x88, after the first copy's 18 dwords. The source is the
 * dword the first copy wrote at byte 0x200. The destination is byte
 * 0x380. The host release writes 0x53515543 at byte 0x180. GPPut
 * becomes 3. The same subchannel-4 headers are used again. */
#define OSVGPU_CE_DMA2_OFF 0x88u
#define OSVGPU_CE_DMA2_IN_LO 0x000c0200u
#define OSVGPU_CE_DMA2_OUT_LO 0x000c0380u
#define OSVGPU_CE_DMA2_DST_CPU 0x380u
#define OSVGPU_CE_DMA2_SEMA_CPU 0x180u
#define OSVGPU_CE_DMA2_SEMA_B 0x000c0180u
#define OSVGPU_CE_DMA2_SEMA_C 0x53515543u
#define OSVGPU_CE_DMA2_GP0 0x000c0088u
#define OSVGPU_CE_DMA2_GP1 0x00004801u
#define OSVGPU_CE_DMA2_GPPUT 3u

/* A 4-byte copy on COPY0 GPFIFO slot 3. Methods start at byte
 * 0x400, after every earlier payload. The source is byte 0x200.
 * The destination is GPU VA 0x100100000, byte 0 of PFN 0x27fe38.
 * The host release writes 0x53515544 at byte 0x480. GPPut becomes 4. */
#define OSVGPU_CE_DMA3_OFF 0x400u
#define OSVGPU_CE_DMA3_IN_LO 0x000c0200u
#define OSVGPU_CE_DMA3_OUT_LO 0x00100000u
#define OSVGPU_CE_DMA3_SEMA_CPU 0x480u
#define OSVGPU_CE_DMA3_SEMA_B 0x000c0480u
#define OSVGPU_CE_DMA3_SEMA_C 0x53515544u
#define OSVGPU_CE_DMA3_GP0 0x000c0400u
#define OSVGPU_CE_DMA3_GP1 0x00004801u
#define OSVGPU_CE_DMA3_GPPUT 4u

/* A 4-byte copy on COPY0 GPFIFO slot 4. Methods start at byte
 * 0x4c0, after the slot-3 methods and the host word at byte 0x480.
 * The source is that host word, 0x53515544. The destination is GPU
 * VA 0x100100004, byte 4 of PFN 0x27fe38. The host release writes
 * 0x53515545 at byte 0x540. GPPut becomes 5. */
#define OSVGPU_CE_DMA4_OFF 0x4c0u
#define OSVGPU_CE_DMA4_IN_LO 0x000c0480u
#define OSVGPU_CE_DMA4_OUT_LO 0x00100004u
#define OSVGPU_CE_DMA4_DST_CPU 4u
#define OSVGPU_CE_DMA4_SEMA_CPU 0x540u
#define OSVGPU_CE_DMA4_SEMA_B 0x000c0540u
#define OSVGPU_CE_DMA4_SEMA_C 0x53515545u
#define OSVGPU_CE_DMA4_GP0 0x000c04c0u
#define OSVGPU_CE_DMA4_GP1 0x00004801u
#define OSVGPU_CE_DMA4_GPPUT 5u

/* A 4-byte copy on COPY0 GPFIFO slot 5. Methods start at byte
 * 0x580, after the slot-4 methods and the host word at byte 0x540.
 * The source is that host word, 0x53515545. The destination is GPU
 * VA 0x100100008, byte 8 of PFN 0x27fe38. The host release writes
 * 0x53515546 at byte 0x600. GPPut becomes 6. */
#define OSVGPU_CE_DMA5_OFF 0x580u
#define OSVGPU_CE_DMA5_IN_LO 0x000c0540u
#define OSVGPU_CE_DMA5_OUT_LO 0x00100008u
#define OSVGPU_CE_DMA5_DST_CPU 8u
#define OSVGPU_CE_DMA5_SEMA_CPU 0x600u
#define OSVGPU_CE_DMA5_SEMA_B 0x000c0600u
#define OSVGPU_CE_DMA5_SEMA_C 0x53515546u
#define OSVGPU_CE_DMA5_GP0 0x000c0580u
#define OSVGPU_CE_DMA5_GP1 0x00004801u
#define OSVGPU_CE_DMA5_GPPUT 6u

/* A 4-byte copy on COPY0 GPFIFO slot 6. Methods start at byte
 * 0x640, after the slot-5 methods and the host word at byte 0x600.
 * The source is that host word, 0x53515546. The destination is GPU
 * VA 0x10010000c, byte 12 of PFN 0x27fe38. The host release writes
 * 0x53515547 at byte 0x6c0. GPPut becomes 7. */
#define OSVGPU_CE_DMA6_OFF 0x640u
#define OSVGPU_CE_DMA6_IN_LO 0x000c0600u
#define OSVGPU_CE_DMA6_OUT_LO 0x0010000cu
#define OSVGPU_CE_DMA6_DST_CPU 12u
#define OSVGPU_CE_DMA6_SEMA_CPU 0x6c0u
#define OSVGPU_CE_DMA6_SEMA_B 0x000c06c0u
#define OSVGPU_CE_DMA6_SEMA_C 0x53515547u
#define OSVGPU_CE_DMA6_GP0 0x000c0640u
#define OSVGPU_CE_DMA6_GP1 0x00004801u
#define OSVGPU_CE_DMA6_GPPUT 7u

/* A 4-byte copy on COPY0 GPFIFO slot 7. Methods start at byte
 * 0x700, after the slot-6 methods and the host word at byte 0x6c0.
 * The source is that host word, 0x53515547. The destination is GPU
 * VA 0x100100010, byte 16 of PFN 0x27fe38. The host release writes
 * 0x53515548 at byte 0x780. GPPut becomes 8. */
#define OSVGPU_CE_DMA7_OFF 0x700u
#define OSVGPU_CE_DMA7_IN_LO 0x000c06c0u
#define OSVGPU_CE_DMA7_OUT_LO 0x00100010u
#define OSVGPU_CE_DMA7_DST_CPU 16u
#define OSVGPU_CE_DMA7_SEMA_CPU 0x780u
#define OSVGPU_CE_DMA7_SEMA_B 0x000c0780u
#define OSVGPU_CE_DMA7_SEMA_C 0x53515548u
#define OSVGPU_CE_DMA7_GP0 0x000c0700u
#define OSVGPU_CE_DMA7_GP1 0x00004801u
#define OSVGPU_CE_DMA7_GPPUT 8u

/* A 4-byte copy on COPY0 GPFIFO slot 8. Methods start at byte
 * 0x7c0, after the slot-7 methods and the host word at byte 0x780.
 * The source is that host word, 0x53515548. The destination is GPU
 * VA 0x100100014, byte 20 of PFN 0x27fe38. The host release writes
 * 0x53515549 at byte 0x840. GPPut becomes 9. */
#define OSVGPU_CE_DMA8_OFF 0x7c0u
#define OSVGPU_CE_DMA8_IN_LO 0x000c0780u
#define OSVGPU_CE_DMA8_OUT_LO 0x00100014u
#define OSVGPU_CE_DMA8_DST_CPU 20u
#define OSVGPU_CE_DMA8_SEMA_CPU 0x840u
#define OSVGPU_CE_DMA8_SEMA_B 0x000c0840u
#define OSVGPU_CE_DMA8_SEMA_C 0x53515549u
#define OSVGPU_CE_DMA8_GP0 0x000c07c0u
#define OSVGPU_CE_DMA8_GP1 0x00004801u
#define OSVGPU_CE_DMA8_GPPUT 9u

/* A 16-byte copy on COPY0 GPFIFO slot 9. Methods start at byte
 * 0x880, after the slot-8 methods and the host word at byte 0x840.
 * The source is GPU VA 0x100100000. The destination is GPU VA
 * 0x100100020, byte 32 of the same page. The host release writes
 * 0x5351554a at byte 0x900. GPPut becomes 10. */
#define OSVGPU_CE_DMA9_OFF 0x880u
#define OSVGPU_CE_DMA9_IN_LO 0x00100000u
#define OSVGPU_CE_DMA9_OUT_LO 0x00100020u
#define OSVGPU_CE_DMA9_LENGTH 16u
#define OSVGPU_CE_DMA9_DST_CPU 32u
#define OSVGPU_CE_DMA9_SEMA_CPU 0x900u
#define OSVGPU_CE_DMA9_SEMA_B 0x000c0900u
#define OSVGPU_CE_DMA9_SEMA_C 0x5351554au
#define OSVGPU_CE_DMA9_GP0 0x000c0880u
#define OSVGPU_CE_DMA9_GP1 0x00004801u
#define OSVGPU_CE_DMA9_GPPUT 10u

/* A 16-byte copy on COPY0 GPFIFO slot 10. Methods start at byte
 * 0x940. The source is GPU VA 0x100100020. The destination is GPU
 * VA 0x100100040. The host release writes 0x5351554b at byte 0x9c0.
 * GPPut becomes 11. */
#define OSVGPU_CE_DMA10_OFF 0x940u
#define OSVGPU_CE_DMA10_IN_LO 0x00100020u
#define OSVGPU_CE_DMA10_OUT_LO 0x00100040u
#define OSVGPU_CE_DMA10_DST_CPU 64u
#define OSVGPU_CE_DMA10_SEMA_CPU 0x9c0u
#define OSVGPU_CE_DMA10_SEMA_B 0x000c09c0u
#define OSVGPU_CE_DMA10_SEMA_C 0x5351554bu
#define OSVGPU_CE_DMA10_GP0 0x000c0940u
#define OSVGPU_CE_DMA10_GP1 0x00004801u
#define OSVGPU_CE_DMA10_GPPUT 11u

/* A 16-byte copy on COPY0 GPFIFO slot 11. Methods start at byte
 * 0xa00. The source is GPU VA 0x100100040. The destination is GPU
 * VA 0x100100060. The host release writes 0x5351554c at byte 0xa80.
 * GPPut becomes 12. */
#define OSVGPU_CE_DMA11_OFF 0xa00u
#define OSVGPU_CE_DMA11_IN_LO 0x00100040u
#define OSVGPU_CE_DMA11_OUT_LO 0x00100060u
#define OSVGPU_CE_DMA11_DST_CPU 96u
#define OSVGPU_CE_DMA11_SEMA_CPU 0xa80u
#define OSVGPU_CE_DMA11_SEMA_B 0x000c0a80u
#define OSVGPU_CE_DMA11_SEMA_C 0x5351554cu
#define OSVGPU_CE_DMA11_GP0 0x000c0a00u
#define OSVGPU_CE_DMA11_GP1 0x00004801u
#define OSVGPU_CE_DMA11_GPPUT 12u

/* A 16-byte copy on COPY0 GPFIFO slot 12. Methods start at byte
 * 0xac0. The source is GPU VA 0x100100060. The destination is GPU
 * VA 0x100100080. The host release writes 0x5351554d at byte 0xb40.
 * GPPut becomes 13. */
#define OSVGPU_CE_DMA12_OFF 0xac0u
#define OSVGPU_CE_DMA12_IN_LO 0x00100060u
#define OSVGPU_CE_DMA12_OUT_LO 0x00100080u
#define OSVGPU_CE_DMA12_DST_CPU 128u
#define OSVGPU_CE_DMA12_SEMA_CPU 0xb40u
#define OSVGPU_CE_DMA12_SEMA_B 0x000c0b40u
#define OSVGPU_CE_DMA12_SEMA_C 0x5351554du
#define OSVGPU_CE_DMA12_GP0 0x000c0ac0u
#define OSVGPU_CE_DMA12_GP1 0x00004801u
#define OSVGPU_CE_DMA12_GPPUT 13u

/* A 64-byte copy on COPY0 GPFIFO slot 13. Methods start at byte
 * 0xb80. Line length and both pitches are 64. The source is GPU VA
 * 0x100100000. The destination is GPU VA 0x1001000a0. The host
 * release writes 0x5351554e at byte 0xc00. GPPut becomes 14. */
#define OSVGPU_CE_DMA13_OFF 0xb80u
#define OSVGPU_CE_DMA13_IN_LO 0x00100000u
#define OSVGPU_CE_DMA13_OUT_LO 0x001000a0u
#define OSVGPU_CE_DMA13_PITCH 64u
#define OSVGPU_CE_DMA13_LENGTH 64u
#define OSVGPU_CE_DMA13_DST_CPU 160u
#define OSVGPU_CE_DMA13_SEMA_CPU 0xc00u
#define OSVGPU_CE_DMA13_SEMA_B 0x000c0c00u
#define OSVGPU_CE_DMA13_SEMA_C 0x5351554eu
#define OSVGPU_CE_DMA13_GP0 0x000c0b80u
#define OSVGPU_CE_DMA13_GP1 0x00004801u
#define OSVGPU_CE_DMA13_GPPUT 14u

/* A 16-byte copy on COPY0 GPFIFO slot 14. Methods start at byte
 * 0xc40. Line length and both pitches are 16. The source is GPU VA
 * 0x100100000. The destination is GPU VA 0x100140000. The host
 * release writes 0x5351554f at byte 0xcc0. GPPut becomes 15. */
#define OSVGPU_CE_DMA14_OFF 0xc40u
#define OSVGPU_CE_DMA14_IN_LO 0x00100000u
#define OSVGPU_CE_DMA14_OUT_LO 0x00140000u
#define OSVGPU_CE_DMA14_PITCH 16u
#define OSVGPU_CE_DMA14_LENGTH 16u
#define OSVGPU_CE_DMA14_SEMA_CPU 0xcc0u
#define OSVGPU_CE_DMA14_SEMA_B 0x000c0cc0u
#define OSVGPU_CE_DMA14_SEMA_C 0x5351554fu
#define OSVGPU_CE_DMA14_GP0 0x000c0c40u
#define OSVGPU_CE_DMA14_GP1 0x00004801u
#define OSVGPU_CE_DMA14_GPPUT 15u

/* A 16-byte copy on COPY0 GPFIFO slot 15. Methods start at byte
 * 0xd00. The source is GPU VA 0x100140000. The destination is GPU
 * VA 0x100100100. The host release writes 0x53515550 at byte 0xd80.
 * GPPut becomes 16. */
#define OSVGPU_CE_DMA15_OFF 0xd00u
#define OSVGPU_CE_DMA15_IN_LO 0x00140000u
#define OSVGPU_CE_DMA15_OUT_LO 0x00100100u
#define OSVGPU_CE_DMA15_DST_CPU 0x100u
#define OSVGPU_CE_DMA15_PITCH 16u
#define OSVGPU_CE_DMA15_LENGTH 16u
#define OSVGPU_CE_DMA15_SEMA_CPU 0xd80u
#define OSVGPU_CE_DMA15_SEMA_B 0x000c0d80u
#define OSVGPU_CE_DMA15_SEMA_C 0x53515550u
#define OSVGPU_CE_DMA15_GP0 0x000c0d00u
#define OSVGPU_CE_DMA15_GP1 0x00004801u
#define OSVGPU_CE_DMA15_GPPUT 16u

/* A 256-byte copy on COPY0 GPFIFO slot 16. Methods start at byte
 * 0xdc0. Line length and both pitches are 256. The source is GPU
 * VA 0x100100000. The destination is GPU VA 0x100140100. The host
 * release writes 0x53515551 at byte 0xe40. GPPut becomes 17. */
#define OSVGPU_CE_DMA16_OFF 0xdc0u
#define OSVGPU_CE_DMA16_IN_LO 0x00100000u
#define OSVGPU_CE_DMA16_OUT_LO 0x00140100u
#define OSVGPU_CE_DMA16_DST_CPU 0x100u
#define OSVGPU_CE_DMA16_PITCH 256u
#define OSVGPU_CE_DMA16_LENGTH 256u
#define OSVGPU_CE_DMA16_SEMA_CPU 0xe40u
#define OSVGPU_CE_DMA16_SEMA_B 0x000c0e40u
#define OSVGPU_CE_DMA16_SEMA_C 0x53515551u
#define OSVGPU_CE_DMA16_GP0 0x000c0dc0u
#define OSVGPU_CE_DMA16_GP1 0x00004801u
#define OSVGPU_CE_DMA16_GPPUT 17u

/* A one-page copy on COPY0 GPFIFO slot 17. Methods start at byte
 * 0xe80. Line length and both pitches are 4096. The source is GPU
 * VA 0x100100000. The destination is GPU VA 0x100140000. The host
 * release writes 0x53515552 at byte 0xf00. GPPut becomes 18. */
#define OSVGPU_CE_DMA17_OFF 0xe80u
#define OSVGPU_CE_DMA17_IN_LO 0x00100000u
#define OSVGPU_CE_DMA17_OUT_LO 0x00140000u
#define OSVGPU_CE_DMA17_PITCH 0x1000u
#define OSVGPU_CE_DMA17_LENGTH 0x1000u
#define OSVGPU_CE_DMA17_SEMA_CPU 0xf00u
#define OSVGPU_CE_DMA17_SEMA_B 0x000c0f00u
#define OSVGPU_CE_DMA17_SEMA_C 0x53515552u
#define OSVGPU_CE_DMA17_GP0 0x000c0e80u
#define OSVGPU_CE_DMA17_GP1 0x00004801u
#define OSVGPU_CE_DMA17_GPPUT 18u

/* One inline copy on GPFIFO slot 2, after the two semaphore releases.
 * Methods start at pushbuffer byte 0x40. Four dwords land at byte
 * 0x300. A host release with wait-for-idle enabled lands at byte
 * 0x380. GPPut becomes 3. */
#define OSVGPU_COPY_DWORDS 19u
#define OSVGPU_COPY_CPU_OFF 0x40u
#define OSVGPU_COPY_DST_CPU 0x300u
#define OSVGPU_COPY_SEMA_CPU 0x380u
#define OSVGPU_COPY_WORD0 0x59504f43u
#define OSVGPU_COPY_WORD1 0x00000010u
#define OSVGPU_COPY_WORD2 0x11223344u
#define OSVGPU_COPY_WORD3 0xa140a140u
#define OSVGPU_COPY_SEMA_B 0x00040380u
#define OSVGPU_COPY_SEMA_C 0x53515533u
#define OSVGPU_COPY_SEMA_D 0x01000002u
#define OSVGPU_COPY_GP0 0x00040040u
#define OSVGPU_COPY_GP1 0x00004c01u
#define OSVGPU_COPY_GPPUT 3u

#define OSVGPU_FN_NOP 0u
#define OSVGPU_FN_SET_GUEST_SYSTEM_INFO 1u
#define OSVGPU_FN_ALLOC_ROOT 2u
#define OSVGPU_FN_ALLOC_MEMORY 4u
#define OSVGPU_FN_ALLOC_CTX_DMA 5u
#define OSVGPU_FN_ALLOC_CHANNEL_DMA 6u
#define OSVGPU_FN_ALLOC_OBJECT 9u
#define OSVGPU_FN_FREE 10u
#define OSVGPU_FN_MAP_MEMORY_DMA 14u
#define OSVGPU_FN_UNMAP_MEMORY_DMA 15u
#define OSVGPU_FN_ALLOC_SUBDEVICE 19u
#define OSVGPU_FN_ALLOC_SHARE_DEVICE 32u
#define OSVGPU_FN_SET_SURFACE_PROPERTIES 45u
#define OSVGPU_FN_CLEANUP_SURFACE 46u
#define OSVGPU_FN_GET_STATIC_INFO 51u
#define OSVGPU_FN_ALLOC_VIRTMEM 52u
#define OSVGPU_FN_SET_PAGE_DIRECTORY 54u

/* Function 15, NVOS47_PARAMETERS_v03_00. The 535.309.01 plugin handler at
 * file 0xe8c80 accepts only payload 0x28 and issues the host unmap ioctl with
 * these fields. There is no length: it removes the whole mapping that starts
 * at dma_offset. */
#define OSVGPU_UNMAP_DMA_PAYLOAD 0x28u
#define OSVGPU_UNMAP_DMA_MESSAGE (OSVGPU_RPC_HEADER_BYTES + OSVGPU_UNMAP_DMA_PAYLOAD)
struct osvgpu_unmap_dma {
    uint32_t h_client, h_device, h_dma, h_memory, flags;
    uint64_t dma_offset;
};
int osvgpu_encode_unmap_dma(uint8_t *dst, size_t dst_bytes,
    const struct osvgpu_unmap_dma *unmap, uint32_t sequence);

/* NVOS32_ALLOC_FLAGS_FIXED_ADDRESS_ALLOCATE: function 52 reserves at the
 * address in payload+0x40, which the plugin copies into the host allocation. */
#define OSVGPU_VIRT_FIXED_ADDRESS 0x00000010u
#define OSVGPU_FN_SET_GUEST_SYSTEM_INFO_EXT 64u
#define OSVGPU_FN_GET_CONSOLIDATED_STATIC_INFO 80u
#define OSVGPU_FN_CTRL_GPFIFO_SCHEDULE 97u
#define OSVGPU_FN_CTRL_GET_WORK_SUBMIT_TOKEN 186u
/* R535 GET_CONSOLIDATED_GR_STATIC_INFO: the GR half of the static info, read
 * like function 80 ({u32 offset, u32 bytes, data}); card #601. */
#define OSVGPU_FN_GET_CONSOLIDATED_GR_STATIC_INFO 156u

typedef struct osvgpu_free_object {
    uint32_t h_client;
    uint32_t h_parent;
    uint32_t h_object;
} osvgpu_free_object;

#define OSVGPU_FREE_PAYLOAD 0x10u
#define OSVGPU_FREE_MESSAGE (OSVGPU_RPC_HEADER_BYTES + OSVGPU_FREE_PAYLOAD)

int osvgpu_encode_free_object(uint8_t *dst, size_t dst_bytes,
                              const osvgpu_free_object *object,
                              uint32_t sequence);

/* Function 10 for a root client: hRoot = hObjectOld = the client. The 535
 * guest RM sends hObjectParent = NV01_NULL_OBJECT (0) for a client, and
 * NvRmFree callers pass the client as its own parent; h_parent must be one of
 * the two. RM frees every object below the client with it (card #393). */
int osvgpu_encode_free_client(uint8_t *dst, size_t dst_bytes, uint32_t h_client,
                              uint32_t h_parent, uint32_t sequence);

/* Function 47, UNLOADING_GUEST_DRIVER, with the payload of NVIDIA's open
 * 535.309.01 rpc_unloading_guest_driver_v1F_07: bInPMTransition and
 * bGc6Entering (one byte each), two bytes of padding, newLevel (32 bits). All
 * zero: the driver is unloading, not changing power state. By static analysis
 * the 535.309.01 plugin's handler (file 0xbbc30) takes exactly this length. */
#define OSVGPU_FN_UNLOADING_GUEST_DRIVER 47u
#define OSVGPU_UNLOADING_PAYLOAD 8u
#define OSVGPU_UNLOADING_MESSAGE (OSVGPU_RPC_HEADER_BYTES + OSVGPU_UNLOADING_PAYLOAD)
int osvgpu_encode_unloading_guest_driver(uint8_t *dst, size_t dst_bytes,
                                         uint32_t sequence);

/* Legacy surface RPC v07_07 and cleanup v03_00. These encode the wire
 * fields only. The caller must establish host backing and ownership. */
#define OSVGPU_SET_SURFACE_MESSAGE (OSVGPU_RPC_HEADER_BYTES + 0x4cu)
#define OSVGPU_CLEANUP_SURFACE_MESSAGE (OSVGPU_RPC_HEADER_BYTES + 0x08u)

typedef struct osvgpu_surface_properties {
    uint32_t h_client;
    uint32_t head_index;
    uint32_t is_primary;
    uint32_t framebuffer_offset;
    uint32_t surface_type;
    uint32_t block_height;
    uint32_t encoded_pitch;
    uint32_t format;
    uint32_t width;
    uint32_t height;
    uint32_t rect_x;
    uint32_t rect_y;
    uint32_t rect_width;
    uint32_t rect_height;
    uint32_t size;
    uint32_t kind;
    uint32_t h_resource_device;
    uint32_t h_resource;
    uint32_t effective_fb_page_size;
} osvgpu_surface_properties;

int osvgpu_encode_set_surface_properties(uint8_t *dst, size_t dst_bytes,
    const osvgpu_surface_properties *surface, uint32_t sequence);
int osvgpu_encode_cleanup_surface(uint8_t *dst, size_t dst_bytes,
    uint32_t head_index, uint32_t blanking_enabled, uint32_t sequence);

#define OSVGPU_STORE_BAR0 1
#define OSVGPU_STORE_RING 2

typedef struct osvgpu_header {
    uint32_t version;
    uint32_t signature;
    uint32_t length;
    uint32_t function;
    uint32_t rpc_result;
    uint32_t rpc_result_private;
    uint32_t sequence;
    uint32_t spare;
} osvgpu_header;

typedef struct osvgpu_guest_info {
    uint32_t vgx_major;
    uint32_t vgx_minor;
    uint32_t changelist;
    const char *driver_version;
    const char *guest_version;
    const char *guest_title;
} osvgpu_guest_info;

typedef struct osvgpu_store {
    int where;
    uint32_t offset;
    uint32_t value;
} osvgpu_store;

int osvgpu_admit_pci(uint16_t vendor, uint16_t device, uint32_t bar0_bytes);

int osvgpu_ring_desc_encode(uint64_t pfn, int in_page, uint32_t *hi, uint32_t *lo);
int osvgpu_ring_desc_decode(uint32_t hi, uint32_t lo, uint64_t *pfn, int *in_page);
uint32_t osvgpu_ring_advance_put(uint32_t put);

void osvgpu_header_write(uint8_t dst[OSVGPU_RPC_HEADER_BYTES],
                         uint32_t function, uint32_t length, uint32_t sequence);
int osvgpu_header_read(const uint8_t *src, size_t src_bytes, osvgpu_header *out);

int osvgpu_encode_guest_info(uint8_t *dst, size_t dst_bytes,
                             const osvgpu_guest_info *info, uint32_t sequence);

typedef struct osvgpu_alloc_root {
    uint32_t h_client;
    uint32_t process_id;
    const char *process_name;
} osvgpu_alloc_root;

int osvgpu_encode_alloc_root(uint8_t *dst, size_t dst_bytes,
                             const osvgpu_alloc_root *root, uint32_t sequence);

typedef struct osvgpu_share_device {
    uint32_t h_client;
    uint32_t h_device;
    uint32_t h_class;
    uint32_t share_client;
    uint32_t h_target_client;
    uint32_t h_target_device;
    uint32_t flags;
    uint64_t va_space_size;
    uint32_t va_mode;
} osvgpu_share_device;

int osvgpu_encode_share_device(uint8_t *dst, size_t dst_bytes,
                               const osvgpu_share_device *dev, uint32_t sequence);

typedef struct osvgpu_subdevice {
    uint32_t subdevice_id;
    uint32_t h_client;
    uint32_t h_device;
    uint32_t h_subdevice;
    uint32_t h_class;
} osvgpu_subdevice;

int osvgpu_encode_subdevice(uint8_t *dst, size_t dst_bytes,
                            const osvgpu_subdevice *sub, uint32_t sequence);

int osvgpu_encode_static_info(uint8_t *dst, size_t dst_bytes, uint32_t sequence);
int osvgpu_encode_fb_profile_query(uint8_t *dst, size_t dst_bytes, uint32_t sequence);
int osvgpu_encode_static_window(uint8_t *dst, size_t dst_bytes, uint32_t function,
                                uint32_t offset, uint32_t bytes, uint32_t sequence);

typedef struct osvgpu_alloc_memory {
    uint32_t h_client;
    uint32_t h_device;
    uint32_t h_memory;
    uint32_t h_class;
    uint32_t flags;
    uint32_t pte_adjust;
    uint32_t format;
    uint64_t length;
    uint32_t page_count;
    uint64_t page_pfn;
} osvgpu_alloc_memory;

int osvgpu_encode_alloc_memory(uint8_t *dst, size_t dst_bytes,
                               const osvgpu_alloc_memory *mem, uint32_t sequence);

/* Legacy PV function 4 keeps header.length at 0x58 and places its PFN list
 * immediately after that header-sized body. The RPC transport copies the full
 * page for function 4, so the list can contain multiple guest PFNs without
 * changing the host-validated message length. */
int osvgpu_encode_alloc_memory_pages(uint8_t *dst, size_t dst_bytes,
                                     const osvgpu_alloc_memory *mem,
                                     const uint64_t *page_pfns,
                                     uint32_t page_count,
                                     uint32_t sequence);

/* Single-level indirection: descriptor length counts root PFNs, while
 * page_count counts backing pages. Each root names a pinned 4 KiB page of
 * 512 little-endian guest PFNs. Keep tables alive until RPC completion. */
int osvgpu_encode_alloc_memory_indirect(uint8_t *dst, size_t dst_bytes,
    const osvgpu_alloc_memory *mem, const uint64_t *table_pfns,
    uint32_t table_count, uint32_t sequence);

/* Function 4 for the COPY0 pushbuffer. The handle is 0xc1d30007.
 * The graphics push page and the COPY0 USERD and GPFIFO pages are
 * rejected. */
int osvgpu_encode_alloc_ce_push(uint8_t *dst, size_t dst_bytes,
                                const osvgpu_alloc_memory *mem, uint32_t sequence);

/* Function 4 for one new system page, handle 0xc1d30008. Rejects
 * every page the COPY0 channel already uses, including 0x27fe39. */
int osvgpu_encode_alloc_ce_dst(uint8_t *dst, size_t dst_bytes,
                               const osvgpu_alloc_memory *mem, uint32_t sequence);

/* Function 4 for a second system page, handle 0xc1d30009. Rejects
 * 0x27fe38 and every page the COPY0 channel already uses. */
int osvgpu_encode_alloc_ce_dst2(uint8_t *dst, size_t dst_bytes,
                                const osvgpu_alloc_memory *mem, uint32_t sequence);

/* Function 4 for a second COPY0 push page, handle 0xc1d3000a.
 * Rejects 0x27fe37 and every page the earlier allocators reject. */
int osvgpu_encode_alloc_ce_push2(uint8_t *dst, size_t dst_bytes,
                                 const osvgpu_alloc_memory *mem, uint32_t sequence);

/* Function 4 for one new system page, handle 0xc1d3000b. Rejects
 * 0x27fe36 and every page the second-push allocator rejects. */
int osvgpu_encode_alloc_ce_push3(uint8_t *dst, size_t dst_bytes,
                                 const osvgpu_alloc_memory *mem, uint32_t sequence);

/* Function 4 for one new system page, handle 0xc1d3000c. Rejects
 * 0x27fe35 and every page the third-page allocator rejects. */
int osvgpu_encode_alloc_ce_push4(uint8_t *dst, size_t dst_bytes,
                                 const osvgpu_alloc_memory *mem, uint32_t sequence);

/* Function 4 for one new system page, handle 0xc1d3000d. Rejects
 * 0x27fe34 and every page the fourth-page allocator rejects. */
int osvgpu_encode_alloc_ce_push5(uint8_t *dst, size_t dst_bytes,
                                 const osvgpu_alloc_memory *mem, uint32_t sequence);

/* Function 4 for one new system page, handle 0xc1d3000e. Rejects
 * 0x27fe33 and every page the fifth-page allocator rejects. */
int osvgpu_encode_alloc_ce_push6(uint8_t *dst, size_t dst_bytes,
                                 const osvgpu_alloc_memory *mem, uint32_t sequence);

/* Function 4 for one new system page, handle 0xc1d3000f. Rejects
 * 0x27fe32 and every page the sixth-page allocator rejects. */
int osvgpu_encode_alloc_ce_push7(uint8_t *dst, size_t dst_bytes,
                                 const osvgpu_alloc_memory *mem, uint32_t sequence);

/* Function 4 for one new system page, handle 0xc1d30010. Rejects
 * 0x27fe31 and every page the seventh-page allocator rejects.
 * 0x27fc4d stays acceptable here. */
int osvgpu_encode_alloc_ce_push8(uint8_t *dst, size_t dst_bytes,
                                 const osvgpu_alloc_memory *mem, uint32_t sequence);

/* Function 4 for one new system page, handle 0xc1d30011. Rejects
 * 0x27fc4d and every page the eighth-page allocator rejects.
 * 0x27fc44 stays acceptable here. */
int osvgpu_encode_alloc_ce_push9(uint8_t *dst, size_t dst_bytes,
                                 const osvgpu_alloc_memory *mem, uint32_t sequence);

/* Function 4 for one new system page, handle 0xc1d30012. Rejects
 * 0x27fc44 and every page the ninth-page allocator rejects.
 * 0x27fc43 stays acceptable here. */
int osvgpu_encode_alloc_ce_push10(uint8_t *dst, size_t dst_bytes,
                                  const osvgpu_alloc_memory *mem, uint32_t sequence);

/* Function 4 for one new system page, handle 0xc1d30013. Rejects
 * 0x27fc43 and every page the tenth-page allocator rejects. */
int osvgpu_encode_alloc_ce_push11(uint8_t *dst, size_t dst_bytes,
                                  const osvgpu_alloc_memory *mem, uint32_t sequence);

/* Function 4 for one new system page, handle 0xc1d30014. Rejects
 * 0x27fc42 and every page the eleventh-page allocator rejects.
 * A fresh PFN stays acceptable to the eleventh-page allocator. */
int osvgpu_encode_alloc_ce_push12(uint8_t *dst, size_t dst_bytes,
                                  const osvgpu_alloc_memory *mem, uint32_t sequence);

/* Function 4 for one new system page, handle 0xc1d30015. Rejects
 * 0x27fc41 and every page the twelfth-page allocator rejects.
 * A fresh PFN stays acceptable to the twelfth-page allocator. */
int osvgpu_encode_alloc_ce_push13(uint8_t *dst, size_t dst_bytes,
                                  const osvgpu_alloc_memory *mem, uint32_t sequence);

/* Function 4 for one new system page, handle 0xc1d30016. Rejects
 * 0x27fc40 and every page the thirteenth-page allocator rejects.
 * A fresh PFN, including one the thirteenth-page allocator still
 * accepts, is the only page this allocator takes. */
int osvgpu_encode_alloc_ce_push14(uint8_t *dst, size_t dst_bytes,
                                  const osvgpu_alloc_memory *mem, uint32_t sequence);

/* Function 4 for one new system page, handle 0xc1d3001b. Rejects
 * 0x27fc3b and every page the eighteenth-page allocator rejects.
 * A fresh PFN, including one the eighteenth-page allocator still
 * accepts, is the only page this allocator takes. */
int osvgpu_encode_alloc_ce_push19(uint8_t *dst, size_t dst_bytes,
                                  const osvgpu_alloc_memory *mem, uint32_t sequence);

/* Function 4 for one new system page, handle 0xc1d3001a. Rejects
 * 0x27fc3c and every page the seventeenth-page allocator rejects.
 * A fresh PFN, including one the seventeenth-page allocator still
 * accepts, is the only page this allocator takes. */
int osvgpu_encode_alloc_ce_push18(uint8_t *dst, size_t dst_bytes,
                                  const osvgpu_alloc_memory *mem, uint32_t sequence);

/* Function 4 for one new system page, handle 0xc1d30019. Rejects
 * 0x27fc3d and every page the sixteenth-page allocator rejects.
 * A fresh PFN, including one the sixteenth-page allocator still
 * accepts, is the only page this allocator takes. */
int osvgpu_encode_alloc_ce_push17(uint8_t *dst, size_t dst_bytes,
                                  const osvgpu_alloc_memory *mem, uint32_t sequence);

/* Function 4 for one new system page, handle 0xc1d30018. Rejects
 * 0x27fc3e and every page the fifteenth-page allocator rejects.
 * A fresh PFN, including one the fifteenth-page allocator still
 * accepts, is the only page this allocator takes. */
int osvgpu_encode_alloc_ce_push16(uint8_t *dst, size_t dst_bytes,
                                  const osvgpu_alloc_memory *mem, uint32_t sequence);

/* Function 4 for one new system page, handle 0xc1d30017. Rejects
 * 0x27fc3f and every page the fourteenth-page allocator rejects.
 * A fresh PFN, including one the fourteenth-page allocator still
 * accepts, is the only page this allocator takes. */
int osvgpu_encode_alloc_ce_push15(uint8_t *dst, size_t dst_bytes,
                                  const osvgpu_alloc_memory *mem, uint32_t sequence);

typedef struct osvgpu_alloc_ctx_dma {
    uint32_t h_client;
    uint32_t h_ctx;
    uint32_t h_class;
    uint32_t flags;
    uint32_t h_memory;
    uint64_t offset;
    uint64_t limit;
} osvgpu_alloc_ctx_dma;

int osvgpu_encode_alloc_ctx_dma(uint8_t *dst, size_t dst_bytes,
                                const osvgpu_alloc_ctx_dma *ctx, uint32_t sequence);

typedef struct osvgpu_alloc_vas {
    uint32_t h_client;
    uint32_t h_parent;
    uint32_t h_object;
    uint32_t h_class;
    uint32_t index;
    uint32_t flags;
    uint64_t va_size;
    uint32_t big_page_size;
    uint64_t va_base;
} osvgpu_alloc_vas;

int osvgpu_encode_alloc_vas(uint8_t *dst, size_t dst_bytes,
                            const osvgpu_alloc_vas *vas, uint32_t sequence);
/* A fixed map through this object places memory at the asked address of
 * `h_vaspace`, with no reservation first. The space and the object are both
 * per-process handles; offset and limit are sent as 0, the whole space. */
int osvgpu_encode_alloc_memory_virtual(uint8_t *dst, size_t dst_bytes,
    uint32_t h_client, uint32_t h_parent, uint32_t h_object, uint32_t h_vaspace,
    uint32_t sequence);

typedef struct osvgpu_alloc_virtmem {
    uint32_t h_client;
    uint32_t h_device;
    uint32_t h_vaspace;
    uint32_t h_memory;
    uint32_t flags;
    uint32_t attr;
    uint64_t size;
} osvgpu_alloc_virtmem;

int osvgpu_encode_alloc_ce_push_virt(uint8_t *dst, size_t dst_bytes,
                                     const osvgpu_alloc_virtmem *mem,
                                     uint32_t sequence);
/* Function 52 for virtual object 0xc1d90005 in the existing VAS.
 * Size is one page. The host chooses the GPU offset. */
int osvgpu_encode_alloc_ce_dst_virt(uint8_t *dst, size_t dst_bytes,
                                    const osvgpu_alloc_virtmem *mem,
                                    uint32_t sequence);
/* Function 52 for virtual object 0xc1d90006. One page. The host
 * chooses the GPU offset. */
int osvgpu_encode_alloc_ce_dst2_virt(uint8_t *dst, size_t dst_bytes,
                                     const osvgpu_alloc_virtmem *mem,
                                     uint32_t sequence);
/* Function 52 for virtual object 0xc1d90007. One page. The host
 * chooses the GPU offset. */
int osvgpu_encode_alloc_ce_push2_virt(uint8_t *dst, size_t dst_bytes,
                                      const osvgpu_alloc_virtmem *mem,
                                      uint32_t sequence);

/* Function 52 for the third system page, handle 0xc1d90008.
 * 0xc1d90007 stays the second push reservation. */
int osvgpu_encode_alloc_ce_push3_virt(uint8_t *dst, size_t dst_bytes,
                                      const osvgpu_alloc_virtmem *mem,
                                      uint32_t sequence);
/* Function 52 for the fourth system page, handle 0xc1d90009.
 * 0xc1d90008 stays the third-page reservation. */
int osvgpu_encode_alloc_ce_push4_virt(uint8_t *dst, size_t dst_bytes,
                                      const osvgpu_alloc_virtmem *mem,
                                      uint32_t sequence);
/* Function 52 for the fifth system page, handle 0xc1d9000a. */
int osvgpu_encode_alloc_ce_push5_virt(uint8_t *dst, size_t dst_bytes,
                                      const osvgpu_alloc_virtmem *mem,
                                      uint32_t sequence);
/* Function 52 for the sixth system page, handle 0xc1d9000b.
 * 0xc1d9000a stays the fifth-page reservation. */
int osvgpu_encode_alloc_ce_push6_virt(uint8_t *dst, size_t dst_bytes,
                                      const osvgpu_alloc_virtmem *mem,
                                      uint32_t sequence);
/* Function 52 for the seventh system page, handle 0xc1d9000c.
 * 0xc1d9000b stays the sixth-page reservation. The host chooses
 * the GPU offset. */
int osvgpu_encode_alloc_ce_push7_virt(uint8_t *dst, size_t dst_bytes,
                                      const osvgpu_alloc_virtmem *mem,
                                      uint32_t sequence);
/* Function 52 for the eighth system page, handle 0xc1d9000d.
 * 0xc1d9000c stays the seventh-page reservation. The host chooses
 * the GPU offset. */
int osvgpu_encode_alloc_ce_push8_virt(uint8_t *dst, size_t dst_bytes,
                                      const osvgpu_alloc_virtmem *mem,
                                      uint32_t sequence);
/* Function 52 for the ninth system page, handle 0xc1d9000e.
 * 0xc1d9000d stays the eighth-page reservation. The host chooses
 * the GPU offset. */
int osvgpu_encode_alloc_ce_push9_virt(uint8_t *dst, size_t dst_bytes,
                                      const osvgpu_alloc_virtmem *mem,
                                      uint32_t sequence);

/* Function 52 for PFN 0x27fc43, handle 0xc1d9000f. The host chooses
 * the GPU offset. 0xc1d9000e stays the ninth system page. */
int osvgpu_encode_alloc_ce_push10_virt(uint8_t *dst, size_t dst_bytes,
                                       const osvgpu_alloc_virtmem *mem,
                                       uint32_t sequence);

/* Function 52 for PFN 0x27fc42, handle 0xc1d90010. The host chooses
 * the GPU offset. 0xc1d9000f stays the tenth system page. */
int osvgpu_encode_alloc_ce_push11_virt(uint8_t *dst, size_t dst_bytes,
                                       const osvgpu_alloc_virtmem *mem,
                                       uint32_t sequence);

/* Function 52 for PFN 0x27fc41, handle 0xc1d90011. The host chooses
 * the GPU offset. 0xc1d90010 stays the eleventh system page. */
int osvgpu_encode_alloc_ce_push12_virt(uint8_t *dst, size_t dst_bytes,
                                       const osvgpu_alloc_virtmem *mem,
                                       uint32_t sequence);

/* Function 52 for PFN 0x27fc40, handle 0xc1d90012. The host chooses
 * the GPU offset. 0xc1d90011 stays the twelfth system page. */
int osvgpu_encode_alloc_ce_push13_virt(uint8_t *dst, size_t dst_bytes,
                                       const osvgpu_alloc_virtmem *mem,
                                       uint32_t sequence);

/* Function 52 for PFN 0x27fc3f, handle 0xc1d90013. The host chooses
 * the GPU offset. 0xc1d90012 stays the thirteenth system page. */
int osvgpu_encode_alloc_ce_push14_virt(uint8_t *dst, size_t dst_bytes,
                                       const osvgpu_alloc_virtmem *mem,
                                       uint32_t sequence);

/* Function 52 for PFN 0x27fc3a, handle 0xc1d90018. The host chooses
 * the GPU offset. 0xc1d90017 stays the eighteenth system page. */
int osvgpu_encode_alloc_ce_push19_virt(uint8_t *dst, size_t dst_bytes,
                                       const osvgpu_alloc_virtmem *mem,
                                       uint32_t sequence);

/* Function 52 for PFN 0x27fc3b, handle 0xc1d90017. The host chooses
 * the GPU offset. 0xc1d90016 stays the seventeenth system page. */
int osvgpu_encode_alloc_ce_push18_virt(uint8_t *dst, size_t dst_bytes,
                                       const osvgpu_alloc_virtmem *mem,
                                       uint32_t sequence);

/* Function 52 for PFN 0x27fc3c, handle 0xc1d90016. The host chooses
 * the GPU offset. 0xc1d90015 stays the sixteenth system page. */
int osvgpu_encode_alloc_ce_push17_virt(uint8_t *dst, size_t dst_bytes,
                                       const osvgpu_alloc_virtmem *mem,
                                       uint32_t sequence);

/* Function 52 for PFN 0x27fc3d, handle 0xc1d90015. The host chooses
 * the GPU offset. 0xc1d90014 stays the fifteenth system page. */
int osvgpu_encode_alloc_ce_push16_virt(uint8_t *dst, size_t dst_bytes,
                                       const osvgpu_alloc_virtmem *mem,
                                       uint32_t sequence);

/* Function 52 for PFN 0x27fc3e, handle 0xc1d90014. The host chooses
 * the GPU offset. 0xc1d90013 stays the fourteenth system page. */
int osvgpu_encode_alloc_ce_push15_virt(uint8_t *dst, size_t dst_bytes,
                                       const osvgpu_alloc_virtmem *mem,
                                       uint32_t sequence);
int osvgpu_encode_alloc_virtmem(uint8_t *dst, size_t dst_bytes,
                                const osvgpu_alloc_virtmem *mem, uint32_t sequence);
int osvgpu_encode_alloc_virtmem_fixed(uint8_t *dst, size_t dst_bytes,
    const osvgpu_alloc_virtmem *mem, uint64_t address, uint32_t sequence);
/* The same in a separate address space: h_vaspace is a per-process handle
 * (OSVGPU_COMPUTE_PROCESS_HANDLE_BASE), not the shared space. */
int osvgpu_encode_alloc_virtmem_fixed_isolated(uint8_t *dst, size_t dst_bytes,
    const osvgpu_alloc_virtmem *mem, uint64_t address, uint32_t sequence);
#define OSVGPU_COMPUTE_PROCESS_HANDLE_BASE 0xc1e00000u

int osvgpu_encode_alloc_virtmem_range(uint8_t *dst, size_t dst_bytes,
                                      const osvgpu_alloc_virtmem *mem,
                                      uint32_t sequence);
int osvgpu_encode_alloc_virtmem_range_isolated(uint8_t *dst, size_t dst_bytes,
                                      const osvgpu_alloc_virtmem *mem,
                                      uint32_t sequence);

typedef struct osvgpu_map_dma {
    uint32_t h_client;
    uint32_t h_device;
    uint32_t h_dma;
    uint32_t h_memory;
    uint64_t offset;
    uint64_t length;
    uint32_t flags;
    uint64_t dma_offset;
} osvgpu_map_dma;

int osvgpu_encode_map_dma(uint8_t *dst, size_t dst_bytes,
                          const osvgpu_map_dma *map, uint32_t sequence);
/* One fixed-VA mapping for a page-aligned resource span, up to16MiB.
 * The host forwards offset/length unchanged to RM and returns the mapped VA. */
int osvgpu_encode_map_dma_range(uint8_t *dst, size_t dst_bytes,
    const osvgpu_map_dma *map, uint32_t sequence);

int osvgpu_encode_map_dma_page(uint8_t *dst, size_t dst_bytes,
                               const osvgpu_map_dma *map,
                               uint32_t sequence);

typedef struct osvgpu_alloc_channel {
    uint32_t h_client;
    uint32_t h_parent;
    uint32_t h_object;
    uint32_t h_class;
    uint32_t h_object_error;
    uint64_t gp_fifo_offset;
    uint32_t gp_fifo_entries;
    uint32_t flags;
    uint32_t h_context_share;
    uint32_t h_userd;
    uint32_t engine_type;
} osvgpu_alloc_channel;

int osvgpu_encode_alloc_channel(uint8_t *dst, size_t dst_bytes,
                                const osvgpu_alloc_channel *channel,
                                uint32_t sequence);
int osvgpu_encode_alloc_compute_channel(uint8_t *dst, size_t dst_bytes,
    const osvgpu_alloc_channel *channel, uint32_t sequence);
int osvgpu_encode_alloc_compute_channel_isolated(uint8_t *dst, size_t dst_bytes,
    const osvgpu_alloc_channel *channel, uint32_t sequence);
int osvgpu_encode_alloc_ce_channel(uint8_t *dst, size_t dst_bytes,
                                   const osvgpu_alloc_channel *channel,
                                   uint32_t sequence);

typedef struct osvgpu_schedule {
    uint32_t h_client;
    uint32_t h_object;
    uint32_t cmd;
    uint32_t b_enable; /* 0 disables the channel, 1 enables it. */
} osvgpu_schedule;

int osvgpu_encode_schedule(uint8_t *dst, size_t dst_bytes,
                           const osvgpu_schedule *sched, uint32_t sequence);
int osvgpu_encode_compute_schedule(uint8_t *dst, size_t dst_bytes,
    const osvgpu_schedule *sched, uint32_t sequence);
int osvgpu_encode_compute_schedule_isolated(uint8_t *dst, size_t dst_bytes,
    const osvgpu_schedule *sched, uint32_t sequence);

/* Same function 97 message as osvgpu_encode_schedule. The object must
 * be the COPY0 channel. The graphics channel is rejected. */
int osvgpu_encode_ce_schedule(uint8_t *dst, size_t dst_bytes,
                              const osvgpu_schedule *sched, uint32_t sequence);

typedef struct osvgpu_work_token {
    uint32_t h_client;
    uint32_t h_object;
} osvgpu_work_token;

int osvgpu_encode_work_token(uint8_t *dst, size_t dst_bytes,
                             const osvgpu_work_token *token, uint32_t sequence);
int osvgpu_encode_compute_work_token(uint8_t *dst, size_t dst_bytes,
    const osvgpu_work_token *token, uint32_t sequence);
int osvgpu_encode_compute_work_token_isolated(uint8_t *dst, size_t dst_bytes,
    const osvgpu_work_token *token, uint32_t sequence);

/* Same function 186 message. The object must be the COPY0 channel.
 * The token dword stays 0. The graphics channel and token 0x58 are
 * not written. */
int osvgpu_encode_ce_work_token(uint8_t *dst, size_t dst_bytes,
                                const osvgpu_work_token *token, uint32_t sequence);

/* Fills five pushbuffer dwords and one 8-byte GPFIFO entry. */
/* Engine-completion fence: legacy SEMAPHORED RELEASE_WFI must be enabled. */
int osvgpu_encode_graphics_fence(uint32_t push[OSVGPU_HOST_SEMA_DWORDS], uint32_t gp[2]);

int osvgpu_encode_host_sema(uint32_t push[OSVGPU_HOST_SEMA_DWORDS],
                            uint32_t gp[2]);
/* Encode one NVIDIA GPFIFO entry: a 40-bit, dword-aligned GPU VA and a
 * nonzero count of dwords. The output is two host-endian dwords. */
int osvgpu_encode_gpfifo_entry(uint64_t gpu_va, uint32_t dword_count,
                               uint32_t entry[2]);
/* Reserve required_entries in a modulo-indexed GPFIFO ring while keeping one
 * slot empty to distinguish full from empty. next_put is modulo capacity. */
int osvgpu_gpfifo_ring_reserve(uint32_t put, uint32_t get, uint32_t capacity,
                               uint32_t required_entries,
                               uint32_t *next_put);
/* Encode one linear NVC597/Ada RGBA8 render-target clear using the common
 * NV9097 method set. The target VA/pitch must meet the 128-byte RT alignment
 * rules. rgba contains the four IEEE-754 clear-value bit patterns. */
#define OSVGPU_C997_PROGRAM_DWORDS 11u
/* stage is 0 for pixel, 1 for vertex, 2 for geometry. Address names the 128-byte SPH,
 * followed immediately by code_bytes of SM89 instructions. This emits program
 * binding only; caller must initialize graphics/SPH state before use. */
int osvgpu_encode_c997_program(uint64_t header_gpu_va, uint32_t stage,
    uint32_t gprs, uint32_t code_bytes, uint32_t *push, size_t capacity,
    size_t *written_dwords);

int osvgpu_encode_c997_linear_color_clear(
    uint64_t gpu_va, uint32_t pitch, uint32_t width, uint32_t height,
    uint32_t format, const uint32_t rgba[4], uint32_t *push,
    size_t capacity, size_t *written);
int osvgpu_encode_c997_tiled_color_clear_rect(
    uint64_t gpu_va, uint32_t pitch, uint32_t width, uint32_t height,
    uint32_t bytes, uint32_t format, const int32_t rect[4],
    const uint32_t rgba[4], uint32_t *push, size_t capacity, size_t *written);
int osvgpu_encode_c997_tiled_color_clear(
    uint64_t gpu_va, uint32_t pitch, uint32_t width, uint32_t height,
    uint32_t bytes, uint32_t format, const uint32_t rgba[4], uint32_t *push,
    size_t capacity, size_t *written);
/* Internal encoder for a one-GOB block-linear RGBA8 4x surface.
 * The caller supplies backing validated for 4x and owns submission/state. */
int osvgpu_encode_c997_rgba8_4x_clear_rect(
    uint64_t gpu_va, uint32_t pitch, uint32_t width, uint32_t height,
    uint32_t bytes, const int32_t rect[4], const uint32_t rgba[4], uint32_t *push,
    size_t capacity, size_t *written);
/* The same clear for any 4x colour format this build takes
 * (osvgpu_4x_color_format). */
int osvgpu_encode_c997_msaa_color_clear(
    uint64_t gpu_va, uint32_t pitch, uint32_t width, uint32_t height,
    uint32_t bytes, uint32_t format, uint32_t samples, const uint32_t rgba[4],
    uint32_t *push, size_t capacity, size_t *written);
int osvgpu_encode_c997_4x_color_clear(
    uint64_t gpu_va, uint32_t pitch, uint32_t width, uint32_t height,
    uint32_t bytes, uint32_t format, const uint32_t rgba[4], uint32_t *push,
    size_t capacity, size_t *written);
int osvgpu_encode_c997_rgba8_4x_clear(
    uint64_t gpu_va, uint32_t pitch, uint32_t width, uint32_t height,
    uint32_t bytes, const uint32_t rgba[4], uint32_t *push,
    size_t capacity, size_t *written);
int osvgpu_encode_nv9097_clear_b8g8r8a8(
    uint64_t target_gpu_va, uint32_t pitch_bytes, uint32_t width,
    uint32_t height, const uint32_t rgba[4], uint32_t *push,
    size_t push_dwords, size_t *written_dwords);
/* Same command stream with the native A8B8G8R8 target format used by
 * DXGI_FORMAT_R8G8B8A8_UNORM. */
int osvgpu_encode_nv9097_clear_r8g8b8a8(
    uint64_t target_gpu_va, uint32_t pitch_bytes, uint32_t width,
    uint32_t height, const uint32_t rgba[4], uint32_t *push,
    size_t push_dwords, size_t *written_dwords);
/* Flush pending writes, then release a one-word NV9097 report semaphore to a
 * mapped GPU VA. The seven dwords distinguish GR method execution from the
 * channel-level GPFIFO and host-semaphore path. */
int osvgpu_encode_nv9097_report_semaphore(uint64_t report_gpu_va,
                                          uint32_t payload,
                                          uint32_t push[OSVGPU_NV9097_REPORT_DWORDS]);
/* Bind ADA_A on subchannel 0, issue NO_OPERATION, then report completion.
 * This isolates class binding and direct method execution from MME. */
int osvgpu_encode_nv9097_class_probe(
    uint64_t report_gpu_va, uint32_t payload,
    uint32_t push[OSVGPU_NV9097_CLASS_PROBE_DWORDS],
    size_t *written_dwords);
/* Load a diagnostic MME program but do not call it; follow with NOP/report. */
int osvgpu_encode_nv9097_mme_load_probe(
    uint64_t report_gpu_va, uint32_t payload,
    uint32_t push[OSVGPU_NV9097_MME_LOAD_PROBE_DWORDS],
    size_t *written_dwords);
/* Load and call a diagnostic MME macro, then report completion. */
int osvgpu_encode_nv9097_mme_call_probe(
    uint64_t report_gpu_va, uint32_t payload,
    uint32_t push[OSVGPU_NV9097_MME_CALL_PROBE_DWORDS],
    size_t *written_dwords);

/* Second release: same header and operation, a different payload and
 * a GPFIFO entry aimed at pushbuffer byte 0x20. */
int osvgpu_encode_host_sema2(uint32_t push[OSVGPU_HOST_SEMA_DWORDS],
                             uint32_t gp[2]);

typedef struct osvgpu_alloc_i2m {
    uint32_t h_client;
    uint32_t h_parent;
    uint32_t h_object;
    uint32_t h_class;
} osvgpu_alloc_i2m;

int osvgpu_encode_alloc_i2m(uint8_t *dst, size_t dst_bytes,
                            const osvgpu_alloc_i2m *i2m, uint32_t sequence);

typedef struct osvgpu_alloc_gr {
    uint32_t h_client;
    uint32_t h_parent;
    uint32_t h_object;
    uint32_t h_class;
    uint32_t version;
    uint32_t flags;
    uint32_t size;
    uint32_t caps;
} osvgpu_alloc_gr;

int osvgpu_encode_alloc_gr(uint8_t *dst, size_t dst_bytes,
                           const osvgpu_alloc_gr *gr, uint32_t sequence);
/* The 3D object on a process's own channel: both handles are process handles. */
int osvgpu_encode_alloc_gr_isolated(uint8_t *dst, size_t dst_bytes,
    const osvgpu_alloc_gr *gr, uint32_t sequence);

int osvgpu_encode_alloc_compute_class(uint8_t *dst, size_t dst_bytes,
    uint32_t h_client, uint32_t h_parent, uint32_t h_object,
    uint32_t sequence);
int osvgpu_encode_alloc_compute_class_isolated(uint8_t *dst, size_t dst_bytes,
    uint32_t h_client, uint32_t h_parent, uint32_t h_object,
    uint32_t sequence);

typedef struct osvgpu_alloc_ce {
    uint32_t h_client;
    uint32_t h_parent;
    uint32_t h_object;
    uint32_t h_class;
    uint32_t version;
    uint32_t engine_instance;
} osvgpu_alloc_ce;

/* Class 0xc7b5 on the COPY0 channel. param_len is 8. Version stays 0
 * so the plugin keeps engine_instance instead of subtracting 9. */
int osvgpu_encode_alloc_ce(uint8_t *dst, size_t dst_bytes,
                           const osvgpu_alloc_ce *ce, uint32_t sequence);

/* Five push dwords and one GPFIFO entry for the COPY0 channel.
 * The payload address is 0x1000c0100. Token 0x58 is not used. */
int osvgpu_encode_ce_sema(uint32_t push[OSVGPU_HOST_SEMA_DWORDS], uint32_t gp[2]);
/* Host release on the second COPY0 push page. Five dwords. */
int osvgpu_encode_ce_push2_sema(uint32_t push[OSVGPU_HOST_SEMA_DWORDS], uint32_t gp[2]);

int osvgpu_encode_ce_push3_sema(uint32_t push[OSVGPU_HOST_SEMA_DWORDS], uint32_t gp[2]);
/* Host release on the fourth system page. Five dwords. */
int osvgpu_encode_ce_push4_sema(uint32_t push[OSVGPU_HOST_SEMA_DWORDS], uint32_t gp[2]);
/* Host release on the fifth system page. Five dwords. */
int osvgpu_encode_ce_push5_sema(uint32_t push[OSVGPU_HOST_SEMA_DWORDS], uint32_t gp[2]);
/* Host release on the sixth system page. Five dwords. */
int osvgpu_encode_ce_push6_sema(uint32_t push[OSVGPU_HOST_SEMA_DWORDS], uint32_t gp[2]);
/* Host release on the seventh system page. Five dwords. */
int osvgpu_encode_ce_push7_sema(uint32_t push[OSVGPU_HOST_SEMA_DWORDS], uint32_t gp[2]);
/* Host release on the eighth system page. Five dwords. */
int osvgpu_encode_ce_push8_sema(uint32_t push[OSVGPU_HOST_SEMA_DWORDS], uint32_t gp[2]);
/* Host release on the ninth system page. Five dwords. */
int osvgpu_encode_ce_push9_sema(uint32_t push[OSVGPU_HOST_SEMA_DWORDS], uint32_t gp[2]);
/* Host release on the tenth system page. Five dwords. */
int osvgpu_encode_ce_push10_sema(uint32_t push[OSVGPU_HOST_SEMA_DWORDS], uint32_t gp[2]);
/* Host release on the eleventh system page. Five dwords. */
int osvgpu_encode_ce_push11_sema(uint32_t push[OSVGPU_HOST_SEMA_DWORDS], uint32_t gp[2]);
/* Host release on the nineteenth system page. Five dwords. */
int osvgpu_encode_ce_push19_sema(uint32_t push[OSVGPU_HOST_SEMA_DWORDS], uint32_t gp[2]);
/* Host release on the eighteenth system page. Five dwords. */
int osvgpu_encode_ce_push18_sema(uint32_t push[OSVGPU_HOST_SEMA_DWORDS], uint32_t gp[2]);
/* Host release on the seventeenth system page. Five dwords. */
int osvgpu_encode_ce_push17_sema(uint32_t push[OSVGPU_HOST_SEMA_DWORDS], uint32_t gp[2]);
int osvgpu_encode_ce_push16_sema(uint32_t push[OSVGPU_HOST_SEMA_DWORDS], uint32_t gp[2]);
int osvgpu_encode_ce_push15_sema(uint32_t push[OSVGPU_HOST_SEMA_DWORDS], uint32_t gp[2]);
int osvgpu_encode_ce_push14_sema(uint32_t push[OSVGPU_HOST_SEMA_DWORDS], uint32_t gp[2]);
int osvgpu_encode_ce_push13_sema(uint32_t push[OSVGPU_HOST_SEMA_DWORDS], uint32_t gp[2]);
int osvgpu_encode_ce_push12_sema(uint32_t push[OSVGPU_HOST_SEMA_DWORDS], uint32_t gp[2]);
/* 256-byte tail on the nineteenth system page. */
int osvgpu_encode_ce_push19_tail(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 256-byte tail on the eighteenth system page. */
int osvgpu_encode_ce_push18_tail(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 256-byte tail on the seventeenth system page. */
int osvgpu_encode_ce_push17_tail(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 256-byte tail on the sixteenth system page. */
int osvgpu_encode_ce_push16_tail(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 256-byte tail on the fifteenth system page. */
int osvgpu_encode_ce_push15_tail(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 256-byte tail on the fourteenth system page. */
int osvgpu_encode_ce_push14_tail(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 256-byte tail on the thirteenth system page. */
int osvgpu_encode_ce_push13_tail(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 256-byte read on the fifteenth system page. */
/* 256-byte read on the nineteenth system page. */
int osvgpu_encode_ce_push19_src256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 256-byte read on the eighteenth system page. */
int osvgpu_encode_ce_push18_src256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
int osvgpu_encode_ce_push17_src256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
int osvgpu_encode_ce_push16_src256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
int osvgpu_encode_ce_push15_src256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 256-byte read on the fourteenth system page. */
int osvgpu_encode_ce_push14_src256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 256-byte read on the thirteenth system page. */
int osvgpu_encode_ce_push13_src256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 512-byte read on the fifteenth system page. */
/* 512-byte read on the nineteenth system page. */
int osvgpu_encode_ce_push19_src512(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 512-byte read on the eighteenth system page. */
int osvgpu_encode_ce_push18_src512(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
int osvgpu_encode_ce_push17_src512(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
int osvgpu_encode_ce_push16_src512(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
int osvgpu_encode_ce_push15_src512(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 512-byte read on the fourteenth system page. */
int osvgpu_encode_ce_push14_src512(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 512-byte read on the thirteenth system page. */
int osvgpu_encode_ce_push13_src512(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 1024-byte copy on the nineteenth system page. */
int osvgpu_encode_ce_push19_dma1024(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 1024-byte copy on the eighteenth system page. */
int osvgpu_encode_ce_push18_dma1024(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 1024-byte copy on the fifteenth system page. */
int osvgpu_encode_ce_push17_dma1024(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
int osvgpu_encode_ce_push16_dma1024(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
int osvgpu_encode_ce_push15_dma1024(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 1024-byte copy on the fourteenth system page. */
int osvgpu_encode_ce_push14_dma1024(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 1024-byte copy on the thirteenth system page. */
int osvgpu_encode_ce_push13_dma1024(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 256-byte copy on the fifteenth system page. */
/* 256-byte copy on the nineteenth system page. */
int osvgpu_encode_ce_push19_dma256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 256-byte copy on the eighteenth system page. */
int osvgpu_encode_ce_push18_dma256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
int osvgpu_encode_ce_push17_dma256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
int osvgpu_encode_ce_push16_dma256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
int osvgpu_encode_ce_push15_dma256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 256-byte copy on the fourteenth system page. */
int osvgpu_encode_ce_push14_dma256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 256-byte copy on the thirteenth system page. */
int osvgpu_encode_ce_push13_dma256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* Sixty-four-byte copy on the fifteenth system page. */
/* Sixty-four-byte copy on the nineteenth system page. */
int osvgpu_encode_ce_push19_dma64(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* Sixty-four-byte copy on the eighteenth system page. */
int osvgpu_encode_ce_push18_dma64(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
int osvgpu_encode_ce_push17_dma64(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
int osvgpu_encode_ce_push16_dma64(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
int osvgpu_encode_ce_push15_dma64(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* Sixty-four-byte copy on the fourteenth system page. */
int osvgpu_encode_ce_push14_dma64(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* Sixty-four-byte copy on the thirteenth system page. */
int osvgpu_encode_ce_push13_dma64(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* Sixteen-byte copy on the fifteenth system page. */
/* Sixteen-byte copy on the nineteenth system page. */
int osvgpu_encode_ce_push19_dma(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* Sixteen-byte copy on the eighteenth system page. */
int osvgpu_encode_ce_push18_dma(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
int osvgpu_encode_ce_push17_dma(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
int osvgpu_encode_ce_push16_dma(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
int osvgpu_encode_ce_push15_dma(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* Sixteen-byte copy on the fourteenth system page. */
int osvgpu_encode_ce_push14_dma(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* Sixteen-byte copy on the thirteenth system page. */
int osvgpu_encode_ce_push13_dma(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* Sixteen-byte copy on the twelfth system page. */
int osvgpu_encode_ce_push12_dma(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* Sixty-four-byte copy on the twelfth system page. */
int osvgpu_encode_ce_push12_dma64(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 256-byte copy on the twelfth system page. */
int osvgpu_encode_ce_push12_dma256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 1024-byte copy on the twelfth system page. */
int osvgpu_encode_ce_push12_dma1024(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 512-byte read on the twelfth system page. */
int osvgpu_encode_ce_push12_src512(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 256-byte read on the twelfth system page. */
int osvgpu_encode_ce_push12_src256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 256-byte tail on the twelfth system page. */
int osvgpu_encode_ce_push12_tail(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* Sixteen-byte copy on the eleventh system page. */
int osvgpu_encode_ce_push11_dma(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* Sixty-four-byte copy on the eleventh system page. */
int osvgpu_encode_ce_push11_dma64(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 256-byte copy on the eleventh system page. */
int osvgpu_encode_ce_push11_dma256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 1024-byte copy on the eleventh system page. */
int osvgpu_encode_ce_push11_dma1024(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 512-byte read on the eleventh system page. */
int osvgpu_encode_ce_push11_src512(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 256-byte read on the eleventh system page. */
int osvgpu_encode_ce_push11_src256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 256-byte tail on the eleventh system page. */
int osvgpu_encode_ce_push11_tail(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* Sixteen-byte copy on the tenth system page. */
int osvgpu_encode_ce_push10_dma(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* Sixty-four-byte copy on the tenth system page. */
int osvgpu_encode_ce_push10_dma64(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 256-byte copy on the tenth system page. */
int osvgpu_encode_ce_push10_dma256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 1024-byte copy on the tenth system page. */
int osvgpu_encode_ce_push10_dma1024(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 512-byte read on the tenth system page. */
int osvgpu_encode_ce_push10_src512(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 256-byte read on the tenth system page. */
int osvgpu_encode_ce_push10_src256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 256-byte tail on the tenth system page. */
int osvgpu_encode_ce_push10_tail(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* Sixteen-byte copy on the ninth system page. */
int osvgpu_encode_ce_push9_dma(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* Sixty-four-byte copy on the ninth system page. */
int osvgpu_encode_ce_push9_dma64(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 256-byte copy on the ninth system page. */
int osvgpu_encode_ce_push9_dma256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 1024-byte copy on the ninth system page. */
int osvgpu_encode_ce_push9_dma1024(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 512-byte read on the ninth system page. */
int osvgpu_encode_ce_push9_src512(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 256-byte read on the ninth system page. */
int osvgpu_encode_ce_push9_src256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 256-byte tail on the ninth system page. */
int osvgpu_encode_ce_push9_tail(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* Sixteen-byte copy on the eighth system page. */
int osvgpu_encode_ce_push8_dma(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* Sixty-four-byte copy on the eighth system page. */
int osvgpu_encode_ce_push8_dma64(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 256-byte copy on the eighth system page. */
int osvgpu_encode_ce_push8_dma256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 1024-byte copy on the eighth system page. */
int osvgpu_encode_ce_push8_dma1024(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 512-byte read on the eighth system page. */
int osvgpu_encode_ce_push8_src512(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 256-byte read on the eighth system page. */
int osvgpu_encode_ce_push8_src256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 256-byte tail on the eighth system page. */
int osvgpu_encode_ce_push8_tail(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* Sixteen-byte copy on the seventh system page. */
int osvgpu_encode_ce_push7_dma(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* Sixty-four-byte copy on the seventh system page. */
int osvgpu_encode_ce_push7_dma64(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 256-byte copy on the seventh system page. */
int osvgpu_encode_ce_push7_dma256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 1024-byte copy on the seventh system page. */
int osvgpu_encode_ce_push7_dma1024(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 512-byte read on the seventh system page. */
int osvgpu_encode_ce_push7_src512(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 256-byte read on the seventh system page. */
int osvgpu_encode_ce_push7_src256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* Tail copy on the seventh system page. */
int osvgpu_encode_ce_push7_tail(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* Sixteen-byte copy on the sixth system page. */
int osvgpu_encode_ce_push6_dma(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* Sixty-four-byte copy on the sixth system page. */
int osvgpu_encode_ce_push6_dma64(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 256-byte copy on the sixth system page. */
int osvgpu_encode_ce_push6_dma256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 1024-byte copy on the sixth system page. */
int osvgpu_encode_ce_push6_dma1024(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 512-byte read on the sixth system page. */
int osvgpu_encode_ce_push6_src512(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 256-byte read on the sixth system page. */
int osvgpu_encode_ce_push6_src256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 256-byte tail on the sixth system page. */
int osvgpu_encode_ce_push6_tail(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* Sixteen-byte copy on the fifth system page. */
int osvgpu_encode_ce_push5_dma(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* Sixty-four-byte copy on the fifth system page. */
int osvgpu_encode_ce_push5_dma64(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 256-byte copy on the fifth system page. */
int osvgpu_encode_ce_push5_dma256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 1024-byte copy on the fifth system page. */
int osvgpu_encode_ce_push5_dma1024(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 512-byte read on the fifth system page. */
int osvgpu_encode_ce_push5_src512(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 256-byte read on the fifth system page. */
int osvgpu_encode_ce_push5_src256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 256-byte tail on the fifth system page. */
int osvgpu_encode_ce_push5_tail(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* Sixteen-byte copy on the fourth system page. */
int osvgpu_encode_ce_push4_dma(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* Sixty-four-byte copy on the fourth system page. */
int osvgpu_encode_ce_push4_dma64(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 256-byte copy on the fourth system page. */
int osvgpu_encode_ce_push4_dma256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 1024-byte copy on the fourth system page. */
int osvgpu_encode_ce_push4_dma1024(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 512-byte read on the fourth system page. */
int osvgpu_encode_ce_push4_src512(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 256-byte read on the fourth system page. */
int osvgpu_encode_ce_push4_src256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 256-byte tail copy on the fourth system page. */
int osvgpu_encode_ce_push4_tail(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);

int osvgpu_encode_ce_push3_dma(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* Sixty-four-byte copy on the third system page. */
int osvgpu_encode_ce_push3_dma64(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 256-byte copy on the third system page. */
int osvgpu_encode_ce_push3_dma256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 1024-byte copy on the third system page. */
int osvgpu_encode_ce_push3_dma1024(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 512-byte read of the third system page. */
int osvgpu_encode_ce_push3_src512(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 256-byte read of the third system page. */
int osvgpu_encode_ce_push3_src256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 256-byte copy that fills the third system page. */
int osvgpu_encode_ce_push3_tail(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* Sixteen-byte copy on the second COPY0 push page. */
int osvgpu_encode_ce_push2_dma(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* Sixty-four-byte copy on the second COPY0 push page. */
int osvgpu_encode_ce_push2_dma64(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 256-byte copy on the second COPY0 push page. */
int osvgpu_encode_ce_push2_dma256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 1024-byte copy on the second COPY0 push page. */
int osvgpu_encode_ce_push2_dma1024(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 512-byte read of the second COPY0 push page. */
int osvgpu_encode_ce_push2_src512(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 256-byte read of that readback. */
int osvgpu_encode_ce_push2_src256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* 256-byte copy that fills the second COPY0 push page. */
int osvgpu_encode_ce_push2_tail(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);

/* NVIDIA's public FERMI_TWOD_A interface, linear or one-GOB tiled 32-bit surfaces.
 * Streams bind subchannel 3; graphics clear continues to use subchannel 0. */
#define OSVGPU_TWOD_CLASS 0x902du
#define OSVGPU_TWOD_H_OBJECT 0xc1dd0001u
#define OSVGPU_TWOD_RECT_DWORDS 64u
#define OSVGPU_TWOD_COPY_DWORDS 49u
#define OSVGPU_TWOD_FILL_DWORDS 31u
/* The pitch of a pitch-linear surface. With a pitch that is a multiple of 64
 * but not of 128, FERMI_TWOD_A raises a class error (Xid 69) on Ada when the
 * copy launches, and the host logs it. Tiled surfaces do not use this value. */
#define OSVGPU_TWOD_PITCH_SHIFT 7u
#define OSVGPU_TWOD_PITCH_ALIGNMENT (1u << OSVGPU_TWOD_PITCH_SHIFT)
/* High dword of each adjacent high/low address pair in one rectangle. */
#define OSVGPU_TWOD_RECT_DST_ADDRESS_DWORD 11u
#define OSVGPU_TWOD_RECT_SRC_ADDRESS_DWORD 30u
typedef struct osvgpu_twod_surface {
    uint64_t gpu_va;
    uint32_t pitch, width, height;
    uint32_t rgba_order; /* 0=A8R8G8B8; 1=A8B8G8R8; 2=X8R8G8B8, source only */
    uint32_t tiled, backing_bytes; /* tiled surfaces require a backing bound */
} osvgpu_twod_surface;
/* One source rectangle stretched onto one destination rectangle, point
 * sampled: destination column i takes source column
 * floor((i + 1/2) * source_width / destination_width), and rows likewise. */
typedef struct osvgpu_twod_stretch {
    uint32_t source_x, source_y, source_width, source_height;
    uint32_t destination_x, destination_y, destination_width, destination_height;
} osvgpu_twod_stretch;
/* No axis shrinks by more than the first or grows by more than the second. */
#define OSVGPU_TWOD_STRETCH_MAX_SHRINK 16u
#define OSVGPU_TWOD_STRETCH_MAX_GROWTH 64u
int osvgpu_twod_stretch_valid(const osvgpu_twod_stretch *stretch);
/* Copies the part (x, y, width, height) of the destination rectangle. The
 * packet has osvgpu_encode_twod_rect's size and address positions. */
int osvgpu_encode_twod_stretch(const osvgpu_twod_surface *source,
    const osvgpu_twod_surface *destination, const osvgpu_twod_stretch *stretch,
    uint32_t x, uint32_t y, uint32_t width, uint32_t height, uint32_t *push,
    size_t capacity, size_t *written);
int osvgpu_encode_alloc_twod(uint8_t *dst, size_t dst_bytes, uint32_t sequence);
#if defined(OSVGPU_INTERNAL_GPUMMU) && OSVGPU_INTERNAL_GPUMMU
/* The same class as a child of a process's own channel (card #264): the
 * channel is `h_parent` and the object `h_object`, both in the process handle
 * range. param_len 0 as for the shared channel's object. Built only with
 * OSVGPU_INTERNAL_GPUMMU, so the default miniport is unchanged. */
int osvgpu_encode_alloc_twod_isolated(uint8_t *dst, size_t dst_bytes,
    uint32_t h_parent, uint32_t h_object, uint32_t sequence);
/* AMPERE_DMA_COPY_B as a child of a process's own channel (card #606), for
 * subchannel 4. param_len 8: version 0 and the copy-engine instance, as
 * osvgpu_encode_alloc_ce does on the COPY0 channel; `engine_instance` below
 * OSVGPU_VIRTUAL_CE_MAX_INSTANCE. Both handles in the process handle range. */
#define OSVGPU_VIRTUAL_CE_MAX_INSTANCE 10u
int osvgpu_encode_alloc_ce_isolated(uint8_t *dst, size_t dst_bytes,
    uint32_t h_parent, uint32_t h_object, uint32_t engine_instance,
    uint32_t sequence);
#endif
int osvgpu_encode_twod_rect(const osvgpu_twod_surface *source,
    const osvgpu_twod_surface *destination, uint32_t source_x, uint32_t source_y,
    uint32_t destination_x, uint32_t destination_y, uint32_t width,
    uint32_t height, uint32_t argb_fill, uint32_t *push, size_t capacity,
    size_t *written);
/* The same 1:1 rectangle with NV902D Y8 surfaces: one byte per texel, pitch in
 * bytes, integer coordinates. Both surfaces must be pitch-linear. */
int osvgpu_encode_twod_rect_y8(const osvgpu_twod_surface *source,
    const osvgpu_twod_surface *destination, uint32_t source_x, uint32_t source_y,
    uint32_t destination_x, uint32_t destination_y, uint32_t width,
    uint32_t height, uint32_t *push, size_t capacity, size_t *written);

/* Byte-exact linear Y8 copy on the existing 2D subchannel. A view names real
 * GPU backing: gpu_va and allocation_bytes are multiples of
 * OSVGPU_TWOD_BYTE_PITCH_ALIGNMENT (other views are refused). Offsets and
 * lengths are byte quantities; disjoint ranges of the same allocation are
 * supported. Every emitted surface, from its aligned base to base + pitch,
 * lies inside the view: the base is the accessed address rounded down and the
 * pitch ends at the accessed end rounded up, both to that alignment.
 *
 * With a 64-byte pitch FERMI_TWOD_A raises a class error (Xid 69) on Ada, the
 * channel dies and Windows stops with bugcheck 0x116, so both pitch-linear
 * views use 128-byte aligned bases and pitches.
 *
 * OSVGPU_TWOD_BYTE_COPY_MAX is the largest request, unchanged from the first
 * COPY_BUFFER protocol (user mode up to 2026.11.27.357 sends this much in one
 * packet). One rectangle carries at most OSVGPU_TWOD_BYTE_RECT_MAX bytes,
 * which keeps its pitch at or below 65408 with either 127-byte prefix; a
 * longer request is emitted as two rectangles. `capacity` must hold
 * osvgpu_twod_bytes_dwords(bytes) words. The caller chunks longer transfers
 * and owns scheduling/completion. This encoder does not establish Vulkan
 * resource validity or hardware admission. */
#define OSVGPU_TWOD_BYTE_PITCH_ALIGNMENT 128u
#define OSVGPU_TWOD_BYTE_RECT_MAX 65280u
#define OSVGPU_TWOD_BYTE_COPY_MAX (65535u - 63u)
#define OSVGPU_TWOD_BYTE_COPY_DWORDS (2u * OSVGPU_TWOD_COPY_DWORDS)
static inline uint32_t osvgpu_twod_bytes_dwords(uint32_t bytes)
{
    return bytes > OSVGPU_TWOD_BYTE_RECT_MAX ?
        OSVGPU_TWOD_BYTE_COPY_DWORDS : OSVGPU_TWOD_COPY_DWORDS;
}
typedef struct osvgpu_twod_buffer {
    uint64_t gpu_va, allocation_bytes;
} osvgpu_twod_buffer;
int osvgpu_encode_twod_bytes(const osvgpu_twod_buffer *source,
    const osvgpu_twod_buffer *destination, uint64_t source_offset,
    uint64_t destination_offset, uint32_t bytes, uint32_t *push,
    size_t capacity, size_t *written);

/* SET_OBJECT, one 4-byte CE copy, and a host release. The GPFIFO
 * entry addresses byte 0x40. Slot 0 is left alone. */
int osvgpu_encode_ce_dma(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
/* One bounded pitch-to-pitch copy with completion semaphore in the first push page. */
int osvgpu_encode_ce_dma_copy(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2],
                              uint64_t source_va, uint64_t destination_va,
                              uint32_t bytes, uint32_t completion_value);

/* A C7B5 copy from pitched 16-bit texels into a single-sample
 * C997 Z16 target. The submitter owns residency, physical alias checks,
 * cache transitions and completion. Coordinates are in texels. */
#define OSVGPU_CE_D16_UPLOAD_DWORDS 24u
int osvgpu_encode_ce_d16_upload(const osvgpu_twod_buffer *source,
    uint32_t source_offset, uint32_t source_pitch, uint64_t destination_va,
    uint32_t destination_bytes, uint32_t destination_width, uint32_t destination_height,
    uint32_t x, uint32_t y, uint32_t width, uint32_t height,
    uint32_t *push, size_t capacity, size_t *written);

typedef struct osvgpu_ce_d16_upload_region {
    uint32_t buffer_offset_bytes, buffer_row_pitch_bytes;
    uint32_t image_x, image_y, width, height;
} osvgpu_ce_d16_upload_region;

#define OSVGPU_CE_D16_BATCH_DWORDS (OSVGPU_CE_D16_UPLOAD_DWORDS + OSVGPU_HOST_SEMA_DWORDS)
/* Prepare one GPFIFO entry with the upload followed by a wait-for-idle host
 * release. The queue must wait for prior producers before publishing it and
 * observe the release before dispatching dependent work. The caller owns
 * physical alias checks, cache transitions and the lifetime of all mappings
 * and the private completion slot through retirement. */
int osvgpu_encode_ce_d16_batch(const osvgpu_twod_buffer *source,
    uint32_t buffer_bytes, const osvgpu_twod_buffer *destination,
    uint32_t image_width, uint32_t image_height, const osvgpu_ce_d16_upload_region *region,
    uint64_t push_va, uint64_t completion_va, uint32_t completion_value,
    uint32_t push[OSVGPU_CE_D16_BATCH_DWORDS], uint32_t entry[2]);

/* Inverse D16 transfer. The buffer's logical length bounds the last
 * destination row. The same queue, alias and cache obligations apply. */
int osvgpu_encode_ce_d16_readback_batch(const osvgpu_twod_buffer *image,
    const osvgpu_twod_buffer *buffer, uint32_t buffer_bytes,
    uint32_t image_width, uint32_t image_height, const osvgpu_ce_d16_upload_region *region,
    uint64_t push_va, uint64_t completion_va, uint32_t completion_value,
    uint32_t push[OSVGPU_CE_D16_BATCH_DWORDS], uint32_t entry[2]);

/* Transfer complete packed D24S8 samples in sample-space coordinates. */
int osvgpu_encode_ce_d24s8_batch(const osvgpu_twod_buffer *buffer,
    uint32_t buffer_bytes, const osvgpu_twod_buffer *image,
    uint32_t sample_width, uint32_t sample_height, const osvgpu_ce_d16_upload_region *region,
    uint64_t push_va, uint64_t completion_va, uint32_t completion_value,
    uint32_t push[OSVGPU_CE_D16_BATCH_DWORDS], uint32_t entry[2], int readback);

/* Same method shape as osvgpu_encode_ce_dma. The GPFIFO entry
 * addresses byte 0x88. Slots 0 and 1 are left alone. */
int osvgpu_encode_ce_dma2(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);
int osvgpu_encode_ce_dma3(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);

/* Same method shape as osvgpu_encode_ce_dma3. The GPFIFO entry
 * addresses byte 0x4c0. Slots 0 through 3 are left alone. */
int osvgpu_encode_ce_dma4(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);

/* Same method shape as osvgpu_encode_ce_dma4. The GPFIFO entry
 * addresses byte 0x580. Slots 0 through 4 are left alone. */
int osvgpu_encode_ce_dma5(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);

/* Same method shape as osvgpu_encode_ce_dma5. The GPFIFO entry
 * addresses byte 0x640. Slots 0 through 5 are left alone. */
int osvgpu_encode_ce_dma6(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);

/* Same method shape as osvgpu_encode_ce_dma6. The GPFIFO entry
 * addresses byte 0x700. Slots 0 through 6 are left alone. */
int osvgpu_encode_ce_dma7(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);

/* Same method shape as osvgpu_encode_ce_dma7. The GPFIFO entry
 * addresses byte 0x7c0. Slots 0 through 7 are left alone. */
int osvgpu_encode_ce_dma8(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);

/* Sixteen-byte copy. The GPFIFO entry addresses byte 0x880.
 * Slots 0 through 8 are left alone. */
int osvgpu_encode_ce_dma9(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);

/* Sixteen-byte copy. The GPFIFO entry addresses byte 0x940.
 * Slots 0 through 9 are left alone. */
int osvgpu_encode_ce_dma10(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);

/* Sixteen-byte copy. The GPFIFO entry addresses byte 0xa00.
 * Slots 0 through 10 are left alone. */
int osvgpu_encode_ce_dma11(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);

/* Sixteen-byte copy. The GPFIFO entry addresses byte 0xac0.
 * Slots 0 through 11 are left alone. */
int osvgpu_encode_ce_dma12(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);

/* Sixty-four-byte copy. The GPFIFO entry addresses byte 0xb80.
 * Slots 0 through 12 are left alone. */
int osvgpu_encode_ce_dma13(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);

/* Sixteen-byte copy into the second mapped page. The GPFIFO entry
 * addresses byte 0xc40. Slots 0 through 13 are left alone. */
int osvgpu_encode_ce_dma14(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);

/* Sixteen-byte copy from the second mapped page. The GPFIFO entry
 * addresses byte 0xd00. Slots 0 through 14 are left alone. */
int osvgpu_encode_ce_dma15(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);

/* Two-hundred-fifty-six-byte copy. The GPFIFO entry addresses byte
 * 0xdc0. Slots 0 through 15 are left alone. */
int osvgpu_encode_ce_dma16(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);

/* One-page copy. The GPFIFO entry addresses byte 0xe80. Slots 0
 * through 16 are left alone. */
int osvgpu_encode_ce_dma17(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2]);

/* Same inline copy as osvgpu_encode_host_copy, bound to the Ada object. */
int osvgpu_encode_host_gr_copy(uint32_t push[OSVGPU_COPY_DWORDS], uint32_t gp[2]);

/* SetObject, the inline copy, and a wait-for-idle semaphore. */
int osvgpu_encode_host_copy(uint32_t push[OSVGPU_COPY_DWORDS], uint32_t gp[2]);

typedef struct osvgpu_alloc_tsg {
    uint32_t h_client;
    uint32_t h_parent;
    uint32_t h_object;
    uint32_t h_class;
    uint32_t h_object_error;
    uint32_t h_vaspace;
} osvgpu_alloc_tsg;

int osvgpu_encode_alloc_tsg(uint8_t *dst, size_t dst_bytes,
                            const osvgpu_alloc_tsg *tsg, uint32_t sequence);
int osvgpu_encode_alloc_tsg_isolated(uint8_t *dst, size_t dst_bytes,
                            const osvgpu_alloc_tsg *tsg, uint32_t sequence);

/* NVENC0 channel group, channel, controls, encoder object and probe. */
typedef struct osvgpu_alloc_nvenc {
    uint32_t h_client;
    uint32_t h_parent;
    uint32_t h_object;
    uint32_t h_class;
    uint32_t size;
    uint32_t prohibit_multiple_instances;
    uint32_t engine_instance;
} osvgpu_alloc_nvenc;

int osvgpu_encode_alloc_nvenc_tsg(uint8_t *dst, size_t dst_bytes,
                                  const osvgpu_alloc_tsg *tsg, uint32_t sequence);
int osvgpu_encode_alloc_nvenc_channel(uint8_t *dst, size_t dst_bytes,
                                      const osvgpu_alloc_channel *channel,
                                      uint32_t sequence);
int osvgpu_encode_nvenc_schedule(uint8_t *dst, size_t dst_bytes,
                                 const osvgpu_schedule *sched, uint32_t sequence);
int osvgpu_encode_nvenc_work_token(uint8_t *dst, size_t dst_bytes,
                                   const osvgpu_work_token *token, uint32_t sequence);
int osvgpu_encode_alloc_nvenc(uint8_t *dst, size_t dst_bytes,
                              const osvgpu_alloc_nvenc *nvenc, uint32_t sequence);
int osvgpu_encode_nvenc_probe(uint32_t push[OSVGPU_NVENC_PROBE_DWORDS],
                              uint32_t gp[2], uint64_t push_gpu_va);

/* Second channel group, engine type COPY0. Same 0x70 envelope and the
 * same 0xc parameter block as the graphics group. The object handle
 * is not the live graphics group. */
int osvgpu_encode_alloc_ce_tsg(uint8_t *dst, size_t dst_bytes,
                               const osvgpu_alloc_tsg *tsg, uint32_t sequence);

typedef struct osvgpu_alloc_ctxshare {
    uint32_t h_client;
    uint32_t h_parent;
    uint32_t h_object;
    uint32_t h_class;
    uint32_t h_vaspace;
    uint32_t flags;
    uint32_t subctx_id;
} osvgpu_alloc_ctxshare;

int osvgpu_encode_alloc_ctxshare(uint8_t *dst, size_t dst_bytes,
                                 const osvgpu_alloc_ctxshare *share,
                                 uint32_t sequence);
int osvgpu_encode_alloc_ctxshare_isolated(uint8_t *dst, size_t dst_bytes,
                                 const osvgpu_alloc_ctxshare *share,
                                 uint32_t sequence);

/* Register program only. The caller must not apply it until the phase-3 gate. */
int osvgpu_build_ring_setup(osvgpu_store *dst, size_t cap, size_t *count,
                            uint32_t send_hi, uint32_t send_lo,
                            uint32_t recv_hi, uint32_t recv_lo);
int osvgpu_build_send_kick(osvgpu_store *dst, size_t cap, size_t *count,
                           int in_page, uint32_t put, uint32_t msg_hi, uint32_t msg_lo,
                           uint32_t *put_after);

/* After the consumer has advanced get, it still maps the descriptor at
 * send-page offset 0. This list replaces those 8 bytes and advances put
 * by one entry. It does not write get and it does not clear the page.
 * put is the current byte index and wraps at OSVGPU_RING_BYTES. The
 * descriptor stays at zero throughout; the receiver must also drain replies. */
int osvgpu_build_retained_next(osvgpu_store *dst, size_t cap, size_t *count,
                               uint32_t put, uint32_t msg_hi, uint32_t msg_lo,
                               uint32_t *put_after);

#endif
