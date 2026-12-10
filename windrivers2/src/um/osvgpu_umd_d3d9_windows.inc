/* Number of vertices after expanding a triangle fan. A wire draw reads
 * only the portion that fits in the reusable vertex upload allocation. */
static UINT d3d9_expanded_count(D3DPRIMITIVETYPE type, UINT primitives)
{
    if (!primitives || primitives > 65535) return 0;
    switch (type) {
    case D3DPT_POINTLIST: return primitives;
    case D3DPT_LINELIST: return primitives * 2;
    case D3DPT_LINESTRIP: return primitives + 1;
    case D3DPT_TRIANGLELIST:
    case D3DPT_TRIANGLEFAN: return primitives * 3;
    case D3DPT_TRIANGLESTRIP: return primitives + 2;
    default: return 0;
    }
}

static UINT d3d9_window_size(D3DPRIMITIVETYPE type, UINT remaining, UINT capacity, UINT *shared)
{
    const UINT unit = type == D3DPT_TRIANGLELIST || type == D3DPT_TRIANGLEFAN ? 3 :
        type == D3DPT_LINELIST || type == D3DPT_TRIANGLESTRIP ? 2 : 1;
    *shared = type == D3DPT_TRIANGLESTRIP ? 2 : type == D3DPT_LINESTRIP ? 1 : 0;
    const UINT limit = capacity - capacity % unit;
    return limit <= *shared ? 0 : remaining < limit ? remaining : limit;
}

static BOOL vertex_offset(INT64 first, UINT index, UINT stride, UINT used,
                          UINT64 bytes, UINT64 *offset)
{
    UINT64 at = (UINT64)index * stride;
    if (first < 0) {
        UINT64 back = 0u - (UINT64)first;
        if (at < back) return FALSE;
        at -= back;
    } else {
        if ((UINT64)first > bytes || at > bytes - (UINT64)first) return FALSE;
        at += (UINT64)first;
    }
    if (at > bytes || used > bytes - at) return FALSE;
    *offset = at;
    return TRUE;
}

typedef struct stream_field {
    const BYTE *data;
    UINT64 bytes;
    INT64 base;
    UINT stride, size, frequency, packed_offset;
} stream_field;

static BOOL stream_byte_offset(const stream_field *field,UINT index,UINT instance,UINT64 *offset)
{
    UINT rate=field->frequency;
    if (rate&D3DSTREAMSOURCE_INSTANCEDATA) index=instance/(rate&0x3fffffffu);
    else if (rate && !(rate&D3DSTREAMSOURCE_INDEXEDDATA)) index/=rate;
    return vertex_offset(field->base,index,field->stride,field->size,field->bytes,offset);
}
