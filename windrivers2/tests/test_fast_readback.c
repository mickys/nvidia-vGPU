/* SPDX-License-Identifier: MIT */
/* CPU mock of the production UMD. Count actual staging writes and callbacks.
 * The mock scheduler holds accepted work until a synchronized LockCb. */
#include <stdint.h>
#include <string.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

enum { width=1920, height=1080, src_pitch=width*4, dst_pitch=src_pitch+128 };
static unsigned char source[src_pitch*height], staging[dst_pitch*height];
static size_t cpu_bytes, cpu_copies;
static void *count_copy(void *dst, const void *src, size_t bytes)
{
    uintptr_t offset=(uintptr_t)dst-(uintptr_t)staging;
    if (offset<sizeof(staging)) {
        assert(bytes<=sizeof(staging)-offset);
        cpu_bytes+=bytes;
        ++cpu_copies;
    }
    return memcpy(dst,src,bytes);
}
#define memcpy count_copy
#include "../src/um/osvgpu_umd_stub.c"
#undef memcpy

static osvgpu_wddm_color_copy command;
static D3DDDI_ALLOCATIONLIST list[2];
static unsigned renders, locks, unlocks, escapes, gpu_bytes, command_bytes, map_fence_waits;
static BOOL pending, reject, tiled, rgba_order;

static unsigned pixel(unsigned x, unsigned y)
{
    return 0x81000000u | ((x & 255) << 16) | ((y & 255) << 8) | ((x ^ y) & 255);
}
static unsigned src_offset(unsigned x, unsigned y)
{
    unsigned b=x*4;
    if (!tiled) return y*src_pitch+b;
    return y/8*(8*src_pitch)+b/64*512+(b&32)*8+(b&16)*4+(y&4)*32+(y&3)*16+(b&15);
}
static HRESULT APIENTRY render(HANDLE device, D3DDDICB_RENDER *r)
{
    (void)device;
    assert(!pending && r->CommandLength==sizeof(command) && r->NumAllocations==2);
    assert(command.operation==OSVGPU_WDDM_COMMAND_COPY_COLOR);
    assert(list[0].hAllocation==1 && !list[0].WriteOperation);
    assert(list[1].hAllocation==2 && list[1].WriteOperation);
    const osvgpu_twod_surface src = {0x1000000, src_pitch, width, height,
                                   rgba_order, tiled, sizeof(source)};
    const osvgpu_twod_surface dst = {0x2000000, dst_pitch, width, height,
                                   rgba_order, 0, sizeof(staging)};
    uint32_t push[128];
    size_t words = 0;
    assert(osvgpu_encode_twod_rect(&src, &dst, command.source_x, command.source_y,
        command.destination_x, command.destination_y, command.width, command.height,
        0, push, ARRAYSIZE(push), &words) == OSVGPU_OK && words);
    ++renders;
    command_bytes+=r->CommandLength;
    if (reject) return E_INVALIDARG;
    pending=TRUE;
    return S_OK;
}
static void complete(void)
{
    assert(pending);
    for (unsigned y=0;y<command.height;++y)
        for (unsigned x=0;x<command.width;++x)
            memcpy(staging+(command.destination_y+y)*dst_pitch+(command.destination_x+x)*4,
                   source+src_offset(command.source_x+x,command.source_y+y),4);
    gpu_bytes+=command.width*command.height*4;
    pending=FALSE;
}
static HRESULT APIENTRY lock(HANDLE device, D3DDDICB_LOCK *l)
{
    (void)device;
    ++locks;
    assert(l->Flags.LockEntire && (l->hAllocation==1 || l->hAllocation==2));
    if (pending && l->Flags.DonotWait) return D3DDDIERR_WASSTILLDRAWING;
    if (pending) {
        if (l->hAllocation == 2) {
            assert(l->Flags.ReadOnly && !l->Flags.IgnoreSync);
            ++map_fence_waits;
        }
        complete();
    }
    l->pData=l->hAllocation==1?source:staging;
    return S_OK;
}
static HRESULT APIENTRY unlock(HANDLE device, const D3DDDICB_UNLOCK *u)
{
    (void)device;
    assert(u->NumAllocations && u->NumAllocations<=2);
    ++unlocks;
    return S_OK;
}
static HRESULT APIENTRY escape(HANDLE d,const D3DDDICB_ESCAPE *e)
{
    (void)d; (void)e; ++escapes; return E_FAIL;
}
static int compare_ms(const void *a, const void *b)
{
    const double lhs=*(const double *)a, rhs=*(const double *)b;
    return (lhs>rhs)-(lhs<rhs);
}

static void exercise(BOOL block_linear, UINT format, BOOL region, BOOL reject_copy)
{
    D3DDDI_DEVICECALLBACKS cb={.pfnRenderCb=render,.pfnLockCb=lock,.pfnUnlockCb=unlock,.pfnEscapeCb=escape};
    static osvgpu_umd_adapter adapter;
    adapter.adapter_info.features3=OSVGPU_UMD_FEATURE3_LINEAR_COLOR_COPY;
    osvgpu_umd_device d={.magic=OSVGPU_UMD_DEVICE_HANDLE_MAGIC,.adapter=&adapter,.callbacks=&cb,
        .direct_upload=TRUE,.gpu_color_copy=TRUE,.context_created=TRUE,.context=(HANDLE)3,
        .command_buffer=&command,.command_buffer_size=sizeof(command),.allocation_list=list,.allocation_list_size=2};
    osvgpu_umd_resource src={.magic=OSVGPU_UMD_RESOURCE_HANDLE_MAGIC,.device=&d,.allocated=TRUE,
        .gpu_referenced=TRUE,.resident=TRUE,.allocation=1,.usage=D3D10_DDI_USAGE_DEFAULT,
        .desc={.format=format,.width=width,.height=height,.pitch=src_pitch,.allocation_bytes=sizeof(source)}};
    osvgpu_umd_resource dst=src;
    dst.usage=D3D10_DDI_USAGE_STAGING; dst.map_flags=D3D10_DDI_CPU_ACCESS_READ;
    dst.pixels=staging; dst.gpu_referenced=FALSE; dst.allocation=2;
    dst.desc.pitch=dst_pitch; dst.desc.allocation_bytes=sizeof(staging);
    tiled=block_linear; reject=reject_copy; rgba_order=format==DXGI_FORMAT_R8G8B8A8_UNORM;
    if (tiled) {
        src.desc.flags=OSVGPU_UMD_RESOURCE_TILED_MIPS | (1u<<OSVGPU_UMD_RESOURCE_MIP_SHIFT);
        src.pixels=source;
    } else src.pitch_origin=OSVGPU_PITCH_OPEN_STANDARD;
    memset(staging,0x55,sizeof(staging));
    for (unsigned y=0;y<height;++y)
        for (unsigned x=0;x<width;++x) {
            unsigned v=pixel(x,y); memcpy(source+src_offset(x,y),&v,4);
        }

    renders=locks=unlocks=escapes=gpu_bytes=command_bytes=0;
    cpu_bytes=cpu_copies=0;
    const unsigned sx=region?7:0,sy=region?5:0,dx=region?13:0,dy=region?2:0;
    const unsigned w=region?151:width,h=region?37:height;
    D3D10DDI_HDEVICE device={&d};
    D3D10DDI_HRESOURCE sh={&src}, dh={&dst};
    D3D10_DDI_BOX box={(INT)sx,(INT)sy,0,(INT)(sx+w),(INT)(sy+h),1};
    LARGE_INTEGER start,end,freq;
    QueryPerformanceFrequency(&freq); QueryPerformanceCounter(&start);
    if (region) osvgpu_copy_region(device,dh,0,dx,dy,0,sh,0,&box);
    else osvgpu_copy_resource(device,dh,sh);
    QueryPerformanceCounter(&end);
    assert(d.last_error==S_OK && !d.render_pending && !escapes);
    const BOOL queued=OSVGPU_INTERNAL_FAST_READBACK && !reject;
    assert(pending==queued && renders==OSVGPU_INTERNAL_FAST_READBACK);
    assert(cpu_bytes==(queued?0u:w*h*4u));
    assert(!queued || (!locks && !unlocks && !cpu_copies && dst.gpu_referenced));
    if (!queued && !region) assert(cpu_copies==(tiled?w*h/4:h));
    if (!region && !reject)
        printf("1080p %s switch=%d CopyResource: render=%u command_bytes=%u escapes=%u "
            "locks=%u unlocks=%u cpu_copies=%zu cpu_bytes=%zu mock_ms=%.3f\n",
            tiled?"tiled":"linear",OSVGPU_INTERNAL_FAST_READBACK,renders,command_bytes,
            escapes,locks,unlocks,cpu_copies,cpu_bytes,1000.0*(end.QuadPart-start.QuadPart)/freq.QuadPart);
    D3D10DDI_MAPPED_SUBRESOURCE m={0};
    const unsigned waits_before = map_fence_waits;
    if (queued) {
        assert(command.source_x == sx && command.source_y == sy &&
            command.destination_x == dx && command.destination_y == dy &&
            command.width == w && command.height == h);
        osvgpu_resource_map(device,dh,0,D3D10_DDI_MAP_READ,D3D10_DDI_MAP_FLAG_DONOTWAIT,&m);
        assert(d.last_error==DXGI_DDI_ERR_WASSTILLDRAWING && !m.pData && pending &&
            map_fence_waits == waits_before);
    }
    /* A later CPU write to the source waits on the queued read. This
     * distinguishes a submitted snapshot from deferring the copy until Map. */
    if (!region && rgba_order) {
        D3DDDICB_LOCK writer={.hAllocation=1};
        writer.Flags.LockEntire=TRUE; writer.Flags.WriteOnly=TRUE;
        assert(lock(NULL,&writer)==S_OK);
        memset(writer.pData,0,sizeof(source));
        D3DDDICB_UNLOCK release={.NumAllocations=1,.phAllocations=&writer.hAllocation};
        assert(unlock(NULL,&release)==S_OK);
    }
    osvgpu_resource_map(device,dh,0,D3D10_DDI_MAP_READ,0,&m);
    assert(d.last_error==S_OK && m.pData==staging && m.RowPitch==dst_pitch && !pending);
    assert(map_fence_waits == waits_before + (queued && (region || !rgba_order)));
    for (unsigned y=0;y<height;++y) {
        const unsigned char *row=(const unsigned char *)m.pData+y*m.RowPitch;
        for (unsigned x=0;x<dst_pitch/4;++x) {
            unsigned v; memcpy(&v,row+x*4,4);
            unsigned expected=x>=dx && x<dx+w && y>=dy && y<dy+h?pixel(sx+x-dx,sy+y-dy):0x55555555;
            assert(v==expected);
        }
    }
    assert(gpu_bytes==(queued?w*h*4:0) && !escapes);
    osvgpu_resource_unmap(device,dh,0);
    assert(d.last_error==S_OK && !dst.mapped);
    if (region || reject || rgba_order) return;

    /* Simulate a moved window and a dirty redraw of the vacated strip.
     * The acquired image already contains that composition. Copy explicit
     * damage from the current image into retained staging and verify every
     * pixel, including the dirty region overlapping the move destination. */
    for (unsigned y=0;y<height;++y)
        for (unsigned x=0;x<width;++x) {
            unsigned original=pixel(x,y);
            memcpy(staging+y*dst_pitch+x*4,&original,4);
            if (y>=91 && y<117 && x>=17 && x<38)
                original=0xff112233;
            else if (y>=91 && y<117 && x>=38 && x<80)
                original=pixel(x-19,y);
            memcpy(source+src_offset(x,y),&original,4);
        }
    const D3D10_DDI_BOX move_destination={36,91,0,80,117,1};
    const D3D10_DDI_BOX dirty={17,91,0,38,117,1};
    osvgpu_copy_region(device,dh,0,36,91,0,sh,0,&move_destination);
    assert(d.last_error==S_OK);
    /* In this callback double the queued command consumes its buffer at
     * the frame boundary before the next region is submitted. */
    if (pending) complete();
    osvgpu_copy_region(device,dh,0,17,91,0,sh,0,&dirty);
    assert(d.last_error==S_OK);
    osvgpu_resource_map(device,dh,0,D3D10_DDI_MAP_READ,0,&m);
    assert(d.last_error==S_OK && m.pData==staging);
    for (unsigned y=0;y<height;++y)
        for (unsigned x=0;x<width;++x) {
            unsigned expected=pixel(x,y), value;
            if (y>=91 && y<117 && x>=17 && x<38)
                expected=0xff112233;
            else if (y>=91 && y<117 && x>=38 && x<80)
                expected=pixel(x-19,y);
            memcpy(&value,staging+y*dst_pitch+x*4,4);
            assert(value==expected);
        }
    osvgpu_resource_unmap(device,dh,0);

    enum { samples=21 };
    double copies[samples], totals[samples];
    for (unsigned sample=0;sample<samples;++sample) {
        LARGE_INTEGER copied, mapped;
        QueryPerformanceCounter(&start);
        osvgpu_copy_resource(device,dh,sh);
        QueryPerformanceCounter(&copied);
        assert(d.last_error==S_OK);
        osvgpu_resource_map(device,dh,0,D3D10_DDI_MAP_READ,0,&m);
        QueryPerformanceCounter(&mapped);
        assert(d.last_error==S_OK && m.pData==staging);
        osvgpu_resource_unmap(device,dh,0);
        copies[sample]=1000.0*(copied.QuadPart-start.QuadPart)/freq.QuadPart;
        totals[sample]=1000.0*(mapped.QuadPart-start.QuadPart)/freq.QuadPart;
    }
    qsort(copies,samples,sizeof(copies[0]),compare_ms);
    qsort(totals,samples,sizeof(totals[0]),compare_ms);
    printf("TIMING 1080p %s switch=%d n=%d copy_p50_ms=%.4f copy_map_p50_ms=%.4f\n",
        tiled?"tiled":"linear",OSVGPU_INTERNAL_FAST_READBACK,samples,
        copies[samples/2],totals[samples/2]);
}
int main(void)
{
    for (unsigned layout=0;layout<2;++layout)
        for (unsigned box=0;box<2;++box) {
            exercise(layout,DXGI_FORMAT_B8G8R8A8_UNORM,box,FALSE);
            exercise(layout,DXGI_FORMAT_R8G8B8A8_UNORM,box,FALSE);
        }
    exercise(FALSE,DXGI_FORMAT_B8G8R8A8_UNORM,TRUE,TRUE);
    puts("PASS staging pixels, independent pitches, subrectangle, move and dirty pixels, Map fence wait, queue order and rejected packet");
    return 0;
}
