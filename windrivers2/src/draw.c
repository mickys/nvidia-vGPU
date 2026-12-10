#include <stdbool.h>
#include "osvgpu/texture.h"
#include "osvgpu/draw.h"
#include "osvgpu/draw_batch.h"
#include "osvgpu/wire.h"
#include "osvgpu/shader.h"
#include "osvgpu/spirv_graphics.h"
#include "osvgpu/mip_layout.h"
#include "osvgpu_tessellation_draw.h"
#include "osvgpu_rgba8_4x_resolve.h"

static int reject(uint32_t *reason,uint32_t stage,int status)
{ if(reason)*reason=stage; return status; }
static int zero(const void *memory,size_t bytes)
{
    const unsigned char *p=memory;
    while(bytes--)if(*p++)return 0;
    return 1;
}
uint32_t osvgpu_vertex_format_bytes(uint32_t format)
{
    switch(format){
    case 2: case 3: case 4: return 16; /* R32G32B32A32 */
    case 6: case 7: case 8: return 12; /* R32G32B32 */
    case OSVGPU_DXGI_FORMAT_RGBA16_FLOAT: return 8;
    case 11: case 12: case 13: case 14: return 8; /* R16G16B16A16 */
    case 16: case 17: case 18: return 8; /* R32G32 */
    case OSVGPU_DXGI_FORMAT_RGB10A2_UNORM:
    case 25: case 26: /* R10G10B10A2_UINT, R11G11B10_FLOAT */
    case 34: case 35: case 36: case 37: case 38: /* R16G16 */
    case 28: case 30: case 31: case 32: case 41: case 42: case 43: return 4;
    case 87: case 88: return 4; /* B8G8R8A8, B8G8R8X8 */
    case 49: case 50: case 51: case 52: /* R8G8 */
    case 54: case 56: case 57: case 58: case 59: return 2; /* R16 */
    case 61: case 62: case 63: case 64: return 1; /* R8 */
    default:return 0;
    }
}
static int mapped(const struct osvgpu_draw_allocation *a)
{
    return a->gpu_va && a->gpu_va%4096==0 && a->bytes && a->bytes%4096==0 &&
        a->gpu_va<OSVGPU_GPFIFO_GPU_VA_LIMIT && a->bytes<=OSVGPU_GPFIFO_GPU_VA_LIMIT-a->gpu_va;
}
static int spirv_optimal_rgba8_target(const struct osvgpu_draw_allocation *a)
{
    return OSVGPU_SPIRV_OPTIMAL_RGBA8_TARGET_ENABLED &&
        a->flags == (OSVGPU_UMD_RESOURCE_TILED_MIPS | (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT)) &&
        OSVGPU_ESCAPE_FORMAT_IS_RGBA8(osvgpu_rgba8_storage_format(a->format));
}

static osvgpu_typed_color_target spirv_typed_target(const struct osvgpu_draw_allocation *a)
{
    if (a->flags != (OSVGPU_UMD_RESOURCE_TILED_MIPS | (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT)))
        return (osvgpu_typed_color_target){0, 0, 0};
#if OSVGPU_INTERNAL_D3D12
    if (a->format == OSVGPU_STORAGE_FORMAT_R32_FLOAT_TARGET)
        return osvgpu_color_target_32bit(a->format);
    if (a->format == OSVGPU_DXGI_FORMAT_RGBA16_FLOAT)
        return osvgpu_color_target_16bit(a->format);
#endif
    const osvgpu_typed_color_target typed = OSVGPU_SPIRV_OPTIMAL_16BIT_TARGET_ENABLED ?
        osvgpu_color_target_16bit(a->format) : (osvgpu_typed_color_target){0, 0, 0};
    if (typed.method) return typed;
    const osvgpu_typed_color_target wide = OSVGPU_SPIRV_OPTIMAL_32BIT_TARGET_ENABLED ?
        osvgpu_color_target_32bit(a->format) : (osvgpu_typed_color_target){0, 0, 0};
    return wide.method || !OSVGPU_SPIRV_OPTIMAL_PACKED_TARGET_ENABLED ?
        wide : osvgpu_color_target_packed(a->format);
}

static int spirv_optimal_color_target(const struct osvgpu_draw_allocation *a)
{
    return spirv_optimal_rgba8_target(a) || spirv_typed_target(a).method;
}

static int color_target(const struct osvgpu_draw_allocation *a)
{
    const uint32_t tiled = OSVGPU_UMD_RESOURCE_TILED_MIPS |
        (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    const uint32_t typed_bytes = spirv_typed_target(a).texel_bytes;

    const uint32_t texel_bytes = typed_bytes ? typed_bytes : osvgpu_color_texel_bytes(
        spirv_optimal_rgba8_target(a) ? osvgpu_rgba8_storage_format(a->format) : a->format);
    if (!mapped(a) || !a->width || !a->height || a->width > 65535 ||
        a->height > 65535 || !texel_bytes)
        return 0;
    const uint32_t samples = osvgpu_color_samples(a->flags);
    if (samples > 1)
        return (samples == 4 || OSVGPU_INTERNAL_D3D_MSAA_EXTENDED) &&
            osvgpu_4x_color_format(a->format) && a->bytes <= OSVGPU_RESOURCE_MAX_BYTES &&
            osvgpu_color_msaa_backing_matches(a->format, a->width, a->height, a->pitch,
                (uint32_t)a->bytes, samples);
    if (a->flags == tiled) {
        struct osvgpu_mip_layout layout;
        return a->bytes <= OSVGPU_RESOURCE_MAX_BYTES &&
            !osvgpu_mip_layout_from_resource(a->format, a->width, a->height,
                a->pitch, (uint32_t)a->bytes, a->flags, &layout);
    }
    return texel_bytes == 4 && !a->flags &&
        !(a->pitch % 128) && a->pitch >= (uint64_t)a->width * texel_bytes &&
        (uint64_t)a->pitch*a->height <= a->bytes;
}

static uint32_t draw_target_format(uint32_t format)
{
#if OSVGPU_INTERNAL_PLANE_VIEWS
    switch (format) {
    case 49: return 0xeau; /* G8R8 */
    case 56: return 0xeeu; /* R16 */
    case 35: return 0xdau; /* R16_G16 */
    case 57: return 0xf1u; /* R16_UINT */
    case 30: return 0xd9u; /* RGBA8_UINT */
    case 25: return 0xd2u; /* RGB10A2_UINT */
    }
#endif
    return osvgpu_color_target_format(format);
}

static int draw_color_target(const struct osvgpu_draw_allocation *a)
{
#if OSVGPU_INTERNAL_PLANE_VIEWS
    if (mapped(a) && !a->flags && osvgpu_plane_bpp(a->format))
        return a->width && a->height && a->width <= 16384 && a->height <= 16384 &&
            !(a->pitch % 128) && a->pitch >= a->width * osvgpu_plane_bpp(a->format) &&
            (uint64_t)a->pitch * a->height <= a->bytes;
#endif
    return color_target(a);
}

static int buffer(const struct osvgpu_draw_allocation *a)
{
    return mapped(a) && a->flags==OSVGPU_UMD_RESOURCE_BUFFER && a->format==0 &&
        a->height==1 && a->width && a->pitch>=a->width && a->pitch<=a->bytes;
}
static int program(const struct osvgpu_draw_allocation *a,uint32_t bytes,uint32_t gprs)
{
    return buffer(a) && bytes && bytes%16==0 && gprs && gprs<=255 &&
        (uint64_t)bytes+128<=a->width;
}
static int finite_bounded(uint32_t bits)
{ return (bits&0x7fffffffu)<=0x47800000u; /* |value| <=65536, excludes NaN/Inf */ }
static int unit(uint32_t bits)
{ return bits==0x80000000u || bits<=0x3f800000u; }
static int stencil_state_valid(const struct osvgpu_stencil_state *state)
{
    const uint8_t *face_values = (const uint8_t *)state;
    if (state->reserved) return 0;
    for (size_t i = 0; i < 2 * sizeof(state->front); ++i)
        if (!face_values[i] || face_values[i] > 8) return 0;
    return 1;
}

static int draw_validate(const struct osvgpu_wddm_draw *d,
    const struct osvgpu_draw_allocation *alloc,size_t n,uint32_t *reason, int depth_packet)
{
    uint32_t registers=0;
    if(reason)*reason=0;
    if(!d || !alloc || !n || n>OSVGPU_DRAW_MAX_ALLOCATIONS ||
        d->magic!=OSVGPU_WDDM_COMMAND_MAGIC || d->version!=OSVGPU_WDDM_COMMAND_VERSION ||
        d->size!=sizeof(*d) || d->operation!=OSVGPU_WDDM_COMMAND_DRAW ||
        (d->depth_control & ~OSVGPU_DRAW_DEPTH_CONTROL_MASK) || (d->flags & ~(OSVGPU_DRAW_FLAGS_MASK |
            (OSVGPU_INTERNAL_D3D_MSAA_EXTENDED ? OSVGPU_DRAW_SAMPLE_MASK_8X : 0u) |
            ((OSVGPU_INTERNAL_ALPHA_COVERAGE_1X || OSVGPU_INTERNAL_RGBA8_4X) ? OSVGPU_DRAW_ALPHA_COVERAGE : 0u))) || !d->count || !d->instances ||
        d->buffer_count>32 || d->attribute_count>32)
        return reject(reason,1,OSVGPU_DRAW_INVALID);
    if(!osvgpu_blend_valid(&d->blend))return reject(reason,12,OSVGPU_DRAW_INVALID);
    if((d->depth_bias&0x7fffffffu)>0x4f000000u ||
       (d->slope_scaled_depth_bias&0x7fffffffu)>=0x7f800000u ||
       (d->depth_bias_clamp&0x7fffffffu)>=0x7f800000u)
        return reject(reason,1,OSVGPU_DRAW_INVALID);
    if((uint64_t)d->first+d->count-1>UINT32_MAX ||
       (uint64_t)d->first_instance+d->instances-1>UINT32_MAX)
        return reject(reason,1,OSVGPU_DRAW_UNSUPPORTED);
    if(d->topology<1 || d->topology>5)
        return reject(reason,1,OSVGPU_DRAW_UNSUPPORTED);
    if((d->flags&OSVGPU_DRAW_SMOOTH_LINE) &&
        ((d->topology!=2 && d->topology!=3) || !d->blend.enable))
        return reject(reason,1,OSVGPU_DRAW_INVALID);
    const int depth_only=!!(d->flags&OSVGPU_DRAW_DEPTH_ONLY);
    const int no_ps=d->ps==OSVGPU_DRAW_UNBOUND;
    if(d->target>=n || d->vs>=n || (!no_ps && (d->ps>=n || d->vs==d->ps)) ||
       (no_ps && (!depth_only || d->ps_bytes || d->ps_gprs || d->cb_mask[1])))
        return reject(reason,2,OSVGPU_DRAW_INVALID);
    if((d->flags&(OSVGPU_DRAW_CULL_FRONT|OSVGPU_DRAW_CULL_BACK))==
        (OSVGPU_DRAW_CULL_FRONT|OSVGPU_DRAW_CULL_BACK))
        return reject(reason,1,OSVGPU_DRAW_INVALID);
    const struct osvgpu_draw_allocation *rt=&alloc[d->target];
    if(!mapped(rt) || !d->width || !d->height || d->width>65535 || d->height>65535 ||
        d->width!=rt->width || d->height!=rt->height ||
        d->pitch!=rt->pitch || (depth_only ? d->format!=rt->format :
        (osvgpu_rgba8_storage_format(d->format) !=
             (spirv_optimal_rgba8_target(rt) ? osvgpu_rgba8_storage_format(rt->format) : rt->format) ||
         !(draw_target_format(d->format) ||
           (d->format == rt->format && spirv_typed_target(rt).method)))))
        return reject(reason,3,OSVGPU_DRAW_INVALID);
    if (!depth_only && d->blend.enable &&
        (spirv_typed_target(rt).integer || osvgpu_color_target_32bit(rt->format).method
#if OSVGPU_INTERNAL_PLANE_VIEWS
         || rt->format == 25 || rt->format == 30 || rt->format == 57
#endif
        ))
        return reject(reason,3,OSVGPU_DRAW_INVALID);
    if(depth_only && ((d->depth_control & OSVGPU_DRAW_DEPTH_INDEX_MASK)!=d->target+1 ||
                     !zero(&d->blend,sizeof(d->blend))))
        return reject(reason,3,OSVGPU_DRAW_INVALID);
    if(!depth_only && !draw_color_target(rt))
        return reject(reason,3,OSVGPU_DRAW_INVALID);
    const uint32_t samples = depth_only ? osvgpu_depth_samples(rt->flags) :
        osvgpu_color_samples(rt->flags);
    const int msaa = samples > 1;
    const uint32_t small_mask = d->flags & OSVGPU_DRAW_SAMPLE_MASK;
    const uint32_t wide_mask = d->flags & OSVGPU_DRAW_SAMPLE_MASK_8X;
    if ((small_mask && (samples != 4 || small_mask == OSVGPU_DRAW_SAMPLE_MASK)) ||
        (wide_mask && (samples != 8 || wide_mask == OSVGPU_DRAW_SAMPLE_MASK_8X)) ||
        ((samples == 8 || (depth_only && msaa)) && !OSVGPU_INTERNAL_D3D_MSAA_EXTENDED))
        return reject(reason,3,OSVGPU_DRAW_INVALID);
    if ((d->flags & OSVGPU_DRAW_ALPHA_COVERAGE) &&
        ((msaa ? !OSVGPU_INTERNAL_RGBA8_4X : !OSVGPU_INTERNAL_ALPHA_COVERAGE_1X) ||
         depth_only || no_ps || !OSVGPU_ESCAPE_FORMAT_IS_RGBA8(d->format) ||
         (d->flags & OSVGPU_DRAW_WIREFRAME) || (d->topology != 4 && d->topology != 5)))
        return reject(reason,3,OSVGPU_DRAW_UNSUPPORTED);
    /* 4x stencil: a D3D draw (card #227), or the Vulkan depth packet with D24S8. */
    if (msaa &&
        (((d->depth_control & OSVGPU_DRAW_STENCIL_ENABLE) &&
          depth_packet && !OSVGPU_INTERNAL_D24S8) ||
         (d->flags & OSVGPU_DRAW_WIREFRAME) ||
         (d->topology != 4 && d->topology != 5)))
        return reject(reason,3,OSVGPU_DRAW_UNSUPPORTED);
    const int stencil = !!(d->depth_control & OSVGPU_DRAW_STENCIL_ENABLE);
    if (!stencil && !zero(&d->stencil, sizeof(d->stencil)))
        return reject(reason,13,OSVGPU_DRAW_INVALID);
    if (stencil && !stencil_state_valid(&d->stencil))
        return reject(reason,13,OSVGPU_DRAW_INVALID);
    if(d->depth_control){
        uint32_t ref=d->depth_control & OSVGPU_DRAW_DEPTH_INDEX_MASK;
        uint32_t compare=(d->depth_control >> OSVGPU_DRAW_DEPTH_COMPARE_SHIFT)&15u;
        if(!ref || ref>n || compare>8 ||
           (!compare && (!stencil || (d->depth_control & OSVGPU_DRAW_DEPTH_WRITE))))
            return reject(reason,13,OSVGPU_DRAW_INVALID);
        const struct osvgpu_draw_allocation *zs=&alloc[ref-1];
        if(!mapped(zs) || (zs->gpu_va&511u) || zs->gpu_va>=(UINT64_C(1)<<40) ||
           zs->bytes>(UINT64_C(1)<<40)-zs->gpu_va ||
           zs->flags != (samples == 8 ? OSVGPU_UMD_RESOURCE_DEPTH_8X :
               msaa ? OSVGPU_UMD_RESOURCE_DEPTH_4X : OSVGPU_UMD_RESOURCE_DEPTH) ||
           (stencil && !osvgpu_depth_has_stencil(zs->format)) ||
           ((zs->width!=d->width || zs->height!=d->height) &&
            (!depth_packet || zs->format!=OSVGPU_DXGI_FORMAT_D16_UNORM || !(d->flags&OSVGPU_DRAW_SCISSOR) ||
             (uint32_t)d->scissor[2]>zs->width || (uint32_t)d->scissor[3]>zs->height)) ||
           zs->bytes>OSVGPU_RESOURCE_MAX_BYTES ||
           (msaa ? ((zs->format != OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT &&
                     !(OSVGPU_INTERNAL_D3D_MSAA_EXTENDED && zs->format == OSVGPU_DXGI_FORMAT_D32_FLOAT) &&
                     (!OSVGPU_INTERNAL_D16_MSAA4 || !depth_packet ||
                      zs->format != OSVGPU_DXGI_FORMAT_D16_UNORM)) ||
                    !osvgpu_depth_msaa_backing_matches(zs->format, zs->width, zs->height,
                        zs->pitch, (uint32_t)zs->bytes, samples)) :
                   !osvgpu_depth_layout_matches(zs->format,zs->width,zs->height,zs->pitch,(uint32_t)zs->bytes)))
            return reject(reason,13,OSVGPU_DRAW_INVALID);
        /* Reject pitch-linear color with depth after the G04 class error. */
        if(!rt->flags)return reject(reason,13,OSVGPU_DRAW_UNSUPPORTED);
    }
    if(!program(&alloc[d->vs],d->vs_bytes,d->vs_gprs) ||
       (!no_ps && !program(&alloc[d->ps],d->ps_bytes,d->ps_gprs)))
        return reject(reason,4,OSVGPU_DRAW_INVALID);
    for(uint32_t stage=0;stage<OSVGPU_DRAW_CBUF_STAGES;stage++){
        if(d->cb_mask[stage]&~0x3fffu)return reject(reason,9,OSVGPU_DRAW_INVALID);
        for(uint32_t slot=0;slot<OSVGPU_DRAW_CBUF_SLOTS;slot++){
            const struct osvgpu_draw_cbuf *cb=&d->cbufs[stage][slot];
            if(!(d->cb_mask[stage]&(1u<<slot))){
                if(!zero(cb,sizeof(*cb)))return reject(reason,9,OSVGPU_DRAW_INVALID);
                continue;
            }
            if(cb->allocation>=n)return reject(reason,9,OSVGPU_DRAW_INVALID);
            const struct osvgpu_draw_allocation *a=&alloc[cb->allocation];
            if(!buffer(a) ||
#if OSVGPU_INTERNAL_D3D12
                (a->width > 65536 && (a->width > 65536 + 4096 || cb->offset >= 4096)) ||
#else
                a->width > 65536 ||
#endif
                a->width%16 || cb->offset%256 || cb->offset>=a->width ||
                !cb->bytes || cb->bytes>65536 || cb->bytes%256 ||
                cb->bytes!=(((a->width-cb->offset)+255u)&~255u) ||
                (uint64_t)cb->offset+cb->bytes>a->bytes)
                return reject(reason,9,OSVGPU_DRAW_INVALID);
        }
    }
    for(uint32_t i=0;i<32;i++){
        const struct osvgpu_draw_buffer *b=&d->buffers[i];
        if(i>=d->buffer_count){
            if(!zero(b,sizeof(*b)))return reject(reason,5,OSVGPU_DRAW_INVALID);
        }else if(b->allocation==OSVGPU_DRAW_UNBOUND){
            if(b->offset || b->stride || b->reserved)return reject(reason,5,OSVGPU_DRAW_INVALID);
        }else if(b->allocation>=n || b->reserved || b->stride>2048 ||
            !buffer(&alloc[b->allocation]) || b->offset>alloc[b->allocation].width)
            return reject(reason,5,OSVGPU_DRAW_INVALID);
    }
    for(uint32_t i=0;i<32;i++){
        const struct osvgpu_draw_attribute *a=&d->attributes[i];
        if(i>=d->attribute_count){
            if(!zero(a,sizeof(*a)))return reject(reason,6,OSVGPU_DRAW_INVALID);
            continue;
        }
        if(a->reg>=32 || a->slot>=d->buffer_count || a->per_instance>1 ||
            (!a->per_instance && a->step_rate) || (registers&(1u<<a->reg)))
            return reject(reason,6,OSVGPU_DRAW_INVALID);
        registers|=1u<<a->reg;
        const struct osvgpu_draw_buffer *b=&d->buffers[a->slot];
        if(b->allocation==OSVGPU_DRAW_UNBOUND)return reject(reason,6,OSVGPU_DRAW_INVALID);
        uint32_t bytes=osvgpu_vertex_format_bytes(a->format);
        if(!bytes)return reject(reason,6,OSVGPU_DRAW_UNSUPPORTED);
        for(uint32_t j=0;j<i;j++)if(d->attributes[j].slot==a->slot &&
            (d->attributes[j].per_instance!=a->per_instance || d->attributes[j].step_rate!=a->step_rate))
            return reject(reason,6,OSVGPU_DRAW_INVALID);
        uint64_t index=a->per_instance ? (uint64_t)d->first_instance+
            (a->step_rate ? ((uint64_t)d->instances-1)/a->step_rate : 0) :
            (uint64_t)d->first+d->count-1;
        uint64_t end=(uint64_t)b->offset+a->offset+index*b->stride+bytes;
        if(index>UINT32_MAX || end>alloc[b->allocation].width)
            return reject(reason,6,OSVGPU_DRAW_UNSUPPORTED);
    }
    for(uint32_t i=0;i<3;i++)if(!finite_bounded(d->viewport_scale[i]) || !finite_bounded(d->viewport_offset[i]))
        return reject(reason,7,OSVGPU_DRAW_INVALID);
    if(((d->viewport_scale[0]&0x80000000u) && (d->viewport_scale[0]&0x7fffffffu)) ||
       (!(d->viewport_scale[1]&0x80000000u) && d->viewport_scale[1]) ||
       !unit(d->viewport_scale[2]) || !unit(d->viewport_offset[2]) ||
       !unit(d->depth_min) || !unit(d->depth_max) ||
       (d->depth_min&0x7fffffffu)>(d->depth_max&0x7fffffffu))
        return reject(reason,7,OSVGPU_DRAW_INVALID);
    if(d->flags&OSVGPU_DRAW_SCISSOR){
        if(d->scissor[0]<0 || d->scissor[1]<0 || d->scissor[2]<=d->scissor[0] || d->scissor[3]<=d->scissor[1] ||
            (uint32_t)d->scissor[2]>d->width || (uint32_t)d->scissor[3]>d->height)
            return reject(reason,8,OSVGPU_DRAW_INVALID);
    }else if(!zero(d->scissor,sizeof(d->scissor)))return reject(reason,8,OSVGPU_DRAW_INVALID);
    return 0;
}

int osvgpu_draw_validate(const struct osvgpu_wddm_draw *d,
    const struct osvgpu_draw_allocation *alloc,size_t n,uint32_t *reason)
{
    return draw_validate(d, alloc, n, reason, 0);
}


/* NVIDIA clc997.h: stream format stride[11:0], enable[12]; attribute
 * stream[4:0], inactive[6], offset[20:7], widths[26:21], type[29:27],
 * swap R and B[31]. */
static uint32_t vertex_attribute(uint32_t format)
{
    /* NUMERICAL_TYPE values. */
    enum { SNORM = 1, UNORM = 2, SINT = 3, UINT = 4, FLOAT = 7 };
    uint32_t widths, type, swap=0;
    switch(format){
    case 2: case 3: case 4: widths=1;type=format==2?FLOAT:format==3?UINT:SINT;break;
    case 6: case 7: case 8: widths=2;type=format==6?FLOAT:format==7?UINT:SINT;break;
    case OSVGPU_DXGI_FORMAT_RGBA16_FLOAT: widths=3;type=FLOAT;break; /* R16_G16_B16_A16 */
    case 11: case 12: case 13: case 14:
        widths=3;type=format==11?UNORM:format==12?UINT:format==13?SNORM:SINT;break;
    case 16: case 17: case 18: widths=4;type=format==16?FLOAT:format==17?UINT:SINT;break;
    case OSVGPU_DXGI_FORMAT_RGB10A2_UNORM: case 25:
        widths=0x30;type=format==25?UINT:UNORM;break; /* A2B10G10R10, R in the low bits */
    case 26: widths=0x31;type=FLOAT;break; /* B10G11R11, R in the low bits */
    case 28: case 30: case 31: case 32: /* R8_G8_B8_A8 */
        widths=10;type=format==28?UNORM:format==30?UINT:format==31?SNORM:SINT;break;
    case 34: case 35: case 36: case 37: case 38: /* R16_G16 */
        widths=15;type=format==34?FLOAT:format==35?UNORM:format==36?UINT:format==37?SNORM:SINT;break;
    case 41: case 42: case 43: widths=18;type=format==41?FLOAT:format==42?UINT:SINT;break;
    case 49: case 50: case 51: case 52: /* R8_G8 */
        widths=0x18;type=format==49?UNORM:format==50?UINT:format==51?SNORM:SINT;break;
    case 54: case 56: case 57: case 58: case 59: /* R16 */
        widths=0x1b;type=format==54?FLOAT:format==56?UNORM:format==57?UINT:format==58?SNORM:SINT;break;
    case 61: case 62: case 63: case 64: /* R8 */
        widths=0x1d;type=format==61?UNORM:format==62?UINT:format==63?SNORM:SINT;break;
    /* Blue in the low byte. Mesa 26.3.0 nvk_format.c, nvk_vf_formats:
     * B8G8R8A8_UNORM is R8_G8_B8_A8 with SWAP_R_AND_B, B8G8R8_UNORM is
     * R8_G8_B8 with it. */
    case 87: widths=10;type=UNORM;swap=1;break;
    /* B8G8R8X8: the X byte is not fetched, so alpha reads as a missing
     * component, which is one. */
    case 88: widths=0x13;type=UNORM;swap=1;break; /* R8_G8_B8 */
    default:return 0;
    }
    return (widths<<21)|(type<<27)|(swap<<31);
}
static void vertex_method(uint32_t *push,size_t *n,uint32_t method,
    const uint32_t *v,uint32_t count)
{
    if (!push) {
        *n += 1u + count;
        return;
    }
    push[(*n)++]=0x20000000u|(count<<16)|(method>>2);
    for(uint32_t i=0;i<count;i++)push[(*n)++]=v[i];
}
/* Both transitions wait for the engine which submitted the preceding
 * writes. Keep address and layout validation in the rectangle encoder. */
int osvgpu_encode_c997_backed_draw(const osvgpu_twod_surface *linear,
    const osvgpu_twod_surface *tiled, uint32_t x, uint32_t y,
    uint32_t width, uint32_t height, const uint32_t *draw, size_t draw_words,
    uint32_t *push, size_t capacity, size_t *written)
{
    uint32_t copy_in[OSVGPU_TWOD_RECT_DWORDS], copy_out[OSVGPU_TWOD_RECT_DWORDS];
    size_t in_words, out_words, n = 0;
    if (written) *written = 0;
    if (!linear || !tiled || !draw || !push || !written || push == draw ||
        !draw_words || draw_words > OSVGPU_C997_DRAW_MAX_DWORDS ||
        linear->tiled || tiled->tiled != 1 || linear->gpu_va == tiled->gpu_va ||
        !linear->backing_bytes || linear->width != tiled->width ||
        linear->height != tiled->height || linear->rgba_order != tiled->rgba_order)
        return OSVGPU_DRAW_INVALID;
    if (osvgpu_encode_twod_rect(linear, tiled, x, y, x, y, width, height,
            0, copy_in, OSVGPU_TWOD_RECT_DWORDS, &in_words) != OSVGPU_OK ||
        osvgpu_encode_twod_rect(tiled, linear, x, y, x, y, width, height,
            0, copy_out, OSVGPU_TWOD_RECT_DWORDS, &out_words) != OSVGPU_OK)
        return OSVGPU_DRAW_INVALID;

    if (capacity < in_words + draw_words + out_words + 4u)
        return OSVGPU_DRAW_NO_SPACE;

    memcpy(push + n, copy_in, in_words * sizeof(uint32_t));
    n += in_words;
    push[n++] = 0x20016044u; /* 902D WAIT_FOR_IDLE on subchannel 3 */
    push[n++] = 0;
    memcpy(push + n, draw, draw_words * sizeof(uint32_t));
    n += draw_words;
    push[n++] = 0x20010044u; /* C997 WAIT_FOR_IDLE on subchannel 0 */
    push[n++] = 0;
    memcpy(push + n, copy_out, out_words * sizeof(uint32_t));
    *written = n + out_words;
    return OSVGPU_OK;
}

int osvgpu_encode_c997_timestamp(uint64_t report_va, uint32_t marker,
    uint32_t *push, size_t capacity, size_t *words)
{
    if (!push || !words || !marker || !report_va ||
        report_va % OSVGPU_TIMESTAMP_REPORT_BYTES ||
        report_va > OSVGPU_GPFIFO_GPU_VA_LIMIT - OSVGPU_TIMESTAMP_REPORT_BYTES)
        return OSVGPU_ERR_ARGUMENT;
    if (capacity < OSVGPU_TIMESTAMP_METHOD_WORDS)
        return OSVGPU_ERR_RANGE;
    const uint32_t methods[] = {
        0x20010000u, 0xc997u, /* SET_OBJECT */
        0x20010044u, 0,       /* WAIT_FOR_IDLE */
        /* SET_REPORT_SEMAPHORE_A..D: address, payload, then RELEASE at
         * pipeline location ALL with the four-word structure, which carries
         * the 64-bit GPU timer after the payload. */
        0x200406c0u, (uint32_t)(report_va >> 32), (uint32_t)report_va, marker,
        0xfu << 12,
    };
    _Static_assert(sizeof(methods) / sizeof(methods[0]) == OSVGPU_TIMESTAMP_METHOD_WORDS,
        "timestamp method count");
    for (size_t i = 0; i < OSVGPU_TIMESTAMP_METHOD_WORDS; ++i)
        push[i] = methods[i];
    *words = OSVGPU_TIMESTAMP_METHOD_WORDS;
    return OSVGPU_OK;
}

int osvgpu_encode_c997_sample_count(uint64_t report_va,
    uint32_t begin[OSVGPU_C997_SAMPLE_BEGIN_DWORDS],
    uint32_t end[OSVGPU_C997_SAMPLE_END_DWORDS])
{
    if (!begin || !end || !report_va ||
        report_va % sizeof(struct osvgpu_sample_report) ||
        report_va > OSVGPU_GPFIFO_GPU_VA_LIMIT - sizeof(struct osvgpu_sample_report))
        return OSVGPU_ERR_ARGUMENT;
    /* Immediate-data methods: with the longest batched draw (900 words) the
     * whole push buffer still fits below the channel's semaphores. */
    const uint32_t before[] = {
        0x20010000u, 0xc997u, /* SET_OBJECT */
        0x8001054cu,          /* CLEAR_REPORT_VALUE: ZPASS_PIXEL_CNT */
        0x80010545u,          /* SET_ZPASS_PIXEL_COUNT: enable */
    };
    const uint32_t after[] = {
        0x80000044u,          /* WAIT_FOR_IDLE */
        /* SET_REPORT_SEMAPHORE_A..D: address, no payload, then REPORT_ONLY of
         * ZPASS_PIXEL_CNT64 at pipeline location ALL, four words. */
        0x200406c0u, (uint32_t)(report_va >> 32), (uint32_t)report_va, 0,
        (0x15u << 23) | (0xfu << 12) | 2u,
        0x80000545u,          /* SET_ZPASS_PIXEL_COUNT: disable */
    };
    _Static_assert(sizeof(before) / sizeof(before[0]) == OSVGPU_C997_SAMPLE_BEGIN_DWORDS &&
        sizeof(after) / sizeof(after[0]) == OSVGPU_C997_SAMPLE_END_DWORDS,
        "sample count method count");
    for (size_t i = 0; i < OSVGPU_C997_SAMPLE_BEGIN_DWORDS; ++i)
        begin[i] = before[i];
    for (size_t i = 0; i < OSVGPU_C997_SAMPLE_END_DWORDS; ++i)
        end[i] = after[i];
    return OSVGPU_OK;
}

static int encode_stencil_state(const struct osvgpu_stencil_state *state,
    const struct osvgpu_spirv_stencil_face *back_values,
    uint32_t *push, size_t capacity, size_t *written)
{
    if (written) *written = 0;
    if (!push || !written || capacity < (state ? OSVGPU_C997_STENCIL_STATE_DWORDS : 1u))
        return OSVGPU_DRAW_INVALID;
    if (!state) {
        push[0] = 0x80000000u | (0x1380u >> 2);
        *written = 1;
        return 0;
    }
    const struct osvgpu_stencil_face front = state->front, back = state->back;
    const uint32_t settings[][2] = {
        {0x1380, 1}, {0x1594, 1},
        {0x1384, front.fail}, {0x1388, front.depth_fail},
        {0x138c, front.pass}, {0x1390, front.compare},
        {0x1598, back.fail}, {0x159c, back.depth_fail},
        {0x15a0, back.pass}, {0x15a4, back.compare},
        {0x1394, state->reference}, {0x1398, state->read_mask},
        {0x139c, state->write_mask},
        {0x0f54, back_values ? back_values->reference : state->reference},
        {0x0f58, back_values ? back_values->write_mask : state->write_mask},
        {0x0f5c, back_values ? back_values->compare_mask : state->read_mask},
    };
    if (!stencil_state_valid(state)) return OSVGPU_DRAW_INVALID;
    _Static_assert(sizeof(settings) / sizeof(settings[0]) ==
        OSVGPU_C997_STENCIL_STATE_DWORDS, "stencil push size");
    for (size_t i = 0; i < OSVGPU_C997_STENCIL_STATE_DWORDS; ++i)
        push[i] = 0x80000000u | (settings[i][1] << 16) | (settings[i][0] >> 2);
    *written = OSVGPU_C997_STENCIL_STATE_DWORDS;
    return 0;
}

int osvgpu_encode_c997_stencil_state(const struct osvgpu_stencil_state *state,
    uint32_t *push, size_t capacity, size_t *written)
{
    return encode_stencil_state(state, NULL, push, capacity, written);
}

static int spirv_stencil_face_valid(const struct osvgpu_spirv_stencil_face *face)
{
    return face->fail >= 1 && face->fail <= 8 &&
        face->depth_fail >= 1 && face->depth_fail <= 8 &&
        face->pass >= 1 && face->pass <= 8 &&
        face->compare >= 1 && face->compare <= 8 &&
        face->compare_mask <= UINT8_MAX && face->write_mask <= UINT8_MAX &&
        face->reference <= UINT8_MAX;
}

static int encode_depth_state(uint64_t gpu_va, uint32_t width,
    uint32_t height, uint32_t pitch, uint32_t bytes, uint32_t format, uint32_t compare,
    uint32_t write_enable, uint32_t samples, uint32_t *push, size_t capacity, size_t *written)
{
    const int msaa = samples > 1;
    struct osvgpu_mip_level level;
    if (written) *written = 0;
    if (!push || !written || capacity < OSVGPU_C997_DEPTH_STATE_DWORDS ||
        !gpu_va || (gpu_va & 511u) || gpu_va >= (UINT64_C(1) << 40) ||
        bytes > (UINT64_C(1) << 40) - gpu_va ||
        compare > 8 || write_enable > 1 || (!compare && write_enable) ||
        (msaa ? osvgpu_depth_msaa_layout_make(format, width, height, samples, &level) :
                osvgpu_depth_layout_make(format, width, height, &level)) ||
        (msaa && ((format == OSVGPU_DXGI_FORMAT_D16_UNORM && !OSVGPU_INTERNAL_D16_MSAA4) ||
                  bytes != ((level.bytes + 4095u) & ~4095u))) ||
        level.row_bytes != pitch || level.bytes > bytes ||
        bytes > OSVGPU_RESOURCE_MAX_BYTES)
        return OSVGPU_DRAW_INVALID;

    /* C997 ZT uses sample-space extents and an array pitch in words.
     * Clear rectangles and surface clips are in logical pixels. */
    uint32_t zt_format = 0x0a; /* ZF32 */
    if (format == OSVGPU_DXGI_FORMAT_D16_UNORM) zt_format = 0x13;
    if (format == OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT) zt_format = 0x16;
    if (format == OSVGPU_DXGI_FORMAT_D32_FLOAT_S8X24_UINT) zt_format = 0x19;
    const uint32_t target[] = {
        (uint32_t)(gpu_va >> 32), (uint32_t)gpu_va, zt_format, OSVGPU_C997_ZT_BLOCK_SIZE, level.bytes / 4
    };
    const uint32_t extent[] = {
        pitch / osvgpu_depth_sample_bytes(format), height * osvgpu_msaa_height_scale(samples), 1
    };
    const uint32_t zero_value = 0, one = 1;
    const uint32_t depth_enable = compare != 0;
    const uint32_t depth_func = compare ? 0x200 + compare - 1 : 0x207;
    size_t n = 0;
    vertex_method(push, &n, 0x0fe0, target, 5);
    vertex_method(push, &n, 0x1228, extent, 3);
    vertex_method(push, &n, 0x179c, &zero_value, 1); /* layer zero */
    vertex_method(push, &n, 0x1208, &zero_value, 1); /* non-sparse */
    vertex_method(push, &n, 0x07f8, &zero_value, 1); /* read-only flags off */
    vertex_method(push, &n, 0x1538, &one, 1);
    vertex_method(push, &n, 0x12cc, &depth_enable, 1);
    vertex_method(push, &n, 0x12e8, &write_enable, 1);
    vertex_method(push, &n, 0x130c, &depth_func, 1);
    vertex_method(push, &n, 0x19cc, &zero_value, 1); /* keep depth storage CPU-copyable */
    *written = n;
    return 0;
}

int osvgpu_encode_c997_depth_state(uint64_t gpu_va, uint32_t width,
    uint32_t height, uint32_t pitch, uint32_t bytes, uint32_t format, uint32_t compare,
    uint32_t write_enable, uint32_t *push, size_t capacity, size_t *written)
{
    return encode_depth_state(gpu_va, width, height, pitch, bytes, format, compare,
        write_enable, 1, push, capacity, written);
}

static int encode_depth_clear(uint64_t gpu_va, uint32_t width,
    uint32_t height, uint32_t pitch, uint32_t bytes, uint32_t format,
    uint32_t depth_bits, uint32_t stencil, uint32_t aspects, uint32_t samples, const int32_t *bounds,
    uint32_t *push, size_t capacity, size_t *written)
{
    const uint32_t object = 0xc997, zero_value = 0, one = 1, clear_rect = 0x10;
    const int msaa = samples > 1;
    const uint32_t aa_mode = osvgpu_c997_msaa_mode(samples);
    const size_t max_words = msaa ? OSVGPU_C997_DEPTH_CLEAR_4X_DWORDS :
        OSVGPU_C997_DEPTH_CLEAR_DWORDS;
    if (written) *written = 0;
    if (bounds && (bounds[0] < 0 || bounds[1] < 0 || bounds[2] <= bounds[0] ||
            bounds[3] <= bounds[1] || (uint32_t)bounds[2] > width ||
            (uint32_t)bounds[3] > height))
        return OSVGPU_DRAW_INVALID;
    if (!aspects) aspects = OSVGPU_CLEAR_DEPTH_ASPECT;
    uint32_t clear_mask = OSVGPU_CLEAR_DEPTH_ASPECT;
    if (osvgpu_depth_has_stencil(format))
        clear_mask |= OSVGPU_CLEAR_STENCIL_ASPECT;
    const uint32_t both = OSVGPU_CLEAR_DEPTH_ASPECT | OSVGPU_CLEAR_STENCIL_ASPECT;
    if (!push || !written ||
        capacity < max_words - (aspects == both ? 0u : 2u) ||
        (aspects & ~clear_mask) || depth_bits > 0x3f800000 ||
        (!(aspects & OSVGPU_CLEAR_DEPTH_ASPECT) && depth_bits) ||
        (!(aspects & OSVGPU_CLEAR_STENCIL_ASPECT) && stencil) || stencil > 255)
        return OSVGPU_DRAW_INVALID;
    size_t n = 0, state_words = 0;
    int status = encode_depth_state(gpu_va, width, height, pitch,
        bytes, format, 8, 1, samples, push + 2, capacity - 2, &state_words);
    if (status) return status;
    vertex_method(push, &n, 0, &object, 1);
    n += state_words;
    const uint32_t surface_clip[] = {width << 16, height << 16};
    const uint32_t rect[] = {
        bounds ? ((uint32_t)bounds[2] << 16) | (uint32_t)bounds[0] : surface_clip[0],
        bounds ? ((uint32_t)bounds[3] << 16) | (uint32_t)bounds[1] : surface_clip[1],
    };
    if (msaa) {
        vertex_method(push, &n, 0x1534, &one, 1); /* anti-alias enable */
        vertex_method(push, &n, 0x111c, &zero_value, 1); /* stencil compression off */
        vertex_method(push, &n, 0x1944, &one, 1); /* ignore render predication */
        vertex_method(push, &n, 0x194c, &zero_value, 1); /* window clip off */
    }
    vertex_method(push, &n, 0x15d0, &aa_mode, 1);
    vertex_method(push, &n, 0x0d6c, rect, 2);
    vertex_method(push, &n, 0x10f8, &clear_rect, 1);
    if (aspects & OSVGPU_CLEAR_DEPTH_ASPECT)
        vertex_method(push, &n, 0x0d90, &depth_bits, 1);
    if (aspects & OSVGPU_CLEAR_STENCIL_ASPECT)
        vertex_method(push, &n, 0x0da0, &stencil, 1);
    /* A previous draw or color clear may have used a smaller surface. */
    vertex_method(push, &n, 0x0ff4, surface_clip, 2); /* surface clip */
    vertex_method(push, &n, 0x19d0, &aspects, 1);
    if (msaa)
        vertex_method(push, &n, 0x1944, &zero_value, 1); /* restore render-enable control */
    vertex_method(push, &n, 0x10f8, &zero_value, 1);
    vertex_method(push, &n, 0x1538, &zero_value, 1);
    vertex_method(push, &n, 0x12cc, &zero_value, 1);
    vertex_method(push, &n, 0x12e8, &zero_value, 1);
    *written = n;
    return 0;
}

int osvgpu_encode_c997_depth_clear(uint64_t gpu_va, uint32_t width,
    uint32_t height, uint32_t pitch, uint32_t bytes, uint32_t format,
    uint32_t depth_bits, uint32_t stencil, uint32_t aspects,
    uint32_t *push, size_t capacity, size_t *written)
{
    return encode_depth_clear(gpu_va, width, height, pitch, bytes, format,
        depth_bits, stencil, aspects, 1, NULL, push, capacity, written);
}

int osvgpu_encode_c997_typed_depth_clear_msaa(uint64_t gpu_va, uint32_t width,
    uint32_t height, uint32_t pitch, uint32_t bytes, uint32_t format, uint32_t samples,
    uint32_t depth_bits, uint32_t stencil, uint32_t aspects,
    uint32_t *push, size_t capacity, size_t *written)
{
    return encode_depth_clear(gpu_va, width, height, pitch, bytes, format,
        depth_bits, stencil, aspects, samples, NULL, push, capacity, written);
}

int osvgpu_encode_c997_depth_clear_4x_rect(uint64_t gpu_va, uint32_t width,
    uint32_t height, uint32_t pitch, uint32_t bytes,
    uint32_t depth_bits, uint32_t stencil, uint32_t aspects, const int32_t bounds[4],
    uint32_t *push, size_t capacity, size_t *written)
{
    return encode_depth_clear(gpu_va, width, height, pitch, bytes,
        OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT, depth_bits, stencil, aspects, 4, bounds,
        push, capacity, written);
}

int osvgpu_encode_c997_depth_clear_4x(uint64_t gpu_va, uint32_t width,
    uint32_t height, uint32_t pitch, uint32_t bytes,
    uint32_t depth_bits, uint32_t stencil, uint32_t aspects,
    uint32_t *push, size_t capacity, size_t *written)
{
    return osvgpu_encode_c997_depth_clear_4x_rect(gpu_va, width, height, pitch, bytes,
        depth_bits, stencil, aspects, NULL, push, capacity, written);
}

static int encode_vertex_state(const struct osvgpu_wddm_draw *d,
    const struct osvgpu_draw_allocation *alloc,size_t allocation_count,
    uint32_t *push,size_t capacity,size_t *written, int depth_packet)
{
    uint32_t attributes[32],instance[32]={0},frequency[32]={0};size_t n=0;
    if(written)*written=0;
    int status=draw_validate(d,alloc,allocation_count,NULL,depth_packet);
    if(status)return status;
    for(uint32_t i=0;i<32;i++)attributes[i]=(1u<<6)|(1u<<21)|(7u<<27);
    for(uint32_t i=0;i<d->attribute_count;i++){
        const struct osvgpu_draw_attribute *a=&d->attributes[i];
        if(a->offset>0x3fffu)return OSVGPU_DRAW_UNSUPPORTED;
        instance[a->slot]=a->per_instance;
        frequency[a->slot]=a->step_rate;
        attributes[a->reg]=vertex_attribute(a->format)|(a->offset<<7)|a->slot;
    }
    if(!push || !written || capacity<OSVGPU_C997_VERTEX_STATE_DWORDS)
        return OSVGPU_DRAW_INVALID;
    uint32_t object=0xc997;
    vertex_method(push,&n,0,&object,1);
    for(uint32_t i=0;i<32;i++){
        uint32_t stream[4]={0},size[2]={0};
        if(i<d->buffer_count && d->buffers[i].allocation!=OSVGPU_DRAW_UNBOUND){
            const struct osvgpu_draw_buffer *b=&d->buffers[i];
            const struct osvgpu_draw_allocation *a=&alloc[b->allocation];
            /* Validation bounds the last stepped fetch, including this base. */
            uint64_t offset=(uint64_t)b->offset+
                (instance[i]?(uint64_t)d->first_instance*b->stride:0);
            uint64_t va=a->gpu_va+offset,bytes=(uint64_t)a->width-offset;
            stream[0]=(1u<<12)|b->stride;
            stream[1]=(uint32_t)(va>>32);stream[2]=(uint32_t)va;
            stream[3]=frequency[i];
            /* Ada uses byte sizes, not the older inclusive end address. */
            size[0]=(uint32_t)(bytes>>32);size[1]=(uint32_t)bytes;
        }
        vertex_method(push,&n,0x1c00+i*16,stream,4);
        vertex_method(push,&n,0x0600+i*8,size,2);
    }
    vertex_method(push,&n,0x1880,instance,32);
    vertex_method(push,&n,0x1160,attributes,32);
    *written=n;
    return 0;
}

int osvgpu_encode_c997_vertex_state(const struct osvgpu_wddm_draw *d,
    const struct osvgpu_draw_allocation *alloc,size_t allocation_count,
    uint32_t *push,size_t capacity,size_t *written)
{
    return encode_vertex_state(d, alloc, allocation_count, push, capacity, written, 0);
}

/* Where the Vulkan path differs from the D3D draw packet. */
struct c997_vulkan {
    uint32_t hw_primitive; /* Nonzero replaces the D3D topology's code. */
    /* D3D restarts every indexed strip; Vulkan only when asked to. */
    uint32_t primitive_restart;
    uint32_t polygon_mode; /* Nonzero replaces fill with C997 POINT or LINE. */
    /* The viewport transform's signed Y and Z scales. The D3D packet that is
     * validated holds their magnitudes with the D3D signs. */
    uint32_t scale_y, scale_z;
    uint32_t negative_one_to_one;
    /* Nonzero: primitives are clipped to the viewport's X and Y extent. */
    uint32_t clip_viewport;
    /* Nonzero: the index view's bound, where one allocation also holds the
     * vertices and its view width is the vertex bound. */
    uint32_t index_bytes;
    const struct osvgpu_wddm_spirv_depth_stencil_draw *depth_stencil;
};

/* float32 bits with a magnitude of at most 65536 (finite_bounded) as a fixed
 * point value with 24 fraction bits, truncated. The miniport uses no floating
 * point here. */
static int64_t viewport_fixed24(uint32_t bits)
{
    const uint32_t exponent = (bits >> 23) & 0xffu;
    uint64_t mantissa = bits & 0x7fffffu;
    if (exponent) mantissa |= 0x800000u;
    /* value = mantissa * 2^(e - 150), e = max(exponent, 1). */
    const int shift = (int)(exponent ? exponent : 1u) - 126;
    const uint64_t magnitude = shift >= 0 ? mantissa << shift :
        shift > -64 ? mantissa >> -shift : 0;
    return bits >> 31 ? -(int64_t)magnitude : (int64_t)magnitude;
}

/* The first pixel of the target whose centre is at or past "edge". */
static uint32_t viewport_first_pixel(int64_t edge, uint32_t size)
{
    const int64_t half_pixel = INT64_C(1) << 23, one = INT64_C(1) << 24;
    const int64_t past = edge - half_pixel;
    if (past <= 0) return 0;
    const uint64_t pixel = (uint64_t)(past + one - 1) >> 24;
    return pixel < size ? (uint32_t)pixel : size;
}

/* One axis of the viewport clip rectangle, (width << 16) | start: the pixels of
 * the target whose centres lie in [offset - |scale|, offset + |scale|). */
static uint32_t viewport_clip_axis(uint32_t offset, uint32_t scale, uint32_t size)
{
    const int64_t centre = viewport_fixed24(offset);
    const int64_t half = viewport_fixed24(scale & 0x7fffffffu);
    const uint32_t start = viewport_first_pixel(centre - half, size);
    const uint32_t end = viewport_first_pixel(centre + half, size);
    return start | ((end > start ? end - start : 0u) << 16);
}

static int encode_viewport_state(const struct osvgpu_wddm_draw *d,
    const struct osvgpu_draw_allocation *alloc,size_t allocation_count,
    uint32_t *push,size_t capacity,size_t *written, const struct c997_vulkan *vulkan,
    const struct osvgpu_draw_viewport *viewports)
{
    size_t n=0;uint32_t transform[8],clip[4],v[3];
    if(written)*written=0;
    int status=draw_validate(d,alloc,allocation_count,NULL,vulkan && d && d->depth_control);
    if(status)return status;
    uint32_t slots = 1;
    if (viewports) {
        slots = 0;
        for (uint32_t i = 0; i < OSVGPU_DRAW_VIEWPORTS; ++i)
            slots += !zero(viewports[i].scissor, sizeof(viewports[i].scissor));
    }
    const size_t viewport_words = OSVGPU_C997_VIEWPORT_STATE_DWORDS - 14u + slots * 14u;
    if(!push || !written || capacity < viewport_words)
        return OSVGPU_DRAW_INVALID;
    v[0]=0xc997;vertex_method(push,&n,0,v,1);
    transform[6]=0x6420; /* +X,+Y,+Z,+W swizzle */
    transform[7]=0; /* default snap-grid precision */
    if (viewports) {
        /* Empty slots have an empty scissor regardless of prior transforms.
         * The register-bank strides come from NV9097. */
        for (uint32_t i = 0; i < OSVGPU_DRAW_VIEWPORTS; ++i) {
            const struct osvgpu_draw_viewport *vp = &viewports[i];
            if (zero(vp->scissor, sizeof(vp->scissor)))
                continue;
            memcpy(transform, vp->scale, sizeof(vp->scale));
            memcpy(transform + 3, vp->offset, sizeof(vp->offset));
            clip[0] = viewport_clip_axis(vp->offset[0], vp->scale[0], d->width);
            clip[1] = viewport_clip_axis(vp->offset[1], vp->scale[1], d->height);
            clip[2] = vp->depth_min;
            clip[3] = vp->depth_max;
            vertex_method(push, &n, 0x0a00 + i * 32, transform, 8);
            vertex_method(push, &n, 0x0c00 + i * 16, clip, 4);
        }
    } else {
        for (uint32_t i = 0; i < 3; ++i) {
            transform[i] = d->viewport_scale[i];
            transform[i+3] = d->viewport_offset[i];
        }
        if (vulkan) {
            transform[1] = vulkan->scale_y;
            transform[2] = vulkan->scale_z;
        }
        vertex_method(push, &n, 0x0a00, transform, 8);
        clip[0] = d->width << 16;
        clip[1] = d->height << 16;
        /* The viewport clip rectangle bounds the Vulkan guard band. */
        if (vulkan && vulkan->clip_viewport)
            for (uint32_t axis = 0; axis < 2; ++axis)
                clip[axis] = viewport_clip_axis(transform[3 + axis], transform[axis],
                    axis ? d->height : d->width);
        clip[2] = d->depth_min;
        clip[3] = d->depth_max;
        vertex_method(push, &n, 0x0c00, clip, 4);
    }
    for(uint32_t i=0;i<16;i++){
        v[0]=i==0;v[1]=v[2]=0;
        if (viewports) {
            const int32_t *r = viewports[i].scissor;
            v[0] = 1;
            v[1] = (uint32_t)r[0] | ((uint32_t)r[2] << 16);
            v[2] = (uint32_t)r[1] | ((uint32_t)r[3] << 16);
        } else if(i==0){
            v[1]=d->width<<16;v[2]=d->height<<16;
            if(d->flags&OSVGPU_DRAW_SCISSOR){
                v[1]=(uint32_t)d->scissor[0]|((uint32_t)d->scissor[2]<<16);
                v[2]=(uint32_t)d->scissor[1]|((uint32_t)d->scissor[3]<<16);
            }
        }
        vertex_method(push,&n,0x0e00+i*16,v,3);
    }
    const uint32_t zero_to_one = !(vulkan && vulkan->negative_one_to_one);
    v[0]=zero_to_one;vertex_method(push,&n,0x0d7c,v,1);
    v[0]=0;vertex_method(push,&n,0x13ac,v,1); /* upper left, no flip */
    vertex_method(push,&n,0x1924,v,1); /* half-integer pixel centers */
    v[0]=1;vertex_method(push,&n,0x192c,v,1); /* scale/offset enabled */
    /* Clamp pixel depth in both modes. With Z clipping disabled, use XY
     * frustum clipping (including W), a wide Z guardband and the
     * viewport depth range for clamping. */
    v[0]=(1u<<3)|(1u<<4);
    if(d->flags&OSVGPU_DRAW_NO_DEPTH_CLIP)
        v[0]|=(1u<<16)|(2u<<11)|(1u<<1);
    else
        v[0]|=zero_to_one|(3u<<11)|(2u<<1);
#if OSVGPU_INTERNAL_POINT_LIST
    if (vulkan && d->topology == 1)
        v[0] |= 1u << 10; /* LINE_POINT_CULL_GUARDBAND_SCALE_1 */
#endif
    vertex_method(push,&n,0x193c,v,1);
    v[0]=0;vertex_method(push,&n,0x1004,v,1);
    v[1]=0;vertex_method(push,&n,0x0df8,v,2); /* window offsets */
    vertex_method(push,&n,0x194c,v,1); /* window clip disabled */
    v[0]=d->width<<16;v[1]=d->height<<16;
    vertex_method(push,&n,0x0ff4,v,2); /* surface clip */
    *written=n;return 0;
}


int osvgpu_encode_c997_viewport_state(const struct osvgpu_wddm_draw *d,
    const struct osvgpu_draw_allocation *alloc, size_t allocation_count,
    uint32_t *push, size_t capacity, size_t *written)
{
    return encode_viewport_state(d, alloc, allocation_count, push, capacity, written, NULL, NULL);
}

static void emit_color_target(uint32_t *push, size_t *words, unsigned slot,
    const struct osvgpu_draw_allocation *target)
{
    const uint32_t method = 0x0800 + slot*64;
    const struct osvgpu_draw_allocation empty = {0};
    if (!target) target = &empty; /* Count-only pass. */
    const int tiled = target->flags != 0;
    const uint32_t address[] = { (uint32_t)(target->gpu_va >> 32),(uint32_t)target->gpu_va };
    const osvgpu_typed_color_target typed = spirv_typed_target(target);
    const uint32_t texel_bytes = typed.texel_bytes ? typed.texel_bytes :
        osvgpu_color_texel_bytes(osvgpu_rgba8_storage_format(target->format));
    const uint32_t storage_height =
        target->height * osvgpu_msaa_height_scale(osvgpu_color_samples(target->flags));
    const uint32_t extent[] = {
        tiled ? target->pitch / texel_bytes : target->pitch, storage_height
    };
    /* C997 A8BL8GL8RL8 / A8RL8GL8BL8 select linear blending and sRGB stores. */
    const uint32_t layout[] = { typed.method ? typed.method : draw_target_format(target->format),
        tiled ? 0 : 0x1000 };
    const uint32_t surface[] = { 1,tiled ? target->pitch*((storage_height+7u)&~7u)/4 : 0,0 };
    vertex_method(push,words,method,address,2);
    vertex_method(push,words,method+8,extent,2);
    vertex_method(push,words,method+16,layout,2);
    vertex_method(push,words,method+24,surface,3);
}

static uint32_t color_write_mask(uint32_t mask)
{
    uint32_t value=0;
    for(unsigned c=0;c<4;c++)value|=((mask>>c)&1u)<<(c*4);
    return value;
}

static void emit_color_attachments(const struct osvgpu_draw_allocation *targets,
    const uint32_t *write_masks, unsigned count, uint32_t *push, size_t *written)
{
    const uint32_t c997=0xc997, enable=1, disable=0;
    vertex_method(push,written,0,&c997,1);
    vertex_method(push,written,0x0fac,&enable,1);
    vertex_method(push,written,0x0f90,&disable,1);
    uint32_t route=count;
    for (unsigned i=0;i<count;i++) {
        emit_color_target(push,written,i,targets ? &targets[i] : NULL);
        const uint32_t mask=write_masks ? color_write_mask(write_masks[i]) : 0;
        vertex_method(push,written,0x1a00+i*4,&mask,1);
        route|=i<<(4+i*3);
    }
    vertex_method(push,written,0x121c,&route,1);
}

static int validate_color_attachments(const struct osvgpu_draw_allocation *targets,
    const uint32_t *write_masks, unsigned count)
{
    if (!targets || !write_masks || !count || count>8)
        return OSVGPU_DRAW_INVALID;
    for (unsigned i=0;i<count;i++) {
        const struct osvgpu_draw_allocation *a=&targets[i];
        struct osvgpu_draw_allocation storage = *a;
        storage.format = osvgpu_rgba8_storage_format(a->format);
        if (osvgpu_color_samples(storage.flags) != 1 || !color_target(&storage) ||
            !(osvgpu_color_target_format(a->format) || spirv_typed_target(a).method) ||
            write_masks[i]>15 ||
            a->width!=targets[0].width || a->height!=targets[0].height)
            return OSVGPU_DRAW_INVALID;
        for (unsigned j=0;j<i;j++) {
            const struct osvgpu_draw_allocation *b=&targets[j];
            if (a->gpu_va < b->gpu_va+b->bytes && b->gpu_va < a->gpu_va+a->bytes)
                return OSVGPU_DRAW_INVALID;
        }
    }
    return 0;
}

int osvgpu_encode_c997_color_attachments(const struct osvgpu_draw_allocation *targets,
    const uint32_t *write_masks, unsigned count, uint32_t *push,size_t capacity,size_t *written)
{
    if (written) *written = 0;
    if (!push || !written || capacity < 8u + 15u*count ||
        validate_color_attachments(targets, write_masks, count))
        return OSVGPU_DRAW_INVALID;
    emit_color_attachments(targets, write_masks, count, push, written);
    return 0;
}

static int encode_target_state(const struct osvgpu_wddm_draw *d,
    const struct osvgpu_draw_allocation *alloc,size_t allocation_count,
    uint32_t *push,size_t capacity,size_t *written, int depth_packet)
{
    size_t n=0;uint32_t v[3];
    if(written)*written=0;
    int status=draw_validate(d,alloc,allocation_count,NULL,depth_packet);
    if(status)return status;
    if(!push || !written || capacity<OSVGPU_C997_TARGET_STATE_DWORDS)
        return OSVGPU_DRAW_INVALID;
    v[0]=0xc997;vertex_method(push,&n,0,v,1);
    const int depth_only=!!(d->flags&OSVGPU_DRAW_DEPTH_ONLY);
    if(!depth_only) {
        struct osvgpu_draw_allocation target = alloc[d->target];
        target.format = d->format;
        emit_color_target(push,&n,0,&target);
    }
    /* Same target layout as the pixel-verified clear path, without loading
     * an MME program or issuing a clear. SPA version is unrelated to SPH. */
    static const uint32_t state[][2]={
        {0x1534,1}, /* anti-alias rasterization enabled even at one sample */
        {0x15d0,0}, /* one sample */
        {0x19e0,0}, /* color compression disabled */
        {0x0310,1}, /* SPA version */
        {0x121c,1}, /* target count one, output zero maps to target zero */
        {0x1a00,0x1111}, /* all four color channels */
        {0x0f90,1}, /* common color write mask */
        {0x135c,0}, /* per-target ROP control */
        {0x0fac,1}, /* MRT routing enabled */
        {0x1558,1}, /* unconditional rendering */
        {0x1944,0}, /* use render enable */
        {0x15cc,0}, /* layer zero */
    };
    for(size_t i=0;i<sizeof(state)/sizeof(state[0]);i++) {
        uint32_t value=state[i][1];
        if (state[i][0] == 0x15d0) {
            const uint32_t flags = alloc[d->target].flags;
            value = osvgpu_c997_msaa_mode((d->flags & OSVGPU_DRAW_DEPTH_ONLY) ?
                osvgpu_depth_samples(flags) : osvgpu_color_samples(flags));
        }
        if(state[i][0]==0x121c && depth_only)value=0;
        if(state[i][0]==0x1a00)value=color_write_mask(d->blend.write_mask);
        vertex_method(push,&n,state[i][0],&value,1);
    }
    *written=n;return 0;
}

int osvgpu_encode_c997_target_state(const struct osvgpu_wddm_draw *d,
    const struct osvgpu_draw_allocation *alloc,size_t allocation_count,
    uint32_t *push,size_t capacity,size_t *written)
{
    return encode_target_state(d, alloc, allocation_count, push, capacity, written, 0);
}

/* DDI alpha-only constant factors have no D3D method aliases. Use the
 * documented GL constant-alpha encodings; all other admitted values match
 * their explicit D3D aliases in clc997.h. */
static uint32_t blend_coefficient(uint32_t factor)
{return factor==20?0xc003u:factor==21?0xc004u:factor;}

static void emit_blend_equation(unsigned target, const struct osvgpu_draw_blend *blend,
    uint32_t *push, size_t *written)
{
    if (!blend->enable) return;
    const uint32_t equation[] = {
        1, blend->color_op, blend_coefficient(blend->color_src),
        blend_coefficient(blend->color_dst), blend->alpha_op,
        blend_coefficient(blend->alpha_src), blend_coefficient(blend->alpha_dst),
    };
    vertex_method(push,written,0x1e00 + target*32,equation,7);
}

int osvgpu_encode_c997_blend_equation(unsigned target,
    const struct osvgpu_draw_blend *blend, uint32_t *push, size_t capacity,
    size_t *written)
{
    if (written) *written = 0;
    if (!written || !push || target >= 8 || !osvgpu_blend_valid(blend))
        return OSVGPU_DRAW_INVALID;
    if (!blend->enable) return 0;
    if (capacity < OSVGPU_C997_BLEND_EQUATION_DWORDS)
        return OSVGPU_DRAW_INVALID;

    emit_blend_equation(target, blend, push, written);
    return 0;
}

/* A nonzero index_width narrows the index view below the allocation view. */
static int validate_index(const struct osvgpu_wddm_draw *draw,
    const struct osvgpu_draw_index *index, const struct osvgpu_draw_allocation *alloc,
    size_t count, uint32_t index_width, int allow_uint8, uint32_t *reason)
{
    if(!alloc || !draw->count || index->allocation>=count || count>OSVGPU_DRAW_MAX_ALLOCATIONS)
        return reject(reason,1,OSVGPU_DRAW_INVALID);
    const struct osvgpu_draw_allocation *ib=&alloc[index->allocation];
    const uint32_t element = index->format == 57 ? 2u : index->format == 42 ? 4u :
        allow_uint8 && index->format == 62 ? 1u : 0u;
    if(!element || !buffer(ib) || index->offset%element ||
       (uint64_t)index->offset+((uint64_t)draw->first+draw->count)*element>
           (index_width?index_width:ib->width))
        return reject(reason,12,OSVGPU_DRAW_INVALID);
    return 0;
}

static struct osvgpu_draw_index legacy_index(const struct osvgpu_wddm_indexed_draw *packet)
{
    return (struct osvgpu_draw_index){packet->index_allocation,packet->index_offset,
        packet->index_format,packet->base_vertex};
}

struct tessellation_state {
    const struct osvgpu_tessellation_pair *pair;
    uint32_t hull, domain;
};

static int encode_tessellation_state(const struct tessellation_state *tess,
    const struct osvgpu_draw_allocation *alloc, uint32_t *push, size_t capacity,
    size_t *cursor)
{
    /* C997 uses zero-based domain and primitive encodings. Its spacing
     * field maps integer, fractional odd and fractional even to 0, 1, 2. */
    const struct osvgpu_tessellation_pair *pair = tess->pair;
    const uint32_t spacing = pair->partitioning == 1 ? 0 : pair->partitioning - 2;
    const uint32_t parameters = (pair->tessellator_domain - 1) | (spacing << 4) |
        ((pair->output_primitive - 1) << 8);
    const uint32_t patch_size = pair->input_control_points;
    vertex_method(push, cursor, 0x0320, &parameters, 1);
    vertex_method(push, cursor, 0x0dcc, &patch_size, 1);
    const struct osvgpu_compiled_program *stages[] = {&tess->pair->hull, &tess->pair->domain};
    const uint32_t refs[] = {tess->hull, tess->domain};
    for (uint32_t i = 0; i < 2; ++i) {
        /* Resource-free shaders, with NVK's TCS/TES CB groups 1 and 2. */
        for (uint32_t slot = 0; slot < OSVGPU_DRAW_CBUF_SLOTS; ++slot)
            push[(*cursor)++] = 0x80000000u | (slot << 20) | ((0x2410u + (i + 1) * 32u) >> 2);
        size_t words;
        int status = osvgpu_encode_c997_graphics_program(alloc[refs[i]].gpu_va, i + 2,
            stages[i]->gprs, stages[i]->code_bytes, push + *cursor, capacity - *cursor, &words);
        if (status) return OSVGPU_DRAW_INVALID;
        *cursor += words;
    }
    return 0;
}

static int draw_bias_enabled(const struct osvgpu_wddm_draw *d)
{
    return d->topology >= 4 &&
        ((d->depth_bias | d->slope_scaled_depth_bias) & 0x7fffffffu);
}

static int emit_draw_control(const struct osvgpu_wddm_draw *d,
    const struct c997_vulkan *vulkan, int bias_enabled, uint32_t blend_enable,
    uint32_t *push, size_t capacity, size_t *written)
{
    size_t n = *written, part;
    static const uint32_t state[][2]={
        {0x16a8,0x00030003}, /* SPH current/oldest = 3 */
        {0x1794,0x00020002}, /* AAM current/oldest = 2 */
        {0x114c,0}, /* mesh off */
        {0x2000,0}, {0x2080,0x20}, {0x20c0,0x30}, {0x2100,0x40},
        {0x037c,1}, /* raster enabled */
        {0x0744,0}, /* stream output off */
        {0x0de8,0}, /* non-indexed primitive restart off */
        {0x12cc,0}, {0x12e8,0}, {0x12ec,0}, /* depth test/write, alpha test */
        {0x1380,0}, {0x1538,0}, /* stencil off, no depth target */
        {0x1360,0}, {0x19c4,0}, /* target-zero blend and logic op off */
        {0x1308,1}, /* reset D3D cull alias before explicit GL raster state */
        {0x020c,1}, /* aliased width enabled */
        {0x15e4,1}, /* enable polygon edges for triangle wireframe */
        {0x13b0,0x3f800000}, {0x13b4,0x3f800000}, /* one-pixel widths */
        {0x1418,0}, {0x1570,0}, {0x166c,0}, /* line mode, smoothing and stipple */
        {0x0dc0,0}, {0x0dc4,0}, {0x0dc8,0}, /* depth bias off */
        {0x0210,0}, {0x0f1c,0}, {0x196c,0}, /* ordinary PS coverage/depth */
        {0x0360,0x20164010}, {0x0364,0x20}, /* NVK PS subtile limits */
        {0x1118,0}, /* zero-based nonindexed vertex ID */
        {0x161c,0}, /* no vertex-ID-to-attribute copy */
        {0x1948,0}, /* topology from draw-control begin state */
        {0x021c,0x1017}, /* invalidate instruction/data/constant caches */
    };
    /* Fetch start is independent of the shader-visible draw ordinal. */
    for(size_t i=0;i<sizeof(state)/sizeof(state[0]);i++) {
        uint32_t method=state[i][0];
        uint32_t value=method==0x1360?blend_enable:state[i][1];
        /* Direct3D aliased lines (line lists and strips, and triangle edges
         * in wireframe) use diamond-exit coverage, not one pixel wide quads. */
        if(method==0x1418 && (d->topology==2 || d->topology==3 ||
                              (d->flags&OSVGPU_DRAW_WIREFRAME)))
            value=1;
        if(method==0x1570 && (d->flags&OSVGPU_DRAW_SMOOTH_LINE))
            value=1;
        if(bias_enabled && (method==0x0dc4 || method==0x0dc8))
            value=1;
        if(d->depth_control){
            if(method==0x12cc || method==0x12e8 || method==0x1538)continue;
            if(method==0x1380){
                const struct osvgpu_stencil_state *stencil =
                    (d->depth_control & OSVGPU_DRAW_STENCIL_ENABLE) ? &d->stencil : NULL;
                const struct osvgpu_spirv_stencil_face *back =
                    stencil && vulkan && vulkan->depth_stencil ?
                    &vulkan->depth_stencil->back : NULL;
                if (push) {
                    const int status = encode_stencil_state(stencil, back, push+n, capacity-n, &part);
                    if (status) return status;
                } else {
                    part = stencil ? OSVGPU_C997_STENCIL_STATE_DWORDS : 1u;
                }
                n+=part;
                continue;
            }
            /* Inline small state values to keep the worst-case depth draw
             * within the existing 768-dword scheduler buffer. */
            if(value<=0x1fffu){
                if (push) push[n]=0x80000000u|(value<<16)|(method>>2);
                ++n;
                continue;
            }
        }
        vertex_method(push,&n,method,&value,1);
    }
    *written = n;
    return 0;
}

static size_t draw_tail_words(const struct osvgpu_wddm_draw *d, int indexed,
    int msaa, int geometry, int tess, const struct c997_vulkan *vulkan, int bias_enabled,
    int blend_enabled)
{
    /* Count the variable tail before writing to the scheduler buffer. */
    size_t tail=16u + (indexed?11u:3u) + OSVGPU_C997_PROGRAM_DWORDS +
        (d->ps==OSVGPU_DRAW_UNBOUND?2u:OSVGPU_C997_PROGRAM_DWORDS);
    const int alpha_coverage = !!(d->flags & OSVGPU_DRAW_ALPHA_COVERAGE);
    if (alpha_coverage) tail += 8u;
    if (geometry) tail += OSVGPU_C997_PROGRAM_DWORDS + 2u + OSVGPU_DRAW_CBUF_SLOTS;
    if (tess) tail += 4u + 2u * (OSVGPU_C997_PROGRAM_DWORDS + OSVGPU_DRAW_CBUF_SLOTS);
    tail+=blend_enabled?7u + OSVGPU_C997_BLEND_EQUATION_DWORDS:0u;
    tail+=bias_enabled?7u:0u;
    /* Points of a point topology or of point polygon mode. */
    const int points=d->topology==1 || (vulkan && vulkan->polygon_mode==0x1b00u);
    tail+=points?5u:0u;
    const uint32_t sample_mask = osvgpu_draw_sample_mask(d->flags);
    const int msaa_stencil = msaa && (d->depth_control & OSVGPU_DRAW_STENCIL_ENABLE);
    if (msaa) tail += 15u;
    if (msaa_stencil) tail += 2u;
    if (msaa && sample_mask) tail += 5u;
    for(uint32_t stage=0;stage<OSVGPU_DRAW_CBUF_STAGES;stage++){
        tail+=OSVGPU_DRAW_CBUF_SLOTS;
        uint32_t mask=d->cb_mask[stage];
        while(mask){tail+=4;mask&=mask-1;}
    }
    return tail;
}

static int osvgpu_encode_c997_draw_internal(const struct osvgpu_wddm_draw *d,
    const struct osvgpu_draw_allocation *alloc,size_t allocation_count,
    uint32_t *push,size_t capacity,size_t *written,const uint32_t *pool_bind,
    const struct osvgpu_draw_index *indexed, uint32_t index_first, uint32_t index_count,
    const uint32_t *mrt_state,size_t mrt_words,
    const struct osvgpu_wddm_geometry_draw *geometry,
    const struct tessellation_state *tess, const struct c997_vulkan *vulkan,
    const struct osvgpu_draw_viewport *viewports)
{
    size_t n=0,part=0;uint32_t v[2];
    if(written)*written=0;
    if(!written || !push || capacity<OSVGPU_C997_DRAW_MAX_DWORDS)
        return OSVGPU_DRAW_INVALID;
    const int depth_packet = vulkan && d && d->depth_control;
    int status=encode_vertex_state(d,alloc,allocation_count,push,capacity,&part,depth_packet);
    if(status)return status;
    n+=part;
    if(pool_bind){
        memcpy(push+n,pool_bind,OSVGPU_TEXTURE_POOL_BIND_WORDS*sizeof(uint32_t));
        n+=OSVGPU_TEXTURE_POOL_BIND_WORDS;
        if(vulkan){
            /* The application's CPU or a copy may have written the texels. */
            const uint32_t zero_value=0;
            vertex_method(push,&n,0x0110,&zero_value,1); /* WAIT_FOR_IDLE */
            vertex_method(push,&n,0x1288,&zero_value,1); /* Invalidate texture data */
        }
    }
    encode_target_state(d,alloc,allocation_count,push+n,capacity-n,&part,depth_packet);n+=part;
    status = encode_viewport_state(d, alloc, allocation_count, push+n, capacity-n,
        &part, vulkan, viewports);
    if (status) return status;
    n += part;
    const int bias_enabled = draw_bias_enabled(d);
    status = emit_draw_control(d, vulkan, bias_enabled, d->blend.enable, push, capacity, &n);
    if (status) return status;
    const uint32_t flags = alloc[d->target].flags;
    const uint32_t samples = d->flags & OSVGPU_DRAW_DEPTH_ONLY ?
        osvgpu_depth_samples(flags) : osvgpu_color_samples(flags);
    const int msaa = samples > 1;
    if(d->depth_control){
        const struct osvgpu_draw_allocation *zs=
            &alloc[(d->depth_control & OSVGPU_DRAW_DEPTH_INDEX_MASK)-1];
        status=encode_depth_state(zs->gpu_va,zs->width,zs->height,zs->pitch,
            (uint32_t)zs->bytes,zs->format,(d->depth_control >> OSVGPU_DRAW_DEPTH_COMPARE_SHIFT)&15u,
            !!(d->depth_control & OSVGPU_DRAW_DEPTH_WRITE),samples,push+n,capacity-n,&part);
        if(status)return status;
        n+=part;
    }
    if(draw_tail_words(d, indexed != NULL, msaa, geometry != NULL, tess != NULL, vulkan,
            bias_enabled, d->blend.enable) + mrt_words > capacity - n)
        return OSVGPU_DRAW_UNSUPPORTED;
    const int alpha_coverage = !!(d->flags & OSVGPU_DRAW_ALPHA_COVERAGE);
    const int points = d->topology == 1 || (vulkan && vulkan->polygon_mode == 0x1b00u);
    const uint32_t sample_mask = osvgpu_draw_sample_mask(d->flags);
    const int msaa_stencil = msaa && (d->depth_control & OSVGPU_DRAW_STENCIL_ENABLE);
    const uint32_t full_mask[4] = {0xffffu, 0xffffu, 0xffffu, 0xffffu};
    if(points){
        const uint32_t point_size=0x3f800000;
        vertex_method(push,&n,0x1518,&point_size,1);
        push[n++]=0x80000000u|(0x1910u>>2); /* Disable shader point size. */
        push[n++]=0x80010000u|(0x1520u>>2); /* Square points. */
        push[n++]=0x80000000u|(0x1604u>>2); /* Preserve shader attributes. */
    }
    if(bias_enabled){
        /* C997 depth-format-dependent constant units, slope and signed clamp. */
        push[n++]=0x80010000u|(0x1110u>>2);
        vertex_method(push,&n,0x156c,&d->slope_scaled_depth_bias,1);
        vertex_method(push,&n,0x15bc,&d->depth_bias,1);
        vertex_method(push,&n,0x187c,&d->depth_bias_clamp,1);
    }
    if(d->blend.enable) {
        uint32_t enable=1;
        vertex_method(push,&n,0x12e4,&enable,1);
        vertex_method(push,&n,0x131c,d->blend.constant,4);
        status=osvgpu_encode_c997_blend_equation(0,&d->blend,push+n,capacity-n,&part);
        if(status)return status;
        n+=part;
    }
    v[0]=indexed?(uint32_t)indexed->base_vertex:0;v[1]=0;
    vertex_method(push,&n,0x1434,v,2); /* base vertex and instance */
    v[0]=vulkan ? vulkan->primitive_restart :
        indexed && (d->topology==3 || d->topology==5);
    v[1]=indexed ? (indexed->format == 62 ? 0xffu :
        indexed->format == 57 ? 0xffffu : 0xffffffffu) : 0;
    vertex_method(push,&n,0x1644,v,2); /* reset restart on nonindexed/list draws */
    uint32_t raster[3]={
        (d->flags&(OSVGPU_DRAW_CULL_FRONT|OSVGPU_DRAW_CULL_BACK))?1u:0u,
        (d->flags&OSVGPU_DRAW_FRONT_CCW)?0x901u:0x900u,
        (d->flags&OSVGPU_DRAW_CULL_FRONT)?0x404u:0x405u,
    };
    vertex_method(push,&n,0x1918,raster,3);
    v[0]=v[1]=vulkan && vulkan->polygon_mode ? vulkan->polygon_mode :
        (d->flags&OSVGPU_DRAW_WIREFRAME)?0x1b01u:0x1b02u;
    vertex_method(push,&n,0x0dac,v,2);
    /* Bind or explicitly unbind every D3D CB slot in each stage group.
     * Selectors use only kernel-resolved addresses and validated byte sizes. */
    for(uint32_t stage=0;stage<OSVGPU_DRAW_CBUF_STAGES;stage++){
        uint32_t group=stage==0?0:4;
        for(uint32_t slot=0;slot<OSVGPU_DRAW_CBUF_SLOTS;slot++){
            uint32_t binding=slot<<4;
            if(d->cb_mask[stage]&(1u<<slot)){
                const struct osvgpu_draw_cbuf *cb=&d->cbufs[stage][slot];
                uint64_t address=alloc[cb->allocation].gpu_va+cb->offset;
                uint32_t selector[3]={cb->bytes,(uint32_t)(address>>32),(uint32_t)address};
                vertex_method(push,&n,0x2380,selector,3);binding|=1;
            }
            /* NVA06F DMA_IMMD: opcode4,13-bit inline data, subchannel0.
             * Every slot binding is at most0xd1. This preserves all28
             * explicit bind/unbind writes while saving28 push dwords. */
            push[n++]=0x80000000u|(binding<<16)|((0x2410+group*32)>>2);
        }
    }
    osvgpu_encode_c997_program(alloc[d->vs].gpu_va,1,d->vs_gprs,d->vs_bytes,
        push+n,capacity-n,&part);n+=part;
    if (tess) {
        status = encode_tessellation_state(tess, alloc, push, capacity, &n);
        if (status) return status;
    }
    if (geometry) {
        /* Group 3 belongs to GS. Explicitly unbind every D3D CB slot
         * before enabling the resource-free shader on the shared channel. */
        for (uint32_t slot = 0; slot < OSVGPU_DRAW_CBUF_SLOTS; ++slot)
            push[n++] = 0x80000000u | (slot << 20) | ((0x2410u + 3u * 32u) >> 2);
        const uint32_t gs_mode = 0; /* C997 SET_GS_MODE TYPE_ANY */
        vertex_method(push, &n, 0x0208, &gs_mode, 1);
        status = osvgpu_encode_c997_program(alloc[geometry->gs].gpu_va,
            OSVGPU_SHADER_GEOMETRY, geometry->gs_gprs, geometry->gs_bytes,
            push+n, capacity-n, &part);
        if (status) return OSVGPU_DRAW_INVALID;
        n += part;
    }
    if(d->ps!=OSVGPU_DRAW_UNBOUND){
        osvgpu_encode_c997_program(alloc[d->ps].gpu_va,0,d->ps_gprs,d->ps_bytes,
            push+n,capacity-n,&part);n+=part;
    }else{
        const uint32_t disabled_fragment=0x50;
        vertex_method(push,&n,0x2140,&disabled_fragment,1);
    }
    for(size_t i=0;i<mrt_words;i++)push[n++]=mrt_state[i];
    if (msaa) {
        /* Four D3D standard positions, in sixteenths of a pixel, repeated
         * for each pixel of the 2x2 sample-location grid. */
        const uint32_t first = samples == 8 ? 0x359db759u : 0xeaa26e26u;
        const uint32_t second = samples == 8 ? 0x1ffb71d3u : first;
        const uint32_t positions[4] = {first, second, first, second};
        /* Like NVK, use identical low sample bits at all four pixel parities. */
        const uint32_t mask[4] = {sample_mask, sample_mask, sample_mask, sample_mask};
        vertex_method(push, &n, 0x11e0, positions, 4);
        vertex_method(push, &n, 0x0fbc, sample_mask ? mask : full_mask, 4);
        if (msaa_stencil) {
            /* The storage is uncompressed, as the 4x clear says too. */
            const uint32_t uncompressed = 0;
            vertex_method(push, &n, 0x111c, &uncompressed, 1);
        }
    }
    if (alpha_coverage) {
        /* The target enables AA rasterization in 1x mode. Qualify coverage
         * by AA enable and the pixel shader's sample-mask output state. */
        const uint32_t coverage_override = 3, enable = 1;
        vertex_method(push, &n, 0x16b4, &coverage_override, 1);
        vertex_method(push, &n, 0x153c, &enable, 1);
    }
    static const uint32_t topology[6]={0,0,1,3,4,5};
    v[0]=(tess ? 0xeu : vulkan && vulkan->hw_primitive ? vulkan->hw_primitive :
        topology[d->topology]) | (1u<<9);v[1]=d->instances;
    vertex_method(push,&n,0x0260,v,2); /* first primitive and instance, hardware iteration */
    if(indexed){
        const struct osvgpu_draw_allocation *ib=&alloc[indexed->allocation];
        uint64_t address=ib->gpu_va+indexed->offset;
        uint64_t bytes=(uint64_t)(vulkan && vulkan->index_bytes ?
            vulkan->index_bytes : ib->width)-indexed->offset;
        v[0]=(uint32_t)(address>>32);v[1]=(uint32_t)address;
        vertex_method(push,&n,0x17c8,v,2);
        v[0]=(uint32_t)(bytes>>32);v[1]=(uint32_t)bytes;
        vertex_method(push,&n,0x0238,v,2);
        v[0] = indexed->format == 62 ? 0u : indexed->format == 57 ? 1u : 2u;
        vertex_method(push,&n,0x17d8,v,1);
        v[0]=index_first;v[1]=index_count;
        vertex_method(push,&n,0x0268,v,2);
    }else{
        v[0]=d->first;v[1]=d->count;
        vertex_method(push,&n,0x0270,v,2); /* atomic begin/draw/end */
    }
    if (msaa) {
        const uint32_t centers[4] = {0x88888888u, 0x88888888u, 0x88888888u, 0x88888888u};
        vertex_method(push, &n, 0x11e0, centers, 4);
        if (sample_mask)
            vertex_method(push, &n, 0x0fbc, full_mask, 4);
    }
    if (alpha_coverage) {
        const uint32_t disable = 0;
        vertex_method(push, &n, 0x153c, &disable, 1);
        /* Leave no A2C qualification state for subsequent draws. */
        vertex_method(push, &n, 0x16b4, &disable, 1);
    }
    *written=n;return 0;
}

int osvgpu_encode_c997_draw(const struct osvgpu_wddm_draw *d,
    const struct osvgpu_draw_allocation *a,size_t count,
    uint32_t *push,size_t capacity,size_t *written)
{return osvgpu_encode_c997_draw_internal(d,a,count,push,capacity,written,NULL,NULL,0,0,NULL,0,NULL,NULL,0,NULL);}

static int osvgpu_encode_c997_spirv_draw_internal(const struct osvgpu_spirv_graphics *pipeline,
    const struct osvgpu_spirv_draw *state, const struct osvgpu_draw_allocation *alloc,
    size_t allocation_count, uint32_t instances, const struct osvgpu_draw_index *index,
    const struct osvgpu_spirv_uniform_binding *uniform, size_t draw_refs,
    const struct osvgpu_spirv_raster_state *raster,
    const struct osvgpu_spirv_output_state *output, uint32_t shared_index_bytes,
    uint32_t depth_control, const struct osvgpu_spirv_depth_bias *bias,
    const struct osvgpu_wddm_spirv_depth_stencil_draw *depth_stencil,
    const struct osvgpu_wddm_spirv_instance_draw *instance,
    const uint32_t *pool_bind, uint32_t *push, size_t capacity, size_t *written)
{
    if (written) *written = 0;
    if (!pipeline || !state || !alloc ||
        pipeline->vertex.stage != OSVGPU_SHADER_VERTEX ||
        pipeline->fragment.stage != OSVGPU_SHADER_PIXEL ||
        pipeline->vertex.sm != 89 || pipeline->fragment.sm != 89 ||
        pipeline->vertex.local_bytes || pipeline->fragment.local_bytes ||
        pipeline->vertex_inputs > 0xffffu || pipeline->vertex_outputs > 0xffffu ||
        (pipeline->fragment_inputs & ~pipeline->vertex_outputs) ||
        draw_refs !=
            (pipeline->vertex_inputs ? 4u : 3u) + (index && index->allocation != 3) +
                (depth_control != 0))
        return OSVGPU_DRAW_INVALID;
    /* Without depth, the one flagged target is the 4x colour attachment, or an
     * optimal colour render target drawn with the output packet. */
    const int msaa4_color = OSVGPU_INTERNAL_RGBA8_MSAA4 &&
        alloc[0].flags == OSVGPU_UMD_RESOURCE_RGBA8_4X;
    if ((!output || (depth_control && !pool_bind) || !spirv_optimal_color_target(&alloc[0])) &&
        ((!depth_control && alloc[0].flags && !msaa4_color) ||
            alloc[0].format != OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM))
        return OSVGPU_DRAW_UNSUPPORTED;

    /* The existing packet carries the D3D sign convention. Encode the Vulkan
     * Y scale only on this private pushbuffer path. Without raster state the
     * transform is fixed to a positive height and the [0,1] depth range. */
    const uint32_t negative_one_to_one = !!(state->stride & OSVGPU_SPIRV_DRAW_NEGATIVE_ONE_TO_ONE);
    if (negative_one_to_one && !OSVGPU_INTERNAL_SPIRV_DEPTH_CLIP_CONTROL)
        return OSVGPU_DRAW_INVALID;
    const uint32_t fixed_z_scale = negative_one_to_one ? 0x3f000000u : 0x3f800000u;
    const uint32_t fixed_z_offset = negative_one_to_one ? 0x3f000000u : 0;
    if (!state->scale[0] || !(state->scale[1] & UINT32_C(0x7fffffff)) ||
        (state->scale[0] & UINT32_C(0x80000000)) ||
        (!raster && ((state->scale[1] & UINT32_C(0x80000000)) ||
            state->scale[2] != fixed_z_scale || state->offset[2] != fixed_z_offset)))
        return OSVGPU_DRAW_INVALID;

    struct osvgpu_wddm_draw draw = {
        .magic = OSVGPU_WDDM_COMMAND_MAGIC, .version = OSVGPU_WDDM_COMMAND_VERSION,
        .size = sizeof(draw), .operation = OSVGPU_WDDM_COMMAND_DRAW,
        .target = 0, .vs = 1, .ps = 2,
        .vs_bytes = pipeline->vertex.code_bytes, .ps_bytes = pipeline->fragment.code_bytes,
        .vs_gprs = pipeline->vertex.gprs, .ps_gprs = pipeline->fragment.gprs,
        .width = alloc[0].width, .height = alloc[0].height,
        .pitch = alloc[0].pitch, .format = alloc[0].format,
        .topology = 4, .first = state->first_vertex, .count = state->vertex_count,
        .instances = instances, .flags = OSVGPU_DRAW_SCISSOR,
        .first_instance = instance ? instance->first_instance : 0,
        .depth_max = UINT32_C(0x3f800000), .depth_control = depth_control,
        .blend = { .write_mask = 15 },
    };
    memcpy(draw.viewport_scale, state->scale, sizeof(draw.viewport_scale));
    draw.viewport_scale[1] |= UINT32_C(0x80000000);
    /* A reversed depth range has a negative scale. The transform's magnitude
     * and the clamp range are what the shared validation bounds. */
    draw.viewport_scale[2] &= UINT32_C(0x7fffffff);
    memcpy(draw.viewport_offset, state->offset, sizeof(draw.viewport_offset));
    if (raster) {
        draw.depth_min = raster->depth_min;
        draw.depth_max = raster->depth_max;
    }
    memcpy(draw.scissor, state->scissor, sizeof(draw.scissor));
    if (bias) {
        /* osvgpu_draw_validate bounds the values before any method is written. */
        draw.depth_bias = bias->constant;
        draw.slope_scaled_depth_bias = bias->slope;
        draw.depth_bias_clamp = bias->clamp;
    }

    uint32_t stride = state->stride & ~OSVGPU_SPIRV_DRAW_NEGATIVE_ONE_TO_ONE;
    if (stride & OSVGPU_SPIRV_DRAW_NO_DEPTH_CLIP) {
        if (!OSVGPU_INTERNAL_SPIRV_DEPTH_CLIP_ENABLE) return OSVGPU_DRAW_INVALID;
        draw.flags |= OSVGPU_DRAW_NO_DEPTH_CLIP;
        stride &= ~OSVGPU_SPIRV_DRAW_NO_DEPTH_CLIP;
    }
    if (pipeline->vertex_inputs) {
        if (stride % 4) return OSVGPU_DRAW_INVALID;
        draw.buffer_count = 1;
        draw.buffers[0] = (struct osvgpu_draw_buffer){ .allocation = 3, .stride = stride };
        for (uint32_t location = 0; location < 16; location++) {
            if (!(pipeline->vertex_inputs & (1u << location))) continue;
            const uint32_t offset = state->vertex_offsets[location];
            if (offset % 4) return OSVGPU_DRAW_INVALID;
            draw.attributes[draw.attribute_count++] = (struct osvgpu_draw_attribute){
                .reg = location, .offset = offset, .format = 2, /* R32G32B32A32_FLOAT */
                .per_instance = instance && instance->per_instance,
                .step_rate = instance && instance->per_instance,
            };
        }
    }
    for (size_t i = 0; i < allocation_count; i++) {
        if (!mapped(&alloc[i])) return OSVGPU_DRAW_INVALID;
        for (size_t j = 0; j < i; j++) {
            if (alloc[i].gpu_va < alloc[j].gpu_va + alloc[j].bytes &&
                alloc[j].gpu_va < alloc[i].gpu_va + alloc[i].bytes)
                return OSVGPU_DRAW_INVALID;
        }
    }
    if (uniform) {
        uint32_t used = (1u << draw_refs) - 1u;
        for (uint32_t stage = 0; stage < 2; ++stage) {
            const struct osvgpu_spirv_uniform_binding *binding = &uniform[stage];
            if (!binding->range) {
                if (!zero(binding, sizeof(*binding))) return OSVGPU_DRAW_INVALID;
                continue;
            }
            if (binding->allocation < (instance ? 3u : draw_refs) ||
                binding->allocation >= allocation_count || binding->slot >= OSVGPU_DRAW_CBUF_SLOTS)
                return OSVGPU_DRAW_INVALID;
            const struct osvgpu_draw_allocation *buffer = &alloc[binding->allocation];
            if (binding->offset >= buffer->width || binding->range > buffer->width - binding->offset ||
                buffer->width > OSVGPU_SPIRV_UNIFORM_MAX_BYTES)
                return OSVGPU_DRAW_INVALID;
            used |= 1u << binding->allocation;
            draw.cb_mask[stage] = 1u << binding->slot;
            draw.cbufs[stage][binding->slot] = (struct osvgpu_draw_cbuf){
                .allocation = binding->allocation, .offset = binding->offset,
                .bytes = (buffer->width - binding->offset + 255u) & ~255u,
            };
        }
        if (instance && instance->draw_ids) {
            const size_t ref = allocation_count - 1u;
            const uint32_t bit = 1u << OSVGPU_SPIRV_DRAW_CBUF;
            if ((used & (1u << ref)) || (draw.cb_mask[0] & bit) ||
                alloc[ref].width != OSVGPU_SPIRV_UNIFORM_ALIGNMENT)
                return OSVGPU_DRAW_INVALID;
            used |= 1u << ref;
            draw.cb_mask[0] |= bit;
            draw.cbufs[0][OSVGPU_SPIRV_DRAW_CBUF] = (struct osvgpu_draw_cbuf){
                .allocation = ref, .bytes = OSVGPU_SPIRV_UNIFORM_ALIGNMENT,
            };
        }
        if ((!instance && !(draw.cb_mask[0] | draw.cb_mask[1])) ||
            used != (1u << allocation_count) - 1u)
            return OSVGPU_DRAW_INVALID;
    }
    struct c997_vulkan vulkan = {.scale_y = state->scale[1], .scale_z = state->scale[2],
        .negative_one_to_one = negative_one_to_one, .index_bytes = shared_index_bytes,
        .depth_stencil = depth_stencil, .clip_viewport = 1};
    if (depth_stencil && depth_stencil->front_ccw)
        draw.flags |= OSVGPU_DRAW_FRONT_CCW;
    if (depth_stencil && depth_stencil->stencil_enable) {
        const struct osvgpu_spirv_stencil_face *front = &depth_stencil->front;
        const struct osvgpu_spirv_stencil_face *back = &depth_stencil->back;
        draw.stencil.front = (struct osvgpu_stencil_face){
            .fail = front->fail, .depth_fail = front->depth_fail,
            .pass = front->pass, .compare = front->compare};
        draw.stencil.back = (struct osvgpu_stencil_face){
            .fail = back->fail, .depth_fail = back->depth_fail,
            .pass = back->pass, .compare = back->compare};
        draw.stencil.reference = front->reference;
        draw.stencil.read_mask = front->compare_mask;
        draw.stencil.write_mask = front->write_mask;
    }
    if (shared_index_bytes && (!raster || !index))
        return OSVGPU_DRAW_INVALID;
    if (raster) {
        if ((raster->flags & ~OSVGPU_SPIRV_RASTER_FLAGS_MASK) || raster->reserved ||
            (raster->flags & (OSVGPU_SPIRV_RASTER_CULL_FRONT | OSVGPU_SPIRV_RASTER_CULL_BACK)) ==
                (OSVGPU_SPIRV_RASTER_CULL_FRONT | OSVGPU_SPIRV_RASTER_CULL_BACK) ||
            raster->topology > (OSVGPU_INTERNAL_POINT_LIST ? OSVGPU_SPIRV_TOPOLOGY_POINT_LIST :
                OSVGPU_SPIRV_TOPOLOGY_TRIANGLE_FAN) ||
            (draw.buffer_count ? raster->vertex_offset % 4 || raster->vertex_offset >= alloc[3].width :
                raster->vertex_offset != 0))
            return OSVGPU_DRAW_INVALID;
        if (raster->flags & OSVGPU_SPIRV_RASTER_CULL_FRONT) draw.flags |= OSVGPU_DRAW_CULL_FRONT;
        if (raster->flags & OSVGPU_SPIRV_RASTER_CULL_BACK) draw.flags |= OSVGPU_DRAW_CULL_BACK;
        if (raster->flags & OSVGPU_SPIRV_RASTER_FRONT_CCW) draw.flags |= OSVGPU_DRAW_FRONT_CCW;
        /* The D3D packet has no fan. Validate it as a strip, which has the
         * same vertex bounds, and replace the hardware primitive. */
        if (raster->topology != OSVGPU_SPIRV_TOPOLOGY_TRIANGLE_LIST) draw.topology = 5;
        if (raster->topology == OSVGPU_SPIRV_TOPOLOGY_TRIANGLE_FAN)
            vulkan.hw_primitive = 6; /* C997 TRIANGLE_FAN */
        if (raster->topology == OSVGPU_SPIRV_TOPOLOGY_POINT_LIST)
            draw.topology = 1; /* C997 POINTS, from the shared draw topology. */
        draw.buffers[0].offset = raster->vertex_offset;
    }
    if (output) {
        const int restart = !!(output->flags & OSVGPU_SPIRV_OUTPUT_PRIMITIVE_RESTART);
        if (!raster || (output->flags & ~OSVGPU_SPIRV_OUTPUT_FLAGS_MASK) || output->reserved ||
            output->polygon_mode > OSVGPU_SPIRV_POLYGON_POINT ||
            (restart && (!index || (!OSVGPU_INTERNAL_SPIRV_LIST_RESTART &&
                raster->topology == OSVGPU_SPIRV_TOPOLOGY_TRIANGLE_LIST))))
            return OSVGPU_DRAW_INVALID;
        /* osvgpu_draw_validate checks the block before any method is written. */
        draw.blend = output->blend;
        vulkan.primitive_restart = restart;
        vulkan.polygon_mode = output->polygon_mode == OSVGPU_SPIRV_POLYGON_LINE ? 0x1b01u :
            output->polygon_mode == OSVGPU_SPIRV_POLYGON_POINT ? 0x1b00u : 0u;
    }
    const uint32_t first = draw.first, count = draw.count;
    if (index) {
        if (validate_index(&draw, index, alloc, allocation_count, shared_index_bytes, OSVGPU_INTERNAL_SPIRV_UINT8_INDEX, NULL))
            return OSVGPU_DRAW_INVALID;
        /* The hardware vertex stream size bounds each indexed fetch. */
        draw.first = 0;
        draw.count = 1;
    }
    return osvgpu_encode_c997_draw_internal(&draw, alloc, allocation_count,
        push, capacity, written, pool_bind, index, first, count, NULL, 0, NULL, NULL, &vulkan,NULL);
}

int osvgpu_encode_c997_spirv_draw(const struct osvgpu_spirv_graphics *pipeline,
    const struct osvgpu_spirv_draw *state, const struct osvgpu_draw_allocation *alloc,
    size_t allocation_count, uint32_t *push, size_t capacity, size_t *written)
{
    if (!pipeline || !pipeline->vertex.code || !pipeline->fragment.code) {
        if (written) *written = 0;
        return OSVGPU_DRAW_INVALID;
    }
    return osvgpu_encode_c997_spirv_draw_internal(pipeline, state, alloc,
        allocation_count, 1, NULL, NULL, allocation_count, NULL, NULL, 0, 0, NULL,
        NULL, NULL, NULL, push, capacity, written);
}

static int osvgpu_encode_c997_spirv_depth_draw(
    const struct osvgpu_wddm_spirv_depth_draw *packet,
    const struct osvgpu_spirv_uniform_binding *uniform,
    const struct osvgpu_spirv_depth_bias *bias,
    const struct osvgpu_wddm_spirv_depth_instance_draw *instance,
    const struct osvgpu_wddm_spirv_depth_stencil_draw *depth_stencil,
    const struct osvgpu_draw_allocation *alloc, size_t count, uint64_t write_mask,
    uint32_t *push, size_t capacity, size_t *written)
{
    const struct osvgpu_wddm_spirv_draw *draw = &packet->draw;
    const size_t depth = draw->vertex_inputs ? 4u : 3u;
    const int indexed = instance && instance->index.element_bytes;
    const size_t draw_refs = depth + 1u + indexed;
    const int msaa = OSVGPU_INTERNAL_D16_MSAA4 && count &&
        alloc[0].flags == OSVGPU_UMD_RESOURCE_RGBA8_4X;
    /* D24S8 stencil draws are qualified only as single non-instanced
     * triangles: an instanced packet never carries a depth/stencil block. */
    if (instance && depth_stencil) return OSVGPU_DRAW_INVALID;
    if (msaa) {
        if (instance || uniform || bias || count != draw_refs)
            return OSVGPU_DRAW_INVALID;
    } else if (instance) {
        if (count < draw_refs + 1u || count > OSVGPU_SPIRV_DEPTH_INSTANCE_MAX_REFS)
            return OSVGPU_DRAW_INVALID;
    } else if (uniform ? (count < draw_refs + 2u || count > OSVGPU_SPIRV_DEPTH_UNIFORM_MAX_REFS) :
        count != draw_refs + 1u) {
        return OSVGPU_DRAW_INVALID;
    }
    if (depth_stencil && (depth_stencil->stencil_enable > 1 ||
            depth_stencil->front_ccw > 1 ||
            !spirv_stencil_face_valid(&depth_stencil->front) ||
            !spirv_stencil_face_valid(&depth_stencil->back)))
        return OSVGPU_DRAW_INVALID;
    const int stencil_write = depth_stencil && depth_stencil->stencil_enable &&
        (depth_stencil->front.write_mask || depth_stencil->back.write_mask);
    const size_t linear = count - 1u;
    const uint64_t color_writes = msaa ? UINT64_C(1) :
        UINT64_C(1) | (UINT64_C(1) << linear);
    const uint32_t tiled_flags = OSVGPU_UMD_RESOURCE_TILED_MIPS |
        (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    if ((!instance && (packet->instances != 1 || draw->state.vertex_count != 3)) ||
        (instance && (!packet->instances || draw->state.vertex_count < 3)) ||
        draw->vertex_inputs != 1 ||
        (!packet->compare && (!depth_stencil || !depth_stencil->stencil_enable)) ||
        packet->compare > 8 || packet->depth_write > 1 ||
        write_mask != (color_writes | ((uint64_t)(packet->depth_write || stencil_write) << depth)) ||
        (msaa ? (alloc[depth].flags != OSVGPU_UMD_RESOURCE_DEPTH_4X ||
                    alloc[depth].width != alloc[0].width ||
                    alloc[depth].height != alloc[0].height) :
            (alloc[0].flags != tiled_flags || alloc[linear].flags ||
                alloc[linear].format != OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM ||
                !color_target(&alloc[linear]) || alloc[linear].bytes > OSVGPU_RESOURCE_MAX_BYTES)) ||
        alloc[0].width > OSVGPU_SPIRV_RENDER_PASS_MAX_DIMENSION ||
        alloc[0].height > OSVGPU_SPIRV_RENDER_PASS_MAX_DIMENSION ||
        alloc[depth].format != (depth_stencil ? OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT :
            OSVGPU_DXGI_FORMAT_D16_UNORM) ||
        alloc[1].width != 128ull + draw->vertex_bytes ||
        alloc[2].width != 128ull + draw->fragment_bytes)
        return OSVGPU_DRAW_INVALID;
    for (size_t i = 0; i < (msaa ? count : linear); ++i) {
        if (i && i != depth && alloc[i].flags != OSVGPU_UMD_RESOURCE_BUFFER)
            return OSVGPU_DRAW_INVALID;
        if (!mapped(&alloc[i]) ||
            (!msaa && alloc[i].gpu_va < alloc[linear].gpu_va + alloc[linear].bytes &&
             alloc[linear].gpu_va < alloc[i].gpu_va + alloc[i].bytes))
            return OSVGPU_DRAW_INVALID;
    }

    const struct osvgpu_spirv_graphics pipeline = {
        .vertex = { .stage = OSVGPU_SHADER_VERTEX, .sm = 89,
            .code_bytes = draw->vertex_bytes, .gprs = draw->vertex_gprs },
        .fragment = { .stage = OSVGPU_SHADER_PIXEL, .sm = 89,
            .code_bytes = draw->fragment_bytes, .gprs = draw->fragment_gprs },
        .vertex_inputs = draw->vertex_inputs,
        .vertex_outputs = draw->vertex_outputs,
        .fragment_inputs = draw->fragment_inputs,
    };
    struct osvgpu_draw_allocation bounded[OSVGPU_SPIRV_DEPTH_INSTANCE_MAX_REFS];
    struct osvgpu_draw_index index = {0};
    struct osvgpu_wddm_spirv_instance_draw step = {0};
    if (instance) {
        if (instance->per_instance > 1 || instance->draw_ids > 1 ||
            draw->state.stride != 16 || draw->state.vertex_offsets[0] ||
            !instance->vertex_bytes || instance->vertex_bytes > alloc[3].width)
            return OSVGPU_DRAW_INVALID;
        const struct osvgpu_spirv_index_binding *binding = &instance->index;
        if (!indexed && !zero(binding, sizeof(*binding))) return OSVGPU_DRAW_INVALID;
        memcpy(bounded, alloc, count * sizeof(*alloc));
        bounded[3].width = instance->vertex_bytes;
        if (indexed) {
            const uint32_t slot = (uint32_t)depth + 1u;
            if ((binding->element_bytes != 2 && binding->element_bytes != 4) ||
                binding->vertex_bytes != instance->vertex_bytes ||
                !binding->index_bytes || binding->index_bytes > alloc[slot].width)
                return OSVGPU_DRAW_INVALID;
            bounded[slot].width = binding->index_bytes;
            index = (struct osvgpu_draw_index){slot, binding->offset,
                binding->element_bytes == 2 ? 57u : 42u, binding->vertex_offset};
        }
        /* Uniform bindings may share a read ordinal, including the vertex or
         * index stream, but must never bind the writable depth attachment. */
        for (uint32_t stage = 0; stage < 2; ++stage) {
            if (uniform[stage].range && uniform[stage].allocation == depth)
                return OSVGPU_DRAW_INVALID;
        }
        step.first_instance = instance->first_instance;
        step.per_instance = instance->per_instance;
        step.draw_ids = instance->draw_ids;
        alloc = bounded;
    }
    const uint32_t depth_control = (uint32_t)(depth + 1u) |
        (packet->compare << OSVGPU_DRAW_DEPTH_COMPARE_SHIFT) |
        (packet->depth_write ? OSVGPU_DRAW_DEPTH_WRITE : 0) |
        (depth_stencil && depth_stencil->stencil_enable ? OSVGPU_DRAW_STENCIL_ENABLE : 0);
    if (msaa)
        return osvgpu_encode_c997_spirv_draw_internal(&pipeline, &draw->state,
            alloc, count, packet->instances, NULL, NULL, draw_refs, NULL, NULL, 0,
            depth_control, NULL, depth_stencil, NULL, NULL, push, capacity, written);
    uint32_t draw_push[OSVGPU_C997_DRAW_MAX_DWORDS];
    size_t draw_words;
    int status = osvgpu_encode_c997_spirv_draw_internal(&pipeline, &draw->state,
        alloc, linear, packet->instances, indexed ? &index : NULL, uniform, draw_refs,
        NULL, NULL, 0, depth_control, bias, depth_stencil, instance ? &step : NULL, NULL,
        draw_push, sizeof(draw_push) / sizeof(draw_push[0]), &draw_words);
    if (status != OSVGPU_OK) return status;

    const osvgpu_twod_surface src = {alloc[linear].gpu_va, alloc[linear].pitch,
        alloc[linear].width, alloc[linear].height, 1, 0, (uint32_t)alloc[linear].bytes};
    const osvgpu_twod_surface dst = {alloc[0].gpu_va, alloc[0].pitch,
        alloc[0].width, alloc[0].height, 1, 1, (uint32_t)alloc[0].bytes};
    const int32_t *rect = draw->state.scissor;
    return osvgpu_encode_c997_backed_draw(&src, &dst, rect[0], rect[1],
        rect[2] - rect[0], rect[3] - rect[1], draw_push, draw_words, push, capacity, written);
}

static int osvgpu_encode_c997_spirv_depth_clear(
    const struct osvgpu_wddm_spirv_depth_clear *packet, const int32_t *bounds,
    const struct osvgpu_draw_allocation *depth, size_t count, uint64_t write_mask,
    uint32_t *push, size_t capacity, size_t *written)
{
    if (count != 1) return OSVGPU_DRAW_INVALID;
    const int msaa = OSVGPU_INTERNAL_D16_MSAA4 &&
        depth->flags == OSVGPU_UMD_RESOURCE_DEPTH_4X;
    if (write_mask != 1 || !mapped(depth) ||
        (!msaa && depth->flags != OSVGPU_UMD_RESOURCE_DEPTH) ||
        depth->format != OSVGPU_DXGI_FORMAT_D16_UNORM ||
        depth->width > OSVGPU_SPIRV_RENDER_PASS_MAX_DIMENSION ||
        depth->height > OSVGPU_SPIRV_RENDER_PASS_MAX_DIMENSION ||
        depth->bytes > OSVGPU_RESOURCE_MAX_BYTES ||
        !(msaa ? osvgpu_depth_4x_backing_matches(depth->format, depth->width, depth->height,
            depth->pitch, (uint32_t)depth->bytes) :
            osvgpu_depth_layout_matches(depth->format, depth->width, depth->height,
                depth->pitch, (uint32_t)depth->bytes)))
        return OSVGPU_DRAW_INVALID;
    if (bounds && (bounds[0] < 0 || bounds[1] < 0 || bounds[2] <= bounds[0] ||
            bounds[3] <= bounds[1] || (uint32_t)bounds[2] > depth->width ||
            (uint32_t)bounds[3] > depth->height))
        return OSVGPU_DRAW_INVALID;
    return encode_depth_clear(depth->gpu_va, depth->width, depth->height,
        depth->pitch, (uint32_t)depth->bytes, depth->format, packet->value, 0,
        OSVGPU_CLEAR_DEPTH_ASPECT, msaa ? 4 : 1, bounds, push, capacity, written);
}

static int encode_spirv_depth_stencil_clear(
    const struct osvgpu_wddm_spirv_depth_stencil_clear_rect *packet,
    const struct osvgpu_draw_allocation *depth, size_t count, uint64_t write_mask,
    uint32_t *push, size_t capacity, size_t *written)
{
    if (count != 1 || write_mask != 1 || !mapped(depth) || !packet->aspects ||
        depth->format != OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT ||
        depth->width > OSVGPU_SPIRV_RENDER_PASS_MAX_DIMENSION ||
        depth->height > OSVGPU_SPIRV_RENDER_PASS_MAX_DIMENSION ||
        depth->bytes > OSVGPU_RESOURCE_MAX_BYTES)
        return OSVGPU_DRAW_INVALID;
    const int msaa = depth->flags == OSVGPU_UMD_RESOURCE_DEPTH_4X;
    if (!msaa && depth->flags != OSVGPU_UMD_RESOURCE_DEPTH)
        return OSVGPU_DRAW_INVALID;
    return encode_depth_clear(depth->gpu_va, depth->width, depth->height,
        depth->pitch, (uint32_t)depth->bytes, depth->format, packet->rect.clear.value,
        packet->stencil, packet->aspects, msaa ? 4 : 1, packet->rect.bounds, push, capacity, written);
}

int osvgpu_prepare_wddm_rgba8_4x_resolve(const void *data, size_t bytes,
    const struct osvgpu_draw_allocation *alloc, size_t count,
    uint64_t write_mask, struct osvgpu_rgba8_4x_resolve_state *state)
{
    struct osvgpu_wddm_rgba8_4x_resolve packet;
    if (!OSVGPU_SPIRV_RENDER_PASS_ENABLED || !data || bytes != sizeof(packet) ||
        !alloc || count != 2 || write_mask != 2 || !state)
        return OSVGPU_DRAW_INVALID;

    memcpy(&packet, data, sizeof(packet));
    const struct osvgpu_draw_allocation *src = &alloc[0], *dst = &alloc[1];
    const uint32_t limit = OSVGPU_SPIRV_RENDER_PASS_MAX_DIMENSION;
    if (packet.magic != OSVGPU_WDDM_COMMAND_MAGIC ||
        packet.version != OSVGPU_WDDM_COMMAND_VERSION ||
        packet.size != sizeof(packet) ||
        packet.operation != OSVGPU_WDDM_COMMAND_RGBA8_4X_RESOLVE ||
        packet.src_width != src->width || packet.src_height != src->height ||
        packet.dst_width != dst->width || packet.dst_height != dst->height ||
        src->width > limit || src->height > limit ||
        dst->width > limit || dst->height > limit ||
        !mapped(src) || !color_target(dst) || dst->flags ||
        dst->format != OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM ||
        dst->bytes > OSVGPU_RESOURCE_MAX_BYTES ||
        (src->gpu_va < dst->gpu_va + dst->bytes &&
         dst->gpu_va < src->gpu_va + src->bytes))
        return OSVGPU_DRAW_INVALID;

    struct osvgpu_rgba8_4x_resolve_state result;
    struct osvgpu_mip_layout layout;
    const struct osvgpu_rgba8_resolve_region *region = &packet.region;
    if (osvgpu_rgba8_4x_texture_header(src, result.source_tic) ||
        osvgpu_rgba8_4x_resolve_region_layout(src->width, src->height,
            (uint32_t)src->bytes, dst->width, dst->height, dst->pitch,
            (uint32_t)dst->bytes, region, &layout))
        return OSVGPU_DRAW_INVALID;

    result.scissor[0] = region->dst_x;
    result.scissor[1] = region->dst_y;
    result.scissor[2] = region->dst_x + region->width;
    result.scissor[3] = region->dst_y + region->height;
    result.source_delta[0] = (int32_t)region->src_x - (int32_t)region->dst_x;
    result.source_delta[1] = (int32_t)region->src_y - (int32_t)region->dst_y;
    *state = result;
    return 0;
}

#if OSVGPU_SPIRV_RENDER_PASS_ENABLED
#include "osvgpu_rgba8_4x_resolve_sm89.inc"

_Static_assert(offsetof(struct osvgpu_rgba8_4x_resolve_storage, ps) == 4096 &&
    offsetof(struct osvgpu_rgba8_4x_resolve_storage, vertices) == 8192 &&
    offsetof(struct osvgpu_rgba8_4x_resolve_storage, source_delta) == 8192 + 256 &&
    offsetof(struct osvgpu_rgba8_4x_resolve_storage, pools) == 12288 &&
    sizeof(struct osvgpu_rgba8_4x_resolve_storage) == 24576 &&
    sizeof(vs_sm89_image) <= 4096 && sizeof(resolve_sm89_image) <= 4096,
    "Resolve GPU storage layout");

/* Encode the exact positive half-dimension without kernel floating point. */
static uint32_t half_dimension_bits(uint32_t dimension)
{
    uint32_t exponent = 126 + 23; /* Half of 2^23, before normalization. */
    for (; !(dimension & 0x800000u); dimension <<= 1) {
        --exponent;
    }
    return (exponent << 23) | (dimension & 0x7fffffu);
}

static struct osvgpu_draw_allocation resolve_buffer(uint64_t va, uint32_t width)
{
    return (struct osvgpu_draw_allocation){
        .gpu_va = va, .bytes = 4096, .flags = OSVGPU_UMD_RESOURCE_BUFFER,
        .width = width, .height = 1, .pitch = width,
    };
}
#endif

int osvgpu_encode_c997_rgba8_4x_resolve_push(const void *packet, size_t bytes,
    const struct osvgpu_draw_allocation *alloc, size_t count,
    uint64_t write_mask, uint64_t storage_va,
    struct osvgpu_rgba8_4x_resolve_state *upload,
    uint32_t *push, size_t capacity, size_t *written)
{
    if (!written) return OSVGPU_DRAW_INVALID;
    *written = 0;
#if !OSVGPU_SPIRV_RENDER_PASS_ENABLED
    (void)packet; (void)bytes; (void)alloc; (void)count; (void)write_mask;
    (void)storage_va; (void)upload; (void)push; (void)capacity;
    return OSVGPU_DRAW_INVALID;
#else
    struct osvgpu_rgba8_4x_resolve_state state;
    uint32_t pool_bind[OSVGPU_TEXTURE_POOL_BIND_WORDS];
    const size_t storage_bytes = sizeof(struct osvgpu_rgba8_4x_resolve_storage);
    const uint64_t pool_va = storage_va + offsetof(struct osvgpu_rgba8_4x_resolve_storage, pools);
    if (!upload || !push || capacity < OSVGPU_C997_RESOLVE_MAX_DWORDS ||
        !storage_va || (storage_va & 4095u) ||
        storage_va > (UINT64_C(1) << 40) - storage_bytes ||
        osvgpu_prepare_wddm_rgba8_4x_resolve(packet, bytes, alloc, count, write_mask, &state) ||
        osvgpu_texture_pool_bind(pool_va, pool_bind, OSVGPU_TEXTURE_POOL_BIND_WORDS))
        return OSVGPU_DRAW_INVALID;
    for (size_t i = 0; i < count; ++i) {
        if (storage_va < alloc[i].gpu_va + alloc[i].bytes &&
            alloc[i].gpu_va < storage_va + storage_bytes)
            return OSVGPU_DRAW_INVALID;
    }

    const struct osvgpu_draw_allocation views[] = {
        alloc[1],
        resolve_buffer(storage_va + offsetof(struct osvgpu_rgba8_4x_resolve_storage, vs),
            sizeof(vs_sm89_image)),
        resolve_buffer(storage_va + offsetof(struct osvgpu_rgba8_4x_resolve_storage, ps),
            sizeof(resolve_sm89_image)),
        resolve_buffer(storage_va + offsetof(struct osvgpu_rgba8_4x_resolve_storage, vertices), 512),
    };
    const uint32_t scale_x = half_dimension_bits(views[0].width);
    const uint32_t scale_y = half_dimension_bits(views[0].height);
    struct osvgpu_wddm_draw draw = {
        .magic = OSVGPU_WDDM_COMMAND_MAGIC, .version = OSVGPU_WDDM_COMMAND_VERSION,
        .size = sizeof(draw), .operation = OSVGPU_WDDM_COMMAND_DRAW,
        .target = 0, .vs = 1, .ps = 2,
        .vs_bytes = sizeof(vs_sm89_image) - OSVGPU_SHADER_HEADER_BYTES,
        .ps_bytes = sizeof(resolve_sm89_image) - OSVGPU_SHADER_HEADER_BYTES,
        .vs_gprs = 24, .ps_gprs = 24,
        .width = views[0].width, .height = views[0].height,
        .pitch = views[0].pitch, .format = views[0].format,
        .topology = 4, .count = 3, .instances = 1,
        .flags = OSVGPU_DRAW_SCISSOR,
        .depth_max = 0x3f800000, .blend = { .write_mask = 15 },
        .viewport_scale = {scale_x, scale_y | 0x80000000u, 0x3f800000},
        .viewport_offset = {scale_x, scale_y, 0},
        .buffer_count = 1, .attribute_count = 1,
        .buffers = {{.allocation = 3, .stride = 16}},
        .attributes = {{.format = 2}}, /* R32G32B32A32_FLOAT at location 0 */
        .cb_mask = {0, 1}, .cbufs = {[1][0] = {.allocation = 3, .offset = 256, .bytes = 256}},
    };
    memcpy(draw.scissor, state.scissor, sizeof(draw.scissor));

    size_t n = 0, draw_words;
    const uint32_t object = 0xc997, zero_value = 0;
    const uint32_t full_mask[] = {0xffff, 0xffff, 0xffff, 0xffff};
    const uint32_t centers[] = {0x88888888, 0x88888888, 0x88888888, 0x88888888};
    vertex_method(push, &n, 0, &object, 1);
    vertex_method(push, &n, 0x0110, &zero_value, 1); /* Producer WAIT_FOR_IDLE */
    vertex_method(push, &n, 0x1288, &zero_value, 1); /* Invalidate texture data */
    vertex_method(push, &n, 0x0fbc, full_mask, 4);
    vertex_method(push, &n, 0x11e0, centers, 4);
    vertex_method(push, &n, 0x153c, &zero_value, 1); /* Disable alpha-to-coverage */
    const struct c997_vulkan vulkan = {.scale_y = scale_y, .scale_z = 0x3f800000};
    int status = osvgpu_encode_c997_draw_internal(&draw, views, sizeof(views) / sizeof(views[0]),
        push + n, capacity - n - 2, &draw_words, pool_bind, NULL, 0, 0,
        NULL, 0, NULL, NULL, &vulkan,NULL);
    if (status) return status;
    n += draw_words;
    vertex_method(push, &n, 0x0110, &zero_value, 1); /* Resolve WAIT_FOR_IDLE */

    *upload = state;
    *written = n;
    return 0;
#endif
}

#if OSVGPU_SPIRV_RENDER_PASS_ENABLED
void osvgpu_write_rgba8_4x_resolve_storage(
    struct osvgpu_rgba8_4x_resolve_storage *storage,
    const struct osvgpu_rgba8_4x_resolve_state *upload)
{
    static const uint32_t fullscreen_triangle[3][4] = {
        {0xbf800000, 0xbf800000, 0, 0x3f800000},
        {0x40400000, 0xbf800000, 0, 0x3f800000},
        {0xbf800000, 0x40400000, 0, 0x3f800000},
    };
    memset(storage, 0, sizeof(*storage));
    memcpy(storage->vs, vs_sm89_image, sizeof(vs_sm89_image));
    memcpy(storage->ps, resolve_sm89_image, sizeof(resolve_sm89_image));
    memcpy(storage->vertices, fullscreen_triangle, sizeof(fullscreen_triangle));
    memcpy(storage->source_delta, upload->source_delta, sizeof(upload->source_delta));
    memcpy(storage->pools.textures[OSVGPU_RGBA8_4X_RESOLVE_TIC],
        upload->source_tic, sizeof(upload->source_tic));
}
#endif

int osvgpu_encode_c997_rgba8_4x_resolve(const void *packet, size_t bytes,
    const struct osvgpu_draw_allocation *alloc, size_t count,
    uint64_t write_mask, uint64_t storage_va,
    struct osvgpu_rgba8_4x_resolve_storage *storage,
    uint32_t *push, size_t capacity, size_t *written)
{
    if (!written) return OSVGPU_DRAW_INVALID;
    *written = 0;
    if (!storage) return OSVGPU_DRAW_INVALID;
    struct osvgpu_rgba8_4x_resolve_state upload;
    int status = osvgpu_encode_c997_rgba8_4x_resolve_push(packet, bytes,
        alloc, count, write_mask, storage_va, &upload, push, capacity, written);
#if OSVGPU_SPIRV_RENDER_PASS_ENABLED
    if (!status) osvgpu_write_rgba8_4x_resolve_storage(storage, &upload);
#endif
    return status;
}

static int spirv_submission(const void *data,
    size_t bytes, const struct osvgpu_draw_allocation *alloc, size_t count,
    uint64_t write_mask, const uint32_t *pool_bind, uint32_t *push, size_t capacity,
    size_t *written)
{
    if (!written) return OSVGPU_DRAW_INVALID;
    *written = 0;
    struct osvgpu_wddm_spirv_depth_clear header;
    const size_t header_size = offsetof(struct osvgpu_wddm_spirv_depth_clear, value);
    if (!data || bytes < header_size || !alloc || !push || !count)
        return OSVGPU_DRAW_INVALID;
    memcpy(&header, data, header_size);
    const int stencil_clear = OSVGPU_INTERNAL_D24S8 &&
        header.operation == OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_CLEAR_RECT &&
        bytes == sizeof(struct osvgpu_wddm_spirv_depth_stencil_clear_rect);
    if (header.magic != OSVGPU_WDDM_COMMAND_MAGIC ||
        header.version != OSVGPU_WDDM_COMMAND_VERSION || header.size != bytes ||
        (!stencil_clear && osvgpu_spirv_packet_size(header.operation) != bytes))
        return OSVGPU_DRAW_INVALID;
    if (stencil_clear)
        return encode_spirv_depth_stencil_clear(data, alloc, count, write_mask,
            push, capacity, written);
    if (header.operation == OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_CLEAR)
        return osvgpu_encode_c997_spirv_depth_clear(data, NULL, alloc, count,
            write_mask, push, capacity, written);
    if (header.operation == OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_CLEAR_RECT) {
        const struct osvgpu_wddm_spirv_depth_clear_rect *clear = data;
        return osvgpu_encode_c997_spirv_depth_clear(&clear->clear, clear->bounds, alloc, count,
            write_mask, push, capacity, written);
    }
    const struct osvgpu_wddm_spirv_draw *packet = data;
    if (packet->operation == OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_STENCIL_DRAW) {
        const struct osvgpu_wddm_spirv_depth_stencil_draw *draw = data;
        return osvgpu_encode_c997_spirv_depth_draw(&draw->depth, NULL, NULL, NULL, draw, alloc,
            count, write_mask, push, capacity, written);
    }
    if (packet->operation == OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_DRAW)
        return osvgpu_encode_c997_spirv_depth_draw((const void *)packet, NULL, NULL, NULL, NULL, alloc, count,
            write_mask, push, capacity, written);
    if (packet->operation == OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_UNIFORM_DRAW) {
        const struct osvgpu_wddm_spirv_depth_uniform_draw *draw = data;
        return osvgpu_encode_c997_spirv_depth_draw(&draw->depth, draw->uniform, NULL, NULL, NULL, alloc,
            count, write_mask, push, capacity, written);
    }
    if (packet->operation == OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_BIAS_DRAW) {
        const struct osvgpu_wddm_spirv_depth_bias_draw *draw = data;
        /* A packet without an offset is not canonical. */
        if (!osvgpu_spirv_depth_bias_present(&draw->bias)) return OSVGPU_DRAW_INVALID;
        const int uniform = draw->draw.uniform[0].range || draw->draw.uniform[1].range;
        if (!uniform && !zero(draw->draw.uniform, sizeof(draw->draw.uniform)))
            return OSVGPU_DRAW_INVALID;
        return osvgpu_encode_c997_spirv_depth_draw(&draw->draw.depth,
            uniform ? draw->draw.uniform : NULL, &draw->bias, NULL, NULL, alloc, count,
            write_mask, push, capacity, written);
    }
    if (packet->operation == OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_INSTANCE_DRAW) {
        const struct osvgpu_wddm_spirv_depth_instance_draw *draw = data;
        const int biased = osvgpu_spirv_depth_bias_present(&draw->draw.bias);
        if (!biased && !zero(&draw->draw.bias, sizeof(draw->draw.bias))) return OSVGPU_DRAW_INVALID;
        return osvgpu_encode_c997_spirv_depth_draw(&draw->draw.draw.depth,
            draw->draw.draw.uniform, biased ? &draw->draw.bias : NULL, draw, NULL, alloc, count,
            write_mask, push, capacity, written);
    }
    if (write_mask != 1) return OSVGPU_DRAW_INVALID;
    const struct osvgpu_wddm_spirv_instance_draw *instance =
        packet->operation == OSVGPU_WDDM_COMMAND_SPIRV_INSTANCE_DRAW ? data : NULL;
    const struct osvgpu_wddm_spirv_uniform_draw *uniform = instance ? &instance->resources :
        packet->operation == OSVGPU_WDDM_COMMAND_SPIRV_UNIFORM_DRAW ? (const void *)packet : NULL;
    const struct osvgpu_spirv_raster_state *raster = NULL;
    const struct osvgpu_spirv_output_state *output = NULL;
    if (packet->operation == OSVGPU_WDDM_COMMAND_SPIRV_OUTPUT_DRAW)
        output = &((const struct osvgpu_wddm_spirv_output_draw *)(const void *)packet)->output;
    /* The no-fetch form has color, VS, FS and a single read-only vertex
     * parameter buffer. Preserve the existing checks on every other form. */
    const int generated = OSVGPU_SPIRV_OPTIMAL_RGBA8_TARGET_ENABLED && output &&
        !packet->vertex_inputs;
    if (generated) {
        const struct osvgpu_wddm_spirv_output_draw *wide = data;
        const struct osvgpu_wddm_spirv_uniform_draw *params = &wide->draw.draw;
        if (count != 4 || params->draw_refs != 3 || params->work.pass.instances != 1 ||
            !zero(&params->work.index, sizeof(params->work.index)) ||
            params->uniform[0].allocation != 3 || params->uniform[0].slot != OSVGPU_SPIRV_DRAW_CBUF ||
            params->uniform[0].offset || params->uniform[0].range != OSVGPU_SPIRV_UNIFORM_ALIGNMENT ||
            !zero(&params->uniform[1], sizeof(params->uniform[1])) ||
            !buffer(&alloc[3]) || alloc[3].width != OSVGPU_SPIRV_UNIFORM_ALIGNMENT)
            return OSVGPU_DRAW_INVALID;
    }
    if (packet->operation == OSVGPU_WDDM_COMMAND_SPIRV_RASTER_DRAW || output) {
        /* The output packet starts with the raster packet. */
        const struct osvgpu_wddm_spirv_raster_draw *wide = (const void *)packet;
        raster = &wide->raster;
        if (!packet->state.vertex_count || (!generated && packet->vertex_inputs != 1)) return OSVGPU_DRAW_INVALID;
        if (wide->draw.uniform[0].range || wide->draw.uniform[1].range) {
            uniform = &wide->draw;
        } else {
            /* No uniforms: the bindings are zero and the list ends here. */
            if (!zero(wide->draw.uniform, sizeof(wide->draw.uniform)) ||
                wide->draw.draw_refs != count || count < 4 || count > 5)
                return OSVGPU_DRAW_INVALID;
        }
    }
    if (uniform && (count > (instance ? OSVGPU_SPIRV_INSTANCE_MAX_REFS : OSVGPU_SPIRV_UNIFORM_MAX_REFS) || uniform->draw_refs < (generated ? 3u : 4u) ||
        uniform->draw_refs > 5 || (instance ? uniform->draw_refs > count : uniform->draw_refs >= count) || !packet->state.vertex_count ||
        (!generated && packet->vertex_inputs != 1)))
        return OSVGPU_DRAW_INVALID;
    const size_t draw_refs = uniform ? uniform->draw_refs : count;
    const int attachment_work = uniform || raster ||
        packet->operation == OSVGPU_WDDM_COMMAND_SPIRV_ATTACHMENT_WORK;
    const struct osvgpu_wddm_spirv_indexed_pass *work = attachment_work ? (const void *)packet : NULL;
    const uint32_t magenta[4] = {0x3f800000u, 0, 0x3f800000u, 0x3f800000u};
    const uint32_t *color = magenta;
    uint32_t instances = 1;
    struct osvgpu_draw_index index;
    const struct osvgpu_draw_index *indexed = NULL;
    uint32_t shared_index_bytes = 0;
    struct osvgpu_draw_allocation bounded[OSVGPU_SPIRV_INSTANCE_MAX_REFS];
    if (instance) {
        if (instance->per_instance > 1 || instance->draw_ids > 1 ||
            packet->state.stride != 16 || packet->state.vertex_offsets[0] ||
            !instance->vertex_bytes || instance->vertex_bytes > alloc[3].width ||
            (!work->index.element_bytes && !zero(&work->index, sizeof(work->index))))
            return OSVGPU_DRAW_INVALID;
        memcpy(bounded, alloc, count * sizeof(*alloc));
        bounded[3].width = instance->vertex_bytes;
    }
    if (packet->operation != OSVGPU_WDDM_COMMAND_SPIRV_DRAW) {
        const int legacy = packet->operation == OSVGPU_WDDM_COMMAND_SPIRV_RENDER_PASS;
        /* Only a linear target reaches past 1024. */
        const uint32_t pass_limit = OSVGPU_LARGE_RENDER_TARGET_ENABLED && !alloc[0].flags ?
            OSVGPU_LARGE_RENDER_MAX_DIMENSION : OSVGPU_SPIRV_RENDER_PASS_MAX_DIMENSION;
        const uint32_t max_width = legacy ? OSVGPU_SPIRV_LEGACY_WIDTH : pass_limit;
        const uint32_t max_height = legacy ? OSVGPU_SPIRV_LEGACY_HEIGHT : pass_limit;
        if (alloc[0].width > max_width || alloc[0].height > max_height ||
            (legacy && (packet->state.first_vertex ||
                (packet->state.vertex_count && packet->state.vertex_count != 3))))
            return OSVGPU_DRAW_INVALID;
        if (legacy) {
            const struct osvgpu_wddm_spirv_legacy_pass *pass = (const void *)packet;
            color = pass->rgba;
        } else {
            const struct osvgpu_wddm_spirv_render_pass *pass = (const void *)packet;
            color = pass->rgba;
            instances = pass->instances;
            if (packet->state.vertex_count && !instances) return OSVGPU_DRAW_INVALID;
        }
        if (packet->operation == OSVGPU_WDDM_COMMAND_SPIRV_INDEXED_PASS ||
            (work && work->index.element_bytes)) {
            const struct osvgpu_wddm_spirv_indexed_pass *indexed_pass = (const void *)packet;
            const struct osvgpu_spirv_index_binding *binding = &indexed_pass->index;
            if ((draw_refs != 4 && draw_refs != 5) || packet->vertex_inputs != 1 ||
                !packet->state.vertex_count)
                return OSVGPU_DRAW_INVALID;
            const uint32_t index_slot = draw_refs == 4 ? 3 : 4;
            if (!binding->vertex_bytes || binding->vertex_bytes > alloc[3].width ||
                !binding->index_bytes || binding->index_bytes > alloc[index_slot].width ||
                /* Only a raster packet has separate bounds for one allocation. */
                (index_slot == 3 && !raster && binding->vertex_bytes != binding->index_bytes) ||
                (binding->element_bytes != 2 && binding->element_bytes != 4 &&
                    !(OSVGPU_INTERNAL_SPIRV_UINT8_INDEX && binding->element_bytes == 1)))
                return OSVGPU_DRAW_INVALID;
            if (count > sizeof(bounded) / sizeof(bounded[0])) return OSVGPU_DRAW_INVALID;
            if (instance && binding->vertex_bytes != instance->vertex_bytes)
                return OSVGPU_DRAW_INVALID;
            if (!instance) memcpy(bounded, alloc, count * sizeof(*alloc));
            bounded[index_slot].width = binding->index_bytes;
            bounded[3].width = binding->vertex_bytes;
            if (index_slot == 3 && raster) shared_index_bytes = binding->index_bytes;
            alloc = bounded;
            index = (struct osvgpu_draw_index){index_slot, binding->offset,
                binding->element_bytes == 1 ? 62u : binding->element_bytes == 2 ? 57u : 42u,
                binding->vertex_offset};
            indexed = &index;
        }
        if (!packet->state.vertex_count) {
            if (count == 1 && packet->operation == OSVGPU_WDDM_COMMAND_SPIRV_ATTACHMENT_WORK &&
                spirv_optimal_color_target(&alloc[0]) && color_target(&alloc[0]))
                return osvgpu_encode_c997_tiled_color_clear_rect(alloc[0].gpu_va, alloc[0].pitch,
                    alloc[0].width, alloc[0].height, (uint32_t)alloc[0].bytes, alloc[0].format,
                    packet->state.scissor, color, push, capacity, written);
            if (count != 1 || !color_target(&alloc[0]) ||
                alloc[0].format != OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM)
                return OSVGPU_DRAW_INVALID;
            if (alloc[0].flags == OSVGPU_UMD_RESOURCE_RGBA8_4X) {
                const int32_t *bounds = packet->state.scissor;
                /* A part of the target only with the 4x colour switch. */
                if (packet->operation != OSVGPU_WDDM_COMMAND_SPIRV_ATTACHMENT_WORK ||
                    (!OSVGPU_INTERNAL_RGBA8_MSAA4 &&
                        (bounds[0] || bounds[1] || bounds[2] != (int32_t)alloc[0].width ||
                         bounds[3] != (int32_t)alloc[0].height)))
                    return OSVGPU_DRAW_INVALID;
                return osvgpu_encode_c997_rgba8_4x_clear_rect(alloc[0].gpu_va, alloc[0].pitch,
                    alloc[0].width, alloc[0].height, (uint32_t)alloc[0].bytes,
                    bounds, color, push, capacity, written);
            }
            if (alloc[0].flags) return OSVGPU_DRAW_INVALID;
            if (attachment_work)
                return osvgpu_encode_c997_rgba8_clear_rect(alloc[0].gpu_va,
                    alloc[0].pitch, alloc[0].width, alloc[0].height,
                    packet->state.scissor, color, push, capacity, written);
            return osvgpu_encode_c997_linear_color_clear(alloc[0].gpu_va,
                alloc[0].pitch, alloc[0].width, alloc[0].height, alloc[0].format,
                color, push, capacity, written);
        }
    } else if (packet->state.first_vertex || packet->state.vertex_count != 3) {
        return OSVGPU_DRAW_INVALID;
    }
    if (instance) alloc = bounded;
    if (draw_refs != (packet->vertex_inputs ? 4u : 3u) + (indexed && indexed->allocation != 3))
        return OSVGPU_DRAW_INVALID;
    for (size_t i = 1; i < count; ++i) {
        if (alloc[i].flags != OSVGPU_UMD_RESOURCE_BUFFER)
            return OSVGPU_DRAW_INVALID;
    }
    if (alloc[1].width != 128ull + packet->vertex_bytes ||
        alloc[2].width != 128ull + packet->fragment_bytes)
        return OSVGPU_DRAW_INVALID;

    /* Only program metadata is needed for encoding. The image bytes are
     * already in the two scheduler allocations. */
    struct osvgpu_spirv_graphics pipeline = {
        .vertex = { .stage = OSVGPU_SHADER_VERTEX, .sm = 89,
            .code_bytes = packet->vertex_bytes, .gprs = packet->vertex_gprs },
        .fragment = { .stage = OSVGPU_SHADER_PIXEL, .sm = 89,
            .code_bytes = packet->fragment_bytes, .gprs = packet->fragment_gprs },
        .vertex_inputs = packet->vertex_inputs,
        .vertex_outputs = packet->vertex_outputs,
        .fragment_inputs = packet->fragment_inputs,
    };
    /* The other path clears the target as pitch memory first. */
    if (!attachment_work && alloc[0].flags == OSVGPU_UMD_RESOURCE_RGBA8_4X)
        return OSVGPU_DRAW_INVALID;
    if (attachment_work)
        return osvgpu_encode_c997_spirv_draw_internal(&pipeline, &packet->state,
            alloc, count, instances, indexed, uniform ? uniform->uniform : NULL, draw_refs, raster, output, shared_index_bytes, 0,
            NULL, NULL, instance, pool_bind, push, capacity, written);
    size_t draw_words, clear_words;
    uint32_t clear[OSVGPU_NV9097_CLEAR_DWORDS];
    int result = osvgpu_encode_c997_linear_color_clear(alloc[0].gpu_va,
        alloc[0].pitch, alloc[0].width, alloc[0].height, alloc[0].format,
        color, clear, sizeof(clear) / sizeof(clear[0]), &clear_words);
    if (result != OSVGPU_OK) return OSVGPU_DRAW_INVALID;
    if (clear_words > capacity) return OSVGPU_DRAW_NO_SPACE;
    result = osvgpu_encode_c997_spirv_draw_internal(&pipeline, &packet->state,
        alloc, count, instances, indexed, NULL, count, NULL, NULL, 0, 0, NULL, NULL, NULL, NULL,
        push + clear_words, capacity - clear_words, &draw_words);
    if (result != OSVGPU_OK) return result;
    memcpy(push, clear, clear_words * sizeof(*push));
    *written = clear_words + draw_words;
    return OSVGPU_OK;
}

int osvgpu_encode_c997_spirv_submission(const void *data,
    size_t bytes, const struct osvgpu_draw_allocation *alloc, size_t count,
    uint64_t write_mask, uint32_t *push, size_t capacity, size_t *written)
{
    /* A sampled packet needs a texture pool: it has its own entry point. */
    uint32_t operation = 0;
    if (data && bytes >= offsetof(struct osvgpu_wddm_spirv_depth_clear, value))
        memcpy(&operation, (const char *)data +
            offsetof(struct osvgpu_wddm_spirv_depth_clear, operation), sizeof(operation));
    if (operation == OSVGPU_WDDM_COMMAND_SPIRV_SAMPLED_DRAW) {
        if (written) *written = 0;
        return OSVGPU_DRAW_INVALID;
    }
    return spirv_submission(data, bytes, alloc, count, write_mask, NULL, push, capacity,
        written);
}

/* The ONE_D_BUFFER header of a uniform texel buffer binding. */
static int sampled_buffer_header(const struct osvgpu_spirv_texture_binding *t,
    const struct osvgpu_draw_allocation *a, uint32_t tic[8])
{
    uint32_t element = 0, word0 = 0;
    if (!osvgpu_texel_buffer_word(t->format, &element, &word0))
        return OSVGPU_DRAW_INVALID;
    if (t->height || t->reserved || !t->width ||
        t->width > OSVGPU_SPIRV_TEXEL_BUFFER_MAX_ELEMENTS ||
        t->pitch % OSVGPU_SPIRV_TEXEL_BUFFER_ALIGNMENT || !mapped(a) ||
        a->flags != OSVGPU_UMD_RESOURCE_BUFFER || a->width > a->bytes ||
        a->gpu_va % OSVGPU_SPIRV_TEXEL_BUFFER_ALIGNMENT || t->pitch > a->width ||
        (uint64_t)t->width * element > a->width - t->pitch)
        return OSVGPU_DRAW_INVALID;
    const uint64_t address = a->gpu_va + t->pitch;
    memset(tic, 0, 8 * sizeof(*tic));
    tic[0] = word0;
    tic[1] = (uint32_t)address;
    tic[2] = (uint32_t)(address >> 32); /* header version ONE_D_BUFFER */
    tic[3] = (t->width - 1u) >> 16;
    tic[4] = ((t->width - 1u) & 0xffffu) | (6u << 23); /* texture type ONE_D_BUFFER */
    return OSVGPU_OK;
}

/* The texture header of one binding over its allocation. */
static int sampled_texture_header(const struct osvgpu_spirv_texture_binding *t,
    const struct osvgpu_draw_allocation *a, uint32_t tic[8])
{
    if (t->source == OSVGPU_SPIRV_TEXTURE_BUFFER)
        return sampled_buffer_header(t, a, tic);
    if (!t->width || !t->height || t->width > OSVGPU_SPIRV_TEXTURE_MAX_DIMENSION ||
        t->height > OSVGPU_SPIRV_TEXTURE_MAX_DIMENSION || !mapped(a))
        return OSVGPU_DRAW_INVALID;
    if (t->source == OSVGPU_SPIRV_TEXTURE_ALLOCATION) {
#if OSVGPU_INTERNAL_VULKAN_EXPANDED_SAMPLED || OSVGPU_INTERNAL_VULKAN_FLOAT_SAMPLED || \
    OSVGPU_INTERNAL_VULKAN_INTEGER_SAMPLED || OSVGPU_INTERNAL_VULKAN_PACKED_FLOAT_SAMPLED
        osvgpu_spirv_sample_format typed = {0};
#if OSVGPU_INTERNAL_VULKAN_EXPANDED_SAMPLED
        typed = osvgpu_spirv_expanded_sample_format(t->format);
#endif
#if OSVGPU_INTERNAL_VULKAN_FLOAT_SAMPLED
        if (!typed.texel_bytes)
            typed = osvgpu_spirv_float_sample_format(t->format);
#endif
#if OSVGPU_INTERNAL_VULKAN_INTEGER_SAMPLED
        if (!typed.texel_bytes)
            typed = osvgpu_spirv_integer_sample_format(t->format);
#endif
#if OSVGPU_INTERNAL_VULKAN_PACKED_FLOAT_SAMPLED
        if (!typed.texel_bytes)
            typed = osvgpu_spirv_packed_float_sample_format(t->format);
#endif
        if (typed.texel_bytes) {
            struct osvgpu_mip_layout layout;
            if (t->reserved || t->pitch || t->width != a->width || t->height != a->height ||
                a->flags != (OSVGPU_UMD_RESOURCE_TILED_MIPS | (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT)) ||
                typed.texel_bytes != osvgpu_optimal_color_texel_bytes(a->format) ||
                a->bytes > OSVGPU_RESOURCE_MAX_BYTES ||
                osvgpu_mip_layout_from_resource(a->format, a->width, a->height, a->pitch,
                    (uint32_t)a->bytes, a->flags, &layout) ||
                osvgpu_mip_texture_header(a, 0, 1, tic))
                return OSVGPU_DRAW_INVALID;
            tic[0] = typed.tic;
            tic[4] |= typed.srgb << 22;
            return OSVGPU_OK;
        }
#endif
        /* An image description of the allocation itself, never a buffer. */
        if (a->format == OSVGPU_ESCAPE_FORMAT_R8_UNORM &&
            !OSVGPU_INTERNAL_VULKAN_OPTIMAL_SAMPLED)
            return OSVGPU_DRAW_INVALID;
        if (t->pitch || a->flags == OSVGPU_UMD_RESOURCE_BUFFER || t->width != a->width ||
            t->height != a->height || t->format != a->format)
            return OSVGPU_DRAW_INVALID;
        if (a->flags & (OSVGPU_DRAW_VOLUME_DEPTH_MASK | OSVGPU_UMD_RESOURCE_TILED_ARRAY)) {
            if (!OSVGPU_INTERNAL_SPIRV_MIP_CHAINS || !OSVGPU_INTERNAL_SPIRV_SPATIAL_TEXTURES ||
                (t->reserved >> 16) ||
                osvgpu_spatial_mip_texture_header(a, t->reserved & 255u, t->reserved >> 8, tic))
                return OSVGPU_DRAW_INVALID;
        } else if (t->reserved) {
            if (!OSVGPU_INTERNAL_SPIRV_MIP_CHAINS || (t->reserved >> 16) ||
                osvgpu_mip_texture_header(a, t->reserved & 255u, t->reserved >> 8, tic))
                return OSVGPU_DRAW_INVALID;
        } else if (osvgpu_texture_header(a, tic)) {
            return OSVGPU_DRAW_INVALID;
        }
        return OSVGPU_OK;
    }
    const uint32_t texel = t->format == OSVGPU_SPIRV_FORMAT_R8_UNORM ? 1u :
        t->format == OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM ||
        t->format == OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM ? 4u : 0u;
    const int volume = t->source == OSVGPU_SPIRV_TEXTURE_LINEAR_3D;
    const int cube = t->source == OSVGPU_SPIRV_TEXTURE_LINEAR_CUBE;
    if ((volume || cube) && !OSVGPU_INTERNAL_SPIRV_SPATIAL_TEXTURES)
        return OSVGPU_DRAW_INVALID;
    if ((volume && (!t->reserved || t->reserved > 256)) ||
        (cube && (t->width != t->height || t->reserved)) ||
        (!volume && !cube && (t->reserved || t->source != OSVGPU_SPIRV_TEXTURE_LINEAR)))
        return OSVGPU_DRAW_INVALID;
    const uint32_t planes = volume ? t->reserved : cube ? 6u : 1u;
    const uint64_t rows_bytes = (uint64_t)t->pitch * t->height;
    const uint64_t plane_bytes = volume || cube ? osvgpu_spirv_texture_plane_bytes(rows_bytes) : rows_bytes;
    const int linear_buffer = a->flags == OSVGPU_UMD_RESOURCE_BUFFER && a->width <= a->bytes &&
        plane_bytes * planes <= a->width;
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
    // A section-backed D3D11 surface supplies its own pitch-linear layout.
    const int shared_surface = t->source == OSVGPU_SPIRV_TEXTURE_LINEAR &&
        !a->flags && t->format == OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM &&
        a->format == t->format && a->width == t->width && a->height == t->height &&
        a->pitch == t->pitch && rows_bytes <= a->bytes;
#else
    const int shared_surface = 0;
#endif
    if (!texel || (!linear_buffer && !shared_surface) ||
        t->pitch % OSVGPU_SPIRV_TEXTURE_PITCH_ALIGNMENT ||
        t->pitch < t->width * texel ||
        t->pitch > OSVGPU_SPIRV_TEXTURE_MAX_DIMENSION * 4u + OSVGPU_SPIRV_TEXTURE_PITCH_ALIGNMENT ||
        a->gpu_va % OSVGPU_SPIRV_TEXTURE_PITCH_ALIGNMENT)
        return OSVGPU_DRAW_INVALID;
    struct osvgpu_draw_allocation view = {
        .gpu_va = a->gpu_va, .bytes = plane_bytes * planes,
        .width = t->width, .height = t->height, .pitch = t->pitch,
        .format = t->format == OSVGPU_SPIRV_FORMAT_R8_UNORM ?
            OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM : t->format,
    };
    if (t->format == OSVGPU_SPIRV_FORMAT_R8_UNORM) {
        /* The shared color encoder has no one-byte format. Build the header of
         * an RGBA8 view whose pitch holds the one-byte rows, then give it the
         * R8 component sizes and the (R, 0, 0, 1) swizzle. */
        if (t->pitch < t->width * 4u) {
            view.width = t->pitch / 4u;
        }
        if (osvgpu_texture_header(&view, tic))
            return OSVGPU_DRAW_INVALID;
        tic[0] = osvgpu_color_texture_word(OSVGPU_ESCAPE_FORMAT_R8_UNORM);
        tic[4] = (tic[4] & ~0xffffu) | (t->width - 1u);
    } else if (osvgpu_texture_header(&view, tic)) {
        return OSVGPU_DRAW_INVALID;
    }
    if (volume || cube) {
        tic[4] = (tic[4] & ~(0xfu << 23)) | ((volume ? 2u : 3u) << 23);
        if (volume) tic[5] |= (planes - 1u) << 16;
    }
    return OSVGPU_OK;
}

static int sampled_sampler_header(const struct osvgpu_spirv_sampler_binding *b,
    uint32_t tsc[8])
{
    const uint32_t mip_filter = b->max_lod >> 12;
    if (mip_filter > 2 || (mip_filter && !OSVGPU_INTERNAL_SPIRV_MIP_CHAINS))
        return OSVGPU_DRAW_INVALID;
    const uint32_t address[3] = {b->address_u, b->address_v, b->address_w};
    struct osvgpu_texture_sampler sampler = {
        .min_linear = b->min_linear, .mag_linear = b->mag_linear, .mip_filter = mip_filter,
        .min_lod = b->min_lod, .max_lod = b->max_lod & 4095u, .lod_bias = b->lod_bias,
    };
    uint32_t border = 0, clamped[3];
    for (unsigned i = 0; i < 3; ++i) {
        if (address[i] < OSVGPU_SPIRV_ADDRESS_WRAP ||
            address[i] > OSVGPU_SPIRV_ADDRESS_BORDER)
            return OSVGPU_DRAW_INVALID;
        if (address[i] == OSVGPU_SPIRV_ADDRESS_BORDER) border |= 1u << i;
        clamped[i] = address[i] == OSVGPU_SPIRV_ADDRESS_BORDER ?
            OSVGPU_SPIRV_ADDRESS_CLAMP_EDGE : address[i];
    }
    sampler.address_u = clamped[0];
    sampler.address_v = clamped[1];
    sampler.address_w = clamped[2];
    if ((border ? b->border_color > OSVGPU_SPIRV_BORDER_OPAQUE_WHITE : b->border_color) ||
        osvgpu_sampler_header(&sampler, tsc))
        return OSVGPU_DRAW_INVALID;
    /* C997 address selector 3 is the sampler's border color (words 4-7). */
    for (unsigned i = 0; i < 3; ++i)
        if (border & (1u << i))
            tsc[0] = (tsc[0] & ~(7u << (3u * i))) | (3u << (3u * i));
    if (border) {
        const uint32_t one = UINT32_C(0x3f800000);
        const uint32_t color = b->border_color == OSVGPU_SPIRV_BORDER_OPAQUE_WHITE ? one : 0;
        tsc[4] = tsc[5] = tsc[6] = color;
        tsc[7] = b->border_color == OSVGPU_SPIRV_BORDER_TRANSPARENT_BLACK ? 0 : one;
    }
    return OSVGPU_OK;
}

int osvgpu_encode_c997_spirv_sampled_submission(const void *data,
    size_t bytes, const struct osvgpu_draw_allocation *alloc, size_t count,
    uint64_t write_mask, uint64_t pool_va, struct osvgpu_texture_pools *pools,
    uint32_t *push, size_t capacity, size_t *written)
{
    if (!written) return OSVGPU_DRAW_INVALID;
    *written = 0;
    if (!data || !alloc || !pools || !push || count > OSVGPU_SPIRV_SAMPLED_MAX_REFS ||
        bytes != sizeof(struct osvgpu_wddm_spirv_sampled_draw) ||
        osvgpu_spirv_packet_size(OSVGPU_WDDM_COMMAND_SPIRV_SAMPLED_DRAW) != bytes)
        return OSVGPU_DRAW_INVALID;
    /* `data` is the caller's private, stable, aligned copy. Only the inner
     * draw, whose header is rewritten, is copied again: the miniport runs this
     * on a kernel stack. */
    const struct osvgpu_wddm_spirv_sampled_draw *packet = data;
    struct osvgpu_wddm_spirv_output_draw inner;
    memcpy(&inner, &packet->draw, sizeof(inner));
    struct osvgpu_wddm_spirv_draw *header = &inner.draw.draw.work.pass.draw;
    struct osvgpu_wddm_spirv_uniform_draw *uniform = &inner.draw.draw;
    const struct osvgpu_spirv_sampled_state *sampled = &packet->sampled;
    const int depth = !!(sampled->state & OSVGPU_SPIRV_SAMPLED_D16);
    const uint32_t control = sampled->reserved;
    if (depth && (!OSVGPU_SPIRV_OPTIMAL_RGBA8_TARGET_ENABLED ||
        sampled->state != (OSVGPU_SPIRV_SAMPLED_D16 | OSVGPU_SPIRV_SAMPLED_RASTER |
            OSVGPU_SPIRV_SAMPLED_OUTPUT) || count < 6 || uniform->draw_refs != 5 ||
        uniform->work.pass.instances != 1 || !zero(&uniform->work.index, sizeof(uniform->work.index)) ||
        (control & OSVGPU_DRAW_DEPTH_INDEX_MASK) != 5 ||
        (control & ~(OSVGPU_DRAW_DEPTH_INDEX_MASK | (15u << OSVGPU_DRAW_DEPTH_COMPARE_SHIFT) | OSVGPU_DRAW_DEPTH_WRITE)) ||
        !spirv_optimal_rgba8_target(&alloc[0]) ||
        alloc[0].format != OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM ||
        alloc[4].format != OSVGPU_DXGI_FORMAT_D16_UNORM ||
        alloc[4].width != alloc[0].width || alloc[4].height != alloc[0].height ||
        inner.draw.raster.topology != OSVGPU_SPIRV_TOPOLOGY_TRIANGLE_LIST ||
        inner.output.blend.enable || inner.output.blend.write_mask != 15))
        return OSVGPU_DRAW_INVALID;
    if (header->magic != OSVGPU_WDDM_COMMAND_MAGIC ||
        header->version != OSVGPU_WDDM_COMMAND_VERSION || header->size != bytes ||
        header->operation != OSVGPU_WDDM_COMMAND_SPIRV_SAMPLED_DRAW ||
        (!depth && control) || write_mask != (1u |
            ((depth && (control & OSVGPU_DRAW_DEPTH_WRITE)) ? (1u << 4) : 0u)) ||
        (sampled->state & ~(OSVGPU_SPIRV_SAMPLED_RASTER | OSVGPU_SPIRV_SAMPLED_OUTPUT | OSVGPU_SPIRV_SAMPLED_D16)) ||
        ((sampled->state & OSVGPU_SPIRV_SAMPLED_OUTPUT) &&
            !(sampled->state & OSVGPU_SPIRV_SAMPLED_RASTER)) ||
        (!(sampled->state & OSVGPU_SPIRV_SAMPLED_RASTER) &&
            !zero(&inner.draw.raster, sizeof(inner.draw.raster))) ||
        (!(sampled->state & OSVGPU_SPIRV_SAMPLED_OUTPUT) &&
            !zero(&inner.output, sizeof(inner.output))) ||
        !sampled->texture_count || sampled->texture_count > OSVGPU_SPIRV_SAMPLED_TEXTURES ||
        sampled->sampler_count > OSVGPU_SPIRV_SAMPLED_SAMPLERS ||
        !zero(&sampled->textures[sampled->texture_count],
            (OSVGPU_SPIRV_SAMPLED_TEXTURES - sampled->texture_count) *
                sizeof(sampled->textures[0])) ||
        !zero(&sampled->samplers[sampled->sampler_count],
            (OSVGPU_SPIRV_SAMPLED_SAMPLERS - sampled->sampler_count) *
                sizeof(sampled->samplers[0])) ||
        !header->state.vertex_count || header->vertex_inputs != 1 ||
        uniform->draw_refs < 4 || uniform->draw_refs > 5 || uniform->draw_refs >= count)
        return OSVGPU_DRAW_INVALID;
    /* Textures are the last references; each one is used. */
    uint32_t first = (uint32_t)count;
    for (uint32_t i = 0; i < sampled->texture_count; ++i)
        if (sampled->textures[i].allocation < first)
            first = sampled->textures[i].allocation;
    if (first < uniform->draw_refs || first >= count) return OSVGPU_DRAW_INVALID;
    uint32_t used = 0;
    uint32_t words_out[8]; /* Validation only; the pools are filled at the end. */
    for (uint32_t i = 0; i < sampled->texture_count; ++i) {
        const struct osvgpu_spirv_texture_binding *t = &sampled->textures[i];
        if (t->allocation >= count || t->slot >= OSVGPU_TEXTURE_SLOTS ||
            sampled_texture_header(t, &alloc[t->allocation], words_out))
            return OSVGPU_DRAW_INVALID;
        for (uint32_t j = 0; j < i; ++j)
            if (sampled->textures[j].slot == t->slot) return OSVGPU_DRAW_INVALID;
        used |= 1u << (t->allocation - first);
    }
    if (used != (1u << (count - first)) - 1u) return OSVGPU_DRAW_INVALID;
    /* Only texel buffers are read without a sampler. */
    for (uint32_t i = 0; !sampled->sampler_count && i < sampled->texture_count; ++i)
        if (sampled->textures[i].source != OSVGPU_SPIRV_TEXTURE_BUFFER)
            return OSVGPU_DRAW_INVALID;
    for (uint32_t i = 0; i < sampled->sampler_count; ++i) {
        const struct osvgpu_spirv_sampler_binding *b = &sampled->samplers[i];
        if (b->slot >= OSVGPU_SAMPLER_SLOTS || sampled_sampler_header(b, words_out))
            return OSVGPU_DRAW_INVALID;
        for (uint32_t j = 0; j < i; ++j)
            if (sampled->samplers[j].slot == b->slot) return OSVGPU_DRAW_INVALID;
    }
    /* A texture is never the render target or another reference's memory. */
    for (uint32_t i = first; i < count; ++i)
        for (uint32_t j = 0; j < first; ++j)
            if (alloc[i].gpu_va < alloc[j].gpu_va + alloc[j].bytes &&
                alloc[j].gpu_va < alloc[i].gpu_va + alloc[i].bytes)
                return OSVGPU_DRAW_INVALID;
    uint32_t bind[OSVGPU_TEXTURE_POOL_BIND_WORDS];
    if (osvgpu_texture_pool_bind(pool_va, bind, OSVGPU_TEXTURE_POOL_BIND_WORDS))
        return OSVGPU_DRAW_INVALID;

    /* The remaining state is the uniform, raster or output draw, or ordinary
     * attachment work, over the references before the first texture. */
    size_t inner_bytes;
    if (sampled->state & OSVGPU_SPIRV_SAMPLED_OUTPUT) {
        header->operation = OSVGPU_WDDM_COMMAND_SPIRV_OUTPUT_DRAW;
        inner_bytes = sizeof(struct osvgpu_wddm_spirv_output_draw);
    } else if (sampled->state & OSVGPU_SPIRV_SAMPLED_RASTER) {
        header->operation = OSVGPU_WDDM_COMMAND_SPIRV_RASTER_DRAW;
        inner_bytes = sizeof(struct osvgpu_wddm_spirv_raster_draw);
    } else if (uniform->uniform[0].range || uniform->uniform[1].range) {
        header->operation = OSVGPU_WDDM_COMMAND_SPIRV_UNIFORM_DRAW;
        inner_bytes = sizeof(struct osvgpu_wddm_spirv_uniform_draw);
    } else {
        if (!zero(uniform->uniform, sizeof(uniform->uniform)) || uniform->draw_refs != first)
            return OSVGPU_DRAW_INVALID;
        header->operation = OSVGPU_WDDM_COMMAND_SPIRV_ATTACHMENT_WORK;
        inner_bytes = sizeof(struct osvgpu_wddm_spirv_indexed_pass);
    }
    header->size = (uint32_t)inner_bytes;
    size_t words = 0;
    int status;
    if (depth) {
        const int has_uniforms = uniform->uniform[0].range || uniform->uniform[1].range;
        if ((!has_uniforms && (first != 5 || !zero(uniform->uniform, sizeof(uniform->uniform)))) ||
            first > 7 || alloc[1].width != 128ull + header->vertex_bytes ||
            alloc[2].width != 128ull + header->fragment_bytes)
            return OSVGPU_DRAW_INVALID;
        for (size_t i = 1; i <= 3; ++i)
            if (alloc[i].flags != OSVGPU_UMD_RESOURCE_BUFFER) return OSVGPU_DRAW_INVALID;
        struct osvgpu_spirv_graphics pipeline = {
            .vertex = {.stage = OSVGPU_SHADER_VERTEX, .sm = 89,
                .code_bytes = header->vertex_bytes, .gprs = header->vertex_gprs},
            .fragment = {.stage = OSVGPU_SHADER_PIXEL, .sm = 89,
                .code_bytes = header->fragment_bytes, .gprs = header->fragment_gprs},
            .vertex_inputs = header->vertex_inputs, .vertex_outputs = header->vertex_outputs,
            .fragment_inputs = header->fragment_inputs,
        };
        status = osvgpu_encode_c997_spirv_draw_internal(&pipeline, &header->state,
            alloc, first, 1, NULL, has_uniforms ? uniform->uniform : NULL, 5,
            &inner.draw.raster, &inner.output,
            0, control, NULL, NULL, NULL, bind, push, capacity, &words);
    } else {
        status = spirv_submission(&inner, inner_bytes, alloc, first,
            write_mask, bind, push, capacity, &words);
    }
    if (status != OSVGPU_OK) return status;
    /* Every binding was validated above, so these cannot fail. */
    memset(pools, 0, sizeof(*pools));
    for (uint32_t i = 0; i < sampled->texture_count; ++i) {
        const struct osvgpu_spirv_texture_binding *t = &sampled->textures[i];
        if (sampled_texture_header(t, &alloc[t->allocation],
                pools->textures[OSVGPU_TEXTURE_SLOTS + t->slot]))
            return OSVGPU_DRAW_INVALID;
    }
    for (uint32_t i = 0; i < sampled->sampler_count; ++i) {
        const struct osvgpu_spirv_sampler_binding *b = &sampled->samplers[i];
        if (sampled_sampler_header(b, pools->samplers[OSVGPU_SAMPLER_SLOTS + b->slot]))
            return OSVGPU_DRAW_INVALID;
    }
    *written = words;
    return OSVGPU_OK;
}

static bool viewport_array_valid(const struct osvgpu_draw_viewport *viewports,
    uint32_t width, uint32_t height)
{
    for (uint32_t i = 0; i < OSVGPU_DRAW_VIEWPORTS; ++i) {
        const struct osvgpu_draw_viewport *vp = &viewports[i];
        for (uint32_t axis = 0; axis < 3; ++axis)
            if (!finite_bounded(vp->scale[axis]) || !finite_bounded(vp->offset[axis]))
                return false;
        if ((vp->scale[0] & 0x80000000u) ||
            (!(vp->scale[1] & 0x80000000u) && vp->scale[1]) ||
            !unit(vp->scale[2]) || !unit(vp->offset[2]) ||
            !unit(vp->depth_min) || !unit(vp->depth_max) ||
            (vp->depth_min & 0x7fffffffu) > (vp->depth_max & 0x7fffffffu) ||
            vp->scissor[0] < 0 || vp->scissor[1] < 0 ||
            vp->scissor[0] > vp->scissor[2] || vp->scissor[1] > vp->scissor[3] ||
            (uint32_t)vp->scissor[2] > width || (uint32_t)vp->scissor[3] > height)
            return false;
    }
    return true;
}

int osvgpu_encode_c997_geometry_draw(const struct osvgpu_wddm_geometry_draw *packet,
    size_t bytes, const struct osvgpu_draw_allocation *alloc, size_t count,
    uint64_t write_mask, uint32_t *push, size_t capacity, size_t *written)
{
    if (written) *written = 0;
    const bool multiple = bytes == sizeof(struct osvgpu_wddm_geometry_viewport_draw);
    if (!packet || (!multiple && bytes != sizeof(*packet)) || packet->draw.size != bytes ||
        packet->draw.operation != OSVGPU_WDDM_COMMAND_GEOMETRY_DRAW)
        return OSVGPU_DRAW_INVALID;

    struct osvgpu_wddm_draw base = packet->draw;
    base.size = sizeof(base);
    base.operation = OSVGPU_WDDM_COMMAND_DRAW;
    int status = osvgpu_draw_validate(&base, alloc, count, NULL);
    if (status) return status;
    /* Match the fixture's single position stream and linear RGBA8 output. */
    if (base.topology != 4 || base.first || base.count != 3 || base.instances != 1 ||
        base.first_instance || base.depth_control || base.cb_mask[0] || base.cb_mask[1] ||
        base.blend.enable || base.blend.write_mask != 15 || alloc[base.target].flags ||
        base.format != OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM ||
        (base.flags & (OSVGPU_DRAW_DEPTH_ONLY | OSVGPU_DRAW_WIREFRAME | OSVGPU_DRAW_ALPHA_COVERAGE)) ||
        base.buffer_count != 1 || base.attribute_count != 1 ||
        base.buffers[0].stride != 16 || base.buffers[0].offset ||
        base.attributes[0].reg || base.attributes[0].slot || base.attributes[0].offset ||
        base.attributes[0].format != 2 || base.attributes[0].per_instance)
        return OSVGPU_DRAW_UNSUPPORTED;

    /* Exactly five distinct, mapped ranges. An allocation-list ordinal alone
     * does not prove that it names disjoint backing from another ordinal. */
    const uint32_t refs[] = {base.target, base.vs, base.ps, base.buffers[0].allocation, packet->gs};
    if (count != sizeof(refs) / sizeof(refs[0]) ||
        write_mask != (UINT64_C(1) << base.target))
        return OSVGPU_DRAW_INVALID;
    for (size_t i = 0; i < count; ++i) {
        if (refs[i] >= count || !mapped(&alloc[refs[i]]))
            return OSVGPU_DRAW_INVALID;
        const struct osvgpu_draw_allocation *a = &alloc[refs[i]];
        for (size_t j = 0; j < i; ++j) {
            const struct osvgpu_draw_allocation *b = &alloc[refs[j]];
            if (a->gpu_va < b->gpu_va + b->bytes && b->gpu_va < a->gpu_va + a->bytes)
                return OSVGPU_DRAW_INVALID;
        }
    }
    if (!program(&alloc[packet->gs], packet->gs_bytes, packet->gs_gprs))
        return OSVGPU_DRAW_INVALID;
    const struct osvgpu_wddm_geometry_viewport_draw *extended = (const void *)packet;
    const struct osvgpu_draw_viewport *viewports = multiple ? extended->viewports : NULL;
    if (viewports && !viewport_array_valid(viewports, base.width, base.height))
        return OSVGPU_DRAW_INVALID;
    return osvgpu_encode_c997_draw_internal(&base, alloc, count, push, capacity, written,
        NULL, NULL, 0, 0, NULL, 0, packet,NULL,0,viewports);
}

static int tessellation_program(const struct osvgpu_compiled_program *p,
    uint32_t stage, uint32_t type, const struct osvgpu_draw_allocation *a)
{
    /* NAK emits SPHV4 VTG on SM89. Require no global stores, stream out,
     * local storage, or use of the reserved former CRS field. */
    if (p->size != sizeof(*p) || p->abi != OSVGPU_COMPILER_ABI || p->stage != stage ||
        p->sm != 89 || !p->code || p->local_bytes || p->cb_mask || p->sampler_mask ||
        !zero(p->srv_mask, sizeof(p->srv_mask)) || !zero(p->buffer_mask, sizeof(p->buffer_mask)) ||
        (p->sph[0] & 0x3ffu) != ((4u << 5) | 1u) ||
        ((p->sph[0] >> 10) & 15u) != type || (p->sph[0] & 0xf0010000u) ||
        ((p->sph[1] | p->sph[2] | p->sph[3]) & 0xffffffu))
        return 0;
    return program(a, p->code_bytes, p->gprs) &&
        a->width == (uint64_t)OSVGPU_SHADER_HEADER_BYTES + p->code_bytes;
}

int osvgpu_encode_c997_tessellation_replay(const struct osvgpu_wddm_draw *draw,
    const struct osvgpu_tessellation_pair *pair, uint32_t hull, uint32_t domain,
    const struct osvgpu_draw_allocation *alloc, size_t count, uint64_t write_mask,
    uint32_t *push, size_t capacity, size_t *written)
{
    if (!written) return OSVGPU_DRAW_INVALID;
    *written = 0;
    if (!draw || !pair || !alloc || !push || count != 6 || hull >= count || domain >= count)
        return OSVGPU_DRAW_INVALID;
    const uint32_t points = osvgpu_patch_points(draw->topology);
    if (!points || draw->first || !draw->count || draw->count % points ||
        draw->instances != 1 || draw->first_instance || draw->depth_control ||
        draw->cb_mask[0] || draw->cb_mask[1] || draw->blend.enable || draw->blend.write_mask != 15 ||
        (draw->flags & ~OSVGPU_DRAW_SCISSOR) ||
        draw->format != OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM ||
        draw->buffer_count != 1 || draw->attribute_count != 1 ||
        draw->buffers[0].stride != 16 || draw->buffers[0].offset ||
        draw->attributes[0].reg || draw->attributes[0].slot || draw->attributes[0].offset ||
        draw->attributes[0].format != 2 || draw->attributes[0].per_instance)
        return OSVGPU_DRAW_UNSUPPORTED;

    /* Validate the ordinary vertex fetch and select the raster state for
     * the domain's output primitive. Draw control will still issue PATCH. */
    struct osvgpu_wddm_draw base = *draw;
    base.topology = pair->tessellator_domain == 1 ? 2 : 4;
    int status = osvgpu_draw_validate(&base, alloc, count, NULL);
    if (status) return status;
    if (alloc[base.target].flags || write_mask != (UINT64_C(1) << base.target))
        return OSVGPU_DRAW_INVALID;

    /* The three resource-free interpolation profiles use one POSITION
     * vector and only fixed-function patch constants. */
    const uint32_t tess_domain = pair->tessellator_domain;
    const uint32_t outer[] = {2, 3, 4}, inner[] = {0, 1, 2};
    if (!tess_domain || tess_domain > 3 || pair->input_control_points != points ||
        pair->output_control_points != points || (tess_domain != 1 && points < outer[tess_domain - 1]) ||
        pair->control_point_register || pair->control_point_mask != 15 ||
        pair->outer_factor_count != outer[tess_domain - 1] ||
        pair->inner_factor_count != inner[tess_domain - 1] ||
        (pair->partitioning != 1 && pair->partitioning != 3 && pair->partitioning != 4) ||
        pair->output_primitive != (tess_domain == 1 ? 2u : 3u) ||
        pair->hull.sph[1] >> 24 != 6 || pair->hull.sph[2] >> 24 != points ||
        !tessellation_program(&pair->hull, OSVGPU_TESS_HULL, 2, &alloc[hull]) ||
        !tessellation_program(&pair->domain, OSVGPU_TESS_DOMAIN, 3, &alloc[domain]))
        return OSVGPU_DRAW_INVALID;

    const uint32_t refs[] = {base.target, base.vs, base.ps, base.buffers[0].allocation, hull, domain};
    for (size_t i = 0; i < count; ++i) {
        if (refs[i] >= count || !mapped(&alloc[refs[i]])) return OSVGPU_DRAW_INVALID;
        const struct osvgpu_draw_allocation *a = &alloc[refs[i]];
        for (size_t j = 0; j < i; ++j) {
            const struct osvgpu_draw_allocation *b = &alloc[refs[j]];
            if (a->gpu_va < b->gpu_va + b->bytes && b->gpu_va < a->gpu_va + a->bytes)
                return OSVGPU_DRAW_INVALID;
        }
    }
    const struct tessellation_state tess = {pair, hull, domain};
    return osvgpu_encode_c997_draw_internal(&base, alloc, count, push, capacity, written,
        NULL, NULL, 0, 0, NULL, 0, NULL, &tess, 0,NULL);
}

int osvgpu_encode_c997_tessellation_draw(const struct osvgpu_wddm_draw *draw,
    const struct osvgpu_tessellation_pair *pair, uint32_t hull, uint32_t domain,
    const struct osvgpu_draw_allocation *alloc, size_t count, uint64_t write_mask,
    uint32_t *push, size_t capacity, size_t *written)
{
    if (!written) return OSVGPU_DRAW_INVALID;
    *written = 0;
    if (!draw || !pair || !alloc || !push || count != 6 || hull >= count || domain >= count)
        return OSVGPU_DRAW_INVALID;
    if (draw->topology != OSVGPU_TESS_PATCH_LIST_3 || draw->count != 3)
        return OSVGPU_DRAW_UNSUPPORTED;
    if (pair->tessellator_domain != 2 || pair->partitioning != 1)
        return OSVGPU_DRAW_INVALID;
    return osvgpu_encode_c997_tessellation_replay(draw, pair, hull, domain,
        alloc, count, write_mask, push, capacity, written);
}

#define MRT_STATE_DWORDS (8+15*OSVGPU_DRAW_COLOR_TARGETS+1+OSVGPU_DRAW_COLOR_TARGETS+ \
    7+OSVGPU_C997_BLEND_EQUATION_DWORDS*OSVGPU_DRAW_COLOR_TARGETS)

static size_t emit_mrt_state(const struct osvgpu_wddm_mrt_draw *packet,
    const struct osvgpu_draw_blend *primary, const struct osvgpu_draw_allocation *targets, const uint32_t *masks,
    const uint32_t *enables, const uint32_t *constants, uint32_t *state)
{
    size_t n = 0;
    emit_color_attachments(targets, masks, packet->target_count, state, &n);
    vertex_method(state, &n, 0x1360, enables, packet->target_count);
    if (constants) {
        const uint32_t enabled = 1;
        vertex_method(state, &n, 0x12e4, &enabled, 1);
        vertex_method(state, &n, 0x131c, constants, 4);
        for (unsigned i = 0; i < packet->target_count; ++i)
            emit_blend_equation(i, i ? &packet->additional_blend[i-1] : primary,
                state, &n);
    }
    return n;
}

size_t osvgpu_c997_draw_words(const struct osvgpu_wddm_draw *draw,
    const struct osvgpu_wddm_mrt_draw *mrt, int textured, int indexed, int msaa)
{
    size_t mrt_words = 0;
    if (mrt) {
        const uint32_t *constants = draw->blend.enable ? draw->blend.constant : NULL;
        for (unsigned i = 1; !constants && i < mrt->target_count; ++i)
            if (mrt->additional_blend[i-1].enable)
                constants = mrt->additional_blend[i-1].constant;
        mrt_words = emit_mrt_state(mrt, &draw->blend, NULL, NULL, NULL, constants, NULL);
    }
    size_t words = OSVGPU_C997_VERTEX_STATE_DWORDS + OSVGPU_C997_VIEWPORT_STATE_DWORDS +
        OSVGPU_C997_TARGET_STATE_DWORDS;
    if (draw->flags & OSVGPU_DRAW_DEPTH_ONLY) {
        size_t color_words = 0;
        emit_color_target(NULL, &color_words, 0, NULL);
        words -= color_words;
    }
    if (textured || (indexed && !mrt)) words += OSVGPU_TEXTURE_POOL_BIND_WORDS;
    const int bias = draw_bias_enabled(draw);
    const uint32_t blend_enable = mrt ? 0 : draw->blend.enable;
    emit_draw_control(draw, NULL, bias, blend_enable, NULL, 0, &words);
    if (draw->depth_control) words += OSVGPU_C997_DEPTH_STATE_DWORDS;
    return words + mrt_words + draw_tail_words(draw, indexed, msaa, 0, 0, NULL, bias, blend_enable);
}

static int build_mrt_state(const struct osvgpu_wddm_mrt_draw *packet,
    const struct osvgpu_draw_index *index, const struct osvgpu_draw_allocation *alloc,
    size_t allocation_count, struct osvgpu_wddm_draw *base,
    uint32_t *state,size_t *state_words,uint32_t *reason)
{
    if ((packet->draw.flags & OSVGPU_DRAW_ALPHA_COVERAGE) || packet->target_count<2 || packet->target_count>OSVGPU_DRAW_COLOR_TARGETS ||
       (packet->draw.flags&(OSVGPU_DRAW_DEPTH_ONLY|OSVGPU_DRAW_BATCHED_BACKING)))
        return reject(reason,1,OSVGPU_DRAW_INVALID);
    *base=packet->draw;
    base->size=sizeof(*base);base->operation=OSVGPU_WDDM_COMMAND_DRAW;
    if(index){
        int status=validate_index(&packet->draw,index,alloc,allocation_count,0,0,reason);
        if(status)return status;
        /* The hardware bounds vertex fetches using the validated stream sizes. */
        base->first=0;base->count=1;
    }
    int status=osvgpu_draw_validate(base,alloc,allocation_count,reason);
    if(status)return status;
    struct osvgpu_draw_allocation targets[OSVGPU_DRAW_COLOR_TARGETS];
    uint32_t masks[OSVGPU_DRAW_COLOR_TARGETS],enables[OSVGPU_DRAW_COLOR_TARGETS];
    const uint32_t *constants=NULL;
    for(unsigned i=0;i<OSVGPU_DRAW_COLOR_TARGETS;i++){
        const uint32_t reference=i ? packet->additional_targets[i-1] : base->target;
        const uint32_t index=reference & ~OSVGPU_DRAW_TARGET_SRGB;
        const struct osvgpu_draw_blend *blend=i ? &packet->additional_blend[i-1] : &base->blend;
        if(i>=packet->target_count){
            if(reference || !zero(blend,sizeof(*blend)))return OSVGPU_DRAW_INVALID;
            continue;
        }
        if(index>=allocation_count || !osvgpu_blend_valid(blend) ||
           (packet->target_count>1 && osvgpu_blend_second_source(blend)))
            return OSVGPU_DRAW_INVALID;
        targets[i]=alloc[index];
        if(osvgpu_color_samples(targets[i].flags) != 1 || !color_target(&targets[i]) || (base->depth_control && !targets[i].flags))
            return OSVGPU_DRAW_INVALID;
        if (!i) targets[i].format = base->format;
        else if (reference & OSVGPU_DRAW_TARGET_SRGB) {
            if (!OSVGPU_ESCAPE_FORMAT_IS_RGBA8(targets[i].format)) return OSVGPU_DRAW_INVALID;
            targets[i].format = targets[i].format == OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM ?
                OSVGPU_DXGI_FORMAT_RGBA8_SRGB : OSVGPU_DXGI_FORMAT_BGRA8_SRGB;
        }
        for(size_t j=0;j<allocation_count;j++){
            const struct osvgpu_draw_allocation *other=&alloc[j];
            if(j!=index && mapped(other) && targets[i].gpu_va<other->gpu_va+other->bytes &&
               other->gpu_va<targets[i].gpu_va+targets[i].bytes)return OSVGPU_DRAW_INVALID;
        }
        masks[i]=blend->write_mask;enables[i]=blend->enable;
        if(blend->enable){
            for(unsigned c=0;constants && c<4;c++)
                if(constants[c]!=blend->constant[c])return OSVGPU_DRAW_INVALID;
            constants=blend->constant;
        }
    }
    status = validate_color_attachments(targets, masks, packet->target_count);
    if (status) return status;
    *state_words = emit_mrt_state(packet, &packet->draw.blend, targets, masks, enables, constants, state);
    /* The attachment block sets all masks and blend state just before draw. */
    base->blend=(struct osvgpu_draw_blend){0};
    return 0;
}

static int encode_mrt_draw(const struct osvgpu_wddm_mrt_draw *packet,
    const struct osvgpu_draw_index *index, const struct osvgpu_draw_allocation *alloc,
    size_t allocation_count, uint32_t *push,size_t capacity,size_t *written)
{
    struct osvgpu_wddm_draw base;
    uint32_t state[MRT_STATE_DWORDS];
    size_t words;
    int status=build_mrt_state(packet,index,alloc,allocation_count,&base,state,&words,NULL);
    if(status)return status;
    return osvgpu_encode_c997_draw_internal(&base,alloc,allocation_count,
        push,capacity,written,NULL,index,packet->draw.first,packet->draw.count,state,words,NULL,NULL,0,NULL);
}

static int textured_mrt_state(const struct osvgpu_wddm_textured_mrt_draw *packet,
    size_t bytes,const struct osvgpu_draw_allocation *alloc,size_t count,
    struct osvgpu_wddm_draw *base,uint32_t *state,size_t *words,uint32_t *reason)
{
    if(reason)*reason=0;
    if(!packet || bytes!=sizeof(*packet) || packet->draw.mrt.draw.size!=sizeof(*packet) ||
       packet->draw.mrt.draw.operation!=OSVGPU_WDDM_COMMAND_TEXTURED_MRT_DRAW)
        return reject(reason,1,OSVGPU_DRAW_INVALID);
    const struct osvgpu_draw_index *index=&packet->draw.index;
    if(!index->format && !zero(index,sizeof(*index)))return reject(reason,1,OSVGPU_DRAW_INVALID);
    const struct osvgpu_wddm_mrt_draw *mrt=&packet->draw.mrt;
    struct osvgpu_wddm_mrt_draw normalized;
#if defined(OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS) && OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
    if (mrt->draw.flags & OSVGPU_DRAW_VULKAN_INPUT_VIEWPORT) {
        if (index->format || mrt->draw.depth_control ||
            (mrt->draw.flags & ~OSVGPU_DRAW_VULKAN_INPUT_VIEWPORT) != OSVGPU_DRAW_SCISSOR ||
            mrt->target_count > 4)
            return reject(reason, 11, OSVGPU_DRAW_INVALID);
        normalized = *mrt;
        normalized.draw.flags &= ~OSVGPU_DRAW_VULKAN_INPUT_VIEWPORT;
        mrt = &normalized;
    }
#else
    (void)normalized;
#endif
    int status=build_mrt_state(mrt,index->format?index:NULL,alloc,count,base,state,words,reason);
    if(status)return status;
    uint32_t targets[OSVGPU_DRAW_COLOR_TARGETS];
    targets[0]=base->target;
    for (uint32_t slot=1; slot<mrt->target_count; ++slot)
        targets[slot]=mrt->additional_targets[slot-1] & ~OSVGPU_DRAW_TARGET_SRGB;
    if(osvgpu_textures_validate_targets(&packet->textures,alloc,count,targets,mrt->target_count))
        return reject(reason,11,OSVGPU_DRAW_INVALID);
    return 0;
}

int osvgpu_textured_mrt_draw_validate(const struct osvgpu_wddm_textured_mrt_draw *packet,
    size_t bytes,const struct osvgpu_draw_allocation *alloc,size_t count,uint32_t *reason)
{
    struct osvgpu_wddm_draw base;
    uint32_t state[MRT_STATE_DWORDS];
    size_t words;
    return textured_mrt_state(packet,bytes,alloc,count,&base,state,&words,reason);
}

int osvgpu_textured_mrt_draw_prepare(const struct osvgpu_wddm_textured_mrt_draw *packet,
    size_t bytes,const struct osvgpu_draw_allocation *alloc,size_t count,uint64_t pool_va,
    struct osvgpu_texture_pools *pools,uint32_t *push,size_t capacity,
    size_t *written,uint32_t *reason)
{
    if(written)*written=0;
    if(!pools || !push || !written || capacity<OSVGPU_C997_DRAW_MAX_DWORDS)
        return reject(reason,1,OSVGPU_DRAW_INVALID);
    struct osvgpu_wddm_draw base;
    uint32_t state[MRT_STATE_DWORDS],bind[OSVGPU_TEXTURE_POOL_BIND_WORDS];
    size_t words;
    int status=textured_mrt_state(packet,bytes,alloc,count,&base,state,&words,reason);
    if(status)return status;
    if(osvgpu_texture_pool_bind(pool_va,bind,OSVGPU_TEXTURE_POOL_BIND_WORDS))
        return reject(reason,11,OSVGPU_DRAW_INVALID);
    const struct osvgpu_wddm_draw *draw=&packet->draw.mrt.draw;
    const struct osvgpu_draw_index *index=&packet->draw.index;
    const struct c997_vulkan *viewport = NULL;
#if defined(OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS) && OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
    struct c997_vulkan input_viewport = {0};
    if (draw->flags & OSVGPU_DRAW_VULKAN_INPUT_VIEWPORT) {
        input_viewport.scale_y = base.viewport_scale[1] & 0x7fffffffu;
        input_viewport.scale_z = base.viewport_scale[2];
        viewport = &input_viewport;
    }
#endif
    status=osvgpu_encode_c997_draw_internal(&base,alloc,count,push,capacity,written,bind,
        index->format?index:NULL,draw->first,draw->count,state,words,NULL,NULL,viewport,NULL);
    if(status)return status;
    return osvgpu_texture_pools_build(&packet->textures,alloc,count,base.target,pools);
}

int osvgpu_encode_c997_mrt_draw(const struct osvgpu_wddm_mrt_draw *packet,size_t bytes,
    const struct osvgpu_draw_allocation *alloc,size_t allocation_count,
    uint32_t *push,size_t capacity,size_t *written)
{
    if(written)*written=0;
    if(!packet || bytes!=sizeof(*packet) || packet->draw.size!=sizeof(*packet) ||
       packet->draw.operation!=OSVGPU_WDDM_COMMAND_MRT_DRAW)return OSVGPU_DRAW_INVALID;
    return encode_mrt_draw(packet,NULL,alloc,allocation_count,push,capacity,written);
}

int osvgpu_encode_c997_indexed_mrt_draw(const struct osvgpu_wddm_indexed_mrt_draw *packet,
    size_t bytes,const struct osvgpu_draw_allocation *alloc,size_t allocation_count,
    uint32_t *push,size_t capacity,size_t *written)
{
    if(written)*written=0;
    if(!packet || bytes!=sizeof(*packet) || packet->mrt.draw.size!=sizeof(*packet) ||
       packet->mrt.draw.operation!=OSVGPU_WDDM_COMMAND_INDEXED_MRT_DRAW)return OSVGPU_DRAW_INVALID;
    return encode_mrt_draw(&packet->mrt,&packet->index,alloc,allocation_count,push,capacity,written);
}

int osvgpu_encode_c997_textured_draw(const struct osvgpu_wddm_draw *d,
    const struct osvgpu_draw_textures *t,const struct osvgpu_draw_allocation *a,
    size_t count,uint64_t pool_va,uint32_t *push,size_t capacity,size_t *written)
{
    uint32_t bind[14];
    if(written)*written=0;
    if(!d || osvgpu_textures_validate(t,a,count,d->target) ||
       osvgpu_texture_pool_bind(pool_va,bind,14))return OSVGPU_DRAW_INVALID;
    return osvgpu_encode_c997_draw_internal(d,a,count,push,capacity,written,bind,NULL,0,0,NULL,0,NULL,NULL,0,NULL);
}

int osvgpu_textured_draw_validate(const struct osvgpu_wddm_textured_draw *packet,
    size_t bytes,const struct osvgpu_draw_allocation *a,size_t count,uint32_t *reason)
{
    if(reason)*reason=0;
    const bool multiple = bytes == sizeof(struct osvgpu_wddm_viewport_draw);
    if(!packet || (!multiple && bytes!=sizeof(*packet)) || packet->draw.size!=bytes ||
       packet->draw.operation!=OSVGPU_WDDM_COMMAND_TEXTURED_DRAW)
        return reject(reason,1,OSVGPU_DRAW_INVALID);
    struct osvgpu_wddm_draw base=packet->draw;
#if defined(OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS) && OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
    if (base.flags & OSVGPU_DRAW_VULKAN_INPUT_VIEWPORT) {
        const struct osvgpu_draw_textures *textures = &packet->textures;
        const uint32_t mask = textures->srv_mask[1][0];
        if (!a || !mask || (mask & ~0xfu) || base.target || base.depth_control ||
            count != 4 + (size_t)__builtin_popcount(mask) ||
            (base.flags & ~OSVGPU_DRAW_VULKAN_INPUT_VIEWPORT) != OSVGPU_DRAW_SCISSOR ||
            textures->srv_mask[1][1] || textures->srv_mask[1][2] ||
            textures->srv_mask[1][3] || textures->srv_mask[0][0] ||
            textures->srv_mask[0][1] || textures->srv_mask[0][2] ||
            textures->srv_mask[0][3] || textures->sampler_mask[0] ||
            textures->sampler_mask[1])
            return reject(reason, 11, OSVGPU_DRAW_INVALID);
        unsigned input = 4;
        for (unsigned slot = 0; slot < 4; ++slot) {
            if (!(mask & (1u << slot))) continue;
            if (textures->allocations[1][slot] != input || a[input].flags ||
                a[input].format != OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM)
                return reject(reason, 11, OSVGPU_DRAW_INVALID);
            ++input;
        }
        base.flags &= ~OSVGPU_DRAW_VULKAN_INPUT_VIEWPORT;
    }
#endif
    base.size=sizeof(base);base.operation=OSVGPU_WDDM_COMMAND_DRAW;
    int status=osvgpu_draw_validate(&base,a,count,reason);
    if(status)return status;
    if (multiple) {
        const struct osvgpu_wddm_viewport_draw *extended = (const void *)packet;
        if (!viewport_array_valid(extended->viewports, base.width, base.height) ||
            (packet->draw.flags & (OSVGPU_DRAW_VULKAN_INPUT_VIEWPORT |
                OSVGPU_DRAW_BATCHED_BACKING | OSVGPU_DRAW_RT_LAYER_MASK)) ||
            a[base.target].flags == OSVGPU_UMD_RESOURCE_RGBA8_4X)
            return reject(reason, 7, OSVGPU_DRAW_INVALID);
    }
    if(osvgpu_textures_validate(&packet->textures,a,count,base.target))
        return reject(reason,11,OSVGPU_DRAW_INVALID);
    return 0;
}

/* Inputs are kernel-private stable copies. Output pools must not alias inputs
 * or push storage. Validation failures leave both outputs unchanged. */
int osvgpu_textured_draw_prepare(const struct osvgpu_wddm_textured_draw *packet,
    size_t bytes,const struct osvgpu_draw_allocation *a,size_t count,uint64_t pool_va,
    struct osvgpu_texture_pools *pools,uint32_t *push,size_t capacity,
    size_t *written,uint32_t *reason)
{
    if(written)*written=0;
    if(!pools || !push || !written || capacity<OSVGPU_C997_DRAW_MAX_DWORDS)
        return reject(reason,1,OSVGPU_DRAW_INVALID);
    int status=osvgpu_textured_draw_validate(packet,bytes,a,count,reason);
    if(status)return status;
    uint32_t bind[14];
    if(osvgpu_texture_pool_bind(pool_va,bind,14))return reject(reason,11,OSVGPU_DRAW_INVALID);
    struct osvgpu_wddm_draw base=packet->draw;
    base.size=sizeof(base);base.operation=OSVGPU_WDDM_COMMAND_DRAW;
    const struct c997_vulkan *viewport = NULL;
#if defined(OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS) && OSVGPU_INTERNAL_VULKAN_INPUT_ATTACHMENTS
    struct c997_vulkan input_viewport = {0};
    if (base.flags & OSVGPU_DRAW_VULKAN_INPUT_VIEWPORT) {
        base.flags &= ~OSVGPU_DRAW_VULKAN_INPUT_VIEWPORT;
        input_viewport.scale_y = base.viewport_scale[1] & 0x7fffffffu;
        input_viewport.scale_z = base.viewport_scale[2];
        viewport = &input_viewport;
    }
#endif
    const struct osvgpu_wddm_viewport_draw *extended = (const void *)packet;
    const struct osvgpu_draw_viewport *viewports =
        bytes == sizeof(*extended) ? extended->viewports : NULL;
    status=osvgpu_encode_c997_draw_internal(&base,a,count,push,capacity,written,bind,NULL,
        0,0,NULL,0,NULL,NULL,viewport,viewports);
    if(status)return status;
    /* All pool constraints were checked above; immutable inputs guarantee this succeeds. */
    return osvgpu_texture_pools_build(&packet->textures,a,count,base.target,pools);
}


int osvgpu_indexed_draw_validate(const struct osvgpu_wddm_indexed_draw *packet,
    size_t bytes,const struct osvgpu_draw_allocation *a,size_t count,uint32_t *reason)
{
    if(reason)*reason=0;
    if(!packet || bytes!=sizeof(*packet) || packet->draw.size!=sizeof(*packet) ||
       packet->draw.operation!=OSVGPU_WDDM_COMMAND_INDEXED_DRAW)
        return reject(reason,1,OSVGPU_DRAW_INVALID);
    const struct osvgpu_draw_index index=legacy_index(packet);
    int status=validate_index(&packet->draw,&index,a,count,0,0,reason);
    if(status)return status;
    struct osvgpu_wddm_draw base=packet->draw;
    base.size=sizeof(base);base.operation=OSVGPU_WDDM_COMMAND_DRAW;
    /* Index values are GPU data, not a CPU-trusted maximum. Validate fetch
     * layout at index0 and retain each stream's hardware byte-size bound. */
    base.first=0;base.count=1;
    status=osvgpu_draw_validate(&base,a,count,reason);
    if(status)return status;
    if(osvgpu_textures_validate(&packet->textures,a,count,base.target))
        return reject(reason,11,OSVGPU_DRAW_INVALID);
    return 0;
}
int osvgpu_indexed_draw_prepare(const struct osvgpu_wddm_indexed_draw *packet,
    size_t bytes,const struct osvgpu_draw_allocation *a,size_t count,uint64_t pool_va,
    struct osvgpu_texture_pools *pools,uint32_t *push,size_t capacity,
    size_t *written,uint32_t *reason)
{
    if(written)*written=0;
    if(!pools || !push || !written || capacity<OSVGPU_C997_DRAW_MAX_DWORDS)
        return reject(reason,1,OSVGPU_DRAW_INVALID);
    int status=osvgpu_indexed_draw_validate(packet,bytes,a,count,reason);
    if(status)return status;
    uint32_t bind[14];
    if(osvgpu_texture_pool_bind(pool_va,bind,14))return reject(reason,11,OSVGPU_DRAW_INVALID);
    struct osvgpu_wddm_draw base=packet->draw;
    base.size=sizeof(base);base.operation=OSVGPU_WDDM_COMMAND_DRAW;base.first=0;base.count=1;
    const struct osvgpu_draw_index index=legacy_index(packet);
    status=osvgpu_encode_c997_draw_internal(&base,a,count,push,capacity,written,bind,&index,
        packet->draw.first,packet->draw.count,NULL,0,NULL,NULL,0,NULL);
    if(status)return status;
    return osvgpu_texture_pools_build(&packet->textures,a,count,base.target,pools);
}

#if OSVGPU_INTERNAL_DRAW_BATCH
static size_t draw_batch_record_bytes(uint32_t operation)
{
    switch (operation) {
    case OSVGPU_WDDM_COMMAND_DRAW: return sizeof(struct osvgpu_wddm_draw);
    case OSVGPU_WDDM_COMMAND_MRT_DRAW: return sizeof(struct osvgpu_wddm_mrt_draw);
    case OSVGPU_WDDM_COMMAND_INDEXED_MRT_DRAW:
        return sizeof(struct osvgpu_wddm_indexed_mrt_draw);
    case OSVGPU_WDDM_COMMAND_TEXTURED_DRAW: return sizeof(struct osvgpu_wddm_textured_draw);
    case OSVGPU_WDDM_COMMAND_INDEXED_DRAW: return sizeof(struct osvgpu_wddm_indexed_draw);
    case OSVGPU_WDDM_COMMAND_TEXTURED_MRT_DRAW:
        return sizeof(struct osvgpu_wddm_textured_mrt_draw);
    default: return 0; /* no geometry, SPIR-V, copy, clear or nested batch */
    }
}

int osvgpu_draw_batch_parse(const void *command, size_t bytes,
    struct osvgpu_draw_batch_layout *layout, uint32_t *reason)
{
    if (reason) *reason = 0;
    if (!layout) return reject(reason, OSVGPU_DRAW_BATCH_REASON_HEADER, OSVGPU_DRAW_INVALID);
    *layout = (struct osvgpu_draw_batch_layout){0};
    layout->failed_record = OSVGPU_DRAW_BATCH_NO_RECORD;
    const struct osvgpu_wddm_draw_batch *header = command;
    if (!command || ((uintptr_t)command & 7u) || bytes < sizeof(*header) ||
        bytes > OSVGPU_DRAW_BATCH_MAX_BYTES ||
        header->magic != OSVGPU_WDDM_COMMAND_MAGIC ||
        header->version != OSVGPU_WDDM_COMMAND_VERSION || header->size != bytes ||
        header->operation != OSVGPU_WDDM_COMMAND_DRAW_BATCH ||
        header->batch_version != OSVGPU_DRAW_BATCH_VERSION ||
        header->reserved[0] || header->reserved[1])
        return reject(reason, OSVGPU_DRAW_BATCH_REASON_HEADER, OSVGPU_DRAW_INVALID);
    if (!header->count || header->count > OSVGPU_DRAW_BATCH_MAX_DRAWS)
        return reject(reason, OSVGPU_DRAW_BATCH_REASON_COUNT, OSVGPU_DRAW_INVALID);
    size_t at = sizeof(*header);
    for (uint32_t i = 0; i < header->count; ++i) {
        layout->failed_record = i;
        /* magic, version, size, operation: the start of every draw packet. */
        if (bytes - at < 4 * sizeof(uint32_t))
            return reject(reason, OSVGPU_DRAW_BATCH_REASON_RECORD_BOUNDS, OSVGPU_DRAW_INVALID);
        const uint32_t *record = (const uint32_t *)(const void *)((const uint8_t *)command + at);
        const size_t expected = draw_batch_record_bytes(record[3]);
        if (record[0] != OSVGPU_WDDM_COMMAND_MAGIC ||
            record[1] != OSVGPU_WDDM_COMMAND_VERSION || !expected || record[2] != expected)
            return reject(reason, OSVGPU_DRAW_BATCH_REASON_RECORD_HEADER, OSVGPU_DRAW_INVALID);
        if (expected > bytes - at)
            return reject(reason, OSVGPU_DRAW_BATCH_REASON_RECORD_BOUNDS, OSVGPU_DRAW_INVALID);
        layout->records[i].offset = (uint32_t)at;
        layout->records[i].bytes = (uint32_t)expected;
        layout->records[i].operation = record[3];
        at += expected;
    }
    layout->failed_record = OSVGPU_DRAW_BATCH_NO_RECORD;
    if (at != bytes)
        return reject(reason, OSVGPU_DRAW_BATCH_REASON_SIZE, OSVGPU_DRAW_INVALID);
    layout->count = header->count;
    return 0;
}

/* The plain MRT packets have no validate-only entry point: build the state the
 * encoder would build and drop it. A function of its own so that its stack is
 * used only for these records. */
static int draw_batch_mrt_validate(const struct osvgpu_wddm_mrt_draw *packet,
    const struct osvgpu_draw_index *index, const struct osvgpu_draw_allocation *alloc,
    size_t count, uint32_t *reason)
{
    struct osvgpu_wddm_draw base;
    uint32_t state[MRT_STATE_DWORDS];
    size_t words;
    return build_mrt_state(packet, index, alloc, count, &base, state, &words, reason);
}

static int draw_batch_record_validate(const void *record, uint32_t operation,
    const struct osvgpu_draw_allocation *alloc, size_t count, uint32_t *reason)
{
    switch (operation) {
    case OSVGPU_WDDM_COMMAND_DRAW:
        return osvgpu_draw_validate(record, alloc, count, reason);
    case OSVGPU_WDDM_COMMAND_MRT_DRAW:
        return draw_batch_mrt_validate(record, NULL, alloc, count, reason);
    case OSVGPU_WDDM_COMMAND_INDEXED_MRT_DRAW: {
        const struct osvgpu_wddm_indexed_mrt_draw *packet = record;
        return draw_batch_mrt_validate(&packet->mrt, &packet->index, alloc, count, reason);
    }
    case OSVGPU_WDDM_COMMAND_TEXTURED_DRAW:
        return osvgpu_textured_draw_validate(record,
            sizeof(struct osvgpu_wddm_textured_draw), alloc, count, reason);
    case OSVGPU_WDDM_COMMAND_INDEXED_DRAW:
        return osvgpu_indexed_draw_validate(record,
            sizeof(struct osvgpu_wddm_indexed_draw), alloc, count, reason);
    case OSVGPU_WDDM_COMMAND_TEXTURED_MRT_DRAW:
        return osvgpu_textured_mrt_draw_validate(record,
            sizeof(struct osvgpu_wddm_textured_mrt_draw), alloc, count, reason);
    default:
        return OSVGPU_DRAW_INVALID;
    }
}

static int draw_batch_marked(uint64_t write_mask, uint32_t index, size_t count)
{
    return index < count && ((write_mask >> index) & 1u);
}

/* What the miniport's single-draw write-access checks require, for a record
 * that has passed its validator. */
static int draw_batch_writes_marked(const void *record, uint32_t operation,
    uint64_t write_mask, size_t count)
{
    const struct osvgpu_wddm_draw *draw = record;
    if (!(draw->flags & OSVGPU_DRAW_DEPTH_ONLY) &&
        !draw_batch_marked(write_mask, draw->target, count))
        return 0;
    const uint32_t depth = draw->depth_control & OSVGPU_DRAW_DEPTH_INDEX_MASK;
    if (osvgpu_draw_writes_depth(draw) &&
        (!depth || !draw_batch_marked(write_mask, depth - 1u, count)))
        return 0;
    if (operation == OSVGPU_WDDM_COMMAND_MRT_DRAW ||
        operation == OSVGPU_WDDM_COMMAND_INDEXED_MRT_DRAW ||
        operation == OSVGPU_WDDM_COMMAND_TEXTURED_MRT_DRAW) {
        /* All three start with the MRT packet. */
        const struct osvgpu_wddm_mrt_draw *mrt = record;
        for (uint32_t slot = 1; slot < mrt->target_count &&
                slot < OSVGPU_DRAW_COLOR_TARGETS; ++slot)
            if (!draw_batch_marked(write_mask,
                    mrt->additional_targets[slot - 1] & ~OSVGPU_DRAW_TARGET_SRGB, count))
                return 0;
    }
    return 1;
}

int osvgpu_draw_batch_validate(const void *command, size_t bytes,
    const struct osvgpu_draw_allocation *allocations, size_t allocation_count,
    uint64_t write_mask, struct osvgpu_draw_batch_layout *layout, uint32_t *reason)
{
    int status = osvgpu_draw_batch_parse(command, bytes, layout, reason);
    if (status) return status;
    const uint32_t records = layout->count;
    layout->count = 0;
    if (!allocations || !allocation_count || allocation_count > OSVGPU_DRAW_MAX_ALLOCATIONS ||
        (write_mask >> allocation_count))
        return reject(reason, OSVGPU_DRAW_BATCH_REASON_ALLOCATIONS, OSVGPU_DRAW_INVALID);
    for (uint32_t i = 0; i < records; ++i) {
        const void *record = (const uint8_t *)command + layout->records[i].offset;
        const uint32_t operation = layout->records[i].operation;
        const struct osvgpu_wddm_draw *draw = record;
        layout->failed_record = i;
        /* Forms that change what the allocation list means, or that only the
         * single-draw path knows. */
        if (draw->flags & (OSVGPU_DRAW_BATCHED_BACKING | OSVGPU_DRAW_RT_LAYER_MASK |
                           OSVGPU_DRAW_VULKAN_INPUT_VIEWPORT))
            return reject(reason, OSVGPU_DRAW_BATCH_REASON_RECORD_FLAGS,
                OSVGPU_DRAW_UNSUPPORTED);
        uint32_t record_reason = 0;
        status = draw_batch_record_validate(record, operation, allocations,
            allocation_count, &record_reason);
        if (status)
            return reject(reason, record_reason ? record_reason :
                OSVGPU_DRAW_BATCH_REASON_RECORD, status);
        if (!draw_batch_writes_marked(record, operation, write_mask, allocation_count))
            return reject(reason, OSVGPU_DRAW_BATCH_REASON_WRITE, OSVGPU_DRAW_INVALID);
    }
    layout->failed_record = OSVGPU_DRAW_BATCH_NO_RECORD;
    layout->count = records;
    return 0;
}
#endif
