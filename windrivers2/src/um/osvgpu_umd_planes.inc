/* Synchronized CPU operations on the same allocation that the draws target. */
static HRESULT osvgpu_plane_access(osvgpu_umd_resource *r, BOOL read, D3DDDICB_LOCK *lock)
{
    lock->hAllocation = r->allocation;
    lock->Flags.LockEntire = TRUE;
    lock->Flags.ReadOnly = read;
    lock->Flags.WriteOnly = !read;
    HRESULT hr = r->device->callbacks->pfnLockCb(r->device->runtime_device.handle, lock);
    if (FAILED(hr)) lock->hAllocation = 0;
    return SUCCEEDED(hr) && !lock->pData ? E_FAIL : hr;
}

static HRESULT osvgpu_plane_release(osvgpu_umd_device *d, D3DDDICB_LOCK *lock, HRESULT hr)
{
    if (!lock->hAllocation) return hr;
    D3DDDICB_UNLOCK unlock = {1, &lock->hAllocation};
    HRESULT released = d->callbacks->pfnUnlockCb(d->runtime_device.handle, &unlock);
    return FAILED(hr) ? hr : released;
}

static HRESULT osvgpu_plane_copy(osvgpu_umd_device *d, osvgpu_umd_resource *dst, osvgpu_umd_resource *src)
{
    if (!d || !src || !dst || src->device != d || dst->device != d || !src->allocated ||
        !dst->allocated || src->mapped || dst->mapped || src == dst || src->format != dst->format ||
        src->desc.width != dst->desc.width || src->desc.height != dst->desc.height ||
        src->desc.pitch != dst->desc.pitch || src->desc.allocation_bytes != dst->desc.allocation_bytes)
        return E_INVALIDARG;
    D3DDDICB_LOCK in = {0}, out = {0};
    HRESULT hr = osvgpu_submit_pending_render(d);
    if (SUCCEEDED(hr)) hr = osvgpu_plane_access(src, TRUE, &in);
    if (SUCCEEDED(hr)) hr = osvgpu_plane_access(dst, FALSE, &out);
    if (SUCCEEDED(hr)) memcpy(out.pData, in.pData, src->desc.allocation_bytes);
    hr = osvgpu_plane_release(d, &out, hr);
    return osvgpu_plane_release(d, &in, hr);
}

static HRESULT osvgpu_plane_clear(osvgpu_umd_rtv *v, const FLOAT color[4])
{
    osvgpu_umd_resource *r = v->resource;
    struct osvgpu_plane_span plane;
    if (!osvgpu_plane_span(r->format,v->format,r->desc.width,r->desc.height,&plane) ||
        plane.pitch != r->desc.pitch || plane.total != r->desc.allocation_bytes) return E_INVALIDARG;
    const UINT components = v->format == DXGI_FORMAT_R8G8B8A8_UINT ? 4u :
        1u + (v->format == DXGI_FORMAT_R8G8_UNORM || v->format == DXGI_FORMAT_R16G16_UNORM);
    const UINT pixel_bytes = osvgpu_plane_bpp(v->format), channel_bytes = pixel_bytes / components;
    BYTE pixel[4] = {0};
    if (v->format == DXGI_FORMAT_R10G10B10A2_UINT) {
        UINT packed = 0;
        for (UINT c = 0; c < 4; ++c) {
            const double max_code = c == 3 ? 3 : 1023;
            const UINT code = color[c] > 0 ? (UINT)min((double)color[c], max_code) : 0;
            packed |= code << (c * 10);
        }
        memcpy(pixel, &packed, sizeof(packed));
    } else {
        const BOOL integer = v->format == DXGI_FORMAT_R8G8B8A8_UINT ||
            v->format == DXGI_FORMAT_R16_UINT;
        const double max_code = channel_bytes == 1 ? 255 : 65535;
        for (UINT c = 0; c < components; ++c) {
            const double f = color[c] > 0 ? min((double)color[c], integer ? max_code : 1.0) : 0.0;
            const UINT code = integer ? (UINT)f : (UINT)(f * max_code + 0.5);
            memcpy(pixel + c * channel_bytes, &code, channel_bytes);
        }
    }
    D3DDDICB_LOCK lock = {0};
    HRESULT hr = osvgpu_submit_pending_render(r->device);
    if (SUCCEEDED(hr)) hr = osvgpu_plane_access(r,FALSE,&lock);
    if (SUCCEEDED(hr)) {
        for (UINT y=0; y<plane.height; ++y) {
            BYTE *row = (BYTE *)lock.pData + plane.offset + (SIZE_T)y * plane.pitch;
            for (UINT x=0; x<plane.width; ++x) memcpy(row+x*pixel_bytes,pixel,pixel_bytes);
        }
    }
    return osvgpu_plane_release(r->device,&lock,hr);
}
