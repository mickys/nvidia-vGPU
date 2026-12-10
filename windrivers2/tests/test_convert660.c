/* Offscreen software GL ES 3 executes both fragment expressions shared with HLSL.
 * Use the runtime EGL/GLES ABI so the host suite needs no window or SDK headers. */
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "osvgpu/draw.h"
#include "osvgpu/plane_views.h"
#include "osvgpu/texture.h"
#include "convert660_shader.h"
#if CONVERT660_GL
extern void *eglGetPlatformDisplay(unsigned,void *,const intptr_t *);
extern unsigned eglInitialize(void *,int *,int *), eglBindAPI(unsigned);
extern unsigned eglChooseConfig(void *,const int *,void **,int,int *);
extern void *eglCreateContext(void *,void *,void *,const int *);
extern unsigned eglMakeCurrent(void *,void *,void *,void *);
extern unsigned eglDestroyContext(void *,void *),eglTerminate(void *);
extern unsigned glCreateShader(unsigned),glCreateProgram(void),glGetError(void);
extern void glShaderSource(unsigned,int,const char *const*,const int *),glCompileShader(unsigned);
extern void glGetShaderiv(unsigned,unsigned,int *),glGetShaderInfoLog(unsigned,int,int *,char *);
extern void glAttachShader(unsigned,unsigned),glLinkProgram(unsigned),glGetProgramiv(unsigned,unsigned,int *);
extern void glUseProgram(unsigned),glGenTextures(int,unsigned *),glBindTexture(unsigned,unsigned);
extern void glTexParameteri(unsigned,unsigned,int),glTexImage2D(unsigned,int,int,int,int,int,unsigned,unsigned,const void *);
extern void glGenFramebuffers(int,unsigned *),glBindFramebuffer(unsigned,unsigned);
extern void glFramebufferTexture2D(unsigned,unsigned,unsigned,unsigned,int);
extern unsigned glCheckFramebufferStatus(unsigned);
extern void glViewport(int,int,int,int),glDrawArrays(unsigned,int,int);
extern void glReadPixels(int,int,int,int,unsigned,unsigned,void *);
extern void glDeleteProgram(unsigned),glDeleteShader(unsigned);
enum { Tex=0x0de1, Fbo=0x8d40, RGBA=0x1908, Byte=0x1401 };
static unsigned shader(unsigned stage,const char *src)
{
    unsigned obj=glCreateShader(stage);
    glShaderSource(obj,1,&src,NULL);glCompileShader(obj);
    int ok=0;glGetShaderiv(obj,0x8b81,&ok);
    if (!ok) {char log[2048];glGetShaderInfoLog(obj,sizeof(log),NULL,log);puts(log);abort();}
    return obj;
}
#define FRAG "#version 300 es\nprecision highp float;uniform highp sampler2D image;in highp vec2 uv;" \
    "const highp float dx=1.0/32.0;\n#define float3 vec3\n#define float2 vec2\n" \
    "#define TEX(p) texture(image,p).rgb\n" CONVERT660_SHADER
static const unsigned char colors[4][3]={{255,0,0},{0,255,0},{0,0,255},{255,255,255}};
static int bar(int x,int y) {return ((x<0?0:x)/8+(y>=8))%4;}
static int reference(int x,int y,int c)
{
    double rgb[3]={0};
    for(int dx=(c?-1:0);dx<=(c?1:0);++dx) for(int dy=0;dy<=(c?1:0);++dy) {
        const double weight=c ? (dx==0?.25:.125) : 1;
        for(int k=0;k<3;++k) rgb[k]+=weight*colors[bar(x+dx,y+dy)][k]/255.;
    }
    const double l=.2126*rgb[0]+.7152*rgb[1]+.0722*rgb[2];
    return (int)lround(c==0?16+219*l:c==1?128+112*(rgb[2]-l)/.9278:128+112*(rgb[0]-l)/.7874);
}
static void draw(unsigned vs,unsigned input,unsigned output,int plane)
{
    const char *src=plane?FRAG "layout(location=0) out vec2 o;void main(){o=uvcode(uv);}":
        FRAG "layout(location=0) out float o;void main(){o=ycode(uv);}";
    unsigned ps=shader(0x8b30,src), program=glCreateProgram();
    glAttachShader(program,vs);glAttachShader(program,ps);glLinkProgram(program);
    int ok=0;glGetProgramiv(program,0x8b82,&ok);assert(ok);glUseProgram(program);
    int w=32>>plane,h=16>>plane;
    glBindTexture(Tex,output);
    glTexImage2D(Tex,0,plane?0x822b:0x8229,w,h,0,plane?0x8227:0x1903,Byte,NULL);
    glFramebufferTexture2D(Fbo,0x8ce0,Tex,output,0);
    assert(glCheckFramebufferStatus(Fbo)==0x8cd5);
    glBindTexture(Tex,input);glViewport(0,0,w,h);glDrawArrays(4,0,3);
    unsigned char result[32*16*4];glReadPixels(0,0,w,h,RGBA,Byte,result);
    assert(glGetError()==0);
    for(int y=0;y<h;++y) for(int x=0;x<w;++x) for(int k=0;k<=plane;++k) {
        int want=reference(x<<plane,y<<plane,plane+k),got=result[(y*w+x)*4+k];
        if (abs(want-got)>1) {fprintf(stderr,"plane %d (%d,%d) channel %d got %d expected %d\n",plane,x,y,k,got,want);abort();}
    }
    glDeleteProgram(program);glDeleteShader(ps);
}
#endif
/* Inspect the native target packet independently of the GL reference renderer. */
static void target_packet(unsigned parent, unsigned format, unsigned selector)
{
    struct osvgpu_plane_span p;
    assert(osvgpu_plane_span(parent,format,1920,1080,&p));
    struct osvgpu_draw_allocation a[] = {
        {0x1000000,p.total,0,1920,1080,p.pitch,parent},
        {0x100000,4096,1,240,1,240,0}, {0x110000,4096,1,384,1,384,0},
    };
    struct osvgpu_draw_allocation invalid = a[0];
    assert(!osvgpu_draw_plane_view(&invalid,28));
    assert(invalid.gpu_va==a[0].gpu_va && invalid.format==a[0].format);
    if (osvgpu_planar(parent)) {
        const struct osvgpu_buffer_view view={format,0,0};
        uint32_t tic[8];
        assert(!osvgpu_resource_view_header(&a[0],&view,tic));
        assert(tic[1]==a[0].gpu_va+p.offset && (tic[4]&0xffffu)==p.width-1);
        assert((tic[5]&0xffffu)==p.height-1);
    }
    assert(osvgpu_draw_plane_view(&a[0],format));
    assert(a[0].gpu_va==0x1000000+p.offset && a[0].bytes==p.bytes);
    struct osvgpu_wddm_draw d={.magic=OSVGPU_WDDM_COMMAND_MAGIC,.version=OSVGPU_WDDM_COMMAND_VERSION,
        .size=sizeof(d),.operation=OSVGPU_WDDM_COMMAND_DRAW,.vs=1,.ps=2,.vs_bytes=112,.ps_bytes=256,
        .vs_gprs=24,.ps_gprs=24,.blend={.write_mask=15},.width=p.width,.height=p.height,
        .pitch=p.pitch,.format=format,.topology=4,.count=3,.instances=1,.depth_max=0x3f800000};
    uint32_t rt[OSVGPU_C997_TARGET_STATE_DWORDS];
    size_t written=0;
    assert(!osvgpu_encode_c997_target_state(&d,a,3,rt,sizeof(rt)/sizeof(*rt),&written));
    assert(written==39 && rt[4]==a[0].gpu_va && rt[6]==p.pitch && rt[7]==p.height);
    assert(rt[9]==selector && rt[10]==0x1000);
}
int main(void)
{
    target_packet(103,61,0xf3); target_packet(103,49,0xea);
    target_packet(104,56,0xee); target_packet(104,35,0xda);
    target_packet(100,30,0xd9); target_packet(101,25,0xd2); target_packet(57,57,0xf1);
    for(unsigned format=103;format<=104;++format) {
        struct osvgpu_plane_span y,uv;
        assert(osvgpu_plane_span(format,format==103?61:56,1920,1080,&y));
        assert(osvgpu_plane_span(format,format==103?49:35,1920,1080,&uv));
        assert(y.pitch==uv.pitch && uv.offset==1080*y.pitch && uv.width==960 && uv.height==540);
        assert(!(uv.offset%4096) && uv.total==y.total && uv.bytes+y.bytes==uv.total);
        assert(!osvgpu_plane_span(format,28,1920,1080,&uv));
        assert(!osvgpu_plane_span(format,49,1919,1080,&uv));
    }
#if CONVERT660_GL
    void *display=eglGetPlatformDisplay(0x31dd,NULL,NULL),*cfg=NULL;
    int count=0;assert(display && eglInitialize(display,NULL,NULL) && eglBindAPI(0x30a0));
    const int config[]={0x3040,0x40,0x3033,1,0x3038},attrs[]={0x3098,3,0x3038};
    assert(eglChooseConfig(display,config,&cfg,1,&count) && count==1);
    void *ctx=eglCreateContext(display,cfg,NULL,attrs);
    assert(ctx && eglMakeCurrent(display,NULL,NULL,ctx));
    unsigned vs=shader(0x8b31,"#version 300 es\nout highp vec2 uv;void main(){"
        "uv=vec2(gl_VertexID==1?2.:0.,gl_VertexID==2?2.:0.);gl_Position=vec4(uv*2.-1.,0.,1.);}");
    unsigned tex[3],fb;glGenTextures(3,tex);glBindTexture(Tex,tex[0]);
    unsigned char pixels[32*16*4];
    for(int y=0;y<16;++y) for(int x=0;x<32;++x) for(int k=0;k<4;++k)
        pixels[(32*y+x)*4+k]=k==3?255:colors[bar(x,y)][k];
    glTexImage2D(Tex,0,0x8058,32,16,0,RGBA,Byte,pixels);
    glTexParameteri(Tex,0x2801,0x2601);glTexParameteri(Tex,0x2800,0x2601);
    glTexParameteri(Tex,0x2802,0x812f);glTexParameteri(Tex,0x2803,0x812f);
    glGenFramebuffers(1,&fb);glBindFramebuffer(Fbo,fb);
    draw(vs,tex[0],tex[1],0);draw(vs,tex[0],tex[2],1);glDeleteShader(vs);
    eglMakeCurrent(display,NULL,NULL,NULL);eglDestroyContext(display,ctx);eglTerminate(display);
    puts("convert660 shader colour bars passed");
#else
    puts("SKIP convert660 shader colour bars: EGL/GLES link libraries unavailable");
#endif
    puts("convert660 plane layouts and target packets passed");
    return 0;
}
