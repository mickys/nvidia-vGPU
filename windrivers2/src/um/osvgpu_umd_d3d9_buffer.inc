/* The CPU-side vertices/indices are consumed during Draw. The resource and
 * its bytes have one lifetime and are freed together by free_resource. */
static HRESULT create_dynamic_buffer(osvgpu_d3d9_device *dev,D3DDDIARG_CREATERESOURCE *args,
                                     UINT size)
{
    if (!size || size>OSVGPU_RESOURCE_MAX_BYTES) return E_INVALIDARG;
    osvgpu_d3d9_resource *res=HeapAlloc(GetProcessHeap(),HEAP_ZERO_MEMORY,sizeof(*res)+size);
    if (!res) return E_OUTOFMEMORY;
    res->pixels=(BYTE *)(res+1);
    res->buffer=TRUE;
    res->width=res->pitch=res->slice_pitch=size;
    res->levels=res->height=res->depth=res->bytes_per_element=1;
    res->format=args->Format;
    res->runtime_resource=args->hResource;
    res->next=dev->resources;
    dev->resources=res;
    args->hResource=res;
    return S_OK;
}
