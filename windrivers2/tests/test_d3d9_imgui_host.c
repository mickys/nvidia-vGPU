/* Native callback replay. The mock supplies the Win32 heap and the runtime's
 * device storage. Buffer creation, state blocks, D16 clear and the textured
 * draw encoder come from the driver. Presentation and reset are runtime edges. */
#include "osvgpu/draw.h"
#include "osvgpu/mip_layout.h"
#include "osvgpu/texture.h"
#include "../src/um/osvgpu_umd_d3d9_limits.h"
#include <assert.h>
#include <stdio.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

typedef unsigned UINT;
typedef unsigned char BYTE;
typedef void *HANDLE;
typedef int HRESULT;
#define TRUE 1
#define S_OK 0
#define E_INVALIDARG (-1)
#define E_OUTOFMEMORY (-2)
#define D3DERR_NOTAVAILABLE (-3)
#define D3DSBT_ALL 1
#define APIENTRY
#define ARRAYSIZE(a) (sizeof(a)/sizeof((a)[0]))
#define HeapAlloc(heap,flags,size) calloc(1,size)
#define HeapFree(heap,flags,ptr) free(ptr)

typedef struct resource {
    struct resource *next;
    BYTE *pixels;
    unsigned width,height,pitch,slice_pitch,levels,depth,bytes_per_element,format,buffer;
    HANDLE runtime_resource;
} osvgpu_d3d9_resource;
typedef struct { UINT Format; HANDLE hResource; } D3DDDIARG_CREATERESOURCE;
typedef struct { UINT Operation, StateBlockType; HANDLE hStateSet; } D3DDDIARG_STATESET;
typedef struct { unsigned short Stream,Offset; BYTE Type,Method,Usage,UsageIndex; } D3DDDIVERTEXELEMENT;
typedef struct decl { struct decl *next; UINT count; D3DDDIVERTEXELEMENT elements[]; } osvgpu_d3d9_decl;
typedef struct { HANDLE buffer; const BYTE *user; UINT offset,stride; } osvgpu_d3d9_stream;
typedef struct {
    struct osvgpu_d3d9_block *blocks;
    osvgpu_d3d9_resource *resources;
    UINT states[256], viewport[4], z_range[2], scissor[4], scissor_test;
    UINT stage[34],extra_stage[15][34],second_stage_operation;
    HANDLE texture,extra_textures[15],index_buffer,stream,vertex_shader,pixel_shader;
    osvgpu_d3d9_decl *decl;
    float world[16],view[16],projection[16],material[17];
    struct { int live,enabled,data; } lights[32];
    float vs_constants[256][4],ps_constants[224][4];
    int int_constants[2][16][4],bool_constants[2][16];
    osvgpu_d3d9_stream extra_streams[7];
    UINT frequency[8];
    UINT stream_offset,stream_stride,index_size,shader_generation[2];
    const void *user_stream,*user_indices;
} osvgpu_d3d9_device;
#include "../src/um/osvgpu_umd_d3d9_buffer.inc"
#include "../src/um/osvgpu_umd_d3d9_stateblock.inc"

typedef enum {D3DPT_POINTLIST=1,D3DPT_LINELIST,D3DPT_LINESTRIP,D3DPT_TRIANGLELIST,
              D3DPT_TRIANGLESTRIP,D3DPT_TRIANGLEFAN} D3DPRIMITIVETYPE;
enum {D3DTOP_DISABLE=1,D3DTOP_SELECTARG1,D3DTOP_SELECTARG2,D3DTOP_MODULATE,D3DTOP_ADD=7};
enum {D3DTA_DIFFUSE,D3DTA_CURRENT,D3DTA_TEXTURE,D3DSPDM_SATURATE=1<<20};
typedef uint64_t UINT64;
typedef int64_t INT64;
typedef int BOOL;
#define FALSE 0
#define D3DSTREAMSOURCE_INSTANCEDATA (1u<<31)
#define D3DSTREAMSOURCE_INDEXEDDATA (1u<<30)
#include "../src/um/osvgpu_umd_d3d9_windows.inc"
#include "../src/um/osvgpu_umd_d3d9_stages.inc"

typedef struct { UINT Stream,Divider; } D3DDDIARG_SETSTREAMSOURCEFREQ;
typedef size_t SIZE_T;
typedef uintptr_t UINT_PTR;
typedef unsigned short USHORT;
#define MAXD3DDECLLENGTH 64
#define D3DDECLTYPE_FLOAT4 3
#define D3DDECLTYPE_D3DCOLOR 4
#define SUCCEEDED(hr) ((hr)>=0)
#define min(a,b) ((a)<(b)?(a):(b))
#define max(a,b) ((a)>(b)?(a):(b))
static osvgpu_d3d9_resource *find_resource(osvgpu_d3d9_device *dev,HANDLE handle)
{
    for (osvgpu_d3d9_resource *r=dev->resources;r;r=r->next) if(r==handle)return r;
    return NULL;
}
static const BYTE *stream_bytes(osvgpu_d3d9_device *dev,UINT64 *bytes)
{
    const osvgpu_d3d9_resource *r=find_resource(dev,dev->stream);
    *bytes=r?r->width:0; return r?r->pixels:NULL;
}
static UINT vertex_index(const BYTE *indices,UINT size,UINT index)
{
    UINT value=0;
    if (!indices)return index;
    memcpy(&value,indices+size*index,size);
    return value;
}
static UINT recorded_instances;
static HRESULT draw_single(osvgpu_d3d9_device *dev,D3DPRIMITIVETYPE type,UINT primitives,
                           INT64 base,const BYTE *indices,UINT size)
{
    assert(!base && !indices && !size && type==D3DPT_TRIANGLELIST && primitives==1);
    assert(dev->decl->elements[1].Stream==0 && dev->decl->elements[1].Offset==4);
    assert(dev->stream_stride==8 && dev->stream_offset==0);
    UINT packed[6]; memcpy(packed,dev->user_stream,sizeof(packed));
    for (UINT i=0;i<3;++i) {
        assert(packed[2*i]==33-11*i);
        assert(packed[2*i+1]==(recorded_instances<2 ? 17u : 39u));
    }
    ++recorded_instances;
    return S_OK;
}
#include "../src/um/osvgpu_umd_d3d9_streams.inc"

static void check_instances(void)
{
    UINT positions[]={99,11,22,33}, colors[]={99,17,99,39};
    osvgpu_d3d9_resource instances={.width=sizeof(colors),.pixels=(BYTE *)colors};
    osvgpu_d3d9_resource geometry={.next=&instances,.width=sizeof(positions),.pixels=(BYTE *)positions};
    osvgpu_d3d9_decl *decl=calloc(1,sizeof(*decl)+2*sizeof(*decl->elements)); assert(decl);
    decl->count=2;decl->elements[1].Stream=7;decl->elements[1].Type=D3DDECLTYPE_D3DCOLOR;
    osvgpu_d3d9_device dev={.decl=decl,.resources=&geometry,.stream=&geometry,.stream_offset=4,.stream_stride=4};
    dev.extra_streams[6]=(osvgpu_d3d9_stream){&instances,NULL,4,8};
    assert(set_stream_freq(&dev,&(D3DDDIARG_SETSTREAMSOURCEFREQ){0,D3DSTREAMSOURCE_INDEXEDDATA|4})==S_OK);
    assert(set_stream_freq(&dev,&(D3DDDIARG_SETSTREAMSOURCEFREQ){7,D3DSTREAMSOURCE_INSTANCEDATA|2})==S_OK);
    const uint16_t indices[]={3,2,1};
    assert(draw_vertices(&dev,D3DPT_TRIANGLELIST,1,-4,(const BYTE *)indices,2,-1)==S_OK);
    assert(recorded_instances==4 && dev.decl==decl && !dev.user_stream && dev.stream_offset==4 && dev.stream_stride==4);
    --instances.width;
    assert(draw_vertices(&dev,D3DPT_TRIANGLELIST,1,-4,(const BYTE *)indices,2,-1)==E_INVALIDARG);
    assert(recorded_instances==4);
    free(decl);
}

static void check_windows(void)
{
    const UINT capacity=65536 / 80; /* Five float4 attributes in a fixed-function draw. */
    for (D3DPRIMITIVETYPE type=D3DPT_POINTLIST;type<=D3DPT_TRIANGLEFAN;++type) {
        UINT left=d3d9_expanded_count(type,65535), primitives=0;
        assert(left && !d3d9_expanded_count(type,65536));
        while (left) {
            UINT shared;
            const UINT part=d3d9_window_size(type,left,capacity,&shared);
            assert(part && part<=capacity && part<=left);
            switch (type) {
            case D3DPT_POINTLIST: primitives+=part; break;
            case D3DPT_LINELIST: assert(part%2==0); primitives+=part/2; break;
            case D3DPT_LINESTRIP: primitives+=part-1; break;
            case D3DPT_TRIANGLELIST:
            case D3DPT_TRIANGLEFAN: assert(part%3==0); primitives+=part/3; break;
            case D3DPT_TRIANGLESTRIP:
                assert(part==left || !(part%2)); primitives+=part-2; break;
            }
            left=part==left ? 0 : left-part+shared;
        }
        assert(primitives==65535);
    }
}

/* Evaluate just the four SM2 operations emitted by the fixed-function path.
 * Each texld must reference the intended sampler and coordinate set. */
static void check_stage_color(UINT op, float expected)
{
    const fixed_stage stages[FIXED_STAGES]={
        {{D3DTOP_MODULATE,D3DTA_TEXTURE,D3DTA_DIFFUSE},
         {D3DTOP_SELECTARG1,D3DTA_TEXTURE,0},0,1},
        {{op,D3DTA_CURRENT,D3DTA_TEXTURE},
         {D3DTOP_SELECTARG2,0,D3DTA_CURRENT},1,1},
        {.color={.op=D3DTOP_DISABLE}},
    };
    UINT code[FIXED_SHADER_WORDS];
    UINT words=fixed_stage_code(stages,code), samples=0;
    assert(words && code[words-1]==0xffff);
    for (UINT channel=0;channel<4;++channel) {
        float r[3]={0}, output=-1.f;
        for (UINT i=1;i<words-1;) {
            UINT inst=code[i++], opcode=inst&0xffff, n=inst>>24;
            const UINT *a=code+i;
            assert(i+n<words); i+=n;
            if (opcode==31) continue; /* dcl */
            if (opcode==66) {
                UINT slot=a[2]&0x7ff;
                assert(slot<2 && (a[1]&0x7ff)==slot && (a[0]&0x7ff)==2);
                samples|=1u<<slot;
                r[2]=slot ? .75f : .5f;
                continue;
            }
            assert(opcode==1 || opcode==2 || opcode==5);
            if (!(a[0]&(1u<<(16+channel)))) continue;
            float src[2]={0};
            for (UINT j=1;j<n;++j) {
                assert((a[j]&0x7ff)<3);
                src[j-1]=(a[j]>>28)==9 ? .5f : r[a[j]&0x7ff];
            }
            float result=opcode==1 ? src[0] : opcode==2 ? src[0]+src[1] : src[0]*src[1];
            if (a[0]&D3DSPDM_SATURATE && result>1.f) result=1.f;
            if (a[0]&0x800) output=result;
            else r[a[0]&0x7ff]=result;
        }
        assert(output==(channel==3 ? .5f : expected));
    }
    assert(samples==(op==D3DTOP_SELECTARG1 ? 1u : 3u));
}

typedef struct { float x,y,z; uint32_t color; float u,v; } gui_vertex;
static void frame(UINT width,UINT height)
{
    osvgpu_d3d9_device dev={0};
    struct osvgpu_mip_level depth;
    assert(!osvgpu_depth_layout_make(OSVGPU_DXGI_FORMAT_D16_UNORM,width,height,&depth));
    uint32_t push[OSVGPU_C997_DRAW_MAX_DWORDS];
    size_t words=0;
    assert(!osvgpu_encode_c997_depth_clear(0x180000,width,height,depth.row_bytes,
        (depth.bytes+4095u)&~4095u,OSVGPU_DXGI_FORMAT_D16_UNORM,0x3f800000,
        0,0,push,ARRAYSIZE(push),&words) && words);

    D3DDDIARG_CREATERESOURCE vb={.Format=100},ib={.Format=101};
    const gui_vertex vertices[]={{0,0,.5f,0x80ffffff,0,0},{16,0,.5f,0x80ffffff,1,0},
        {0,16,.5f,0x80ffffff,0,1},{16,16,.5f,0x80ffffff,1,1}};
    const uint16_t indices[]={0,1,2,2,1,3};
    assert(create_dynamic_buffer(&dev,&vb,sizeof(vertices))==S_OK);
    assert(create_dynamic_buffer(&dev,&ib,sizeof(indices))==S_OK);
    osvgpu_d3d9_resource *vertex=vb.hResource,*index=ib.hResource;
    memcpy(vertex->pixels,vertices,vertex->width); memcpy(index->pixels,indices,index->width);
    D3DDDIARG_STATESET block={.Operation=D9_BLOCK_CREATE,.StateBlockType=D3DSBT_ALL};
    assert(state_set(&dev,&block)==S_OK);
    dev.projection[0]=1; block.Operation=D9_BLOCK_CAPTURE;
    assert(state_set(&dev,&block)==S_OK);
    dev.stream=vertex; dev.stream_stride=sizeof(gui_vertex);
    dev.index_buffer=index; dev.index_size=sizeof(uint16_t);
    uint32_t font=0xff00ff00; dev.texture=&font;
    dev.projection[0]=2.f/width; dev.projection[5]=-2.f/height;
    dev.scissor_test=1; dev.scissor[0]=dev.scissor[1]=4; dev.scissor[2]=dev.scissor[3]=12;
    dev.states[27]=1; /* D3DRS_ALPHABLENDENABLE */
    uint32_t pitch=(width*4u+255u)&~255u;
    struct osvgpu_draw_allocation allocations[]={
        {0x100000,(pitch*height+4095u)&~4095u,0,width,height,pitch,OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM},
        {0x110000,4096,1,240,1,240,0},{0x120000,4096,1,384,1,384,0},
        {0x130000,4096,1,384,1,384,0},
        {0x140000,4096,0,1,1,256,OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM}};
    struct osvgpu_wddm_textured_draw packet={0};
    struct osvgpu_wddm_draw *d=&packet.draw;
    d->magic=OSVGPU_WDDM_COMMAND_MAGIC;d->version=OSVGPU_WDDM_COMMAND_VERSION;
    d->operation=OSVGPU_WDDM_COMMAND_TEXTURED_DRAW;d->size=sizeof(packet);
    d->width=width;d->height=height;d->pitch=pitch;d->format=allocations[0].format;
    d->vs=1;d->ps=2;d->vs_bytes=112;d->ps_bytes=256;d->vs_gprs=d->ps_gprs=24;
    d->blend.write_mask=15;d->blend.enable=dev.states[27];
    d->blend.color_op=d->blend.alpha_op=1;
    d->blend.color_src=5;d->blend.color_dst=d->blend.alpha_dst=6;d->blend.alpha_src=2;
    d->count=index->width/dev.index_size;d->instances=1;d->topology=4;
    d->buffer_count=1;d->buffers[0]=(struct osvgpu_draw_buffer){3,0,64,0};
    d->attribute_count=4;
    for (UINT i=0;i<4;++i) d->attributes[i]=(struct osvgpu_draw_attribute){i,0,16*i,2,0,0};
    for (UINT i=0;i<d->count;++i) {
        uint16_t idx; memcpy(&idx,index->pixels+2*i,2);
        assert(idx<vertex->width/dev.stream_stride);
    }
    d->flags=OSVGPU_DRAW_SCISSOR;memcpy(d->scissor,dev.scissor,sizeof(d->scissor));
    const float scale[]={width*.5f,height*(-.5f),1},offset[]={width*.5f,height*.5f,0};
    memcpy(d->viewport_scale,scale,sizeof(scale));memcpy(d->viewport_offset,offset,sizeof(offset));
    d->depth_max=0x3f800000;
    packet.textures.srv_mask[1][0]=packet.textures.sampler_mask[1]=1;
    packet.textures.allocations[1][0]=4;
    packet.textures.samplers[1][0]=(struct osvgpu_texture_sampler){
        .address_u=3,.address_v=3,.address_w=3,.min_linear=1,.mag_linear=1,.max_lod=4095};
    struct osvgpu_texture_pools pools;
    uint32_t reason;
    int status=osvgpu_textured_draw_prepare(&packet,sizeof(packet),allocations,5,0x600000,
        &pools,push,ARRAYSIZE(push),&words,&reason);
    if (status) fprintf(stderr,"draw validation %d, reason %u\n",status,reason);
    assert(!status && words);
    block.Operation=D9_BLOCK_EXECUTE;assert(state_set(&dev,&block)==S_OK);
    assert(!dev.stream && !dev.index_buffer && !dev.texture && !dev.scissor_test &&
           !dev.states[27] && dev.projection[0]==1);
    forget_block_binding(&dev,vertex);
    block.Operation=D9_BLOCK_DELETE;assert(state_set(&dev,&block)==S_OK && !dev.blocks);
    free(index); free(vertex);
}

int main(void)
{
    UINT width,height;
    assert(d3d9_l8_volume_layout(256,256,256,&width,&height));
    assert(width==2048 && height==2048 && width*height*4==OSVGPU_RESOURCE_MAX_BYTES);
    assert(d3d9_l8_volume_layout(15,29,71,&width,&height));
    assert(width*4%OSVGPU_UMD_ROW_ALIGNMENT==0 && width*height*4>=15*29*71 &&
           width*(height-1)*4<15*29*71);
    assert(!d3d9_l8_volume_layout(0,256,256,&width,&height));
    assert(!d3d9_l8_volume_layout(256,257,256,&width,&height));
    assert(d3d9_depth_bias_units(.125f,1)==8191.875f);
    assert(d3d9_depth_bias_units(-1.f,0)==-16777215.f);
    check_instances();
    check_windows();
    stream_field field={.bytes=24,.base=4,.stride=8,.size=4,.frequency=D3DSTREAMSOURCE_INSTANCEDATA|2};
    UINT64 at;
    for (UINT i=0;i<6;++i) {
        assert(stream_byte_offset(&field,90,i,&at) && at==4+(i/2)*8);
    }
    assert(!stream_byte_offset(&field,0,6,&at));
    field.base=-8; field.frequency=D3DSTREAMSOURCE_INDEXEDDATA|4;
    assert(stream_byte_offset(&field,2,3,&at) && at==8);
    assert(!stream_byte_offset(&field,0,0,&at));
    fixed_stage stages[8];
    for (UINT i=0;i<8;++i)
        stages[i]=(fixed_stage){{D3DTOP_ADD,D3DTA_CURRENT,D3DTA_TEXTURE},
            {D3DTOP_SELECTARG1,D3DTA_CURRENT,0},7-i,1};
    for (UINT count=8;count;--count) {
        UINT code[FIXED_SHADER_WORDS],words=fixed_stage_code(stages,code), samples=0;
        assert(words && words<=FIXED_SHADER_WORDS && code[words-1]==0xffff);
        for (UINT j=1;j<words-1;j+=1+(code[j]>>24)) {
            if ((code[j]&0xffff)!=66) continue;
            assert((code[j+2]&2047)==7-samples && (code[j+3]&2047)==samples);
            ++samples;
        }
        assert(samples==count);
        stages[count-1].color.op=D3DTOP_DISABLE;
    }
    check_stage_color(D3DTOP_MODULATE,.1875f);
    check_stage_color(D3DTOP_ADD,1.f);
    check_stage_color(D3DTOP_SELECTARG1,.25f);
    check_stage_color(D3DTOP_SELECTARG2,.75f);
    frame(32,32); frame(48,40);
    puts("RESULT d3d9-imgui-host PASS");
    return 0;
}
