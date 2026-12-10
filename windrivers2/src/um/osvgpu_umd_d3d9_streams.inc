/* Each declaration element is copied from its own stream into the existing
 * per-draw vertex uploader. Instance frequencies advance independently of VB indices. */
static HRESULT APIENTRY set_stream_freq(HANDLE handle,const D3DDDIARG_SETSTREAMSOURCEFREQ *args)
{
    osvgpu_d3d9_device *dev=handle;
    if (!dev || !args || args->Stream>=ARRAYSIZE(dev->frequency)) return E_INVALIDARG;
    UINT flags=args->Divider & 0xc0000000u, rate=args->Divider & 0x3fffffffu;
    if (!rate || flags==0xc0000000u || (!args->Stream && flags==D3DSTREAMSOURCE_INSTANCEDATA) ||
        (args->Stream && flags==D3DSTREAMSOURCE_INDEXEDDATA)) return E_INVALIDARG;
    dev->frequency[args->Stream]=args->Divider;
    return S_OK;
}

static HRESULT draw_vertices(osvgpu_d3d9_device *dev,D3DPRIMITIVETYPE type,UINT primitives,
                             INT64 vertex_zero,const BYTE *indices,UINT index_size,INT64 base_index)
{
    osvgpu_d3d9_decl *decl=dev->decl;
    BOOL gather=dev->frequency[0]>1;
    for (UINT i=0;decl && i<decl->count;++i) gather |= decl->elements[i].Stream!=0;
    if (!gather || !decl || !primitives)
        return draw_single(dev,type,primitives,vertex_zero,indices,index_size);
    UINT count=d3d9_expanded_count(type,primitives);
    if (!count) return D3DERR_NOTAVAILABLE;
    if (type==D3DPT_TRIANGLEFAN) count=primitives+2;
    const UINT repeats=dev->frequency[0]&D3DSTREAMSOURCE_INDEXEDDATA ?
        dev->frequency[0]&0x3fffffffu : 1;
    if ((dev->frequency[0]&D3DSTREAMSOURCE_INDEXEDDATA) && !indices) return E_INVALIDARG;
    UINT low=UINT_MAX,high=0;
    for (UINT i=0;i<count;++i) {
        UINT idx=vertex_index(indices,index_size,i);
        low=min(low,idx); high=max(high,idx);
    }
    stream_field fields[MAXD3DDECLLENGTH];
    UINT packed_stride=0;
    for (UINT i=0;i<decl->count;++i) {
        const D3DDDIVERTEXELEMENT *e=&decl->elements[i];
        if (e->Stream>=ARRAYSIZE(dev->frequency) ||
            (e->Type>D3DDECLTYPE_FLOAT4 && e->Type!=D3DDECLTYPE_D3DCOLOR)) return D3DERR_NOTAVAILABLE;
        stream_field *f=&fields[i];
        f->size=e->Type==D3DDECLTYPE_D3DCOLOR ? 4 : (e->Type+1u)*4;
        f->frequency=dev->frequency[e->Stream];
        f->packed_offset=packed_stride;
        packed_stride+=f->size;
        if (!e->Stream) {
            f->data=stream_bytes(dev,&f->bytes);
            f->stride=dev->stream_stride;
            f->base=vertex_zero+dev->stream_offset+e->Offset;
        } else {
            const osvgpu_d3d9_stream *s=&dev->extra_streams[e->Stream-1];
            const osvgpu_d3d9_resource *vb=find_resource(dev,s->buffer);
            f->data=s->user ? s->user : vb ? vb->pixels : NULL;
            f->bytes=s->user ? UINTPTR_MAX-(UINT_PTR)s->user : vb ? vb->width : 0;
            f->stride=s->stride;
            f->base=(INT64)s->offset+e->Offset;
            if (!(f->frequency&D3DSTREAMSOURCE_INSTANCEDATA)) f->base+=base_index*s->stride;
            else if (!(dev->frequency[0]&D3DSTREAMSOURCE_INDEXEDDATA)) return E_INVALIDARG;
        }
        UINT64 checked;
        if (!f->data || (f->stride && (UINT)e->Offset+f->size>f->stride) ||
            !stream_byte_offset(f,low,0,&checked) || !stream_byte_offset(f,high,repeats-1,&checked))
            return E_INVALIDARG;
    }
    const SIZE_T decl_size=sizeof(*decl)+decl->count*sizeof(*decl->elements);
    osvgpu_d3d9_decl *flat=HeapAlloc(GetProcessHeap(),0,decl_size+(SIZE_T)count*packed_stride);
    if (!flat) return E_OUTOFMEMORY;
    memcpy(flat,decl,decl_size);
    BYTE *data=(BYTE *)flat+decl_size;
    for (UINT i=0;i<decl->count;++i) {
        flat->elements[i].Stream=0;
        flat->elements[i].Offset=(USHORT)fields[i].packed_offset;
    }
    const BYTE *user=dev->user_stream;
    UINT stride=dev->stream_stride,offset=dev->stream_offset;
    dev->decl=flat; dev->user_stream=data; dev->stream_stride=packed_stride; dev->stream_offset=0;
    HRESULT hr=S_OK;
    for (UINT instance=0;instance<repeats && SUCCEEDED(hr);++instance) {
        for (UINT v=0;v<count && SUCCEEDED(hr);++v) {
            const UINT idx=vertex_index(indices,index_size,v);
            for (UINT i=0;i<decl->count;++i) {
                UINT64 at;
                if (!stream_byte_offset(&fields[i],idx,instance,&at)) {hr=E_INVALIDARG;break;}
                memcpy(data+(SIZE_T)v*packed_stride+fields[i].packed_offset,fields[i].data+at,fields[i].size);
            }
        }
        if (SUCCEEDED(hr)) hr=draw_single(dev,type,primitives,0,NULL,0);
    }
    dev->decl=decl; dev->user_stream=user; dev->stream_offset=offset; dev->stream_stride=stride;
    HeapFree(GetProcessHeap(),0,flat);
    return hr;
}
