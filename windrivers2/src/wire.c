#include "osvgpu/escape.h"
#include "osvgpu/mip_layout.h"
#include "osvgpu/wire.h"
#include "osvgpu_tessellation_draw.h"

#include <string.h>

_Static_assert(OSVGPU_RPC_HEADER_BYTES == 32, "rpc header is 8 dwords");
_Static_assert(OSVGPU_GUEST_INFO_BYTES == 792, "fn1 payload is 24 + 3*256");
_Static_assert(OSVGPU_GUEST_INFO_MESSAGE == 824, "fn1 message is header + payload");
_Static_assert(OSVGPU_ALLOC_ROOT_PAYLOAD == 0x6cu, "fn2 payload is 8 + 100");
_Static_assert(OSVGPU_ALLOC_ROOT_MESSAGE == 0x8cu, "fn2 message is header + payload");
_Static_assert(OSVGPU_SHARE_DEVICE_PAYLOAD == 0x40u, "fn32 payload is 0x40");
_Static_assert(OSVGPU_SHARE_DEVICE_MESSAGE == 0x60u, "fn32 message is header + payload");
_Static_assert(OSVGPU_SUBDEVICE_PAYLOAD == 0x28u, "fn19 payload is 0x28");
_Static_assert(OSVGPU_SUBDEVICE_MESSAGE == 0x48u, "fn19 message is header + payload");
_Static_assert(OSVGPU_STATIC_INFO_PAYLOAD == 0xf60u, "fn51 payload is 0xf60");
_Static_assert(OSVGPU_STATIC_INFO_MESSAGE == 0xf80u, "fn51 message is header + payload");
_Static_assert(OSVGPU_STATIC_INFO_MESSAGE <= 4096u, "fn51 message fits one page");
_Static_assert(OSVGPU_FB_PROFILE_MESSAGE == 0x38u, "fn80 profile query is 0x38");
_Static_assert(OSVGPU_STATIC_WINDOW_MESSAGE(OSVGPU_STATIC_WINDOW_MAX_BYTES) <= 4096u,
               "fn80 window fits one page");
_Static_assert(OSVGPU_ALLOC_MEMORY_PAYLOAD == 0x38u, "fn4 payload is 0x38");
_Static_assert(OSVGPU_ALLOC_MEMORY_MESSAGE == 0x58u, "fn4 message is header + payload");
_Static_assert(OSVGPU_ALLOC_MEMORY_WIRE == 0x60u, "fn4 wire holds one page number");
_Static_assert(OSVGPU_ALLOC_MEMORY_WIRE <= 4096u, "fn4 wire fits one page");
_Static_assert(OSVGPU_FREE_MESSAGE == 0x30u, "fn10 is header + NVOS00 params");
_Static_assert(OSVGPU_CTX_DMA_PAYLOAD == 0x38u, "fn5 payload is 0x38");
_Static_assert(OSVGPU_CTX_DMA_MESSAGE == 0x58u, "fn5 message is header + payload");
_Static_assert(OSVGPU_ALLOC_OBJECT_PAYLOAD == 0x50u, "fn9 payload meets the 0x50 floor");
_Static_assert(OSVGPU_ALLOC_OBJECT_MESSAGE == 0x70u, "fn9 message is header + 0x50");
_Static_assert(OSVGPU_VAS_PARAM_LEN == 0x20u, "fn9 vas param_len is 0x20");
_Static_assert(OSVGPU_VIRTMEM_PAYLOAD == 0x60u, "fn52 payload is 0x60");
_Static_assert(OSVGPU_VIRTMEM_MESSAGE == 0x80u, "fn52 message is header + 0x60");
_Static_assert(OSVGPU_VIRT_FLAGS == 0x00088000u, "fn52 flags keep the virtual bit");
_Static_assert((OSVGPU_VIRT_FLAGS & 0x00080000u) != 0, "fn52 virtual flag is bit 19");
_Static_assert(OSVGPU_MAP_DMA_PAYLOAD == 0x38u, "fn14 payload is 0x38");
_Static_assert(OSVGPU_MAP_DMA_MESSAGE == 0x58u, "fn14 message is header + 0x38");
_Static_assert(OSVGPU_CHANNEL_MESSAGE == 0x118u, "fn6 message is header + 0xf8");
_Static_assert(OSVGPU_SCHEDULE_MESSAGE == 0x30u, "fn97 message is header + 0x10");
_Static_assert(OSVGPU_TOKEN_MESSAGE == 0x2cu, "fn186 message is header + 0x0c");
_Static_assert(OSVGPU_MAP_DMA_FLAGS == 0x8110u, "fn14 flags are fixed, snoop, 4k");
_Static_assert(OSVGPU_TSG_PARAM_LEN == 0xcu, "tsg param block is 12 bytes");
_Static_assert(OSVGPU_CTXSHARE_PARAM_LEN == 0xcu, "ctxshare param block is 12 bytes");
_Static_assert(OSVGPU_ALLOC_OBJECT_MESSAGE == 0x70u, "fn9 message is header + 0x50");
_Static_assert(OSVGPU_CE_COPY_PARAM_LEN == 8u, "copy class param block is 8 bytes");

static void put_u32(uint8_t *dst, uint32_t value)
{
    memcpy(dst, &value, 4);
}

static void put_u64(uint8_t *dst, uint64_t value)
{
    memcpy(dst, &value, 8);
}

static uint32_t get_u32(const uint8_t *src)
{
    uint32_t value;
    memcpy(&value, src, 4);
    return value;
}

int osvgpu_admit_pci(uint16_t vendor, uint16_t device, uint32_t bar0_bytes)
{
    if (vendor != OSVGPU_PCI_VENDOR_NVIDIA)
        return OSVGPU_ERR_FORMAT;
    if (device != OSVGPU_PCI_DEVICE_W11_04)
        return OSVGPU_ERR_FORMAT;
    if (bar0_bytes != OSVGPU_BAR0_BYTES)
        return OSVGPU_ERR_RANGE;
    return OSVGPU_OK;
}

int osvgpu_ring_desc_encode(uint64_t pfn, int in_page, uint32_t *hi, uint32_t *lo)
{
    uint32_t flags;

    if (hi == NULL || lo == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (pfn > 0xffffffffffull)
        return OSVGPU_ERR_RANGE;
    flags = OSVGPU_DESC_BASIC;
    if (in_page)
        flags |= OSVGPU_DESC_IN_PAGE;
    if ((flags & OSVGPU_DESC_REJECT_SIZE) != 0)
        return OSVGPU_ERR_FORMAT;
    *hi = (uint32_t)((pfn >> 20) & 0xfffffu);
    *lo = (uint32_t)(((pfn & 0xfffffu) << 12) | flags);
    return OSVGPU_OK;
}

int osvgpu_ring_desc_decode(uint32_t hi, uint32_t lo, uint64_t *pfn, int *in_page)
{
    uint64_t page;

    if (pfn == NULL || in_page == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if ((lo & OSVGPU_DESC_VALID) == 0)
        return OSVGPU_ERR_FORMAT;
    if ((lo & OSVGPU_DESC_REJECT_SIZE) != 0)
        return OSVGPU_ERR_FORMAT;
    page = (((uint64_t)(hi & 0xfffffu)) << 32) | (uint64_t)(lo & 0xfffff000u);
    *pfn = page >> 12;
    *in_page = (lo & OSVGPU_DESC_IN_PAGE) != 0;
    return OSVGPU_OK;
}

uint32_t osvgpu_ring_advance_put(uint32_t put)
{
    return (put + OSVGPU_RING_ENTRY_BYTES) % OSVGPU_RING_BYTES;
}

void osvgpu_header_write(uint8_t dst[OSVGPU_RPC_HEADER_BYTES],
                         uint32_t function, uint32_t length, uint32_t sequence)
{
    memset(dst, 0, OSVGPU_RPC_HEADER_BYTES);
    put_u32(dst + 0, OSVGPU_RPC_VERSION_V03_00);
    put_u32(dst + 4, OSVGPU_RPC_SIGNATURE);
    put_u32(dst + 8, length);
    put_u32(dst + 12, function);
    put_u32(dst + 16, OSVGPU_RPC_RESULT_PENDING);
    put_u32(dst + 20, OSVGPU_RPC_RESULT_PENDING);
    put_u32(dst + 24, sequence);
    put_u32(dst + 28, 0);
}

int osvgpu_header_read(const uint8_t *src, size_t src_bytes, osvgpu_header *out)
{
    if (src == NULL || out == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (src_bytes < OSVGPU_RPC_HEADER_BYTES)
        return OSVGPU_ERR_RANGE;
    out->version = get_u32(src + 0);
    out->signature = get_u32(src + 4);
    out->length = get_u32(src + 8);
    out->function = get_u32(src + 12);
    out->rpc_result = get_u32(src + 16);
    out->rpc_result_private = get_u32(src + 20);
    out->sequence = get_u32(src + 24);
    out->spare = get_u32(src + 28);
    if (out->version != OSVGPU_RPC_VERSION_V03_00)
        return OSVGPU_ERR_FORMAT;
    if (out->signature != OSVGPU_RPC_SIGNATURE)
        return OSVGPU_ERR_FORMAT;
    if (out->length < OSVGPU_RPC_HEADER_BYTES || out->length > src_bytes)
        return OSVGPU_ERR_RANGE;
    return OSVGPU_OK;
}

static int copy_field(uint8_t *dst, const char *text)
{
    size_t n;

    if (text == NULL)
        return OSVGPU_ERR_ARGUMENT;
    n = strlen(text);
    if (n >= OSVGPU_GUEST_INFO_FIELD)
        return OSVGPU_ERR_RANGE;
    memset(dst, 0, OSVGPU_GUEST_INFO_FIELD);
    memcpy(dst, text, n);
    return OSVGPU_OK;
}

int osvgpu_encode_guest_info(uint8_t *dst, size_t dst_bytes,
                             const osvgpu_guest_info *info, uint32_t sequence)
{
    uint8_t *payload;
    int status;

    if (dst == NULL || info == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (dst_bytes < OSVGPU_GUEST_INFO_MESSAGE)
        return OSVGPU_ERR_RANGE;
    memset(dst, 0, OSVGPU_GUEST_INFO_MESSAGE);
    osvgpu_header_write(dst, OSVGPU_FN_SET_GUEST_SYSTEM_INFO,
                        OSVGPU_GUEST_INFO_MESSAGE, sequence);
    payload = dst + OSVGPU_RPC_HEADER_BYTES;
    put_u32(payload + 0, info->vgx_major);
    put_u32(payload + 4, info->vgx_minor);
    put_u32(payload + 8, OSVGPU_GUEST_INFO_FIELD);
    put_u32(payload + 12, OSVGPU_GUEST_INFO_FIELD);
    put_u32(payload + 16, OSVGPU_GUEST_INFO_FIELD);
    put_u32(payload + 20, info->changelist);
    status = copy_field(payload + 24, info->driver_version);
    if (status != OSVGPU_OK)
        return status;
    status = copy_field(payload + 24 + OSVGPU_GUEST_INFO_FIELD, info->guest_version);
    if (status != OSVGPU_OK)
        return status;
    status = copy_field(payload + 24 + 2 * OSVGPU_GUEST_INFO_FIELD, info->guest_title);
    return status;
}

int osvgpu_encode_alloc_root(uint8_t *dst, size_t dst_bytes,
                             const osvgpu_alloc_root *root, uint32_t sequence)
{
    size_t n;
    uint8_t *payload;

    if (dst == NULL || root == NULL || root->process_name == NULL)
        return OSVGPU_ERR_ARGUMENT;
    n = strlen(root->process_name);
    if (n >= OSVGPU_PROC_NAME_BYTES)
        return OSVGPU_ERR_RANGE;
    if (dst_bytes < OSVGPU_ALLOC_ROOT_MESSAGE)
        return OSVGPU_ERR_RANGE;
    memset(dst, 0, OSVGPU_ALLOC_ROOT_MESSAGE);
    osvgpu_header_write(dst, OSVGPU_FN_ALLOC_ROOT, OSVGPU_ALLOC_ROOT_MESSAGE, sequence);
    payload = dst + OSVGPU_RPC_HEADER_BYTES;
    put_u32(payload + 0, root->h_client);
    put_u32(payload + 4, root->process_id);
    memcpy(payload + 8, root->process_name, n);
    return OSVGPU_OK;
}

int osvgpu_encode_share_device(uint8_t *dst, size_t dst_bytes,
                               const osvgpu_share_device *dev, uint32_t sequence)
{
    uint8_t *payload;

    if (dst == NULL || dev == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (dev->h_client == dev->h_device)
        return OSVGPU_ERR_ARGUMENT;
    if (dev->h_class != OSVGPU_NV01_DEVICE_0)
        return OSVGPU_ERR_FORMAT;
    if (dst_bytes < OSVGPU_SHARE_DEVICE_MESSAGE)
        return OSVGPU_ERR_RANGE;
    memset(dst, 0, OSVGPU_SHARE_DEVICE_MESSAGE);
    osvgpu_header_write(dst, OSVGPU_FN_ALLOC_SHARE_DEVICE,
                        OSVGPU_SHARE_DEVICE_MESSAGE, sequence);
    payload = dst + OSVGPU_RPC_HEADER_BYTES;
    put_u32(payload + 0x00, dev->h_client);
    put_u32(payload + 0x04, dev->h_device);
    put_u32(payload + 0x08, dev->h_class);
    put_u32(payload + 0x18, dev->share_client);
    put_u32(payload + 0x1c, dev->h_target_client);
    put_u32(payload + 0x20, dev->h_target_device);
    put_u32(payload + 0x24, dev->flags);
    put_u32(payload + 0x28, (uint32_t)dev->va_space_size);
    put_u32(payload + 0x2c, (uint32_t)(dev->va_space_size >> 32));
    put_u32(payload + 0x30, dev->va_mode);
    return OSVGPU_OK;
}

int osvgpu_encode_subdevice(uint8_t *dst, size_t dst_bytes,
                            const osvgpu_subdevice *sub, uint32_t sequence)
{
    uint8_t *payload;

    if (dst == NULL || sub == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (sub->subdevice_id > 7u)
        return OSVGPU_ERR_RANGE;
    if (sub->h_subdevice == sub->h_client || sub->h_subdevice == sub->h_device)
        return OSVGPU_ERR_ARGUMENT;
    if (sub->h_class != OSVGPU_NV20_SUBDEVICE_0)
        return OSVGPU_ERR_FORMAT;
    if (dst_bytes < OSVGPU_SUBDEVICE_MESSAGE)
        return OSVGPU_ERR_RANGE;
    memset(dst, 0, OSVGPU_SUBDEVICE_MESSAGE);
    osvgpu_header_write(dst, OSVGPU_FN_ALLOC_SUBDEVICE,
                        OSVGPU_SUBDEVICE_MESSAGE, sequence);
    payload = dst + OSVGPU_RPC_HEADER_BYTES;
    put_u32(payload + 0x00, sub->subdevice_id);
    put_u32(payload + 0x08, sub->h_client);
    put_u32(payload + 0x0c, sub->h_device);
    put_u32(payload + 0x10, sub->h_subdevice);
    put_u32(payload + 0x14, sub->h_class);
    return OSVGPU_OK;
}

int osvgpu_encode_static_info(uint8_t *dst, size_t dst_bytes, uint32_t sequence)
{
    if (dst == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (dst_bytes < OSVGPU_STATIC_INFO_MESSAGE)
        return OSVGPU_ERR_RANGE;
    memset(dst, 0, OSVGPU_STATIC_INFO_MESSAGE);
    osvgpu_header_write(dst, OSVGPU_FN_GET_STATIC_INFO,
                        OSVGPU_STATIC_INFO_MESSAGE, sequence);
    return OSVGPU_OK;
}

int osvgpu_encode_fb_profile_query(uint8_t *dst, size_t dst_bytes, uint32_t sequence)
{
    uint8_t *payload;

    if (dst == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (dst_bytes < OSVGPU_FB_PROFILE_MESSAGE)
        return OSVGPU_ERR_RANGE;
    osvgpu_header_write(dst, OSVGPU_FN_GET_CONSOLIDATED_STATIC_INFO,
                        OSVGPU_FB_PROFILE_MESSAGE, sequence);
    payload = dst + OSVGPU_RPC_HEADER_BYTES;
    put_u32(payload, OSVGPU_FB_PROFILE_OFFSET);
    put_u32(payload + 4, OSVGPU_FB_PROFILE_BYTES);
    memset(payload + 8, 0, OSVGPU_FB_PROFILE_BYTES);
    return OSVGPU_OK;
}

int osvgpu_encode_static_window(uint8_t *dst, size_t dst_bytes, uint32_t function,
                                uint32_t offset, uint32_t bytes, uint32_t sequence)
{
    uint8_t *payload;

    if (dst == NULL || bytes == 0 || bytes > OSVGPU_STATIC_WINDOW_MAX_BYTES ||
        (function != OSVGPU_FN_GET_CONSOLIDATED_STATIC_INFO &&
         function != OSVGPU_FN_GET_CONSOLIDATED_GR_STATIC_INFO))
        return OSVGPU_ERR_ARGUMENT;
    if (dst_bytes < OSVGPU_STATIC_WINDOW_MESSAGE(bytes))
        return OSVGPU_ERR_RANGE;
    osvgpu_header_write(dst, function, OSVGPU_STATIC_WINDOW_MESSAGE(bytes), sequence);
    payload = dst + OSVGPU_RPC_HEADER_BYTES;
    put_u32(payload, offset);
    put_u32(payload + 4, bytes);
    memset(payload + 8, 0, bytes);
    return OSVGPU_OK;
}

int osvgpu_encode_alloc_memory(uint8_t *dst, size_t dst_bytes,
                               const osvgpu_alloc_memory *mem, uint32_t sequence)
{
    uint8_t *payload;

    if (dst == NULL || mem == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->h_client == 0 || mem->h_device == 0 || mem->h_memory == 0 ||
        mem->page_pfn == 0)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->h_client == mem->h_device || mem->h_memory == mem->h_client ||
        mem->h_memory == mem->h_device)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->h_class != OSVGPU_NV01_MEMORY_SYSTEM || mem->flags != 0 ||
        mem->format != 0)
        return OSVGPU_ERR_FORMAT;
    if (mem->pte_adjust != 0 || mem->length != OSVGPU_PAGE_BYTES ||
        mem->page_count != 1u)
        return OSVGPU_ERR_RANGE;
    if (dst_bytes < OSVGPU_ALLOC_MEMORY_WIRE)
        return OSVGPU_ERR_RANGE;
    memset(dst, 0, OSVGPU_ALLOC_MEMORY_WIRE);
    osvgpu_header_write(dst, OSVGPU_FN_ALLOC_MEMORY,
                        OSVGPU_ALLOC_MEMORY_MESSAGE, sequence);
    payload = dst + OSVGPU_RPC_HEADER_BYTES;
    put_u32(payload + 0x00, mem->h_client);
    put_u32(payload + 0x04, mem->h_device);
    put_u32(payload + 0x08, mem->h_memory);
    put_u32(payload + 0x0c, mem->h_class);
    put_u32(payload + 0x10, mem->flags);
    put_u32(payload + 0x14, mem->pte_adjust);
    put_u32(payload + 0x18, mem->format);
    put_u64(payload + 0x20, mem->length);
    put_u32(payload + 0x28, mem->page_count);
    /* idr 0 in the low bits, page count in the high 16 bits. */
    put_u32(payload + 0x30, mem->page_count << 16);
    put_u64(payload + 0x38, mem->page_pfn);
    return OSVGPU_OK;
}

int osvgpu_encode_alloc_memory_pages(uint8_t *dst, size_t dst_bytes,
                                     const osvgpu_alloc_memory *mem,
                                     const uint64_t *page_pfns,
                                     uint32_t page_count,
                                     uint32_t sequence)
{
    uint8_t *payload;
    size_t pfn_bytes;
    size_t wire_bytes;
    uint32_t i;

    if (dst == NULL || mem == NULL || page_pfns == NULL || page_count == 0)
        return OSVGPU_ERR_ARGUMENT;
    if (page_count > (OSVGPU_PAGE_BYTES - OSVGPU_ALLOC_MEMORY_MESSAGE) /
                         sizeof(uint64_t))
        return OSVGPU_ERR_RANGE;
    if (mem->h_client == 0 || mem->h_device == 0 || mem->h_memory == 0 ||
        mem->h_class != OSVGPU_NV01_MEMORY_SYSTEM || mem->flags != 0 ||
        mem->pte_adjust != 0 ||
        (mem->format != 0 && mem->format != OSVGPU_PTE_KIND_Z16 &&
         mem->format != OSVGPU_PTE_KIND_S8Z24 &&
         mem->format != OSVGPU_PTE_KIND_ZF32_X24S8 &&
         mem->format != OSVGPU_PTE_KIND_Z24S8 &&
         mem->format != OSVGPU_PTE_KIND_GENERIC_MEMORY) || mem->length == 0 ||
        mem->page_count != page_count || mem->length >
            (uint64_t)page_count * OSVGPU_PAGE_BYTES)
        return OSVGPU_ERR_FORMAT;
    if (mem->h_client == mem->h_device || mem->h_memory == mem->h_client ||
        mem->h_memory == mem->h_device)
        return OSVGPU_ERR_ARGUMENT;

    pfn_bytes = (size_t)page_count * sizeof(uint64_t);
    wire_bytes = OSVGPU_ALLOC_MEMORY_MESSAGE + pfn_bytes;
    if (dst_bytes < wire_bytes)
        return OSVGPU_ERR_RANGE;
    for (i = 0; i < page_count; ++i) {
        if (page_pfns[i] == 0)
            return OSVGPU_ERR_ARGUMENT;
    }

    memset(dst, 0, wire_bytes);
    osvgpu_header_write(dst, OSVGPU_FN_ALLOC_MEMORY,
                        OSVGPU_ALLOC_MEMORY_MESSAGE, sequence);
    payload = dst + OSVGPU_RPC_HEADER_BYTES;
    put_u32(payload + 0x00, mem->h_client);
    put_u32(payload + 0x04, mem->h_device);
    put_u32(payload + 0x08, mem->h_memory);
    put_u32(payload + 0x0c, mem->h_class);
    put_u32(payload + 0x10, mem->flags);
    put_u32(payload + 0x14, mem->pte_adjust);
    put_u32(payload + 0x18, mem->format);
    put_u64(payload + 0x20, mem->length);
    put_u32(payload + 0x28, page_count);
    put_u32(payload + 0x30, page_count << 16);
    for (i = 0; i < page_count; ++i)
        put_u64(dst + OSVGPU_ALLOC_MEMORY_MESSAGE + i * sizeof(uint64_t),
                page_pfns[i]);
    return OSVGPU_OK;
}

int osvgpu_encode_alloc_memory_indirect(uint8_t *dst, size_t dst_bytes,
    const osvgpu_alloc_memory *mem, const uint64_t *table_pfns,
    uint32_t table_count, uint32_t sequence)
{
    osvgpu_alloc_memory root;
    uint32_t expected;
    int status;
    if (mem == NULL || table_pfns == NULL || mem->page_count == 0)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->page_count > OSVGPU_TRANSPORT_MAX_PAGES)
        return OSVGPU_ERR_RANGE;
    expected = (mem->page_count + OSVGPU_PFN_TABLE_ENTRIES - 1u) /
        OSVGPU_PFN_TABLE_ENTRIES;
    if (table_count != expected || mem->length == 0 ||
        mem->length > (uint64_t)mem->page_count * OSVGPU_PAGE_BYTES)
        return OSVGPU_ERR_FORMAT;
    for (uint32_t i = 0; i < table_count; ++i)
        if (table_pfns[i] == 0 || table_pfns[i] == 0xffffffffu ||
            table_pfns[i] > (UINT64_MAX >> 12))
            return OSVGPU_ERR_ARGUMENT;
    root = *mem;
    root.page_count = table_count;
    root.length = (uint64_t)table_count * OSVGPU_PAGE_BYTES;
    status = osvgpu_encode_alloc_memory_pages(dst, dst_bytes, &root,
        table_pfns, table_count, sequence);
    if (status != OSVGPU_OK)
        return status;
    put_u64(dst + OSVGPU_RPC_HEADER_BYTES + 0x20, mem->length);
    put_u32(dst + OSVGPU_RPC_HEADER_BYTES + 0x28, mem->page_count);
    put_u32(dst + OSVGPU_RPC_HEADER_BYTES + 0x30, (table_count << 16) | 1u);
    return OSVGPU_OK;
}

int osvgpu_encode_free_object(uint8_t *dst, size_t dst_bytes,
                              const osvgpu_free_object *object,
                              uint32_t sequence)
{
    uint8_t *payload;

    if (dst == NULL || object == NULL || object->h_client == 0 ||
        object->h_parent == 0 || object->h_object == 0)
        return OSVGPU_ERR_ARGUMENT;
    if (object->h_client == object->h_parent ||
        object->h_client == object->h_object ||
        object->h_parent == object->h_object)
        return OSVGPU_ERR_ARGUMENT;
    if (dst_bytes < OSVGPU_FREE_MESSAGE)
        return OSVGPU_ERR_RANGE;

    memset(dst, 0, OSVGPU_FREE_MESSAGE);
    osvgpu_header_write(dst, OSVGPU_FN_FREE, OSVGPU_FREE_MESSAGE, sequence);
    payload = dst + OSVGPU_RPC_HEADER_BYTES;
    put_u32(payload, object->h_client);
    put_u32(payload + 4, object->h_parent);
    put_u32(payload + 8, object->h_object);
    return OSVGPU_OK;
}

int osvgpu_encode_free_client(uint8_t *dst, size_t dst_bytes, uint32_t h_client,
                              uint32_t h_parent, uint32_t sequence)
{
    uint8_t *payload;

    if (dst == NULL || h_client == 0 || (h_parent != 0 && h_parent != h_client))
        return OSVGPU_ERR_ARGUMENT;
    if (dst_bytes < OSVGPU_FREE_MESSAGE)
        return OSVGPU_ERR_RANGE;

    memset(dst, 0, OSVGPU_FREE_MESSAGE);
    osvgpu_header_write(dst, OSVGPU_FN_FREE, OSVGPU_FREE_MESSAGE, sequence);
    payload = dst + OSVGPU_RPC_HEADER_BYTES;
    put_u32(payload, h_client);
    put_u32(payload + 4, h_parent);
    put_u32(payload + 8, h_client);
    return OSVGPU_OK;
}

int osvgpu_encode_unloading_guest_driver(uint8_t *dst, size_t dst_bytes,
                                         uint32_t sequence)
{
    if (dst == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (dst_bytes < OSVGPU_UNLOADING_MESSAGE)
        return OSVGPU_ERR_RANGE;
    memset(dst, 0, OSVGPU_UNLOADING_MESSAGE);
    osvgpu_header_write(dst, OSVGPU_FN_UNLOADING_GUEST_DRIVER,
                        OSVGPU_UNLOADING_MESSAGE, sequence);
    return OSVGPU_OK;
}

int osvgpu_encode_set_surface_properties(uint8_t *dst, size_t dst_bytes,
    const osvgpu_surface_properties *surface, uint32_t sequence)
{
    if (dst == NULL || surface == NULL || surface->h_client == 0 ||
        surface->is_primary > 1)
        return OSVGPU_ERR_ARGUMENT;
    if (dst_bytes < OSVGPU_SET_SURFACE_MESSAGE)
        return OSVGPU_ERR_RANGE;

    const uint32_t fields[] = {
        surface->h_client, surface->head_index, surface->is_primary,
        surface->framebuffer_offset, surface->surface_type, surface->block_height,
        surface->encoded_pitch, surface->format, surface->width, surface->height,
        surface->rect_x, surface->rect_y, surface->rect_width, surface->rect_height,
        surface->size, surface->kind, surface->h_resource_device,
        surface->h_resource, surface->effective_fb_page_size,
    };
    osvgpu_header_write(dst, OSVGPU_FN_SET_SURFACE_PROPERTIES,
                        OSVGPU_SET_SURFACE_MESSAGE, sequence);
    for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); ++i)
        put_u32(dst + OSVGPU_RPC_HEADER_BYTES + 4 * i, fields[i]);
    return OSVGPU_OK;
}

int osvgpu_encode_cleanup_surface(uint8_t *dst, size_t dst_bytes,
    uint32_t head_index, uint32_t blanking_enabled, uint32_t sequence)
{
    if (dst == NULL || blanking_enabled > 1)
        return OSVGPU_ERR_ARGUMENT;
    if (dst_bytes < OSVGPU_CLEANUP_SURFACE_MESSAGE)
        return OSVGPU_ERR_RANGE;

    osvgpu_header_write(dst, OSVGPU_FN_CLEANUP_SURFACE,
                        OSVGPU_CLEANUP_SURFACE_MESSAGE, sequence);
    put_u32(dst + OSVGPU_RPC_HEADER_BYTES, head_index);
    put_u32(dst + OSVGPU_RPC_HEADER_BYTES + 4, blanking_enabled);
    return OSVGPU_OK;
}

static int ce_push_pfn_taken(uint32_t pfn)
{
    return pfn == 0x27fc4cu || pfn == 0x27fc4bu || pfn == 0x27fc4au ||
           pfn == 0x27fc49u || pfn == 0x27fc48u || pfn == 0x27fc47u ||
           pfn == 0x27fc46u || pfn == 0x27fc45u || pfn == 0x27fe3fu ||
           pfn == 0x27fe3eu || pfn == 0x27fe3du || pfn == 0x27fe3cu ||
           pfn == OSVGPU_CE_USERD_PFN || pfn == OSVGPU_CE_GPFIFO_PFN;
}

int osvgpu_encode_alloc_ce_push(uint8_t *dst, size_t dst_bytes,
                                const osvgpu_alloc_memory *mem, uint32_t sequence)
{
    if (mem == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->h_memory != OSVGPU_CE_PUSH_H_MEMORY)
        return OSVGPU_ERR_FORMAT;
    if (ce_push_pfn_taken(mem->page_pfn))
        return OSVGPU_ERR_RANGE;
    return osvgpu_encode_alloc_memory(dst, dst_bytes, mem, sequence);
}

static int ce_dst_pfn_taken(uint32_t pfn)
{
    return ce_push_pfn_taken(pfn) || pfn == OSVGPU_CE_PUSH_PFN;
}

int osvgpu_encode_alloc_ce_dst(uint8_t *dst, size_t dst_bytes,
                               const osvgpu_alloc_memory *mem, uint32_t sequence)
{
    if (mem == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->h_memory != OSVGPU_CE_DST_H_MEMORY)
        return OSVGPU_ERR_FORMAT;
    if (ce_dst_pfn_taken(mem->page_pfn))
        return OSVGPU_ERR_RANGE;
    return osvgpu_encode_alloc_memory(dst, dst_bytes, mem, sequence);
}

static int ce_dst2_pfn_taken(uint32_t pfn)
{
    return ce_dst_pfn_taken(pfn) || pfn == 0x27fe38u;
}

int osvgpu_encode_alloc_ce_dst2(uint8_t *dst, size_t dst_bytes,
                                const osvgpu_alloc_memory *mem, uint32_t sequence)
{
    if (mem == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->h_memory != OSVGPU_CE_DST2_H_MEMORY)
        return OSVGPU_ERR_FORMAT;
    if (ce_dst2_pfn_taken(mem->page_pfn))
        return OSVGPU_ERR_RANGE;
    return osvgpu_encode_alloc_memory(dst, dst_bytes, mem, sequence);
}

static int ce_push2_pfn_taken(uint32_t pfn)
{
    return ce_dst2_pfn_taken(pfn) || pfn == 0x27fe37u;
}

static int ce_push3_pfn_taken(uint32_t pfn)
{
    return ce_push2_pfn_taken(pfn) || pfn == 0x27fe36u;
}

int osvgpu_encode_alloc_ce_push2(uint8_t *dst, size_t dst_bytes,
                                 const osvgpu_alloc_memory *mem, uint32_t sequence)
{
    if (mem == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->h_memory != OSVGPU_CE_PUSH2_H_MEMORY)
        return OSVGPU_ERR_FORMAT;
    if (ce_push2_pfn_taken(mem->page_pfn))
        return OSVGPU_ERR_RANGE;
    return osvgpu_encode_alloc_memory(dst, dst_bytes, mem, sequence);
}

int osvgpu_encode_alloc_ce_push3(uint8_t *dst, size_t dst_bytes,
                                 const osvgpu_alloc_memory *mem, uint32_t sequence)
{
    if (mem == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->h_memory != OSVGPU_CE_PUSH3_H_MEMORY)
        return OSVGPU_ERR_FORMAT;
    if (ce_push3_pfn_taken(mem->page_pfn))
        return OSVGPU_ERR_RANGE;
    return osvgpu_encode_alloc_memory(dst, dst_bytes, mem, sequence);
}

static int ce_push4_pfn_taken(uint32_t pfn)
{
    return ce_push3_pfn_taken(pfn) || pfn == 0x27fe35u;
}

int osvgpu_encode_alloc_ce_push4(uint8_t *dst, size_t dst_bytes,
                                 const osvgpu_alloc_memory *mem, uint32_t sequence)
{
    if (mem == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->h_memory != OSVGPU_CE_PUSH4_H_MEMORY)
        return OSVGPU_ERR_FORMAT;
    if (ce_push4_pfn_taken(mem->page_pfn))
        return OSVGPU_ERR_RANGE;
    return osvgpu_encode_alloc_memory(dst, dst_bytes, mem, sequence);
}

static int ce_push5_pfn_taken(uint32_t pfn)
{
    return ce_push4_pfn_taken(pfn) || pfn == 0x27fe34u;
}

int osvgpu_encode_alloc_ce_push5(uint8_t *dst, size_t dst_bytes,
                                 const osvgpu_alloc_memory *mem, uint32_t sequence)
{
    if (mem == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->h_memory != OSVGPU_CE_PUSH5_H_MEMORY)
        return OSVGPU_ERR_FORMAT;
    if (ce_push5_pfn_taken(mem->page_pfn))
        return OSVGPU_ERR_RANGE;
    return osvgpu_encode_alloc_memory(dst, dst_bytes, mem, sequence);
}

static int ce_push6_pfn_taken(uint32_t pfn)
{
    return ce_push5_pfn_taken(pfn) || pfn == 0x27fe33u;
}

int osvgpu_encode_alloc_ce_push6(uint8_t *dst, size_t dst_bytes,
                                 const osvgpu_alloc_memory *mem, uint32_t sequence)
{
    if (mem == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->h_memory != OSVGPU_CE_PUSH6_H_MEMORY)
        return OSVGPU_ERR_FORMAT;
    if (ce_push6_pfn_taken(mem->page_pfn))
        return OSVGPU_ERR_RANGE;
    return osvgpu_encode_alloc_memory(dst, dst_bytes, mem, sequence);
}

static int ce_push7_pfn_taken(uint32_t pfn)
{
    return ce_push6_pfn_taken(pfn) || pfn == 0x27fe32u;
}

static int ce_push8_pfn_taken(uint32_t pfn)
{
    return ce_push7_pfn_taken(pfn) || pfn == 0x27fe31u;
}

int osvgpu_encode_alloc_ce_push7(uint8_t *dst, size_t dst_bytes,
                                 const osvgpu_alloc_memory *mem, uint32_t sequence)
{
    if (mem == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->h_memory != OSVGPU_CE_PUSH7_H_MEMORY)
        return OSVGPU_ERR_FORMAT;
    if (ce_push7_pfn_taken(mem->page_pfn))
        return OSVGPU_ERR_RANGE;
    return osvgpu_encode_alloc_memory(dst, dst_bytes, mem, sequence);
}

int osvgpu_encode_alloc_ce_push8(uint8_t *dst, size_t dst_bytes,
                                 const osvgpu_alloc_memory *mem, uint32_t sequence)
{
    if (mem == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->h_memory != OSVGPU_CE_PUSH8_H_MEMORY)
        return OSVGPU_ERR_FORMAT;
    if (ce_push8_pfn_taken(mem->page_pfn))
        return OSVGPU_ERR_RANGE;
    return osvgpu_encode_alloc_memory(dst, dst_bytes, mem, sequence);
}

static int ce_push9_pfn_taken(uint32_t pfn)
{
    return ce_push8_pfn_taken(pfn) || pfn == 0x27fc4du;
}

int osvgpu_encode_alloc_ce_push9(uint8_t *dst, size_t dst_bytes,
                                 const osvgpu_alloc_memory *mem, uint32_t sequence)
{
    if (mem == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->h_memory != OSVGPU_CE_PUSH9_H_MEMORY)
        return OSVGPU_ERR_FORMAT;
    if (ce_push9_pfn_taken(mem->page_pfn))
        return OSVGPU_ERR_RANGE;
    return osvgpu_encode_alloc_memory(dst, dst_bytes, mem, sequence);
}

static int ce_push10_pfn_taken(uint32_t pfn)
{
    return ce_push9_pfn_taken(pfn) || pfn == 0x27fc44u;
}

int osvgpu_encode_alloc_ce_push10(uint8_t *dst, size_t dst_bytes,
                                  const osvgpu_alloc_memory *mem, uint32_t sequence)
{
    if (mem == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->h_memory != OSVGPU_CE_PUSH10_H_MEMORY)
        return OSVGPU_ERR_FORMAT;
    if (ce_push10_pfn_taken(mem->page_pfn))
        return OSVGPU_ERR_RANGE;
    return osvgpu_encode_alloc_memory(dst, dst_bytes, mem, sequence);
}

static int ce_push11_pfn_taken(uint32_t pfn)
{
    return ce_push10_pfn_taken(pfn) || pfn == 0x27fc43u;
}

int osvgpu_encode_alloc_ce_push11(uint8_t *dst, size_t dst_bytes,
                                  const osvgpu_alloc_memory *mem, uint32_t sequence)
{
    if (mem == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->h_memory != OSVGPU_CE_PUSH11_H_MEMORY)
        return OSVGPU_ERR_FORMAT;
    if (ce_push11_pfn_taken(mem->page_pfn))
        return OSVGPU_ERR_RANGE;
    return osvgpu_encode_alloc_memory(dst, dst_bytes, mem, sequence);
}

static int ce_push12_pfn_taken(uint32_t pfn)
{
    return ce_push11_pfn_taken(pfn) || pfn == 0x27fc42u;
}

int osvgpu_encode_alloc_ce_push12(uint8_t *dst, size_t dst_bytes,
                                  const osvgpu_alloc_memory *mem, uint32_t sequence)
{
    if (mem == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->h_memory != OSVGPU_CE_PUSH12_H_MEMORY)
        return OSVGPU_ERR_FORMAT;
    if (ce_push12_pfn_taken(mem->page_pfn))
        return OSVGPU_ERR_RANGE;
    return osvgpu_encode_alloc_memory(dst, dst_bytes, mem, sequence);
}

static int ce_push13_pfn_taken(uint32_t pfn)
{
    return ce_push12_pfn_taken(pfn) || pfn == 0x27fc41u;
}

int osvgpu_encode_alloc_ce_push13(uint8_t *dst, size_t dst_bytes,
                                  const osvgpu_alloc_memory *mem, uint32_t sequence)
{
    if (mem == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->h_memory != OSVGPU_CE_PUSH13_H_MEMORY)
        return OSVGPU_ERR_FORMAT;
    if (ce_push13_pfn_taken(mem->page_pfn))
        return OSVGPU_ERR_RANGE;
    return osvgpu_encode_alloc_memory(dst, dst_bytes, mem, sequence);
}

static int ce_push14_pfn_taken(uint32_t pfn)
{
    return ce_push13_pfn_taken(pfn) || pfn == 0x27fc40u;
}

int osvgpu_encode_alloc_ce_push14(uint8_t *dst, size_t dst_bytes,
                                  const osvgpu_alloc_memory *mem, uint32_t sequence)
{
    if (mem == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->h_memory != OSVGPU_CE_PUSH14_H_MEMORY)
        return OSVGPU_ERR_FORMAT;
    if (ce_push14_pfn_taken(mem->page_pfn))
        return OSVGPU_ERR_RANGE;
    return osvgpu_encode_alloc_memory(dst, dst_bytes, mem, sequence);
}

static int ce_push15_pfn_taken(uint32_t pfn)
{
    return ce_push14_pfn_taken(pfn) || pfn == 0x27fc3fu;
}

int osvgpu_encode_alloc_ce_push15(uint8_t *dst, size_t dst_bytes,
                                  const osvgpu_alloc_memory *mem, uint32_t sequence)
{
    if (mem == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->h_memory != OSVGPU_CE_PUSH15_H_MEMORY)
        return OSVGPU_ERR_FORMAT;
    if (ce_push15_pfn_taken(mem->page_pfn))
        return OSVGPU_ERR_RANGE;
    return osvgpu_encode_alloc_memory(dst, dst_bytes, mem, sequence);
}

static int ce_push16_pfn_taken(uint32_t pfn)
{
    return ce_push15_pfn_taken(pfn) || pfn == 0x27fc3eu;
}

int osvgpu_encode_alloc_ce_push16(uint8_t *dst, size_t dst_bytes,
                                  const osvgpu_alloc_memory *mem, uint32_t sequence)
{
    if (mem == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->h_memory != OSVGPU_CE_PUSH16_H_MEMORY)
        return OSVGPU_ERR_FORMAT;
    if (ce_push16_pfn_taken(mem->page_pfn))
        return OSVGPU_ERR_RANGE;
    return osvgpu_encode_alloc_memory(dst, dst_bytes, mem, sequence);
}
static int ce_push17_pfn_taken(uint32_t pfn)
{
    return ce_push16_pfn_taken(pfn) || pfn == 0x27fc3du;
}

int osvgpu_encode_alloc_ce_push17(uint8_t *dst, size_t dst_bytes,
                                  const osvgpu_alloc_memory *mem, uint32_t sequence)
{
    if (mem == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->h_memory != OSVGPU_CE_PUSH17_H_MEMORY)
        return OSVGPU_ERR_FORMAT;
    if (ce_push17_pfn_taken(mem->page_pfn))
        return OSVGPU_ERR_RANGE;
    return osvgpu_encode_alloc_memory(dst, dst_bytes, mem, sequence);
}

static int ce_push18_pfn_taken(uint32_t pfn)
{
    return ce_push17_pfn_taken(pfn) || pfn == 0x27fc3cu;
}

int osvgpu_encode_alloc_ce_push18(uint8_t *dst, size_t dst_bytes,
                                  const osvgpu_alloc_memory *mem, uint32_t sequence)
{
    if (mem == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->h_memory != OSVGPU_CE_PUSH18_H_MEMORY)
        return OSVGPU_ERR_FORMAT;
    if (ce_push18_pfn_taken(mem->page_pfn))
        return OSVGPU_ERR_RANGE;
    return osvgpu_encode_alloc_memory(dst, dst_bytes, mem, sequence);
}

static int ce_push19_pfn_taken(uint32_t pfn)
{
    return ce_push18_pfn_taken(pfn) || pfn == 0x27fc3bu;
}

int osvgpu_encode_alloc_ce_push19(uint8_t *dst, size_t dst_bytes,
                                  const osvgpu_alloc_memory *mem, uint32_t sequence)
{
    if (mem == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->h_memory != OSVGPU_CE_PUSH19_H_MEMORY)
        return OSVGPU_ERR_FORMAT;
    if (ce_push19_pfn_taken(mem->page_pfn))
        return OSVGPU_ERR_RANGE;
    return osvgpu_encode_alloc_memory(dst, dst_bytes, mem, sequence);
}

int osvgpu_encode_alloc_ce_dst_virt(uint8_t *dst, size_t dst_bytes,
                                    const osvgpu_alloc_virtmem *mem,
                                    uint32_t sequence)
{
    if (mem == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->h_memory != OSVGPU_CE_DST_VIRT_H_MEMORY)
        return OSVGPU_ERR_FORMAT;
    return osvgpu_encode_alloc_virtmem(dst, dst_bytes, mem, sequence);
}

int osvgpu_encode_alloc_ce_dst2_virt(uint8_t *dst, size_t dst_bytes,
                                     const osvgpu_alloc_virtmem *mem,
                                     uint32_t sequence)
{
    if (mem == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->h_memory != OSVGPU_CE_DST2_VIRT_H_MEMORY)
        return OSVGPU_ERR_FORMAT;
    return osvgpu_encode_alloc_virtmem(dst, dst_bytes, mem, sequence);
}

int osvgpu_encode_alloc_ce_push2_virt(uint8_t *dst, size_t dst_bytes,
                                      const osvgpu_alloc_virtmem *mem,
                                      uint32_t sequence)
{
    if (mem == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->h_memory != OSVGPU_CE_PUSH2_VIRT_H_MEMORY)
        return OSVGPU_ERR_FORMAT;
    return osvgpu_encode_alloc_virtmem(dst, dst_bytes, mem, sequence);
}

int osvgpu_encode_alloc_ce_push3_virt(uint8_t *dst, size_t dst_bytes,
                                      const osvgpu_alloc_virtmem *mem,
                                      uint32_t sequence)
{
    if (mem == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->h_memory != OSVGPU_CE_PUSH3_VIRT_H_MEMORY)
        return OSVGPU_ERR_FORMAT;
    return osvgpu_encode_alloc_virtmem(dst, dst_bytes, mem, sequence);
}

int osvgpu_encode_alloc_ce_push4_virt(uint8_t *dst, size_t dst_bytes,
                                      const osvgpu_alloc_virtmem *mem,
                                      uint32_t sequence)
{
    if (mem == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->h_memory != OSVGPU_CE_PUSH4_VIRT_H_MEMORY)
        return OSVGPU_ERR_FORMAT;
    return osvgpu_encode_alloc_virtmem(dst, dst_bytes, mem, sequence);
}

int osvgpu_encode_alloc_ce_push5_virt(uint8_t *dst, size_t dst_bytes,
                                      const osvgpu_alloc_virtmem *mem,
                                      uint32_t sequence)
{
    if (mem == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->h_memory != OSVGPU_CE_PUSH5_VIRT_H_MEMORY)
        return OSVGPU_ERR_FORMAT;
    return osvgpu_encode_alloc_virtmem(dst, dst_bytes, mem, sequence);
}

int osvgpu_encode_alloc_ce_push6_virt(uint8_t *dst, size_t dst_bytes,
                                      const osvgpu_alloc_virtmem *mem,
                                      uint32_t sequence)
{
    if (mem == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->h_memory != OSVGPU_CE_PUSH6_VIRT_H_MEMORY)
        return OSVGPU_ERR_FORMAT;
    return osvgpu_encode_alloc_virtmem(dst, dst_bytes, mem, sequence);
}

int osvgpu_encode_alloc_ce_push7_virt(uint8_t *dst, size_t dst_bytes,
                                      const osvgpu_alloc_virtmem *mem,
                                      uint32_t sequence)
{
    if (mem == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->h_memory != OSVGPU_CE_PUSH7_VIRT_H_MEMORY)
        return OSVGPU_ERR_FORMAT;
    return osvgpu_encode_alloc_virtmem(dst, dst_bytes, mem, sequence);
}

int osvgpu_encode_alloc_ce_push8_virt(uint8_t *dst, size_t dst_bytes,
                                      const osvgpu_alloc_virtmem *mem,
                                      uint32_t sequence)
{
    if (mem == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->h_memory != OSVGPU_CE_PUSH8_VIRT_H_MEMORY)
        return OSVGPU_ERR_FORMAT;
    return osvgpu_encode_alloc_virtmem(dst, dst_bytes, mem, sequence);
}

int osvgpu_encode_alloc_ce_push9_virt(uint8_t *dst, size_t dst_bytes,
                                      const osvgpu_alloc_virtmem *mem,
                                      uint32_t sequence)
{
    if (mem == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->h_memory != OSVGPU_CE_PUSH9_VIRT_H_MEMORY)
        return OSVGPU_ERR_FORMAT;
    return osvgpu_encode_alloc_virtmem(dst, dst_bytes, mem, sequence);
}

int osvgpu_encode_alloc_ce_push10_virt(uint8_t *dst, size_t dst_bytes,
                                       const osvgpu_alloc_virtmem *mem,
                                       uint32_t sequence)
{
    if (mem == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->h_memory != OSVGPU_CE_PUSH10_VIRT_H_MEMORY)
        return OSVGPU_ERR_FORMAT;
    return osvgpu_encode_alloc_virtmem(dst, dst_bytes, mem, sequence);
}

int osvgpu_encode_alloc_ce_push11_virt(uint8_t *dst, size_t dst_bytes,
                                       const osvgpu_alloc_virtmem *mem,
                                       uint32_t sequence)
{
    if (mem == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->h_memory != OSVGPU_CE_PUSH11_VIRT_H_MEMORY)
        return OSVGPU_ERR_FORMAT;
    return osvgpu_encode_alloc_virtmem(dst, dst_bytes, mem, sequence);
}

int osvgpu_encode_alloc_ce_push12_virt(uint8_t *dst, size_t dst_bytes,
                                       const osvgpu_alloc_virtmem *mem,
                                       uint32_t sequence)
{
    if (mem == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->h_memory != OSVGPU_CE_PUSH12_VIRT_H_MEMORY)
        return OSVGPU_ERR_FORMAT;
    return osvgpu_encode_alloc_virtmem(dst, dst_bytes, mem, sequence);
}

int osvgpu_encode_alloc_ce_push13_virt(uint8_t *dst, size_t dst_bytes,
                                       const osvgpu_alloc_virtmem *mem,
                                       uint32_t sequence)
{
    if (mem == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->h_memory != OSVGPU_CE_PUSH13_VIRT_H_MEMORY)
        return OSVGPU_ERR_FORMAT;
    return osvgpu_encode_alloc_virtmem(dst, dst_bytes, mem, sequence);
}

int osvgpu_encode_alloc_ce_push14_virt(uint8_t *dst, size_t dst_bytes,
                                       const osvgpu_alloc_virtmem *mem,
                                       uint32_t sequence)
{
    if (mem == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->h_memory != OSVGPU_CE_PUSH14_VIRT_H_MEMORY)
        return OSVGPU_ERR_FORMAT;
    return osvgpu_encode_alloc_virtmem(dst, dst_bytes, mem, sequence);
}

int osvgpu_encode_alloc_ce_push15_virt(uint8_t *dst, size_t dst_bytes,
                                       const osvgpu_alloc_virtmem *mem,
                                       uint32_t sequence)
{
    if (mem == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->h_memory != OSVGPU_CE_PUSH15_VIRT_H_MEMORY)
        return OSVGPU_ERR_FORMAT;
    return osvgpu_encode_alloc_virtmem(dst, dst_bytes, mem, sequence);
}

int osvgpu_encode_alloc_ce_push16_virt(uint8_t *dst, size_t dst_bytes,
                                       const osvgpu_alloc_virtmem *mem,
                                       uint32_t sequence)
{
    if (mem == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->h_memory != OSVGPU_CE_PUSH16_VIRT_H_MEMORY)
        return OSVGPU_ERR_FORMAT;
    return osvgpu_encode_alloc_virtmem(dst, dst_bytes, mem, sequence);
}
int osvgpu_encode_alloc_ce_push18_virt(uint8_t *dst, size_t dst_bytes,
                                       const osvgpu_alloc_virtmem *mem,
                                       uint32_t sequence)
{
    if (mem == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->h_memory != OSVGPU_CE_PUSH18_VIRT_H_MEMORY)
        return OSVGPU_ERR_FORMAT;
    return osvgpu_encode_alloc_virtmem(dst, dst_bytes, mem, sequence);
}
int osvgpu_encode_alloc_ce_push19_virt(uint8_t *dst, size_t dst_bytes,
                                       const osvgpu_alloc_virtmem *mem,
                                       uint32_t sequence)
{
    if (mem == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->h_memory != OSVGPU_CE_PUSH19_VIRT_H_MEMORY)
        return OSVGPU_ERR_FORMAT;
    return osvgpu_encode_alloc_virtmem(dst, dst_bytes, mem, sequence);
}

int osvgpu_encode_alloc_ce_push17_virt(uint8_t *dst, size_t dst_bytes,
                                       const osvgpu_alloc_virtmem *mem,
                                       uint32_t sequence)
{
    if (mem == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->h_memory != OSVGPU_CE_PUSH17_VIRT_H_MEMORY)
        return OSVGPU_ERR_FORMAT;
    return osvgpu_encode_alloc_virtmem(dst, dst_bytes, mem, sequence);
}


int osvgpu_encode_alloc_ctx_dma(uint8_t *dst, size_t dst_bytes,
                                const osvgpu_alloc_ctx_dma *ctx, uint32_t sequence)
{
    uint8_t *payload;

    if (dst == NULL || ctx == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (ctx->h_client == 0 || ctx->h_ctx == 0 || ctx->h_memory == 0)
        return OSVGPU_ERR_ARGUMENT;
    if (ctx->h_ctx == ctx->h_client || ctx->h_ctx == ctx->h_memory)
        return OSVGPU_ERR_ARGUMENT;
    /* Plugin index 0 reserves [0xff0000, 0xffffff]. */
    if (ctx->h_ctx >= 0xff0000u && ctx->h_ctx <= 0xffffffu)
        return OSVGPU_ERR_ARGUMENT;
    if (ctx->h_class != OSVGPU_NV01_CONTEXT_DMA || ctx->flags != OSVGPU_CTX_DMA_FLAGS)
        return OSVGPU_ERR_FORMAT;
    if (ctx->offset != 0 || ctx->limit != OSVGPU_CTX_DMA_LIMIT)
        return OSVGPU_ERR_RANGE;
    if (dst_bytes < OSVGPU_CTX_DMA_MESSAGE)
        return OSVGPU_ERR_RANGE;
    memset(dst, 0, OSVGPU_CTX_DMA_MESSAGE);
    osvgpu_header_write(dst, OSVGPU_FN_ALLOC_CTX_DMA,
                        OSVGPU_CTX_DMA_MESSAGE, sequence);
    payload = dst + OSVGPU_RPC_HEADER_BYTES;
    put_u32(payload + 0x04, ctx->h_client);
    put_u32(payload + 0x08, ctx->h_ctx);
    put_u32(payload + 0x0c, ctx->h_class);
    put_u32(payload + 0x10, ctx->flags);
    put_u32(payload + 0x18, ctx->h_memory);
    put_u64(payload + 0x20, ctx->offset);
    put_u64(payload + 0x28, ctx->limit);
    return OSVGPU_OK;
}

int osvgpu_encode_alloc_vas(uint8_t *dst, size_t dst_bytes,
                            const osvgpu_alloc_vas *vas, uint32_t sequence)
{
    uint8_t *payload;

    if (dst == NULL || vas == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (vas->h_client == 0 || vas->h_parent == 0 || vas->h_object == 0)
        return OSVGPU_ERR_ARGUMENT;
    if (vas->h_client == vas->h_parent || vas->h_object == vas->h_client ||
        vas->h_object == vas->h_parent)
        return OSVGPU_ERR_ARGUMENT;
    if (vas->h_object >= 0xff0000u && vas->h_object <= 0xffffffu)
        return OSVGPU_ERR_ARGUMENT;
    if (vas->h_class != OSVGPU_FERMI_VASPACE_A)
        return OSVGPU_ERR_FORMAT;
    /* Index 1 acquires BAR1. Nonzero flags include externally owned
     * and page-faulting, which this plugin rejects. */
    if (vas->index != 0 || vas->flags != 0 || vas->va_size != 0 ||
        vas->big_page_size != 0 ||
        (vas->va_base != 0 && vas->va_base != OSVGPU_VAS_BASE_64K))
        return OSVGPU_ERR_RANGE;
    if (dst_bytes < OSVGPU_ALLOC_OBJECT_MESSAGE)
        return OSVGPU_ERR_RANGE;
    memset(dst, 0, OSVGPU_ALLOC_OBJECT_MESSAGE);
    osvgpu_header_write(dst, OSVGPU_FN_ALLOC_OBJECT,
                        OSVGPU_ALLOC_OBJECT_MESSAGE, sequence);
    payload = dst + OSVGPU_RPC_HEADER_BYTES;
    put_u32(payload + 0x00, vas->h_client);
    put_u32(payload + 0x04, vas->h_parent);
    put_u32(payload + 0x08, vas->h_object);
    put_u32(payload + 0x0c, vas->h_class);
    put_u32(payload + 0x10, OSVGPU_VAS_PARAM_LEN);
    put_u32(payload + 0x18, vas->index);
    put_u32(payload + 0x1c, vas->flags);
    put_u64(payload + 0x20, vas->va_size);
    put_u32(payload + 0x28, vas->big_page_size);
    put_u64(payload + 0x30, vas->va_base);
    return OSVGPU_OK;
}

int osvgpu_encode_alloc_ce_push_virt(uint8_t *dst, size_t dst_bytes,
                                     const osvgpu_alloc_virtmem *mem, uint32_t sequence)
{
    if (mem == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->h_memory != OSVGPU_CE_PUSH_VIRT_H_MEMORY)
        return OSVGPU_ERR_FORMAT;
    return osvgpu_encode_alloc_virtmem(dst, dst_bytes, mem, sequence);
}

int osvgpu_encode_alloc_virtmem(uint8_t *dst, size_t dst_bytes,
                                const osvgpu_alloc_virtmem *mem, uint32_t sequence)
{
    uint8_t *payload;

    if (dst == NULL || mem == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->h_client == 0 || mem->h_device == 0 || mem->h_vaspace == 0 ||
        mem->h_memory == 0)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->h_client == mem->h_device || mem->h_memory == mem->h_client ||
        mem->h_memory == mem->h_device || mem->h_memory == mem->h_vaspace ||
        mem->h_vaspace == mem->h_client || mem->h_vaspace == mem->h_device)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->h_memory >= 0xff0000u && mem->h_memory <= 0xffffffu)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->h_vaspace != OSVGPU_VAS_H_OBJECT)
        return OSVGPU_ERR_FORMAT;
    /* Any other flag drops VIRTUAL or asks for a fixed VA of 0. */
    if (mem->flags != OSVGPU_VIRT_FLAGS || mem->attr != OSVGPU_VIRT_ATTR ||
        mem->size != OSVGPU_VIRT_SIZE)
        return OSVGPU_ERR_RANGE;
    if (dst_bytes < OSVGPU_VIRTMEM_MESSAGE)
        return OSVGPU_ERR_RANGE;
    memset(dst, 0, OSVGPU_VIRTMEM_MESSAGE);
    osvgpu_header_write(dst, OSVGPU_FN_ALLOC_VIRTMEM,
                        OSVGPU_VIRTMEM_MESSAGE, sequence);
    payload = dst + OSVGPU_RPC_HEADER_BYTES;
    put_u32(payload + 0x00, mem->h_client);
    put_u32(payload + 0x04, mem->h_device);
    put_u32(payload + 0x08, mem->h_vaspace);
    put_u32(payload + 0x0c, mem->h_memory);
    put_u32(payload + 0x14, mem->flags);
    put_u32(payload + 0x18, mem->attr);
    put_u64(payload + 0x30, mem->size);
    return OSVGPU_OK;
}

static int compute_process_handle(uint32_t handle)
{
    return (handle & 0xffff0000u) == OSVGPU_COMPUTE_PROCESS_HANDLE_BASE &&
        (handle & 0xffffu) != 0;
}

int osvgpu_encode_alloc_memory_virtual(uint8_t *dst, size_t dst_bytes,
    uint32_t h_client, uint32_t h_parent, uint32_t h_object, uint32_t h_vaspace,
    uint32_t sequence)
{
    uint8_t *payload;

    if (dst == NULL || h_client == 0 || h_parent == 0 || h_client == h_parent ||
        !compute_process_handle(h_object) || !compute_process_handle(h_vaspace) ||
        h_object == h_vaspace || h_object == h_client || h_object == h_parent ||
        h_vaspace == h_client || h_vaspace == h_parent)
        return OSVGPU_ERR_ARGUMENT;
    if (dst_bytes < OSVGPU_ALLOC_OBJECT_MESSAGE)
        return OSVGPU_ERR_RANGE;
    memset(dst, 0, OSVGPU_ALLOC_OBJECT_MESSAGE);
    osvgpu_header_write(dst, OSVGPU_FN_ALLOC_OBJECT,
                        OSVGPU_ALLOC_OBJECT_MESSAGE, sequence);
    payload = dst + OSVGPU_RPC_HEADER_BYTES;
    put_u32(payload + 0x00, h_client);
    put_u32(payload + 0x04, h_parent);
    put_u32(payload + 0x08, h_object);
    put_u32(payload + 0x0c, OSVGPU_NV01_MEMORY_VIRTUAL);
    put_u32(payload + 0x10, OSVGPU_MEMORY_VIRTUAL_PARAM_LEN);
    put_u32(payload + 0x28, h_vaspace);
    return OSVGPU_OK;
}

static int encode_alloc_virtmem_range(uint8_t *dst, size_t dst_bytes,
                                      const osvgpu_alloc_virtmem *mem,
                                      uint32_t sequence, int isolated)
{
    uint8_t *payload;

    if (dst == NULL || mem == NULL || mem->h_client == 0 ||
        mem->h_device == 0 || (isolated ? (!compute_process_handle(mem->h_vaspace) || !compute_process_handle(mem->h_memory)) : (mem->h_vaspace != OSVGPU_VAS_H_OBJECT)) ||
        mem->h_memory == 0)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->h_client == mem->h_device || mem->h_memory == mem->h_client ||
        mem->h_memory == mem->h_device || mem->h_memory == mem->h_vaspace ||
        mem->h_vaspace == mem->h_client || mem->h_vaspace == mem->h_device ||
        (mem->h_memory >= 0xff0000u && mem->h_memory <= 0xffffffu))
        return OSVGPU_ERR_ARGUMENT;
    if (mem->flags != OSVGPU_VIRT_FLAGS || mem->attr != OSVGPU_VIRT_ATTR ||
        mem->size == 0 || (mem->size & (OSVGPU_PAGE_BYTES - 1u)) != 0 ||
        mem->size > (OSVGPU_INTERNAL_NVUMD_BIG_ALLOC ? OSVGPU_NVUMD_MAX_TOTAL_PAGES * OSVGPU_PAGE_BYTES : OSVGPU_TRANSPORT_MAX_BYTES))
        return OSVGPU_ERR_RANGE;
    if (dst_bytes < OSVGPU_VIRTMEM_MESSAGE)
        return OSVGPU_ERR_RANGE;

    memset(dst, 0, OSVGPU_VIRTMEM_MESSAGE);
    osvgpu_header_write(dst, OSVGPU_FN_ALLOC_VIRTMEM,
                        OSVGPU_VIRTMEM_MESSAGE, sequence);
    payload = dst + OSVGPU_RPC_HEADER_BYTES;
    put_u32(payload + 0x00, mem->h_client);
    put_u32(payload + 0x04, mem->h_device);
    put_u32(payload + 0x08, mem->h_vaspace);
    put_u32(payload + 0x0c, mem->h_memory);
    put_u32(payload + 0x14, mem->flags);
    put_u32(payload + 0x18, mem->attr);
    put_u64(payload + 0x30, mem->size);
    return OSVGPU_OK;
}

int osvgpu_encode_alloc_virtmem_fixed(uint8_t *dst, size_t dst_bytes,
    const osvgpu_alloc_virtmem *mem, uint64_t address, uint32_t sequence)
{
    if (mem == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (mem->flags != (OSVGPU_VIRT_FLAGS | OSVGPU_VIRT_FIXED_ADDRESS) ||
        !address || (address & (OSVGPU_PAGE_BYTES - 1u)) ||
        address >= (1ull << 49) || mem->size > (1ull << 49) - address)
        return OSVGPU_ERR_RANGE;
    /* Every other field is validated like a host-placed reservation. */
    osvgpu_alloc_virtmem placed = *mem;
    placed.flags = OSVGPU_VIRT_FLAGS;
    const int status = encode_alloc_virtmem_range(dst, dst_bytes, &placed, sequence, 0);
    if (status != OSVGPU_OK)
        return status;
    uint8_t *payload = dst + OSVGPU_RPC_HEADER_BYTES;
    put_u32(payload + 0x14, mem->flags);
    put_u64(payload + 0x40, address);
    return OSVGPU_OK;
}

int osvgpu_encode_alloc_virtmem_fixed_isolated(uint8_t *dst, size_t dst_bytes,
    const osvgpu_alloc_virtmem *mem, uint64_t address, uint32_t sequence)
{
    if (mem == NULL || !compute_process_handle(mem->h_vaspace) ||
        mem->h_memory == mem->h_vaspace)
        return OSVGPU_ERR_ARGUMENT;
    /* Everything but the address space is a fixed reservation in the shared
     * one. */
    osvgpu_alloc_virtmem shared = *mem;
    shared.h_vaspace = OSVGPU_VAS_H_OBJECT;
    const int status = osvgpu_encode_alloc_virtmem_fixed(dst, dst_bytes,
        &shared, address, sequence);
    if (status != OSVGPU_OK)
        return status;
    put_u32(dst + OSVGPU_RPC_HEADER_BYTES + 0x08, mem->h_vaspace);
    return OSVGPU_OK;
}

int osvgpu_encode_unmap_dma(uint8_t *dst, size_t dst_bytes,
    const struct osvgpu_unmap_dma *unmap, uint32_t sequence)
{
    if (dst == NULL || unmap == NULL || !unmap->h_client || !unmap->h_device ||
        !unmap->h_dma || !unmap->h_memory || unmap->h_dma == unmap->h_memory ||
        unmap->h_client == unmap->h_device)
        return OSVGPU_ERR_ARGUMENT;
    if (unmap->flags || !unmap->dma_offset ||
        (unmap->dma_offset & (OSVGPU_PAGE_BYTES - 1u)) ||
        dst_bytes < OSVGPU_UNMAP_DMA_MESSAGE)
        return OSVGPU_ERR_RANGE;
    memset(dst, 0, OSVGPU_UNMAP_DMA_MESSAGE);
    osvgpu_header_write(dst, OSVGPU_FN_UNMAP_MEMORY_DMA,
                        OSVGPU_UNMAP_DMA_MESSAGE, sequence);
    uint8_t *payload = dst + OSVGPU_RPC_HEADER_BYTES;
    put_u32(payload + 0x00, unmap->h_client);
    put_u32(payload + 0x04, unmap->h_device);
    put_u32(payload + 0x08, unmap->h_dma);
    put_u32(payload + 0x0c, unmap->h_memory);
    put_u32(payload + 0x10, unmap->flags);
    put_u64(payload + 0x18, unmap->dma_offset);
    return OSVGPU_OK;
}

int osvgpu_encode_alloc_virtmem_range(uint8_t *dst, size_t dst_bytes,
                                      const osvgpu_alloc_virtmem *mem,
                                      uint32_t sequence)
{
    return encode_alloc_virtmem_range(dst, dst_bytes, mem, sequence, 0);
}

int osvgpu_encode_alloc_virtmem_range_isolated(uint8_t *dst, size_t dst_bytes,
                                      const osvgpu_alloc_virtmem *mem,
                                      uint32_t sequence)
{
    return encode_alloc_virtmem_range(dst, dst_bytes, mem, sequence, 1);
}

int osvgpu_encode_map_dma(uint8_t *dst, size_t dst_bytes,
                          const osvgpu_map_dma *map, uint32_t sequence)
{
    uint8_t *payload;

    if (dst == NULL || map == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (map->h_client == 0 || map->h_device == 0 || map->h_dma == 0 ||
        map->h_memory == 0)
        return OSVGPU_ERR_ARGUMENT;
    if (map->h_client == map->h_device || map->h_dma == map->h_client ||
        map->h_dma == map->h_device || map->h_memory == map->h_client ||
        map->h_memory == map->h_device || map->h_dma == map->h_memory)
        return OSVGPU_ERR_ARGUMENT;
    if ((map->h_dma >= 0xff0000u && map->h_dma <= 0xffffffu) ||
        (map->h_memory >= 0xff0000u && map->h_memory <= 0xffffffu))
        return OSVGPU_ERR_ARGUMENT;
    if (!((map->h_dma == OSVGPU_VIRT_H_MEMORY &&
           (map->h_memory == OSVGPU_SYSTEM_H_MEMORY ||
            map->h_memory == OSVGPU_GPFIFO_H_MEMORY) &&
           map->dma_offset == OSVGPU_MAP_DMA_GPU_OFFSET) ||
          (map->h_dma == OSVGPU_PUSH_VIRT_H_MEMORY &&
           map->h_memory == OSVGPU_PUSH_H_MEMORY &&
           map->dma_offset == OSVGPU_PUSH_GPU_OFFSET) ||
          (map->h_dma == OSVGPU_CE_VIRT_H_MEMORY &&
           map->h_memory == OSVGPU_CE_GPFIFO_H_MEMORY &&
           map->dma_offset == OSVGPU_CE_GPFIFO_GPU_OFFSET) ||
          (map->h_dma == OSVGPU_CE_PUSH_VIRT_H_MEMORY &&
           map->h_memory == OSVGPU_CE_PUSH_H_MEMORY &&
           map->dma_offset == OSVGPU_CE_PUSH_GPU_OFFSET) ||
          (map->h_dma == OSVGPU_CE_DST_VIRT_H_MEMORY &&
           map->h_memory == OSVGPU_CE_DST_H_MEMORY &&
           map->dma_offset != 0 &&
           (map->dma_offset & (OSVGPU_PAGE_BYTES - 1u)) == 0) ||
          (map->h_dma == OSVGPU_CE_DST2_VIRT_H_MEMORY &&
           map->h_memory == OSVGPU_CE_DST2_H_MEMORY &&
           map->dma_offset == OSVGPU_CE_DST2_GPU_OFFSET) ||
          (map->h_dma == OSVGPU_CE_PUSH2_VIRT_H_MEMORY &&
           map->h_memory == OSVGPU_CE_PUSH2_H_MEMORY &&
           map->dma_offset == OSVGPU_CE_PUSH2_GPU_OFFSET) ||
          (map->h_dma == OSVGPU_CE_PUSH3_VIRT_H_MEMORY &&
           map->h_memory == OSVGPU_CE_PUSH3_H_MEMORY &&
           map->dma_offset == OSVGPU_CE_PUSH3_GPU_OFFSET) ||
          (map->h_dma == OSVGPU_CE_PUSH4_VIRT_H_MEMORY &&
           map->h_memory == OSVGPU_CE_PUSH4_H_MEMORY &&
           map->dma_offset == OSVGPU_CE_PUSH4_GPU_OFFSET) ||
          (map->h_dma == OSVGPU_CE_PUSH5_VIRT_H_MEMORY &&
           map->h_memory == OSVGPU_CE_PUSH5_H_MEMORY &&
           map->dma_offset == OSVGPU_CE_PUSH5_GPU_OFFSET) ||
          (map->h_dma == OSVGPU_CE_PUSH6_VIRT_H_MEMORY &&
           map->h_memory == OSVGPU_CE_PUSH6_H_MEMORY &&
           map->dma_offset == OSVGPU_CE_PUSH6_GPU_OFFSET) ||
          (map->h_dma == OSVGPU_CE_PUSH7_VIRT_H_MEMORY &&
           map->h_memory == OSVGPU_CE_PUSH7_H_MEMORY &&
           map->dma_offset == OSVGPU_CE_PUSH7_GPU_OFFSET) ||
          (map->h_dma == OSVGPU_CE_PUSH8_VIRT_H_MEMORY &&
           map->h_memory == OSVGPU_CE_PUSH8_H_MEMORY &&
           map->dma_offset == OSVGPU_CE_PUSH8_GPU_OFFSET) ||
          (map->h_dma == OSVGPU_CE_PUSH9_VIRT_H_MEMORY &&
           map->h_memory == OSVGPU_CE_PUSH9_H_MEMORY &&
           map->dma_offset == OSVGPU_CE_PUSH9_GPU_OFFSET) ||
          (map->h_dma == OSVGPU_CE_PUSH10_VIRT_H_MEMORY &&
           map->h_memory == OSVGPU_CE_PUSH10_H_MEMORY &&
           map->dma_offset == OSVGPU_CE_PUSH10_GPU_OFFSET) ||
          (map->h_dma == OSVGPU_CE_PUSH11_VIRT_H_MEMORY &&
           map->h_memory == OSVGPU_CE_PUSH11_H_MEMORY &&
           map->dma_offset == OSVGPU_CE_PUSH11_GPU_OFFSET) ||
          (map->h_dma == OSVGPU_CE_PUSH19_VIRT_H_MEMORY &&
           map->h_memory == OSVGPU_CE_PUSH19_H_MEMORY &&
           map->dma_offset == OSVGPU_CE_PUSH19_GPU_OFFSET) ||
          (map->h_dma == OSVGPU_CE_PUSH18_VIRT_H_MEMORY &&
           map->h_memory == OSVGPU_CE_PUSH18_H_MEMORY &&
           map->dma_offset == OSVGPU_CE_PUSH18_GPU_OFFSET) ||
          (map->h_dma == OSVGPU_CE_PUSH17_VIRT_H_MEMORY &&
           map->h_memory == OSVGPU_CE_PUSH17_H_MEMORY &&
           map->dma_offset == OSVGPU_CE_PUSH17_GPU_OFFSET) ||
          (map->h_dma == OSVGPU_CE_PUSH16_VIRT_H_MEMORY &&
           map->h_memory == OSVGPU_CE_PUSH16_H_MEMORY &&
           map->dma_offset == OSVGPU_CE_PUSH16_GPU_OFFSET) ||
          (map->h_dma == OSVGPU_CE_PUSH15_VIRT_H_MEMORY &&
           map->h_memory == OSVGPU_CE_PUSH15_H_MEMORY &&
           map->dma_offset == OSVGPU_CE_PUSH15_GPU_OFFSET) ||
          (map->h_dma == OSVGPU_CE_PUSH14_VIRT_H_MEMORY &&
           map->h_memory == OSVGPU_CE_PUSH14_H_MEMORY &&
           map->dma_offset == OSVGPU_CE_PUSH14_GPU_OFFSET) ||
          (map->h_dma == OSVGPU_CE_PUSH13_VIRT_H_MEMORY &&
           map->h_memory == OSVGPU_CE_PUSH13_H_MEMORY &&
           map->dma_offset == OSVGPU_CE_PUSH13_GPU_OFFSET) ||
          (map->h_dma == OSVGPU_CE_PUSH12_VIRT_H_MEMORY &&
           map->h_memory == OSVGPU_CE_PUSH12_H_MEMORY &&
           map->dma_offset == OSVGPU_CE_PUSH12_GPU_OFFSET)))
        return OSVGPU_ERR_FORMAT;
    if (map->offset != 0 || map->length != OSVGPU_MAP_DMA_LENGTH ||
        map->flags != OSVGPU_MAP_DMA_FLAGS)
        return OSVGPU_ERR_RANGE;
    if (dst_bytes < OSVGPU_MAP_DMA_MESSAGE)
        return OSVGPU_ERR_RANGE;
    memset(dst, 0, OSVGPU_MAP_DMA_MESSAGE);
    osvgpu_header_write(dst, OSVGPU_FN_MAP_MEMORY_DMA,
                        OSVGPU_MAP_DMA_MESSAGE, sequence);
    payload = dst + OSVGPU_RPC_HEADER_BYTES;
    put_u32(payload + 0x00, map->h_client);
    put_u32(payload + 0x04, map->h_device);
    put_u32(payload + 0x08, map->h_dma);
    put_u32(payload + 0x0c, map->h_memory);
    put_u64(payload + 0x10, map->offset);
    put_u64(payload + 0x18, map->length);
    put_u32(payload + 0x20, map->flags);
    put_u64(payload + 0x28, map->dma_offset);
    return OSVGPU_OK;
}

int osvgpu_encode_map_dma_range(uint8_t *dst, size_t dst_bytes,
                               const osvgpu_map_dma *map,
                               uint32_t sequence)
{
    uint8_t *payload;

    if (dst == NULL || map == NULL || map->h_client == 0 ||
        map->h_device == 0 || map->h_dma == 0 || map->h_memory == 0 ||
        map->dma_offset == 0)
        return OSVGPU_ERR_ARGUMENT;
    if (map->h_client == map->h_device || map->h_dma == map->h_client ||
        map->h_dma == map->h_device || map->h_memory == map->h_client ||
        map->h_memory == map->h_device || map->h_dma == map->h_memory ||
        (map->h_dma >= 0xff0000u && map->h_dma <= 0xffffffu) ||
        (map->h_memory >= 0xff0000u && map->h_memory <= 0xffffffu))
        return OSVGPU_ERR_ARGUMENT;
    if ((map->offset & (OSVGPU_PAGE_BYTES - 1u)) != 0 ||
        map->length == 0 || map->length > OSVGPU_TRANSPORT_MAX_BYTES ||
        (map->length & (OSVGPU_PAGE_BYTES - 1u)) != 0 ||
        map->offset > OSVGPU_TRANSPORT_MAX_BYTES - map->length ||
        map->dma_offset > UINT64_MAX - map->length ||
        map->flags != OSVGPU_MAP_DMA_FLAGS ||
        (map->dma_offset & (OSVGPU_PAGE_BYTES - 1u)) != 0)
        return OSVGPU_ERR_RANGE;
    if (dst_bytes < OSVGPU_MAP_DMA_MESSAGE)
        return OSVGPU_ERR_RANGE;

    memset(dst, 0, OSVGPU_MAP_DMA_MESSAGE);
    osvgpu_header_write(dst, OSVGPU_FN_MAP_MEMORY_DMA,
                        OSVGPU_MAP_DMA_MESSAGE, sequence);
    payload = dst + OSVGPU_RPC_HEADER_BYTES;
    put_u32(payload + 0x00, map->h_client);
    put_u32(payload + 0x04, map->h_device);
    put_u32(payload + 0x08, map->h_dma);
    put_u32(payload + 0x0c, map->h_memory);
    put_u64(payload + 0x10, map->offset);
    put_u64(payload + 0x18, map->length);
    put_u32(payload + 0x20, map->flags);
    put_u64(payload + 0x28, map->dma_offset);
    return OSVGPU_OK;
}

int osvgpu_encode_map_dma_page(uint8_t *dst, size_t dst_bytes,
    const osvgpu_map_dma *map, uint32_t sequence)
{
    if (map == NULL) return OSVGPU_ERR_ARGUMENT;
    if (map->length != OSVGPU_PAGE_BYTES) return OSVGPU_ERR_RANGE;
    return osvgpu_encode_map_dma_range(dst, dst_bytes, map, sequence);
}

int osvgpu_encode_alloc_channel(uint8_t *dst, size_t dst_bytes,
                                const osvgpu_alloc_channel *channel,
                                uint32_t sequence)
{
    uint8_t *payload;

    if (dst == NULL || channel == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (channel->h_client == 0 || channel->h_parent == 0 || channel->h_object == 0 ||
        channel->h_object_error == 0 || channel->h_context_share == 0 ||
        channel->h_userd == 0)
        return OSVGPU_ERR_ARGUMENT;
    if (channel->h_parent != OSVGPU_TSG_H_OBJECT ||
        channel->h_object != OSVGPU_CHANNEL_H_OBJECT ||
        channel->h_class != OSVGPU_AMPERE_CHANNEL_GPFIFO_A ||
        channel->h_object_error != OSVGPU_NOTIFIER_H_CTX ||
        channel->h_context_share != OSVGPU_CTXSHARE_H_OBJECT ||
        channel->h_userd != OSVGPU_USERD_H_MEMORY ||
        channel->engine_type != OSVGPU_ENGINE_TYPE_GRAPHICS)
        return OSVGPU_ERR_FORMAT;
    if (channel->gp_fifo_offset == 0 ||
        (channel->gp_fifo_offset & (OSVGPU_PAGE_BYTES - 1u)) != 0 ||
        channel->gp_fifo_entries != OSVGPU_CHANNEL_ENTRIES ||
        channel->flags != OSVGPU_CHANNEL_FLAGS)
        return OSVGPU_ERR_RANGE;
    if (dst_bytes < OSVGPU_CHANNEL_MESSAGE)
        return OSVGPU_ERR_RANGE;
    memset(dst, 0, OSVGPU_CHANNEL_MESSAGE);
    osvgpu_header_write(dst, OSVGPU_FN_ALLOC_CHANNEL_DMA,
                        OSVGPU_CHANNEL_MESSAGE, sequence);
    payload = dst + OSVGPU_RPC_HEADER_BYTES;
    put_u32(payload + 0x00, channel->h_client);
    put_u32(payload + 0x04, channel->h_parent);
    put_u32(payload + 0x08, channel->h_object);
    put_u32(payload + 0x0c, channel->h_class);
    put_u32(payload + 0x18, channel->h_object_error);
    put_u64(payload + 0x20, channel->gp_fifo_offset);
    put_u32(payload + 0x28, channel->gp_fifo_entries);
    put_u32(payload + 0x2c, channel->flags);
    put_u32(payload + 0x30, channel->h_context_share);
    put_u32(payload + 0x38, channel->h_userd);
    put_u32(payload + 0x48, channel->engine_type);
    return OSVGPU_OK;
}

/* A compute channel in the shared address space has fixed handles: the shared
 * one's or, with the screen capture switch, the capture's. Each channel takes
 * its own USERD and class object only. */
static int capture_channel(uint32_t handle)
{
    return OSVGPU_INTERNAL_SCREEN_CAPTURE && handle == OSVGPU_CAPTURE_CHANNEL_H_OBJECT;
}

static int fixed_compute_channel(uint32_t handle)
{
    return handle == OSVGPU_COMPUTE_CHANNEL_H_OBJECT || capture_channel(handle);
}

static int encode_alloc_compute_channel(uint8_t *dst, size_t dst_bytes,
    const osvgpu_alloc_channel *channel, uint32_t sequence, int isolated)
{
    uint8_t *payload;
    if (!dst || !channel) return OSVGPU_ERR_ARGUMENT;
    if (channel->h_client != 0xc1d00001u ||
        (isolated ? (!compute_process_handle(channel->h_parent) ||
        !compute_process_handle(channel->h_object) ||
        channel->h_parent == channel->h_object) : (channel->h_parent != OSVGPU_TSG_H_OBJECT ||
        !fixed_compute_channel(channel->h_object))) ||
        channel->h_class != OSVGPU_AMPERE_CHANNEL_GPFIFO_A ||
        channel->h_object_error != OSVGPU_NOTIFIER_H_CTX ||
        (isolated ?
         (!compute_process_handle(channel->h_context_share) ||
          !compute_process_handle(channel->h_userd) ||
          channel->h_context_share == channel->h_parent ||
          channel->h_context_share == channel->h_object ||
          channel->h_userd == channel->h_parent ||
          channel->h_userd == channel->h_object ||
          channel->h_userd == channel->h_context_share) :
         (channel->h_context_share != OSVGPU_CTXSHARE_H_OBJECT ||
        (capture_channel(channel->h_object) ?
         channel->h_userd != OSVGPU_CAPTURE_USERD_H_MEMORY :
         (channel->h_userd != OSVGPU_COMPUTE_USERD_H_MEMORY &&
          channel->h_userd != OSVGPU_COMPUTE_LEGACY_USERD_H_MEMORY)))) ||
        channel->engine_type != OSVGPU_ENGINE_TYPE_GRAPHICS)
        return OSVGPU_ERR_FORMAT;
    if (!channel->gp_fifo_offset ||
        (channel->gp_fifo_offset & (OSVGPU_PAGE_BYTES - 1u)) ||
        channel->gp_fifo_entries != OSVGPU_CHANNEL_ENTRIES ||
        channel->flags != OSVGPU_CHANNEL_FLAGS)
        return OSVGPU_ERR_RANGE;
    if (dst_bytes < OSVGPU_CHANNEL_MESSAGE) return OSVGPU_ERR_RANGE;
    memset(dst, 0, OSVGPU_CHANNEL_MESSAGE);
    osvgpu_header_write(dst, OSVGPU_FN_ALLOC_CHANNEL_DMA,
        OSVGPU_CHANNEL_MESSAGE, sequence);
    payload = dst + OSVGPU_RPC_HEADER_BYTES;
    put_u32(payload + 0x00, channel->h_client);
    put_u32(payload + 0x04, channel->h_parent);
    put_u32(payload + 0x08, channel->h_object);
    put_u32(payload + 0x0c, channel->h_class);
    put_u32(payload + 0x18, channel->h_object_error);
    put_u64(payload + 0x20, channel->gp_fifo_offset);
    put_u32(payload + 0x28, channel->gp_fifo_entries);
    put_u32(payload + 0x2c, channel->flags);
    put_u32(payload + 0x30, channel->h_context_share);
    put_u32(payload + 0x38, channel->h_userd);
    put_u32(payload + 0x48, channel->engine_type);
    return OSVGPU_OK;
}

int osvgpu_encode_alloc_compute_channel(uint8_t *dst, size_t dst_bytes,
    const osvgpu_alloc_channel *channel, uint32_t sequence)
{
    return encode_alloc_compute_channel(dst, dst_bytes, channel, sequence, 0);
}

int osvgpu_encode_alloc_compute_channel_isolated(uint8_t *dst, size_t dst_bytes,
    const osvgpu_alloc_channel *channel, uint32_t sequence)
{
    return encode_alloc_compute_channel(dst, dst_bytes, channel, sequence, 1);
}

int osvgpu_encode_alloc_ce_channel(uint8_t *dst, size_t dst_bytes,
                                   const osvgpu_alloc_channel *channel,
                                   uint32_t sequence)
{
    uint8_t *payload;

    if (dst == NULL || channel == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (channel->h_client == 0 || channel->h_parent == 0 || channel->h_object == 0 ||
        channel->h_object_error == 0 || channel->h_userd == 0)
        return OSVGPU_ERR_ARGUMENT;
    if (channel->h_parent != OSVGPU_CE_TSG_H_OBJECT ||
        channel->h_object != OSVGPU_CE_CHANNEL_H_OBJECT ||
        channel->h_class != OSVGPU_AMPERE_CHANNEL_GPFIFO_A ||
        channel->h_object_error != OSVGPU_NOTIFIER_H_CTX ||
        channel->h_context_share != 0 ||
        channel->h_userd != OSVGPU_CE_USERD_H_MEMORY ||
        channel->engine_type != OSVGPU_ENGINE_TYPE_COPY0)
        return OSVGPU_ERR_FORMAT;
    if (channel->gp_fifo_offset != OSVGPU_CE_GPFIFO_GPU_OFFSET ||
        channel->gp_fifo_entries != OSVGPU_CHANNEL_ENTRIES ||
        channel->flags != OSVGPU_CHANNEL_FLAGS)
        return OSVGPU_ERR_RANGE;
    if (dst_bytes < OSVGPU_CHANNEL_MESSAGE)
        return OSVGPU_ERR_RANGE;
    memset(dst, 0, OSVGPU_CHANNEL_MESSAGE);
    osvgpu_header_write(dst, OSVGPU_FN_ALLOC_CHANNEL_DMA,
                        OSVGPU_CHANNEL_MESSAGE, sequence);
    payload = dst + OSVGPU_RPC_HEADER_BYTES;
    put_u32(payload + 0x00, channel->h_client);
    put_u32(payload + 0x04, channel->h_parent);
    put_u32(payload + 0x08, channel->h_object);
    put_u32(payload + 0x0c, channel->h_class);
    put_u32(payload + 0x18, channel->h_object_error);
    put_u64(payload + 0x20, channel->gp_fifo_offset);
    put_u32(payload + 0x28, channel->gp_fifo_entries);
    put_u32(payload + 0x2c, channel->flags);
    put_u32(payload + 0x30, channel->h_context_share);
    put_u32(payload + 0x38, channel->h_userd);
    put_u32(payload + 0x48, channel->engine_type);
    return OSVGPU_OK;
}

int osvgpu_encode_schedule(uint8_t *dst, size_t dst_bytes,
                           const osvgpu_schedule *sched, uint32_t sequence)
{
    uint8_t *payload;

    if (dst == NULL || sched == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (sched->h_client == 0 || sched->h_object == 0)
        return OSVGPU_ERR_ARGUMENT;
    if (sched->h_object != OSVGPU_CHANNEL_H_OBJECT ||
        sched->cmd != OSVGPU_CTRL_CMD_GPFIFO_SCHEDULE ||
        sched->b_enable > 1u)
        return OSVGPU_ERR_FORMAT;
    if (dst_bytes < OSVGPU_SCHEDULE_MESSAGE)
        return OSVGPU_ERR_RANGE;
    memset(dst, 0, OSVGPU_SCHEDULE_MESSAGE);
    osvgpu_header_write(dst, OSVGPU_FN_CTRL_GPFIFO_SCHEDULE,
                        OSVGPU_SCHEDULE_MESSAGE, sequence);
    payload = dst + OSVGPU_RPC_HEADER_BYTES;
    put_u32(payload + 0x00, sched->h_client);
    put_u32(payload + 0x04, sched->h_object);
    put_u32(payload + 0x08, sched->cmd);
    payload[0x0c] = (uint8_t)sched->b_enable;
    return OSVGPU_OK;
}

static int encode_compute_schedule(uint8_t *dst, size_t dst_bytes,
    const osvgpu_schedule *sched, uint32_t sequence, int isolated)
{
    uint8_t *payload;
    if (!dst || !sched) return OSVGPU_ERR_ARGUMENT;
    if (sched->h_client != 0xc1d00001u ||
        (isolated ? (!compute_process_handle(sched->h_object)) : (!fixed_compute_channel(sched->h_object))) ||
        sched->cmd != OSVGPU_CTRL_CMD_GPFIFO_SCHEDULE || sched->b_enable > 1u)
        return OSVGPU_ERR_FORMAT;
    if (dst_bytes < OSVGPU_SCHEDULE_MESSAGE) return OSVGPU_ERR_RANGE;
    memset(dst, 0, OSVGPU_SCHEDULE_MESSAGE);
    osvgpu_header_write(dst, OSVGPU_FN_CTRL_GPFIFO_SCHEDULE,
        OSVGPU_SCHEDULE_MESSAGE, sequence);
    payload = dst + OSVGPU_RPC_HEADER_BYTES;
    put_u32(payload + 0x00, sched->h_client);
    put_u32(payload + 0x04, sched->h_object);
    put_u32(payload + 0x08, sched->cmd);
    payload[0x0c] = (uint8_t)sched->b_enable;
    return OSVGPU_OK;
}

int osvgpu_encode_compute_schedule(uint8_t *dst, size_t dst_bytes,
    const osvgpu_schedule *sched, uint32_t sequence)
{
    return encode_compute_schedule(dst, dst_bytes, sched, sequence, 0);
}

int osvgpu_encode_compute_schedule_isolated(uint8_t *dst, size_t dst_bytes,
    const osvgpu_schedule *sched, uint32_t sequence)
{
    return encode_compute_schedule(dst, dst_bytes, sched, sequence, 1);
}

int osvgpu_encode_ce_schedule(uint8_t *dst, size_t dst_bytes,
                              const osvgpu_schedule *sched, uint32_t sequence)
{
    uint8_t *payload;

    if (dst == NULL || sched == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (sched->h_client == 0 || sched->h_object == 0)
        return OSVGPU_ERR_ARGUMENT;
    if (sched->h_client != 0xc1d00001u ||
        sched->h_object != OSVGPU_CE_CHANNEL_H_OBJECT ||
        sched->cmd != OSVGPU_CTRL_CMD_GPFIFO_SCHEDULE ||
        sched->b_enable > 1u)
        return OSVGPU_ERR_FORMAT;
    if (dst_bytes < OSVGPU_SCHEDULE_MESSAGE)
        return OSVGPU_ERR_RANGE;
    memset(dst, 0, OSVGPU_SCHEDULE_MESSAGE);
    osvgpu_header_write(dst, OSVGPU_FN_CTRL_GPFIFO_SCHEDULE,
                        OSVGPU_SCHEDULE_MESSAGE, sequence);
    payload = dst + OSVGPU_RPC_HEADER_BYTES;
    put_u32(payload + 0x00, sched->h_client);
    put_u32(payload + 0x04, sched->h_object);
    put_u32(payload + 0x08, sched->cmd);
    payload[0x0c] = (uint8_t)sched->b_enable;
    return OSVGPU_OK;
}

int osvgpu_encode_work_token(uint8_t *dst, size_t dst_bytes,
                             const osvgpu_work_token *token, uint32_t sequence)
{
    uint8_t *payload;

    if (dst == NULL || token == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (token->h_client == 0 || token->h_object == 0)
        return OSVGPU_ERR_ARGUMENT;
    if (token->h_client != 0xc1d00001u || token->h_object != OSVGPU_CHANNEL_H_OBJECT)
        return OSVGPU_ERR_FORMAT;
    if (dst_bytes < OSVGPU_TOKEN_MESSAGE)
        return OSVGPU_ERR_RANGE;
    memset(dst, 0, OSVGPU_TOKEN_MESSAGE);
    osvgpu_header_write(dst, OSVGPU_FN_CTRL_GET_WORK_SUBMIT_TOKEN,
                        OSVGPU_TOKEN_MESSAGE, sequence);
    payload = dst + OSVGPU_RPC_HEADER_BYTES;
    put_u32(payload + 0x00, token->h_client);
    put_u32(payload + 0x04, token->h_object);
    return OSVGPU_OK;
}

static int encode_compute_work_token(uint8_t *dst, size_t dst_bytes,
    const osvgpu_work_token *token, uint32_t sequence, int isolated)
{
    uint8_t *payload;
    if (!dst || !token) return OSVGPU_ERR_ARGUMENT;
    if (token->h_client != 0xc1d00001u ||
        (isolated ? (!compute_process_handle(token->h_object)) : (!fixed_compute_channel(token->h_object))))
        return OSVGPU_ERR_FORMAT;
    if (dst_bytes < OSVGPU_TOKEN_MESSAGE) return OSVGPU_ERR_RANGE;
    memset(dst, 0, OSVGPU_TOKEN_MESSAGE);
    osvgpu_header_write(dst, OSVGPU_FN_CTRL_GET_WORK_SUBMIT_TOKEN,
        OSVGPU_TOKEN_MESSAGE, sequence);
    payload = dst + OSVGPU_RPC_HEADER_BYTES;
    put_u32(payload + 0x00, token->h_client);
    put_u32(payload + 0x04, token->h_object);
    return OSVGPU_OK;
}

int osvgpu_encode_compute_work_token(uint8_t *dst, size_t dst_bytes,
    const osvgpu_work_token *token, uint32_t sequence)
{
    return encode_compute_work_token(dst, dst_bytes, token, sequence, 0);
}

int osvgpu_encode_compute_work_token_isolated(uint8_t *dst, size_t dst_bytes,
    const osvgpu_work_token *token, uint32_t sequence)
{
    return encode_compute_work_token(dst, dst_bytes, token, sequence, 1);
}

int osvgpu_encode_ce_work_token(uint8_t *dst, size_t dst_bytes,
                                const osvgpu_work_token *token, uint32_t sequence)
{
    uint8_t *payload;

    if (dst == NULL || token == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (token->h_client == 0 || token->h_object == 0)
        return OSVGPU_ERR_ARGUMENT;
    if (token->h_client != 0xc1d00001u || token->h_object != OSVGPU_CE_CHANNEL_H_OBJECT)
        return OSVGPU_ERR_FORMAT;
    if (dst_bytes < OSVGPU_TOKEN_MESSAGE)
        return OSVGPU_ERR_RANGE;
    memset(dst, 0, OSVGPU_TOKEN_MESSAGE);
    osvgpu_header_write(dst, OSVGPU_FN_CTRL_GET_WORK_SUBMIT_TOKEN,
                        OSVGPU_TOKEN_MESSAGE, sequence);
    payload = dst + OSVGPU_RPC_HEADER_BYTES;
    put_u32(payload + 0x00, token->h_client);
    put_u32(payload + 0x04, token->h_object);
    return OSVGPU_OK;
}

int osvgpu_encode_gpfifo_entry(uint64_t gpu_va, uint32_t dword_count,
                               uint32_t entry[2])
{
    if (entry == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (gpu_va >= OSVGPU_GPFIFO_GPU_VA_LIMIT || (gpu_va & 3u) != 0 ||
        dword_count == 0 || dword_count > OSVGPU_GPFIFO_MAX_DWORDS)
        return OSVGPU_ERR_RANGE;

    entry[0] = (uint32_t)gpu_va;
    entry[1] = (dword_count << OSVGPU_GPFIFO_LENGTH_SHIFT) |
               (uint32_t)((gpu_va >> 32) & 0xffu);
    return OSVGPU_OK;
}

int osvgpu_gpfifo_ring_reserve(uint32_t put, uint32_t get, uint32_t capacity,
                               uint32_t required_entries,
                               uint32_t *next_put)
{
    uint32_t used;
    uint32_t available;

    if (next_put == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (capacity < 2 || put >= capacity || get >= capacity ||
        required_entries == 0 || required_entries >= capacity)
        return OSVGPU_ERR_RANGE;

    used = put >= get ? put - get : capacity - (get - put);
    available = capacity - 1u - used;
    if (required_entries > available)
        return OSVGPU_ERR_RANGE;
    *next_put = (uint32_t)(((uint64_t)put + required_entries) % capacity);
    return OSVGPU_OK;
}

static int osvgpu_nv9097_emit_method(uint32_t *push, size_t capacity,
                                     size_t *cursor, uint32_t method,
                                     const uint32_t *values, uint32_t count)
{
    size_t needed = (size_t)count + 1u;

    if (push == NULL || cursor == NULL || values == NULL || count == 0 ||
        method > 0x7ffcu || (method & 3u) != 0)
        return OSVGPU_ERR_ARGUMENT;
    if (*cursor > capacity || needed > capacity - *cursor)
        return OSVGPU_ERR_RANGE;
    push[(*cursor)++] = 0x20000000u | (count << 16) |
                        (OSVGPU_NV9097_SUBCHANNEL << 13) | (method >> 2);
    memcpy(push + *cursor, values, (size_t)count * sizeof(*values));
    *cursor += count;
    return OSVGPU_OK;
}

static int osvgpu_nv9097_emit_one_increment(uint32_t *push, size_t capacity,
                                            size_t *cursor, uint32_t method,
                                            const uint32_t *values,
                                            uint32_t count)
{
    size_t needed = (size_t)count + 1u;

    if (push == NULL || cursor == NULL || values == NULL || count == 0 ||
        method > 0x7ffcu || (method & 3u) != 0)
        return OSVGPU_ERR_ARGUMENT;
    if (*cursor > capacity || needed > capacity - *cursor)
        return OSVGPU_ERR_RANGE;
    /* NV FIFO SEC_OP_ONE_INC is used by Mesa for CALL_MME_MACRO: advance
     * once from CALL_MME_MACRO to CALL_MME_DATA, then keep that method for
     * any remaining inline macro arguments. */
    push[(*cursor)++] = 0xa0000000u | (count << 16) |
                        (OSVGPU_NV9097_SUBCHANNEL << 13) | (method >> 2);
    memcpy(push + *cursor, values, (size_t)count * sizeof(*values));
    *cursor += count;
    return OSVGPU_OK;
}

int osvgpu_encode_c997_graphics_program(uint64_t header_gpu_va, uint32_t type,
    uint32_t gprs, uint32_t code_bytes, uint32_t *push, size_t capacity,
    size_t *written_dwords)
{
    uint32_t prefetch;
    uint32_t enable, address[3], registers[2];
    uint64_t image_bytes = UINT64_C(128) + code_bytes;
    size_t cursor = 2;
    int status;
    if (!written_dwords) return OSVGPU_ERR_ARGUMENT;
    *written_dwords = 0;
    if (!push) return OSVGPU_ERR_ARGUMENT;
    if (type < 1 || type > 5 || !gprs || gprs > 255 || !code_bytes || code_bytes % 16 ||
        !header_gpu_va || header_gpu_va >= OSVGPU_GPFIFO_GPU_VA_LIMIT ||
        header_gpu_va % 128 || image_bytes > OSVGPU_GPFIFO_GPU_VA_LIMIT - header_gpu_va ||
        capacity < OSVGPU_C997_PROGRAM_DWORDS)
        return OSVGPU_ERR_RANGE;
    prefetch = (uint32_t)((image_bytes + 255u) / 256u);
    if (prefetch > 127) prefetch = 127;
    enable = 1u | (type << 4);
    address[0] = (uint32_t)(header_gpu_va >> 32);
    address[1] = (uint32_t)header_gpu_va;
    address[2] = prefetch;
    registers[0] = gprs;
    registers[1] = type - 1;
    push[0] = 0x20010000u; push[1] = OSVGPU_ADA_A;
    status = osvgpu_nv9097_emit_method(push, capacity, &cursor,
        0x2000u + type * 64u, &enable, 1);
    if (status) return status;
    status = osvgpu_nv9097_emit_method(push, capacity, &cursor,
        0x2014u + type * 64u, address, 3);
    if (status) return status;
    status = osvgpu_nv9097_emit_method(push, capacity, &cursor,
        0x200cu + type * 64u, registers, 2);
    if (status) return status;
    *written_dwords = cursor;
    return OSVGPU_OK;
}

int osvgpu_encode_c997_program(uint64_t header_gpu_va, uint32_t stage,
    uint32_t gprs, uint32_t code_bytes, uint32_t *push, size_t capacity,
    size_t *written_dwords)
{
    /* Pixel, vertex, geometry. Preserve the public encoder's stage set. */
    static const uint32_t types[] = {5, 1, 4};
    return osvgpu_encode_c997_graphics_program(header_gpu_va,
        stage < sizeof(types) / sizeof(types[0]) ? types[stage] : 0,
        gprs, code_bytes, push, capacity, written_dwords);
}

static int encode_color_clear_rect(
    uint64_t target_gpu_va, uint32_t pitch_bytes, uint32_t width,
    uint32_t height, uint32_t target_format, uint32_t texel_bytes, uint32_t tiled_bytes,
    uint32_t aa_mode, uint32_t sample_height, const int32_t bounds[4],
    const uint32_t rgba[4], uint32_t *push,
    size_t push_dwords, size_t *written_dwords)
{
    /* NV9097 names the upper register A and lower register B. */
    const uint32_t target_address[2] = {
        (uint32_t)(target_gpu_va >> 32), (uint32_t)target_gpu_va
    };
    const uint32_t dimensions[2] = { tiled_bytes ? pitch_bytes / texel_bytes : pitch_bytes, sample_height };
    const uint32_t format_memory[2] = { target_format, tiled_bytes ? 0 : 0x1000u };
    const uint32_t layout[3] = { 1u, tiled_bytes / 4, 0u };
    const uint32_t enabled[1] = { 1u };
    const uint32_t compression[1] = { 0u };
    const uint32_t target_enable[1] = { 1u };
    const uint32_t target_select[1] = { 1u };
    const uint32_t color_write_mask[1] = { 0x1111u };
    const uint32_t single_ct_write[1] = { 1u };
    const uint32_t single_rop_control[1] = { 0u };
    const uint32_t mrt_enable[1] = { 1u };
    const uint32_t render_enable[1] = { 1u };
    const uint32_t clear_control[1] = { 0x10u };
    const uint32_t surface_clip_horizontal[1] = { width << 16 };
    const uint32_t surface_clip_vertical[1] = { height << 16 };
    const uint32_t window_clip_enable[1] = { 0u };
    const uint32_t render_always[1] = { 1u };
    const uint32_t render_use_enable[1] = { 0u };
    const uint32_t mme_start[2] = { 0u, 0u };
    const uint32_t mme_clear_code[OSVGPU_NV9097_CLEAR_MME_DWORDS] = {
        0x00000003u, 0x1a0d8342u, 0x31c00300u, 0x00000003u,
        0x18c00001u, 0x301c7700u, 0x00000003u, 0x18c00000u,
        0x31c10300u, 0x00000003u, 0x18c00000u, 0xb02c5f00u,
        0x00341003u, 0x2000059du, 0x300c0300u, 0x00000003u,
        0x18c02001u, 0xf01c7700u, 0x00000003u, 0x18c00000u,
        0x71910300u, 0x00000083u, 0x18c00001u, 0x71ac5f00u,
        0x00000003u, 0x18c00000u, 0x0411b300u, 0x00000003u,
        0x18c02000u, 0xb03c7700u, 0x00340003u, 0x18c0059du,
        0x300c0300u, 0x00000007u, 0x22124100u, 0x32000300u,
        0x00000003u, 0x18c00000u, 0x318c0300u, 0x00000003u,
        0x18c00000u, 0x318c0301u, 0x00000003u, 0x18c00000u,
        0x318c0300u,
    };
    uint32_t mme_load[OSVGPU_NV9097_CLEAR_MME_DWORDS + 1u];
    const uint32_t clear_payload_and_layers[2] = { 0x3cu, 1u };
    const uint32_t mme_fifo_config = 0x8001015du;
    const uint32_t mme_view_mask = 0x80000d08u;
    uint32_t rect[2];
    size_t cursor = 2;
    int status;

    if (push == NULL || rgba == NULL || written_dwords == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (target_gpu_va >= OSVGPU_GPFIFO_GPU_VA_LIMIT ||
        (target_gpu_va & 127u) != 0 || pitch_bytes == 0 ||
        (!tiled_bytes && (pitch_bytes & 127u) != 0) || width == 0 || height == 0 ||
        width > pitch_bytes / texel_bytes || width > 0xffffu || height > 0xffffu)
        return OSVGPU_ERR_RANGE;
    if (push_dwords < 2u)
        return OSVGPU_ERR_RANGE;
    rect[0] = width << 16;
    rect[1] = height << 16;
    if (bounds) {
        if (bounds[0] < 0 || bounds[1] < 0 || bounds[2] <= bounds[0] ||
            bounds[3] <= bounds[1] || (uint32_t)bounds[2] > width ||
            (uint32_t)bounds[3] > height)
            return OSVGPU_ERR_RANGE;
        rect[0] = ((uint32_t)bounds[2] << 16) | (uint32_t)bounds[0];
        rect[1] = ((uint32_t)bounds[3] << 16) | (uint32_t)bounds[1];
    }
    push[0] = 0x20010000u;
    push[1] = OSVGPU_ADA_A;

#define EMIT(method, values, count) \
    do { \
        status = osvgpu_nv9097_emit_method(push, push_dwords, &cursor, \
                                          method, values, count); \
        if (status != OSVGPU_OK) \
            return status; \
    } while (0)
    EMIT(0x011cu, mme_start, 2u);
    mme_load[0] = 0u;
    memcpy(&mme_load[1], mme_clear_code, sizeof(mme_clear_code));
    status = osvgpu_nv9097_emit_one_increment(push, push_dwords, &cursor,
        0x0114u, mme_load, OSVGPU_NV9097_CLEAR_MME_DWORDS + 1u);
    if (status != OSVGPU_OK)
        return status;
    if (push_dwords - cursor < 2u)
        return OSVGPU_ERR_RANGE;
    push[cursor++] = mme_fifo_config;
    push[cursor++] = mme_view_mask;
    if (cursor + 1u != OSVGPU_NV9097_CLEAR_ADDRESS_DWORD)
        return OSVGPU_ERR_RANGE;
    EMIT(0x0800u, target_address, 2u);
    EMIT(0x0808u, dimensions, 2u);
    EMIT(0x0810u, format_memory, 2u);
    EMIT(0x0818u, layout, 3u);
    EMIT(0x1534u, enabled, 1u);
    EMIT(0x15d0u, &aa_mode, 1u);
    EMIT(0x19e0u, compression, 1u);
    EMIT(0x0310u, target_enable, 1u);
    EMIT(0x121cu, target_select, 1u);
    EMIT(0x1a00u, color_write_mask, 1u);
    EMIT(0x0f90u, single_ct_write, 1u);
    EMIT(0x135cu, single_rop_control, 1u);
    EMIT(0x0facu, mrt_enable, 1u);
    EMIT(0x1558u, render_enable, 1u);
    /* Mesa clips render operations to the active rendering area even when
     * viewport/scissor clips are disabled. */
    EMIT(0x0ff4u, surface_clip_horizontal, 1u);
    EMIT(0x0ff8u, surface_clip_vertical, 1u);
    EMIT(0x10f8u, clear_control, 1u);
    EMIT(0x0d80u, rgba, 4u);
    /* Mesa forces render-enable override around clears, then restores the
     * regular SET_RENDER_ENABLE state. */
    EMIT(0x1944u, render_always, 1u);
    EMIT(0x0d6cu, rect, 2u);
    /* The runtime's default clip state can suppress the entire clear rect. */
    EMIT(0x194cu, window_clip_enable, 1u);
    status = osvgpu_nv9097_emit_one_increment(push, push_dwords, &cursor,
        0x3800u, clear_payload_and_layers, 2u);
    if (status != OSVGPU_OK)
        return status;
    EMIT(0x1944u, render_use_enable, 1u);
#undef EMIT
    *written_dwords = cursor;
    return OSVGPU_OK;
}

static int osvgpu_encode_nv9097_clear_format(
    uint64_t va, uint32_t pitch, uint32_t width, uint32_t height,
    uint32_t format, uint32_t texel_bytes, uint32_t tiled_bytes, uint32_t aa_mode,
    uint32_t sample_height, const uint32_t rgba[4], uint32_t *push,
    size_t capacity, size_t *written)
{
    return encode_color_clear_rect(va, pitch, width, height, format, texel_bytes,
        tiled_bytes, aa_mode, sample_height, NULL, rgba, push, capacity, written);
}

int osvgpu_encode_c997_rgba8_clear_rect(uint64_t va, uint32_t pitch,
    uint32_t width, uint32_t height, const int32_t rect[4], const uint32_t rgba[4],
    uint32_t *push, size_t capacity, size_t *written)
{
    return encode_color_clear_rect(va, pitch, width, height, 0xd5u, 4, 0, 0,
        height, rect, rgba, push, capacity, written);
}

int osvgpu_encode_nv9097_clear_b8g8r8a8(
    uint64_t target_gpu_va, uint32_t pitch_bytes, uint32_t width,
    uint32_t height, const uint32_t rgba[4], uint32_t *push,
    size_t push_dwords, size_t *written_dwords)
{
    return osvgpu_encode_nv9097_clear_format(target_gpu_va, pitch_bytes,
        width, height, 0xcfu, 4, 0, 0, height, rgba, push, push_dwords, written_dwords);
}

int osvgpu_encode_nv9097_clear_r8g8b8a8(
    uint64_t target_gpu_va, uint32_t pitch_bytes, uint32_t width,
    uint32_t height, const uint32_t rgba[4], uint32_t *push,
    size_t push_dwords, size_t *written_dwords)
{
    return osvgpu_encode_nv9097_clear_format(target_gpu_va, pitch_bytes,
        width, height, 0xd5u, 4, 0, 0, height, rgba, push, push_dwords, written_dwords);
}

int osvgpu_encode_c997_linear_color_clear(
    uint64_t gpu_va, uint32_t pitch, uint32_t width, uint32_t height,
    uint32_t format, const uint32_t rgba[4], uint32_t *push,
    size_t capacity, size_t *written)
{
    if (written) *written = 0;
    if (!gpu_va || osvgpu_color_texel_bytes(format) != 4)
        return OSVGPU_ERR_RANGE;
    if (format == OSVGPU_DXGI_FORMAT_BGRX8_UNORM) {
        if (!rgba)
            return OSVGPU_ERR_ARGUMENT;
        /* Use the BGRA byte layout and write the unused X byte as opaque. */
        const uint32_t opaque[4] = {rgba[0], rgba[1], rgba[2], 0x3f800000u};
        return osvgpu_encode_nv9097_clear_b8g8r8a8(gpu_va, pitch, width, height,
            opaque, push, capacity, written);
    }
    if (osvgpu_bgrx8_format(format))
        return OSVGPU_ERR_RANGE;
    return osvgpu_encode_nv9097_clear_format(gpu_va, pitch, width, height,
        osvgpu_color_target_format(format), 4, 0, 0, height, rgba, push, capacity, written);
}

int osvgpu_encode_c997_tiled_color_clear_rect(
    uint64_t gpu_va, uint32_t pitch, uint32_t width, uint32_t height,
    uint32_t bytes, uint32_t format, const int32_t rect[4],
    const uint32_t rgba[4], uint32_t *push,
    size_t capacity, size_t *written)
{
    struct osvgpu_mip_layout layout;
    if (written) *written = 0;
    if (!gpu_va || (gpu_va & 511u) ||
        osvgpu_color_mip_layout_make(format, width, height, 1, &layout) ||
        layout.levels[0].row_bytes != pitch || bytes < layout.bytes ||
        bytes > OSVGPU_RESOURCE_MAX_BYTES || gpu_va >= OSVGPU_GPFIFO_GPU_VA_LIMIT ||
        bytes > OSVGPU_GPFIFO_GPU_VA_LIMIT - gpu_va)
        return OSVGPU_ERR_RANGE;
    const uint32_t typed = osvgpu_color_target_typed(format).method;
    return encode_color_clear_rect(gpu_va, pitch, width, height,
        typed ? typed : osvgpu_color_target_format(format), layout.texel_bytes,
        layout.bytes, 0, height, rect, rgba, push, capacity, written);
}

int osvgpu_encode_c997_tiled_color_clear(
    uint64_t gpu_va, uint32_t pitch, uint32_t width, uint32_t height,
    uint32_t bytes, uint32_t format, const uint32_t rgba[4], uint32_t *push,
    size_t capacity, size_t *written)
{
    return osvgpu_encode_c997_tiled_color_clear_rect(gpu_va, pitch, width, height,
        bytes, format, NULL, rgba, push, capacity, written);
}

static int encode_msaa_color_clear(
    uint64_t gpu_va, uint32_t pitch, uint32_t width, uint32_t height,
    uint32_t bytes, uint32_t format, uint32_t samples, const int32_t rect[4], const uint32_t rgba[4], uint32_t *push,
    size_t capacity, size_t *written)
{
    struct osvgpu_mip_layout layout;
    if (written) *written = 0;
    if (!gpu_va || (gpu_va & 511u) ||
        osvgpu_color_msaa_layout_make(format, width, height, samples, &layout) ||
        layout.levels[0].row_bytes != pitch || bytes < layout.bytes ||
        bytes > OSVGPU_RESOURCE_MAX_BYTES || gpu_va >= OSVGPU_GPFIFO_GPU_VA_LIMIT ||
        bytes > OSVGPU_GPFIFO_GPU_VA_LIMIT - gpu_va)
        return OSVGPU_ERR_RANGE;

    /* C997 SET_ANTI_ALIAS MODE_2X2. Target dimensions describe sample
     * storage, while surface clip and clear rectangle use logical pixels. */
    return encode_color_clear_rect(gpu_va, pitch, width, height,
        osvgpu_color_target_format(format),
        layout.texel_bytes, layout.bytes, osvgpu_c997_msaa_mode(samples), layout.levels[0].height,
        rect, rgba, push, capacity, written);
}

int osvgpu_encode_c997_rgba8_4x_clear_rect(
    uint64_t gpu_va, uint32_t pitch, uint32_t width, uint32_t height,
    uint32_t bytes, const int32_t rect[4], const uint32_t rgba[4], uint32_t *push,
    size_t capacity, size_t *written)
{
    return encode_msaa_color_clear(gpu_va, pitch, width, height, bytes,
        OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM, 4, rect, rgba, push, capacity, written);
}

int osvgpu_encode_c997_msaa_color_clear(
    uint64_t gpu_va, uint32_t pitch, uint32_t width, uint32_t height,
    uint32_t bytes, uint32_t format, uint32_t samples, const uint32_t rgba[4],
    uint32_t *push, size_t capacity, size_t *written)
{
    if (written) *written = 0;
    if (!osvgpu_4x_color_format(format) || (samples == 8 && !OSVGPU_INTERNAL_D3D_MSAA_EXTENDED))
        return OSVGPU_ERR_ARGUMENT;
    return encode_msaa_color_clear(gpu_va, pitch, width, height, bytes,
        format, samples, NULL, rgba, push, capacity, written);
}

int osvgpu_encode_c997_4x_color_clear(
    uint64_t gpu_va, uint32_t pitch, uint32_t width, uint32_t height,
    uint32_t bytes, uint32_t format, const uint32_t rgba[4], uint32_t *push,
    size_t capacity, size_t *written)
{
    return osvgpu_encode_c997_msaa_color_clear(gpu_va, pitch, width, height, bytes,
        format, 4, rgba, push, capacity, written);
}

int osvgpu_encode_c997_rgba8_4x_clear(
    uint64_t gpu_va, uint32_t pitch, uint32_t width, uint32_t height,
    uint32_t bytes, const uint32_t rgba[4], uint32_t *push,
    size_t capacity, size_t *written)
{
    return osvgpu_encode_c997_rgba8_4x_clear_rect(gpu_va, pitch, width, height,
        bytes, NULL, rgba, push, capacity, written);
}

int osvgpu_encode_nv9097_report_semaphore(
    uint64_t report_gpu_va, uint32_t payload,
    uint32_t push[OSVGPU_NV9097_REPORT_DWORDS])
{
    const uint32_t flush_pending_writes = 0u;
    const uint32_t report_fields[4] = {
        (uint32_t)(report_gpu_va >> 32),
        (uint32_t)report_gpu_va,
        payload,
        0x1000f010u /* release after writes; all pipeline stages; one word */
    };
    size_t cursor = 0;
    int status;

    if (push == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (report_gpu_va >= OSVGPU_GPFIFO_GPU_VA_LIMIT ||
        (report_gpu_va & 3u) != 0)
        return OSVGPU_ERR_RANGE;
    status = osvgpu_nv9097_emit_method(push, OSVGPU_NV9097_REPORT_DWORDS,
        &cursor, 0x1144u, &flush_pending_writes, 1u);
    if (status != OSVGPU_OK)
        return status;
    status = osvgpu_nv9097_emit_method(push, OSVGPU_NV9097_REPORT_DWORDS,
        &cursor, 0x1b00u, report_fields, 4u);
    if (status != OSVGPU_OK)
        return status;
    return cursor == OSVGPU_NV9097_REPORT_DWORDS ? OSVGPU_OK : OSVGPU_ERR_FORMAT;
}

int osvgpu_encode_nv9097_class_probe(
    uint64_t report_gpu_va, uint32_t payload,
    uint32_t push[OSVGPU_NV9097_CLASS_PROBE_DWORDS],
    size_t *written_dwords)
{
    const uint32_t class_id[1] = { OSVGPU_ADA_A };
    const uint32_t nop[1] = { 0u };
    size_t cursor = 0;
    int status;

    if (push == NULL || written_dwords == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (report_gpu_va > UINT64_MAX - sizeof(uint32_t) ||
        report_gpu_va >= OSVGPU_GPFIFO_GPU_VA_LIMIT ||
        (report_gpu_va & 3u) != 0)
        return OSVGPU_ERR_RANGE;

    push[cursor++] = 0x20010000u;
    push[cursor++] = class_id[0];
    status = osvgpu_nv9097_emit_method(push,
        OSVGPU_NV9097_CLASS_PROBE_DWORDS, &cursor, 0x0100u, nop, 1u);
    if (status != OSVGPU_OK)
        return status;
    status = osvgpu_encode_nv9097_report_semaphore(report_gpu_va, payload,
        push + cursor);
    if (status != OSVGPU_OK)
        return status;
    cursor += OSVGPU_NV9097_REPORT_DWORDS;
    if (cursor != OSVGPU_NV9097_CLASS_PROBE_DWORDS)
        return OSVGPU_ERR_FORMAT;
    *written_dwords = cursor;
    return OSVGPU_OK;
}

int osvgpu_encode_nv9097_mme_load_probe(
    uint64_t report_gpu_va, uint32_t payload,
    uint32_t push[OSVGPU_NV9097_MME_LOAD_PROBE_DWORDS],
    size_t *written_dwords)
{
    const uint32_t mme_start[2] = { 0u, 0u };
    const uint32_t mme_code[OSVGPU_NV9097_DIAGNOSTIC_MME_DWORDS] = {
        0x00d40007u, 0x18c00555u, 0xb18c0300u, 0x00000003u,
        0x18c00000u, 0x318c0301u, 0x00000003u, 0x18c00000u,
        0x318c0300u,
    };
    uint32_t mme_load[OSVGPU_NV9097_DIAGNOSTIC_MME_DWORDS + 1u];
    const uint32_t nop[1] = { 0u };
    size_t cursor = 0;
    int status;

    if (push == NULL || written_dwords == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (report_gpu_va >= OSVGPU_GPFIFO_GPU_VA_LIMIT ||
        (report_gpu_va & 3u) != 0)
        return OSVGPU_ERR_RANGE;

    push[cursor++] = 0x20010000u;
    push[cursor++] = OSVGPU_ADA_A;
    status = osvgpu_nv9097_emit_method(push,
        OSVGPU_NV9097_MME_LOAD_PROBE_DWORDS, &cursor, 0x011cu,
        mme_start, 2u);
    if (status != OSVGPU_OK)
        return status;
    mme_load[0] = 0u;
    memcpy(&mme_load[1], mme_code, sizeof(mme_code));
    status = osvgpu_nv9097_emit_one_increment(push,
        OSVGPU_NV9097_MME_LOAD_PROBE_DWORDS, &cursor, 0x0114u,
        mme_load, OSVGPU_NV9097_DIAGNOSTIC_MME_DWORDS + 1u);
    if (status != OSVGPU_OK)
        return status;
    status = osvgpu_nv9097_emit_method(push,
        OSVGPU_NV9097_MME_LOAD_PROBE_DWORDS, &cursor, 0x0100u, nop, 1u);
    if (status != OSVGPU_OK)
        return status;
    status = osvgpu_encode_nv9097_report_semaphore(report_gpu_va, payload,
        push + cursor);
    if (status != OSVGPU_OK)
        return status;
    cursor += OSVGPU_NV9097_REPORT_DWORDS;
    if (cursor != OSVGPU_NV9097_MME_LOAD_PROBE_DWORDS)
        return OSVGPU_ERR_FORMAT;
    *written_dwords = cursor;
    return OSVGPU_OK;
}

int osvgpu_encode_nv9097_mme_call_probe(
    uint64_t report_gpu_va, uint32_t payload,
    uint32_t push[OSVGPU_NV9097_MME_CALL_PROBE_DWORDS],
    size_t *written_dwords)
{
    const uint32_t mme_start[2] = { 0u, 0u };
    const uint32_t mme_code[OSVGPU_NV9097_DIAGNOSTIC_MME_DWORDS] = {
        0x00d40007u, 0x18c00555u, 0xb18c0300u, 0x00000003u,
        0x18c00000u, 0x318c0301u, 0x00000003u, 0x18c00000u,
        0x318c0300u,
    };
    uint32_t mme_load[OSVGPU_NV9097_DIAGNOSTIC_MME_DWORDS + 1u];
    const uint32_t call_args[2] = { 0u, 0u };
    size_t cursor = 0;
    int status;

    if (push == NULL || written_dwords == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (report_gpu_va >= OSVGPU_GPFIFO_GPU_VA_LIMIT ||
        (report_gpu_va & 3u) != 0)
        return OSVGPU_ERR_RANGE;

    push[cursor++] = 0x20010000u;
    push[cursor++] = OSVGPU_ADA_A;
    status = osvgpu_nv9097_emit_method(push,
        OSVGPU_NV9097_MME_CALL_PROBE_DWORDS, &cursor, 0x011cu,
        mme_start, 2u);
    if (status != OSVGPU_OK)
        return status;
    mme_load[0] = 0u;
    memcpy(&mme_load[1], mme_code, sizeof(mme_code));
    status = osvgpu_nv9097_emit_one_increment(push,
        OSVGPU_NV9097_MME_CALL_PROBE_DWORDS, &cursor, 0x0114u,
        mme_load, OSVGPU_NV9097_DIAGNOSTIC_MME_DWORDS + 1u);
    if (status != OSVGPU_OK)
        return status;
    status = osvgpu_nv9097_emit_one_increment(push,
        OSVGPU_NV9097_MME_CALL_PROBE_DWORDS, &cursor, 0x3800u,
        call_args, 2u);
    if (status != OSVGPU_OK)
        return status;
    status = osvgpu_encode_nv9097_report_semaphore(report_gpu_va, payload,
        push + cursor);
    if (status != OSVGPU_OK)
        return status;
    cursor += OSVGPU_NV9097_REPORT_DWORDS;
    if (cursor != OSVGPU_NV9097_MME_CALL_PROBE_DWORDS)
        return OSVGPU_ERR_FORMAT;
    *written_dwords = cursor;
    return OSVGPU_OK;
}

int osvgpu_encode_host_sema(uint32_t push[OSVGPU_HOST_SEMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_HOST_SEMA_HDR;
    push[1] = OSVGPU_HOST_SEMA_A;
    push[2] = OSVGPU_HOST_SEMA_B;
    push[3] = OSVGPU_HOST_SEMA_C;
    push[4] = OSVGPU_HOST_SEMA_D;
    return osvgpu_encode_gpfifo_entry(OSVGPU_HOST_SEMA_GPU_VA,
                                      OSVGPU_HOST_SEMA_DWORDS, gp);
}

int osvgpu_encode_graphics_fence(uint32_t push[OSVGPU_HOST_SEMA_DWORDS], uint32_t gp[2])
{
    int result = osvgpu_encode_host_sema(push, gp);
    if (result != OSVGPU_OK)
        return result;
    /* NVC56F_SEMAPHORED (method0x1c): bit20 zero enables wait-for-idle.
     * SEM_EXECUTE uses different polarity; this is the legacy method stream. */
    push[4] &= ~(1u << 20);
    return OSVGPU_OK;
}

int osvgpu_encode_host_sema2(uint32_t push[OSVGPU_HOST_SEMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_HOST_SEMA_HDR;
    push[1] = OSVGPU_HOST_SEMA_A;
    push[2] = OSVGPU_HOST_SEMA2_B;
    push[3] = OSVGPU_HOST_SEMA2_C;
    push[4] = OSVGPU_HOST_SEMA_D;
    return osvgpu_encode_gpfifo_entry(OSVGPU_HOST_SEMA2_GPU_VA,
                                      OSVGPU_HOST_SEMA_DWORDS, gp);
}

int osvgpu_encode_alloc_i2m(uint8_t *dst, size_t dst_bytes,
                            const osvgpu_alloc_i2m *i2m, uint32_t sequence)
{
    uint8_t *payload;

    if (dst == NULL || i2m == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (i2m->h_client == 0 || i2m->h_parent == 0 || i2m->h_object == 0)
        return OSVGPU_ERR_ARGUMENT;
    if (i2m->h_client == i2m->h_parent || i2m->h_object == i2m->h_client ||
        i2m->h_object == i2m->h_parent)
        return OSVGPU_ERR_ARGUMENT;
    if (i2m->h_object >= 0xff0000u && i2m->h_object <= 0xffffffu)
        return OSVGPU_ERR_ARGUMENT;
    if (i2m->h_client != 0xc1d00001u || i2m->h_parent != OSVGPU_CHANNEL_H_OBJECT ||
        i2m->h_object != OSVGPU_I2M_H_OBJECT ||
        i2m->h_class != OSVGPU_KEPLER_INLINE_TO_MEMORY_B)
        return OSVGPU_ERR_FORMAT;
    if (dst_bytes < OSVGPU_ALLOC_OBJECT_MESSAGE)
        return OSVGPU_ERR_RANGE;
    memset(dst, 0, OSVGPU_ALLOC_OBJECT_MESSAGE);
    osvgpu_header_write(dst, OSVGPU_FN_ALLOC_OBJECT,
                        OSVGPU_ALLOC_OBJECT_MESSAGE, sequence);
    payload = dst + OSVGPU_RPC_HEADER_BYTES;
    put_u32(payload + 0x00, i2m->h_client);
    put_u32(payload + 0x04, i2m->h_parent);
    put_u32(payload + 0x08, i2m->h_object);
    put_u32(payload + 0x0c, i2m->h_class);
    put_u32(payload + 0x10, OSVGPU_I2M_PARAM_LEN);
    return OSVGPU_OK;
}

int osvgpu_encode_alloc_gr(uint8_t *dst, size_t dst_bytes,
                           const osvgpu_alloc_gr *gr, uint32_t sequence)
{
    uint8_t *payload;

    if (dst == NULL || gr == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (gr->h_client == 0 || gr->h_parent == 0 || gr->h_object == 0)
        return OSVGPU_ERR_ARGUMENT;
    if (gr->h_client == gr->h_parent || gr->h_object == gr->h_client ||
        gr->h_object == gr->h_parent)
        return OSVGPU_ERR_ARGUMENT;
    if (gr->h_object >= 0xff0000u && gr->h_object <= 0xffffffu)
        return OSVGPU_ERR_ARGUMENT;
    if (gr->h_client != 0xc1d00001u || gr->h_parent != OSVGPU_CHANNEL_H_OBJECT ||
        gr->h_object != OSVGPU_GR_H_OBJECT || gr->h_class != OSVGPU_ADA_A ||
        gr->version != OSVGPU_GR_VERSION || gr->flags != 0 ||
        gr->size != OSVGPU_GR_PARAM_SIZE || gr->caps != 0)
        return OSVGPU_ERR_FORMAT;
    if (dst_bytes < OSVGPU_ALLOC_OBJECT_MESSAGE)
        return OSVGPU_ERR_RANGE;
    memset(dst, 0, OSVGPU_ALLOC_OBJECT_MESSAGE);
    osvgpu_header_write(dst, OSVGPU_FN_ALLOC_OBJECT,
                        OSVGPU_ALLOC_OBJECT_MESSAGE, sequence);
    payload = dst + OSVGPU_RPC_HEADER_BYTES;
    put_u32(payload + 0x00, gr->h_client);
    put_u32(payload + 0x04, gr->h_parent);
    put_u32(payload + 0x08, gr->h_object);
    put_u32(payload + 0x0c, gr->h_class);
    put_u32(payload + 0x10, OSVGPU_GR_PARAM_LEN);
    put_u32(payload + 0x18, gr->version);
    put_u32(payload + 0x1c, gr->flags);
    put_u32(payload + 0x20, gr->size);
    put_u32(payload + 0x24, gr->caps);
    return OSVGPU_OK;
}

int osvgpu_encode_alloc_gr_isolated(uint8_t *dst, size_t dst_bytes,
    const osvgpu_alloc_gr *gr, uint32_t sequence)
{
    uint8_t *payload;

    if (dst == NULL || gr == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (gr->h_client != 0xc1d00001u ||
        !compute_process_handle(gr->h_parent) ||
        !compute_process_handle(gr->h_object) ||
        gr->h_parent == gr->h_object || gr->h_class != OSVGPU_ADA_A ||
        gr->version != OSVGPU_GR_VERSION || gr->flags != 0 ||
        gr->size != OSVGPU_GR_PARAM_SIZE || gr->caps != 0)
        return OSVGPU_ERR_FORMAT;
    if (dst_bytes < OSVGPU_ALLOC_OBJECT_MESSAGE)
        return OSVGPU_ERR_RANGE;
    memset(dst, 0, OSVGPU_ALLOC_OBJECT_MESSAGE);
    osvgpu_header_write(dst, OSVGPU_FN_ALLOC_OBJECT,
        OSVGPU_ALLOC_OBJECT_MESSAGE, sequence);
    payload = dst + OSVGPU_RPC_HEADER_BYTES;
    put_u32(payload + 0x00, gr->h_client);
    put_u32(payload + 0x04, gr->h_parent);
    put_u32(payload + 0x08, gr->h_object);
    put_u32(payload + 0x0c, gr->h_class);
    put_u32(payload + 0x10, OSVGPU_GR_PARAM_LEN);
    put_u32(payload + 0x18, gr->version);
    put_u32(payload + 0x1c, gr->flags);
    put_u32(payload + 0x20, gr->size);
    put_u32(payload + 0x24, gr->caps);
    return OSVGPU_OK;
}

static int encode_alloc_compute_class(uint8_t *dst, size_t dst_bytes,
    uint32_t h_client, uint32_t h_parent, uint32_t h_object,
    uint32_t sequence, int isolated)
{
    uint8_t *payload;
    if (!dst) return OSVGPU_ERR_ARGUMENT;
    if (h_client != 0xc1d00001u ||
        (isolated ? (!compute_process_handle(h_parent) ||
        !compute_process_handle(h_object) || h_parent == h_object) : (!fixed_compute_channel(h_parent) ||
        h_object != (capture_channel(h_parent) ?
            OSVGPU_CAPTURE_CLASS_H_OBJECT : OSVGPU_COMPUTE_CLASS_H_OBJECT))))
        return OSVGPU_ERR_FORMAT;
    if (dst_bytes < OSVGPU_ALLOC_OBJECT_MESSAGE) return OSVGPU_ERR_RANGE;
    memset(dst, 0, OSVGPU_ALLOC_OBJECT_MESSAGE);
    osvgpu_header_write(dst, OSVGPU_FN_ALLOC_OBJECT,
        OSVGPU_ALLOC_OBJECT_MESSAGE, sequence);
    payload = dst + OSVGPU_RPC_HEADER_BYTES;
    put_u32(payload + 0x00, h_client);
    put_u32(payload + 0x04, h_parent);
    put_u32(payload + 0x08, h_object);
    put_u32(payload + 0x0c, OSVGPU_ADA_COMPUTE_A);
    /* This class has no guest-supplied allocation parameter block. */
    put_u32(payload + 0x10, 0);
    return OSVGPU_OK;
}

int osvgpu_encode_alloc_compute_class(uint8_t *dst, size_t dst_bytes,
    uint32_t h_client, uint32_t h_parent, uint32_t h_object,
    uint32_t sequence)
{
    return encode_alloc_compute_class(dst, dst_bytes, h_client, h_parent, h_object, sequence, 0);
}

int osvgpu_encode_alloc_compute_class_isolated(uint8_t *dst, size_t dst_bytes,
    uint32_t h_client, uint32_t h_parent, uint32_t h_object,
    uint32_t sequence)
{
    return encode_alloc_compute_class(dst, dst_bytes, h_client, h_parent, h_object, sequence, 1);
}

int osvgpu_encode_alloc_ce(uint8_t *dst, size_t dst_bytes,
                           const osvgpu_alloc_ce *ce, uint32_t sequence)
{
    uint8_t *payload;

    if (dst == NULL || ce == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (ce->h_client == 0 || ce->h_parent == 0 || ce->h_object == 0)
        return OSVGPU_ERR_ARGUMENT;
    if (ce->h_client == ce->h_parent || ce->h_object == ce->h_client ||
        ce->h_object == ce->h_parent)
        return OSVGPU_ERR_ARGUMENT;
    if (ce->h_object >= 0xff0000u && ce->h_object <= 0xffffffu)
        return OSVGPU_ERR_ARGUMENT;
    if (ce->h_client != 0xc1d00001u || ce->h_parent != OSVGPU_CE_CHANNEL_H_OBJECT ||
        ce->h_object != OSVGPU_CE_COPY_H_OBJECT ||
        ce->h_class != OSVGPU_AMPERE_DMA_COPY_B ||
        ce->version != OSVGPU_CE_COPY_VERSION ||
        ce->engine_instance != OSVGPU_CE_COPY_ENGINE)
        return OSVGPU_ERR_FORMAT;
    if (dst_bytes < OSVGPU_ALLOC_OBJECT_MESSAGE)
        return OSVGPU_ERR_RANGE;
    memset(dst, 0, OSVGPU_ALLOC_OBJECT_MESSAGE);
    osvgpu_header_write(dst, OSVGPU_FN_ALLOC_OBJECT,
                        OSVGPU_ALLOC_OBJECT_MESSAGE, sequence);
    payload = dst + OSVGPU_RPC_HEADER_BYTES;
    put_u32(payload + 0x00, ce->h_client);
    put_u32(payload + 0x04, ce->h_parent);
    put_u32(payload + 0x08, ce->h_object);
    put_u32(payload + 0x0c, ce->h_class);
    put_u32(payload + 0x10, OSVGPU_CE_COPY_PARAM_LEN);
    put_u32(payload + 0x18, ce->version);
    put_u32(payload + 0x1c, ce->engine_instance);
    return OSVGPU_OK;
}

int osvgpu_encode_ce_sema(uint32_t push[OSVGPU_HOST_SEMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_HOST_SEMA_HDR;
    push[1] = OSVGPU_CE_SEMA_A;
    push[2] = OSVGPU_CE_SEMA_B;
    push[3] = OSVGPU_CE_SEMA_C;
    push[4] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_GP_ENTRY0;
    gp[1] = OSVGPU_CE_GP_ENTRY1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push2_sema(uint32_t push[OSVGPU_HOST_SEMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_HOST_SEMA_HDR;
    push[1] = OSVGPU_CE_SEMA_A;
    push[2] = OSVGPU_CE_PUSH2_SEMA_B;
    push[3] = OSVGPU_CE_PUSH2_SEMA_C;
    push[4] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH2_SEMA_GP0;
    gp[1] = OSVGPU_CE_PUSH2_SEMA_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push3_sema(uint32_t push[OSVGPU_HOST_SEMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_HOST_SEMA_HDR;
    push[1] = OSVGPU_CE_SEMA_A;
    push[2] = OSVGPU_CE_PUSH3_SEMA_B;
    push[3] = OSVGPU_CE_PUSH3_SEMA_C;
    push[4] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH3_SEMA_GP0;
    gp[1] = OSVGPU_CE_PUSH3_SEMA_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push4_sema(uint32_t push[OSVGPU_HOST_SEMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_HOST_SEMA_HDR;
    push[1] = OSVGPU_CE_SEMA_A;
    push[2] = OSVGPU_CE_PUSH4_SEMA_B;
    push[3] = OSVGPU_CE_PUSH4_SEMA_C;
    push[4] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH4_SEMA_GP0;
    gp[1] = OSVGPU_CE_PUSH4_SEMA_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push5_sema(uint32_t push[OSVGPU_HOST_SEMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_HOST_SEMA_HDR;
    push[1] = OSVGPU_CE_SEMA_A;
    push[2] = OSVGPU_CE_PUSH5_SEMA_B;
    push[3] = OSVGPU_CE_PUSH5_SEMA_C;
    push[4] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH5_SEMA_GP0;
    gp[1] = OSVGPU_CE_PUSH5_SEMA_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push6_sema(uint32_t push[OSVGPU_HOST_SEMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_HOST_SEMA_HDR;
    push[1] = OSVGPU_CE_SEMA_A;
    push[2] = OSVGPU_CE_PUSH6_SEMA_B;
    push[3] = OSVGPU_CE_PUSH6_SEMA_C;
    push[4] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH6_SEMA_GP0;
    gp[1] = OSVGPU_CE_PUSH6_SEMA_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push7_sema(uint32_t push[OSVGPU_HOST_SEMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_HOST_SEMA_HDR;
    push[1] = OSVGPU_CE_SEMA_A;
    push[2] = OSVGPU_CE_PUSH7_SEMA_B;
    push[3] = OSVGPU_CE_PUSH7_SEMA_C;
    push[4] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH7_SEMA_GP0;
    gp[1] = OSVGPU_CE_PUSH7_SEMA_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push8_sema(uint32_t push[OSVGPU_HOST_SEMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_HOST_SEMA_HDR;
    push[1] = OSVGPU_CE_SEMA_A;
    push[2] = OSVGPU_CE_PUSH8_SEMA_B;
    push[3] = OSVGPU_CE_PUSH8_SEMA_C;
    push[4] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH8_SEMA_GP0;
    gp[1] = OSVGPU_CE_PUSH8_SEMA_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push9_sema(uint32_t push[OSVGPU_HOST_SEMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_HOST_SEMA_HDR;
    push[1] = OSVGPU_CE_SEMA_A;
    push[2] = OSVGPU_CE_PUSH9_SEMA_B;
    push[3] = OSVGPU_CE_PUSH9_SEMA_C;
    push[4] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH9_SEMA_GP0;
    gp[1] = OSVGPU_CE_PUSH9_SEMA_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push10_sema(uint32_t push[OSVGPU_HOST_SEMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_HOST_SEMA_HDR;
    push[1] = OSVGPU_CE_SEMA_A;
    push[2] = OSVGPU_CE_PUSH10_SEMA_B;
    push[3] = OSVGPU_CE_PUSH10_SEMA_C;
    push[4] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH10_SEMA_GP0;
    gp[1] = OSVGPU_CE_PUSH10_SEMA_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push11_sema(uint32_t push[OSVGPU_HOST_SEMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_HOST_SEMA_HDR;
    push[1] = OSVGPU_CE_SEMA_A;
    push[2] = OSVGPU_CE_PUSH11_SEMA_B;
    push[3] = OSVGPU_CE_PUSH11_SEMA_C;
    push[4] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH11_SEMA_GP0;
    gp[1] = OSVGPU_CE_PUSH11_SEMA_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push19_sema(uint32_t push[OSVGPU_HOST_SEMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_HOST_SEMA_HDR;
    push[1] = OSVGPU_CE_SEMA_A;
    push[2] = OSVGPU_CE_PUSH19_SEMA_B;
    push[3] = OSVGPU_CE_PUSH19_SEMA_C;
    push[4] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH19_SEMA_GP0;
    gp[1] = OSVGPU_CE_PUSH19_SEMA_GP1;
    return OSVGPU_OK;
}
int osvgpu_encode_ce_push18_sema(uint32_t push[OSVGPU_HOST_SEMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_HOST_SEMA_HDR;
    push[1] = OSVGPU_CE_SEMA_A;
    push[2] = OSVGPU_CE_PUSH18_SEMA_B;
    push[3] = OSVGPU_CE_PUSH18_SEMA_C;
    push[4] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH18_SEMA_GP0;
    gp[1] = OSVGPU_CE_PUSH18_SEMA_GP1;
    return OSVGPU_OK;
}
int osvgpu_encode_ce_push17_sema(uint32_t push[OSVGPU_HOST_SEMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_HOST_SEMA_HDR;
    push[1] = OSVGPU_CE_SEMA_A;
    push[2] = OSVGPU_CE_PUSH17_SEMA_B;
    push[3] = OSVGPU_CE_PUSH17_SEMA_C;
    push[4] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH17_SEMA_GP0;
    gp[1] = OSVGPU_CE_PUSH17_SEMA_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push16_sema(uint32_t push[OSVGPU_HOST_SEMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_HOST_SEMA_HDR;
    push[1] = OSVGPU_CE_SEMA_A;
    push[2] = OSVGPU_CE_PUSH16_SEMA_B;
    push[3] = OSVGPU_CE_PUSH16_SEMA_C;
    push[4] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH16_SEMA_GP0;
    gp[1] = OSVGPU_CE_PUSH16_SEMA_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push15_sema(uint32_t push[OSVGPU_HOST_SEMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_HOST_SEMA_HDR;
    push[1] = OSVGPU_CE_SEMA_A;
    push[2] = OSVGPU_CE_PUSH15_SEMA_B;
    push[3] = OSVGPU_CE_PUSH15_SEMA_C;
    push[4] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH15_SEMA_GP0;
    gp[1] = OSVGPU_CE_PUSH15_SEMA_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push14_sema(uint32_t push[OSVGPU_HOST_SEMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_HOST_SEMA_HDR;
    push[1] = OSVGPU_CE_SEMA_A;
    push[2] = OSVGPU_CE_PUSH14_SEMA_B;
    push[3] = OSVGPU_CE_PUSH14_SEMA_C;
    push[4] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH14_SEMA_GP0;
    gp[1] = OSVGPU_CE_PUSH14_SEMA_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push13_sema(uint32_t push[OSVGPU_HOST_SEMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_HOST_SEMA_HDR;
    push[1] = OSVGPU_CE_SEMA_A;
    push[2] = OSVGPU_CE_PUSH13_SEMA_B;
    push[3] = OSVGPU_CE_PUSH13_SEMA_C;
    push[4] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH13_SEMA_GP0;
    gp[1] = OSVGPU_CE_PUSH13_SEMA_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push12_sema(uint32_t push[OSVGPU_HOST_SEMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_HOST_SEMA_HDR;
    push[1] = OSVGPU_CE_SEMA_A;
    push[2] = OSVGPU_CE_PUSH12_SEMA_B;
    push[3] = OSVGPU_CE_PUSH12_SEMA_C;
    push[4] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH12_SEMA_GP0;
    gp[1] = OSVGPU_CE_PUSH12_SEMA_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push15_tail(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH15_TAIL_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH15_TAIL_OUT_LO;
    push[7] = OSVGPU_CE_PUSH15_TAIL_PITCH;
    push[8] = OSVGPU_CE_PUSH15_TAIL_PITCH;
    push[9] = OSVGPU_CE_PUSH15_TAIL_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH15_TAIL_SEMA_B;
    push[16] = OSVGPU_CE_PUSH15_TAIL_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH15_TAIL_GP0;
    gp[1] = OSVGPU_CE_PUSH15_TAIL_GP1;
    return OSVGPU_OK;
}
int osvgpu_encode_ce_push14_tail(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH14_TAIL_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH14_TAIL_OUT_LO;
    push[7] = OSVGPU_CE_PUSH14_TAIL_PITCH;
    push[8] = OSVGPU_CE_PUSH14_TAIL_PITCH;
    push[9] = OSVGPU_CE_PUSH14_TAIL_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH14_TAIL_SEMA_B;
    push[16] = OSVGPU_CE_PUSH14_TAIL_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH14_TAIL_GP0;
    gp[1] = OSVGPU_CE_PUSH14_TAIL_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push13_tail(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH13_TAIL_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH13_TAIL_OUT_LO;
    push[7] = OSVGPU_CE_PUSH13_TAIL_PITCH;
    push[8] = OSVGPU_CE_PUSH13_TAIL_PITCH;
    push[9] = OSVGPU_CE_PUSH13_TAIL_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH13_TAIL_SEMA_B;
    push[16] = OSVGPU_CE_PUSH13_TAIL_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH13_TAIL_GP0;
    gp[1] = OSVGPU_CE_PUSH13_TAIL_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push19_tail(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH19_TAIL_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH19_TAIL_OUT_LO;
    push[7] = OSVGPU_CE_PUSH19_TAIL_PITCH;
    push[8] = OSVGPU_CE_PUSH19_TAIL_PITCH;
    push[9] = OSVGPU_CE_PUSH19_TAIL_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH19_TAIL_SEMA_B;
    push[16] = OSVGPU_CE_PUSH19_TAIL_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH19_TAIL_GP0;
    gp[1] = OSVGPU_CE_PUSH19_TAIL_GP1;
    return OSVGPU_OK;
}
int osvgpu_encode_ce_push18_tail(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH18_TAIL_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH18_TAIL_OUT_LO;
    push[7] = OSVGPU_CE_PUSH18_TAIL_PITCH;
    push[8] = OSVGPU_CE_PUSH18_TAIL_PITCH;
    push[9] = OSVGPU_CE_PUSH18_TAIL_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH18_TAIL_SEMA_B;
    push[16] = OSVGPU_CE_PUSH18_TAIL_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH18_TAIL_GP0;
    gp[1] = OSVGPU_CE_PUSH18_TAIL_GP1;
    return OSVGPU_OK;
}int osvgpu_encode_ce_push17_tail(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH17_TAIL_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH17_TAIL_OUT_LO;
    push[7] = OSVGPU_CE_PUSH17_TAIL_PITCH;
    push[8] = OSVGPU_CE_PUSH17_TAIL_PITCH;
    push[9] = OSVGPU_CE_PUSH17_TAIL_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH17_TAIL_SEMA_B;
    push[16] = OSVGPU_CE_PUSH17_TAIL_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH17_TAIL_GP0;
    gp[1] = OSVGPU_CE_PUSH17_TAIL_GP1;
    return OSVGPU_OK;
}
int osvgpu_encode_ce_push16_tail(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH16_TAIL_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH16_TAIL_OUT_LO;
    push[7] = OSVGPU_CE_PUSH16_TAIL_PITCH;
    push[8] = OSVGPU_CE_PUSH16_TAIL_PITCH;
    push[9] = OSVGPU_CE_PUSH16_TAIL_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH16_TAIL_SEMA_B;
    push[16] = OSVGPU_CE_PUSH16_TAIL_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH16_TAIL_GP0;
    gp[1] = OSVGPU_CE_PUSH16_TAIL_GP1;
    return OSVGPU_OK;
}
int osvgpu_encode_ce_push19_src256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH19_SRC256_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH19_SRC256_OUT_LO;
    push[7] = OSVGPU_CE_PUSH19_SRC256_PITCH;
    push[8] = OSVGPU_CE_PUSH19_SRC256_PITCH;
    push[9] = OSVGPU_CE_PUSH19_SRC256_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH19_SRC256_SEMA_B;
    push[16] = OSVGPU_CE_PUSH19_SRC256_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH19_SRC256_GP0;
    gp[1] = OSVGPU_CE_PUSH19_SRC256_GP1;
    return OSVGPU_OK;
}
int osvgpu_encode_ce_push18_src256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH18_SRC256_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH18_SRC256_OUT_LO;
    push[7] = OSVGPU_CE_PUSH18_SRC256_PITCH;
    push[8] = OSVGPU_CE_PUSH18_SRC256_PITCH;
    push[9] = OSVGPU_CE_PUSH18_SRC256_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH18_SRC256_SEMA_B;
    push[16] = OSVGPU_CE_PUSH18_SRC256_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH18_SRC256_GP0;
    gp[1] = OSVGPU_CE_PUSH18_SRC256_GP1;
    return OSVGPU_OK;
}
int osvgpu_encode_ce_push17_src256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH17_SRC256_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH17_SRC256_OUT_LO;
    push[7] = OSVGPU_CE_PUSH17_SRC256_PITCH;
    push[8] = OSVGPU_CE_PUSH17_SRC256_PITCH;
    push[9] = OSVGPU_CE_PUSH17_SRC256_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH17_SRC256_SEMA_B;
    push[16] = OSVGPU_CE_PUSH17_SRC256_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH17_SRC256_GP0;
    gp[1] = OSVGPU_CE_PUSH17_SRC256_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push16_src256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH16_SRC256_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH16_SRC256_OUT_LO;
    push[7] = OSVGPU_CE_PUSH16_SRC256_PITCH;
    push[8] = OSVGPU_CE_PUSH16_SRC256_PITCH;
    push[9] = OSVGPU_CE_PUSH16_SRC256_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH16_SRC256_SEMA_B;
    push[16] = OSVGPU_CE_PUSH16_SRC256_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH16_SRC256_GP0;
    gp[1] = OSVGPU_CE_PUSH16_SRC256_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push15_src256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH15_SRC256_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH15_SRC256_OUT_LO;
    push[7] = OSVGPU_CE_PUSH15_SRC256_PITCH;
    push[8] = OSVGPU_CE_PUSH15_SRC256_PITCH;
    push[9] = OSVGPU_CE_PUSH15_SRC256_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH15_SRC256_SEMA_B;
    push[16] = OSVGPU_CE_PUSH15_SRC256_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH15_SRC256_GP0;
    gp[1] = OSVGPU_CE_PUSH15_SRC256_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push14_src256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH14_SRC256_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH14_SRC256_OUT_LO;
    push[7] = OSVGPU_CE_PUSH14_SRC256_PITCH;
    push[8] = OSVGPU_CE_PUSH14_SRC256_PITCH;
    push[9] = OSVGPU_CE_PUSH14_SRC256_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH14_SRC256_SEMA_B;
    push[16] = OSVGPU_CE_PUSH14_SRC256_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH14_SRC256_GP0;
    gp[1] = OSVGPU_CE_PUSH14_SRC256_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push13_src256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH13_SRC256_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH13_SRC256_OUT_LO;
    push[7] = OSVGPU_CE_PUSH13_SRC256_PITCH;
    push[8] = OSVGPU_CE_PUSH13_SRC256_PITCH;
    push[9] = OSVGPU_CE_PUSH13_SRC256_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH13_SRC256_SEMA_B;
    push[16] = OSVGPU_CE_PUSH13_SRC256_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH13_SRC256_GP0;
    gp[1] = OSVGPU_CE_PUSH13_SRC256_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push19_src512(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH19_SRC512_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH19_SRC512_OUT_LO;
    push[7] = OSVGPU_CE_PUSH19_SRC512_PITCH;
    push[8] = OSVGPU_CE_PUSH19_SRC512_PITCH;
    push[9] = OSVGPU_CE_PUSH19_SRC512_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH19_SRC512_SEMA_B;
    push[16] = OSVGPU_CE_PUSH19_SRC512_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH19_SRC512_GP0;
    gp[1] = OSVGPU_CE_PUSH19_SRC512_GP1;
    return OSVGPU_OK;
}
int osvgpu_encode_ce_push18_src512(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH18_SRC512_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH18_SRC512_OUT_LO;
    push[7] = OSVGPU_CE_PUSH18_SRC512_PITCH;
    push[8] = OSVGPU_CE_PUSH18_SRC512_PITCH;
    push[9] = OSVGPU_CE_PUSH18_SRC512_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH18_SRC512_SEMA_B;
    push[16] = OSVGPU_CE_PUSH18_SRC512_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH18_SRC512_GP0;
    gp[1] = OSVGPU_CE_PUSH18_SRC512_GP1;
    return OSVGPU_OK;
}
int osvgpu_encode_ce_push17_src512(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH17_SRC512_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH17_SRC512_OUT_LO;
    push[7] = OSVGPU_CE_PUSH17_SRC512_PITCH;
    push[8] = OSVGPU_CE_PUSH17_SRC512_PITCH;
    push[9] = OSVGPU_CE_PUSH17_SRC512_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH17_SRC512_SEMA_B;
    push[16] = OSVGPU_CE_PUSH17_SRC512_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH17_SRC512_GP0;
    gp[1] = OSVGPU_CE_PUSH17_SRC512_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push16_src512(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH16_SRC512_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH16_SRC512_OUT_LO;
    push[7] = OSVGPU_CE_PUSH16_SRC512_PITCH;
    push[8] = OSVGPU_CE_PUSH16_SRC512_PITCH;
    push[9] = OSVGPU_CE_PUSH16_SRC512_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH16_SRC512_SEMA_B;
    push[16] = OSVGPU_CE_PUSH16_SRC512_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH16_SRC512_GP0;
    gp[1] = OSVGPU_CE_PUSH16_SRC512_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push15_src512(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH15_SRC512_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH15_SRC512_OUT_LO;
    push[7] = OSVGPU_CE_PUSH15_SRC512_PITCH;
    push[8] = OSVGPU_CE_PUSH15_SRC512_PITCH;
    push[9] = OSVGPU_CE_PUSH15_SRC512_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH15_SRC512_SEMA_B;
    push[16] = OSVGPU_CE_PUSH15_SRC512_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH15_SRC512_GP0;
    gp[1] = OSVGPU_CE_PUSH15_SRC512_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push14_src512(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH14_SRC512_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH14_SRC512_OUT_LO;
    push[7] = OSVGPU_CE_PUSH14_SRC512_PITCH;
    push[8] = OSVGPU_CE_PUSH14_SRC512_PITCH;
    push[9] = OSVGPU_CE_PUSH14_SRC512_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH14_SRC512_SEMA_B;
    push[16] = OSVGPU_CE_PUSH14_SRC512_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH14_SRC512_GP0;
    gp[1] = OSVGPU_CE_PUSH14_SRC512_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push13_src512(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH13_SRC512_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH13_SRC512_OUT_LO;
    push[7] = OSVGPU_CE_PUSH13_SRC512_PITCH;
    push[8] = OSVGPU_CE_PUSH13_SRC512_PITCH;
    push[9] = OSVGPU_CE_PUSH13_SRC512_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH13_SRC512_SEMA_B;
    push[16] = OSVGPU_CE_PUSH13_SRC512_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH13_SRC512_GP0;
    gp[1] = OSVGPU_CE_PUSH13_SRC512_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push19_dma1024(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH19_DMA1024_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH19_DMA1024_OUT_LO;
    push[7] = OSVGPU_CE_PUSH19_DMA1024_PITCH;
    push[8] = OSVGPU_CE_PUSH19_DMA1024_PITCH;
    push[9] = OSVGPU_CE_PUSH19_DMA1024_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH19_DMA1024_SEMA_B;
    push[16] = OSVGPU_CE_PUSH19_DMA1024_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH19_DMA1024_GP0;
    gp[1] = OSVGPU_CE_PUSH19_DMA1024_GP1;
    return OSVGPU_OK;
}
int osvgpu_encode_ce_push18_dma1024(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH18_DMA1024_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH18_DMA1024_OUT_LO;
    push[7] = OSVGPU_CE_PUSH18_DMA1024_PITCH;
    push[8] = OSVGPU_CE_PUSH18_DMA1024_PITCH;
    push[9] = OSVGPU_CE_PUSH18_DMA1024_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH18_DMA1024_SEMA_B;
    push[16] = OSVGPU_CE_PUSH18_DMA1024_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH18_DMA1024_GP0;
    gp[1] = OSVGPU_CE_PUSH18_DMA1024_GP1;
    return OSVGPU_OK;
}
int osvgpu_encode_ce_push17_dma1024(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH17_DMA1024_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH17_DMA1024_OUT_LO;
    push[7] = OSVGPU_CE_PUSH17_DMA1024_PITCH;
    push[8] = OSVGPU_CE_PUSH17_DMA1024_PITCH;
    push[9] = OSVGPU_CE_PUSH17_DMA1024_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH17_DMA1024_SEMA_B;
    push[16] = OSVGPU_CE_PUSH17_DMA1024_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH17_DMA1024_GP0;
    gp[1] = OSVGPU_CE_PUSH17_DMA1024_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push16_dma1024(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH16_DMA1024_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH16_DMA1024_OUT_LO;
    push[7] = OSVGPU_CE_PUSH16_DMA1024_PITCH;
    push[8] = OSVGPU_CE_PUSH16_DMA1024_PITCH;
    push[9] = OSVGPU_CE_PUSH16_DMA1024_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH16_DMA1024_SEMA_B;
    push[16] = OSVGPU_CE_PUSH16_DMA1024_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH16_DMA1024_GP0;
    gp[1] = OSVGPU_CE_PUSH16_DMA1024_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push15_dma1024(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH15_DMA1024_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH15_DMA1024_OUT_LO;
    push[7] = OSVGPU_CE_PUSH15_DMA1024_PITCH;
    push[8] = OSVGPU_CE_PUSH15_DMA1024_PITCH;
    push[9] = OSVGPU_CE_PUSH15_DMA1024_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH15_DMA1024_SEMA_B;
    push[16] = OSVGPU_CE_PUSH15_DMA1024_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH15_DMA1024_GP0;
    gp[1] = OSVGPU_CE_PUSH15_DMA1024_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push14_dma1024(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH14_DMA1024_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH14_DMA1024_OUT_LO;
    push[7] = OSVGPU_CE_PUSH14_DMA1024_PITCH;
    push[8] = OSVGPU_CE_PUSH14_DMA1024_PITCH;
    push[9] = OSVGPU_CE_PUSH14_DMA1024_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH14_DMA1024_SEMA_B;
    push[16] = OSVGPU_CE_PUSH14_DMA1024_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH14_DMA1024_GP0;
    gp[1] = OSVGPU_CE_PUSH14_DMA1024_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push13_dma1024(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH13_DMA1024_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH13_DMA1024_OUT_LO;
    push[7] = OSVGPU_CE_PUSH13_DMA1024_PITCH;
    push[8] = OSVGPU_CE_PUSH13_DMA1024_PITCH;
    push[9] = OSVGPU_CE_PUSH13_DMA1024_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH13_DMA1024_SEMA_B;
    push[16] = OSVGPU_CE_PUSH13_DMA1024_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH13_DMA1024_GP0;
    gp[1] = OSVGPU_CE_PUSH13_DMA1024_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push19_dma256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH19_DMA256_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH19_DMA256_OUT_LO;
    push[7] = OSVGPU_CE_PUSH19_DMA256_PITCH;
    push[8] = OSVGPU_CE_PUSH19_DMA256_PITCH;
    push[9] = OSVGPU_CE_PUSH19_DMA256_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH19_DMA256_SEMA_B;
    push[16] = OSVGPU_CE_PUSH19_DMA256_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH19_DMA256_GP0;
    gp[1] = OSVGPU_CE_PUSH19_DMA256_GP1;
    return OSVGPU_OK;
}
int osvgpu_encode_ce_push18_dma256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH18_DMA256_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH18_DMA256_OUT_LO;
    push[7] = OSVGPU_CE_PUSH18_DMA256_PITCH;
    push[8] = OSVGPU_CE_PUSH18_DMA256_PITCH;
    push[9] = OSVGPU_CE_PUSH18_DMA256_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH18_DMA256_SEMA_B;
    push[16] = OSVGPU_CE_PUSH18_DMA256_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH18_DMA256_GP0;
    gp[1] = OSVGPU_CE_PUSH18_DMA256_GP1;
    return OSVGPU_OK;
}
int osvgpu_encode_ce_push17_dma256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH17_DMA256_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH17_DMA256_OUT_LO;
    push[7] = OSVGPU_CE_PUSH17_DMA256_PITCH;
    push[8] = OSVGPU_CE_PUSH17_DMA256_PITCH;
    push[9] = OSVGPU_CE_PUSH17_DMA256_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH17_DMA256_SEMA_B;
    push[16] = OSVGPU_CE_PUSH17_DMA256_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH17_DMA256_GP0;
    gp[1] = OSVGPU_CE_PUSH17_DMA256_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push16_dma256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH16_DMA256_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH16_DMA256_OUT_LO;
    push[7] = OSVGPU_CE_PUSH16_DMA256_PITCH;
    push[8] = OSVGPU_CE_PUSH16_DMA256_PITCH;
    push[9] = OSVGPU_CE_PUSH16_DMA256_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH16_DMA256_SEMA_B;
    push[16] = OSVGPU_CE_PUSH16_DMA256_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH16_DMA256_GP0;
    gp[1] = OSVGPU_CE_PUSH16_DMA256_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push15_dma256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH15_DMA256_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH15_DMA256_OUT_LO;
    push[7] = OSVGPU_CE_PUSH15_DMA256_PITCH;
    push[8] = OSVGPU_CE_PUSH15_DMA256_PITCH;
    push[9] = OSVGPU_CE_PUSH15_DMA256_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH15_DMA256_SEMA_B;
    push[16] = OSVGPU_CE_PUSH15_DMA256_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH15_DMA256_GP0;
    gp[1] = OSVGPU_CE_PUSH15_DMA256_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push14_dma256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH14_DMA256_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH14_DMA256_OUT_LO;
    push[7] = OSVGPU_CE_PUSH14_DMA256_PITCH;
    push[8] = OSVGPU_CE_PUSH14_DMA256_PITCH;
    push[9] = OSVGPU_CE_PUSH14_DMA256_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH14_DMA256_SEMA_B;
    push[16] = OSVGPU_CE_PUSH14_DMA256_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH14_DMA256_GP0;
    gp[1] = OSVGPU_CE_PUSH14_DMA256_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push13_dma256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH13_DMA256_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH13_DMA256_OUT_LO;
    push[7] = OSVGPU_CE_PUSH13_DMA256_PITCH;
    push[8] = OSVGPU_CE_PUSH13_DMA256_PITCH;
    push[9] = OSVGPU_CE_PUSH13_DMA256_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH13_DMA256_SEMA_B;
    push[16] = OSVGPU_CE_PUSH13_DMA256_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH13_DMA256_GP0;
    gp[1] = OSVGPU_CE_PUSH13_DMA256_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push19_dma64(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH19_DMA64_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH19_DMA64_OUT_LO;
    push[7] = OSVGPU_CE_PUSH19_DMA64_PITCH;
    push[8] = OSVGPU_CE_PUSH19_DMA64_PITCH;
    push[9] = OSVGPU_CE_PUSH19_DMA64_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH19_DMA64_SEMA_B;
    push[16] = OSVGPU_CE_PUSH19_DMA64_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH19_DMA64_GP0;
    gp[1] = OSVGPU_CE_PUSH19_DMA64_GP1;
    return OSVGPU_OK;
}
int osvgpu_encode_ce_push18_dma64(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH18_DMA64_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH18_DMA64_OUT_LO;
    push[7] = OSVGPU_CE_PUSH18_DMA64_PITCH;
    push[8] = OSVGPU_CE_PUSH18_DMA64_PITCH;
    push[9] = OSVGPU_CE_PUSH18_DMA64_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH18_DMA64_SEMA_B;
    push[16] = OSVGPU_CE_PUSH18_DMA64_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH18_DMA64_GP0;
    gp[1] = OSVGPU_CE_PUSH18_DMA64_GP1;
    return OSVGPU_OK;
}
int osvgpu_encode_ce_push17_dma64(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH17_DMA64_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH17_DMA64_OUT_LO;
    push[7] = OSVGPU_CE_PUSH17_DMA64_PITCH;
    push[8] = OSVGPU_CE_PUSH17_DMA64_PITCH;
    push[9] = OSVGPU_CE_PUSH17_DMA64_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH17_DMA64_SEMA_B;
    push[16] = OSVGPU_CE_PUSH17_DMA64_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH17_DMA64_GP0;
    gp[1] = OSVGPU_CE_PUSH17_DMA64_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push16_dma64(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH16_DMA64_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH16_DMA64_OUT_LO;
    push[7] = OSVGPU_CE_PUSH16_DMA64_PITCH;
    push[8] = OSVGPU_CE_PUSH16_DMA64_PITCH;
    push[9] = OSVGPU_CE_PUSH16_DMA64_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH16_DMA64_SEMA_B;
    push[16] = OSVGPU_CE_PUSH16_DMA64_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH16_DMA64_GP0;
    gp[1] = OSVGPU_CE_PUSH16_DMA64_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push15_dma64(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH15_DMA64_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH15_DMA64_OUT_LO;
    push[7] = OSVGPU_CE_PUSH15_DMA64_PITCH;
    push[8] = OSVGPU_CE_PUSH15_DMA64_PITCH;
    push[9] = OSVGPU_CE_PUSH15_DMA64_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH15_DMA64_SEMA_B;
    push[16] = OSVGPU_CE_PUSH15_DMA64_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH15_DMA64_GP0;
    gp[1] = OSVGPU_CE_PUSH15_DMA64_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push14_dma64(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH14_DMA64_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH14_DMA64_OUT_LO;
    push[7] = OSVGPU_CE_PUSH14_DMA64_PITCH;
    push[8] = OSVGPU_CE_PUSH14_DMA64_PITCH;
    push[9] = OSVGPU_CE_PUSH14_DMA64_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH14_DMA64_SEMA_B;
    push[16] = OSVGPU_CE_PUSH14_DMA64_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH14_DMA64_GP0;
    gp[1] = OSVGPU_CE_PUSH14_DMA64_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push13_dma64(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH13_DMA64_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH13_DMA64_OUT_LO;
    push[7] = OSVGPU_CE_PUSH13_DMA64_PITCH;
    push[8] = OSVGPU_CE_PUSH13_DMA64_PITCH;
    push[9] = OSVGPU_CE_PUSH13_DMA64_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH13_DMA64_SEMA_B;
    push[16] = OSVGPU_CE_PUSH13_DMA64_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH13_DMA64_GP0;
    gp[1] = OSVGPU_CE_PUSH13_DMA64_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push19_dma(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH19_DMA_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH19_DMA_OUT_LO;
    push[7] = OSVGPU_CE_PUSH19_DMA_PITCH;
    push[8] = OSVGPU_CE_PUSH19_DMA_PITCH;
    push[9] = OSVGPU_CE_PUSH19_DMA_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH19_DMA_SEMA_B;
    push[16] = OSVGPU_CE_PUSH19_DMA_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH19_DMA_GP0;
    gp[1] = OSVGPU_CE_PUSH19_DMA_GP1;
    return OSVGPU_OK;
}
int osvgpu_encode_ce_push18_dma(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH18_DMA_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH18_DMA_OUT_LO;
    push[7] = OSVGPU_CE_PUSH18_DMA_PITCH;
    push[8] = OSVGPU_CE_PUSH18_DMA_PITCH;
    push[9] = OSVGPU_CE_PUSH18_DMA_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH18_DMA_SEMA_B;
    push[16] = OSVGPU_CE_PUSH18_DMA_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH18_DMA_GP0;
    gp[1] = OSVGPU_CE_PUSH18_DMA_GP1;
    return OSVGPU_OK;
}
int osvgpu_encode_ce_push17_dma(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH17_DMA_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH17_DMA_OUT_LO;
    push[7] = OSVGPU_CE_PUSH17_DMA_PITCH;
    push[8] = OSVGPU_CE_PUSH17_DMA_PITCH;
    push[9] = OSVGPU_CE_PUSH17_DMA_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH17_DMA_SEMA_B;
    push[16] = OSVGPU_CE_PUSH17_DMA_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH17_DMA_GP0;
    gp[1] = OSVGPU_CE_PUSH17_DMA_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push16_dma(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH16_DMA_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH16_DMA_OUT_LO;
    push[7] = OSVGPU_CE_PUSH16_DMA_PITCH;
    push[8] = OSVGPU_CE_PUSH16_DMA_PITCH;
    push[9] = OSVGPU_CE_PUSH16_DMA_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH16_DMA_SEMA_B;
    push[16] = OSVGPU_CE_PUSH16_DMA_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH16_DMA_GP0;
    gp[1] = OSVGPU_CE_PUSH16_DMA_GP1;
    return OSVGPU_OK;
}
int osvgpu_encode_ce_push15_dma(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH15_DMA_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH15_DMA_OUT_LO;
    push[7] = OSVGPU_CE_PUSH15_DMA_PITCH;
    push[8] = OSVGPU_CE_PUSH15_DMA_PITCH;
    push[9] = OSVGPU_CE_PUSH15_DMA_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH15_DMA_SEMA_B;
    push[16] = OSVGPU_CE_PUSH15_DMA_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH15_DMA_GP0;
    gp[1] = OSVGPU_CE_PUSH15_DMA_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push14_dma(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH14_DMA_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH14_DMA_OUT_LO;
    push[7] = OSVGPU_CE_PUSH14_DMA_PITCH;
    push[8] = OSVGPU_CE_PUSH14_DMA_PITCH;
    push[9] = OSVGPU_CE_PUSH14_DMA_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH14_DMA_SEMA_B;
    push[16] = OSVGPU_CE_PUSH14_DMA_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH14_DMA_GP0;
    gp[1] = OSVGPU_CE_PUSH14_DMA_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push13_dma(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH13_DMA_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH13_DMA_OUT_LO;
    push[7] = OSVGPU_CE_PUSH13_DMA_PITCH;
    push[8] = OSVGPU_CE_PUSH13_DMA_PITCH;
    push[9] = OSVGPU_CE_PUSH13_DMA_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH13_DMA_SEMA_B;
    push[16] = OSVGPU_CE_PUSH13_DMA_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH13_DMA_GP0;
    gp[1] = OSVGPU_CE_PUSH13_DMA_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push12_dma(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH12_DMA_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH12_DMA_OUT_LO;
    push[7] = OSVGPU_CE_PUSH12_DMA_PITCH;
    push[8] = OSVGPU_CE_PUSH12_DMA_PITCH;
    push[9] = OSVGPU_CE_PUSH12_DMA_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH12_DMA_SEMA_B;
    push[16] = OSVGPU_CE_PUSH12_DMA_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH12_DMA_GP0;
    gp[1] = OSVGPU_CE_PUSH12_DMA_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push12_dma64(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH12_DMA64_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH12_DMA64_OUT_LO;
    push[7] = OSVGPU_CE_PUSH12_DMA64_PITCH;
    push[8] = OSVGPU_CE_PUSH12_DMA64_PITCH;
    push[9] = OSVGPU_CE_PUSH12_DMA64_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH12_DMA64_SEMA_B;
    push[16] = OSVGPU_CE_PUSH12_DMA64_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH12_DMA64_GP0;
    gp[1] = OSVGPU_CE_PUSH12_DMA64_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push12_dma256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH12_DMA256_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH12_DMA256_OUT_LO;
    push[7] = OSVGPU_CE_PUSH12_DMA256_PITCH;
    push[8] = OSVGPU_CE_PUSH12_DMA256_PITCH;
    push[9] = OSVGPU_CE_PUSH12_DMA256_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH12_DMA256_SEMA_B;
    push[16] = OSVGPU_CE_PUSH12_DMA256_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH12_DMA256_GP0;
    gp[1] = OSVGPU_CE_PUSH12_DMA256_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push12_dma1024(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH12_DMA1024_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH12_DMA1024_OUT_LO;
    push[7] = OSVGPU_CE_PUSH12_DMA1024_PITCH;
    push[8] = OSVGPU_CE_PUSH12_DMA1024_PITCH;
    push[9] = OSVGPU_CE_PUSH12_DMA1024_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH12_DMA1024_SEMA_B;
    push[16] = OSVGPU_CE_PUSH12_DMA1024_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH12_DMA1024_GP0;
    gp[1] = OSVGPU_CE_PUSH12_DMA1024_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push12_src512(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH12_SRC512_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH12_SRC512_OUT_LO;
    push[7] = OSVGPU_CE_PUSH12_SRC512_PITCH;
    push[8] = OSVGPU_CE_PUSH12_SRC512_PITCH;
    push[9] = OSVGPU_CE_PUSH12_SRC512_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH12_SRC512_SEMA_B;
    push[16] = OSVGPU_CE_PUSH12_SRC512_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH12_SRC512_GP0;
    gp[1] = OSVGPU_CE_PUSH12_SRC512_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push12_src256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH12_SRC256_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH12_SRC256_OUT_LO;
    push[7] = OSVGPU_CE_PUSH12_SRC256_PITCH;
    push[8] = OSVGPU_CE_PUSH12_SRC256_PITCH;
    push[9] = OSVGPU_CE_PUSH12_SRC256_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH12_SRC256_SEMA_B;
    push[16] = OSVGPU_CE_PUSH12_SRC256_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH12_SRC256_GP0;
    gp[1] = OSVGPU_CE_PUSH12_SRC256_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push12_tail(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH12_TAIL_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH12_TAIL_OUT_LO;
    push[7] = OSVGPU_CE_PUSH12_TAIL_PITCH;
    push[8] = OSVGPU_CE_PUSH12_TAIL_PITCH;
    push[9] = OSVGPU_CE_PUSH12_TAIL_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH12_TAIL_SEMA_B;
    push[16] = OSVGPU_CE_PUSH12_TAIL_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH12_TAIL_GP0;
    gp[1] = OSVGPU_CE_PUSH12_TAIL_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push11_dma(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH11_DMA_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH11_DMA_OUT_LO;
    push[7] = OSVGPU_CE_PUSH11_DMA_PITCH;
    push[8] = OSVGPU_CE_PUSH11_DMA_PITCH;
    push[9] = OSVGPU_CE_PUSH11_DMA_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH11_DMA_SEMA_B;
    push[16] = OSVGPU_CE_PUSH11_DMA_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH11_DMA_GP0;
    gp[1] = OSVGPU_CE_PUSH11_DMA_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push11_dma64(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH11_DMA64_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH11_DMA64_OUT_LO;
    push[7] = OSVGPU_CE_PUSH11_DMA64_PITCH;
    push[8] = OSVGPU_CE_PUSH11_DMA64_PITCH;
    push[9] = OSVGPU_CE_PUSH11_DMA64_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH11_DMA64_SEMA_B;
    push[16] = OSVGPU_CE_PUSH11_DMA64_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH11_DMA64_GP0;
    gp[1] = OSVGPU_CE_PUSH11_DMA64_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push11_dma256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH11_DMA256_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH11_DMA256_OUT_LO;
    push[7] = OSVGPU_CE_PUSH11_DMA256_PITCH;
    push[8] = OSVGPU_CE_PUSH11_DMA256_PITCH;
    push[9] = OSVGPU_CE_PUSH11_DMA256_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH11_DMA256_SEMA_B;
    push[16] = OSVGPU_CE_PUSH11_DMA256_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH11_DMA256_GP0;
    gp[1] = OSVGPU_CE_PUSH11_DMA256_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push11_dma1024(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH11_DMA1024_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH11_DMA1024_OUT_LO;
    push[7] = OSVGPU_CE_PUSH11_DMA1024_PITCH;
    push[8] = OSVGPU_CE_PUSH11_DMA1024_PITCH;
    push[9] = OSVGPU_CE_PUSH11_DMA1024_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH11_DMA1024_SEMA_B;
    push[16] = OSVGPU_CE_PUSH11_DMA1024_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH11_DMA1024_GP0;
    gp[1] = OSVGPU_CE_PUSH11_DMA1024_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push11_src512(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH11_SRC512_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH11_SRC512_OUT_LO;
    push[7] = OSVGPU_CE_PUSH11_SRC512_PITCH;
    push[8] = OSVGPU_CE_PUSH11_SRC512_PITCH;
    push[9] = OSVGPU_CE_PUSH11_SRC512_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH11_SRC512_SEMA_B;
    push[16] = OSVGPU_CE_PUSH11_SRC512_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH11_SRC512_GP0;
    gp[1] = OSVGPU_CE_PUSH11_SRC512_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push11_src256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH11_SRC256_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH11_SRC256_OUT_LO;
    push[7] = OSVGPU_CE_PUSH11_SRC256_PITCH;
    push[8] = OSVGPU_CE_PUSH11_SRC256_PITCH;
    push[9] = OSVGPU_CE_PUSH11_SRC256_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH11_SRC256_SEMA_B;
    push[16] = OSVGPU_CE_PUSH11_SRC256_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH11_SRC256_GP0;
    gp[1] = OSVGPU_CE_PUSH11_SRC256_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push11_tail(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH11_TAIL_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH11_TAIL_OUT_LO;
    push[7] = OSVGPU_CE_PUSH11_TAIL_PITCH;
    push[8] = OSVGPU_CE_PUSH11_TAIL_PITCH;
    push[9] = OSVGPU_CE_PUSH11_TAIL_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH11_TAIL_SEMA_B;
    push[16] = OSVGPU_CE_PUSH11_TAIL_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH11_TAIL_GP0;
    gp[1] = OSVGPU_CE_PUSH11_TAIL_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push10_dma(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH10_DMA_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH10_DMA_OUT_LO;
    push[7] = OSVGPU_CE_PUSH10_DMA_PITCH;
    push[8] = OSVGPU_CE_PUSH10_DMA_PITCH;
    push[9] = OSVGPU_CE_PUSH10_DMA_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH10_DMA_SEMA_B;
    push[16] = OSVGPU_CE_PUSH10_DMA_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH10_DMA_GP0;
    gp[1] = OSVGPU_CE_PUSH10_DMA_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push10_dma64(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH10_DMA64_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH10_DMA64_OUT_LO;
    push[7] = OSVGPU_CE_PUSH10_DMA64_PITCH;
    push[8] = OSVGPU_CE_PUSH10_DMA64_PITCH;
    push[9] = OSVGPU_CE_PUSH10_DMA64_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH10_DMA64_SEMA_B;
    push[16] = OSVGPU_CE_PUSH10_DMA64_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH10_DMA64_GP0;
    gp[1] = OSVGPU_CE_PUSH10_DMA64_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push10_dma256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH10_DMA256_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH10_DMA256_OUT_LO;
    push[7] = OSVGPU_CE_PUSH10_DMA256_PITCH;
    push[8] = OSVGPU_CE_PUSH10_DMA256_PITCH;
    push[9] = OSVGPU_CE_PUSH10_DMA256_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH10_DMA256_SEMA_B;
    push[16] = OSVGPU_CE_PUSH10_DMA256_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH10_DMA256_GP0;
    gp[1] = OSVGPU_CE_PUSH10_DMA256_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push10_dma1024(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH10_DMA1024_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH10_DMA1024_OUT_LO;
    push[7] = OSVGPU_CE_PUSH10_DMA1024_PITCH;
    push[8] = OSVGPU_CE_PUSH10_DMA1024_PITCH;
    push[9] = OSVGPU_CE_PUSH10_DMA1024_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH10_DMA1024_SEMA_B;
    push[16] = OSVGPU_CE_PUSH10_DMA1024_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH10_DMA1024_GP0;
    gp[1] = OSVGPU_CE_PUSH10_DMA1024_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push10_src512(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH10_SRC512_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH10_SRC512_OUT_LO;
    push[7] = OSVGPU_CE_PUSH10_SRC512_PITCH;
    push[8] = OSVGPU_CE_PUSH10_SRC512_PITCH;
    push[9] = OSVGPU_CE_PUSH10_SRC512_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH10_SRC512_SEMA_B;
    push[16] = OSVGPU_CE_PUSH10_SRC512_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH10_SRC512_GP0;
    gp[1] = OSVGPU_CE_PUSH10_SRC512_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push10_src256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH10_SRC256_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH10_SRC256_OUT_LO;
    push[7] = OSVGPU_CE_PUSH10_SRC256_PITCH;
    push[8] = OSVGPU_CE_PUSH10_SRC256_PITCH;
    push[9] = OSVGPU_CE_PUSH10_SRC256_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH10_SRC256_SEMA_B;
    push[16] = OSVGPU_CE_PUSH10_SRC256_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH10_SRC256_GP0;
    gp[1] = OSVGPU_CE_PUSH10_SRC256_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push10_tail(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH10_TAIL_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH10_TAIL_OUT_LO;
    push[7] = OSVGPU_CE_PUSH10_TAIL_PITCH;
    push[8] = OSVGPU_CE_PUSH10_TAIL_PITCH;
    push[9] = OSVGPU_CE_PUSH10_TAIL_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH10_TAIL_SEMA_B;
    push[16] = OSVGPU_CE_PUSH10_TAIL_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH10_TAIL_GP0;
    gp[1] = OSVGPU_CE_PUSH10_TAIL_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push9_dma(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH9_DMA_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH9_DMA_OUT_LO;
    push[7] = OSVGPU_CE_PUSH9_DMA_PITCH;
    push[8] = OSVGPU_CE_PUSH9_DMA_PITCH;
    push[9] = OSVGPU_CE_PUSH9_DMA_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH9_DMA_SEMA_B;
    push[16] = OSVGPU_CE_PUSH9_DMA_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH9_DMA_GP0;
    gp[1] = OSVGPU_CE_PUSH9_DMA_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push9_dma64(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH9_DMA64_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH9_DMA64_OUT_LO;
    push[7] = OSVGPU_CE_PUSH9_DMA64_PITCH;
    push[8] = OSVGPU_CE_PUSH9_DMA64_PITCH;
    push[9] = OSVGPU_CE_PUSH9_DMA64_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH9_DMA64_SEMA_B;
    push[16] = OSVGPU_CE_PUSH9_DMA64_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH9_DMA64_GP0;
    gp[1] = OSVGPU_CE_PUSH9_DMA64_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push9_dma256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH9_DMA256_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH9_DMA256_OUT_LO;
    push[7] = OSVGPU_CE_PUSH9_DMA256_PITCH;
    push[8] = OSVGPU_CE_PUSH9_DMA256_PITCH;
    push[9] = OSVGPU_CE_PUSH9_DMA256_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH9_DMA256_SEMA_B;
    push[16] = OSVGPU_CE_PUSH9_DMA256_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH9_DMA256_GP0;
    gp[1] = OSVGPU_CE_PUSH9_DMA256_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push9_dma1024(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH9_DMA1024_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH9_DMA1024_OUT_LO;
    push[7] = OSVGPU_CE_PUSH9_DMA1024_PITCH;
    push[8] = OSVGPU_CE_PUSH9_DMA1024_PITCH;
    push[9] = OSVGPU_CE_PUSH9_DMA1024_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH9_DMA1024_SEMA_B;
    push[16] = OSVGPU_CE_PUSH9_DMA1024_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH9_DMA1024_GP0;
    gp[1] = OSVGPU_CE_PUSH9_DMA1024_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push9_src512(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH9_SRC512_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH9_SRC512_OUT_LO;
    push[7] = OSVGPU_CE_PUSH9_SRC512_PITCH;
    push[8] = OSVGPU_CE_PUSH9_SRC512_PITCH;
    push[9] = OSVGPU_CE_PUSH9_SRC512_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH9_SRC512_SEMA_B;
    push[16] = OSVGPU_CE_PUSH9_SRC512_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH9_SRC512_GP0;
    gp[1] = OSVGPU_CE_PUSH9_SRC512_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push9_src256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH9_SRC256_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH9_SRC256_OUT_LO;
    push[7] = OSVGPU_CE_PUSH9_SRC256_PITCH;
    push[8] = OSVGPU_CE_PUSH9_SRC256_PITCH;
    push[9] = OSVGPU_CE_PUSH9_SRC256_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH9_SRC256_SEMA_B;
    push[16] = OSVGPU_CE_PUSH9_SRC256_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH9_SRC256_GP0;
    gp[1] = OSVGPU_CE_PUSH9_SRC256_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push9_tail(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH9_TAIL_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH9_TAIL_OUT_LO;
    push[7] = OSVGPU_CE_PUSH9_TAIL_PITCH;
    push[8] = OSVGPU_CE_PUSH9_TAIL_PITCH;
    push[9] = OSVGPU_CE_PUSH9_TAIL_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH9_TAIL_SEMA_B;
    push[16] = OSVGPU_CE_PUSH9_TAIL_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH9_TAIL_GP0;
    gp[1] = OSVGPU_CE_PUSH9_TAIL_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push8_dma(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH8_DMA_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH8_DMA_OUT_LO;
    push[7] = OSVGPU_CE_PUSH8_DMA_PITCH;
    push[8] = OSVGPU_CE_PUSH8_DMA_PITCH;
    push[9] = OSVGPU_CE_PUSH8_DMA_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH8_DMA_SEMA_B;
    push[16] = OSVGPU_CE_PUSH8_DMA_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH8_DMA_GP0;
    gp[1] = OSVGPU_CE_PUSH8_DMA_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push8_dma64(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH8_DMA64_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH8_DMA64_OUT_LO;
    push[7] = OSVGPU_CE_PUSH8_DMA64_PITCH;
    push[8] = OSVGPU_CE_PUSH8_DMA64_PITCH;
    push[9] = OSVGPU_CE_PUSH8_DMA64_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH8_DMA64_SEMA_B;
    push[16] = OSVGPU_CE_PUSH8_DMA64_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH8_DMA64_GP0;
    gp[1] = OSVGPU_CE_PUSH8_DMA64_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push8_dma256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH8_DMA256_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH8_DMA256_OUT_LO;
    push[7] = OSVGPU_CE_PUSH8_DMA256_PITCH;
    push[8] = OSVGPU_CE_PUSH8_DMA256_PITCH;
    push[9] = OSVGPU_CE_PUSH8_DMA256_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH8_DMA256_SEMA_B;
    push[16] = OSVGPU_CE_PUSH8_DMA256_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH8_DMA256_GP0;
    gp[1] = OSVGPU_CE_PUSH8_DMA256_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push8_dma1024(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH8_DMA1024_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH8_DMA1024_OUT_LO;
    push[7] = OSVGPU_CE_PUSH8_DMA1024_PITCH;
    push[8] = OSVGPU_CE_PUSH8_DMA1024_PITCH;
    push[9] = OSVGPU_CE_PUSH8_DMA1024_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH8_DMA1024_SEMA_B;
    push[16] = OSVGPU_CE_PUSH8_DMA1024_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH8_DMA1024_GP0;
    gp[1] = OSVGPU_CE_PUSH8_DMA1024_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push8_src512(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH8_SRC512_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH8_SRC512_OUT_LO;
    push[7] = OSVGPU_CE_PUSH8_SRC512_PITCH;
    push[8] = OSVGPU_CE_PUSH8_SRC512_PITCH;
    push[9] = OSVGPU_CE_PUSH8_SRC512_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH8_SRC512_SEMA_B;
    push[16] = OSVGPU_CE_PUSH8_SRC512_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH8_SRC512_GP0;
    gp[1] = OSVGPU_CE_PUSH8_SRC512_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push8_src256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH8_SRC256_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH8_SRC256_OUT_LO;
    push[7] = OSVGPU_CE_PUSH8_SRC256_PITCH;
    push[8] = OSVGPU_CE_PUSH8_SRC256_PITCH;
    push[9] = OSVGPU_CE_PUSH8_SRC256_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH8_SRC256_SEMA_B;
    push[16] = OSVGPU_CE_PUSH8_SRC256_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH8_SRC256_GP0;
    gp[1] = OSVGPU_CE_PUSH8_SRC256_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push8_tail(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH8_TAIL_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH8_TAIL_OUT_LO;
    push[7] = OSVGPU_CE_PUSH8_TAIL_PITCH;
    push[8] = OSVGPU_CE_PUSH8_TAIL_PITCH;
    push[9] = OSVGPU_CE_PUSH8_TAIL_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH8_TAIL_SEMA_B;
    push[16] = OSVGPU_CE_PUSH8_TAIL_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH8_TAIL_GP0;
    gp[1] = OSVGPU_CE_PUSH8_TAIL_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push7_dma(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH7_DMA_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH7_DMA_OUT_LO;
    push[7] = OSVGPU_CE_PUSH7_DMA_PITCH;
    push[8] = OSVGPU_CE_PUSH7_DMA_PITCH;
    push[9] = OSVGPU_CE_PUSH7_DMA_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH7_DMA_SEMA_B;
    push[16] = OSVGPU_CE_PUSH7_DMA_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH7_DMA_GP0;
    gp[1] = OSVGPU_CE_PUSH7_DMA_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push7_dma64(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH7_DMA64_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH7_DMA64_OUT_LO;
    push[7] = OSVGPU_CE_PUSH7_DMA64_PITCH;
    push[8] = OSVGPU_CE_PUSH7_DMA64_PITCH;
    push[9] = OSVGPU_CE_PUSH7_DMA64_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH7_DMA64_SEMA_B;
    push[16] = OSVGPU_CE_PUSH7_DMA64_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH7_DMA64_GP0;
    gp[1] = OSVGPU_CE_PUSH7_DMA64_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push7_dma256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH7_DMA256_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH7_DMA256_OUT_LO;
    push[7] = OSVGPU_CE_PUSH7_DMA256_PITCH;
    push[8] = OSVGPU_CE_PUSH7_DMA256_PITCH;
    push[9] = OSVGPU_CE_PUSH7_DMA256_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH7_DMA256_SEMA_B;
    push[16] = OSVGPU_CE_PUSH7_DMA256_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH7_DMA256_GP0;
    gp[1] = OSVGPU_CE_PUSH7_DMA256_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push7_dma1024(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH7_DMA1024_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH7_DMA1024_OUT_LO;
    push[7] = OSVGPU_CE_PUSH7_DMA1024_PITCH;
    push[8] = OSVGPU_CE_PUSH7_DMA1024_PITCH;
    push[9] = OSVGPU_CE_PUSH7_DMA1024_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH7_DMA1024_SEMA_B;
    push[16] = OSVGPU_CE_PUSH7_DMA1024_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH7_DMA1024_GP0;
    gp[1] = OSVGPU_CE_PUSH7_DMA1024_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push7_src512(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH7_SRC512_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH7_SRC512_OUT_LO;
    push[7] = OSVGPU_CE_PUSH7_SRC512_PITCH;
    push[8] = OSVGPU_CE_PUSH7_SRC512_PITCH;
    push[9] = OSVGPU_CE_PUSH7_SRC512_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH7_SRC512_SEMA_B;
    push[16] = OSVGPU_CE_PUSH7_SRC512_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH7_SRC512_GP0;
    gp[1] = OSVGPU_CE_PUSH7_SRC512_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push7_src256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH7_SRC256_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH7_SRC256_OUT_LO;
    push[7] = OSVGPU_CE_PUSH7_SRC256_PITCH;
    push[8] = OSVGPU_CE_PUSH7_SRC256_PITCH;
    push[9] = OSVGPU_CE_PUSH7_SRC256_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH7_SRC256_SEMA_B;
    push[16] = OSVGPU_CE_PUSH7_SRC256_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH7_SRC256_GP0;
    gp[1] = OSVGPU_CE_PUSH7_SRC256_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push7_tail(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH7_TAIL_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH7_TAIL_OUT_LO;
    push[7] = OSVGPU_CE_PUSH7_TAIL_PITCH;
    push[8] = OSVGPU_CE_PUSH7_TAIL_PITCH;
    push[9] = OSVGPU_CE_PUSH7_TAIL_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH7_TAIL_SEMA_B;
    push[16] = OSVGPU_CE_PUSH7_TAIL_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH7_TAIL_GP0;
    gp[1] = OSVGPU_CE_PUSH7_TAIL_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push6_dma(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH6_DMA_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH6_DMA_OUT_LO;
    push[7] = OSVGPU_CE_PUSH6_DMA_PITCH;
    push[8] = OSVGPU_CE_PUSH6_DMA_PITCH;
    push[9] = OSVGPU_CE_PUSH6_DMA_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH6_DMA_SEMA_B;
    push[16] = OSVGPU_CE_PUSH6_DMA_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH6_DMA_GP0;
    gp[1] = OSVGPU_CE_PUSH6_DMA_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push6_dma64(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH6_DMA64_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH6_DMA64_OUT_LO;
    push[7] = OSVGPU_CE_PUSH6_DMA64_PITCH;
    push[8] = OSVGPU_CE_PUSH6_DMA64_PITCH;
    push[9] = OSVGPU_CE_PUSH6_DMA64_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH6_DMA64_SEMA_B;
    push[16] = OSVGPU_CE_PUSH6_DMA64_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH6_DMA64_GP0;
    gp[1] = OSVGPU_CE_PUSH6_DMA64_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push6_dma256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH6_DMA256_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH6_DMA256_OUT_LO;
    push[7] = OSVGPU_CE_PUSH6_DMA256_PITCH;
    push[8] = OSVGPU_CE_PUSH6_DMA256_PITCH;
    push[9] = OSVGPU_CE_PUSH6_DMA256_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH6_DMA256_SEMA_B;
    push[16] = OSVGPU_CE_PUSH6_DMA256_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH6_DMA256_GP0;
    gp[1] = OSVGPU_CE_PUSH6_DMA256_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push6_dma1024(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH6_DMA1024_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH6_DMA1024_OUT_LO;
    push[7] = OSVGPU_CE_PUSH6_DMA1024_PITCH;
    push[8] = OSVGPU_CE_PUSH6_DMA1024_PITCH;
    push[9] = OSVGPU_CE_PUSH6_DMA1024_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH6_DMA1024_SEMA_B;
    push[16] = OSVGPU_CE_PUSH6_DMA1024_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH6_DMA1024_GP0;
    gp[1] = OSVGPU_CE_PUSH6_DMA1024_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push6_src512(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH6_SRC512_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH6_SRC512_OUT_LO;
    push[7] = OSVGPU_CE_PUSH6_SRC512_PITCH;
    push[8] = OSVGPU_CE_PUSH6_SRC512_PITCH;
    push[9] = OSVGPU_CE_PUSH6_SRC512_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH6_SRC512_SEMA_B;
    push[16] = OSVGPU_CE_PUSH6_SRC512_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH6_SRC512_GP0;
    gp[1] = OSVGPU_CE_PUSH6_SRC512_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push6_src256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH6_SRC256_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH6_SRC256_OUT_LO;
    push[7] = OSVGPU_CE_PUSH6_SRC256_PITCH;
    push[8] = OSVGPU_CE_PUSH6_SRC256_PITCH;
    push[9] = OSVGPU_CE_PUSH6_SRC256_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH6_SRC256_SEMA_B;
    push[16] = OSVGPU_CE_PUSH6_SRC256_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH6_SRC256_GP0;
    gp[1] = OSVGPU_CE_PUSH6_SRC256_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push6_tail(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH6_TAIL_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH6_TAIL_OUT_LO;
    push[7] = OSVGPU_CE_PUSH6_TAIL_PITCH;
    push[8] = OSVGPU_CE_PUSH6_TAIL_PITCH;
    push[9] = OSVGPU_CE_PUSH6_TAIL_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH6_TAIL_SEMA_B;
    push[16] = OSVGPU_CE_PUSH6_TAIL_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH6_TAIL_GP0;
    gp[1] = OSVGPU_CE_PUSH6_TAIL_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push5_dma(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH5_DMA_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH5_DMA_OUT_LO;
    push[7] = OSVGPU_CE_PUSH5_DMA_PITCH;
    push[8] = OSVGPU_CE_PUSH5_DMA_PITCH;
    push[9] = OSVGPU_CE_PUSH5_DMA_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH5_DMA_SEMA_B;
    push[16] = OSVGPU_CE_PUSH5_DMA_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH5_DMA_GP0;
    gp[1] = OSVGPU_CE_PUSH5_DMA_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push5_dma64(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH5_DMA64_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH5_DMA64_OUT_LO;
    push[7] = OSVGPU_CE_PUSH5_DMA64_PITCH;
    push[8] = OSVGPU_CE_PUSH5_DMA64_PITCH;
    push[9] = OSVGPU_CE_PUSH5_DMA64_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH5_DMA64_SEMA_B;
    push[16] = OSVGPU_CE_PUSH5_DMA64_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH5_DMA64_GP0;
    gp[1] = OSVGPU_CE_PUSH5_DMA64_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push5_dma256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH5_DMA256_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH5_DMA256_OUT_LO;
    push[7] = OSVGPU_CE_PUSH5_DMA256_PITCH;
    push[8] = OSVGPU_CE_PUSH5_DMA256_PITCH;
    push[9] = OSVGPU_CE_PUSH5_DMA256_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH5_DMA256_SEMA_B;
    push[16] = OSVGPU_CE_PUSH5_DMA256_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH5_DMA256_GP0;
    gp[1] = OSVGPU_CE_PUSH5_DMA256_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push5_dma1024(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH5_DMA1024_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH5_DMA1024_OUT_LO;
    push[7] = OSVGPU_CE_PUSH5_DMA1024_PITCH;
    push[8] = OSVGPU_CE_PUSH5_DMA1024_PITCH;
    push[9] = OSVGPU_CE_PUSH5_DMA1024_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH5_DMA1024_SEMA_B;
    push[16] = OSVGPU_CE_PUSH5_DMA1024_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH5_DMA1024_GP0;
    gp[1] = OSVGPU_CE_PUSH5_DMA1024_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push5_src512(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH5_SRC512_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH5_SRC512_OUT_LO;
    push[7] = OSVGPU_CE_PUSH5_SRC512_PITCH;
    push[8] = OSVGPU_CE_PUSH5_SRC512_PITCH;
    push[9] = OSVGPU_CE_PUSH5_SRC512_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH5_SRC512_SEMA_B;
    push[16] = OSVGPU_CE_PUSH5_SRC512_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH5_SRC512_GP0;
    gp[1] = OSVGPU_CE_PUSH5_SRC512_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push5_src256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH5_SRC256_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH5_SRC256_OUT_LO;
    push[7] = OSVGPU_CE_PUSH5_SRC256_PITCH;
    push[8] = OSVGPU_CE_PUSH5_SRC256_PITCH;
    push[9] = OSVGPU_CE_PUSH5_SRC256_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH5_SRC256_SEMA_B;
    push[16] = OSVGPU_CE_PUSH5_SRC256_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH5_SRC256_GP0;
    gp[1] = OSVGPU_CE_PUSH5_SRC256_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push5_tail(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH5_TAIL_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH5_TAIL_OUT_LO;
    push[7] = OSVGPU_CE_PUSH5_TAIL_PITCH;
    push[8] = OSVGPU_CE_PUSH5_TAIL_PITCH;
    push[9] = OSVGPU_CE_PUSH5_TAIL_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH5_TAIL_SEMA_B;
    push[16] = OSVGPU_CE_PUSH5_TAIL_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH5_TAIL_GP0;
    gp[1] = OSVGPU_CE_PUSH5_TAIL_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push4_dma(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH4_DMA_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH4_DMA_OUT_LO;
    push[7] = OSVGPU_CE_PUSH4_DMA_PITCH;
    push[8] = OSVGPU_CE_PUSH4_DMA_PITCH;
    push[9] = OSVGPU_CE_PUSH4_DMA_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH4_DMA_SEMA_B;
    push[16] = OSVGPU_CE_PUSH4_DMA_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH4_DMA_GP0;
    gp[1] = OSVGPU_CE_PUSH4_DMA_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push4_dma64(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH4_DMA64_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH4_DMA64_OUT_LO;
    push[7] = OSVGPU_CE_PUSH4_DMA64_PITCH;
    push[8] = OSVGPU_CE_PUSH4_DMA64_PITCH;
    push[9] = OSVGPU_CE_PUSH4_DMA64_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH4_DMA64_SEMA_B;
    push[16] = OSVGPU_CE_PUSH4_DMA64_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH4_DMA64_GP0;
    gp[1] = OSVGPU_CE_PUSH4_DMA64_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push4_dma256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH4_DMA256_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH4_DMA256_OUT_LO;
    push[7] = OSVGPU_CE_PUSH4_DMA256_PITCH;
    push[8] = OSVGPU_CE_PUSH4_DMA256_PITCH;
    push[9] = OSVGPU_CE_PUSH4_DMA256_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH4_DMA256_SEMA_B;
    push[16] = OSVGPU_CE_PUSH4_DMA256_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH4_DMA256_GP0;
    gp[1] = OSVGPU_CE_PUSH4_DMA256_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push4_dma1024(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH4_DMA1024_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH4_DMA1024_OUT_LO;
    push[7] = OSVGPU_CE_PUSH4_DMA1024_PITCH;
    push[8] = OSVGPU_CE_PUSH4_DMA1024_PITCH;
    push[9] = OSVGPU_CE_PUSH4_DMA1024_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH4_DMA1024_SEMA_B;
    push[16] = OSVGPU_CE_PUSH4_DMA1024_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH4_DMA1024_GP0;
    gp[1] = OSVGPU_CE_PUSH4_DMA1024_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push4_src512(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH4_SRC512_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH4_SRC512_OUT_LO;
    push[7] = OSVGPU_CE_PUSH4_SRC512_PITCH;
    push[8] = OSVGPU_CE_PUSH4_SRC512_PITCH;
    push[9] = OSVGPU_CE_PUSH4_SRC512_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH4_SRC512_SEMA_B;
    push[16] = OSVGPU_CE_PUSH4_SRC512_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH4_SRC512_GP0;
    gp[1] = OSVGPU_CE_PUSH4_SRC512_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push4_src256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH4_SRC256_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH4_SRC256_OUT_LO;
    push[7] = OSVGPU_CE_PUSH4_SRC256_PITCH;
    push[8] = OSVGPU_CE_PUSH4_SRC256_PITCH;
    push[9] = OSVGPU_CE_PUSH4_SRC256_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH4_SRC256_SEMA_B;
    push[16] = OSVGPU_CE_PUSH4_SRC256_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH4_SRC256_GP0;
    gp[1] = OSVGPU_CE_PUSH4_SRC256_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push4_tail(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH4_TAIL_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH4_TAIL_OUT_LO;
    push[7] = OSVGPU_CE_PUSH4_TAIL_PITCH;
    push[8] = OSVGPU_CE_PUSH4_TAIL_PITCH;
    push[9] = OSVGPU_CE_PUSH4_TAIL_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH4_TAIL_SEMA_B;
    push[16] = OSVGPU_CE_PUSH4_TAIL_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH4_TAIL_GP0;
    gp[1] = OSVGPU_CE_PUSH4_TAIL_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push3_dma(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH3_DMA_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH3_DMA_OUT_LO;
    push[7] = OSVGPU_CE_PUSH3_DMA_PITCH;
    push[8] = OSVGPU_CE_PUSH3_DMA_PITCH;
    push[9] = OSVGPU_CE_PUSH3_DMA_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH3_DMA_SEMA_B;
    push[16] = OSVGPU_CE_PUSH3_DMA_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH3_DMA_GP0;
    gp[1] = OSVGPU_CE_PUSH3_DMA_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push3_dma64(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH3_DMA64_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH3_DMA64_OUT_LO;
    push[7] = OSVGPU_CE_PUSH3_DMA64_PITCH;
    push[8] = OSVGPU_CE_PUSH3_DMA64_PITCH;
    push[9] = OSVGPU_CE_PUSH3_DMA64_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH3_DMA64_SEMA_B;
    push[16] = OSVGPU_CE_PUSH3_DMA64_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH3_DMA64_GP0;
    gp[1] = OSVGPU_CE_PUSH3_DMA64_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push3_dma256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH3_DMA256_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH3_DMA256_OUT_LO;
    push[7] = OSVGPU_CE_PUSH3_DMA256_PITCH;
    push[8] = OSVGPU_CE_PUSH3_DMA256_PITCH;
    push[9] = OSVGPU_CE_PUSH3_DMA256_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH3_DMA256_SEMA_B;
    push[16] = OSVGPU_CE_PUSH3_DMA256_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH3_DMA256_GP0;
    gp[1] = OSVGPU_CE_PUSH3_DMA256_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push3_dma1024(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH3_DMA1024_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH3_DMA1024_OUT_LO;
    push[7] = OSVGPU_CE_PUSH3_DMA1024_PITCH;
    push[8] = OSVGPU_CE_PUSH3_DMA1024_PITCH;
    push[9] = OSVGPU_CE_PUSH3_DMA1024_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH3_DMA1024_SEMA_B;
    push[16] = OSVGPU_CE_PUSH3_DMA1024_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH3_DMA1024_GP0;
    gp[1] = OSVGPU_CE_PUSH3_DMA1024_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push3_src512(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH3_SRC512_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH3_SRC512_OUT_LO;
    push[7] = OSVGPU_CE_PUSH3_SRC512_PITCH;
    push[8] = OSVGPU_CE_PUSH3_SRC512_PITCH;
    push[9] = OSVGPU_CE_PUSH3_SRC512_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH3_SRC512_SEMA_B;
    push[16] = OSVGPU_CE_PUSH3_SRC512_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH3_SRC512_GP0;
    gp[1] = OSVGPU_CE_PUSH3_SRC512_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push3_src256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH3_SRC256_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH3_SRC256_OUT_LO;
    push[7] = OSVGPU_CE_PUSH3_SRC256_PITCH;
    push[8] = OSVGPU_CE_PUSH3_SRC256_PITCH;
    push[9] = OSVGPU_CE_PUSH3_SRC256_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH3_SRC256_SEMA_B;
    push[16] = OSVGPU_CE_PUSH3_SRC256_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH3_SRC256_GP0;
    gp[1] = OSVGPU_CE_PUSH3_SRC256_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push3_tail(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH3_TAIL_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH3_TAIL_OUT_LO;
    push[7] = OSVGPU_CE_PUSH3_TAIL_PITCH;
    push[8] = OSVGPU_CE_PUSH3_TAIL_PITCH;
    push[9] = OSVGPU_CE_PUSH3_TAIL_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH3_TAIL_SEMA_B;
    push[16] = OSVGPU_CE_PUSH3_TAIL_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH3_TAIL_GP0;
    gp[1] = OSVGPU_CE_PUSH3_TAIL_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push2_tail(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH2_TAIL_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH2_TAIL_OUT_LO;
    push[7] = OSVGPU_CE_PUSH2_TAIL_PITCH;
    push[8] = OSVGPU_CE_PUSH2_TAIL_PITCH;
    push[9] = OSVGPU_CE_PUSH2_TAIL_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH2_TAIL_SEMA_B;
    push[16] = OSVGPU_CE_PUSH2_TAIL_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH2_TAIL_GP0;
    gp[1] = OSVGPU_CE_PUSH2_TAIL_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push2_src256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH2_SRC256_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH2_SRC256_OUT_LO;
    push[7] = OSVGPU_CE_PUSH2_SRC256_PITCH;
    push[8] = OSVGPU_CE_PUSH2_SRC256_PITCH;
    push[9] = OSVGPU_CE_PUSH2_SRC256_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH2_SRC256_SEMA_B;
    push[16] = OSVGPU_CE_PUSH2_SRC256_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH2_SRC256_GP0;
    gp[1] = OSVGPU_CE_PUSH2_SRC256_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push2_src512(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH2_SRC512_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH2_SRC512_OUT_LO;
    push[7] = OSVGPU_CE_PUSH2_SRC512_PITCH;
    push[8] = OSVGPU_CE_PUSH2_SRC512_PITCH;
    push[9] = OSVGPU_CE_PUSH2_SRC512_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH2_SRC512_SEMA_B;
    push[16] = OSVGPU_CE_PUSH2_SRC512_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH2_SRC512_GP0;
    gp[1] = OSVGPU_CE_PUSH2_SRC512_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push2_dma1024(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH2_DMA1024_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH2_DMA1024_OUT_LO;
    push[7] = OSVGPU_CE_PUSH2_DMA1024_PITCH;
    push[8] = OSVGPU_CE_PUSH2_DMA1024_PITCH;
    push[9] = OSVGPU_CE_PUSH2_DMA1024_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH2_DMA1024_SEMA_B;
    push[16] = OSVGPU_CE_PUSH2_DMA1024_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH2_DMA1024_GP0;
    gp[1] = OSVGPU_CE_PUSH2_DMA1024_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push2_dma256(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH2_DMA256_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH2_DMA256_OUT_LO;
    push[7] = OSVGPU_CE_PUSH2_DMA256_PITCH;
    push[8] = OSVGPU_CE_PUSH2_DMA256_PITCH;
    push[9] = OSVGPU_CE_PUSH2_DMA256_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH2_DMA256_SEMA_B;
    push[16] = OSVGPU_CE_PUSH2_DMA256_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH2_DMA256_GP0;
    gp[1] = OSVGPU_CE_PUSH2_DMA256_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push2_dma64(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH2_DMA64_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH2_DMA64_OUT_LO;
    push[7] = OSVGPU_CE_PUSH2_DMA64_PITCH;
    push[8] = OSVGPU_CE_PUSH2_DMA64_PITCH;
    push[9] = OSVGPU_CE_PUSH2_DMA64_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH2_DMA64_SEMA_B;
    push[16] = OSVGPU_CE_PUSH2_DMA64_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH2_DMA64_GP0;
    gp[1] = OSVGPU_CE_PUSH2_DMA64_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_push2_dma(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_PUSH2_DMA_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_PUSH2_DMA_OUT_LO;
    push[7] = OSVGPU_CE_PUSH2_DMA_PITCH;
    push[8] = OSVGPU_CE_PUSH2_DMA_PITCH;
    push[9] = OSVGPU_CE_PUSH2_DMA_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_PUSH2_DMA_SEMA_B;
    push[16] = OSVGPU_CE_PUSH2_DMA_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_PUSH2_DMA_GP0;
    gp[1] = OSVGPU_CE_PUSH2_DMA_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_dma(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_DMA_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_DMA_OUT_LO;
    push[7] = OSVGPU_CE_DMA_PITCH;
    push[8] = OSVGPU_CE_DMA_PITCH;
    push[9] = OSVGPU_CE_DMA_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_DMA_SEMA_B;
    push[16] = OSVGPU_CE_DMA_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_DMA_GP0;
    gp[1] = OSVGPU_CE_DMA_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_dma_copy(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2],
                              uint64_t source_va, uint64_t destination_va,
                              uint32_t bytes, uint32_t completion_value)
{
    const uint64_t va_limit = (1ull << 52) - 1ull;
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (bytes == 0 || bytes > OSVGPU_PAGE_BYTES || (bytes & 3u) != 0 ||
        source_va > va_limit || destination_va > va_limit ||
        (uint64_t)(bytes - 1u) > va_limit - source_va ||
        (uint64_t)(bytes - 1u) > va_limit - destination_va ||
        (source_va & 3u) != 0 || (destination_va & 3u) != 0)
        return OSVGPU_ERR_RANGE;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = (uint32_t)(source_va >> 32);
    push[4] = (uint32_t)source_va;
    push[5] = (uint32_t)(destination_va >> 32);
    push[6] = (uint32_t)destination_va;
    push[7] = bytes;
    push[8] = bytes;
    push[9] = bytes;
    push[10] = 1u;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = (uint32_t)(OSVGPU_CE_PUSH_GPU_OFFSET + OSVGPU_CE_DMA_SEMA_CPU);
    push[16] = completion_value;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_DMA_GP0;
    gp[1] = OSVGPU_CE_DMA_GP1;
    return OSVGPU_OK;
}

static int encode_ce_depth_transfer(const osvgpu_twod_buffer *buffer,
    uint32_t buffer_offset, uint32_t buffer_pitch, uint64_t image_va,
    uint32_t image_bytes, uint32_t image_width, uint32_t image_height,
    uint32_t x, uint32_t y, uint32_t width, uint32_t height,
    uint32_t *push, size_t capacity, size_t *written, uint32_t format, int readback)
{
    const uint64_t va_limit = UINT64_C(1) << 49;
    struct osvgpu_mip_level level;
    const uint32_t texel_bytes = osvgpu_depth_sample_bytes(format);
    if (written) *written = 0;
    if (!buffer || !push || !written) return OSVGPU_ERR_ARGUMENT;
    if (capacity < OSVGPU_CE_D16_UPLOAD_DWORDS ||
        osvgpu_depth_layout_make(format,
            image_width, image_height, &level) ||
        image_bytes < level.bytes || image_bytes > OSVGPU_RESOURCE_MAX_BYTES ||
        !image_va || (image_va & 511u) || image_va >= va_limit ||
        image_bytes > va_limit - image_va ||
        !width || !height || x > image_width || width > image_width - x ||
        y > image_height || height > image_height - y ||
        !buffer->gpu_va || (buffer->gpu_va & 3u) || buffer->gpu_va >= va_limit ||
        buffer->allocation_bytes > va_limit - buffer->gpu_va ||
        (buffer_offset & 3u) || (buffer_pitch & (texel_bytes - 1u)) || buffer_pitch < texel_bytes * width)
        return OSVGPU_ERR_RANGE;

    const uint64_t buffer_end = (uint64_t)buffer_offset +
        (uint64_t)(height - 1u) * buffer_pitch + texel_bytes * width;
    const uint64_t buffer_va = buffer->gpu_va + buffer_offset;
    if (buffer_end > buffer->allocation_bytes ||
        (buffer_va < image_va + image_bytes &&
         image_va < buffer->gpu_va + buffer_end))
        return OSVGPU_ERR_RANGE;

    const uint64_t src_va = readback ? image_va : buffer_va;
    const uint64_t dst_va = readback ? buffer_va : image_va;
    const uint32_t pitch_layout = readback ? (1u << 8) : (1u << 7);
    /* C7B5 copy methods. Identity remap uses one component per packed depth sample.
     * Width, origin and line length count complete samples. */
    const uint32_t methods[OSVGPU_CE_D16_UPLOAD_DWORDS] = {
        OSVGPU_CE_DMA_SET_HDR, OSVGPU_CE_DMA_SET_DATA,
        readback ? 0x200581cau : 0x200581c3u, /* Tiled block size through layer */
        1u << 12, level.row_bytes / texel_bytes, image_height, 1u, 0u,
        readback ? 0x200281d1u : 0x200281d3u, x, y, /* Tiled origin X/Y */
        0x200181c2u, (texel_bytes - 1u) << 16, /* SET_REMAP_COMPONENTS */
        OSVGPU_CE_DMA_OFF_HDR,
        (uint32_t)(src_va >> 32), (uint32_t)src_va,
        (uint32_t)(dst_va >> 32), (uint32_t)dst_va,
        readback ? 0u : buffer_pitch, readback ? buffer_pitch : 0u, width, height,
        OSVGPU_CE_DMA_LAUNCH_HDR,
        (1u << 10) | (1u << 9) | pitch_layout | (1u << 2) | 2u,
    };
    memcpy(push, methods, sizeof(methods));
    *written = OSVGPU_CE_D16_UPLOAD_DWORDS;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_d16_upload(const osvgpu_twod_buffer *source,
    uint32_t source_offset, uint32_t source_pitch, uint64_t destination_va,
    uint32_t destination_bytes, uint32_t destination_width, uint32_t destination_height,
    uint32_t x, uint32_t y, uint32_t width, uint32_t height,
    uint32_t *push, size_t capacity, size_t *written)
{
    return encode_ce_depth_transfer(source, source_offset, source_pitch, destination_va,
        destination_bytes, destination_width, destination_height, x, y, width, height,
        push, capacity, written, OSVGPU_DXGI_FORMAT_D16_UNORM, 0);
}

static int ce_ranges_overlap(uint64_t first, uint64_t first_bytes,
    uint64_t second, uint64_t second_bytes)
{
    return first <= second ? second - first < first_bytes :
        first - second < second_bytes;
}

static int encode_ce_depth_batch(const osvgpu_twod_buffer *buffer,
    uint32_t buffer_bytes, const osvgpu_twod_buffer *image,
    uint32_t image_width, uint32_t image_height, const osvgpu_ce_d16_upload_region *region,
    uint64_t push_va, uint64_t completion_va, uint32_t completion_value,
    uint32_t push[OSVGPU_CE_D16_BATCH_DWORDS], uint32_t entry[2], uint32_t format, int readback)
{
    uint32_t batch[OSVGPU_CE_D16_BATCH_DWORDS], batch_entry[2], unused_entry[2];
    size_t copy_words;
    /* The host release writes a 16-byte report. Reserve the whole slot. */
    const uint32_t completion_bytes = 16u;
    const uint64_t limit = OSVGPU_GPFIFO_GPU_VA_LIMIT;

    if (!buffer || !image || !region || !push || !entry)
        return OSVGPU_ERR_ARGUMENT;
    if (!buffer_bytes || buffer_bytes > buffer->allocation_bytes ||
        buffer->allocation_bytes > OSVGPU_RESOURCE_MAX_BYTES ||
        (readback && ce_ranges_overlap(buffer->gpu_va, buffer->allocation_bytes,
            image->gpu_va, image->allocation_bytes)) ||
        !push_va || push_va > limit - sizeof(batch) ||
        !completion_value || !completion_va || (completion_va & (completion_bytes - 1u)) ||
        completion_va > limit - completion_bytes ||
        ce_ranges_overlap(push_va, sizeof(batch), completion_va, completion_bytes) ||
        ce_ranges_overlap(push_va, sizeof(batch), buffer->gpu_va, buffer->allocation_bytes) ||
        ce_ranges_overlap(push_va, sizeof(batch), image->gpu_va, image->allocation_bytes) ||
        ce_ranges_overlap(completion_va, completion_bytes, buffer->gpu_va, buffer->allocation_bytes) ||
        ce_ranges_overlap(completion_va, completion_bytes, image->gpu_va, image->allocation_bytes))
        return OSVGPU_ERR_RANGE;

    /* Bound the last row by the logical length. Isolate scratch from the
     * entire backing allocation. */
    const osvgpu_twod_buffer logical_buffer = {buffer->gpu_va, buffer_bytes};
    int status = encode_ce_depth_transfer(&logical_buffer,
        region->buffer_offset_bytes, region->buffer_row_pitch_bytes, image->gpu_va,
        image->allocation_bytes, image_width, image_height,
        region->image_x, region->image_y, region->width, region->height,
        batch, OSVGPU_CE_D16_UPLOAD_DWORDS, &copy_words, format, readback);
    if (status != OSVGPU_OK)
        return status;
    status = osvgpu_encode_gpfifo_entry(push_va, OSVGPU_CE_D16_BATCH_DWORDS, batch_entry);
    if (status != OSVGPU_OK)
        return status;

    uint32_t *release = batch + copy_words;
    status = osvgpu_encode_graphics_fence(release, unused_entry);
    if (status != OSVGPU_OK)
        return status;
    release[1] = (uint32_t)(completion_va >> 32);
    release[2] = (uint32_t)completion_va;
    release[3] = completion_value;
    memcpy(push, batch, sizeof(batch));
    memcpy(entry, batch_entry, sizeof(batch_entry));
    return OSVGPU_OK;
}

int osvgpu_encode_ce_d16_batch(const osvgpu_twod_buffer *source,
    uint32_t buffer_bytes, const osvgpu_twod_buffer *destination,
    uint32_t image_width, uint32_t image_height, const osvgpu_ce_d16_upload_region *region,
    uint64_t push_va, uint64_t completion_va, uint32_t completion_value,
    uint32_t push[OSVGPU_CE_D16_BATCH_DWORDS], uint32_t entry[2])
{
    return encode_ce_depth_batch(source, buffer_bytes, destination, image_width, image_height,
        region, push_va, completion_va, completion_value, push, entry, OSVGPU_DXGI_FORMAT_D16_UNORM, 0);
}

int osvgpu_encode_ce_d16_readback_batch(const osvgpu_twod_buffer *image,
    const osvgpu_twod_buffer *buffer, uint32_t buffer_bytes,
    uint32_t image_width, uint32_t image_height, const osvgpu_ce_d16_upload_region *region,
    uint64_t push_va, uint64_t completion_va, uint32_t completion_value,
    uint32_t push[OSVGPU_CE_D16_BATCH_DWORDS], uint32_t entry[2])
{
    return encode_ce_depth_batch(buffer, buffer_bytes, image, image_width, image_height,
        region, push_va, completion_va, completion_value, push, entry, OSVGPU_DXGI_FORMAT_D16_UNORM, 1);
}

int osvgpu_encode_ce_d24s8_batch(const osvgpu_twod_buffer *buffer,
    uint32_t buffer_bytes, const osvgpu_twod_buffer *image,
    uint32_t sample_width, uint32_t sample_height, const osvgpu_ce_d16_upload_region *region,
    uint64_t push_va, uint64_t completion_va, uint32_t completion_value,
    uint32_t push[OSVGPU_CE_D16_BATCH_DWORDS], uint32_t entry[2], int readback)
{
    return encode_ce_depth_batch(buffer, buffer_bytes, image, sample_width, sample_height, region,
        push_va, completion_va, completion_value, push, entry,
        OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT, readback);
}

int osvgpu_encode_ce_dma2(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_DMA2_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_DMA2_OUT_LO;
    push[7] = OSVGPU_CE_DMA_PITCH;
    push[8] = OSVGPU_CE_DMA_PITCH;
    push[9] = OSVGPU_CE_DMA_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_DMA2_SEMA_B;
    push[16] = OSVGPU_CE_DMA2_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_DMA2_GP0;
    gp[1] = OSVGPU_CE_DMA2_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_dma3(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_DMA3_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_DMA3_OUT_LO;
    push[7] = OSVGPU_CE_DMA_PITCH;
    push[8] = OSVGPU_CE_DMA_PITCH;
    push[9] = OSVGPU_CE_DMA_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_DMA3_SEMA_B;
    push[16] = OSVGPU_CE_DMA3_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_DMA3_GP0;
    gp[1] = OSVGPU_CE_DMA3_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_dma4(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_DMA4_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_DMA4_OUT_LO;
    push[7] = OSVGPU_CE_DMA_PITCH;
    push[8] = OSVGPU_CE_DMA_PITCH;
    push[9] = OSVGPU_CE_DMA_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_DMA4_SEMA_B;
    push[16] = OSVGPU_CE_DMA4_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_DMA4_GP0;
    gp[1] = OSVGPU_CE_DMA4_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_dma5(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_DMA5_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_DMA5_OUT_LO;
    push[7] = OSVGPU_CE_DMA_PITCH;
    push[8] = OSVGPU_CE_DMA_PITCH;
    push[9] = OSVGPU_CE_DMA_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_DMA5_SEMA_B;
    push[16] = OSVGPU_CE_DMA5_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_DMA5_GP0;
    gp[1] = OSVGPU_CE_DMA5_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_dma6(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_DMA6_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_DMA6_OUT_LO;
    push[7] = OSVGPU_CE_DMA_PITCH;
    push[8] = OSVGPU_CE_DMA_PITCH;
    push[9] = OSVGPU_CE_DMA_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_DMA6_SEMA_B;
    push[16] = OSVGPU_CE_DMA6_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_DMA6_GP0;
    gp[1] = OSVGPU_CE_DMA6_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_dma7(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_DMA7_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_DMA7_OUT_LO;
    push[7] = OSVGPU_CE_DMA_PITCH;
    push[8] = OSVGPU_CE_DMA_PITCH;
    push[9] = OSVGPU_CE_DMA_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_DMA7_SEMA_B;
    push[16] = OSVGPU_CE_DMA7_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_DMA7_GP0;
    gp[1] = OSVGPU_CE_DMA7_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_dma8(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_DMA8_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_DMA8_OUT_LO;
    push[7] = OSVGPU_CE_DMA_PITCH;
    push[8] = OSVGPU_CE_DMA_PITCH;
    push[9] = OSVGPU_CE_DMA_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_DMA8_SEMA_B;
    push[16] = OSVGPU_CE_DMA8_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_DMA8_GP0;
    gp[1] = OSVGPU_CE_DMA8_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_dma9(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_DMA9_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_DMA9_OUT_LO;
    push[7] = OSVGPU_CE_DMA_PITCH;
    push[8] = OSVGPU_CE_DMA_PITCH;
    push[9] = OSVGPU_CE_DMA9_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_DMA9_SEMA_B;
    push[16] = OSVGPU_CE_DMA9_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_DMA9_GP0;
    gp[1] = OSVGPU_CE_DMA9_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_dma10(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_DMA10_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_DMA10_OUT_LO;
    push[7] = OSVGPU_CE_DMA_PITCH;
    push[8] = OSVGPU_CE_DMA_PITCH;
    push[9] = OSVGPU_CE_DMA9_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_DMA10_SEMA_B;
    push[16] = OSVGPU_CE_DMA10_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_DMA10_GP0;
    gp[1] = OSVGPU_CE_DMA10_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_dma11(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_DMA11_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_DMA11_OUT_LO;
    push[7] = OSVGPU_CE_DMA_PITCH;
    push[8] = OSVGPU_CE_DMA_PITCH;
    push[9] = OSVGPU_CE_DMA9_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_DMA11_SEMA_B;
    push[16] = OSVGPU_CE_DMA11_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_DMA11_GP0;
    gp[1] = OSVGPU_CE_DMA11_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_dma12(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_DMA12_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_DMA12_OUT_LO;
    push[7] = OSVGPU_CE_DMA_PITCH;
    push[8] = OSVGPU_CE_DMA_PITCH;
    push[9] = OSVGPU_CE_DMA9_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_DMA12_SEMA_B;
    push[16] = OSVGPU_CE_DMA12_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_DMA12_GP0;
    gp[1] = OSVGPU_CE_DMA12_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_dma13(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_DMA13_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_DMA13_OUT_LO;
    push[7] = OSVGPU_CE_DMA13_PITCH;
    push[8] = OSVGPU_CE_DMA13_PITCH;
    push[9] = OSVGPU_CE_DMA13_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_DMA13_SEMA_B;
    push[16] = OSVGPU_CE_DMA13_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_DMA13_GP0;
    gp[1] = OSVGPU_CE_DMA13_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_dma14(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_DMA14_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_DMA14_OUT_LO;
    push[7] = OSVGPU_CE_DMA14_PITCH;
    push[8] = OSVGPU_CE_DMA14_PITCH;
    push[9] = OSVGPU_CE_DMA14_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_DMA14_SEMA_B;
    push[16] = OSVGPU_CE_DMA14_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_DMA14_GP0;
    gp[1] = OSVGPU_CE_DMA14_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_dma15(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_DMA15_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_DMA15_OUT_LO;
    push[7] = OSVGPU_CE_DMA15_PITCH;
    push[8] = OSVGPU_CE_DMA15_PITCH;
    push[9] = OSVGPU_CE_DMA15_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_DMA15_SEMA_B;
    push[16] = OSVGPU_CE_DMA15_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_DMA15_GP0;
    gp[1] = OSVGPU_CE_DMA15_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_dma16(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_DMA16_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_DMA16_OUT_LO;
    push[7] = OSVGPU_CE_DMA16_PITCH;
    push[8] = OSVGPU_CE_DMA16_PITCH;
    push[9] = OSVGPU_CE_DMA16_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_DMA16_SEMA_B;
    push[16] = OSVGPU_CE_DMA16_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_DMA16_GP0;
    gp[1] = OSVGPU_CE_DMA16_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_ce_dma17(uint32_t push[OSVGPU_CE_DMA_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = OSVGPU_CE_DMA_SET_HDR;
    push[1] = OSVGPU_CE_DMA_SET_DATA;
    push[2] = OSVGPU_CE_DMA_OFF_HDR;
    push[3] = OSVGPU_CE_DMA_IN_HI;
    push[4] = OSVGPU_CE_DMA17_IN_LO;
    push[5] = OSVGPU_CE_DMA_OUT_HI;
    push[6] = OSVGPU_CE_DMA17_OUT_LO;
    push[7] = OSVGPU_CE_DMA17_PITCH;
    push[8] = OSVGPU_CE_DMA17_PITCH;
    push[9] = OSVGPU_CE_DMA17_LENGTH;
    push[10] = OSVGPU_CE_DMA_LINES;
    push[11] = OSVGPU_CE_DMA_LAUNCH_HDR;
    push[12] = OSVGPU_CE_DMA_LAUNCH;
    push[13] = OSVGPU_HOST_SEMA_HDR;
    push[14] = OSVGPU_CE_SEMA_A;
    push[15] = OSVGPU_CE_DMA17_SEMA_B;
    push[16] = OSVGPU_CE_DMA17_SEMA_C;
    push[17] = OSVGPU_HOST_SEMA_D;
    gp[0] = OSVGPU_CE_DMA17_GP0;
    gp[1] = OSVGPU_CE_DMA17_GP1;
    return OSVGPU_OK;
}

int osvgpu_encode_host_gr_copy(uint32_t push[OSVGPU_COPY_DWORDS], uint32_t gp[2])
{
    if (osvgpu_encode_host_copy(push, gp) != OSVGPU_OK)
        return OSVGPU_ERR_ARGUMENT;
    push[1] = OSVGPU_GR_H_OBJECT;
    return OSVGPU_OK;
}

int osvgpu_encode_host_copy(uint32_t push[OSVGPU_COPY_DWORDS], uint32_t gp[2])
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    push[0] = 0x20010000u;
    push[1] = OSVGPU_I2M_H_OBJECT;
    push[2] = 0x20050060u;
    push[3] = 16u;
    push[4] = 1u;
    push[5] = 1u;
    push[6] = 0x00040300u;
    push[7] = 16u;
    push[8] = 0xa005006cu;
    push[9] = 0x11u;
    push[10] = OSVGPU_COPY_WORD0;
    push[11] = OSVGPU_COPY_WORD1;
    push[12] = OSVGPU_COPY_WORD2;
    push[13] = OSVGPU_COPY_WORD3;
    push[14] = OSVGPU_HOST_SEMA_HDR;
    push[15] = OSVGPU_HOST_SEMA_A;
    push[16] = OSVGPU_COPY_SEMA_B;
    push[17] = OSVGPU_COPY_SEMA_C;
    push[18] = OSVGPU_COPY_SEMA_D;
    gp[0] = OSVGPU_COPY_GP0;
    gp[1] = OSVGPU_COPY_GP1;
    return OSVGPU_OK;
}

static int encode_alloc_tsg(uint8_t *dst, size_t dst_bytes,
                           const osvgpu_alloc_tsg *tsg, uint32_t sequence, int isolated)
{
    uint8_t *payload;

    if (dst == NULL || tsg == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (tsg->h_client == 0 || tsg->h_parent == 0 || tsg->h_object == 0 ||
        tsg->h_vaspace == 0)
        return OSVGPU_ERR_ARGUMENT;
    if (tsg->h_client == tsg->h_parent || tsg->h_object == tsg->h_client ||
        tsg->h_object == tsg->h_parent || tsg->h_vaspace == tsg->h_object ||
        tsg->h_vaspace == tsg->h_client || tsg->h_vaspace == tsg->h_parent)
        return OSVGPU_ERR_ARGUMENT;
    if (tsg->h_object >= 0xff0000u && tsg->h_object <= 0xffffffu)
        return OSVGPU_ERR_ARGUMENT;
    if (tsg->h_class != OSVGPU_KEPLER_CHANNEL_GROUP_A ||
        (isolated ? (!compute_process_handle(tsg->h_object) ||
        !compute_process_handle(tsg->h_vaspace)) : (tsg->h_object != OSVGPU_TSG_H_OBJECT ||
        tsg->h_vaspace != OSVGPU_VAS_H_OBJECT)))
        return OSVGPU_ERR_FORMAT;
    /* Nonzero hObjectError would be copied into the RM error slot.
     * This post leaves that slot 0, matching the Linux capture. */
    if (tsg->h_object_error != 0)
        return OSVGPU_ERR_RANGE;
    if (dst_bytes < OSVGPU_ALLOC_OBJECT_MESSAGE)
        return OSVGPU_ERR_RANGE;
    memset(dst, 0, OSVGPU_ALLOC_OBJECT_MESSAGE);
    osvgpu_header_write(dst, OSVGPU_FN_ALLOC_OBJECT,
                        OSVGPU_ALLOC_OBJECT_MESSAGE, sequence);
    payload = dst + OSVGPU_RPC_HEADER_BYTES;
    put_u32(payload + 0x00, tsg->h_client);
    put_u32(payload + 0x04, tsg->h_parent);
    put_u32(payload + 0x08, tsg->h_object);
    put_u32(payload + 0x0c, tsg->h_class);
    put_u32(payload + 0x10, OSVGPU_TSG_PARAM_LEN);
    put_u32(payload + 0x18, tsg->h_object_error);
    put_u32(payload + 0x1c, tsg->h_vaspace);
    put_u32(payload + 0x20, OSVGPU_ENGINE_TYPE_GRAPHICS);
    return OSVGPU_OK;
}

int osvgpu_encode_alloc_tsg(uint8_t *dst, size_t dst_bytes,
                           const osvgpu_alloc_tsg *tsg, uint32_t sequence)
{
    return encode_alloc_tsg(dst, dst_bytes, tsg, sequence, 0);
}

int osvgpu_encode_alloc_tsg_isolated(uint8_t *dst, size_t dst_bytes,
                           const osvgpu_alloc_tsg *tsg, uint32_t sequence)
{
    return encode_alloc_tsg(dst, dst_bytes, tsg, sequence, 1);
}

int osvgpu_encode_alloc_ce_tsg(uint8_t *dst, size_t dst_bytes,
                               const osvgpu_alloc_tsg *tsg, uint32_t sequence)
{
    uint8_t *payload;

    if (dst == NULL || tsg == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (tsg->h_client == 0 || tsg->h_parent == 0 || tsg->h_object == 0 ||
        tsg->h_vaspace == 0)
        return OSVGPU_ERR_ARGUMENT;
    if (tsg->h_client == tsg->h_parent || tsg->h_object == tsg->h_client ||
        tsg->h_object == tsg->h_parent || tsg->h_vaspace == tsg->h_object ||
        tsg->h_vaspace == tsg->h_client || tsg->h_vaspace == tsg->h_parent)
        return OSVGPU_ERR_ARGUMENT;
    if (tsg->h_object >= 0xff0000u && tsg->h_object <= 0xffffffu)
        return OSVGPU_ERR_ARGUMENT;
    if (tsg->h_class != OSVGPU_KEPLER_CHANNEL_GROUP_A ||
        tsg->h_object != OSVGPU_CE_TSG_H_OBJECT ||
        tsg->h_parent != 0xc1d10001u ||
        tsg->h_vaspace != OSVGPU_VAS_H_OBJECT)
        return OSVGPU_ERR_FORMAT;
    if (tsg->h_object_error != 0)
        return OSVGPU_ERR_RANGE;
    if (dst_bytes < OSVGPU_ALLOC_OBJECT_MESSAGE)
        return OSVGPU_ERR_RANGE;
    memset(dst, 0, OSVGPU_ALLOC_OBJECT_MESSAGE);
    osvgpu_header_write(dst, OSVGPU_FN_ALLOC_OBJECT,
                        OSVGPU_ALLOC_OBJECT_MESSAGE, sequence);
    payload = dst + OSVGPU_RPC_HEADER_BYTES;
    put_u32(payload + 0x00, tsg->h_client);
    put_u32(payload + 0x04, tsg->h_parent);
    put_u32(payload + 0x08, tsg->h_object);
    put_u32(payload + 0x0c, tsg->h_class);
    put_u32(payload + 0x10, OSVGPU_TSG_PARAM_LEN);
    put_u32(payload + 0x18, tsg->h_object_error);
    put_u32(payload + 0x1c, tsg->h_vaspace);
    put_u32(payload + 0x20, OSVGPU_ENGINE_TYPE_COPY0);
    return OSVGPU_OK;
}

static int encode_alloc_ctxshare(uint8_t *dst, size_t dst_bytes,
                                 const osvgpu_alloc_ctxshare *share,
                                 uint32_t sequence, int isolated)
{
    uint8_t *payload;

    if (dst == NULL || share == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (share->h_client == 0 || share->h_parent == 0 || share->h_object == 0 ||
        share->h_vaspace == 0)
        return OSVGPU_ERR_ARGUMENT;
    if (share->h_client == share->h_parent || share->h_object == share->h_client ||
        share->h_object == share->h_parent || share->h_vaspace == share->h_object ||
        share->h_vaspace == share->h_client || share->h_vaspace == share->h_parent)
        return OSVGPU_ERR_ARGUMENT;
    if (share->h_object >= 0xff0000u && share->h_object <= 0xffffffu)
        return OSVGPU_ERR_ARGUMENT;
    if (share->h_class != OSVGPU_FERMI_CONTEXT_SHARE_A ||
        (isolated ? (!compute_process_handle(share->h_object) ||
        !compute_process_handle(share->h_parent) ||
        !compute_process_handle(share->h_vaspace)) : (share->h_object != OSVGPU_CTXSHARE_H_OBJECT ||
        share->h_parent != OSVGPU_TSG_H_OBJECT ||
        share->h_vaspace != OSVGPU_VAS_H_OBJECT)))
        return OSVGPU_ERR_FORMAT;
    /* Nonzero flags or subctxId would be copied into the RM block.
     * This post leaves both 0. */
    if (share->flags != 0 || share->subctx_id != 0)
        return OSVGPU_ERR_RANGE;
    if (dst_bytes < OSVGPU_ALLOC_OBJECT_MESSAGE)
        return OSVGPU_ERR_RANGE;
    memset(dst, 0, OSVGPU_ALLOC_OBJECT_MESSAGE);
    osvgpu_header_write(dst, OSVGPU_FN_ALLOC_OBJECT,
                        OSVGPU_ALLOC_OBJECT_MESSAGE, sequence);
    payload = dst + OSVGPU_RPC_HEADER_BYTES;
    put_u32(payload + 0x00, share->h_client);
    put_u32(payload + 0x04, share->h_parent);
    put_u32(payload + 0x08, share->h_object);
    put_u32(payload + 0x0c, share->h_class);
    put_u32(payload + 0x10, OSVGPU_CTXSHARE_PARAM_LEN);
    put_u32(payload + 0x18, share->h_vaspace);
    put_u32(payload + 0x1c, share->flags);
    put_u32(payload + 0x20, share->subctx_id);
    return OSVGPU_OK;
}

int osvgpu_encode_alloc_ctxshare(uint8_t *dst, size_t dst_bytes,
                                 const osvgpu_alloc_ctxshare *share,
                                 uint32_t sequence)
{
    return encode_alloc_ctxshare(dst, dst_bytes, share, sequence, 0);
}

int osvgpu_encode_alloc_ctxshare_isolated(uint8_t *dst, size_t dst_bytes,
                                 const osvgpu_alloc_ctxshare *share,
                                 uint32_t sequence)
{
    return encode_alloc_ctxshare(dst, dst_bytes, share, sequence, 1);
}

int osvgpu_build_ring_setup(osvgpu_store *dst, size_t cap, size_t *count,
                            uint32_t send_hi, uint32_t send_lo,
                            uint32_t recv_hi, uint32_t recv_lo)
{
    if (dst == NULL || count == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (cap < 4)
        return OSVGPU_ERR_RANGE;
    /* High dword first, matching the guest programmer in the 535 notes. */
    dst[0] = (osvgpu_store){OSVGPU_STORE_BAR0, OSVGPU_BAR0_RPC + OSVGPU_RPC_SEND_HI, send_hi};
    dst[1] = (osvgpu_store){OSVGPU_STORE_BAR0, OSVGPU_BAR0_RPC + OSVGPU_RPC_SEND_LO, send_lo};
    dst[2] = (osvgpu_store){OSVGPU_STORE_BAR0, OSVGPU_BAR0_RPC + OSVGPU_RPC_RECV_HI, recv_hi};
    dst[3] = (osvgpu_store){OSVGPU_STORE_BAR0, OSVGPU_BAR0_RPC + OSVGPU_RPC_RECV_LO, recv_lo};
    *count = 4;
    return OSVGPU_OK;
}

int osvgpu_build_send_kick(osvgpu_store *dst, size_t cap, size_t *count,
                           int in_page, uint32_t put, uint32_t msg_hi, uint32_t msg_lo,
                           uint32_t *put_after)
{
    uint32_t next;
    size_t n = 0;

    if (dst == NULL || count == NULL || put_after == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if ((put % OSVGPU_RING_ENTRY_BYTES) != 0 || put >= OSVGPU_RING_BYTES)
        return OSVGPU_ERR_RANGE;
    next = osvgpu_ring_advance_put(put);
    if (cap < 4)
        return OSVGPU_ERR_RANGE;
    dst[n++] = (osvgpu_store){OSVGPU_STORE_RING, put, msg_lo};
    dst[n++] = (osvgpu_store){OSVGPU_STORE_RING, put + 4u, msg_hi};
    if (in_page)
        dst[n++] = (osvgpu_store){OSVGPU_STORE_RING, 8u, next};
    else
        dst[n++] = (osvgpu_store){OSVGPU_STORE_BAR0, OSVGPU_BAR0_RPC + OSVGPU_RPC_SEND_PUT, next};
    dst[n++] = (osvgpu_store){OSVGPU_STORE_BAR0, OSVGPU_BAR0_RPC + OSVGPU_RPC_DOORBELL, 0};
    *count = n;
    *put_after = next;
    return OSVGPU_OK;
}

int osvgpu_build_retained_next(osvgpu_store *dst, size_t cap, size_t *count,
                               uint32_t put, uint32_t msg_hi, uint32_t msg_lo,
                               uint32_t *put_after)
{
    uint32_t next;

    if (dst == NULL || count == NULL || put_after == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if ((put % OSVGPU_RING_ENTRY_BYTES) != 0 || put >= OSVGPU_RING_BYTES)
        return OSVGPU_ERR_RANGE;
    if (cap < 5)
        return OSVGPU_ERR_RANGE;
    next = osvgpu_ring_advance_put(put);
    dst[0] = (osvgpu_store){OSVGPU_STORE_RING, 0u, msg_lo};
    dst[1] = (osvgpu_store){OSVGPU_STORE_RING, 4u, msg_hi};
    dst[2] = (osvgpu_store){OSVGPU_STORE_RING, 8u, next};
    dst[3] = (osvgpu_store){OSVGPU_STORE_BAR0, OSVGPU_BAR0_RPC + OSVGPU_RPC_SEND_PUT, next};
    dst[4] = (osvgpu_store){OSVGPU_STORE_BAR0, OSVGPU_BAR0_RPC + OSVGPU_RPC_DOORBELL, 0};
    *count = 5;
    *put_after = next;
    return OSVGPU_OK;
}

/* Methods from NVIDIA open-gpu-doc/classes/twod/cl902d.h. The encoder owns
 * all state it uses, so interleaved render/Present DMA has no hidden 2D state. */
int osvgpu_encode_alloc_twod(uint8_t *dst, size_t dst_bytes, uint32_t sequence)
{
    if (dst == NULL) return OSVGPU_ERR_ARGUMENT;
    if (dst_bytes < OSVGPU_ALLOC_OBJECT_MESSAGE) return OSVGPU_ERR_RANGE;
    memset(dst, 0, OSVGPU_ALLOC_OBJECT_MESSAGE);
    osvgpu_header_write(dst, OSVGPU_FN_ALLOC_OBJECT,
        OSVGPU_ALLOC_OBJECT_MESSAGE, sequence);
    put_u32(dst + OSVGPU_RPC_HEADER_BYTES, 0xc1d00001u);
    put_u32(dst + OSVGPU_RPC_HEADER_BYTES + 4, OSVGPU_CHANNEL_H_OBJECT);
    put_u32(dst + OSVGPU_RPC_HEADER_BYTES + 8, OSVGPU_TWOD_H_OBJECT);
    put_u32(dst + OSVGPU_RPC_HEADER_BYTES + 12, OSVGPU_TWOD_CLASS);
    return OSVGPU_OK;
}

#if defined(OSVGPU_INTERNAL_GPUMMU) && OSVGPU_INTERNAL_GPUMMU
int osvgpu_encode_alloc_twod_isolated(uint8_t *dst, size_t dst_bytes,
    uint32_t h_parent, uint32_t h_object, uint32_t sequence)
{
    if (dst == NULL) return OSVGPU_ERR_ARGUMENT;
    if (!compute_process_handle(h_parent) || !compute_process_handle(h_object) ||
        h_parent == h_object)
        return OSVGPU_ERR_FORMAT;
    if (dst_bytes < OSVGPU_ALLOC_OBJECT_MESSAGE) return OSVGPU_ERR_RANGE;
    memset(dst, 0, OSVGPU_ALLOC_OBJECT_MESSAGE);
    osvgpu_header_write(dst, OSVGPU_FN_ALLOC_OBJECT,
        OSVGPU_ALLOC_OBJECT_MESSAGE, sequence);
    put_u32(dst + OSVGPU_RPC_HEADER_BYTES, 0xc1d00001u);
    put_u32(dst + OSVGPU_RPC_HEADER_BYTES + 4, h_parent);
    put_u32(dst + OSVGPU_RPC_HEADER_BYTES + 8, h_object);
    put_u32(dst + OSVGPU_RPC_HEADER_BYTES + 12, OSVGPU_TWOD_CLASS);
    return OSVGPU_OK;
}

int osvgpu_encode_alloc_ce_isolated(uint8_t *dst, size_t dst_bytes,
    uint32_t h_parent, uint32_t h_object, uint32_t engine_instance,
    uint32_t sequence)
{
    if (dst == NULL) return OSVGPU_ERR_ARGUMENT;
    if (!compute_process_handle(h_parent) || !compute_process_handle(h_object) ||
        h_parent == h_object || engine_instance >= OSVGPU_VIRTUAL_CE_MAX_INSTANCE)
        return OSVGPU_ERR_FORMAT;
    if (dst_bytes < OSVGPU_ALLOC_OBJECT_MESSAGE) return OSVGPU_ERR_RANGE;
    memset(dst, 0, OSVGPU_ALLOC_OBJECT_MESSAGE);
    osvgpu_header_write(dst, OSVGPU_FN_ALLOC_OBJECT,
        OSVGPU_ALLOC_OBJECT_MESSAGE, sequence);
    put_u32(dst + OSVGPU_RPC_HEADER_BYTES, 0xc1d00001u);
    put_u32(dst + OSVGPU_RPC_HEADER_BYTES + 4, h_parent);
    put_u32(dst + OSVGPU_RPC_HEADER_BYTES + 8, h_object);
    put_u32(dst + OSVGPU_RPC_HEADER_BYTES + 12, OSVGPU_AMPERE_DMA_COPY_B);
    put_u32(dst + OSVGPU_RPC_HEADER_BYTES + 0x10, OSVGPU_CE_COPY_PARAM_LEN);
    put_u32(dst + OSVGPU_RPC_HEADER_BYTES + 0x18, OSVGPU_CE_COPY_VERSION);
    put_u32(dst + OSVGPU_RPC_HEADER_BYTES + 0x1c, engine_instance);
    return OSVGPU_OK;
}
#endif

static int osvgpu_twod_surface_valid(const osvgpu_twod_surface *s, uint32_t pixel_bytes)
{
    if (!s || !s->gpu_va || s->gpu_va >> 40 || (s->gpu_va & 63u) ||
        !s->width || !s->height || s->width > 65535u || s->height > 65535u ||
        s->pitch < (uint64_t)s->width * pixel_bytes ||
        (!s->tiled && (s->pitch & (OSVGPU_TWOD_PITCH_ALIGNMENT - 1u))) ||
        s->rgba_order > 2 || s->tiled > 1)
        return 0;
    uint32_t rows = s->height;
    if (s->tiled) {
        if ((s->gpu_va & 511u) || s->pitch != ((s->width * 4u + 63u) & ~63u))
            return 0;
        rows = (rows + 7u) & ~7u;
    }
    uint64_t bytes = (uint64_t)s->pitch * rows;
    return bytes <= (1ull << 40) - s->gpu_va &&
        ((!s->tiled && !s->backing_bytes) || bytes <= s->backing_bytes);
}

/* The blit's source steps and start, in 32.32 fixed point. */
typedef struct osvgpu_twod_sampling {
    uint64_t du, dv, x0, y0;
} osvgpu_twod_sampling;

/* With sampling, the caller has checked the source rectangle, and source_x and
 * source_y are not used. Without, the copy is 1:1. */
static int osvgpu_encode_twod_rect_format(const osvgpu_twod_surface *source,
    const osvgpu_twod_surface *destination, uint32_t source_x, uint32_t source_y,
    uint32_t destination_x, uint32_t destination_y, uint32_t width,
    uint32_t height, uint32_t argb_fill, uint32_t *push, size_t capacity,
    size_t *written, uint32_t pixel_bytes, const osvgpu_twod_sampling *sampling)
{
    size_t n = 0;
    uint32_t values[12];
    if (push == NULL || written == NULL) return OSVGPU_ERR_ARGUMENT;
    *written = 0;
    if (!osvgpu_twod_surface_valid(destination, pixel_bytes) || destination->rgba_order > 1 ||
        width == 0 || height == 0 ||
        destination_x > destination->width || width > destination->width - destination_x ||
        destination_y > destination->height || height > destination->height - destination_y)
        return OSVGPU_ERR_RANGE;
    if (source != NULL && (!osvgpu_twod_surface_valid(source, pixel_bytes) ||
        (!sampling &&
         (source_x > source->width || width > source->width - source_x ||
          source_y > source->height || height > source->height - source_y))))
        return OSVGPU_ERR_RANGE;
    if (capacity < (source ? OSVGPU_TWOD_COPY_DWORDS : OSVGPU_TWOD_FILL_DWORDS))
        return OSVGPU_ERR_RANGE;
#define TWOD(method, count) do { \
    push[n++] = 0x20000000u | ((count) << 16) | (3u << 13) | ((method) >> 2); \
    memcpy(push + n, values, (count) * sizeof(uint32_t)); n += (count); \
} while (0)
    values[0] = OSVGPU_TWOD_CLASS; TWOD(0, 1u);
    values[0] = pixel_bytes == 1u ? 0xf3u : destination->rgba_order ? 0xd5u : 0xcfu;
    values[1] = !destination->tiled; values[2] = 0; values[3] = 1; values[4] = 0;
    values[5] = destination->pitch; values[6] = destination->width;
    values[7] = destination->height; values[8] = (uint32_t)(destination->gpu_va >> 32);
    values[9] = (uint32_t)destination->gpu_va; TWOD(0x200u, 10u);
    values[0] = 0; TWOD(0x290u, 1u); /* no clipping */
    TWOD(0x29cu, 1u); /* no color key */
    values[0] = 1; TWOD(0x2dcu, 1u); /* unconditional render */
    values[0] = 3; TWOD(0x2acu, 1u); /* SRCCOPY */
    if (source != NULL) {
        values[0] = pixel_bytes == 1u ? 0xf3u : source->rgba_order == 2u ? 0xe6u :
            source->rgba_order ? 0xd5u : 0xcfu;
        values[1] = !source->tiled; values[2] = 0; values[3] = 1; TWOD(0x230u, 4u);
        values[0] = source->pitch; values[1] = source->width; values[2] = source->height;
        values[3] = (uint32_t)(source->gpu_va >> 32);
        values[4] = (uint32_t)source->gpu_va; TWOD(0x244u, 5u);
        values[0] = 1; TWOD(0x888u, 1u); /* safe overlap */
        TWOD(0x88cu, 1u); /* corner origin, point filter */
        values[0] = destination_x; values[1] = destination_y;
        values[2] = width; values[3] = height;
        const osvgpu_twod_sampling exact = {1ull << 32, 1ull << 32,
            (uint64_t)source_x << 32, (uint64_t)source_y << 32};
        const osvgpu_twod_sampling *s = sampling ? sampling : &exact;
        values[4] = (uint32_t)s->du; values[5] = (uint32_t)(s->du >> 32);
        values[6] = (uint32_t)s->dv; values[7] = (uint32_t)(s->dv >> 32);
        values[8] = (uint32_t)s->x0; values[9] = (uint32_t)(s->x0 >> 32);
        values[10] = (uint32_t)s->y0; values[11] = (uint32_t)(s->y0 >> 32);
        TWOD(0x8b0u, 12u); /* final SRC_Y method launches the transfer */
    } else {
        values[0] = argb_fill; TWOD(0x540u, 1u);
        values[0] = 4; values[1] = 0xcfu; TWOD(0x580u, 2u);
        values[0] = destination_x; values[1] = destination_y;
        values[2] = destination_x + width; values[3] = destination_y + height;
        TWOD(0x600u, 4u); /* final point launches the rectangle */
    }
#undef TWOD
    *written = n;
    return OSVGPU_OK;
}

int osvgpu_encode_twod_rect(const osvgpu_twod_surface *source,
    const osvgpu_twod_surface *destination, uint32_t source_x, uint32_t source_y,
    uint32_t destination_x, uint32_t destination_y, uint32_t width,
    uint32_t height, uint32_t argb_fill, uint32_t *push, size_t capacity,
    size_t *written)
{
    return osvgpu_encode_twod_rect_format(source, destination, source_x, source_y,
        destination_x, destination_y, width, height, argb_fill, push, capacity,
        written, 4u, NULL);
}

int osvgpu_encode_twod_rect_y8(const osvgpu_twod_surface *source,
    const osvgpu_twod_surface *destination, uint32_t source_x, uint32_t source_y,
    uint32_t destination_x, uint32_t destination_y, uint32_t width,
    uint32_t height, uint32_t *push, size_t capacity, size_t *written)
{
    if (!source || source->tiled || !destination || destination->tiled) {
        if (written) *written = 0;
        return OSVGPU_ERR_RANGE;
    }
    return osvgpu_encode_twod_rect_format(source, destination, source_x, source_y,
        destination_x, destination_y, width, height, 0, push, capacity,
        written, 1u, NULL);
}

static int osvgpu_twod_stretch_axis_valid(uint32_t source, uint32_t destination)
{
    return source && destination && source <= 65535u && destination <= 65535u &&
        source <= (uint64_t)destination * OSVGPU_TWOD_STRETCH_MAX_SHRINK &&
        destination <= (uint64_t)source * OSVGPU_TWOD_STRETCH_MAX_GROWTH;
}

int osvgpu_twod_stretch_valid(const osvgpu_twod_stretch *stretch)
{
    return stretch &&
        osvgpu_twod_stretch_axis_valid(stretch->source_width,
                                       stretch->destination_width) &&
        osvgpu_twod_stretch_axis_valid(stretch->source_height,
                                       stretch->destination_height);
}

int osvgpu_encode_twod_stretch(const osvgpu_twod_surface *source,
    const osvgpu_twod_surface *destination, const osvgpu_twod_stretch *stretch,
    uint32_t x, uint32_t y, uint32_t width, uint32_t height, uint32_t *push,
    size_t capacity, size_t *written)
{
    if (written == NULL) return OSVGPU_ERR_ARGUMENT;
    *written = 0;
    if (!source || !destination || !stretch) return OSVGPU_ERR_ARGUMENT;
    const osvgpu_twod_stretch s = *stretch;
    /* Both rectangles lie in their surfaces, and the part in the destination
     * rectangle: every sample then lies in the source rectangle. A stretch
     * onto its own pages is not defined. */
    if (!osvgpu_twod_stretch_valid(&s) || source->gpu_va == destination->gpu_va ||
        s.source_x > source->width || s.source_width > source->width - s.source_x ||
        s.source_y > source->height || s.source_height > source->height - s.source_y ||
        s.destination_x > destination->width ||
        s.destination_width > destination->width - s.destination_x ||
        s.destination_y > destination->height ||
        s.destination_height > destination->height - s.destination_y ||
        x < s.destination_x || x - s.destination_x > s.destination_width ||
        width > s.destination_width - (x - s.destination_x) ||
        y < s.destination_y || y - s.destination_y > s.destination_height ||
        height > s.destination_height - (y - s.destination_y))
        return OSVGPU_ERR_RANGE;
    /* The step is rounded down, so no sample passes the exact position. */
    const uint64_t du = ((uint64_t)s.source_width << 32) / s.destination_width;
    const uint64_t dv = ((uint64_t)s.source_height << 32) / s.destination_height;
    const osvgpu_twod_sampling sampling = {du, dv,
        ((uint64_t)s.source_x << 32) + du / 2 + (x - s.destination_x) * du,
        ((uint64_t)s.source_y << 32) + dv / 2 + (y - s.destination_y) * dv};
    return osvgpu_encode_twod_rect_format(source, destination, 0, 0, x, y, width,
        height, 0, push, capacity, written, 4u, &sampling);
}

static int osvgpu_twod_buffer_valid(const osvgpu_twod_buffer *buffer)
{
    const uint64_t limit = 0xffffffffffull;
    const uint64_t align = OSVGPU_TWOD_BYTE_PITCH_ALIGNMENT - 1u;
    return buffer && buffer->gpu_va && buffer->gpu_va <= limit &&
        !(buffer->gpu_va & align) && buffer->allocation_bytes &&
        !(buffer->allocation_bytes & align) &&
        buffer->allocation_bytes <= limit - buffer->gpu_va + 1u;
}

/* The one-row surface that addresses `bytes` bytes at `offset` in `buffer`.
 * Because the view's base and size are aligned, the surface never starts
 * before the view and base + pitch never passes its end. backing_bytes is what
 * really remains from that base, so the rectangle encoder checks the pitch
 * against it. */
static osvgpu_twod_surface osvgpu_twod_byte_view(const osvgpu_twod_buffer *buffer,
    uint64_t offset, uint32_t bytes, uint32_t *x)
{
    const uint64_t align = OSVGPU_TWOD_BYTE_PITCH_ALIGNMENT - 1u;
    const uint64_t address = buffer->gpu_va + offset;
    const uint64_t base = address & ~align;
    const uint64_t remaining = buffer->gpu_va + buffer->allocation_bytes - base;
    *x = (uint32_t)(address - base);
    return (osvgpu_twod_surface){
        .gpu_va = base,
        .pitch = (uint32_t)((*x + bytes + align) & ~align),
        .width = *x + bytes, .height = 1, .rgba_order = 0, .tiled = 0,
        .backing_bytes = remaining > UINT32_MAX ? UINT32_MAX : (uint32_t)remaining,
    };
}

int osvgpu_encode_twod_bytes(const osvgpu_twod_buffer *source,
    const osvgpu_twod_buffer *destination, uint64_t source_offset,
    uint64_t destination_offset, uint32_t bytes, uint32_t *push,
    size_t capacity, size_t *written)
{
    if (!written) return OSVGPU_ERR_ARGUMENT;
    *written = 0;
    if (!push || !source || !destination) return OSVGPU_ERR_ARGUMENT;
    if (!osvgpu_twod_buffer_valid(source) || !osvgpu_twod_buffer_valid(destination) ||
        !bytes || bytes > OSVGPU_TWOD_BYTE_COPY_MAX ||
        source_offset > source->allocation_bytes ||
        bytes > source->allocation_bytes - source_offset ||
        destination_offset > destination->allocation_bytes ||
        bytes > destination->allocation_bytes - destination_offset ||
        capacity < osvgpu_twod_bytes_dwords(bytes))
        return OSVGPU_ERR_RANGE;
    const uint64_t src = source->gpu_va + source_offset;
    const uint64_t dst = destination->gpu_va + destination_offset;
    if (src < dst + bytes && dst < src + bytes)
        return OSVGPU_ERR_RANGE;
    /* Build into private words: a refused request leaves `push` untouched.
     * NV902D Y8 format 0xf3 copies one byte per pixel; arbitrary byte
     * addresses become integer X coordinates. The second rectangle starts a
     * multiple of 128 bytes later, so it keeps both prefixes. */
    uint32_t words[OSVGPU_TWOD_BYTE_COPY_DWORDS];
    size_t total = 0;
    for (uint32_t done = 0; done < bytes;) {
        const uint32_t left = bytes - done;
        const uint32_t count = left > OSVGPU_TWOD_BYTE_RECT_MAX ?
            OSVGPU_TWOD_BYTE_RECT_MAX : left;
        uint32_t sx, dx;
        const osvgpu_twod_surface src_view =
            osvgpu_twod_byte_view(source, source_offset + done, count, &sx);
        const osvgpu_twod_surface dst_view =
            osvgpu_twod_byte_view(destination, destination_offset + done, count, &dx);
        size_t emitted = 0;
        const int result = osvgpu_encode_twod_rect_format(&src_view, &dst_view,
            sx, 0, dx, 0, count, 1, 0, words + total,
            OSVGPU_TWOD_BYTE_COPY_DWORDS - total, &emitted, 1u, NULL);
        if (result != OSVGPU_OK) return result;
        total += emitted;
        done += count;
    }
    memcpy(push, words, total * sizeof(*push));
    *written = total;
    return OSVGPU_OK;
}

int osvgpu_encode_alloc_nvenc_tsg(uint8_t *dst, size_t dst_bytes,
                                  const osvgpu_alloc_tsg *tsg, uint32_t sequence)
{
    uint8_t *payload;

    if (dst == NULL || tsg == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (tsg->h_client != 0xc1d00001u || tsg->h_parent != 0xc1d10001u ||
        tsg->h_object != OSVGPU_NVENC_TSG_H_OBJECT ||
        tsg->h_class != OSVGPU_KEPLER_CHANNEL_GROUP_A ||
        tsg->h_vaspace != OSVGPU_VAS_H_OBJECT)
        return OSVGPU_ERR_FORMAT;
    if (tsg->h_object_error != 0)
        return OSVGPU_ERR_RANGE;
    if (dst_bytes < OSVGPU_ALLOC_OBJECT_MESSAGE)
        return OSVGPU_ERR_RANGE;
    memset(dst, 0, OSVGPU_ALLOC_OBJECT_MESSAGE);
    osvgpu_header_write(dst, OSVGPU_FN_ALLOC_OBJECT,
                        OSVGPU_ALLOC_OBJECT_MESSAGE, sequence);
    payload = dst + OSVGPU_RPC_HEADER_BYTES;
    put_u32(payload + 0x00, tsg->h_client);
    put_u32(payload + 0x04, tsg->h_parent);
    put_u32(payload + 0x08, tsg->h_object);
    put_u32(payload + 0x0c, tsg->h_class);
    put_u32(payload + 0x10, OSVGPU_TSG_PARAM_LEN);
    put_u32(payload + 0x18, tsg->h_object_error);
    put_u32(payload + 0x1c, tsg->h_vaspace);
    put_u32(payload + 0x20, OSVGPU_ENGINE_TYPE_NVENC0);
    return OSVGPU_OK;
}

int osvgpu_encode_alloc_nvenc_channel(uint8_t *dst, size_t dst_bytes,
                                      const osvgpu_alloc_channel *channel,
                                      uint32_t sequence)
{
    uint8_t *payload;

    if (dst == NULL || channel == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (channel->h_client != 0xc1d00001u ||
        channel->h_parent != OSVGPU_NVENC_TSG_H_OBJECT ||
        channel->h_object != OSVGPU_NVENC_CHANNEL_H_OBJECT ||
        channel->h_class != OSVGPU_AMPERE_CHANNEL_GPFIFO_A ||
        channel->h_object_error != OSVGPU_NOTIFIER_H_CTX ||
        channel->h_context_share != 0 ||
        channel->h_userd != OSVGPU_NVENC_USERD_H_MEMORY ||
        channel->engine_type != OSVGPU_ENGINE_TYPE_NVENC0)
        return OSVGPU_ERR_FORMAT;
    if (channel->gp_fifo_offset == 0 ||
        (channel->gp_fifo_offset & (OSVGPU_PAGE_BYTES - 1u)) != 0 ||
        channel->gp_fifo_entries != OSVGPU_CHANNEL_ENTRIES ||
        channel->flags != OSVGPU_CHANNEL_FLAGS)
        return OSVGPU_ERR_RANGE;
    if (dst_bytes < OSVGPU_CHANNEL_MESSAGE)
        return OSVGPU_ERR_RANGE;
    memset(dst, 0, OSVGPU_CHANNEL_MESSAGE);
    osvgpu_header_write(dst, OSVGPU_FN_ALLOC_CHANNEL_DMA,
                        OSVGPU_CHANNEL_MESSAGE, sequence);
    payload = dst + OSVGPU_RPC_HEADER_BYTES;
    put_u32(payload + 0x00, channel->h_client);
    put_u32(payload + 0x04, channel->h_parent);
    put_u32(payload + 0x08, channel->h_object);
    put_u32(payload + 0x0c, channel->h_class);
    put_u32(payload + 0x18, channel->h_object_error);
    put_u64(payload + 0x20, channel->gp_fifo_offset);
    put_u32(payload + 0x28, channel->gp_fifo_entries);
    put_u32(payload + 0x2c, channel->flags);
    put_u32(payload + 0x30, channel->h_context_share);
    put_u32(payload + 0x38, channel->h_userd);
    put_u32(payload + 0x48, channel->engine_type);
    return OSVGPU_OK;
}

int osvgpu_encode_nvenc_schedule(uint8_t *dst, size_t dst_bytes,
                                 const osvgpu_schedule *sched, uint32_t sequence)
{
    uint8_t *payload;

    if (dst == NULL || sched == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (sched->h_client != 0xc1d00001u ||
        sched->h_object != OSVGPU_NVENC_CHANNEL_H_OBJECT ||
        sched->cmd != OSVGPU_CTRL_CMD_GPFIFO_SCHEDULE || sched->b_enable > 1u)
        return OSVGPU_ERR_FORMAT;
    if (dst_bytes < OSVGPU_SCHEDULE_MESSAGE)
        return OSVGPU_ERR_RANGE;
    memset(dst, 0, OSVGPU_SCHEDULE_MESSAGE);
    osvgpu_header_write(dst, OSVGPU_FN_CTRL_GPFIFO_SCHEDULE,
                        OSVGPU_SCHEDULE_MESSAGE, sequence);
    payload = dst + OSVGPU_RPC_HEADER_BYTES;
    put_u32(payload + 0x00, sched->h_client);
    put_u32(payload + 0x04, sched->h_object);
    put_u32(payload + 0x08, sched->cmd);
    payload[0x0c] = (uint8_t)sched->b_enable;
    return OSVGPU_OK;
}

int osvgpu_encode_nvenc_work_token(uint8_t *dst, size_t dst_bytes,
                                   const osvgpu_work_token *token, uint32_t sequence)
{
    uint8_t *payload;

    if (dst == NULL || token == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (token->h_client != 0xc1d00001u ||
        token->h_object != OSVGPU_NVENC_CHANNEL_H_OBJECT)
        return OSVGPU_ERR_FORMAT;
    if (dst_bytes < OSVGPU_TOKEN_MESSAGE)
        return OSVGPU_ERR_RANGE;
    memset(dst, 0, OSVGPU_TOKEN_MESSAGE);
    osvgpu_header_write(dst, OSVGPU_FN_CTRL_GET_WORK_SUBMIT_TOKEN,
                        OSVGPU_TOKEN_MESSAGE, sequence);
    payload = dst + OSVGPU_RPC_HEADER_BYTES;
    put_u32(payload + 0x00, token->h_client);
    put_u32(payload + 0x04, token->h_object);
    return OSVGPU_OK;
}

int osvgpu_encode_alloc_nvenc(uint8_t *dst, size_t dst_bytes,
                              const osvgpu_alloc_nvenc *nvenc, uint32_t sequence)
{
    uint8_t *payload;

    if (dst == NULL || nvenc == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (nvenc->h_client != 0xc1d00001u ||
        nvenc->h_parent != OSVGPU_NVENC_CHANNEL_H_OBJECT ||
        nvenc->h_object != OSVGPU_NVENC_H_OBJECT ||
        nvenc->h_class != OSVGPU_NVC9B7_VIDEO_ENCODER ||
        nvenc->size != OSVGPU_NVENC_PARAM_LEN ||
        nvenc->prohibit_multiple_instances > 1u || nvenc->engine_instance != 0)
        return OSVGPU_ERR_FORMAT;
    if (dst_bytes < OSVGPU_ALLOC_OBJECT_MESSAGE)
        return OSVGPU_ERR_RANGE;
    memset(dst, 0, OSVGPU_ALLOC_OBJECT_MESSAGE);
    osvgpu_header_write(dst, OSVGPU_FN_ALLOC_OBJECT,
                        OSVGPU_ALLOC_OBJECT_MESSAGE, sequence);
    payload = dst + OSVGPU_RPC_HEADER_BYTES;
    put_u32(payload + 0x00, nvenc->h_client);
    put_u32(payload + 0x04, nvenc->h_parent);
    put_u32(payload + 0x08, nvenc->h_object);
    put_u32(payload + 0x0c, nvenc->h_class);
    put_u32(payload + 0x10, OSVGPU_NVENC_PARAM_LEN);
    put_u32(payload + 0x18, nvenc->size);
    put_u32(payload + 0x1c, nvenc->prohibit_multiple_instances);
    put_u32(payload + 0x20, nvenc->engine_instance);
    return OSVGPU_OK;
}

int osvgpu_encode_nvenc_probe(uint32_t push[OSVGPU_NVENC_PROBE_DWORDS],
                              uint32_t gp[2], uint64_t push_gpu_va)
{
    if (push == NULL || gp == NULL)
        return OSVGPU_ERR_ARGUMENT;
    if (push_gpu_va == 0 || (push_gpu_va & (OSVGPU_PAGE_BYTES - 1u)) != 0)
        return OSVGPU_ERR_RANGE;
    push[0] = OSVGPU_HOST_SEMA_HDR;
    push[1] = (uint32_t)(push_gpu_va >> 32);
    push[2] = (uint32_t)push_gpu_va + OSVGPU_NVENC_PROBE_SEMA0_OFF;
    push[3] = OSVGPU_NVENC_PROBE_SEMA0;
    push[4] = OSVGPU_HOST_SEMA_D;
    push[5] = OSVGPU_NVENC_SET_OBJECT_HDR;
    push[6] = OSVGPU_NVC9B7_VIDEO_ENCODER;
    push[7] = OSVGPU_HOST_SEMA_HDR;
    push[8] = (uint32_t)(push_gpu_va >> 32);
    push[9] = (uint32_t)push_gpu_va + OSVGPU_NVENC_PROBE_SEMA1_OFF;
    push[10] = OSVGPU_NVENC_PROBE_SEMA1;
    push[11] = OSVGPU_HOST_SEMA_D;
    return osvgpu_encode_gpfifo_entry(push_gpu_va, OSVGPU_NVENC_PROBE_DWORDS, gp);
}
