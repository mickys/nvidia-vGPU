#include "osvgpu/draw.h"
#include "osvgpu/mip_layout.h"
#include "osvgpu/spirv_graphics.h"
#include "osvgpu/texture.h"
#include "../src/osvgpu_rgba8_4x_resolve.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
/* Independent host-packet decoder for the new inline CB binding writes. */
static int immediate_binding(uint32_t h)
{
    if((h>>29)!=4)return 0;
    unsigned method=(h&0xfff)*4,value=(h>>16)&0x1fff;
    assert(((h>>13)&7)==0 && (method==0x2410 || method==0x2490));
    assert(value<=0xd1 && !(value&0xe));return 1;
}
static struct osvgpu_wddm_draw fixture(void)
{
    struct osvgpu_wddm_draw d={0};
    d.magic=OSVGPU_WDDM_COMMAND_MAGIC;d.version=OSVGPU_WDDM_COMMAND_VERSION;
    d.size=sizeof(d);d.operation=OSVGPU_WDDM_COMMAND_DRAW;
    d.target=0;d.vs=1;d.ps=2;d.vs_bytes=112;d.ps_bytes=256;d.vs_gprs=d.ps_gprs=24;
    d.blend.write_mask=15;
    d.width=32;d.height=16;d.pitch=128;d.format=28;
    d.topology=4;d.count=3;d.instances=1;d.buffer_count=1;d.attribute_count=2;
    d.viewport_scale[0]=0x41800000;d.viewport_scale[1]=0xc1000000;
    d.viewport_scale[2]=d.depth_max=0x3f800000;
    d.viewport_offset[0]=0x41800000;d.viewport_offset[1]=0x41000000;
    d.buffers[0]=(struct osvgpu_draw_buffer){3,0,32,0};
    d.attributes[0]=(struct osvgpu_draw_attribute){0,0,0,2,0,0};
    d.attributes[1]=(struct osvgpu_draw_attribute){1,0,16,2,0,0};
    return d;
}
static void check(struct osvgpu_wddm_draw d,struct osvgpu_draw_allocation *a,
    int status,uint32_t stage)
{
    uint32_t reason=999;
    int got=osvgpu_draw_validate(&d,a,4,&reason);
    if(got!=status || reason!=stage)fprintf(stderr,"got %d/%u expected %d/%u\n",got,reason,status,stage);
    assert(got==status && reason==stage);
}
static void test_rgba8_4x_draw(void)
{
    struct osvgpu_wddm_draw d = fixture();
    struct osvgpu_draw_allocation a[] = {
        {0x100000,8192,OSVGPU_UMD_RESOURCE_RGBA8_4X,32,16,256,28},
        {0x110000,4096,1,240,1,240,0},
        {0x120000,4096,1,384,1,384,0},
        {0x130000,4096,1,96,1,96,0},
    };
    d.pitch = 256;
    check(d, a, 0, 0);
    a[0].bytes = 4096;
    check(d, a, OSVGPU_DRAW_INVALID, 3);
    a[0].bytes = 8192;
    if (!OSVGPU_INTERNAL_RGBA8_4X) {
        /* BGRA8 4x needs the 4x qualification switch (card #140). */
        a[0].format = d.format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM;
        check(d, a, OSVGPU_DRAW_INVALID, 3);
        a[0].format = d.format = 28;
    }
    d.flags = OSVGPU_DRAW_WIREFRAME;
    check(d, a, OSVGPU_DRAW_UNSUPPORTED, 3);
    d.flags = 0;
    uint32_t push[OSVGPU_C997_DRAW_MAX_DWORDS];
    size_t words;
    assert(!osvgpu_encode_c997_draw(&d, a, 4, push, OSVGPU_C997_DRAW_MAX_DWORDS, &words));
    const uint32_t methods[] = {0x0808, 0x0818, 0x15d0, 0x11e0, 0x0fbc};
    const uint32_t values[] = {64, 1, 2, 0xeaa26e26, 0xffff};
    unsigned seen = 0;
    for (size_t i = 0; i < words;) {
        const uint32_t header = push[i++];
        if (header >> 29 == 4) continue;
        const uint32_t method = (header & 0xfff) * 4;
        const uint32_t count = (header >> 16) & 0x1fff;
        assert(count && count <= words - i);
        for (unsigned k = 0; k < sizeof(methods)/sizeof(methods[0]); ++k) {
            if (method != methods[k] || (seen & (1u << k))) continue;
            assert(push[i] == values[k]);
            if (method == 0x0808) assert(count == 2 && push[i+1] == 32);
            if (method == 0x0818) assert(count == 3 && push[i+1] == 2048 && !push[i+2]);
            seen |= 1u << k;
        }
        i += count;
    }
    assert(seen == 31 && push[words-1] == 0x88888888);
    struct osvgpu_draw_allocation paired[5];
    memcpy(paired, a, sizeof(a));
    paired[4] = (struct osvgpu_draw_allocation){
        0x140000, 8192, OSVGPU_UMD_RESOURCE_D24S8_4X, 32, 16, 256,
        OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT};
    d.depth_control = 5 | (2u << OSVGPU_DRAW_DEPTH_COMPARE_SHIFT) | OSVGPU_DRAW_DEPTH_WRITE;
    assert(!osvgpu_draw_validate(&d, paired, 5, NULL));
    assert(!osvgpu_encode_c997_draw(&d, paired, 5, push, sizeof(push) / sizeof(push[0]), &words));
    struct osvgpu_wddm_indexed_draw indexed = {.draw = d, .index_allocation = 3, .index_format = 57};
    indexed.draw.size = sizeof(indexed);
    indexed.draw.operation = OSVGPU_WDDM_COMMAND_INDEXED_DRAW;
    struct osvgpu_texture_pools pools;
    assert(!osvgpu_indexed_draw_prepare(&indexed, sizeof(indexed), paired, 5, 0x200000,
        &pools, push, sizeof(push) / sizeof(push[0]), &words, NULL) && words);
    struct osvgpu_draw_allocation invalid[] = {
        {0x140000, 8192, OSVGPU_UMD_RESOURCE_DEPTH, 32, 16, 128, OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT},
        {0x140000, 8192, OSVGPU_UMD_RESOURCE_D24S8_4X, 32, 15, 256, OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT},
        {0x140000, 8192, OSVGPU_UMD_RESOURCE_D24S8_4X, 32, 16, 128, OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT},
        {0x140000, 4096, OSVGPU_UMD_RESOURCE_D24S8_4X, 32, 16, 256, OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT},
        {0x140000, 8192, OSVGPU_UMD_RESOURCE_D24S8_4X, 32, 16, 256, OSVGPU_DXGI_FORMAT_D32_FLOAT},
    };
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        paired[4] = invalid[i];
        push[0] = 0xdeadbeef;
        assert(osvgpu_encode_c997_draw(&d, paired, 5, push, sizeof(push) / sizeof(push[0]), &words) ==
            OSVGPU_DRAW_INVALID);
        assert(!words && push[0] == 0xdeadbeef);
    }
}

static void test_backed_draw(void)
{
    const osvgpu_twod_surface linear={0x100010000,384,67,19,1,0,8192};
    const osvgpu_twod_surface tiled={0x100020000,320,67,19,1,1,8192};
    uint32_t draw[OSVGPU_C997_DRAW_MAX_DWORDS];
    uint32_t stream[OSVGPU_C997_BACKED_DRAW_MAX_DWORDS+1];
    size_t words;
    memset(draw,0x5a,sizeof(draw));
    memset(stream,0xcd,sizeof(stream));
    assert(osvgpu_encode_c997_backed_draw(&linear,&tiled,3,7,33,9,
        draw,OSVGPU_C997_DRAW_MAX_DWORDS,stream,OSVGPU_C997_BACKED_DRAW_MAX_DWORDS,&words)==OSVGPU_OK);
    assert(words==49+2+OSVGPU_C997_DRAW_MAX_DWORDS+2+49);
    assert(stream[4]==0 && stream[23]==1);
    assert(stream[49]==0x20016044 && !stream[50]);
    assert(!memcmp(stream+51,draw,sizeof(draw)));
    const size_t second=51+OSVGPU_C997_DRAW_MAX_DWORDS;
    assert(stream[second]==0x20010044 && !stream[second+1]);
    assert(stream[second+2+4]==1 && stream[second+2+23]==0);
    assert(stream[words]==0xcdcdcdcdu);
    const size_t needed=words;
    memset(stream,0xcd,sizeof(stream));
    assert(osvgpu_encode_c997_backed_draw(&linear,&tiled,3,7,33,9,
        draw,OSVGPU_C997_DRAW_MAX_DWORDS,stream,needed-1,&words)==OSVGPU_DRAW_NO_SPACE);
    assert(!words);
    for(size_t i=0;i<needed+1;i++)assert(stream[i]==0xcdcdcdcdu);
    const size_t small_needed=104;
    assert(osvgpu_encode_c997_backed_draw(&linear,&tiled,3,7,33,9,
        draw,2,stream,small_needed,&words)==OSVGPU_OK);
    assert(words==small_needed && stream[words]==0xcdcdcdcdu);
    assert(osvgpu_encode_c997_backed_draw(&linear,&tiled,3,7,65,9,
        draw,OSVGPU_C997_DRAW_MAX_DWORDS,stream,OSVGPU_C997_BACKED_DRAW_MAX_DWORDS,&words)==OSVGPU_DRAW_INVALID);
    assert(!words);
}

static void test_depth_state(void)
{
    struct osvgpu_mip_level depth_layout;
    assert(!osvgpu_d24s8_4x_layout_make(800, 600, &depth_layout));
    assert(depth_layout.row_bytes == 6400 && depth_layout.bytes == 7680000);
    assert(osvgpu_d24s8_4x_backing_matches(800, 600, 6400, 7680000));
    assert(!osvgpu_d24s8_4x_backing_matches(800, 600, 3200, 7680000));
    assert(!osvgpu_d24s8_4x_backing_matches(800, 600, 6400, 7675904));
    assert(!osvgpu_d24s8_4x_layout_make(9, 5, &depth_layout));
    assert(depth_layout.row_bytes == 128 && depth_layout.bytes == 2048);
    assert(osvgpu_d24s8_4x_backing_matches(9, 5, 128, 4096));
    assert(osvgpu_d24s8_4x_layout_make(0, 5, &depth_layout));
    assert(osvgpu_d24s8_4x_layout_make(8192, 8192, &depth_layout));

    struct osvgpu_stencil_state stencil = {{1,2,3,4},{5,6,7,8},0x87,0xb4,0x52,0};
    uint32_t stencil_push[OSVGPU_C997_STENCIL_STATE_DWORDS];
    const uint32_t expected[] = {
        0x800104e0, 0x80010565, 0x800104e1, 0x800204e2,
        0x800304e3, 0x800404e4, 0x80050566, 0x80060567,
        0x80070568, 0x80080569, 0x808704e5, 0x80b404e6,
        0x805204e7, 0x808703d5, 0x805203d6, 0x80b403d7,
    };
    size_t stencil_words;
    assert(!osvgpu_encode_c997_stencil_state(&stencil,stencil_push,
        OSVGPU_C997_STENCIL_STATE_DWORDS,&stencil_words));
    assert(stencil_words==OSVGPU_C997_STENCIL_STATE_DWORDS);
    assert(!memcmp(stencil_push,expected,sizeof(expected)));
    stencil.back.compare=9;
    assert(osvgpu_encode_c997_stencil_state(&stencil,stencil_push,
        OSVGPU_C997_STENCIL_STATE_DWORDS,&stencil_words)==OSVGPU_DRAW_INVALID);
    assert(!stencil_words && !memcmp(stencil_push,expected,sizeof(expected)));
    assert(!osvgpu_encode_c997_stencil_state(NULL,stencil_push,1,&stencil_words));
    assert(stencil_words==1 && stencil_push[0]==0x800004e0);

    uint32_t push[OSVGPU_C997_DEPTH_STATE_DWORDS + 1] = {0};
    size_t words;
    /* A 17x9 surface needs two GOB columns and two GOB rows. */
    assert(osvgpu_encode_c997_depth_state(0x123400000,17,9,128,2048,OSVGPU_DXGI_FORMAT_D32_FLOAT,2,1,
        push,OSVGPU_C997_DEPTH_STATE_DWORDS,&words)==0);
    assert(words==OSVGPU_C997_DEPTH_STATE_DWORDS && push[words]==0);
    assert(push[24]==0x20010673 && push[25]==0);
    assert(push[0]==0x200503f8 && push[1]==1 && push[2]==0x23400000);
    assert(push[3]==0x0a && push[4]==0 && push[5]==512);
    assert(push[6]==0x2003048a && push[7]==32 && push[8]==9 && push[9]==1);
    assert(push[22]==0x200104c3 && push[23]==0x201);
    assert(osvgpu_encode_c997_depth_state(0x123400000,17,9,128,2047,OSVGPU_DXGI_FORMAT_D32_FLOAT,2,1,
        push,OSVGPU_C997_DEPTH_STATE_DWORDS,&words)==OSVGPU_DRAW_INVALID);
    assert(words==0 && push[0]==0x200503f8);
    uint32_t clear[OSVGPU_C997_DEPTH_CLEAR_DWORDS + 1] = {0};
    assert(osvgpu_encode_c997_depth_clear(0x123400000,17,9,128,2048,OSVGPU_DXGI_FORMAT_D32_FLOAT,0x3f000000,0,0,
        clear,OSVGPU_C997_DEPTH_CLEAR_DWORDS-3,&words)==OSVGPU_DRAW_INVALID);
    assert(words==0 && clear[0]==0);
    assert(osvgpu_encode_c997_depth_clear(0x123400000,17,9,128,2048,OSVGPU_DXGI_FORMAT_D32_FLOAT,0x3f000000,0,0,
        clear,OSVGPU_C997_DEPTH_CLEAR_DWORDS-2,&words)==0);
    assert(words==OSVGPU_C997_DEPTH_CLEAR_DWORDS-2 && clear[words]==0);
    assert(clear[30]==0x2002035b && clear[31]==(17u<<16) && clear[32]==(9u<<16));
    assert(clear[35]==0x20010364 && clear[36]==0x3f000000);
    assert(clear[37]==0x200203fd && clear[38]==(17u<<16) && clear[39]==(9u<<16));
    assert(clear[40]==0x20010674 && clear[41]==1);
    assert(osvgpu_encode_c997_depth_clear(0x123400000,17,9,128,2048,OSVGPU_DXGI_FORMAT_D32_FLOAT,0x7fc00000,0,0,
        clear,OSVGPU_C997_DEPTH_CLEAR_DWORDS,&words)==OSVGPU_DRAW_INVALID);
    assert(words==0);

    assert(osvgpu_encode_c997_depth_clear(0x123400000,17,9,64,1024,
        OSVGPU_DXGI_FORMAT_D16_UNORM,0x3f000000,0,0,clear,
        OSVGPU_C997_DEPTH_CLEAR_DWORDS,&words)==0);
    assert(clear[5]==0x13 && clear[7]==256 && clear[9]==32);
    assert(clear[36]==0x3f000000);
    assert(osvgpu_encode_c997_depth_state(0x123400000,17,9,128,2048,
        OSVGPU_DXGI_FORMAT_D16_UNORM,2,1,push,
        OSVGPU_C997_DEPTH_STATE_DWORDS,&words)==OSVGPU_DRAW_INVALID);

    const uint32_t packed = OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT;
    const uint32_t both = OSVGPU_CLEAR_DEPTH_ASPECT | OSVGPU_CLEAR_STENCIL_ASPECT;
    assert(osvgpu_encode_c997_depth_clear(0x123400000,17,9,128,2048,
        packed,0x3f000000,0x87,both,clear,
        OSVGPU_C997_DEPTH_CLEAR_DWORDS,&words)==0);
    assert(words==OSVGPU_C997_DEPTH_CLEAR_DWORDS && clear[5]==0x16 && clear[6]==0);
    assert(clear[35]==0x20010364 && clear[36]==0x3f000000);
    assert(clear[37]==0x20010368 && clear[38]==0x87);
    assert(clear[42]==0x20010674 && clear[43]==both);
    assert(osvgpu_encode_c997_depth_clear(0x123400000,17,9,128,2048,
        packed,0,0xff,OSVGPU_CLEAR_STENCIL_ASPECT,clear,
        OSVGPU_C997_DEPTH_CLEAR_DWORDS,&words)==0);
    assert(clear[35]==0x20010368 && clear[36]==0xff);
    assert(clear[40]==0x20010674 && clear[41]==OSVGPU_CLEAR_STENCIL_ASPECT);
    uint32_t msaa_clear[OSVGPU_C997_DEPTH_CLEAR_4X_DWORDS + 1] = {0xfeedface};
    const size_t depth_only_words = OSVGPU_C997_DEPTH_CLEAR_4X_DWORDS - 2;
    assert(osvgpu_encode_c997_depth_clear_4x(0x123400000, 9, 5, 128, 4096,
        0x3f800000, 0, 0, msaa_clear, depth_only_words - 1, &words) == OSVGPU_DRAW_INVALID);
    assert(!words && msaa_clear[0] == 0xfeedface);
    assert(osvgpu_encode_c997_depth_clear_4x(0x123400000, 9, 5, 128, 2048,
        0x3f800000, 0, 0, msaa_clear, depth_only_words, &words) == OSVGPU_DRAW_INVALID);
    assert(!words && msaa_clear[0] == 0xfeedface);
    assert(!osvgpu_encode_c997_depth_clear_4x(0x123400000, 9, 5, 128, 4096,
        0x3f800000, 0, 0, msaa_clear, depth_only_words, &words));
    assert(words == depth_only_words && !msaa_clear[words]);
    const int32_t inset[4] = {1, 2, 7, 4};
    assert(!osvgpu_encode_c997_depth_clear_4x_rect(0x123400000, 9, 5, 128, 4096,
        0, 0x87, OSVGPU_CLEAR_STENCIL_ASPECT, inset, msaa_clear,
        depth_only_words, &words));
    assert(words == depth_only_words);
    size_t rect_word = 0;
    while (rect_word + 2 < words && msaa_clear[rect_word] != 0x2002035bu)
        ++rect_word;
    assert(rect_word + 2 < words);
    assert(msaa_clear[rect_word + 1] == 0x00070001);
    assert(msaa_clear[rect_word + 2] == 0x00040002);

    const uint32_t float_stencil=OSVGPU_DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
    assert(!osvgpu_encode_c997_depth_clear(0x123400000,17,9,192,3072,
        float_stencil,0x3f000000,0x87,both,clear,
        OSVGPU_C997_DEPTH_CLEAR_DWORDS,&words));
    assert(words==OSVGPU_C997_DEPTH_CLEAR_DWORDS && clear[5]==0x19);
    assert(clear[7]==768 && clear[9]==24 && clear[43]==both);
    assert(osvgpu_encode_c997_depth_clear(0x123400000,17,9,128,3072,
        float_stencil,0x3f000000,0x87,both,clear,
        OSVGPU_C997_DEPTH_CLEAR_DWORDS,&words)==OSVGPU_DRAW_INVALID && !words);
    assert(osvgpu_encode_c997_depth_clear(0x123400000,17,9,128,2048,
        OSVGPU_DXGI_FORMAT_D32_FLOAT,0,1,OSVGPU_CLEAR_STENCIL_ASPECT,clear,
        OSVGPU_C997_DEPTH_CLEAR_DWORDS,&words)==OSVGPU_DRAW_INVALID && !words);
    assert(osvgpu_encode_c997_depth_clear(0x123400000,17,9,128,2048,
        packed,0,256,both,clear,
        OSVGPU_C997_DEPTH_CLEAR_DWORDS,&words)==OSVGPU_DRAW_INVALID && !words);

    uint32_t color[OSVGPU_NV9097_CLEAR_DWORDS];
    const uint32_t rgba[4]={0,0,0x3f800000,0x3f800000};
    assert(osvgpu_encode_c997_tiled_color_clear(0x123400000,128,17,9,2048,28,
        rgba,color,OSVGPU_NV9097_CLEAR_DWORDS,&words)==OSVGPU_OK);
    unsigned found=0;
    for(size_t i=0;i+3<words;i++){
        if(color[i]==0x20020202 && color[i+1]==32 && color[i+2]==9)found|=1;
        if(color[i]==0x20020204 && color[i+1]==0xd5 && color[i+2]==0)found|=2;
        if(color[i]==0x20030206 && color[i+1]==1 && color[i+2]==512 && color[i+3]==0)found|=4;
    }
    assert(found==7);
    assert(osvgpu_encode_c997_tiled_color_clear(0x123400000,128,17,9,2047,28,
        rgba,color,OSVGPU_NV9097_CLEAR_DWORDS,&words)==OSVGPU_ERR_RANGE && !words);
}

/* R8 and A8 render targets have block-linear backing at one byte a texel
 * (card #170). C997 colour target codes: R8 0xf3, A8 0xf7. */
static void test_byte_target(uint32_t format, uint32_t target_format)
{
    const uint32_t rgba[4] = {0x3e800000u, 0x3f000000u, 0x3f400000u, 0x3f800000u};
    uint32_t push[OSVGPU_NV9097_CLEAR_DWORDS];
    size_t words;
    assert(osvgpu_encode_c997_tiled_color_clear(0x100000, 128, 100, 20, 4096, format,
        rgba, push, OSVGPU_NV9097_CLEAR_DWORDS, &words) == OSVGPU_OK);
    unsigned found = 0;
    for (size_t i = 0; i + 4 < words; ++i) {
        if (push[i] == 0x20020202u && push[i+1] == 128 && push[i+2] == 20)
            found |= 1;
        if (push[i] == 0x20020204u && push[i+1] == target_format && push[i+2] == 0)
            found |= 2;
        if (push[i] == 0x20040360u && !memcmp(&push[i+1], rgba, sizeof(rgba)))
            found |= 4;
    }
    assert(found == 7);
    assert(osvgpu_encode_c997_tiled_color_clear(0x100000, 64, 100, 20, 4096, format,
        rgba, push, OSVGPU_NV9097_CLEAR_DWORDS, &words) == OSVGPU_ERR_RANGE && !words);
    assert(osvgpu_encode_c997_linear_color_clear(0x100000, 128, 100, 20, format,
        rgba, push, OSVGPU_NV9097_CLEAR_DWORDS, &words) == OSVGPU_ERR_RANGE && !words);

    struct osvgpu_wddm_draw d = fixture();
    d.format = format;
    d.pitch = 64;
    struct osvgpu_draw_allocation a[] = {
        {0x100000,4096,OSVGPU_UMD_RESOURCE_TILED_MIPS | (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT),
            32,16,64,format},
        {0x200000,4096,OSVGPU_UMD_RESOURCE_BUFFER,240,1,240,0},
        {0x300000,4096,OSVGPU_UMD_RESOURCE_BUFFER,384,1,384,0},
        {0x400000,4096,OSVGPU_UMD_RESOURCE_BUFFER,512,1,512,0},
    };
    assert(!osvgpu_draw_validate(&d,a,4,NULL));
    assert(!osvgpu_encode_c997_target_state(&d,a,4,push,OSVGPU_NV9097_CLEAR_DWORDS,&words));
    /* A tiled surface's width is its pitch in texels; the clip is the draw's. */
    assert(push[6] == 64 && push[7] == 16 && push[9] == target_format);
    d.pitch = a[0].pitch = 128;
    assert(osvgpu_draw_validate(&d,a,4,NULL) == OSVGPU_DRAW_INVALID);
    /* Pitch-linear one-byte textures are still no render target. */
    d.pitch = a[0].pitch = 128;
    a[0].flags = 0;
    assert(osvgpu_draw_validate(&d,a,4,NULL) == OSVGPU_DRAW_INVALID);
}

static void test_float_target(uint32_t format, uint32_t target_format)
{
    const uint32_t rgba[] = {0xc0000000u,0x3f000000u,0x40800000u,0x3e800000u};
    uint32_t push[OSVGPU_NV9097_CLEAR_DWORDS];
    size_t words;
    assert(osvgpu_encode_c997_tiled_color_clear(0x100000,192,19,11,3072,format,
        rgba,push,OSVGPU_NV9097_CLEAR_DWORDS,&words) == OSVGPU_OK);
    assert(push[58] == 24 && push[59] == 11 && push[61] == target_format);
    unsigned found = 0;
    for (size_t i = 0; i + 4 < words; ++i) {
        if (push[i] == 0x20030206u && push[i+1] == 1 && push[i+2] == 768)
            found |= 1;
        if (push[i] == 0x20040360u && !memcmp(&push[i+1],rgba,sizeof(rgba)))
            found |= 2;
    }
    assert(found == 3);
    assert(osvgpu_encode_c997_tiled_color_clear(0x100000,128,19,11,4096,format,
        rgba,push,OSVGPU_NV9097_CLEAR_DWORDS,&words) == OSVGPU_ERR_RANGE && !words);
    assert(osvgpu_encode_c997_tiled_color_clear(0x100000,192,19,11,3071,format,
        rgba,push,OSVGPU_NV9097_CLEAR_DWORDS,&words) == OSVGPU_ERR_RANGE && !words);

    struct osvgpu_wddm_draw d = fixture();
    d.format = format;
    d.pitch = 256;
    struct osvgpu_draw_allocation a[] = {
        {0x100000,4096,OSVGPU_UMD_RESOURCE_TILED_MIPS | (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT),
            32,16,256,format},
        {0x200000,4096,OSVGPU_UMD_RESOURCE_BUFFER,240,1,240,0},
        {0x300000,4096,OSVGPU_UMD_RESOURCE_BUFFER,384,1,384,0},
        {0x400000,4096,OSVGPU_UMD_RESOURCE_BUFFER,512,1,512,0},
    };
    assert(!osvgpu_encode_c997_target_state(&d,a,4,push,OSVGPU_NV9097_CLEAR_DWORDS,&words));
    assert(push[6] == 32 && push[7] == 16 && push[9] == target_format && push[13] == 1024);
    d.pitch = a[0].pitch = 128;
    assert(osvgpu_draw_validate(&d,a,4,NULL) == OSVGPU_DRAW_INVALID);
    d.pitch = a[0].pitch = 256;
    a[0].flags = 0;
    assert(osvgpu_draw_validate(&d,a,4,NULL) == OSVGPU_DRAW_INVALID);
}

static void test_squidroom_packed_vertex(void)
{
    struct osvgpu_wddm_draw d = fixture();
    struct osvgpu_draw_allocation a[] = {
        {0x100000,4096,0,32,16,128,28},
        {0x200000,4096,OSVGPU_UMD_RESOURCE_BUFFER,240,1,240,0},
        {0x300000,4096,OSVGPU_UMD_RESOURCE_BUFFER,384,1,384,0},
        {0x400000,4096,OSVGPU_UMD_RESOURCE_BUFFER,72,1,128,0},
    };
    d.buffers[0].stride = 24;
    d.attribute_count = 4;
    d.attributes[0] = (struct osvgpu_draw_attribute){0,0,0,6,0,0};
    d.attributes[1] = (struct osvgpu_draw_attribute){1,0,12,OSVGPU_DXGI_FORMAT_RGB10A2_UNORM,0,0};
    d.attributes[2] = (struct osvgpu_draw_attribute){2,0,16,34,0,0};
    d.attributes[3] = (struct osvgpu_draw_attribute){3,0,20,OSVGPU_DXGI_FORMAT_RGB10A2_UNORM,0,0};

    uint32_t push[OSVGPU_C997_VERTEX_STATE_DWORDS];
    size_t words;
    check(d, a, 0, 0);
    assert(!osvgpu_encode_c997_vertex_state(&d, a, 4, push, sizeof(push)/sizeof(*push), &words));
    const uint32_t expected[] = {0x38400000,0x16000600,0x39e00800,0x16000a00};
    unsigned seen = 0;
    for (size_t i = 0; i < words;) {
        const uint32_t header = push[i++];
        const uint32_t count = (header >> 16) & 0x1fff;
        const uint32_t method = (header & 0x1fff) * 4;
        assert(count <= words-i);
        if (method == 0x1c00) {
            assert(push[i] == 0x1018 && push[i+2] == 0x400000);
            seen |= 1;
        } else if (method == 0x1160) {
            assert(count == 32 && !memcmp(push+i, expected, sizeof(expected)));
            seen |= 2;
        }
        i += count;
    }
    assert(seen == 3);
    --a[3].width;
    check(d, a, OSVGPU_DRAW_UNSUPPORTED, 6);
    ++a[3].width;
    d.attributes[1].format = 23; /* R10G10B10A2_TYPELESS */
    check(d, a, OSVGPU_DRAW_UNSUPPORTED, 6);
    d.attributes[1].format = OSVGPU_DXGI_FORMAT_RGB10A2_UNORM;
    d.attributes[2].format = 33; /* R16G16_TYPELESS */
    check(d, a, OSVGPU_DRAW_UNSUPPORTED, 6);
    d.attributes[2].format = 34;
    d.attributes[3].reg = 2;
    check(d, a, OSVGPU_DRAW_INVALID, 6);
    puts("SquidRoom packed attributes: UNORM RGB order, half-float UV, stride, offsets and bounds passed");
}

static void test_packed_hdr_vertex_color(void)
{
    const uint32_t format = OSVGPU_DXGI_FORMAT_RGBA16_FLOAT;
    struct osvgpu_wddm_draw d = fixture();
    d.format = format;
    d.pitch = 192;
    d.width = 18;
    d.height = 11;
    d.first = 3;
    d.buffers[0].stride = 24;
    d.attributes[1].format = format;
    struct osvgpu_draw_allocation a[] = {
        {0x100000,4096,OSVGPU_UMD_RESOURCE_TILED_MIPS | (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT),
            18,11,192,format},
        {0x200000,4096,OSVGPU_UMD_RESOURCE_BUFFER,240,1,240,0},
        {0x300000,4096,OSVGPU_UMD_RESOURCE_BUFFER,384,1,384,0},
        {0x400000,4096,OSVGPU_UMD_RESOURCE_BUFFER,144,1,144,0},
        {0x500000,4096,0,18,11,128,OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM},
    };

    check(d, a, 0, 0);
    uint32_t push[OSVGPU_C997_DRAW_MAX_DWORDS];
    size_t words;
    assert(!osvgpu_encode_c997_draw(&d, a, 4, push, OSVGPU_C997_DRAW_MAX_DWORDS, &words));
    unsigned seen = 0;
    for (size_t i = 0; i < words;) {
        const uint32_t header = push[i++];
        if (header >> 29 == 4) continue;
        const uint32_t method = (header & 0x1fff) * 4;
        const uint32_t count = (header >> 16) & 0x1fff;
        assert(count && count <= words - i);
        if (method == 0x1160) {
            assert(count == 32 && push[i] == ((1u << 21) | (7u << 27)));
            assert(push[i + 1] == ((3u << 21) | (7u << 27) | (16u << 7)));
            seen |= 1;
        } else if (method == 0x0810) {
            assert(count == 2 && push[i] == 0xcau);
            seen |= 2;
        }
        i += count;
    }
    assert(seen == 3);
    --a[3].width;
    check(d, a, OSVGPU_DRAW_UNSUPPORTED, 6);
    puts("Packed HDR color: C997 float16x4 fetch, FP16 target and final-byte bound verified");

    struct osvgpu_wddm_textured_draw tone = {0};
    tone.draw = d;
    tone.draw.size = sizeof(tone);
    tone.draw.operation = OSVGPU_WDDM_COMMAND_TEXTURED_DRAW;
    tone.draw.target = 4;
    tone.draw.format = a[4].format;
    tone.draw.pitch = a[4].pitch;
    tone.draw.first = 0;
    tone.draw.attribute_count = 1;
    memset(&tone.draw.attributes[1], 0, sizeof(tone.draw.attributes[1]));
    tone.textures.srv_mask[1][0] = 1;
    tone.textures.views[1][0].count = 1;
    tone.textures.sampler_mask[1] = 1;
    tone.textures.samplers[1][0] = (struct osvgpu_texture_sampler){
        .address_u=3,.address_v=3,.address_w=3,.mip_filter=1,
    };
    struct osvgpu_texture_pools pools;
    uint32_t reason;
    assert(!osvgpu_textured_draw_prepare(&tone, sizeof(tone), a, 5, 0x600000,
        &pools, push, OSVGPU_C997_DRAW_MAX_DWORDS, &words, &reason));
    assert(pools.textures[128][0] == 0x58d7ff83u &&
        pools.textures[128][1] == 0x100000 && pools.textures[128][2] == 3u << 21);
    seen = 0;
    for (size_t i = 0; i < words;) {
        const uint32_t header = push[i++];
        if (header >> 29 == 4) continue;
        const uint32_t count = (header >> 16) & 0x1fff;
        assert(count && count <= words - i);
        if ((header & 0x1fff) * 4 == 0x0810) {
            assert(count == 2 && push[i] == 0xcfu);
            ++seen;
        }
        i += count;
    }
    assert(seen == 1);
    puts("Tone-map packet: tiled FP16 SRV and ordinary BGRA8 target verified");
}

static void test_target_blend_equation(void)
{
    struct osvgpu_draw_blend blend = {
        .enable=1,.write_mask=15,.color_op=1,.color_src=20,.color_dst=21,
        .alpha_op=3,.alpha_src=2,.alpha_dst=1,
    };
    uint32_t push[OSVGPU_C997_BLEND_EQUATION_DWORDS+1] = {0};
    size_t words;
    assert(osvgpu_encode_c997_blend_equation(7,&blend,push,8,&words)==0);
    assert(words==8 && push[0]==0x200707b8 && push[8]==0);
    assert(push[1]==1 && push[2]==1 && push[3]==0xc003 && push[4]==0xc004);
    assert(push[5]==3 && push[6]==2 && push[7]==1);
    assert(osvgpu_encode_c997_blend_equation(8,&blend,push,8,&words)==OSVGPU_DRAW_INVALID);
    assert(!words && push[0]==0x200707b8);
    assert(osvgpu_encode_c997_blend_equation(0,&blend,push,7,&words)==OSVGPU_DRAW_INVALID);
    assert(!words && push[0]==0x200707b8);
}

static void test_window_srgb_blend(void)
{
    struct osvgpu_wddm_draw draw = fixture();
    const uint32_t unorm = draw.format;
    const struct osvgpu_draw_allocation alloc[] = {
        {0x100000,4096,0,32,16,128,unorm},
        {0x200000,4096,OSVGPU_UMD_RESOURCE_BUFFER,512,1,512,0},
        {0x300000,4096,OSVGPU_UMD_RESOURCE_BUFFER,512,1,512,0},
        {0x400000,4096,OSVGPU_UMD_RESOURCE_BUFFER,512,1,512,0},
    };
    draw.blend = (struct osvgpu_draw_blend){
        .enable = 1, .write_mask = 15,
        .color_op = 1, .color_src = 5, .color_dst = 6,
        .alpha_op = 1, .alpha_src = 5, .alpha_dst = 6,
    };
    uint32_t push[OSVGPU_C997_DRAW_MAX_DWORDS];
    for (unsigned mode = 0; mode < 3; ++mode) {
        const unsigned srgb = mode == 1;
        draw.format = srgb ? OSVGPU_DXGI_FORMAT_RGBA8_SRGB : unorm;
        size_t words;
        assert(!osvgpu_encode_c997_draw(&draw, alloc, 4, push, OSVGPU_C997_DRAW_MAX_DWORDS, &words));
        unsigned formats = 0, equations = 0;
        for (size_t pos = 0; pos < words;) {
            const uint32_t head = push[pos++];
            if (immediate_binding(head))
                continue;
            const unsigned method = (head & 0x1fff) * 4, count = (head >> 16) & 0x1fff;
            assert(pos + count <= words);
            if (method == 0x0810) {
                assert(count == 2 && push[pos] == (srgb ? 0xd6 : 0xd5) && push[pos + 1] == 0x1000);
                ++formats;
            }
            if (method == 0x1e00) {
                const uint32_t expected[] = {1, 1, 5, 6, 1, 5, 6};
                assert(count == 7 && !memcmp(push + pos, expected, sizeof(expected)));
                ++equations;
            }
            pos += count;
        }
        assert(formats == 1 && equations == 1);
    }
}

static void test_color_attachments(void)
{
    struct osvgpu_draw_allocation targets[] = {
        {0x100000,8192,0,64,32,256,28},
        {0x200000,8192,0,64,32,256,87},
    };
    const uint32_t masks[] = {15,5};
    uint32_t push[39]={0};
    size_t words;
    assert(!osvgpu_encode_c997_color_attachments(targets,masks,2,push,38,&words));
    assert(words==38 && push[38]==0);
    assert(push[6]==0x20020200 && push[8]==0x100000);
    assert(push[21]==0x20020210 && push[23]==0x200000);
    assert(push[20]==0x1111 && push[35]==0x0101 && push[37]==0x82);
    assert(osvgpu_encode_c997_color_attachments(targets,masks,2,push,37,&words)==OSVGPU_DRAW_INVALID);
    assert(!words);
    targets[1].gpu_va=targets[0].gpu_va+4096;
    assert(osvgpu_encode_c997_color_attachments(targets,masks,2,push,38,&words)==OSVGPU_DRAW_INVALID);
    assert(!words && push[37]==0x82);

    const uint32_t tiled=OSVGPU_UMD_RESOURCE_TILED_MIPS |
        (1u<<OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    targets[0].format=OSVGPU_DXGI_FORMAT_RGB10A2_UNORM;
    targets[1]=(struct osvgpu_draw_allocation){
        0x200000,16384,tiled,64,32,512,OSVGPU_DXGI_FORMAT_RGBA16_FLOAT,
    };
    assert(!osvgpu_encode_c997_color_attachments(targets,masks,2,push,38,&words));
    assert(words==38);
    assert(push[10]==256 && push[13]==0xd1 && push[14]==0x1000);
    assert(push[25]==64 && push[28]==0xca && push[29]==0 && push[32]==4096);
}

static void test_mrt_draw(void)
{
    struct osvgpu_wddm_mrt_draw packet={0};
    packet.draw=fixture();
    packet.draw.size=sizeof(packet);
    packet.draw.operation=OSVGPU_WDDM_COMMAND_MRT_DRAW;
    packet.target_count=2;
    packet.draw.format=OSVGPU_DXGI_FORMAT_RGBA8_SRGB;
    packet.additional_targets[0]=4 | OSVGPU_DRAW_TARGET_SRGB;
    packet.additional_blend[0]=(struct osvgpu_draw_blend){
        .enable=1,.write_mask=5,.color_op=1,.color_src=2,.color_dst=1,
        .alpha_op=1,.alpha_src=2,.alpha_dst=1,
    };
    struct osvgpu_draw_allocation alloc[]={
        {0x100000,4096,0,32,16,128,28},
        {0x200000,4096,OSVGPU_UMD_RESOURCE_BUFFER,512,1,512,0},
        {0x300000,4096,OSVGPU_UMD_RESOURCE_BUFFER,512,1,512,0},
        {0x400000,4096,OSVGPU_UMD_RESOURCE_BUFFER,512,1,512,0},
        {0x500000,4096,0,32,16,128,87},
    };
    uint32_t push[OSVGPU_C997_DRAW_MAX_DWORDS];
    size_t words;
    assert(!osvgpu_encode_c997_mrt_draw(&packet,sizeof(packet),alloc,5,
        push,OSVGPU_C997_DRAW_MAX_DWORDS,&words));
    unsigned routed=0,equations=0,srgb_formats=0;
    for(size_t pos=0;pos<words;){
        uint32_t head=push[pos++];
        if(head>>29==4)continue;
        const unsigned method=(head&0x1fff)*4,count=(head>>16)&0x1fff;
        assert(pos+count<=words);
        if(method==0x121c && push[pos]==0x82)routed++;
        if(method==0x1e20 && count==7)equations++;
        if(method==0x0810 && push[pos]==0xd6)srgb_formats++;
        if(method==0x0850 && push[pos]==0xd0)srgb_formats++;
        if(method==0x0260)assert(routed==1 && equations==1 && srgb_formats==3);
        pos+=count;
    }
    /* A second colour source leaves room for one target only, on any slot. */
    {
        const struct osvgpu_wddm_mrt_draw saved=packet;
        packet.additional_blend[0].color_dst=17;
        assert(osvgpu_encode_c997_mrt_draw(&packet,sizeof(packet),alloc,5,
            push,OSVGPU_C997_DRAW_MAX_DWORDS,&words)==OSVGPU_DRAW_INVALID && !words);
        packet=saved;
        packet.draw.blend=saved.additional_blend[0];
        packet.draw.blend.write_mask=15;
        assert(!osvgpu_encode_c997_mrt_draw(&packet,sizeof(packet),alloc,5,
            push,OSVGPU_C997_DRAW_MAX_DWORDS,&words));
        packet.draw.blend.alpha_src=19;
        assert(osvgpu_encode_c997_mrt_draw(&packet,sizeof(packet),alloc,5,
            push,OSVGPU_C997_DRAW_MAX_DWORDS,&words)==OSVGPU_DRAW_INVALID && !words);
        packet=saved;
    }
    alloc[4].format=OSVGPU_DXGI_FORMAT_RGB10A2_UNORM;
    assert(osvgpu_encode_c997_mrt_draw(&packet,sizeof(packet),alloc,5,
        push,OSVGPU_C997_DRAW_MAX_DWORDS,&words)==OSVGPU_DRAW_INVALID && !words);
    packet.additional_targets[0]=4;
    assert(!osvgpu_encode_c997_mrt_draw(&packet,sizeof(packet),alloc,5,
        push,OSVGPU_C997_DRAW_MAX_DWORDS,&words));
    alloc[4].format=OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM;
    packet.additional_targets[0]=4 | OSVGPU_DRAW_TARGET_SRGB;
    packet.draw.format=OSVGPU_DXGI_FORMAT_BGRA8_SRGB;
    assert(osvgpu_encode_c997_mrt_draw(&packet,sizeof(packet),alloc,5,
        push,OSVGPU_C997_DRAW_MAX_DWORDS,&words)==OSVGPU_DRAW_INVALID && !words);
    packet.draw.format=OSVGPU_DXGI_FORMAT_RGBA8_SRGB;
    packet.additional_targets[0]=0;
    assert(osvgpu_encode_c997_mrt_draw(&packet,sizeof(packet),alloc,5,
        push,OSVGPU_C997_DRAW_MAX_DWORDS,&words)==OSVGPU_DRAW_INVALID && !words);
    packet.additional_targets[0]=4;
    alloc[4].gpu_va=alloc[1].gpu_va;
    assert(osvgpu_encode_c997_mrt_draw(&packet,sizeof(packet),alloc,5,
        push,OSVGPU_C997_DRAW_MAX_DWORDS,&words)==OSVGPU_DRAW_INVALID && !words);
    alloc[4].gpu_va=0x500000;
    struct osvgpu_wddm_indexed_mrt_draw indexed={packet,{3,4,57,-3}};
    indexed.mrt.draw.size=sizeof(indexed);
    indexed.mrt.draw.operation=OSVGPU_WDDM_COMMAND_INDEXED_MRT_DRAW;
    indexed.mrt.additional_targets[0] |= OSVGPU_DRAW_TARGET_SRGB;
    /* The first index is valid in the IB but would overflow a direct vertex fetch. */
    indexed.mrt.draw.first=100;
    indexed.mrt.draw.count=3;
    for(unsigned format=0;format<2;format++){
        indexed.index.format=format?42:57;
        indexed.index.base_vertex=format?4:-3;
        assert(!osvgpu_encode_c997_indexed_mrt_draw(&indexed,sizeof(indexed),alloc,5,
            push,OSVGPU_C997_DRAW_MAX_DWORDS,&words));
        unsigned seen=0;
        for(size_t pos=0;pos<words;){
            const uint32_t head=push[pos++];
            if(head>>29==4)continue;
            const unsigned method=(head&0x1fff)*4,count=(head>>16)&0x1fff;
            assert(pos+count<=words && method!=0x0270);
            if(method==0x121c && push[pos]==0x82)seen|=1;
            if(method==0x1e20 && count==7)seen|=2;
            if(method==0x1434){
                assert(count==2 && push[pos]==(uint32_t)indexed.index.base_vertex);
                seen|=4;
            }
            if(method==0x17c8){assert(count==2 && push[pos+1]==0x400004);seen|=8;}
            if(method==0x17d8){assert(count==1 && push[pos]==format+1);seen|=16;}
            if(method==0x0850 && push[pos]==0xd0)seen|=32; /* BGRA8 sRGB target 1 */
            if(method==0x0268){
                assert(count==2 && push[pos]==100 && push[pos+1]==3 && seen==63);
                seen|=64;
            }
            pos+=count;
        }
        assert(seen==127);
    }
    assert(osvgpu_encode_c997_indexed_mrt_draw(&indexed,sizeof(indexed)-1,alloc,5,
        push,OSVGPU_C997_DRAW_MAX_DWORDS,&words)==OSVGPU_DRAW_INVALID && !words);
    indexed.index.offset=2;
    assert(osvgpu_encode_c997_indexed_mrt_draw(&indexed,sizeof(indexed),alloc,5,
        push,OSVGPU_C997_DRAW_MAX_DWORDS,&words)==OSVGPU_DRAW_INVALID && !words);
    indexed.index.offset=104;
    assert(osvgpu_encode_c997_indexed_mrt_draw(&indexed,sizeof(indexed),alloc,5,
        push,OSVGPU_C997_DRAW_MAX_DWORDS,&words)==OSVGPU_DRAW_INVALID && !words);
    indexed.index.offset=4;
    alloc[4].gpu_va=alloc[3].gpu_va;
    assert(osvgpu_encode_c997_indexed_mrt_draw(&indexed,sizeof(indexed),alloc,5,
        push,OSVGPU_C997_DRAW_MAX_DWORDS,&words)==OSVGPU_DRAW_INVALID && !words);
}

static void test_mrt_word_budget(void)
{
    enum { DEPTH = 11, TEXTURE, ALLOCATIONS };
    struct osvgpu_draw_allocation views[ALLOCATIONS] = {
        {0x100000, 4096, OSVGPU_UMD_RESOURCE_TILED_MIPS | (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT),
            32, 16, 128, OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM},
        {0x110000, 4096, OSVGPU_UMD_RESOURCE_BUFFER, 512, 1, 512, 0},
        {0x120000, 4096, OSVGPU_UMD_RESOURCE_BUFFER, 512, 1, 512, 0},
        {0x130000, 4096, OSVGPU_UMD_RESOURCE_BUFFER, 512, 1, 512, 0},
        [DEPTH] = {0x1b0000, 4096, OSVGPU_UMD_RESOURCE_DEPTH, 32, 16, 128,
            OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT},
        [TEXTURE] = {0x1c0000, 4096, 0, 32, 16, 128, OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM},
    };
    for (unsigned i = 4; i < DEPTH; ++i) {
        views[i] = views[0];
        views[i].gpu_va += i * 0x10000u;
    }
    const struct osvgpu_draw_blend enabled = {1, 15, 2, 1, 1, 2, 1, 1, {0}};
    static struct osvgpu_wddm_textured_mrt_draw packet;
    static struct osvgpu_texture_pools pools;
    uint32_t push[1024];
    unsigned fitted = 0, oversized = 0, exact = 0;
    for (unsigned targets = 2; targets <= 8; ++targets)
    for (unsigned blend = 0; blend < 4; ++blend)
    for (unsigned zs = 0; zs < 3; ++zs)
    for (unsigned buffers = 0; buffers <= 28; ++buffers)
    for (unsigned streams = 1; streams <= 2; ++streams)
    for (unsigned form = 0; form < 4; ++form)
    for (unsigned samplers = 0; samplers <= (form >= 2 ? 2u : 0u); ++samplers) {
        const int indexed = form & 1u;
        const int textured = form >= 2;
        memset(&packet, 0, sizeof(packet));
        struct osvgpu_wddm_mrt_draw *mrt = &packet.draw.mrt;
        struct osvgpu_wddm_draw *draw = &mrt->draw;
        *draw = fixture();
        mrt->target_count = targets;
        for (unsigned i = 0; i < targets; ++i) {
            if (i) mrt->additional_targets[i-1] = i + 3;
            struct osvgpu_draw_blend *state = i ? &mrt->additional_blend[i-1] : &draw->blend;
            *state = (blend == 3 || (blend == 1 && i != 0) || (blend == 2 && i == 0)) ?
                enabled : (struct osvgpu_draw_blend){.write_mask = 15};
        }
        if (zs) draw->depth_control = (DEPTH + 1u) |
            (2u << OSVGPU_DRAW_DEPTH_COMPARE_SHIFT) | OSVGPU_DRAW_DEPTH_WRITE;
        if (zs == 2) {
            draw->depth_control |= OSVGPU_DRAW_STENCIL_ENABLE;
            draw->stencil = (struct osvgpu_stencil_state){
                {1, 1, 3, 8}, {1, 1, 3, 8}, 1, 0xff, 0xff, 0};
        }
        for (unsigned i = 0; i < buffers; ++i) {
            draw->cb_mask[i / 14] |= 1u << (i % 14);
            draw->cbufs[i / 14][i % 14] = (struct osvgpu_draw_cbuf){3, 0, 512};
        }
        if (streams == 2) {
            draw->buffer_count = 2;
            draw->buffers[1] = draw->buffers[0];
            draw->attributes[1].slot = 1;
        }
        if (indexed) packet.draw.index = (struct osvgpu_draw_index){3, 0, 57, 0};
        if (textured) {
            packet.textures.srv_mask[1][0] = 1;
            packet.textures.allocations[1][0] = TEXTURE;
            for (unsigned i = 0; i < samplers; ++i) {
                packet.textures.sampler_mask[1] |= 1u << i;
                packet.textures.samplers[1][i] = (struct osvgpu_texture_sampler){
                    .address_u = 3, .address_v = 3, .address_w = 3, .mip_filter = 1,
                };
            }
        }
        draw->operation = textured ? OSVGPU_WDDM_COMMAND_TEXTURED_MRT_DRAW :
            indexed ? OSVGPU_WDDM_COMMAND_INDEXED_MRT_DRAW : OSVGPU_WDDM_COMMAND_MRT_DRAW;
        draw->size = textured ? sizeof(packet) : indexed ? sizeof(packet.draw) : sizeof(*mrt);
        const size_t predicted = osvgpu_c997_draw_words(draw, mrt, textured, indexed, 0);
        for (unsigned limited = 0; limited < 2; ++limited) {
            const size_t capacity = limited ? OSVGPU_C997_DRAW_MAX_DWORDS :
                sizeof(push) / sizeof(push[0]);
            size_t words;
            const int status = textured ?
                osvgpu_textured_mrt_draw_prepare(&packet, draw->size, views, ALLOCATIONS,
                    0x200000, &pools, push, capacity, &words, NULL) :
                indexed ? osvgpu_encode_c997_indexed_mrt_draw(&packet.draw, draw->size,
                    views, ALLOCATIONS, push, capacity, &words) :
                osvgpu_encode_c997_mrt_draw(mrt, draw->size, views, ALLOCATIONS, push, capacity, &words);
            if (predicted <= capacity) {
                assert(status == OSVGPU_OK && words == predicted);
            } else {
                assert(limited && status == OSVGPU_DRAW_UNSUPPORTED && !words);
            }
        }
        fitted += predicted <= OSVGPU_C997_DRAW_MAX_DWORDS;
        oversized += predicted > OSVGPU_C997_DRAW_MAX_DWORDS;
        exact += predicted == OSVGPU_C997_DRAW_MAX_DWORDS;
    }
    assert(fitted && oversized && exact);
    printf("1x MRT size: %u fitting (%u exact limit), %u oversized\n", fitted, exact, oversized);
}

static void test_textured_mrt_draw(void)
{
    struct osvgpu_wddm_textured_mrt_draw packet={0};
    struct osvgpu_wddm_mrt_draw *mrt=&packet.draw.mrt;
    mrt->draw=fixture();
    mrt->draw.format=OSVGPU_DXGI_FORMAT_RGB10A2_UNORM;
    mrt->draw.size=sizeof(packet);
    mrt->draw.operation=OSVGPU_WDDM_COMMAND_TEXTURED_MRT_DRAW;
    mrt->target_count=2;
    mrt->additional_targets[0]=4 | OSVGPU_DRAW_TARGET_SRGB;
    mrt->additional_blend[0].write_mask=15;
    packet.textures.srv_mask[1][0]=1;
    packet.textures.allocations[1][0]=5;
    packet.textures.sampler_mask[1]=1;
    packet.textures.samplers[1][0]=(struct osvgpu_texture_sampler){
        .address_u=3,.address_v=3,.address_w=3,.mip_filter=1,
    };
    struct osvgpu_draw_allocation alloc[]={
        {0x100000,4096,0,32,16,128,OSVGPU_DXGI_FORMAT_RGB10A2_UNORM},
        {0x200000,4096,OSVGPU_UMD_RESOURCE_BUFFER,512,1,512,0},
        {0x300000,4096,OSVGPU_UMD_RESOURCE_BUFFER,512,1,512,0},
        {0x400000,4096,OSVGPU_UMD_RESOURCE_BUFFER,512,1,512,0},
        {0x500000,4096,0,32,16,128,87},
        {0x600000,4096,0,4,4,32,OSVGPU_DXGI_FORMAT_RGB10A2_UNORM},
    };
    struct osvgpu_texture_pools pools;
    uint32_t push[OSVGPU_C997_DRAW_MAX_DWORDS];
    uint32_t legacy[OSVGPU_C997_DRAW_MAX_DWORDS];
    uint32_t reason;
    size_t words,legacy_words;
    for(unsigned indexed=0;indexed<2;indexed++){
        struct osvgpu_wddm_indexed_mrt_draw plain=packet.draw;
        if(indexed){
            packet.draw.index=(struct osvgpu_draw_index){3,4,57,-3};
            mrt->draw.first=100;
            plain=packet.draw;
            plain.mrt.draw.size=sizeof(plain);
            plain.mrt.draw.operation=OSVGPU_WDDM_COMMAND_INDEXED_MRT_DRAW;
            assert(!osvgpu_encode_c997_indexed_mrt_draw(&plain,sizeof(plain),alloc,6,
                legacy,OSVGPU_C997_DRAW_MAX_DWORDS,&legacy_words));
        }else{
            plain.mrt.draw.size=sizeof(plain.mrt);
            plain.mrt.draw.operation=OSVGPU_WDDM_COMMAND_MRT_DRAW;
            assert(!osvgpu_encode_c997_mrt_draw(&plain.mrt,sizeof(plain.mrt),alloc,6,
                legacy,OSVGPU_C997_DRAW_MAX_DWORDS,&legacy_words));
        }
        assert(!osvgpu_textured_mrt_draw_prepare(&packet,sizeof(packet),alloc,6,0x700000,
            &pools,push,OSVGPU_C997_DRAW_MAX_DWORDS,&words,&reason));
        uint32_t bind[OSVGPU_TEXTURE_POOL_BIND_WORDS];
        const size_t vertex=OSVGPU_C997_VERTEX_STATE_DWORDS;
        assert(!osvgpu_texture_pool_bind(0x700000,bind,OSVGPU_TEXTURE_POOL_BIND_WORDS));
        assert(words==legacy_words+OSVGPU_TEXTURE_POOL_BIND_WORDS);
        assert(!memcmp(push,legacy,vertex*sizeof(*push)));
        assert(!memcmp(push+vertex,bind,sizeof(bind)));
        assert(!memcmp(push+vertex+OSVGPU_TEXTURE_POOL_BIND_WORDS,legacy+vertex,
            (legacy_words-vertex)*sizeof(*push)));
        unsigned formats=0;
        for(size_t pos=0;pos<words;){
            const uint32_t head=push[pos++];
            if(head>>29==4)continue;
            const unsigned method=(head&0x1fff)*4,count=(head>>16)&0x1fff;
            assert(pos+count<=words);
            if(method==0x0810 && push[pos]==0xd1)formats|=1;
            if(method==0x0850 && push[pos]==0xd0)formats|=2;
            pos+=count;
        }
        assert(formats==3);
        assert((pools.textures[128][0]&0x7f)==9 && !(pools.textures[128][4]&(1u<<22)));
        assert(pools.textures[128][1]==0x600000 && !pools.textures[0][1]);
        assert(pools.samplers[16][0]==(0x92 | (1u<<13)) && !pools.samplers[0][0]);
    }

    memset(&pools,0xa5,sizeof(pools));
    memset(push,0xa5,sizeof(push));
    packet.textures.allocations[1][0]=4;
    assert(osvgpu_textured_mrt_draw_prepare(&packet,sizeof(packet),alloc,6,0x700000,
        &pools,push,OSVGPU_C997_DRAW_MAX_DWORDS,&words,&reason)==OSVGPU_DRAW_INVALID);
    assert(!words && reason==11 && pools.textures[128][1]==0xa5a5a5a5u &&
        push[0]==0xa5a5a5a5u);
    packet.textures.allocations[1][0]=5;
    alloc[5].gpu_va=alloc[4].gpu_va+32;
    assert(osvgpu_textured_mrt_draw_validate(&packet,sizeof(packet),alloc,6,&reason)==OSVGPU_DRAW_INVALID);
    alloc[5].gpu_va=0x600000;
    assert(osvgpu_textured_mrt_draw_validate(&packet,sizeof(packet)-1,alloc,6,&reason)==OSVGPU_DRAW_INVALID);
    assert(osvgpu_textured_mrt_draw_prepare(&packet,sizeof(packet),alloc,6,0x700001,
        &pools,push,OSVGPU_C997_DRAW_MAX_DWORDS,&words,&reason)==OSVGPU_DRAW_INVALID);
    assert(!words && reason==11 && pools.textures[128][1]==0xa5a5a5a5u &&
        push[0]==0xa5a5a5a5u);
    packet.draw.index.format=0;
    assert(osvgpu_textured_mrt_draw_validate(&packet,sizeof(packet),alloc,6,&reason)==OSVGPU_DRAW_INVALID);
}

/* The last value a 3D-class (subchannel zero) method gets, and how often. */
static unsigned c997_method(const uint32_t *push, size_t words, uint32_t method, uint32_t *value)
{
    unsigned seen = 0;
    for (size_t pos = 0; pos < words;) {
        const uint32_t header = push[pos++], first = (header & 0x1fffu) * 4u;
        const uint32_t count = (header >> 16) & 0x1fffu;
        const int mine = !((header >> 13) & 7u);
        if ((header >> 29) == 4) {
            if (mine && first == method) { *value = count; ++seen; }
            continue;
        }
        assert(pos + count <= words);
        if (mine && (header >> 29) == 1 && method >= first && method < first + count * 4u &&
            !((method - first) % 4u)) {
            *value = push[pos + (method - first) / 4u];
            ++seen;
        }
        pos += count;
    }
    return seen;
}

/* OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_BIAS_DRAW. "plain" is a valid unbiased
 * packet, and "combined" one with a fragment uniform. */
static void test_spirv_depth_bias_draw(const struct osvgpu_wddm_spirv_depth_draw *plain,
    const struct osvgpu_wddm_spirv_depth_uniform_draw *combined,
    const struct osvgpu_draw_allocation *refs,
    const struct osvgpu_draw_allocation *combined_refs)
{
    uint32_t unbiased[OSVGPU_C997_BACKED_DRAW_MAX_DWORDS], push[OSVGPU_C997_BACKED_DRAW_MAX_DWORDS];
    const size_t capacity = sizeof(push) / sizeof(push[0]);
    size_t unbiased_words, words;
    uint32_t value;
    assert(osvgpu_encode_c997_spirv_submission(plain, sizeof(*plain), refs, 6, 0x31,
        unbiased, capacity, &unbiased_words) == OSVGPU_OK);
    /* Polygon offset off for point, line and fill, and no factor written. */
    for (uint32_t method = 0x0dc0; method <= 0x0dc8; method += 4)
        assert(c997_method(unbiased, unbiased_words, method, &value) == 1 && !value);
    assert(!c997_method(unbiased, unbiased_words, 0x156c, &value) &&
        !c997_method(unbiased, unbiased_words, 0x15bc, &value) &&
        !c997_method(unbiased, unbiased_words, 0x187c, &value) &&
        !c997_method(unbiased, unbiased_words, 0x1110, &value));

    struct osvgpu_wddm_spirv_depth_bias_draw packet = {.draw = {.depth = *plain}};
    packet.draw.depth.draw.size = sizeof(packet);
    packet.draw.depth.draw.operation = OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_BIAS_DRAW;
    /* Constant, slope and clamp. The ICD sends no clamp (depthBiasClamp is
     * FALSE); the backend takes one. The last two are the constant's bounds. */
    static const struct osvgpu_spirv_depth_bias good[] = {
        {0x40000000u, 0x3fc00000u, 0}, {0xc0900000u, 0, 0}, {0, 0xbe800000u, 0},
        {0x40000000u, 0x80000000u, 0xbd800000u}, {0x4f000000u, 0, 0}, {0xcf000000u, 0, 0},
    };
    for (size_t i = 0; i < sizeof(good) / sizeof(good[0]); ++i) {
        packet.bias = good[i];
        assert(osvgpu_encode_c997_spirv_submission(&packet, sizeof(packet), refs, 6, 0x31,
            push, capacity, &words) == OSVGPU_OK);
        assert(words == unbiased_words + 7);
        assert(c997_method(push, words, 0x0dc0, &value) == 1 && !value);
        assert(c997_method(push, words, 0x0dc4, &value) == 1 && value == 1);
        assert(c997_method(push, words, 0x0dc8, &value) == 1 && value == 1);
        assert(c997_method(push, words, 0x1110, &value) == 1 && value == 1);
        assert(c997_method(push, words, 0x15bc, &value) == 1 && value == good[i].constant);
        assert(c997_method(push, words, 0x156c, &value) == 1 && value == good[i].slope);
        assert(c997_method(push, words, 0x187c, &value) == 1 && value == good[i].clamp);
        assert(osvgpu_encode_c997_spirv_submission(&packet, sizeof(packet), refs, 6, 0x31,
            push, words - 1, &words) == OSVGPU_DRAW_NO_SPACE && !words);
    }
    /* The next unbiased packet turns the offset off again, by the same words. */
    assert(osvgpu_encode_c997_spirv_submission(plain, sizeof(*plain), refs, 6, 0x31,
        push, capacity, &words) == OSVGPU_OK && words == unbiased_words &&
        !memcmp(push, unbiased, words * sizeof(*push)));

    /* No offset, NaN, infinity or a constant beyond 2^31. */
    static const struct osvgpu_spirv_depth_bias bad[] = {
        {0, 0, 0}, {0x80000000u, 0x80000000u, 0}, {0, 0, 0x3f800000u},
        {0x7fc00000u, 0, 0}, {0xff800000u, 0x3f800000u, 0}, {0x4f000001u, 0, 0},
        {0, 0x7f800000u, 0}, {0x3f800000u, 0x7fc00000u, 0}, {0x3f800000u, 0, 0x7f800000u},
        {0x3f800000u, 0, 0xffc00000u},
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
        packet.bias = bad[i];
        assert(osvgpu_encode_c997_spirv_submission(&packet, sizeof(packet), refs, 6, 0x31,
            push, capacity, &words) == OSVGPU_DRAW_INVALID && !words);
    }
    packet.bias = good[0];
    assert(osvgpu_encode_c997_spirv_submission(&packet, sizeof(packet) - 4, refs, 6, 0x31,
        push, capacity, &words) == OSVGPU_DRAW_INVALID && !words);
    assert(osvgpu_encode_c997_spirv_submission(&packet, sizeof(packet), refs, 6, 0x21,
        push, capacity, &words) == OSVGPU_DRAW_INVALID && !words);
    assert(osvgpu_encode_c997_spirv_submission(&packet, sizeof(packet), refs, 5, 0x19,
        push, capacity, &words) == OSVGPU_DRAW_INVALID && !words);
    /* An unused binding is all zero. */
    packet.draw.uniform[0].offset = 256;
    assert(osvgpu_encode_c997_spirv_submission(&packet, sizeof(packet), refs, 6, 0x31,
        push, capacity, &words) == OSVGPU_DRAW_INVALID && !words);
    /* The unbiased operations keep their own sizes. */
    assert(osvgpu_spirv_packet_size(OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_DRAW) == sizeof(*plain));
    assert(osvgpu_spirv_packet_size(OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_UNIFORM_DRAW) ==
        sizeof(*combined));
    assert(osvgpu_spirv_packet_size(OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_BIAS_DRAW) ==
        sizeof(packet));

    packet.draw = *combined;
    packet.draw.depth.draw.size = sizeof(packet);
    packet.draw.depth.draw.operation = OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_BIAS_DRAW;
    packet.bias = good[0];
    assert(osvgpu_encode_c997_spirv_submission(&packet, sizeof(packet), combined_refs, 7,
        0x51, push, capacity, &words) == OSVGPU_OK);
    int fragment_cbuf = 0;
    for (size_t i = 0; i < words; ++i)
        if (push[i] == (0x80000000u | (0x21u << 16) | (0x2490u >> 2)))
            fragment_cbuf = 1;
    assert(fragment_cbuf);
    assert(c997_method(push, words, 0x15bc, &value) == 1 && value == good[0].constant);
    assert(c997_method(push, words, 0x0dc8, &value) == 1 && value == 1);
    puts("SPIR-V depth bias draw: offset methods, unbiased reset, uniforms and rejection checks passed");
}

static void test_spirv_depth_stencil_draw(const struct osvgpu_wddm_spirv_depth_draw *plain,
    const struct osvgpu_draw_allocation refs[6])
{
    struct osvgpu_draw_allocation allocations[6];
    memcpy(allocations, refs, sizeof(allocations));
    struct osvgpu_mip_level layout;
    const uint32_t format = OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT;
    assert(!osvgpu_depth_layout_make(format, refs[4].width, refs[4].height, &layout));
    allocations[4].format = format;
    allocations[4].pitch = layout.row_bytes;
    allocations[4].bytes = (layout.bytes + 4095u) & ~4095u;
    struct osvgpu_wddm_spirv_depth_stencil_draw packet = {
        .depth = *plain, .stencil_enable = 1, .front_ccw = 1,
        .front = {1, 2, 3, 4, 0xef, 0x13, 0x54},
        .back = {5, 6, 7, 8, 0x37, 0x9e, 0x20},
    };
    packet.depth.draw.size = sizeof(packet);
    packet.depth.draw.operation = OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_STENCIL_DRAW;
    uint32_t push[OSVGPU_C997_BACKED_DRAW_MAX_DWORDS];
    size_t words;
    const int status = osvgpu_encode_c997_spirv_submission(&packet, sizeof(packet),
        allocations, 6, 0x31, push, sizeof(push) / sizeof(push[0]), &words);
    if (!OSVGPU_INTERNAL_D24S8 || !OSVGPU_SPIRV_RENDER_PASS_ENABLED) {
        assert(status == OSVGPU_DRAW_INVALID && !words);
        return;
    }
    assert(status == OSVGPU_OK && words);
    const uint32_t expected[] = {
        0x80540000u | (0x1394u >> 2), 0x80ef0000u | (0x1398u >> 2),
        0x80130000u | (0x139cu >> 2), 0x80200000u | (0x0f54u >> 2),
        0x809e0000u | (0x0f58u >> 2), 0x80370000u | (0x0f5cu >> 2),
    };
    for (size_t i = 0; i < sizeof(expected) / sizeof(expected[0]); ++i) {
        int found = 0;
        for (size_t j = 0; j < words; ++j) found |= push[j] == expected[i];
        assert(found);
    }
    uint32_t *fields[] = {&packet.stencil_enable, &packet.front_ccw,
        &packet.front.fail, &packet.front.depth_fail, &packet.front.pass, &packet.front.compare,
        &packet.front.compare_mask, &packet.front.write_mask, &packet.front.reference,
        &packet.back.fail, &packet.back.depth_fail, &packet.back.pass, &packet.back.compare,
        &packet.back.compare_mask, &packet.back.write_mask, &packet.back.reference};
    for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); ++i) {
        const uint32_t value = *fields[i];
        *fields[i] = 256;
        assert(osvgpu_encode_c997_spirv_submission(&packet, sizeof(packet), allocations, 6,
            0x31, push, sizeof(push) / sizeof(push[0]), &words) == OSVGPU_DRAW_INVALID);
        assert(!words);
        *fields[i] = value;
    }
    puts("D24S8 draw: front/back masks and references, winding, and invalid fields checked");
}

static void test_spirv_depth_draw(void)
{
    struct osvgpu_wddm_spirv_depth_draw packet = {
        .draw = {
            .magic = OSVGPU_WDDM_COMMAND_MAGIC, .version = OSVGPU_WDDM_COMMAND_VERSION,
            .size = sizeof(packet), .operation = OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_DRAW,
            .vertex_bytes = 64, .fragment_bytes = 288, .vertex_gprs = 8, .fragment_gprs = 8,
            .vertex_inputs = 1, .vertex_outputs = 1, .fragment_inputs = 1,
            .state = {
                .scale = {0x41800000, 0x41400000, 0x3f800000},
                .offset = {0x41800000, 0x41400000},
                .scissor = {3, 4, 25, 18}, .vertex_count = 3, .stride = 16,
            },
        },
        .instances = 1, .compare = 2, .depth_write = 1,
    };
    const uint32_t tiled = OSVGPU_UMD_RESOURCE_TILED_MIPS |
        (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    struct osvgpu_draw_allocation refs[] = {
        {0x100000, 4096, tiled, 32, 24, 128, OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM},
        {0x110000, 4096, OSVGPU_UMD_RESOURCE_BUFFER, 192, 1, 192, 0},
        {0x120000, 4096, OSVGPU_UMD_RESOURCE_BUFFER, 416, 1, 416, 0},
        {0x130000, 4096, OSVGPU_UMD_RESOURCE_BUFFER, 48, 1, 48, 0},
        {0x140000, 4096, OSVGPU_UMD_RESOURCE_DEPTH, 32, 24, 64, OSVGPU_DXGI_FORMAT_D16_UNORM},
        {0x150000, 4096, 0, 32, 24, 128, OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM},
    };
    uint32_t push[OSVGPU_C997_BACKED_DRAW_MAX_DWORDS];
    const size_t capacity = sizeof(push) / sizeof(push[0]);
    size_t words;
    test_spirv_depth_stencil_draw(&packet, refs);
    struct osvgpu_draw_allocation msaa_refs[5];
    memcpy(msaa_refs, refs, sizeof(msaa_refs));
    msaa_refs[0].flags = OSVGPU_UMD_RESOURCE_RGBA8_4X;
    msaa_refs[0].pitch = 256;
    msaa_refs[0].bytes = 12288;
    msaa_refs[4].flags = OSVGPU_UMD_RESOURCE_DEPTH_4X;
    msaa_refs[4].pitch = 128;
    msaa_refs[4].bytes = 8192;
    const int msaa_status = osvgpu_encode_c997_spirv_submission(&packet, sizeof(packet),
        msaa_refs, 5, 0x11, push, capacity, &words);
    if (OSVGPU_INTERNAL_D16_MSAA4 && OSVGPU_SPIRV_RENDER_PASS_ENABLED) {
        assert(msaa_status == OSVGPU_OK && words);
        int sample_positions = 0, depth_extent = 0;
        for (size_t j = 0; j + 2 < words; ++j) {
            if (push[j] == 0x20040478u && push[j + 1] == 0xeaa26e26u)
                sample_positions = 1;
            if (push[j] == 0x2003048au && push[j + 1] == 64 && push[j + 2] == 48)
                depth_extent = 1;
        }
        assert(sample_positions && depth_extent);
        msaa_refs[4].bytes -= 4096;
        assert(osvgpu_encode_c997_spirv_submission(&packet, sizeof(packet),
            msaa_refs, 5, 0x11, push, capacity, &words) == OSVGPU_DRAW_INVALID);
        msaa_refs[4].bytes += 4096;
        assert(osvgpu_encode_c997_spirv_submission(&packet, sizeof(packet),
            msaa_refs, 5, 1, push, capacity, &words) == OSVGPU_DRAW_INVALID);
        puts("D16 4x draw: sample space, sample positions and backing/write checks passed");
    } else {
        assert(msaa_status == OSVGPU_DRAW_INVALID && !words);
    }
    struct osvgpu_wddm_draw legacy = {
        .magic = OSVGPU_WDDM_COMMAND_MAGIC, .version = OSVGPU_WDDM_COMMAND_VERSION,
        .size = sizeof(legacy), .operation = OSVGPU_WDDM_COMMAND_DRAW,
        .target = 0, .vs = 1, .ps = 2, .vs_bytes = 64, .ps_bytes = 288, .vs_gprs = 8, .ps_gprs = 8,
        .width = 32, .height = 24, .pitch = 128, .format = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM,
        .topology = 4, .count = 3, .instances = 1, .flags = OSVGPU_DRAW_SCISSOR,
        .depth_max = 0x3f800000, .depth_control = 5 | (2u << OSVGPU_DRAW_DEPTH_COMPARE_SHIFT),
        .blend = {.write_mask = 15}, .viewport_scale = {0x41800000, 0xc1400000, 0x3f800000},
        .buffer_count = 1, .attribute_count = 1, .buffers = {{3, 0, 16, 0}},
        .attributes = {{0, 0, 0, 2, 0, 0}},
        .viewport_offset = {0x41800000, 0x41400000}, .scissor = {3, 4, 25, 18},
    };
    assert(osvgpu_draw_validate(&legacy, refs, 5, NULL) == OSVGPU_OK);
    refs[4].height = 25;
    assert(osvgpu_draw_validate(&legacy, refs, 5, NULL) == OSVGPU_DRAW_INVALID);
    struct osvgpu_wddm_spirv_depth_uniform_draw combined = {
        .depth = packet, .uniform = {{0}, {5, 2, 256, 16}},
    };
    combined.depth.draw.size = sizeof(combined);
    combined.depth.draw.operation = OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_UNIFORM_DRAW;
    const struct osvgpu_draw_allocation combined_refs[] = {refs[0], refs[1], refs[2], refs[3],
        refs[4], {0x160000, 4096, OSVGPU_UMD_RESOURCE_BUFFER, 272, 1, 272, 0}, refs[5]};
    if (!OSVGPU_SPIRV_RENDER_PASS_ENABLED) {
        assert(osvgpu_encode_c997_spirv_submission(&combined, sizeof(combined),
            combined_refs, 7, 0x51, push, capacity, &words) == OSVGPU_DRAW_INVALID && !words);
        assert(osvgpu_encode_c997_spirv_submission(&packet.draw, sizeof(packet),
            refs, 6, 0x31, push, capacity, &words) == OSVGPU_DRAW_INVALID && !words);
        return;
    }

    assert(osvgpu_encode_c997_spirv_submission(&combined, sizeof(combined),
        combined_refs, 7, 0x51, push, capacity, &words) == OSVGPU_OK);
    int fragment_cbuf = 0;
    for (size_t i = 0; i < words; ++i)
        if (push[i] == (0x80000000u | (0x21u << 16) | (0x2490u >> 2)))
            fragment_cbuf = 1;
    assert(fragment_cbuf);
    test_spirv_depth_bias_draw(&packet, &combined, refs, combined_refs);
    assert(osvgpu_encode_c997_spirv_submission(&combined, sizeof(combined),
        combined_refs, 7, 0x71, push, capacity, &words) == OSVGPU_DRAW_INVALID && !words);
    combined.uniform[1].range = 17;
    assert(osvgpu_encode_c997_spirv_submission(&combined, sizeof(combined),
        combined_refs, 7, 0x51, push, capacity, &words) == OSVGPU_DRAW_INVALID && !words);
    refs[4].height = 24;

    packet.instances = 2;
    assert(osvgpu_encode_c997_spirv_submission(&packet.draw, sizeof(packet),
        refs, 6, 0x31, push, capacity, &words) == OSVGPU_DRAW_INVALID && !words);
    packet.instances = 1;
    packet.draw.state.vertex_count = 2;
    assert(osvgpu_encode_c997_spirv_submission(&packet.draw, sizeof(packet),
        refs, 6, 0x31, push, capacity, &words) == OSVGPU_DRAW_INVALID && !words);
    packet.draw.state.vertex_count = 4;
    refs[3].width = refs[3].pitch = 64;
    assert(osvgpu_encode_c997_spirv_submission(&packet.draw, sizeof(packet),
        refs, 6, 0x31, push, capacity, &words) == OSVGPU_DRAW_INVALID && !words);
    refs[3].width = refs[3].pitch = 48;
    packet.draw.state.vertex_count = 3;
    packet.draw.vertex_inputs = 0;
    packet.draw.state.stride = 0;
    struct osvgpu_draw_allocation no_vertex_refs[] = {
        refs[0], refs[1], refs[2], refs[4], refs[5],
    };
    assert(osvgpu_encode_c997_spirv_submission(&packet.draw, sizeof(packet),
        no_vertex_refs, 5, 0x19, push, capacity, &words) == OSVGPU_DRAW_INVALID && !words);
    packet.draw.vertex_inputs = 1;
    packet.draw.state.stride = 16;

    for (uint32_t compare = 1; compare <= 8; ++compare) {
        packet.compare = compare;
        packet.depth_write = compare & 1;
        assert(osvgpu_encode_c997_spirv_submission(&packet.draw, sizeof(packet),
            refs, 6, packet.depth_write ? 0x31 : 0x21, push, capacity, &words) == OSVGPU_OK);
        size_t copy_in_wait = 0, copy_out_wait = 0, compare_method = 0, write_method = 0;
        for (size_t i = 0; i + 1 < words; ++i) {
            if (push[i] == 0x20016044u && !push[i + 1]) copy_in_wait = i;
            if (push[i] == 0x20010044u && !push[i + 1]) copy_out_wait = i;
            if (push[i] == (0x20010000u | (0x130cu >> 2)) &&
                push[i + 1] == 0x200u + compare - 1u) compare_method = i;
            if (push[i] == (0x20010000u | (0x12e8u >> 2)) &&
                push[i + 1] == packet.depth_write) write_method = i;
        }
        assert(copy_in_wait && copy_in_wait < write_method && write_method < compare_method);
        assert(compare_method < copy_out_wait && copy_out_wait + 2 < words);
        const size_t limit = words - 1;
        assert(osvgpu_encode_c997_spirv_submission(&packet.draw, sizeof(packet),
            refs, 6, packet.depth_write ? 0x31 : 0x21, push, limit, &words) == OSVGPU_DRAW_NO_SPACE && !words);
    }
    assert(osvgpu_encode_c997_spirv_submission(&packet.draw, sizeof(packet), refs,
        6, 0x31, push, capacity, &words) == OSVGPU_DRAW_INVALID && !words);
    refs[5].gpu_va = refs[4].gpu_va;
    assert(osvgpu_encode_c997_spirv_submission(&packet.draw, sizeof(packet), refs,
        6, 0x21, push, capacity, &words) == OSVGPU_DRAW_INVALID && !words);
    refs[5].gpu_va = 0x150000;
    refs[4].format = OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT;
    assert(osvgpu_encode_c997_spirv_submission(&packet.draw, sizeof(packet), refs,
        6, 0x21, push, capacity, &words) == OSVGPU_DRAW_INVALID && !words);
    const struct osvgpu_wddm_spirv_depth_clear clear = {
        OSVGPU_WDDM_COMMAND_MAGIC, OSVGPU_WDDM_COMMAND_VERSION, sizeof(clear),
        OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_CLEAR, 0x3f800000u
    };
    const struct osvgpu_draw_allocation d16 = {
        0x140000, 4096, OSVGPU_UMD_RESOURCE_DEPTH, 32, 24, 64, OSVGPU_DXGI_FORMAT_D16_UNORM
    };
    assert(osvgpu_encode_c997_spirv_submission(&clear, sizeof(clear), &d16,
        1, 1, push, capacity, &words) == OSVGPU_OK);
    assert(words == OSVGPU_C997_DEPTH_CLEAR_DWORDS - 2 && push[5] == 0x13 &&
        push[36] == clear.value);
    assert(osvgpu_encode_c997_spirv_submission(&clear, sizeof(clear), &d16,
        1, 0, push, capacity, &words) == OSVGPU_DRAW_INVALID && !words);
    assert(osvgpu_encode_c997_spirv_submission(&clear, sizeof(clear), &refs[4],
        1, 1, push, capacity, &words) == OSVGPU_DRAW_INVALID && !words);
    struct osvgpu_wddm_spirv_depth_clear_rect rect = {
        {OSVGPU_WDDM_COMMAND_MAGIC, OSVGPU_WDDM_COMMAND_VERSION, sizeof(rect),
            OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_CLEAR_RECT, 0x3f800000u},
        {2, 3, 7, 11},
    };
    assert(osvgpu_encode_c997_spirv_submission(&rect, sizeof(rect), &d16,
        1, 1, push, capacity, &words) == OSVGPU_OK);
    size_t clear_rect = 0;
    for (size_t i = 0; i + 2 < words; ++i)
        if (push[i] == (0x20020000u | (0x0d6cu >> 2))) clear_rect = i;
    assert(clear_rect && push[clear_rect + 1] == 0x00070002u &&
        push[clear_rect + 2] == 0x000b0003u);
    rect.bounds[2] = 33;
    assert(osvgpu_encode_c997_spirv_submission(&rect, sizeof(rect), &d16,
        1, 1, push, capacity, &words) == OSVGPU_DRAW_INVALID && !words);
    puts("SPIR-V depth draw: D16 clear, compare/write, ordered color copies, and rejection checks passed");
}

/* A color-only 4x attachment-work draw: the sample space of the target, the
 * standard sample positions and a full sample mask, with no depth target. */
static void test_spirv_msaa4_color_draw(void)
{
    struct osvgpu_wddm_spirv_indexed_pass packet = {
        .pass = {.draw = {
            .magic = OSVGPU_WDDM_COMMAND_MAGIC, .version = OSVGPU_WDDM_COMMAND_VERSION,
            .size = sizeof(packet), .operation = OSVGPU_WDDM_COMMAND_SPIRV_ATTACHMENT_WORK,
            .vertex_bytes = 64, .fragment_bytes = 288, .vertex_gprs = 8, .fragment_gprs = 8,
            .vertex_inputs = 1, .vertex_outputs = 1, .fragment_inputs = 1,
            .state = {
                .scale = {0x41800000, 0x41400000, 0x3f800000},
                .offset = {0x41800000, 0x41400000},
                .scissor = {3, 4, 25, 18}, .vertex_count = 3, .stride = 16,
            },
        }, .instances = 1},
    };
    struct osvgpu_draw_allocation refs[] = {
        {0x100000, 12288, OSVGPU_UMD_RESOURCE_RGBA8_4X, 32, 24, 256,
            OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM},
        {0x110000, 4096, OSVGPU_UMD_RESOURCE_BUFFER, 192, 1, 192, 0},
        {0x120000, 4096, OSVGPU_UMD_RESOURCE_BUFFER, 416, 1, 416, 0},
        {0x130000, 4096, OSVGPU_UMD_RESOURCE_BUFFER, 48, 1, 48, 0},
    };
    uint32_t push[OSVGPU_C997_BACKED_DRAW_MAX_DWORDS];
    const size_t capacity = sizeof(push) / sizeof(push[0]);
    size_t words;
    uint32_t value;
    const int status = osvgpu_encode_c997_spirv_submission(&packet, sizeof(packet),
        refs, 4, 1, push, capacity, &words);
    if (!OSVGPU_SPIRV_RENDER_PASS_ENABLED) {
        assert(status == OSVGPU_DRAW_INVALID && !words);
        return;
    }
    if (!OSVGPU_INTERNAL_RGBA8_MSAA4) {
        assert(status == OSVGPU_DRAW_UNSUPPORTED && !words);
        puts("color 4x draw: disabled switch rejection passed");
        return;
    }
    assert(status == OSVGPU_OK && words);
    assert(c997_method(push, words, 0x15d0, &value) && value == 2);
    assert(c997_method(push, words, 0x0808, &value) && value == 64);
    /* The standard positions before the draw, the pixel centres after it. */
    unsigned positions = 0, centres = 0, masks = 0;
    for (size_t j = 0; j + 4 < words; ++j) {
        if (push[j] == 0x20040478u)
            if (push[j + 1] == 0xeaa26e26u && push[j + 4] == 0xeaa26e26u) ++positions;
        if (push[j] == 0x20040478u && push[j + 1] == 0x88888888u) {
            assert(positions);
            ++centres;
        }
        if (push[j] == 0x200403efu && push[j + 1] == 0xffffu && push[j + 4] == 0xffffu) ++masks;
    }
    assert(positions == 1 && centres == 1 && masks >= 1);
    /* Three bytes short of the sample storage, or a fifth reference. */
    refs[0].bytes = 8192;
    assert(osvgpu_encode_c997_spirv_submission(&packet, sizeof(packet),
        refs, 4, 1, push, capacity, &words) == OSVGPU_DRAW_INVALID && !words);
    refs[0].bytes = 12288;
    assert(osvgpu_encode_c997_spirv_submission(&packet, sizeof(packet),
        refs, 4, 3, push, capacity, &words) == OSVGPU_DRAW_INVALID && !words);
    puts("color 4x draw: sample space, sample positions, sample mask and backing checks passed");
}

static void test_spirv_msaa_clear(void)
{
    const uint32_t rgba[4] = {0, 0, 0x3f800000u, 0x3f800000u};
    struct osvgpu_wddm_spirv_indexed_pass packet;
    assert(!osvgpu_init_wddm_rgba8_4x_clear(&packet, 9, 5, rgba));
    struct osvgpu_mip_layout layout;
    assert(!osvgpu_rgba8_4x_layout_make(9, 5, &layout));
    struct osvgpu_draw_allocation target = {
        0x100000, (layout.bytes + 4095u) & ~4095u, OSVGPU_UMD_RESOURCE_RGBA8_4X,
        9, 5, layout.levels[0].row_bytes, OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM,
    };
    uint32_t push[OSVGPU_NV9097_CLEAR_DWORDS], expected[OSVGPU_NV9097_CLEAR_DWORDS];
    const size_t capacity = sizeof(push) / sizeof(push[0]);
    size_t words, expected_words;
    if (!OSVGPU_SPIRV_RENDER_PASS_ENABLED) {
        assert(osvgpu_encode_c997_spirv_submission(&packet, sizeof(packet), &target,
            1, 1, push, capacity, &words) == OSVGPU_DRAW_INVALID && !words);
        return;
    }
    assert(osvgpu_encode_c997_rgba8_4x_clear(target.gpu_va, target.pitch,
        target.width, target.height, (uint32_t)target.bytes, packet.pass.rgba,
        expected, capacity, &expected_words) == OSVGPU_OK);
    assert(osvgpu_encode_c997_spirv_submission(&packet, sizeof(packet), &target,
        1, 1, push, capacity, &words) == OSVGPU_OK);
    assert(words == expected_words && !memcmp(push, expected, words * sizeof(*push)));
    assert(osvgpu_encode_c997_spirv_submission(&packet, sizeof(packet), &target,
        1, 1, push, words - 1, &words) != OSVGPU_OK && !words);
    assert(osvgpu_encode_c997_spirv_submission(&packet, sizeof(packet), &target,
        1, 0, push, capacity, &words) == OSVGPU_DRAW_INVALID && !words);
    /* With the 4x colour switch a smaller scissor is a rect clear; without it,
     * refused. One outside the target is refused either way. */
    packet.pass.draw.state.scissor[2]--;
    if (OSVGPU_INTERNAL_RGBA8_MSAA4)
        assert(osvgpu_encode_c997_spirv_submission(&packet, sizeof(packet), &target,
            1, 1, push, capacity, &words) == OSVGPU_OK && words);
    else
        assert(osvgpu_encode_c997_spirv_submission(&packet, sizeof(packet), &target,
            1, 1, push, capacity, &words) == OSVGPU_DRAW_INVALID && !words);
    packet.pass.draw.state.scissor[2] += 2;
    assert(osvgpu_encode_c997_spirv_submission(&packet, sizeof(packet), &target,
        1, 1, push, capacity, &words) != OSVGPU_OK && !words);
    packet.pass.draw.state.scissor[2]--;
    target.bytes += 4096;
    assert(osvgpu_encode_c997_spirv_submission(&packet, sizeof(packet), &target,
        1, 1, push, capacity, &words) == OSVGPU_DRAW_INVALID && !words);
    target.bytes -= 4096;
    target.pitch += 64;
    assert(osvgpu_encode_c997_spirv_submission(&packet, sizeof(packet), &target,
        1, 1, push, capacity, &words) == OSVGPU_DRAW_INVALID && !words);
    target.pitch -= 64;
    packet.pass.draw.size = sizeof(packet.pass);
    packet.pass.draw.operation = OSVGPU_WDDM_COMMAND_SPIRV_EXTENDED_PASS;
    assert(osvgpu_encode_c997_spirv_submission(&packet.pass, sizeof(packet.pass), &target,
        1, 1, push, capacity, &words) == OSVGPU_DRAW_INVALID && !words);
    puts("SPIR-V RGBA8 4x clear: full attachment encoding and rejection checks passed");
}


/* The resolve stream uses incrementing and immediate subchannel-zero methods. */
static size_t resolve_method(const uint32_t *push, size_t words, size_t start,
    uint32_t method, uint32_t value)
{
    while (start < words) {
        const size_t at = start;
        const uint32_t header = push[start++];
        const uint32_t base = (header & 0xfff) * 4;
        const uint32_t field = (header >> 16) & 0x1fff;
        assert(!(header & 0xe000));
        if ((header >> 29) == 4) {
            if (base == method && field == value) return at;
        } else {
            assert((header >> 29) == 1 && field <= words - start);
            if (method >= base && (method - base) / 4 < field &&
                push[start + (method - base) / 4] == value)
                return at;
            start += field;
        }
    }
    return words;
}

static void test_spirv_msaa_resolve(void)
{
    const struct osvgpu_wddm_rgba8_4x_resolve packet = {
        OSVGPU_WDDM_COMMAND_MAGIC, OSVGPU_WDDM_COMMAND_VERSION, sizeof(packet),
        OSVGPU_WDDM_COMMAND_RGBA8_4X_RESOLVE, 9, 5, 7, 5,
        {0, 2, 3, 1, 4, 2},
    };
    const struct osvgpu_draw_allocation views[] = {
        {0x100000, 4096, OSVGPU_UMD_RESOURCE_RGBA8_4X, 9, 5, 128, 28},
        {0x110000, 4096, 0, 7, 5, 128, 28},
    };
    static struct osvgpu_rgba8_4x_resolve_storage storage, untouched;
    uint32_t push[OSVGPU_C997_RESOLVE_MAX_DWORDS + 1];
    const size_t capacity = OSVGPU_C997_RESOLVE_MAX_DWORDS;
    const uint64_t va = UINT64_C(0x102000000);
    size_t words = 99;
    memset(&storage, 0xab, sizeof(storage));
    memcpy(&untouched, &storage, sizeof(storage));
    memset(push, 0xfe, sizeof(push));

    assert(!osvgpu_spirv_packet_size(packet.operation));
    assert(osvgpu_encode_c997_spirv_submission(&packet, sizeof(packet), views, 2, 2,
        push, capacity, &words) == OSVGPU_DRAW_INVALID && !words);
    struct osvgpu_wddm_rgba8_4x_resolve out_of_bounds = packet;
    ++out_of_bounds.region.dst_x;
    assert(osvgpu_encode_c997_rgba8_4x_resolve(&out_of_bounds, sizeof(out_of_bounds),
        views, 2, 2, va, &storage, push, capacity, &words) == OSVGPU_DRAW_INVALID && !words);
    assert(osvgpu_encode_c997_rgba8_4x_resolve(&packet, sizeof(packet),
        views, 2, 3, va, &storage, push, capacity, &words) == OSVGPU_DRAW_INVALID && !words);
    assert(osvgpu_encode_c997_rgba8_4x_resolve(&packet, sizeof(packet),
        views, 2, 2, views[1].gpu_va, &storage, push, capacity, &words) == OSVGPU_DRAW_INVALID && !words);
    assert(osvgpu_encode_c997_rgba8_4x_resolve(&packet, sizeof(packet),
        views, 2, 2, UINT64_C(0xfffffff000), &storage, push, capacity, &words) == OSVGPU_DRAW_INVALID && !words);
    assert(osvgpu_encode_c997_rgba8_4x_resolve(&packet, sizeof(packet),
        views, 2, 2, va + 256, &storage, push, capacity, &words) == OSVGPU_DRAW_INVALID && !words);
    assert(osvgpu_encode_c997_rgba8_4x_resolve(&packet, sizeof(packet),
        views, 2, 2, va, &storage, push, capacity - 1, &words) == OSVGPU_DRAW_INVALID && !words);
    assert(!memcmp(&untouched, &storage, sizeof(storage)) && push[0] == 0xfefefefe);

    int result = osvgpu_encode_c997_rgba8_4x_resolve(&packet, sizeof(packet),
        views, 2, 2, va, &storage, push, capacity, &words);
    if (!OSVGPU_SPIRV_RENDER_PASS_ENABLED) {
        assert(result == OSVGPU_DRAW_INVALID && !words && push[0] == 0xfefefefe);
        assert(!memcmp(&untouched, &storage, sizeof(storage)));
        puts("SPIR-V RGBA8 4x resolve: disabled gate rejection passed");
        return;
    }

    assert(!result && words < capacity && push[words] == 0xfefefefe);
    struct osvgpu_rgba8_4x_resolve_state validated;
    assert(!osvgpu_prepare_wddm_rgba8_4x_resolve(&packet, sizeof(packet), views, 2, 2, &validated));
    assert(storage.source_delta[0] == -3 && storage.source_delta[1] == 1);
    assert(!memcmp(storage.pools.textures[128], validated.source_tic, sizeof(validated.source_tic)));
    for (size_t i = 0; i < 256; i++) {
        const uint32_t empty[8] = {0};
        if (i != 128) assert(!memcmp(storage.pools.textures[i], empty, sizeof(empty)));
        if (i < 32) assert(!memcmp(storage.pools.samplers[i], empty, sizeof(empty)));
    }

    const size_t draw = resolve_method(push, words, 0, 0x0274, 3);
    const size_t pre = resolve_method(push, words, 0, 0x0110, 0);
    const size_t tex = resolve_method(push, words, pre + 2, 0x1288, 0);
    const size_t pool = resolve_method(push, words, tex + 2, 0x1578, 0x2003000);
    const size_t tic = resolve_method(push, words, pool + 4, 0x1334, 0);
    const size_t caches = resolve_method(push, words, tic + 2, 0x021c, 0x1017);
    const size_t cb = resolve_method(push, words, caches + 2, 0x2388, 0x2002100);
    const size_t ps = resolve_method(push, words, cb + 4, 0x2158, 0x2001000);
    assert(pre < tex && tex < pool && pool < tic && tic < caches && caches < cb && cb < ps && ps < draw);
    assert(resolve_method(push, words, draw + 3, 0x0110, 0) == words - 2);
    assert(resolve_method(push, words, draw + 3, 0x0274, 3) == words);
    assert(resolve_method(push, words, 0, 0x0260, 0x204) < draw);
    assert(resolve_method(push, words, 0, 0x0264, 1) < draw);
    assert(resolve_method(push, words, 0, 0x0270, 0) == draw);
    assert(resolve_method(push, words, 0, 0x15d0, 0) < draw);
    assert(resolve_method(push, words, 0, 0x0e04, 3 | (7u << 16)) < draw);
    assert(resolve_method(push, words, 0, 0x0e08, 1 | (3u << 16)) < draw);
    assert(resolve_method(push, words, 0, 0x0a00, 0x40600000) < draw); /* 7 / 2 */
    assert(resolve_method(push, words, 0, 0x0a04, 0x40200000) < draw); /* 5 / 2 */
    assert(resolve_method(push, words, cb + 4, 0x2490, 1) < ps);
    assert(resolve_method(push, words, 0, 0x2058, 0x2000000) < ps);
    assert(resolve_method(push, words, 0, 0x1c08, 0x2002000) < draw);
    puts("SPIR-V RGBA8 4x resolve: storage, Ada methods, and rejection checks passed");
}

static void test_c997_timestamp(void)
{
    uint32_t push[OSVGPU_TIMESTAMP_METHOD_WORDS];
    size_t words = 0;
    assert(!osvgpu_encode_c997_timestamp(0x123456780ull, 7u, push,
        OSVGPU_TIMESTAMP_METHOD_WORDS, &words));
    const uint32_t expected[OSVGPU_TIMESTAMP_METHOD_WORDS] = {0x20010000u, 0xc997u,
        0x20010044u, 0, 0x200406c0u, 0x1u, 0x23456780u, 7u, 0xf000u};
    assert(words == OSVGPU_TIMESTAMP_METHOD_WORDS && !memcmp(push, expected, sizeof(push)));
    assert(osvgpu_encode_c997_timestamp(0x123456788ull, 7u, push,
        OSVGPU_TIMESTAMP_METHOD_WORDS, &words));
    assert(osvgpu_encode_c997_timestamp(0, 7u, push, OSVGPU_TIMESTAMP_METHOD_WORDS, &words));
    assert(osvgpu_encode_c997_timestamp(0x123456780ull, 0, push,
        OSVGPU_TIMESTAMP_METHOD_WORDS, &words));
    assert(osvgpu_encode_c997_timestamp(0x123456780ull, 7u, push,
        OSVGPU_TIMESTAMP_METHOD_WORDS - 1u, &words));
}

/* Every vertex format the encoder accepts, with its size and the C997
 * attribute word without stream and offset. */
static void test_vertex_formats(void)
{
#define WORD(widths, type) (((uint32_t)(widths) << 21) | ((uint32_t)(type) << 27))
/* clc997.h SET_VERTEX_ATTRIBUTE_A_SWAP_R_AND_B, bit 31. */
#define SWAPPED(widths, type) (WORD(widths, type) | 0x80000000u)
    static const struct { uint32_t format, bytes, word; } formats[] = {
        {2,16,WORD(1,7)}, {3,16,WORD(1,4)}, {4,16,WORD(1,3)},
        {6,12,WORD(2,7)}, {7,12,WORD(2,4)}, {8,12,WORD(2,3)},
        {10,8,WORD(3,7)}, {11,8,WORD(3,2)}, {12,8,WORD(3,4)}, {13,8,WORD(3,1)}, {14,8,WORD(3,3)},
        {16,8,WORD(4,7)}, {17,8,WORD(4,4)}, {18,8,WORD(4,3)},
        {24,4,WORD(0x30,2)}, {25,4,WORD(0x30,4)}, {26,4,WORD(0x31,7)},
        {28,4,WORD(10,2)}, {30,4,WORD(10,4)}, {31,4,WORD(10,1)}, {32,4,WORD(10,3)},
        {34,4,WORD(15,7)}, {35,4,WORD(15,2)}, {36,4,WORD(15,4)}, {37,4,WORD(15,1)}, {38,4,WORD(15,3)},
        {41,4,WORD(18,7)}, {42,4,WORD(18,4)}, {43,4,WORD(18,3)},
        {49,2,WORD(0x18,2)}, {50,2,WORD(0x18,4)}, {51,2,WORD(0x18,1)}, {52,2,WORD(0x18,3)},
        {54,2,WORD(0x1b,7)}, {56,2,WORD(0x1b,2)}, {57,2,WORD(0x1b,4)}, {58,2,WORD(0x1b,1)}, {59,2,WORD(0x1b,3)},
        {61,1,WORD(0x1d,2)}, {62,1,WORD(0x1d,4)}, {63,1,WORD(0x1d,1)}, {64,1,WORD(0x1d,3)},
        /* B8G8R8A8 and B8G8R8X8 (card #350): R8_G8_B8_A8, and R8_G8_B8 so that
         * the X byte is not read as alpha; red and blue swapped. */
        {87,4,SWAPPED(10,2)}, {88,4,SWAPPED(0x13,2)},
    };
#undef SWAPPED
#undef WORD
    struct osvgpu_draw_allocation a[] = {
        {0x100000,4096,0,32,16,128,28},
        {0x200000,4096,OSVGPU_UMD_RESOURCE_BUFFER,240,1,240,0},
        {0x300000,4096,OSVGPU_UMD_RESOURCE_BUFFER,384,1,384,0},
        {0x400000,4096,OSVGPU_UMD_RESOURCE_BUFFER,96,1,128,0},
    };
    unsigned next = 0;
    for (uint32_t format = 0; format < 256; ++format) {
        const int listed = next < sizeof(formats)/sizeof(*formats) && formats[next].format == format;
        assert(osvgpu_vertex_format_bytes(format) == (listed ? formats[next].bytes : 0));
        if (!listed) continue;
        struct osvgpu_wddm_draw d = fixture();
        d.attribute_count = 1;
        memset(&d.attributes[1], 0, sizeof(d.attributes[1]));
        d.attributes[0].format = format;
        uint32_t push[OSVGPU_C997_VERTEX_STATE_DWORDS];
        size_t words;
        assert(!osvgpu_encode_c997_vertex_state(&d, a, 4, push, sizeof(push)/sizeof(*push), &words));
        unsigned found = 0;
        for (size_t i = 0; i < words;) {
            const uint32_t header = push[i++], count = (header >> 16) & 0x1fff;
            if ((header & 0x1fff) * 4 == 0x1160) { assert(push[i] == formats[next].word); ++found; }
            i += count;
        }
        assert(found == 1);
        ++next;
    }
    assert(next == sizeof(formats)/sizeof(*formats));
}

/* LogonUI's indexed draw as the miniport received and refused it (card #55):
 * three R8_UINT per-vertex attributes in a 3-byte stream and an instance stream
 * with two R16_UINT values, 180 indices, 6 instances from instance 42. */
static void test_logonui_indexed_vertex_layout(void)
{
    struct osvgpu_wddm_draw d = fixture();
    struct osvgpu_draw_allocation a[] = {
        {0x100000,4096,0,32,16,128,28},
        {0x200000,4096,OSVGPU_UMD_RESOURCE_BUFFER,240,1,240,0},
        {0x300000,4096,OSVGPU_UMD_RESOURCE_BUFFER,384,1,384,0},
        {0x400000,4096,OSVGPU_UMD_RESOURCE_BUFFER,186,1,256,0},
        {0x500000,4096,OSVGPU_UMD_RESOURCE_BUFFER,1152,1,1280,0},
    };
    d.count = 1; d.instances = 6; d.first_instance = 42;
    d.buffer_count = 2;
    d.buffers[0] = (struct osvgpu_draw_buffer){3,0,3,0};
    d.buffers[1] = (struct osvgpu_draw_buffer){4,0,24,0};
    d.attribute_count = 9;
    const struct osvgpu_draw_attribute layout[] = {
        {0,0,0,62,0,0}, {1,0,1,62,0,0}, {2,0,2,62,0,0},
        {3,1,0,16,1,1}, {4,1,8,42,1,1}, {5,1,12,42,1,1}, {6,1,16,42,1,1},
        {7,1,20,57,1,1}, {8,1,22,57,1,1},
    };
    memcpy(d.attributes, layout, sizeof(layout));
    uint32_t reason = 999;
    assert(!osvgpu_draw_validate(&d, a, 5, &reason) && !reason);
    uint32_t push[OSVGPU_C997_VERTEX_STATE_DWORDS];
    size_t words;
    assert(!osvgpu_encode_c997_vertex_state(&d, a, 5, push, sizeof(push)/sizeof(*push), &words));
    unsigned seen = 0;
    for (size_t i = 0; i < words;) {
        const uint32_t header = push[i++], count = (header >> 16) & 0x1fff;
        if ((header & 0x1fff) * 4 == 0x1160) {
            for (unsigned n = 0; n < 3; ++n)
                assert(push[i+n] == (((uint32_t)0x1d << 21) | (4u << 27) | (n << 7)));
            for (unsigned n = 7; n < 9; ++n)
                assert(push[i+n] == (((uint32_t)0x1b << 21) | (4u << 27) | ((20u + 2u*(n-7u)) << 7) | 1u));
            ++seen;
        }
        i += count;
    }
    assert(seen == 1);
    /* The last instance ends on the last byte of its stream. */
    --a[4].width;
    assert(osvgpu_draw_validate(&d, a, 5, &reason) == OSVGPU_DRAW_UNSUPPORTED && reason == 6);
    puts("LogonUI indexed layout: R8_UINT and R16_UINT attributes accepted with exact bounds");
}

/* One smaller level of a linear BGRA8 chain (card #246). The 65x9 chain's
 * places are written out here by hand: rows of 256-byte multiples, one level
 * after the other. */
static void test_linear_level_view(void)
{
    static const struct { uint32_t offset, width, height, pitch; } levels[7] = {
        {0, 65, 9, 512}, {4608, 32, 4, 256}, {5632, 16, 2, 256},
        {6144, 8, 1, 256}, {6400, 4, 1, 256}, {6656, 2, 1, 256},
        {6912, 1, 1, 256},
    };
    const struct osvgpu_draw_allocation chain = {0x123400000ull, 8192, 0, 65, 9, 512,
        OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM};
    struct osvgpu_buffer_view view = {OSVGPU_TEXTURE_LINEAR_LEVEL_VIEW, 0, 1};
    uint32_t out[8], plain[8];
    uint64_t offset;
    uint32_t width, height, pitch;
    for (uint32_t level = 0; level < 7; ++level) {
        assert(!osvgpu_linear_level_make(65, 9, level, &offset, &width, &height, &pitch));
        assert(offset == levels[level].offset && width == levels[level].width &&
               height == levels[level].height && pitch == levels[level].pitch);
    }
    assert(osvgpu_linear_level_make(65, 9, 7, &offset, &width, &height, &pitch));
    assert(osvgpu_linear_level_make(65, 9, UINT32_MAX, &offset, &width, &height, &pitch));
    assert(osvgpu_linear_level_make(0, 9, 0, &offset, &width, &height, &pitch));
    assert(osvgpu_linear_level_make(65, 0, 0, &offset, &width, &height, &pitch));
    assert(osvgpu_linear_level_make(OSVGPU_UMD_MAX_TEXTURE_DIMENSION + 1u, 1, 0, &offset,
        &width, &height, &pitch));
    /* A tall chain runs until both sides are 1. */
    assert(!osvgpu_linear_level_make(1, 8192, 13, &offset, &width, &height, &pitch) &&
           width == 1 && height == 1 && offset == 256u * 16383u - 256u);

    for (uint32_t level = 1; level < 7; ++level) {
        view.first = level;
        assert(!osvgpu_resource_view_header(&chain, &view, out));
        /* A pitch-linear header of the level alone, at its own address. */
        assert(out[1] == (uint32_t)(chain.gpu_va + levels[level].offset));
        assert((out[2] & 0xffffu) == (uint32_t)(chain.gpu_va >> 32));
        assert((out[3] & 0xffffu) == levels[level].pitch >> 5);
        assert((out[4] & 0xffffu) == levels[level].width - 1);
        assert((out[5] & 0xffffu) == levels[level].height - 1);
        const struct osvgpu_draw_allocation alone = {
            chain.gpu_va + levels[level].offset,
            (uint64_t)levels[level].pitch * levels[level].height, 0,
            levels[level].width, levels[level].height, levels[level].pitch, chain.format};
        assert(!osvgpu_texture_header(&alone, plain) && !memcmp(out, plain, sizeof(out)));
    }

    /* Level 0 is the plain view; no other count; no level the sides lack. */
    const struct osvgpu_buffer_view refused[] = {
        {OSVGPU_TEXTURE_LINEAR_LEVEL_VIEW, 0, 1}, {OSVGPU_TEXTURE_LINEAR_LEVEL_VIEW, 7, 1},
        {OSVGPU_TEXTURE_LINEAR_LEVEL_VIEW, UINT32_MAX, 1},
        {OSVGPU_TEXTURE_LINEAR_LEVEL_VIEW, 1, 0}, {OSVGPU_TEXTURE_LINEAR_LEVEL_VIEW, 1, 2},
    };
    for (unsigned i = 0; i < sizeof(refused) / sizeof(refused[0]); ++i)
        assert(osvgpu_resource_view_header(&chain, &refused[i], out));
    view.first = 6;
    struct osvgpu_draw_allocation other = chain;
    other.bytes = 6912 + 256; /* the last level ends here */
    assert(!osvgpu_resource_view_header(&other, &view, out));
    --other.bytes;
    assert(osvgpu_resource_view_header(&other, &view, out));
    other.bytes = 100; /* the level starts past the end */
    assert(osvgpu_resource_view_header(&other, &view, out));
    view.first = 1;
    other = chain;
    other.pitch = 768; /* not the chain's rows */
    assert(osvgpu_resource_view_header(&other, &view, out));
    other = chain;
    other.format = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM;
    assert(osvgpu_resource_view_header(&other, &view, out));
    other = chain;
    other.flags = OSVGPU_UMD_RESOURCE_BUFFER;
    assert(osvgpu_resource_view_header(&other, &view, out));
    other.flags = OSVGPU_UMD_RESOURCE_TILED_MIPS | (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    assert(osvgpu_resource_view_header(&other, &view, out));
    /* Level 1 of a 128x16 chain, 64x8, would pass as a one-level tiled surface
     * of its own: only the flags check keeps a tiled allocation out. */
    other = (struct osvgpu_draw_allocation){chain.gpu_va, 12288, 0, 128, 16, 512,
        chain.format};
    view.first = 1;
    assert(!osvgpu_resource_view_header(&other, &view, out));
    other.flags = OSVGPU_UMD_RESOURCE_TILED_MIPS | (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    assert(osvgpu_resource_view_header(&other, &view, out));
    other = chain;
    other.gpu_va += 16; /* a level's address would not be 32-byte aligned */
    assert(osvgpu_resource_view_header(&other, &view, out));
    other = chain;
    other.gpu_va = UINT64_MAX - 31; /* the level's address would wrap */
    assert(osvgpu_resource_view_header(&other, &view, out));

    /* In a packet: the pixel stage only, and never the draw's target. */
    struct osvgpu_draw_allocation list[2] = {
        {0x100000, 4096, 0, 32, 16, 128, 28}, chain};
    static struct osvgpu_draw_textures textures;
    static struct osvgpu_texture_pools pools;
    memset(&textures, 0, sizeof(textures));
    textures.srv_mask[1][0] = 1;
    textures.allocations[1][0] = 1;
    textures.views[1][0] = (struct osvgpu_buffer_view){OSVGPU_TEXTURE_LINEAR_LEVEL_VIEW, 2, 1};
    assert(!osvgpu_texture_pools_build(&textures, list, 2, 0, &pools));
    assert(pools.textures[128][1] == (uint32_t)(chain.gpu_va + 5632));
    assert(osvgpu_textures_validate(&textures, list, 2, 1));
    textures.srv_mask[0][0] = 1;
    textures.allocations[0][0] = 1;
    textures.views[0][0] = textures.views[1][0];
    assert(osvgpu_textures_validate(&textures, list, 2, 0));
    puts("linear level view: hand-computed places, headers and refusals PASS");
}

int main(void)
{
    test_linear_level_view();
    test_vertex_formats();
    test_logonui_indexed_vertex_layout();
    test_c997_timestamp();
    test_spirv_msaa4_color_draw();
    test_spirv_msaa_clear();
    test_spirv_msaa_resolve();
    test_spirv_depth_draw();
    test_target_blend_equation();
    test_window_srgb_blend();
    test_color_attachments();
    test_byte_target(OSVGPU_ESCAPE_FORMAT_R8_UNORM, 0xf3u);
    test_byte_target(OSVGPU_ESCAPE_FORMAT_A8_UNORM, 0xf7u);
    test_float_target(OSVGPU_DXGI_FORMAT_RGBA16_FLOAT, 0xcau);
    test_float_target(OSVGPU_DXGI_FORMAT_RG32_FLOAT, 0xcbu);
    test_squidroom_packed_vertex();
    test_packed_hdr_vertex_color();
    test_mrt_draw();
    test_textured_mrt_draw();
    test_mrt_word_budget();
    test_backed_draw();
    test_rgba8_4x_draw();
    test_depth_state();
    struct osvgpu_draw_allocation a[]={
        {0x100000,4096,0,32,16,128,28},
        {0x110000,4096,1,240,1,240,0},
        {0x120000,4096,1,384,1,384,0},
        {0x130000,4096,1,96,1,96,0},
    };
    struct osvgpu_wddm_draw d=fixture();check(d,a,0,0);
    d.size--;check(d,a,-1,1);d=fixture();d.flags=0x80000000u;check(d,a,-1,1);
    d=fixture();d.topology=10;check(d,a,-2,1);
    d=fixture();d.count=0;check(d,a,-1,1);
    d=fixture();d.first=UINT32_MAX;d.count=2;check(d,a,-2,1);
    d=fixture();d.ps=4;check(d,a,-1,2);
    d=fixture();d.ps=d.vs;check(d,a,-1,2);
    d=fixture();d.pitch=256;check(d,a,-1,3);
    d=fixture();a[0].bytes=4096;a[0].height=64;d.height=64;check(d,a,-1,3);a[0].height=16;
    d=fixture();d.vs_bytes=113;check(d,a,-1,4);
    d=fixture();d.ps_gprs=256;check(d,a,-1,4);
    d=fixture();d.buffers[0].allocation=4;check(d,a,-1,5);
    d=fixture();d.buffers[31].stride=1;check(d,a,-1,5);
    d=fixture();d.attributes[1].reg=0;check(d,a,-1,6);
    d=fixture();d.attributes[1].slot=32;check(d,a,-1,6);
    d=fixture();d.attributes[0].format=33;check(d,a,-2,6); /* R16G16_TYPELESS */
    d=fixture();d.attributes[1].offset=17;check(d,a,-2,6);
    d=fixture();d.buffers[0].offset=UINT32_MAX;check(d,a,-1,5);
    d=fixture();d.attributes[0].offset=UINT32_MAX;check(d,a,-2,6);
    d=fixture();d.buffers[0].allocation=OSVGPU_DRAW_UNBOUND;d.buffers[0].stride=0;check(d,a,-1,6);
    d=fixture();d.viewport_scale[0]=0x7fc00000;check(d,a,-1,7);
    d=fixture();d.viewport_scale[1]=0x41000000;check(d,a,-1,7);
    d=fixture();d.depth_min=0x3f800000;d.depth_max=0;check(d,a,-1,7);
    d=fixture();d.flags=OSVGPU_DRAW_SCISSOR;
    d.scissor[2]=32;d.scissor[3]=16;check(d,a,0,0);
    d.scissor[2]=33;check(d,a,-1,8);d=fixture();d.scissor[2]=1;check(d,a,-1,8);
    /* SV_VertexID-only shaders need no IA resource. */
    d=fixture();memset(d.buffers,0,sizeof(d.buffers));memset(d.attributes,0,sizeof(d.attributes));
    d.buffer_count=d.attribute_count=0;check(d,a,0,0);
    /* Stride zero reuses one record even at a large first vertex. */
    d=fixture();d.first=UINT32_MAX;d.count=1;d.buffers[0].stride=0;check(d,a,0,0);
    /* Base instance is added to the stepped record index. */
    d=fixture();d.instances=5;d.first_instance=3;
    for(unsigned i=0;i<2;i++){d.attributes[i].per_instance=1;d.attributes[i].step_rate=2;}
    a[3].width=a[3].pitch=192;check(d,a,0,0);
    a[3].width=191;check(d,a,-2,6);
    a[3].width=192;d.attributes[1].step_rate=3;check(d,a,-1,6);
    d=fixture();a[3].width=a[3].pitch=96;
    uint32_t push[OSVGPU_C997_VERTEX_STATE_DWORDS+1];size_t words=999;
    for(unsigned i=0;i<sizeof(push)/sizeof(push[0]);i++)push[i]=0xdeadbeef;
    assert(osvgpu_encode_c997_vertex_state(&d,a,4,push,323,&words)==-1);
    assert(words==0 && push[0]==0xdeadbeef);
    assert(osvgpu_encode_c997_vertex_state(&d,a,4,push,324,&words)==0);
    assert(words==324 && push[324]==0xdeadbeef);
    assert(push[0]==0x20010000 && push[1]==0xc997);
    /* Independently decode the packet stream, checking methods and state. */
    unsigned streams=0,sizes=0,attrs=0,instances=0;
    for(size_t pos=2;pos<words;){
        uint32_t h=push[pos++],method=(h&0x1fff)*4,count=(h>>16)&0x1fff;
        assert((h&0xe0000000)==0x20000000 && pos+count<=words);
        if(method>=0x1c00 && method<0x1e00){
            assert(count==4);unsigned slot=(method-0x1c00)/16;streams++;
            assert(push[pos]==(slot==0?0x1020u:0));
            assert(push[pos+1]==0 && push[pos+2]==(slot==0?0x130000u:0));
            assert(push[pos+3]==0);
        }else if(method>=0x600 && method<0x700){
            assert(count==2);sizes++;assert(push[pos]==0);
            assert(push[pos+1]==(method==0x600?96u:0));
        }else if(method==0x1880){
            assert(count==32);instances++;for(unsigned i=0;i<32;i++)assert(push[pos+i]==0);
        }else{
            assert(method==0x1160 && count==32);attrs++;
            assert(push[pos]==0x38200000 && push[pos+1]==0x38200800);
            for(unsigned i=2;i<32;i++)assert(push[pos+i]==0x38200040);
        }
        pos+=count;
    }
    assert(streams==32 && sizes==32 && attrs==1 && instances==1);
    /* A single instance reads only record zero, even with a nonunit divisor
     * and a vertex range that would overrun this instance buffer. */
    d=fixture();
    d.buffers[0].offset=32;
    for(unsigned i=0;i<2;i++){
        d.attributes[i].per_instance=1;
        d.attributes[i].step_rate=3;
    }
    d.first_instance=2;
    a[3].width=a[3].pitch=128;
    check(d,a,0,0);
    assert(osvgpu_encode_c997_vertex_state(&d,a,4,push,324,&words)==0);
    instances=0;
    for(size_t pos=2;pos<words;){
        uint32_t h=push[pos++],method=(h&0x1fff)*4,count=(h>>16)&0x1fff;
        if(method==0x1c00){
            assert(count==4 && push[pos+2]==0x130060u && push[pos+3]==3);
        }else if(method==0x600){
            assert(count==2 && push[pos]==0 && push[pos+1]==32);
        }else if(method==0x1880){
            assert(count==32 && push[pos]==1);
            for(unsigned i=1;i<32;i++)assert(push[pos+i]==0);
            instances++;
        }
        pos+=count;
    }
    assert(instances==1);
    a[3].width=a[3].pitch=127;
    check(d,a,-2,6);
    /* Captured DWM layout: float2 position + signed-short2, stride12.
     * Test the exact end boundary and a one-byte truncation independently. */
    d=fixture();d.count=24;d.buffers[0].stride=12;
    d.attributes[0]=(struct osvgpu_draw_attribute){0,0,0,16,0,0};
    d.attributes[1]=(struct osvgpu_draw_attribute){1,0,8,38,0,0};
    a[3].width=a[3].pitch=288;
    assert(osvgpu_vertex_format_bytes(38)==4);check(d,a,0,0);
    assert(osvgpu_encode_c997_vertex_state(&d,a,4,push,324,&words)==0);
    unsigned signed_attributes=0;
    for(size_t pos=0;pos<words;){
        uint32_t h=push[pos++],method=(h&0x1fff)*4,count=(h>>16)&0x1fff;
        assert(pos+count<=words);
        if(method==0x1160){
            assert(count==32 && push[pos]==((4u<<21)|(7u<<27)));
            assert(push[pos+1]==((15u<<21)|(3u<<27)|(8u<<7)));
            signed_attributes++;
        }
        pos+=count;
    }
    assert(signed_attributes==1);
    a[3].width=287;check(d,a,-2,6);
    a[3].width=288;d.buffers[0].offset=12;check(d,a,-2,6);
    a[3].width=a[3].pitch=300;check(d,a,0,0);
    d=fixture();a[3].width=a[3].pitch=96;

    d.attributes[0].offset=0x4000;d.buffers[0].stride=0;
    a[3].width=a[3].pitch=32768;a[3].bytes=32768;
    push[0]=0xdeadbeef;
    assert(osvgpu_encode_c997_vertex_state(&d,a,4,push,324,&words)==-2);
    assert(words==0 && push[0]==0xdeadbeef);
    d=fixture();d.instances=2;d.first_instance=UINT32_MAX;d.buffers[0].stride=0;
    assert(osvgpu_encode_c997_vertex_state(&d,a,4,push,324,&words)==-2);
    d=fixture();
    uint32_t vp[OSVGPU_C997_VIEWPORT_STATE_DWORDS+1];
    for(unsigned i=0;i<101;i++)vp[i]=0xdeadbeef;
    assert(osvgpu_encode_c997_viewport_state(&d,a,4,vp,99,&words)==-1);
    assert(words==0 && vp[0]==0xdeadbeef);
    assert(osvgpu_encode_c997_viewport_state(&d,a,4,vp,100,&words)==0);
    assert(words==100 && vp[100]==0xdeadbeef);
    unsigned scissors=0,transforms=0,clips=0;
    for(size_t pos=2;pos<words;){
        uint32_t h=vp[pos++],method=(h&0x1fff)*4,count=(h>>16)&0x1fff;
        assert((h&0xe0000000)==0x20000000 && pos+count<=words);
        if(method==0xa00){
            transforms++;assert(count==8);
            for(unsigned i=0;i<3;i++){
                assert(vp[pos+i]==d.viewport_scale[i]);
                assert(vp[pos+3+i]==d.viewport_offset[i]);
            }
            assert(vp[pos+6]==0x6420 && vp[pos+7]==0);
        }else if(method==0xc00){
            clips++;assert(count==4);
            assert(vp[pos]==(32u<<16) && vp[pos+1]==(16u<<16));
            assert(vp[pos+2]==0 && vp[pos+3]==0x3f800000);
        }else if(method>=0xe00 && method<0xf00){
            scissors++;assert(count==3);
            assert(vp[pos]==(method==0xe00));
            assert(vp[pos+1]==(method==0xe00?32u<<16:0));
            assert(vp[pos+2]==(method==0xe00?16u<<16:0));
        }else if(method==0x193c){assert(count==1 && vp[pos]==0x181d);}
        pos+=count;
    }
    assert(scissors==16 && transforms==1 && clips==1);
    d.flags=OSVGPU_DRAW_SCISSOR;d.scissor[0]=2;d.scissor[1]=3;
    d.scissor[2]=21;d.scissor[3]=12;
    assert(osvgpu_encode_c997_viewport_state(&d,a,4,vp,100,&words)==0);
    assert(vp[17]==1 && vp[18]==(2u|(21u<<16)) && vp[19]==(3u|(12u<<16)));
    d.scissor[2]=33;vp[0]=0xdeadbeef;
    assert(osvgpu_encode_c997_viewport_state(&d,a,4,vp,100,&words)==-1);
    assert(words==0 && vp[0]==0xdeadbeef);
    d=fixture();uint32_t rt[40];
    for(unsigned i=0;i<40;i++)rt[i]=0xdeadbeef;
    assert(osvgpu_encode_c997_target_state(&d,a,4,rt,38,&words)==-1);
    assert(words==0 && rt[0]==0xdeadbeef);
    assert(osvgpu_encode_c997_target_state(&d,a,4,rt,39,&words)==0);
    assert(words==39 && rt[39]==0xdeadbeef);
    assert(rt[3]==0 && rt[4]==0x100000);
    assert(rt[6]==128 && rt[7]==16 && rt[9]==0xd5 && rt[10]==0x1000);
    assert(rt[12]==1 && rt[13]==0 && rt[14]==0);
    /* BGRA selection comes from validated allocation metadata. */
    d.format=a[0].format=87;
    assert(osvgpu_encode_c997_target_state(&d,a,4,rt,39,&words)==0);
    assert(rt[9]==0xcf);
    d.format=a[0].format=OSVGPU_DXGI_FORMAT_RGB10A2_UNORM;
    assert(osvgpu_encode_c997_target_state(&d,a,4,rt,39,&words)==0);
    assert(rt[9]==0xd1 && rt[10]==0x1000);
    a[0].flags=OSVGPU_UMD_RESOURCE_TILED_MIPS | (1u<<OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    assert(osvgpu_encode_c997_target_state(&d,a,4,rt,39,&words)==0);
    assert(rt[9]==0xd1 && rt[10]==0);
    a[0].flags=0;
    d.format=OSVGPU_DXGI_FORMAT_RGBA8_SRGB;
    assert(osvgpu_encode_c997_target_state(&d,a,4,rt,39,&words)==OSVGPU_DRAW_INVALID);
    d.format=OSVGPU_DXGI_FORMAT_RGB10A2_UNORM;
    d.target=4;rt[0]=0xdeadbeef;
    assert(osvgpu_encode_c997_target_state(&d,a,4,rt,39,&words)==-1);
    assert(words==0 && rt[0]==0xdeadbeef);
    d=fixture();a[0].format=28;d.first=1;d.count=2;
    uint32_t draw[OSVGPU_C997_DRAW_MAX_DWORDS+1];
    for(unsigned i=0;i<sizeof(draw)/sizeof(draw[0]);i++)draw[i]=0xdeadbeef;
    assert(osvgpu_encode_c997_draw(&d,a,4,draw,767,&words)==-1);
    assert(words==0 && draw[0]==0xdeadbeef);
    assert(osvgpu_encode_c997_draw(&d,a,4,draw,768,&words)==0);
    assert(words==606 && draw[words]==0xdeadbeef);
    unsigned vs_bind=0,ps_bind=0,draw_control=0,draw_issue=0,sph=0;
    for(size_t pos=0;pos<words;){
        uint32_t h=draw[pos++],method=(h&0x1fff)*4,count=(h>>16)&0x1fff;
        if(immediate_binding(h))continue;
        assert((h&0xe0000000)==0x20000000 && pos+count<=words);
        if(method==0x1118){assert(count==1 && draw[pos]==0);}
        if(method==0x1360){assert(count==1 && draw[pos]==0);}
        if(method==0x2040){assert(count==1 && draw[pos]==0x11);vs_bind++;}
        if(method==0x2140){assert(count==1 && draw[pos]==0x51);ps_bind++;}
        if(method==0x2054){assert(count==3 && draw[pos]==0 && draw[pos+1]==a[1].gpu_va);}
        if(method==0x2154){assert(count==3 && draw[pos]==0 && draw[pos+1]==a[2].gpu_va);}
        if(method==0x16a8){assert(count==1 && draw[pos]==0x30003);sph++;}
        if(method==0x260){assert(count==2 && draw[pos]==0x204 && draw[pos+1]==1);draw_control++;}
        if(method==0x270){
            assert(count==2 && draw[pos]==1 && draw[pos+1]==2);
            assert(pos+count==words);draw_issue++;
        }
        pos+=count;
    }
    assert(vs_bind==1 && ps_bind==1 && draw_control==1 && draw_issue==1 && sph==1);
    static const uint32_t native_topology[]={0,0,1,3,4,5};
    for(unsigned t=1;t<=5;t++){
        d.topology=t;
        assert(osvgpu_encode_c997_draw(&d,a,4,draw,768,&words)==0);
        assert(draw[words-5]==(0x200u|native_topology[t]));
        unsigned point_state=0;
        for(size_t pos=0;pos<words;){
            const uint32_t h=draw[pos++],method=(h&0x1fff)*4;
            const uint32_t value=(h>>16)&0x1fff;
            if((h>>29)==4){
                if(method==0x1910 && value==0)point_state|=1;
                if(method==0x1520 && value==1)point_state|=2;
                if(method==0x1604 && value==0)point_state|=4;
                continue;
            }
            assert(pos+value<=words);
            if(method==0x1518 && value==1 && draw[pos]==0x3f800000)point_state|=8;
            if(method==0x1418)
                assert(value==1 && draw[pos]==(uint32_t)(t==2 || t==3));
            pos+=value;
        }
        assert(point_state==(t==1?15u:0u));
    }
    struct osvgpu_draw_allocation depth_only_alloc[4];
    memcpy(depth_only_alloc,a,sizeof(depth_only_alloc));
    depth_only_alloc[0]=(struct osvgpu_draw_allocation){
        0x100000,4096,OSVGPU_UMD_RESOURCE_DEPTH,32,16,128,OSVGPU_DXGI_FORMAT_D32_FLOAT};
    d=fixture();
    d.flags=OSVGPU_DRAW_DEPTH_ONLY;
    d.ps=OSVGPU_DRAW_UNBOUND;
    d.ps_bytes=d.ps_gprs=0;
    d.depth_control=1|(2u<<OSVGPU_DRAW_DEPTH_COMPARE_SHIFT)|OSVGPU_DRAW_DEPTH_WRITE;
    d.format=OSVGPU_DXGI_FORMAT_D32_FLOAT;
    memset(&d.blend,0,sizeof(d.blend));
    assert(!osvgpu_encode_c997_draw(&d,depth_only_alloc,4,draw,768,&words));
    unsigned depth_only_methods=0;
    for(size_t pos=0;pos<words;){
        const uint32_t header=draw[pos++],method=(header&0x1fff)*4;
        if((header>>29)==4)continue;
        const uint32_t count=(header>>16)&0x1fff;
        assert(pos+count<=words && method!=0x0800);
        if(method==0x121c && count==1 && draw[pos]==0)depth_only_methods|=1;
        if(method==0x1a00 && count==1 && draw[pos]==0)depth_only_methods|=2;
        if(method==0x2140 && count==1 && draw[pos]==0x50)depth_only_methods|=4;
        if(method==0x0fe0 && count==5)depth_only_methods|=8;
        pos+=count;
    }
    assert(depth_only_methods==15);
    assert(osvgpu_draw_writes_depth(&d));
    d.depth_control&=~OSVGPU_DRAW_DEPTH_WRITE;
    assert(!osvgpu_draw_writes_depth(&d));
    assert(!osvgpu_draw_validate(&d,depth_only_alloc,4,NULL));
    d.depth_control|=OSVGPU_DRAW_STENCIL_ENABLE;
    assert(!osvgpu_draw_writes_depth(&d));
    d.stencil.write_mask=0xff;
    assert(osvgpu_draw_writes_depth(&d));
    memset(&d.stencil,0,sizeof(d.stencil));
    d.depth_control=0;
    assert(osvgpu_draw_validate(&d,depth_only_alloc,4,NULL)==OSVGPU_DRAW_INVALID);
    /* A valid S8Z24 backing must not enter the single-sample depth encoder. */
    depth_only_alloc[0] = (struct osvgpu_draw_allocation){
        0x100000, 7680000, OSVGPU_UMD_RESOURCE_D24S8_4X, 800, 600, 6400,
        OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT};
    d.width = 800;
    d.height = 600;
    d.pitch = 6400;
    d.format = OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT;
    d.depth_control = 1 | (2u << OSVGPU_DRAW_DEPTH_COMPARE_SHIFT) | OSVGPU_DRAW_DEPTH_WRITE;
    draw[0] = 0xdeadbeef;
    assert(osvgpu_encode_c997_draw(&d,depth_only_alloc,4,draw,768,&words)==OSVGPU_DRAW_INVALID);
    assert(!words && draw[0]==0xdeadbeef);
    for(uint32_t flags=0;flags<=OSVGPU_DRAW_FLAGS_MASK;flags++){
        if(flags&~OSVGPU_DRAW_FLAGS_MASK)continue;
        d=fixture();d.flags=flags;
        if(flags&OSVGPU_DRAW_SCISSOR){d.scissor[2]=32;d.scissor[3]=16;}
        draw[0]=0xdeadbeef;
        int result=osvgpu_encode_c997_draw(&d,a,4,draw,768,&words);
        if((flags&12)==12 || (flags&(OSVGPU_DRAW_SMOOTH_LINE|OSVGPU_DRAW_DEPTH_ONLY|OSVGPU_DRAW_SAMPLE_MASK))){
            assert(result==-1 && words==0 && draw[0]==0xdeadbeef);
            continue;
        }
        assert(result==0 && words==606);
        unsigned raster_methods=0,fill_methods=0,line_methods=0,edge_methods=0;
        for(size_t pos=0;pos<words;){
            uint32_t h=draw[pos++],method=(h&0x1fff)*4,count=(h>>16)&0x1fff;
        if(immediate_binding(h))continue;
            assert(pos+count<=words);
            if(method==0x193c){
                assert(count==1 && draw[pos]==((flags&OSVGPU_DRAW_NO_DEPTH_CLIP)?0x1101a:0x181d));
            }
            if(method==0x1918){
                assert(count==3 && draw[pos]==((flags&12)?1u:0u));
                assert(draw[pos+1]==((flags&2)?0x901u:0x900u));
                assert(draw[pos+2]==((flags&4)?0x404u:0x405u));raster_methods++;
            }
            if(method==0x15e4){assert(count==1 && draw[pos]==1);edge_methods++;}
            if(method==0x020c){assert(count==1 && draw[pos]==1);line_methods++;}
            if(method==0x13b0 || method==0x13b4){
                assert(count==1 && draw[pos]==0x3f800000);line_methods++;
            }
            /* Wireframe edges are Direct3D aliased lines: diamond-exit
             * coverage, as for line topologies, not one pixel wide quads. */
            if(method==0x1418){
                assert(count==1 && draw[pos]==((flags&OSVGPU_DRAW_WIREFRAME)?1u:0u));
                line_methods++;
            }
            if(method==0x1570 || method==0x166c){
                assert(count==1 && draw[pos]==0);line_methods++;
            }
            if(method==0xdac){
                uint32_t fill=(flags&16)?0x1b01u:0x1b02u;
                assert(count==2 && draw[pos]==fill && draw[pos+1]==fill);fill_methods++;
            }
            pos+=count;
        }
        assert(raster_methods==1 && fill_methods==1 && line_methods==6 && edge_methods==1);
    }
    d=fixture();
    d.instances=2;d.first_instance=UINT32_MAX;d.buffers[0].stride=0;draw[0]=0xdeadbeef;
    assert(osvgpu_encode_c997_draw(&d,a,4,draw,768,&words)==-2);
    assert(words==0 && draw[0]==0xdeadbeef);
    /* The desktop issues 35 instances. Verify a single hardware iteration
     * command, so the push buffer does not grow with the instance count. */
    d=fixture();
    assert(osvgpu_encode_c997_draw(&d,a,4,draw,768,&words)==0);
    size_t single_words=words;
    d.instances=35;
    assert(osvgpu_encode_c997_draw(&d,a,4,draw,768,&words)==0);
    assert(words==single_words);
    unsigned controls=0;
    for(size_t pos=0;pos<words;){
        uint32_t h=draw[pos++],method=(h&0x1fff)*4;
        if((h>>29)==4)continue;
        uint32_t count=(h>>16)&0x1fff;
        if(method==0x0260){
            assert(count==2 && (draw[pos]&(1u<<9)) && draw[pos+1]==35);
            controls++;
        }
        pos+=count;
    }
    assert(controls==1);
    struct osvgpu_draw_allocation cb_alloc[]={
        {0x100000,4096,0,32,16,128,28},
        {0x110000,4096,1,240,1,240,0},
        {0x120000,4096,1,384,1,384,0},
        {0x130000,4096,1,96,1,96,0},
        {0x1200140000ull,4096,1,48,1,48,0},
    };
    uint32_t reason=999;d=fixture();d.cb_mask[0]=8;d.cb_mask[1]=1;
    d.cbufs[0][3]=(struct osvgpu_draw_cbuf){4,0,256};
    d.cbufs[1][0]=(struct osvgpu_draw_cbuf){4,0,256};
    assert(osvgpu_draw_validate(&d,cb_alloc,5,&reason)==0 && reason==0);
    assert(osvgpu_encode_c997_draw(&d,cb_alloc,5,draw,768,&words)==0 && words==614);
    unsigned selectors=0,vs_slots=0,ps_slots=0;
    for(size_t pos=0;pos<words;){
        uint32_t h=draw[pos++],method=(h&0xfff)*4,count=(h>>16)&0x1fff;
        if(immediate_binding(h)) {
            if(method==0x2410){
                assert(vs_slots<14 && count==((vs_slots<<4)|(vs_slots==3)));vs_slots++;
            }else{
                assert(ps_slots<14 && count==((ps_slots<<4)|(ps_slots==0)));ps_slots++;
            }
            continue;
        }
        assert((h>>29)==1 && pos+count<=words);
        if(method==0x2380){
            assert(count==3 && draw[pos]==256 && draw[pos+1]==0x12 && draw[pos+2]==0x140000);
            selectors++;
        }
        pos+=count;
    }
    assert(selectors==2 && vs_slots==14 && ps_slots==14);
    cb_alloc[4].width=cb_alloc[4].pitch=50;
    assert(osvgpu_draw_validate(&d,cb_alloc,5,&reason)==-1 && reason==9);
    cb_alloc[4].width=cb_alloc[4].pitch=48;
    d.cbufs[0][3].bytes=48;draw[0]=0xdeadbeef;
    assert(osvgpu_encode_c997_draw(&d,cb_alloc,5,draw,768,&words)==-1);
    assert(words==0 && draw[0]==0xdeadbeef);
    d.cbufs[0][3].bytes=512;
    assert(osvgpu_draw_validate(&d,cb_alloc,5,&reason)==-1 && reason==9);
    d.cbufs[0][3].bytes=256;d.cbufs[0][3].allocation=5;
    assert(osvgpu_draw_validate(&d,cb_alloc,5,&reason)==-1 && reason==9);
    d.cbufs[0][3].allocation=4;d.cbufs[0][3].offset=16;
    assert(osvgpu_draw_validate(&d,cb_alloc,5,&reason)==-1 && reason==9);
    d.cbufs[0][3].offset=0;d.cb_mask[0]|=1u<<14;
    assert(osvgpu_draw_validate(&d,cb_alloc,5,&reason)==-1 && reason==9);
    d.cb_mask[0]=0;
    assert(osvgpu_draw_validate(&d,cb_alloc,5,&reason)==-1 && reason==9); /* unused nonzero slot */
    d=fixture();
    for(unsigned stage=0;stage<2;stage++){
        d.cb_mask[stage]=0x3fff;
        for(unsigned slot=0;slot<14;slot++)d.cbufs[stage][slot]=(struct osvgpu_draw_cbuf){4,0,256};
    }
    assert(osvgpu_encode_c997_draw(&d,cb_alloc,5,draw,768,&words)==0 && words==718);
    struct osvgpu_draw_allocation texture_alloc[6];
    memcpy(texture_alloc,cb_alloc,sizeof(cb_alloc));
    texture_alloc[5]=(struct osvgpu_draw_allocation){0x900000,4096,0,32,16,128,28};
    struct osvgpu_draw_textures textures={0};
    textures.srv_mask[1][0]=8;textures.allocations[1][3]=5;
    textures.sampler_mask[1]=32;
    textures.samplers[1][5]=(struct osvgpu_texture_sampler){1,1,3,3,3,0,0,0,0};
    for(unsigned i=0;i<769;i++)draw[i]=0xdeadbeef;
    assert(osvgpu_encode_c997_textured_draw(&d,&textures,texture_alloc,6,
        0xa00000,draw,768,&words)==0 && words==732 && draw[732]==0xdeadbeef);
    unsigned pools_seen=0,invalidations=0,issues=0;
    for(size_t pos=0;pos<words;){
        uint32_t header=draw[pos++],method=(header&0x1fff)*4,n=(header>>16)&0x1fff;
        if(immediate_binding(header))continue;
        assert((header&0xe0000000)==0x20000000 && pos+n<=words);
        if(method==0x155c){assert(n==3 && draw[pos+1]==0xa02000 && draw[pos+2]==31);pools_seen++;}
        if(method==0x1574){assert(n==3 && draw[pos+1]==0xa00000 && draw[pos+2]==255);pools_seen++;}
        if(method==0x1330 || method==0x1334)invalidations++;
        if(method==0x0270){assert(pools_seen==2 && invalidations==2);issues++;}
        pos+=n;
    }
    assert(issues==1);
    uint32_t saved_draw[769];memcpy(saved_draw,draw,sizeof(draw));
    assert(osvgpu_encode_c997_textured_draw(&d,&textures,texture_alloc,6,
        0xa00000,draw,767,&words)==-1 && words==0);
    assert(!memcmp(saved_draw,draw,sizeof(draw)));
    struct osvgpu_wddm_textured_draw packet={d,textures};
    packet.draw.size=sizeof(packet);packet.draw.operation=OSVGPU_WDDM_COMMAND_TEXTURED_DRAW;
    assert(!osvgpu_textured_draw_validate(&packet,sizeof(packet),texture_alloc,6,&reason));
    struct osvgpu_texture_pools prepared_pools;
    assert(!osvgpu_textured_draw_prepare(&packet,sizeof(packet),texture_alloc,6,
        0xa00000,&prepared_pools,draw,768,&words,&reason) && words==732);
    assert(prepared_pools.textures[131][1]==0x900000);
    struct osvgpu_texture_pools old_pools=prepared_pools;
    memcpy(saved_draw,draw,sizeof(draw));
    assert(osvgpu_textured_draw_prepare(&packet,sizeof(packet)-1,texture_alloc,6,
        0xa00000,&prepared_pools,draw,768,&words,&reason)==-1 && words==0);
    assert(!memcmp(&old_pools,&prepared_pools,sizeof(old_pools)) && !memcmp(saved_draw,draw,sizeof(draw)));

    struct osvgpu_wddm_viewport_draw viewport_packet = {0};
    viewport_packet.textured = packet;
    viewport_packet.textured.draw = fixture();
    viewport_packet.textured.draw.operation = OSVGPU_WDDM_COMMAND_TEXTURED_DRAW;
    viewport_packet.textured.draw.size = sizeof(viewport_packet);
    viewport_packet.viewports[0] = (struct osvgpu_draw_viewport){
        {0x41000000, 0xc1000000, 0x3f800000}, {0x41000000, 0x41000000, 0},
        0, 0x3f800000, {0, 0, 16, 16}};
    viewport_packet.viewports[1] = viewport_packet.viewports[0];
    viewport_packet.viewports[1].offset[0] = 0x41c00000; /* x = 24 */
    viewport_packet.viewports[1].scissor[0] = 16;
    viewport_packet.viewports[1].scissor[2] = 32;
    assert(!osvgpu_textured_draw_prepare(&viewport_packet.textured, sizeof(viewport_packet),
        texture_alloc, 6, 0xa00000, &prepared_pools, draw, 768, &words, &reason));
    unsigned viewport_methods = 0;
    for (size_t pos = 0; pos < words;) {
        const uint32_t header = draw[pos++], method = (header & 0x1fff) * 4;
        if (immediate_binding(header)) continue;
        const uint32_t n = (header >> 16) & 0x1fff;
        if (method == 0x0a20) {
            assert(n == 8 && draw[pos + 3] == 0x41c00000);
            viewport_methods |= 1;
        }
        if (method == 0x0c10) {
            assert(n == 4 && draw[pos] == (16u << 16 | 16u));
            viewport_methods |= 2;
        }
        if (method == 0x0e10) {
            assert(n == 3 && draw[pos] == 1 && draw[pos + 1] == (32u << 16 | 16u));
            viewport_methods |= 4;
        }
        if (method == 0x0e20) {
            assert(n == 3 && draw[pos] == 1 && !draw[pos + 1] && !draw[pos + 2]);
            viewport_methods |= 8;
        }
        pos += n;
    }
    assert(viewport_methods == 15);
    viewport_packet.viewports[1].scissor[2] = 33;
    assert(osvgpu_textured_draw_validate(&viewport_packet.textured, sizeof(viewport_packet),
        texture_alloc, 6, &reason) == OSVGPU_DRAW_INVALID && reason == 7);

    struct osvgpu_wddm_textured_draw one_d_packet = packet;
    struct osvgpu_draw_allocation one_d_alloc[6];
    memcpy(one_d_alloc, texture_alloc, sizeof(one_d_alloc));
    one_d_alloc[5] = (struct osvgpu_draw_allocation){
        UINT64_C(0x12800900000), 4096, OSVGPU_UMD_RESOURCE_TILED_RGBA32_1D,
        16, 1, 256, OSVGPU_DXGI_FORMAT_RGBA32_FLOAT
    };
    struct osvgpu_buffer_view *one_d_view = &one_d_packet.textures.views[1][3];
    *one_d_view = (struct osvgpu_buffer_view){OSVGPU_TEXTURE_RGBA32_1D_VIEW, 0, 1};
#if OSVGPU_INTERNAL_TILED_RGBA32_1D
    const uint32_t one_d_tic[8] = {
        0x58d7ff81, 0x00900000, 0x00600128, 0x00070000,
        0xe000000f, 0x80000000, 0x03000000, 0
    };
    assert(!osvgpu_textured_draw_prepare(&one_d_packet, sizeof(one_d_packet),
        one_d_alloc, 6, 0xa00000, &prepared_pools, draw, 768, &words, &reason) &&
        words == 732);
    assert(!memcmp(prepared_pools.textures[131], one_d_tic, sizeof(one_d_tic)));

    one_d_view->first = 1;
    assert(osvgpu_textured_draw_validate(&one_d_packet, sizeof(one_d_packet),
        one_d_alloc, 6, &reason) == -1 && reason == 11);
    one_d_view->first = 0;
    one_d_view->count = 2;
    assert(osvgpu_textured_draw_validate(&one_d_packet, sizeof(one_d_packet),
        one_d_alloc, 6, &reason) == -1 && reason == 11);
    one_d_view->count = 1;

    one_d_alloc[5].flags = 0;
    assert(osvgpu_textured_draw_validate(&one_d_packet, sizeof(one_d_packet),
        one_d_alloc, 6, &reason) == -1 && reason == 11);
    one_d_alloc[5].flags = OSVGPU_UMD_RESOURCE_TILED_RGBA32_1D;
    one_d_alloc[5].pitch -= 64;
    assert(osvgpu_textured_draw_validate(&one_d_packet, sizeof(one_d_packet),
        one_d_alloc, 6, &reason) == -1 && reason == 11);
    one_d_alloc[5].pitch += 64;

    one_d_alloc[5].gpu_va = one_d_alloc[0].gpu_va;
    assert(osvgpu_textured_draw_validate(&one_d_packet, sizeof(one_d_packet),
        one_d_alloc, 6, &reason) == -1 && reason == 11);
    one_d_alloc[5].gpu_va = UINT64_C(0x12800900000);

    one_d_packet.textures.srv_mask[0][0] = 1u << 3;
    one_d_packet.textures.allocations[0][3] = 5;
    one_d_packet.textures.views[0][3] = *one_d_view;
    one_d_packet.textures.srv_mask[1][0] = 0;
    *one_d_view = (struct osvgpu_buffer_view){0};
    assert(osvgpu_textured_draw_validate(&one_d_packet, sizeof(one_d_packet),
        one_d_alloc, 6, &reason) == -1 && reason == 11);
#else
    assert(osvgpu_textured_draw_validate(&one_d_packet, sizeof(one_d_packet),
        one_d_alloc, 6, &reason) == -1 && reason == 11);
#endif
    printf("Tiled RGBA32 Texture1D draw packet checks passed (storage=%d)\n",
        OSVGPU_INTERNAL_TILED_RGBA32_1D);

    struct osvgpu_wddm_textured_draw bc3_packet = packet;
    struct osvgpu_draw_allocation bc3_alloc[6];
    memcpy(bc3_alloc, texture_alloc, sizeof(bc3_alloc));
    const uint32_t bc3_flags = OSVGPU_UMD_RESOURCE_LINEAR_BC3 |
        (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    bc3_alloc[5] = (struct osvgpu_draw_allocation){
        UINT64_C(0x12800900000), 262144, bc3_flags, 512, 512, 2048,
        OSVGPU_DXGI_FORMAT_BC3_UNORM
    };
    struct osvgpu_buffer_view *bc3_view = &bc3_packet.textures.views[1][3];
    *bc3_view = (struct osvgpu_buffer_view){OSVGPU_DXGI_FORMAT_BC3_UNORM, 0, 1};
    /* C997 fields from the pinned NIL descriptor, using MarbleClouds geometry. */
    const uint32_t bc3_tic[8] = {
        0x58d24926, 0x00900000, 0x00400128, 0x00070040,
        0xe38001ff, 0x800001ff, 0x03000000, 0
    };
    assert(!osvgpu_textured_draw_prepare(&bc3_packet, sizeof(bc3_packet), bc3_alloc, 6,
        0xa00000, &prepared_pools, draw, 768, &words, &reason) && words == 732);
    assert(!memcmp(prepared_pools.textures[131], bc3_tic, sizeof(bc3_tic)));
    const struct osvgpu_draw_allocation invalid_bc3[] = {
        {0x900000, 262144, bc3_flags, 512, 512, 256, OSVGPU_DXGI_FORMAT_BC3_UNORM},
        {0x900000, 262143, bc3_flags, 512, 512, 2048, OSVGPU_DXGI_FORMAT_BC3_UNORM},
        {0x900000, 262144, bc3_flags, 512, 512, 2048, OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM},
        {0x900000, 327680, bc3_flags + (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT),
            512, 512, 2048, OSVGPU_DXGI_FORMAT_BC3_UNORM},
        {0x900010, 262144, bc3_flags, 512, 512, 2048, OSVGPU_DXGI_FORMAT_BC3_UNORM},
        {(UINT64_C(1) << 49) - 4096, 262144, bc3_flags, 512, 512, 2048,
            OSVGPU_DXGI_FORMAT_BC3_UNORM},
    };
    const struct osvgpu_draw_allocation stock_bc3 = bc3_alloc[5];
    for (size_t i = 0; i < sizeof(invalid_bc3) / sizeof(invalid_bc3[0]); ++i) {
        bc3_alloc[5] = invalid_bc3[i];
        assert(osvgpu_textured_draw_validate(&bc3_packet, sizeof(bc3_packet),
            bc3_alloc, 6, &reason) == -1 && reason == 11);
    }
    bc3_alloc[5] = stock_bc3;
    bc3_view->first = 1;
    assert(osvgpu_textured_draw_validate(&bc3_packet, sizeof(bc3_packet),
        bc3_alloc, 6, &reason) == -1 && reason == 11);
    bc3_view->first = 0;
    bc3_view->count = 2;
    assert(osvgpu_textured_draw_validate(&bc3_packet, sizeof(bc3_packet),
        bc3_alloc, 6, &reason) == -1 && reason == 11);

    assert(osvgpu_textured_draw_validate(&packet,sizeof(packet)-1,texture_alloc,6,&reason)==-1 && reason==1);
    packet.draw.operation=OSVGPU_WDDM_COMMAND_DRAW;
    assert(osvgpu_textured_draw_validate(&packet,sizeof(packet),texture_alloc,6,&reason)==-1 && reason==1);
    packet.draw.operation=OSVGPU_WDDM_COMMAND_TEXTURED_DRAW;packet.textures.allocations[1][3]=0;
    assert(osvgpu_textured_draw_validate(&packet,sizeof(packet),texture_alloc,6,&reason)==-1 && reason==11);
    textures.allocations[1][3]=0;
    assert(osvgpu_encode_c997_textured_draw(&d,&textures,texture_alloc,6,
        0xa00000,draw,768,&words)==-1 && words==0);
    assert(!memcmp(saved_draw,draw,sizeof(draw)));

    /* Maximal CB+texture indexed stream must fit before the semaphore. */
    textures.allocations[1][3]=5;
    struct osvgpu_wddm_indexed_draw indexed={d,textures,3,4,57,-3};
    indexed.draw.size=sizeof(indexed);indexed.draw.operation=OSVGPU_WDDM_COMMAND_INDEXED_DRAW;
    indexed.draw.first=2;indexed.draw.count=3;
    for(unsigned format=0;format<2;format++)for(unsigned strip=0;strip<2;strip++){
        indexed.index_format=format?42:57;indexed.draw.topology=strip?5:4;
        indexed.base_vertex=format?4:-3;
        draw[768]=0xdeadbeef;
        assert(!osvgpu_indexed_draw_prepare(&indexed,sizeof(indexed),texture_alloc,6,
            0xa00000,&prepared_pools,draw,768,&words,&reason));
        assert(words==740 && draw[768]==0xdeadbeef);
        unsigned seen=0;
        for(size_t pos=0;pos<words;){
            uint32_t h=draw[pos++],method=(h&0x1fff)*4,n=(h>>16)&0x1fff;
        if(immediate_binding(h))continue;
            assert(pos+n<=words);
            if(method==0x17c8){assert(n==2 && draw[pos]==0 && draw[pos+1]==0x130004);seen|=1;}
            if(method==0x0238){assert(n==2 && draw[pos]==0 && draw[pos+1]==92);seen|=2;}
            if(method==0x17d8){assert(n==1 && draw[pos]==(format?2u:1u));seen|=4;}
            if(method==0x1434){assert(n==2 && draw[pos]==(uint32_t)indexed.base_vertex && draw[pos+1]==0);seen|=8;}
            if(method==0x1118){assert(n==1 && draw[pos]==0);seen|=16;}
            if(method==0x1644){assert(n==2 && draw[pos]==strip && draw[pos+1]==(format?UINT32_MAX:0xffff));seen|=32;}
            if(method==0x0268){assert(n==2 && draw[pos]==2 && draw[pos+1]==3 && pos+n==words);seen|=64;}
            assert(method!=0x0270);pos+=n;
        }
        assert(seen==127);
    }
    memcpy(saved_draw,draw,sizeof(draw));old_pools=prepared_pools;
    assert(osvgpu_indexed_draw_prepare(&indexed,sizeof(indexed),texture_alloc,6,
        0xa00000,&prepared_pools,draw,767,&words,&reason)==-1 && words==0);
    assert(!memcmp(saved_draw,draw,sizeof(draw)) && !memcmp(&old_pools,&prepared_pools,sizeof(old_pools)));
    indexed.index_offset=3;
    assert(osvgpu_indexed_draw_validate(&indexed,sizeof(indexed),texture_alloc,6,&reason)==-1 && reason==12);
    indexed.index_offset=4;indexed.draw.first=UINT32_MAX;
    assert(osvgpu_indexed_draw_validate(&indexed,sizeof(indexed),texture_alloc,6,&reason)==-1 && reason==12);
    indexed.draw.first=2;indexed.index_format=28;
    assert(osvgpu_indexed_draw_validate(&indexed,sizeof(indexed),texture_alloc,6,&reason)==-1);
    indexed.index_format=42;indexed.index_allocation=6;
    assert(osvgpu_indexed_draw_validate(&indexed,sizeof(indexed),texture_alloc,6,&reason)==-1);
    indexed.index_allocation=3;
    assert(osvgpu_indexed_draw_prepare(&indexed,sizeof(indexed)-1,texture_alloc,6,
        0xa00000,&prepared_pools,draw,768,&words,&reason)==-1 && words==0);
    assert(!memcmp(saved_draw,draw,sizeof(draw)));
    assert(!osvgpu_encode_c997_draw(&d,texture_alloc,6,draw,768,&words));
    unsigned reset=0;
    for(size_t pos=0;pos<words;){
        uint32_t h=draw[pos++],method=(h&0x1fff)*4,n=(h>>16)&0x1fff;
        if(immediate_binding(h))continue;
        if(method==0x1644 || method==0x1434){assert(n==2 && draw[pos]==0 && draw[pos+1]==0);reset++;}
        pos+=n;
    }
    assert(reset==2);

    /* Full 64KiB CB and aligned subrange fit; overflow/oversize do not. */
    cb_alloc[4].width=cb_alloc[4].pitch=65536;cb_alloc[4].bytes=65536;
    for(unsigned stage=0;stage<2;stage++)for(unsigned slot=0;slot<14;slot++)
        d.cbufs[stage][slot].bytes=65536;
    assert(osvgpu_draw_validate(&d,cb_alloc,5,&reason)==0);
    d.cbufs[0][0].offset=256;d.cbufs[0][0].bytes=65280;
    assert(osvgpu_draw_validate(&d,cb_alloc,5,&reason)==0);
    d.cbufs[0][0].bytes=65536;
    assert(osvgpu_draw_validate(&d,cb_alloc,5,&reason)==-1 && reason==9);
    assert(osvgpu_draw_validate(NULL,a,4,NULL)==OSVGPU_DRAW_INVALID);
    /* Full28-CB indexed+texture stream, now including all blend state. */
    indexed.draw.blend=(struct osvgpu_draw_blend){1,10,1,2,6,1,20,21,{0x3f000000,0x3f800000,0x3e800000,0}};
    indexed.draw.topology=4;indexed.index_format=57;indexed.base_vertex=0;
    indexed.index_allocation=3;indexed.index_offset=4;indexed.draw.first=2;indexed.draw.count=3;
    indexed.textures.allocations[1][3]=5;
    for(unsigned i=0;i<769;i++)draw[i]=0xdeadbeef;
    assert(!osvgpu_indexed_draw_prepare(&indexed,sizeof(indexed),texture_alloc,6,
        0xa00000,&prepared_pools,draw,768,&words,&reason));
    assert(words==755 && draw[755]==0xdeadbeef && draw[768]==0xdeadbeef);
    unsigned blend_seen=0,bindings=0;
    for(size_t pos=0;pos<words;){
        uint32_t h=draw[pos++],method=(h&0xfff)*4,n=(h>>16)&0x1fff;
        if(immediate_binding(h)){++bindings;continue;}
        assert((h>>29)==1 && pos+n<=words);
        if(method==0x1a00){assert(n==1 && draw[pos]==0x1010);blend_seen|=1;}
        if(method==0x1360){assert(n==1 && draw[pos]==1);blend_seen|=2;}
        if(method==0x12e4){assert(n==1 && draw[pos]==1);blend_seen|=4;}
        if(method==0x131c){assert(n==4 && !memcmp(draw+pos,indexed.draw.blend.constant,16));blend_seen|=8;}
        if(method==0x1e00){const uint32_t expected[]={1,1,2,6,1,0xc003,0xc004};assert(n==7 && !memcmp(draw+pos,expected,sizeof(expected)));blend_seen|=16;}
        pos+=n;
    }
    assert(blend_seen==31 && bindings==28);
    struct osvgpu_draw_allocation depth_alloc[7];
    memcpy(depth_alloc,texture_alloc,sizeof(texture_alloc));
    depth_alloc[6]=(struct osvgpu_draw_allocation){
        0xb00000,4096,OSVGPU_UMD_RESOURCE_DEPTH,32,16,128,OSVGPU_DXGI_FORMAT_D32_FLOAT};
    indexed.draw.depth_control=7|(2u<<OSVGPU_DRAW_DEPTH_COMPARE_SHIFT)|OSVGPU_DRAW_DEPTH_WRITE;
    draw[768]=0xdeadbeef;
    assert(osvgpu_indexed_draw_prepare(&indexed,sizeof(indexed),depth_alloc,7,
        0xa00000,&prepared_pools,draw,768,&words,&reason)==OSVGPU_DRAW_UNSUPPORTED);
    assert(reason==13 && !words && draw[768]==0xdeadbeef);
    depth_alloc[0].flags=OSVGPU_UMD_RESOURCE_TILED_MIPS|(1u<<OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    assert(!osvgpu_indexed_draw_prepare(&indexed,sizeof(indexed),depth_alloc,7,
        0xa00000,&prepared_pools,draw,768,&words,&reason));
    assert(words<=768 && draw[768]==0xdeadbeef);
    unsigned tiled_methods=0;
    for(size_t pos=0;pos<words;){
        uint32_t header=draw[pos++],method=(header&0x1fff)*4;
        if((header>>29)==4)continue;
        uint32_t count=(header>>16)&0x1fff;
        assert(pos+count<=words);
        if(method==0x0808){assert(count==2 && draw[pos]==32);tiled_methods|=1;}
        if(method==0x0810){assert(count==2 && draw[pos+1]==0);tiled_methods|=2;}
        if(method==0x0818){assert(count==3 && draw[pos+1]==512);tiled_methods|=4;}
        pos+=count;
    }
    assert(tiled_methods==7);
    depth_alloc[6].format=OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT;
    indexed.draw.depth_control|=OSVGPU_DRAW_STENCIL_ENABLE;
    indexed.draw.stencil=(struct osvgpu_stencil_state){{1,2,3,4},{5,6,7,8},0x87,0xb4,0x52,0};
    assert(!osvgpu_indexed_draw_prepare(&indexed,sizeof(indexed),depth_alloc,7,
        0xa00000,&prepared_pools,draw,768,&words,&reason));
    assert(words<=768 && draw[768]==0xdeadbeef);
    indexed.draw.depth_bias=0x40000000; /* 2 depth units */
    indexed.draw.slope_scaled_depth_bias=0x3f800000;
    indexed.draw.depth_bias_clamp=0xbd800000;
    assert(!osvgpu_indexed_draw_prepare(&indexed,sizeof(indexed),depth_alloc,7,
        0xa00000,&prepared_pools,draw,768,&words,&reason));
    assert(words<=768 && draw[768]==0xdeadbeef);
    unsigned bias_seen=0;
    for(size_t pos=0;pos<words;){
        const uint32_t header=draw[pos++],method=(header&0x1fff)*4;
        if((header>>29)==4){
            if(method==0x1110 && ((header>>16)&0x1fff)==1)bias_seen|=1;
            if(method==0x0dc4 && ((header>>16)&0x1fff)==1)bias_seen|=2;
            if(method==0x0dc8 && ((header>>16)&0x1fff)==1)bias_seen|=4;
            continue;
        }
        const uint32_t count=(header>>16)&0x1fff;
        assert(pos+count<=words);
        if(method==0x156c && count==1 && draw[pos]==0x3f800000)bias_seen|=8;
        if(method==0x15bc && count==1 && draw[pos]==0x40000000)bias_seen|=16;
        if(method==0x187c && count==1 && draw[pos]==0xbd800000)bias_seen|=32;
        pos+=count;
    }
    assert(bias_seen==63);
    indexed.draw.depth_bias_clamp=0x7f800000;
    assert(osvgpu_indexed_draw_prepare(&indexed,sizeof(indexed),depth_alloc,7,
        0xa00000,&prepared_pools,draw,768,&words,&reason)==OSVGPU_DRAW_INVALID);
    indexed.draw.depth_bias=0;
    indexed.draw.slope_scaled_depth_bias=0;
    indexed.draw.depth_bias_clamp=0;
    indexed.draw.depth_control=7|OSVGPU_DRAW_STENCIL_ENABLE;
    assert(!osvgpu_indexed_draw_prepare(&indexed,sizeof(indexed),depth_alloc,7,
        0xa00000,&prepared_pools,draw,768,&words,&reason));
    assert(words<=768 && draw[768]==0xdeadbeef);
    indexed.draw.stencil.reserved=1;
    assert(osvgpu_indexed_draw_prepare(&indexed,sizeof(indexed),depth_alloc,7,
        0xa00000,&prepared_pools,draw,768,&words,&reason)==-1 && reason==13 && !words);
    memset(&indexed.draw.stencil,0,sizeof(indexed.draw.stencil));
    indexed.draw.depth_control=7|(2u<<OSVGPU_DRAW_DEPTH_COMPARE_SHIFT)|OSVGPU_DRAW_DEPTH_WRITE;
    depth_alloc[6].bytes--;
    assert(osvgpu_indexed_draw_prepare(&indexed,sizeof(indexed),depth_alloc,7,
        0xa00000,&prepared_pools,draw,768,&words,&reason)==-1 && reason==13 && !words);
    indexed.draw.depth_control=0;
    struct osvgpu_draw_blend blend=indexed.draw.blend;
    for(unsigned factor=0;factor<24;factor++) {
        blend.color_src=factor;
        assert(osvgpu_blend_valid(&blend)==((factor>=1 && factor<=11)||(factor>=14 && factor<=21)));
    }
    /* The second-source factors reach the class as their Direct3D values. */
    {
        const struct osvgpu_draw_blend second={.enable=1,.write_mask=15,.color_op=1,
            .color_src=16,.color_dst=17,.alpha_op=1,.alpha_src=18,.alpha_dst=19};
        uint32_t equation[OSVGPU_C997_BLEND_EQUATION_DWORDS];
        size_t written=0;
        assert(!osvgpu_encode_c997_blend_equation(0,&second,equation,
            OSVGPU_C997_BLEND_EQUATION_DWORDS,&written) && written==8);
        assert(equation[3]==0x10 && equation[4]==0x11 && equation[6]==0x12 && equation[7]==0x13);
    }
    blend=indexed.draw.blend;
    for(unsigned op=0;op<7;op++){blend.alpha_op=op;assert(osvgpu_blend_valid(&blend)==(op>=1 && op<=5));}
    blend=indexed.draw.blend;blend.constant[0]=0x7fc00000;assert(!osvgpu_blend_valid(&blend));
    blend=indexed.draw.blend;blend.write_mask=16;assert(!osvgpu_blend_valid(&blend));
    indexed.draw.blend=blend;
    memcpy(saved_draw,draw,sizeof(draw));
    assert(osvgpu_indexed_draw_prepare(&indexed,sizeof(indexed),texture_alloc,6,
        0xa00000,&prepared_pools,draw,768,&words,&reason)==-1 && reason==12 && !words);
    assert(!memcmp(saved_draw,draw,sizeof(draw)));
    puts("draw allocation/state/range validation ok");return 0;
}
