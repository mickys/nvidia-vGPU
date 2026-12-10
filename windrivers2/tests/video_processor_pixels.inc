/* Reference limited BT.709 values for full red, green, blue and white.
 * The layout deliberately has padding on every plane. */
#include "osvgpu/video_blit.h"
static void test_processor_pixels(void)
{
    static const uint8_t rgb[][3]={{255,0,0},{0,255,0},{0,0,255},{255,255,255}};
    static const int yuv[][3]={{63,102,240},{173,42,26},{32,240,118},{235,128,128}};
    uint8_t bars[16*16*4], nv12[24*20], scaled[8*8*4];
    memset(nv12,0xa5,sizeof(nv12));
    for (int y=0;y<16;++y) for(int x=0;x<16;++x) {
        uint8_t *p=bars+4*(16*y+x);
        for(int c=0;c<3;++c) p[c]=rgb[x/4][2-c];
        p[3]=255;
    }
    struct vp_rect full={0,0,16,16},small={0,0,8,8};
    struct vp_image in={bars,16,16,64,VP_BGRA},out={nv12,16,16,20,VP_NV12};
    struct vp_space from={0},to={.bt709=1};
    vp_blit(in,out,full,full,full,(struct vp_rgb){0},from,to);
    for(int y=0;y<24;++y) for(int x=0;x<20;++x) {
        int expected=x>=16?0xa5:yuv[x/4][y<16?0:1+x%2];
        assert(abs(nv12[20*y+x]-expected)<= (x>=16?0:1));
    }
    out=(struct vp_image){scaled,8,8,32,VP_BGRA};
    vp_blit(in,out,full,small,small,(struct vp_rgb){0},from,from);
    for(int y=0;y<8;++y) for(int x=0;x<8;++x)
        assert(!memcmp(scaled+4*(8*y+x),bars+4*(16*(2*y+1)+2*x+1),4));
    puts("RESULT vidproc BT709-limited and scaled BGRA PASS");
}
