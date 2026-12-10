#include <assert.h>
#include <stdio.h>
#include "osvgpu/texture.h"
static void rejected(struct osvgpu_draw_allocation a)
{
 uint32_t h[8],before[8];memset(h,0x5a,sizeof(h));memcpy(before,h,sizeof(h));
 assert(osvgpu_texture_header(&a,h)==-1 && !memcmp(before,h,sizeof(h)));
}
static void buffer_views(void)
{
 struct osvgpu_draw_allocation a={.gpu_va=UINT64_C(0x1234567800),
 .width=0x200000,.bytes=0x201000,.flags=OSVGPU_UMD_RESOURCE_BUFFER};
 uint32_t h[8],saved[8];
 assert(!osvgpu_buffer_texture_header(&a,2,3,65537,h));
 assert((((uint64_t)(h[2]&0x1ffff)<<32)|h[1])==a.gpu_va+48);
 assert(h[3]==1 && (h[4]&0xffff)==0 && ((h[4]>>23)&15)==6);
 assert((h[0]&127)==1 && ((h[0]>>7)&7)==7);
 assert(((h[0]>>19)&7)==2 && ((h[0]>>28)&7)==5);
 assert(h[5]==0 && h[6]==0 && h[7]==0);
 assert(!osvgpu_buffer_texture_header(&a,2,a.width/16-1,1,h));
 memcpy(saved,h,sizeof(h));
 assert(osvgpu_buffer_texture_header(&a,2,a.width/16,1,h)==-1);
 assert(osvgpu_buffer_texture_header(&a,2,0,0,h)==-1);
 assert(osvgpu_buffer_texture_header(&a,2,UINT32_MAX,UINT32_MAX,h)==-1);
 assert(osvgpu_buffer_texture_header(&a,6,0,1,h)==-1); /* R32G32B32_FLOAT */
 a.flags=0;assert(osvgpu_buffer_texture_header(&a,2,0,1,h)==-1);
 a.flags=OSVGPU_UMD_RESOURCE_BUFFER;a.gpu_va=(UINT64_C(1)<<49)-16;
 assert(osvgpu_buffer_texture_header(&a,2,0,1,h)==-1);
 assert(!memcmp(saved,h,sizeof(h))); /* rejection must not publish a header */
 a.gpu_va=UINT64_C(0x1234567800);a.width=524288;a.bytes=528384;
 assert(!osvgpu_buffer_texture_header(&a,62,0,524288,h));
 assert((h[0]&127)==0x1d && ((h[0]>>7)&7)==4);
 assert(((h[0]>>19)&7)==2 && ((h[0]>>22)&7)==0 &&
        ((h[0]>>25)&7)==0 && ((h[0]>>28)&7)==6);
 assert(h[3]==7 && (h[4]&0xffff)==65535);
 assert(!osvgpu_buffer_texture_header(&a,62,5,4,h));
 assert((((uint64_t)(h[2]&0x1ffff)<<32)|h[1])==a.gpu_va+5);
 assert(!osvgpu_buffer_texture_header(&a,62,a.width-1,1,h));
 memcpy(saved,h,sizeof(h));
 assert(osvgpu_buffer_texture_header(&a,62,a.width,1,h)==-1);
 assert(osvgpu_buffer_texture_header(&a,62,0,a.width+1,h)==-1);
 assert(osvgpu_buffer_texture_header(&a,62,UINT32_MAX,UINT32_MAX,h)==-1);
 assert(!memcmp(saved,h,sizeof(h)));

}
/* Card #8: A8 is sampled as (0, 0, 0, A) from one byte per texel. */
static void a8_texture(void)
{
 const struct osvgpu_draw_allocation a={.gpu_va=0x100000,.bytes=4096,.width=16,.height=16,
  .pitch=256,.format=OSVGPU_ESCAPE_FORMAT_A8_UNORM};
 uint32_t h[8];
 assert(osvgpu_color_texel_bytes(65)==1 && osvgpu_color_target_format(65)==0xf7);
 assert(!osvgpu_texture_header(&a,h));
 assert((h[0]&127)==0x1d && ((h[0]>>7)&7)==2 && ((h[0]>>16)&7)==2);
 /* X, Y, Z read zero; W reads the stored component. */
 assert(((h[0]>>19)&7)==0 && ((h[0]>>22)&7)==0 && ((h[0]>>25)&7)==0 && ((h[0]>>28)&7)==2);
 assert(h[1]==0x100000 && h[3]==256>>5 && (h[4]&0xffff)==15 && (h[5]&0xffff)==15);
 struct osvgpu_draw_allocation bad=a;bad.pitch=16+8;rejected(bad);
 bad=a;bad.bytes=256*15;rejected(bad);
 bad=a;bad.flags=OSVGPU_UMD_RESOURCE_TILED_MIPS;rejected(bad);
}
/* Card #141: R8 is sampled as (R, 0, 0, 1) from one byte per texel, at the size
 * of Skia's atlas too. Pitch-linear rows are for sampling; a render target is
 * block-linear (card #170). */
static void r8_texture(void)
{
 const struct osvgpu_draw_allocation a={.gpu_va=0x100000,.bytes=2048u*2048u,.width=2048,
  .height=2048,.pitch=2048,.format=OSVGPU_ESCAPE_FORMAT_R8_UNORM};
 uint32_t h[8];
 assert(osvgpu_color_texel_bytes(61)==1 && osvgpu_color_target_format(61)==0xf3);
 assert(!osvgpu_texture_header(&a,h));
 assert((h[0]&127)==0x1d && ((h[0]>>7)&7)==2 && ((h[0]>>16)&7)==2);
 /* X reads the stored component, Y and Z zero, W float one. */
 assert(((h[0]>>19)&7)==2 && ((h[0]>>22)&7)==0 && ((h[0]>>25)&7)==0 && ((h[0]>>28)&7)==7);
 assert(h[1]==0x100000 && h[3]==2048>>5 && (h[4]&0xffff)==2047 && (h[5]&0xffff)==2047);
 struct osvgpu_draw_allocation bad=a;bad.pitch=2048+8;rejected(bad);
 bad=a;bad.bytes=2048u*2047u;rejected(bad);
}
/* Card #302: an anisotropic sampler may read one native view of A8 or R8
 * storage on the pixel stage, as it may of RGBA8 or BGRA8. BGRX8, which the
 * driver samples too, stays out. */
static void aniso_views(void)
{
 static const struct { uint32_t format, bytes_per_texel; int admitted; } formats[] = {
  {OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM,4,1},{OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM,4,1},
  {OSVGPU_ESCAPE_FORMAT_R8_UNORM,1,1},{OSVGPU_ESCAPE_FORMAT_A8_UNORM,1,1},
  {OSVGPU_DXGI_FORMAT_BGRX8_UNORM,4,0}};
 for(unsigned f=0;f<sizeof(formats)/sizeof(formats[0]);++f){
  struct osvgpu_draw_allocation a[2]={
   {.gpu_va=0x100000,.bytes=4096,.width=16,.height=16,.pitch=64,
    .format=OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM},
   {.gpu_va=0x200000,.bytes=65536,.width=64,.height=64,
    .pitch=64*formats[f].bytes_per_texel,.format=formats[f].format}};
  /* Block-linear chains of the admitted formats; the refused one is linear. */
  for(unsigned chain=0;chain<(formats[f].admitted?2u:1u);++chain){
   if(chain){
    struct osvgpu_mip_layout layout;
    assert(!osvgpu_resource_mip_layout_make(formats[f].format,64,64,7,&layout));
    a[1].flags=OSVGPU_UMD_RESOURCE_TILED_MIPS|(7u<<OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    a[1].pitch=layout.levels[0].row_bytes;
    a[1].bytes=(layout.bytes+4095u)&~4095u;
   }
   static const uint32_t modes[]={OSVGPU_SAMPLER_ANISO_BASE+2,OSVGPU_SAMPLER_ANISO_LAST,
    OSVGPU_SAMPLER_MIP_LINEAR_ANISO_16};
   for(unsigned m=0;m<3;++m){
    struct osvgpu_draw_textures t={0};
    t.srv_mask[1][0]=1;t.allocations[1][0]=1;t.sampler_mask[1]=1;
    if(chain)t.views[1][0]=(struct osvgpu_buffer_view){0,0,7};
    t.samplers[1][0]=(struct osvgpu_texture_sampler){1,1,3,3,3,modes[m],0,4095,0};
    /* The old 16x mode is the pitch-linear one: for a chain the driver sends
     * the last of the new modes instead. */
    const int want=formats[f].admitted &&
     !(chain && modes[m]==OSVGPU_SAMPLER_MIP_LINEAR_ANISO_16)?0:-1;
    assert(osvgpu_textures_validate(&t,a,2,0)==want);
    /* A second view, of the same texture, and the vertex stage. */
    struct osvgpu_draw_textures two=t;
    two.srv_mask[1][0]=3;two.allocations[1][1]=1;two.views[1][1]=two.views[1][0];
    assert(osvgpu_textures_validate(&two,a,2,0)==-1);
    struct osvgpu_draw_textures vertex={0};
    vertex.srv_mask[0][0]=1;vertex.allocations[0][0]=1;vertex.sampler_mask[0]=1;
    vertex.views[0][0]=t.views[1][0];vertex.samplers[0][0]=t.samplers[1][0];
    assert(osvgpu_textures_validate(&vertex,a,2,0)==-1);
    /* The same views with a trilinear sampler stay admitted. */
    two.samplers[1][0]=(struct osvgpu_texture_sampler){1,1,3,3,3,2,0,4095,0};
    assert(osvgpu_textures_validate(&two,a,2,0)==0);
   }
  }
 }
}
/* R16_SINT: DWM views a 512 KiB shader-resource buffer as 262144 signed
 * 16-bit elements; refusing it removed DWM's device. */
static void buffer_views_r16_sint(void)
{
 struct osvgpu_draw_allocation a={.gpu_va=UINT64_C(0x1234567800),
 .width=524288,.bytes=528384,.flags=OSVGPU_UMD_RESOURCE_BUFFER};
 uint32_t h[8],saved[8];
 assert(osvgpu_buffer_format_bytes(59)==2);
 assert(!osvgpu_buffer_texture_header(&a,59,0,262144,h));
 assert((h[0]&127)==0x1b);
 for(unsigned channel=0;channel<4;channel++)assert(((h[0]>>(7+3*channel))&7)==3);
 assert(((h[0]>>19)&7)==2 && ((h[0]>>22)&7)==0 &&
        ((h[0]>>25)&7)==0 && ((h[0]>>28)&7)==6);
 assert(h[3]==3 && (h[4]&0xffff)==65535 && ((h[4]>>23)&15)==6);
 assert(!osvgpu_buffer_texture_header(&a,59,5,4,h));
 assert((((uint64_t)(h[2]&0x1ffff)<<32)|h[1])==a.gpu_va+10);
 assert(!osvgpu_buffer_texture_header(&a,59,262143,1,h));
 memcpy(saved,h,sizeof(h));
 assert(osvgpu_buffer_texture_header(&a,59,262144,1,h)==-1);
 assert(osvgpu_buffer_texture_header(&a,59,0,262145,h)==-1);
 assert(osvgpu_buffer_texture_header(&a,59,UINT32_MAX,UINT32_MAX,h)==-1);
 assert(osvgpu_buffer_texture_header(&a,0,0,1,h)==-1);
 assert(!memcmp(saved,h,sizeof(h)));
}
/* R16G16_UINT: LogonUI views the same size of buffer as 131072 pairs; the
 * refusal reached XAML as E_OUTOFMEMORY and ended the process. */
static void buffer_views_rg16_uint(void)
{
 struct osvgpu_draw_allocation a={.gpu_va=UINT64_C(0x1234567800),
 .width=524288,.bytes=528384,.flags=OSVGPU_UMD_RESOURCE_BUFFER};
 uint32_t h[8],saved[8];
 assert(osvgpu_buffer_format_bytes(36)==4);
 assert(!osvgpu_buffer_texture_header(&a,36,0,131072,h));
 assert((h[0]&127)==0x0c);
 for(unsigned channel=0;channel<4;channel++)assert(((h[0]>>(7+3*channel))&7)==4);
 assert(((h[0]>>19)&7)==2 && ((h[0]>>22)&7)==3 &&
        ((h[0]>>25)&7)==0 && ((h[0]>>28)&7)==6);
 assert(h[3]==1 && (h[4]&0xffff)==65535 && ((h[4]>>23)&15)==6);
 assert(!osvgpu_buffer_texture_header(&a,36,5,4,h));
 assert((((uint64_t)(h[2]&0x1ffff)<<32)|h[1])==a.gpu_va+20);
 assert(!osvgpu_buffer_texture_header(&a,36,131071,1,h));
 memcpy(saved,h,sizeof(h));
 assert(osvgpu_buffer_texture_header(&a,36,131072,1,h)==-1);
 assert(osvgpu_buffer_texture_header(&a,36,0,131073,h)==-1);
 assert(osvgpu_buffer_texture_header(&a,45,0,1,h)==-1); /* D24S8 is not a buffer format */
 assert(!memcmp(saved,h,sizeof(h)));
}
/* Every typed buffer format: element size, data type for all channels, and
 * the (0,0,1) expansion of absent components with a one of the format's kind.
 * Direct2D (in DWM and LogonUI) views one 512 KiB buffer as several of these. */
static void buffer_views_format_table(void)
{
 static const struct { uint32_t format, bytes, channels, type; } expected[] = {
  {2,16,4,7},{3,16,4,4},{4,16,4,3},{10,8,4,7},{12,8,4,4},{14,8,4,3},{16,8,2,7},{17,8,2,4},{18,8,2,3},
  {24,4,4,2},{25,4,4,4},{26,4,3,7},{28,4,4,2},{30,4,4,4},{31,4,4,1},{32,4,4,3},{34,4,2,7},{36,4,2,4},
  {38,4,2,3},{41,4,1,7},{42,4,1,4},{43,4,1,3},{49,2,2,2},{50,2,2,4},{51,2,2,1},{52,2,2,3},{54,2,1,7},
  {57,2,1,4},{59,2,1,3},{61,1,1,2},{62,1,1,4},{63,1,1,1},{64,1,1,3},{87,4,4,2}};
 struct osvgpu_draw_allocation a={.gpu_va=UINT64_C(0x1234567800),
 .width=524288,.bytes=528384,.flags=OSVGPU_UMD_RESOURCE_BUFFER};
 unsigned listed=0;
 for(unsigned format=0;format<200;++format)listed+=osvgpu_buffer_format_bytes(format)!=0;
 assert(listed==sizeof(expected)/sizeof(expected[0]));
 for(unsigned i=0;i<sizeof(expected)/sizeof(expected[0]);++i){
  uint32_t h[8];const uint32_t count=a.width/expected[i].bytes;
  assert(osvgpu_buffer_format_bytes(expected[i].format)==expected[i].bytes);
  assert(!osvgpu_buffer_texture_header(&a,expected[i].format,0,count,h));
  assert(osvgpu_buffer_texture_header(&a,expected[i].format,1,count,h)==-1);
  for(unsigned channel=0;channel<4;channel++)assert(((h[0]>>(7+3*channel))&7)==expected[i].type);
  const uint32_t one=expected[i].type==3||expected[i].type==4?6u:7u;
  const int bgra=expected[i].format==87;
  assert(((h[0]>>19)&7)==(bgra?4u:2u));
  assert(((h[0]>>22)&7)==(expected[i].channels>1?3u:0u));
  assert(((h[0]>>25)&7)==(bgra?2u:expected[i].channels>2?4u:0u));
  assert(((h[0]>>28)&7)==(expected[i].channels>3?5u:one));
 }
}
static void buffer_view_transport(void)
{
 struct osvgpu_draw_allocation a[2]={
  {.gpu_va=0x100000,.bytes=8192,.width=64,.height=32,.pitch=256,.format=28},
  {.gpu_va=0x200000,.bytes=8192,.width=1024,.flags=OSVGPU_UMD_RESOURCE_BUFFER}};
 struct osvgpu_draw_textures t={0};struct osvgpu_texture_pools p,saved;
 t.srv_mask[1][0]=8;t.allocations[1][3]=1;
 t.views[1][3]=(struct osvgpu_buffer_view){2,4,60};
 assert(!osvgpu_texture_pools_build(&t,a,2,0,&p));
 assert(p.textures[131][1]==0x200040 && (p.textures[131][4]&0xffff)==59);
 for(unsigned n=0;n<32;n++)for(unsigned w=0;w<8;w++)assert(!p.samplers[n][w]);
 saved=p;t.views[1][3].count=61;
 assert(osvgpu_texture_pools_build(&t,a,2,0,&p)==-1 && !memcmp(&p,&saved,sizeof(p)));
 t.views[1][3].count=60;t.views[0][127].format=2;
 assert(osvgpu_textures_validate(&t,a,2,0)==-1);t.views[0][127].format=0;
 t.views[1][3].format=0;assert(osvgpu_textures_validate(&t,a,2,0)==-1);
 t.views[1][3]=(struct osvgpu_buffer_view){2,4,60};a[1].gpu_va=a[0].gpu_va;
 assert(osvgpu_textures_validate(&t,a,2,0)==-1);
}
static void mip_views(void)
{
 struct osvgpu_mip_layout layout;
 assert(!osvgpu_mip_layout_make(1024,1,11,&layout));
 struct osvgpu_draw_allocation a={.gpu_va=UINT64_C(0x1234567800),
  .width=1024,.height=1,.pitch=4096,.bytes=(layout.bytes+4095u)&~4095u,
  .format=87,.flags=OSVGPU_UMD_RESOURCE_TILED_MIPS|(11u<<OSVGPU_UMD_RESOURCE_MIP_SHIFT)};
 uint32_t words[8], saved[8];
 assert(!osvgpu_texture_header(&a,words));
 assert(words[1]==(uint32_t)a.gpu_va && (words[2]&0x1ffff)==(a.gpu_va>>32));
 assert(((words[2]>>21)&7)==3 && (words[3]>>28)==10);
 assert((words[4]&0x1ffff)==1023 && ((words[4]>>23)&15)==1);
 assert((words[5]&0xffff)==0 && words[7]==0xa0);
 assert(((words[0]>>19)&7)==4 && ((words[0]>>25)&7)==2);
 struct osvgpu_buffer_view view={0,3,4};
 assert(!osvgpu_resource_view_header(&a,&view,words) && words[7]==0x63);
 memcpy(saved,words,sizeof(saved));
 view.count=9;assert(osvgpu_resource_view_header(&a,&view,words));
 assert(!memcmp(saved,words,sizeof(saved)));
 view.first=UINT32_MAX;view.count=2;assert(osvgpu_resource_view_header(&a,&view,words));
 a.bytes=layout.bytes-1;rejected(a);a.bytes=(layout.bytes+4095u)&~4095u;
 a.pitch=4160;rejected(a);a.pitch=4096;
 a.flags|=0x10000;rejected(a);a.flags&=~0x10000u;
 a.flags=OSVGPU_UMD_RESOURCE_TILED_MIPS;rejected(a);
 a.flags=OSVGPU_UMD_RESOURCE_TILED_MIPS|(12u<<OSVGPU_UMD_RESOURCE_MIP_SHIFT);rejected(a);
 a.flags=OSVGPU_UMD_RESOURCE_TILED_MIPS|(11u<<OSVGPU_UMD_RESOURCE_MIP_SHIFT);
 a.gpu_va+=32;rejected(a);a.gpu_va=(UINT64_C(1)<<49)-512;rejected(a);
}
static void srgb_views(void)
{
    struct osvgpu_draw_allocation a = {
        .gpu_va=0x100000, .bytes=4096, .width=32, .height=16, .pitch=128,
        .format=OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM,
    };
    struct osvgpu_buffer_view view = {OSVGPU_DXGI_FORMAT_RGBA8_SRGB, 0, 0};
    uint32_t linear[8], encoded[8];
    assert(!osvgpu_texture_header(&a, linear));
    assert(!osvgpu_resource_view_header(&a, &view, encoded));
    linear[4] |= 1u << 22;
    assert(!memcmp(linear, encoded, sizeof(linear)));
    view.format = OSVGPU_DXGI_FORMAT_BGRA8_SRGB;
    assert(osvgpu_resource_view_header(&a, &view, encoded) == -1);
    a.format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM;
    a.flags = OSVGPU_UMD_RESOURCE_TILED_MIPS | (2u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    a.bytes = 8192;
    view.first = 1;
    view.count = 1;
    assert(!osvgpu_resource_view_header(&a, &view, encoded));
    assert((encoded[4] & (1u << 22)) && encoded[7] == 0x11);
}

static void rgb10a2_views(void)
{
    struct osvgpu_draw_allocation a = {
        .gpu_va = 0x100000, .bytes = 4096, .width = 32, .height = 16, .pitch = 128,
        .format = OSVGPU_DXGI_FORMAT_RGB10A2_UNORM,
    };
    uint32_t tic[8];
    const uint32_t components = 9u | (2u << 7) | (2u << 10) | (2u << 13) |
        (2u << 16) | (2u << 19) | (3u << 22) | (4u << 25) | (5u << 28);

    assert(!osvgpu_texture_header(&a, tic));
    assert(tic[0] == components && tic[2] == (2u << 21));
    assert(tic[3] == 4 && !(tic[4] & (1u << 22)));
    a.flags = OSVGPU_UMD_RESOURCE_TILED_MIPS | (2u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    struct osvgpu_buffer_view view = {0, 1, 1};
    assert(!osvgpu_resource_view_header(&a, &view, tic));
    assert(tic[0] == components && tic[2] == (3u << 21));
    assert(tic[7] == 0x11 && !(tic[4] & (1u << 22)));
    view.format = OSVGPU_DXGI_FORMAT_RGBA8_SRGB;
    assert(osvgpu_resource_view_header(&a, &view, tic) == -1);
    a.format = 25; /* R10G10B10A2_UINT */
    rejected(a);
}

static void rgba16f_4x_resolve(void)
{
    /* Channel data range includes signed HDR and a subnormal midpoint. */
    const uint16_t samples[4][4] = {
        {0x3c00, 0xc000, 0x0001, 0x3c00},
        {0x4000, 0x4000, 0x0001, 0x3c00},
        {0x4400, 0xc400, 0x0002, 0x3c00},
        {0x4800, 0x0000, 0x0002, 0x3c00},
    };
    const uint16_t expected[4] = {0x4380, 0xbc00, 0x0002, 0x3c00}; /* 3.75, -1, 2 ulps, 1 */
    struct osvgpu_mip_layout from, to;
    const uint32_t fp16 = OSVGPU_DXGI_FORMAT_RGBA16_FLOAT;
    const uint32_t tiled = OSVGPU_UMD_RESOURCE_TILED_MIPS | (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    assert(!osvgpu_color_4x_layout_make(fp16, 5, 3, &from));
    assert(!osvgpu_color_mip_layout_make(fp16, 5, 3, 1, &to));
    uint8_t input[4096] = {0}, output[4096] = {0};
    const osvgpu_umd_resource_desc src = {.width = 5, .height = 3, .format = fp16,
        .pitch = from.levels[0].row_bytes, .flags = OSVGPU_UMD_RESOURCE_RGBA8_4X,
        .allocation_bytes = sizeof(input)};
    const osvgpu_umd_resource_desc dst = {.width = 5, .height = 3, .format = fp16,
        .pitch = to.levels[0].row_bytes, .flags = tiled, .allocation_bytes = sizeof(output)};
    for (unsigned i = 0; i < 4; ++i) {
        uint32_t offset;
        assert(!osvgpu_rgba8_4x_sample_offset(&from, 4, 2, i, &offset));
        memcpy(input + offset, samples[i], sizeof(samples[i]));
    }
    assert(!osvgpu_rgba16f_msaa_resolve(&src, input, &dst, output));
    uint32_t pixel;
    assert(!osvgpu_mip_texel_offset(&to, 0, 4, 2, &pixel));
    assert(!memcmp(output + pixel, expected, sizeof(expected)));
    puts("RGBA16F 4x resolve: distinct HDR samples, signed channels and ties PASS");
}

static void rgba8_8x_resolve(void)
{
    struct osvgpu_mip_layout from;
    const uint32_t format = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM;
    assert(!osvgpu_color_msaa_layout_make(format, 5, 3, 8, &from));
    assert(from.levels[0].width == 20 && from.levels[0].height == 6);
    uint8_t input[4096] = {0}, output[4096] = {0};
    const osvgpu_umd_resource_desc src = {.width = 5, .height = 3, .format = format,
        .pitch = from.levels[0].row_bytes, .flags = OSVGPU_UMD_RESOURCE_COLOR_8X,
        .allocation_bytes = sizeof(input)};
    const osvgpu_umd_resource_desc dst = {.width = 5, .height = 3, .format = format,
        .pitch = 128, .allocation_bytes = sizeof(output)};
    for (unsigned i = 0; i < 8; ++i) {
        uint32_t offset;
        assert(!osvgpu_color_msaa_sample_offset(&from, 4, 2, i, 8, &offset));
        /* Write by independently specified 4x2 sample coordinates. */
        const uint32_t sx = 16 + i % 4, sy = 4 + i / 4;
        const uint32_t tile_offset = 512 + osvgpu_color_gob_offset((sx * 4) % 64, sy);
        assert(offset == tile_offset);
        input[tile_offset] = (uint8_t)(20 * i);
        input[tile_offset + 1] = (uint8_t)(i * 3);
        input[tile_offset + 3] = 255;
    }
    assert(!osvgpu_rgba8_msaa_resolve(&src, input, &dst, output));
    const uint8_t expected[] = {70, 11, 0, 255};
    assert(!memcmp(output + 2 * dst.pitch + 16, expected, sizeof(expected)));
    assert(output[0] == 0);
    puts("RGBA8 8x resolve: 4x2 layout, 8 distinct samples and rounded average PASS");
}

static void packed_sample_views(void)
{
    static const struct { uint32_t format, bytes, word; } cases[] = {
        {24, 4, 0x58d24909}, {26, 4, 0x78d7ffa1}, {67, 4, 0x78d7ffa0},
        {85, 2, 0x74e24915}, {86, 2, 0x54e24914}, {115, 2, 0x54e24912},
    };
    for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        const struct osvgpu_draw_allocation a = {0x10000u, 4096, 0, 64, 16,
            64 * cases[i].bytes, cases[i].format};
        uint32_t header[8];
        assert(osvgpu_color_texel_bytes(a.format) == cases[i].bytes);
        assert(!osvgpu_texture_header(&a, header) && header[0] == cases[i].word);
    }
    puts("packed sampled texture storage and channel selectors PASS");
}

static void float_views(uint32_t format, uint32_t components)
{
    struct osvgpu_draw_allocation a = {
        .gpu_va = 0x100000, .bytes = 4096, .width = 19, .height = 11,
        .pitch = 256, .format = format,
    };
    uint32_t h[8];
    assert(!osvgpu_texture_header(&a,h));
    assert(h[0] == components);
    assert(h[2] == 2u << 21 && h[3] == 8 && (h[4] & 0xffff) == 18);
    a.pitch = 128;
    rejected(a); /* Four-byte storage would accept this pitch. */
    a.pitch = 192;
    a.flags = OSVGPU_UMD_RESOURCE_TILED_MIPS | (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    struct osvgpu_buffer_view view = {0,0,1};
    assert(!osvgpu_resource_view_header(&a,&view,h));
    assert(h[0] == components && h[2] == 3u << 21 && !h[3] && !h[7]);
    assert(!(h[4] & (1u << 22)));
    view.format = OSVGPU_DXGI_FORMAT_RGBA8_SRGB;
    assert(osvgpu_resource_view_header(&a,&view,h));
    a.bytes = 3071;
    rejected(a);
    a.bytes = 4096;
    a.flags += 1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT;
    rejected(a);
}

static void rgba8_4x_header(void)
{
    /* Exact vectors from the pinned NIL/C997 oracle, with the RT's one-GOB tiling. */
    const uint32_t odd[8] = {0x58d24908, 0x34567000, 0x00600012, 0x00070000,
                             0xe0800008, 0x80000004, 0x03000000, 0x00000200};
    const uint32_t aligned[8] = {0x58d24908, 0x34567000, 0x00600012, 0x00070000,
                                 0xe080001f, 0x8000000f, 0x03000000, 0x00000200};
    const struct osvgpu_draw_allocation a = {
        .gpu_va = UINT64_C(0x1234567000), .bytes = 4096,
        .flags = OSVGPU_UMD_RESOURCE_RGBA8_4X, .width = 9, .height = 5,
        .pitch = 128, .format = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM,
    };
    uint32_t words[8];
    assert(!osvgpu_rgba8_4x_texture_header(&a, words));
    assert(!memcmp(words, odd, sizeof(words)));

    struct osvgpu_draw_allocation b = a;
    b.width = 32;
    b.height = 16;
    b.pitch = 256;
    b.bytes = 8192;
    assert(!osvgpu_rgba8_4x_texture_header(&b, words));
    assert(!memcmp(words, aligned, sizeof(words)));

    b.gpu_va = OSVGPU_GPFIFO_GPU_VA_LIMIT - 4096;
    assert(osvgpu_rgba8_4x_texture_header(&b, words) == -1);
#define REJECT_FIELD(field, value) do { \
        b = a; \
        b.field = (value); \
        assert(osvgpu_rgba8_4x_texture_header(&b, words) == -1); \
        assert(!memcmp(words, aligned, sizeof(words))); \
    } while (0)
    REJECT_FIELD(gpu_va, 0);
    REJECT_FIELD(gpu_va, a.gpu_va + 512);
    REJECT_FIELD(gpu_va, OSVGPU_GPFIFO_GPU_VA_LIMIT);
    REJECT_FIELD(bytes, a.bytes - 1);
    REJECT_FIELD(bytes, a.bytes + 4096);
    REJECT_FIELD(bytes, (UINT64_C(1) << 32) + a.bytes);
    REJECT_FIELD(pitch, a.pitch / 2);
    REJECT_FIELD(pitch, a.pitch * 2);
    REJECT_FIELD(width, UINT32_MAX);
    REJECT_FIELD(height, UINT32_MAX);
    REJECT_FIELD(format, OSVGPU_DXGI_FORMAT_RGBA8_SRGB);
    REJECT_FIELD(flags, 0);
    REJECT_FIELD(flags, a.flags | OSVGPU_UMD_RESOURCE_TILED_ARRAY);
    REJECT_FIELD(flags, a.flags | (2u << OSVGPU_UMD_RESOURCE_MIP_SHIFT));
#undef REJECT_FIELD
    assert(osvgpu_rgba8_4x_texture_header(NULL, words) == -1);
    assert(osvgpu_rgba8_4x_texture_header(&a, NULL) == -1);
    assert(!memcmp(words, aligned, sizeof(words)));

    /* The standalone encoder must not admit a 4x resource to a draw pool. */
    const struct osvgpu_draw_allocation draw_allocations[] = {
        {.gpu_va = 0x100000, .bytes = 4096, .width = 9, .height = 5,
         .pitch = 128, .format = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM}, a,
    };
    struct osvgpu_draw_textures textures = {0};
    textures.srv_mask[1][0] = 1;
    textures.allocations[1][0] = 1;
    assert(osvgpu_resource_view_header(&a, &textures.views[1][0], words) == -1);
    assert(osvgpu_textures_validate(&textures, draw_allocations, 2, 0) == -1);
    assert(!memcmp(words, aligned, sizeof(words)));
}

/* Cards #195, #260 and #294: a linear BC1 view, UNORM or sRGB, binds at any
 * vertex or pixel slot with any sampler or none. The block-linear sRGB chain
 * stays at pixel t0 with s0 alone. */
static void bc1_bindings(void)
{
    struct osvgpu_draw_allocation draw_allocations[2] = {
        {.gpu_va = 0x100000, .bytes = 4096, .width = 9, .height = 5,
         .pitch = 128, .format = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM},
        {.gpu_va = 0x200000, .width = 4, .height = 4,
         .flags = OSVGPU_UMD_RESOURCE_LINEAR_BC1_SRGB | (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT),
         .format = OSVGPU_DXGI_FORMAT_BC1_UNORM},
    };
    struct osvgpu_mip_layout layout;
    assert(!osvgpu_bc_layout_make_storage(OSVGPU_DXGI_FORMAT_BC1_UNORM, 4, 4, 1,
        OSVGPU_UMD_RESOURCE_LINEAR_BC1_SRGB, &layout));
    draw_allocations[1].pitch = layout.levels[0].row_bytes;
    draw_allocations[1].bytes = osvgpu_bc3_allocation_bytes(&layout);
    static const struct { uint32_t format, stage, slot, samplers; int result; } cases[] = {
        {OSVGPU_DXGI_FORMAT_BC1_UNORM, 1, 0, 0, 0},
        {OSVGPU_DXGI_FORMAT_BC1_UNORM, 1, 0, 1, 0},
        {OSVGPU_DXGI_FORMAT_BC1_UNORM, 1, 7, 1, 0},
        {OSVGPU_DXGI_FORMAT_BC1_UNORM, 1, 127, 0, 0},
        {OSVGPU_DXGI_FORMAT_BC1_UNORM, 0, 0, 1, 0},
        {OSVGPU_DXGI_FORMAT_BC1_UNORM, 0, 0, 0, 0},
        {OSVGPU_DXGI_FORMAT_BC1_UNORM, 0, 127, 1, 0},
        {OSVGPU_DXGI_FORMAT_BC1_UNORM_SRGB, 1, 0, 1, 0},
        {OSVGPU_DXGI_FORMAT_BC1_UNORM_SRGB, 1, 0, 0, 0},
        {OSVGPU_DXGI_FORMAT_BC1_UNORM_SRGB, 1, 7, 1, 0},
        {OSVGPU_DXGI_FORMAT_BC1_UNORM_SRGB, 1, 127, 0, 0},
        {OSVGPU_DXGI_FORMAT_BC1_UNORM_SRGB, 0, 0, 1, 0},
        {OSVGPU_DXGI_FORMAT_BC1_UNORM_SRGB, 0, 7, 0, 0},
    };
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        struct osvgpu_draw_textures textures = {0};
        const uint32_t stage = cases[i].stage, slot = cases[i].slot;
        draw_allocations[1].format = cases[i].format;
        textures.srv_mask[stage][slot / 32] = 1u << (slot % 32);
        textures.allocations[stage][slot] = 1;
        textures.views[stage][slot] = (struct osvgpu_buffer_view){cases[i].format, 0, 1};
        textures.sampler_mask[stage] = cases[i].samplers;
        if (cases[i].samplers)
            textures.samplers[stage][0] = (struct osvgpu_texture_sampler){0,0,3,3,3,0,0,0,0};
        assert(osvgpu_textures_validate(&textures, draw_allocations, 2, 0) == cases[i].result);
    }

    assert(!osvgpu_bc_layout_make_storage(OSVGPU_DXGI_FORMAT_BC1_UNORM_SRGB, 64, 64, 3,
        OSVGPU_UMD_RESOURCE_TILED_BC1_SRGB, &layout));
    draw_allocations[1] = (struct osvgpu_draw_allocation){
        .gpu_va = 0x200000, .bytes = osvgpu_bc3_allocation_bytes(&layout),
        .flags = OSVGPU_UMD_RESOURCE_TILED_BC1_SRGB | (3u << OSVGPU_UMD_RESOURCE_MIP_SHIFT),
        .width = 64, .height = 64, .pitch = layout.levels[0].row_bytes,
        .format = OSVGPU_DXGI_FORMAT_BC1_UNORM_SRGB};
    static const struct { uint32_t slot, samplers; int result; } tiled[] = {
        {0, 1, 0}, {0, 0, -1}, {7, 1, -1}, {7, 0, -1}, {0, 3, -1},
    };
    for (unsigned i = 0; i < sizeof(tiled) / sizeof(tiled[0]); ++i) {
        struct osvgpu_draw_textures textures = {0};
        const uint32_t slot = tiled[i].slot;
        textures.srv_mask[1][slot / 32] = 1u << (slot % 32);
        textures.allocations[1][slot] = 1;
        textures.views[1][slot] = (struct osvgpu_buffer_view){
            OSVGPU_DXGI_FORMAT_BC1_UNORM_SRGB, 0, 3};
        textures.sampler_mask[1] = tiled[i].samplers;
        for (unsigned s = 0; s < 2; ++s)
            if (tiled[i].samplers & (1u << s))
                textures.samplers[1][s] = (struct osvgpu_texture_sampler){0,0,3,3,3,0,0,0,0};
        assert(osvgpu_textures_validate(&textures, draw_allocations, 2, 0) == tiled[i].result);
    }
    /* The one binding the pixel stage takes for that chain, on a vertex shader. */
    struct osvgpu_draw_textures vertex = {0};
    vertex.srv_mask[0][0] = 1;
    vertex.allocations[0][0] = 1;
    vertex.views[0][0] = (struct osvgpu_buffer_view){OSVGPU_DXGI_FORMAT_BC1_UNORM_SRGB, 0, 3};
    vertex.sampler_mask[0] = 1;
    vertex.samplers[0][0] = (struct osvgpu_texture_sampler){0,0,3,3,3,0,0,0,0};
    assert(osvgpu_textures_validate(&vertex, draw_allocations, 2, 0) == -1);
}

/* Card #294: a one-level BC3_UNORM view binds on a vertex shader. The sRGB
 * view and the block-linear chain do not. */
static void bc3_vertex_bindings(void)
{
    struct osvgpu_draw_allocation draw_allocations[2] = {
        {.gpu_va = 0x100000, .bytes = 4096, .width = 9, .height = 5,
         .pitch = 128, .format = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM},
    };
    static const struct { uint32_t format, storage, levels; int result; } cases[] = {
        {OSVGPU_DXGI_FORMAT_BC3_UNORM, OSVGPU_UMD_RESOURCE_LINEAR_BC3, 1, 0},
        {OSVGPU_DXGI_FORMAT_BC3_UNORM_SRGB, OSVGPU_UMD_RESOURCE_LINEAR_BC3, 1, -1},
        {OSVGPU_DXGI_FORMAT_BC3_UNORM, OSVGPU_UMD_RESOURCE_TILED_BC3, 3, -1},
    };
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        const uint32_t extent = cases[i].levels == 1 ? 4 : 64;
        struct osvgpu_mip_layout layout;
        assert(!osvgpu_bc_layout_make_storage(cases[i].format, extent, extent, cases[i].levels,
            cases[i].storage, &layout));
        draw_allocations[1] = (struct osvgpu_draw_allocation){
            .gpu_va = 0x200000, .bytes = osvgpu_bc3_allocation_bytes(&layout),
            .flags = cases[i].storage | (cases[i].levels << OSVGPU_UMD_RESOURCE_MIP_SHIFT),
            .width = extent, .height = extent, .pitch = layout.levels[0].row_bytes,
            .format = cases[i].format};
        for (unsigned stage = 0; stage < 2; ++stage) {
            struct osvgpu_draw_textures textures = {0};
            textures.srv_mask[stage][0] = 1;
            textures.allocations[stage][0] = 1;
            textures.views[stage][0] =
                (struct osvgpu_buffer_view){cases[i].format, 0, cases[i].levels};
            textures.sampler_mask[stage] = 1;
            textures.samplers[stage][0] = (struct osvgpu_texture_sampler){0,0,3,3,3,0,0,0,0};
            const int result = osvgpu_textures_validate(&textures, draw_allocations, 2, 0);
            /* On the pixel stage the linear and the tiled UNORM views pass; the
             * sRGB view needs the material profile there. */
            if (stage == 0)
                assert(result == cases[i].result);
            else if (cases[i].format == OSVGPU_DXGI_FORMAT_BC3_UNORM)
                assert(result == 0);
        }
    }
}

/* Without the FP16 cube storage switch, a six-face FP16 allocation that the
 * cube header function takes gets no header through the cube view (card #335):
 * the draw table stays as it was. */
static void fp16_cube_view_off(void)
{
    struct osvgpu_mip_layout layout;
    uint32_t bytes = 0, header[8];
    assert(!osvgpu_color_array_layout_make(OSVGPU_DXGI_FORMAT_RGBA16_FLOAT, 64, 64, 5, 6,
        &layout, &bytes));
    const struct osvgpu_draw_allocation cube = {0x130040000ULL, bytes,
        OSVGPU_UMD_RESOURCE_TILED_MIPS | OSVGPU_UMD_RESOURCE_TILED_ARRAY |
            (6u << OSVGPU_UMD_RESOURCE_LAYER_SHIFT) | (5u << OSVGPU_UMD_RESOURCE_MIP_SHIFT),
        64, 64, layout.levels[0].row_bytes, OSVGPU_DXGI_FORMAT_RGBA16_FLOAT};
    const struct osvgpu_buffer_view whole = {OSVGPU_TEXTURE_FP16_CUBE_VIEW, 0, 5};
    struct osvgpu_draw_allocation rgba = cube;
    rgba.format = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM;
    assert(!osvgpu_color_array_layout_make(rgba.format, 64, 64, 5, 6, &layout, &bytes));
    rgba.bytes = bytes;
    rgba.pitch = layout.levels[0].row_bytes;
    const struct osvgpu_buffer_view view = {OSVGPU_TEXTURE_RGBA8_CUBE_VIEW, 1, 2};
    assert(!osvgpu_resource_view_header(&rgba, &view, header));
    assert(header[0] == osvgpu_color_texture_word(rgba.format) && header[7] == 0x21);
    assert(((header[4] >> 23) & 15u) == 3);
    assert(osvgpu_resource_view_header(&cube, &view, header) < 0);
    assert(!osvgpu_fp16_cube_texture_header(&cube, 0, 5, header));
#if !OSVGPU_INTERNAL_FP16_CUBE_STORAGE
    assert(osvgpu_resource_view_header(&cube, &whole, header) == -1);
#endif
}

/* Card #329: what the GPU may read through a block-linear BC mip chain's
 * header, derived from the header's eight words alone by the rule of NIL, the
 * texture layout library of the pinned Mesa (0a6fa60a, src/nouveau/nil): the
 * header holds level 0's block height; at each level it is lowered to the
 * smallest power of two GOBs that covers the level's rows of blocks
 * (Tiling::clamp, "done by the hardware at each LOD"); a block is one GOB (64
 * bytes by 8 rows) wide; each level is rounded up to whole blocks and follows
 * the one before. Nothing here calls the driver's layout code to derive them.
 * It says where the hardware reads if it follows that rule, not that it does. */
struct bc_header_reads {
    uint64_t base, end;
    uint32_t width, height, levels, view_first, view_last;
    uint64_t offset[16], size[16], row[16];
};

static int bc_header_decode(const uint32_t w[8], uint32_t block_bytes,
    struct bc_header_reads *r)
{
    /* Block-linear, one GOB wide and deep, depth one. */
    if ((w[2] >> 21) != 3u || (w[2] & 0x001f0000u) || (w[3] & 7u) || ((w[3] >> 6) & 7u) ||
        ((w[5] >> 16) & 0x7fffu) || (w[1] & 511u))
        return -1;
    const uint32_t base_log2 = (w[3] >> 3) & 7u;
    r->base = w[1] | ((uint64_t)(w[2] & 0xffffu) << 32);
    r->width = (w[4] & 0xffffu) + 1u;
    r->height = (w[5] & 0xffffu) + 1u;
    r->levels = (w[3] >> 28) + 1u;
    r->view_first = w[7] & 15u;
    r->view_last = (w[7] >> 4) & 15u;
    if (r->view_first > r->view_last || r->view_last >= r->levels)
        return -1;
    uint64_t at = 0;
    for (uint32_t level = 0; level < r->levels; ++level) {
        const uint32_t width = r->width >> level ? r->width >> level : 1u;
        const uint32_t height = r->height >> level ? r->height >> level : 1u;
        const uint32_t gob_rows = ((height + 3u) / 4u + 7u) / 8u;
        uint32_t log2 = 0;
        while ((1u << log2) < gob_rows)
            ++log2;
        if (log2 > base_log2)
            log2 = base_log2;
        const uint64_t row = (((width + 3u) / 4u) * (uint64_t)block_bytes + 63u) / 64u * 64u;
        const uint64_t tile_rows = 8u << log2;
        const uint64_t rows = ((height + 3u) / 4u + tile_rows - 1u) / tile_rows * tile_rows;
        r->offset[level] = at;
        r->row[level] = row;
        r->size[level] = row * rows;
        at += row * rows;
    }
    r->end = at;
    return 0;
}

/* Every chain the layout accepts for this size, through the header function
 * the miniport uses: the levels the rule derives are where the driver uploads
 * them, and the last one ends inside the allocation. */
static void bc_chain_extent(uint32_t format, uint32_t width, uint32_t height,
    unsigned long long *chains, uint64_t *largest_slack)
{
    const uint32_t block_bytes = format == OSVGPU_DXGI_FORMAT_BC3_UNORM ? 16u : 8u;
    const uint32_t storage = format == OSVGPU_DXGI_FORMAT_BC3_UNORM ?
        OSVGPU_UMD_RESOURCE_TILED_BC3 : OSVGPU_UMD_RESOURCE_TILED_BC1_SRGB;
    for (uint32_t count = 2; count <= OSVGPU_MAX_MIP_LEVELS; ++count) {
        struct osvgpu_mip_layout layout;
        if (osvgpu_bc_layout_make_storage(format, width, height, count, storage, &layout))
            continue;
        const uint32_t bytes = osvgpu_bc3_allocation_bytes(&layout);
        const struct osvgpu_draw_allocation chain = {0x140000000ULL, bytes,
            storage | (count << OSVGPU_UMD_RESOURCE_MIP_SHIFT), width, height,
            layout.levels[0].row_bytes, format};
        /* The whole chain, its first level alone, and its last level alone. */
        const uint32_t views[3][2] = {{0, count}, {0, 1}, {count - 1, 1}};
        for (unsigned v = 0; v < 3; ++v) {
            uint32_t header[8];
            struct bc_header_reads reads;
            assert(!osvgpu_bc_mip_texture_header(&chain, format, views[v][0], views[v][1],
                header));
            assert(!bc_header_decode(header, block_bytes, &reads));
            assert(reads.base == chain.gpu_va && reads.width == width &&
                   reads.height == height && reads.view_first == views[v][0] &&
                   reads.view_last == views[v][0] + views[v][1] - 1);
            assert(reads.levels == (reads.view_last ? count : 1));
            for (uint32_t level = 0; level < reads.levels; ++level) {
                assert(reads.offset[level] == layout.levels[level].offset);
                assert(reads.size[level] == layout.levels[level].bytes);
                assert(reads.row[level] == layout.levels[level].row_bytes);
            }
            assert(reads.end <= bytes);
            if (v == 0 && bytes - reads.end > *largest_slack)
                *largest_slack = bytes - reads.end;
        }
        ++*chains;
    }
}

static void typed_bc_views(void)
{
    static const struct { uint32_t format, block, word, srgb; } cases[] = {
        {71, 8, 0x58d24924, 0}, {72, 8, 0x58d24924, 1},
        {74, 16, 0x58d24925, 0}, {75, 16, 0x58d24925, 1},
        {77, 16, 0x58d24926, 0}, {78, 16, 0x58d24926, 1},
        {80, 8, 0x70124927, 0}, {81, 8, 0x701124a7, 0},
        {83, 16, 0x70d24928, 0}, {84, 16, 0x70d124a8, 0},
        {95, 16, 0x78d7ff91, 0}, {96, 16, 0x78d7ff90, 0},
        {98, 16, 0x58d24917, 0}, {99, 16, 0x58d24917, 1},
    };
    for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        const uint32_t format = cases[i].format;
        const uint32_t storage = OSVGPU_UMD_RESOURCE_TILED_BC;
        struct osvgpu_mip_layout layout;
        assert(osvgpu_bc_block_bytes(format) == cases[i].block);
        assert(!osvgpu_bc_layout_make_storage(format, 13, 9, 3, storage, &layout));
        const struct osvgpu_draw_allocation a = {0x140000000ull,
            osvgpu_bc3_allocation_bytes(&layout), storage | (3u << OSVGPU_UMD_RESOURCE_MIP_SHIFT),
            13, 9, layout.levels[0].row_bytes, format};
        struct osvgpu_buffer_view view = {format, 1, 2};
        uint32_t header[8];
        assert(!osvgpu_resource_view_header(&a, &view, header));
        assert(header[0] == cases[i].word && ((header[4] >> 22) & 1u) == cases[i].srgb);
        struct bc_header_reads reads;
        assert(!bc_header_decode(header, cases[i].block, &reads));
        assert(reads.view_first == 1 && reads.view_last == 2);
        assert(reads.offset[2] == layout.levels[2].offset && reads.end <= a.bytes);
        ++view.count;
        assert(osvgpu_resource_view_header(&a, &view, header) < 0);
    }
    puts("typed BC views: component selectors, signed channels, sRGB, and mip spans PASS");
}

static void bc_chain_extents(void)
{
    static const uint32_t formats[] = {OSVGPU_DXGI_FORMAT_BC3_UNORM,
        OSVGPU_DXGI_FORMAT_BC1_UNORM_SRGB};
    /* Every height and every width up to the limit, each against sizes at the
     * block-height steps and the limit. */
    static const uint32_t edges[] = {1, 4, 5, 16, 17, 64, 65, 257, 512, 513, 1024, 4096, 8192};
    unsigned long long chains = 0;
    uint64_t slack = 0;
    for (unsigned f = 0; f < sizeof(formats) / sizeof(formats[0]); ++f)
        for (uint32_t side = 1; side <= OSVGPU_UMD_MAX_TEXTURE_DIMENSION; ++side)
            for (unsigned e = 0; e < sizeof(edges) / sizeof(edges[0]); ++e) {
                bc_chain_extent(formats[f], edges[e], side, &chains, &slack);
                bc_chain_extent(formats[f], side, edges[e], &chains, &slack);
            }
    assert(chains);
    printf("block-linear BC chains: %llu checked, every level where NIL's rule puts it and "
           "inside the allocation (largest unused tail %llu bytes)\n", chains,
           (unsigned long long)slack);
}

/* A B8G8R8X8 view of a linear BGRA8 surface exists only with the D3D9 HAL switch
 * (card #269; test_d3d9_opaque_view checks its header's words). This is built
 * with the value make test was run with (card #341). */
static void bgrx_view_follows_switch(void)
{
    const struct osvgpu_draw_allocation bgra = {
        .gpu_va = 0x200000, .bytes = 1280 * 240, .width = 320, .height = 240, .pitch = 1280,
        .format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM};
    const struct osvgpu_buffer_view opaque = {OSVGPU_DXGI_FORMAT_BGRX8_UNORM, 0, 0};
    uint32_t header[8];
#if OSVGPU_INTERNAL_D3D9_HAL
    assert(!osvgpu_resource_view_header(&bgra, &opaque, header));
    puts("B8G8R8X8 view of BGRA8: made (D3D9 HAL switch 1)");
#else
    assert(osvgpu_resource_view_header(&bgra, &opaque, header) == -1);
    puts("B8G8R8X8 view of BGRA8: refused (D3D9 HAL switch 0)");
#endif
}

int main(void)
{
    const struct osvgpu_draw_allocation uint_rgba = {0x10000, 4096, 0, 2, 2, 128, OSVGPU_DXGI_FORMAT_RGBA8_UINT};
    uint32_t uint_header[8];
    assert(!osvgpu_texture_header(&uint_rgba, uint_header));
    assert((uint_header[0] & 127) == 8);
    for (unsigned channel = 0; channel < 4; ++channel)
        assert(((uint_header[0] >> (7 + 3 * channel)) & 7) == 4);

 fp16_cube_view_off();
 bc_chain_extents();
 typed_bc_views();
 bgrx_view_follows_switch();
 rgba8_4x_header();
 bc1_bindings();
 bc3_vertex_bindings();
 float_views(OSVGPU_DXGI_FORMAT_RGBA16_FLOAT, 0x58d7ff83u);
 float_views(OSVGPU_DXGI_FORMAT_RG32_FLOAT, 0x70d7ff84u);
 mip_views();
 srgb_views();
 rgb10a2_views();
 packed_sample_views();
 rgba16f_4x_resolve();
 rgba8_8x_resolve();
 a8_texture();r8_texture();aniso_views();buffer_views();buffer_views_r16_sint();buffer_views_rg16_uint();buffer_views_format_table();
 buffer_view_transport();
 struct osvgpu_draw_allocation a={.gpu_va=UINT64_C(0x1234567800),.bytes=8192,
 .width=64,.height=32,.pitch=256,.format=28},bad;
 uint32_t h[8];assert(!osvgpu_texture_header(&a,h));
 assert((((uint64_t)(h[2]&0x1ffff)<<32)|h[1])==a.gpu_va);
 assert((h[4]&0x1ffff)==63 && (h[5]&0xffff)==31);
 assert((h[5]>>31)==1 && ((h[4]>>23)&15)==7);
 assert((h[4]>>29)==7); /* sampler border; allocation has no stored border */
 assert(((h[0]>>19)&7)==2 && ((h[0]>>25)&7)==4);
 a.format=87;assert(!osvgpu_texture_header(&a,h));
 assert(((h[0]>>19)&7)==4 && ((h[0]>>25)&7)==2);
 bad=a;bad.bytes--;rejected(bad);
 bad=a;bad.gpu_va++;rejected(bad);
 bad=a;bad.width=0;rejected(bad);
 bad=a;bad.width=8193;bad.pitch=32800;bad.bytes=(uint64_t)bad.pitch*bad.height;rejected(bad);
 bad=a;bad.width=2080;bad.height=800;bad.pitch=8320;bad.bytes=(uint64_t)bad.pitch*bad.height;
 assert(!osvgpu_texture_header(&bad,h) && (h[4]&0x1ffff)==2079 && (h[5]&0xffff)==799);
 bad.width=8192;bad.height=1;bad.pitch=32768;bad.bytes=32768;
 assert(!osvgpu_texture_header(&bad,h) && (h[4]&0x1ffff)==8191);
 bad.width=1;bad.height=8192;bad.pitch=128;bad.bytes=1048576;
 assert(!osvgpu_texture_header(&bad,h) && (h[5]&0xffff)==8191);
 bad.height=8193;bad.bytes+=128;rejected(bad);
 bad=a;bad.pitch=224;rejected(bad);
 bad=a;bad.format=10;rejected(bad);
 bad=a;bad.flags=OSVGPU_UMD_RESOURCE_BUFFER;rejected(bad);
 bad=a;bad.gpu_va=(UINT64_C(1)<<49)-32;rejected(bad);
 a.pitch=1u<<21;a.bytes=(uint64_t)a.pitch*a.height;
 assert(!osvgpu_texture_header(&a,h) && (h[4]&(1u<<17)));
 struct osvgpu_texture_sampler sampler={0,0,1,2,3,0,0,0,0};
 assert(!osvgpu_sampler_header(&sampler,h));
 assert((h[0]&7)==0 && ((h[0]>>3)&7)==1 && ((h[0]>>6)&7)==2);
 assert((h[1]&7)==1 && ((h[1]>>4)&3)==1 && ((h[1]>>6)&3)==1);
 sampler.min_linear=1;sampler.mag_linear=1;
 assert(!osvgpu_sampler_header(&sampler,h));
 assert((h[1]&7)==2 && ((h[1]>>4)&3)==2);
 /* Border addressing is selector 3 with the border colour in words 4-7: zero
  * (transparent black) for mode 4. */
 memset(h,0xa5,sizeof(h));sampler.address_u=4;sampler.address_v=4;
 assert(!osvgpu_sampler_header(&sampler,h));
 assert((h[0]&7)==3 && ((h[0]>>3)&7)==3 && ((h[0]>>6)&7)==2);
 assert(!h[4] && !h[5] && !h[6] && !h[7]);
 /* Mirror once (D3D 5) is selector 5, not 4, which is OpenGL's clamp. */
 sampler.address_u=sampler.address_v=sampler.address_w=5;
 assert(!osvgpu_sampler_header(&sampler,h));
 assert((h[0]&7)==5 && ((h[0]>>3)&7)==5 && ((h[0]>>6)&7)==5);
 sampler.address_v=2;sampler.address_w=3;
 /* Modes 6 and 7 are the same selector with opaque black and opaque white. */
 for(unsigned mode=6;mode<=7;++mode){
  const uint32_t rgb=mode==7?UINT32_C(0x3f800000):0;
  memset(h,0xa5,sizeof(h));sampler.address_u=sampler.address_w=mode;sampler.address_v=3;
  assert(!osvgpu_sampler_header(&sampler,h));
  assert((h[0]&7)==3 && ((h[0]>>3)&7)==2 && ((h[0]>>6)&7)==3);
  assert(h[4]==rgb && h[5]==rgb && h[6]==rgb && h[7]==UINT32_C(0x3f800000));
  /* The sRGB copy of the colour. */
  assert((h[2]>>24)==(mode==7?0xffu:0u));
  assert(h[3]==(mode==7?UINT32_C(0x0ffff000):0u));
 }
 sampler.address_u=sampler.address_v=2;sampler.address_w=3;
 uint32_t before[8];memcpy(before,h,sizeof(h));sampler.address_u=8;
 assert(osvgpu_sampler_header(&sampler,h)==-1 && !memcmp(before,h,sizeof(h)));
 /* One border colour per sampler: its border axes must agree. */
 static const uint32_t mixed[][3]={{4,6,3},{6,7,3},{7,1,4}};
 for(unsigned i=0;i<3;++i){
  sampler.address_u=mixed[i][0];sampler.address_v=mixed[i][1];sampler.address_w=mixed[i][2];
  assert(osvgpu_sampler_header(&sampler,h)==-1 && !memcmp(before,h,sizeof(h)));
 }
 /* Modes 8 to 11 take the colour from the draw's table (card #103): the floats
  * in words 4-7 and the 8-bit sRGB copy in word 2 bits 24-31 and word 3 bits
  * 12-27. Without a table, or with the sRGB word's top byte set, nothing is
  * written. */
 struct osvgpu_border_color table[OSVGPU_BORDER_COLORS]={{{0},0}};
 for(unsigned entry=0;entry<OSVGPU_BORDER_COLORS;++entry){
  for(unsigned c=0;c<4;++c)table[entry].rgba[c]=UINT32_C(0x3e000000)+entry*16u+c;
  table[entry].srgb=UINT32_C(0x00c08040)+entry;
  memset(h,0xa5,sizeof(h));
  sampler.address_u=sampler.address_v=OSVGPU_ADDRESS_BORDER_CUSTOM+entry;
  sampler.address_w=3;
  assert(!osvgpu_sampler_header_borders(&sampler,table,h));
  assert((h[0]&7)==3 && ((h[0]>>3)&7)==3 && ((h[0]>>6)&7)==2);
  assert(!memcmp(&h[4],table[entry].rgba,16));
  assert((h[2]>>24)==0x40u+entry);
  assert(h[3]==((UINT32_C(0x80)<<12)|(UINT32_C(0xc0)<<20)));
 }
 memcpy(before,h,sizeof(h));
 assert(osvgpu_sampler_header(&sampler,h)==-1 && !memcmp(before,h,sizeof(h)));
 sampler.address_v=OSVGPU_ADDRESS_BORDER_CUSTOM; /* two colours in one sampler */
 assert(osvgpu_sampler_header_borders(&sampler,table,h)==-1 && !memcmp(before,h,sizeof(h)));
 sampler.address_v=OSVGPU_ADDRESS_BORDER_OPAQUE_WHITE;
 assert(osvgpu_sampler_header_borders(&sampler,table,h)==-1 && !memcmp(before,h,sizeof(h)));
 sampler.address_u=sampler.address_v=OSVGPU_ADDRESS_BORDER_CUSTOM+OSVGPU_BORDER_COLORS;
 assert(osvgpu_sampler_header_borders(&sampler,table,h)==-1 && !memcmp(before,h,sizeof(h)));
 sampler.address_u=sampler.address_v=OSVGPU_ADDRESS_BORDER_CUSTOM;
 table[0].srgb=UINT32_C(0x01000000);
 assert(osvgpu_sampler_header_borders(&sampler,table,h)==-1 && !memcmp(before,h,sizeof(h)));
 sampler.address_v=2;sampler.address_w=3;
 sampler.address_u=1;sampler.min_linear=2;
 assert(osvgpu_sampler_header(&sampler,h)==-1 && !memcmp(before,h,sizeof(h)));
 sampler=(struct osvgpu_texture_sampler){1,0,3,3,3,2,384,2432,-320};
 assert(!osvgpu_sampler_header(&sampler,h));
 assert(((h[1]>>6)&3)==3 && ((h[1]>>12)&0x1fff)==0x1ec0);
 assert((h[2]&0xfff)==384 && ((h[2]>>12)&0xfff)==2432);
 memcpy(before,h,sizeof(h));
 sampler.min_lod=2433;assert(osvgpu_sampler_header(&sampler,h));
 assert(!memcmp(before,h,sizeof(h)));sampler.min_lod=384;
 sampler.lod_bias=-4097;assert(osvgpu_sampler_header(&sampler,h));
 sampler.lod_bias=4096;assert(osvgpu_sampler_header(&sampler,h));
 sampler.lod_bias=0;sampler.max_lod=4096;assert(osvgpu_sampler_header(&sampler,h));
 sampler.max_lod=4095;sampler.mip_filter=3;assert(osvgpu_sampler_header(&sampler,h));
 struct osvgpu_draw_textures textures={0};
 struct osvgpu_draw_allocation allocations[2]={a,a};
 allocations[1].gpu_va=UINT64_C(0x2000000000);
 textures.srv_mask[1][0]=8;textures.allocations[1][3]=1;
 textures.sampler_mask[1]=32;
 textures.samplers[1][5]=(struct osvgpu_texture_sampler){1,1,3,3,3,0,0,0,0};
 assert(!osvgpu_textures_validate(&textures,allocations,2,0));
 textures.allocations[1][3]=2;assert(osvgpu_textures_validate(&textures,allocations,2,0));
 textures.allocations[1][3]=0;assert(osvgpu_textures_validate(&textures,allocations,2,0));
 textures.allocations[1][3]=1;allocations[1].gpu_va=allocations[0].gpu_va;
 assert(osvgpu_textures_validate(&textures,allocations,2,0));
 allocations[1].gpu_va=UINT64_C(0x2000000000);textures.sampler_mask[0]=1u<<16;
 assert(osvgpu_textures_validate(&textures,allocations,2,0));
 textures.sampler_mask[0]=0;
 struct osvgpu_texture_pools pools,snapshot;
 memset(&pools,0xa5,sizeof(pools));
 assert(!osvgpu_texture_pools_build(&textures,allocations,2,0,&pools));
 uint32_t expected[8];assert(!osvgpu_texture_header(&allocations[1],expected));
 assert(!memcmp(pools.textures[131],expected,sizeof(expected)));
 assert(pools.textures[3][0]==0 && pools.samplers[5][0]==0);
 assert(!osvgpu_sampler_header(&textures.samplers[1][5],expected));
 assert(!memcmp(pools.samplers[21],expected,sizeof(expected)));
 /* A draw's table: an entry a bound sampler names reaches its header in the
  * pool. One nobody names must be all zero, and so must the top sRGB byte. */
 {
  struct osvgpu_draw_textures colored=textures;
  struct osvgpu_texture_pools built;
  colored.samplers[1][5].address_u=OSVGPU_ADDRESS_BORDER_CUSTOM+2;
  assert(!osvgpu_textures_validate(&colored,allocations,2,0)); /* a zero colour */
  colored.borders[2]=(struct osvgpu_border_color){{1,2,3,4},UINT32_C(0x00030201)};
  assert(!osvgpu_textures_validate(&colored,allocations,2,0));
  assert(!osvgpu_texture_pools_build(&colored,allocations,2,0,&built));
  assert(built.samplers[21][4]==1 && built.samplers[21][7]==4 &&
         (built.samplers[21][2]>>24)==1 &&
         built.samplers[21][3]==((UINT32_C(2)<<12)|(UINT32_C(3)<<20)));
  colored.borders[2].srgb=UINT32_C(0x01030201);
  assert(osvgpu_textures_validate(&colored,allocations,2,0));
  colored.borders[2].srgb=UINT32_C(0x00030201);
  for(unsigned word=0;word<5;++word){
   struct osvgpu_draw_textures stray=colored;
   if(word<4)stray.borders[1].rgba[word]=1;else stray.borders[1].srgb=1;
   assert(osvgpu_textures_validate(&stray,allocations,2,0));
  }
  /* An unbound slot's sampler names nothing. */
  colored.samplers[1][6].address_u=OSVGPU_ADDRESS_BORDER_CUSTOM+1;
  colored.borders[1].rgba[0]=1;
  assert(osvgpu_textures_validate(&colored,allocations,2,0));
 }
 snapshot=pools;textures.allocations[1][3]=2;
 assert(osvgpu_texture_pools_build(&textures,allocations,2,0,&pools)==-1);
 assert(!memcmp(&snapshot,&pools,sizeof(pools)));
 uint32_t bindings[14],saved[14];
 assert(!osvgpu_texture_pool_bind(UINT64_C(0x12345000),bindings,14));
 assert(bindings[2]==0x12347000 && bindings[6]==0x12345000);
 assert(bindings[3]==31 && bindings[7]==255);
 memcpy(saved,bindings,sizeof(saved));
 assert(osvgpu_texture_pool_bind(UINT64_C(1)<<40,bindings,14));
 assert(!memcmp(saved,bindings,sizeof(saved)));
 assert(osvgpu_texture_pool_bind(0x12345000,bindings,13));
 assert(!memcmp(saved,bindings,sizeof(saved)));
 puts("texture descriptor bounds/swizzle/coordinate checks passed");return 0;
}
