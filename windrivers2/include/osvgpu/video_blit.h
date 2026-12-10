/* SPDX-License-Identifier: MIT */
#pragma once
#include <stdint.h>
#include <stddef.h>

enum vp_format { VP_BGRA, VP_RGBA, VP_NV12 };
struct vp_image { uint8_t *data; int width, height; size_t pitch; enum vp_format format; };
struct vp_space { int bt709, rgb_limited, yuv_full; };
struct vp_rect { int left, top, right, bottom; };
struct vp_rgb { double r, g, b; };

static inline unsigned char vp_byte(double v)
{
    return !(v > 0) ? 0 : v >= 255 ? 255 : (unsigned char)(v + .5);
}

static inline struct vp_rgb vp_decode(double y, double u, double v, struct vp_space s)
{
    double kr = s.bt709 ? .2126 : .299, kb = s.bt709 ? .0722 : .114;
    y = (y - (s.yuv_full ? 0 : 16)) / (s.yuv_full ? 255 : 219);
    u = (u - 128) / (s.yuv_full ? 255 : 224);
    v = (v - 128) / (s.yuv_full ? 255 : 224);
    double r = y + 2 * (1 - kr) * v, b = y + 2 * (1 - kb) * u;
    return (struct vp_rgb){r, (y - kr*r - kb*b) / (1 - kr - kb), b};
}

static inline void vp_encode(struct vp_rgb c, struct vp_space s, double *y, double *u, double *v)
{
    double kr = s.bt709 ? .2126 : .299, kb = s.bt709 ? .0722 : .114;
    double luma = kr*c.r + (1-kr-kb)*c.g + kb*c.b;
    *y = (s.yuv_full ? 0 : 16) + luma*(s.yuv_full ? 255 : 219);
    *u = 128 + (c.b-luma)*(s.yuv_full ? 255 : 224)/(2*(1-kb));
    *v = 128 + (c.r-luma)*(s.yuv_full ? 255 : 224)/(2*(1-kr));
}

static inline struct vp_rgb vp_read(struct vp_image im, int x, int y, struct vp_space s)
{
    const uint8_t *p = im.data + im.pitch*(size_t)y;
    if (im.format == VP_NV12) {
        const uint8_t *uv = im.data + im.pitch*((size_t)im.height+y/2) + (x & ~1);
        return vp_decode(p[x],uv[0],uv[1],s);
    }
    p += 4*(size_t)x;
    int offset = s.rgb_limited ? 16 : 0;
    double scale = s.rgb_limited ? 219 : 255;
    return (struct vp_rgb){(p[im.format == VP_BGRA ? 2 : 0]-offset)/scale,
        (p[1]-offset)/scale,(p[im.format == VP_BGRA ? 0 : 2]-offset)/scale};
}

static inline int vp_inside(struct vp_rect r, int x, int y)
{
    return x >= r.left && x < r.right && y >= r.top && y < r.bottom;
}

/* Source rectangles have already been checked against the selected image.
 * Sample at destination pixel centres. Chroma uses the mean of four pixels. */
static inline void vp_blit(struct vp_image in, struct vp_image out, struct vp_rect src,
    struct vp_rect dst, struct vp_rect target, struct vp_rgb bg, struct vp_space from, struct vp_space to)
{
    int block = out.format == VP_NV12 ? 2 : 1;
    for (int by=0; by<out.height; by+=block) for (int bx=0; bx<out.width; bx+=block) {
        double us=0, vs=0;
        int covered=0;
        for (int j=0;j<block;++j) for (int i=0;i<block;++i) {
            int x=bx+i,y=by+j;
            if (!vp_inside(target,x,y)) continue;
            struct vp_rgb c=bg;
            if (in.data && vp_inside(dst,x,y)) {
                int sx=src.left+(int)(((2*((int64_t)x-dst.left)+1)*(src.right-src.left)) /
                    (2*((int64_t)dst.right-dst.left)));
                int sy=src.top+(int)(((2*((int64_t)y-dst.top)+1)*(src.bottom-src.top)) /
                    (2*((int64_t)dst.bottom-dst.top)));
                c=vp_read(in,sx,sy,from);
            }
            uint8_t *row=out.data+out.pitch*(size_t)y;
            if (block==2) {
                double luma,u,v;
                vp_encode(c,to,&luma,&u,&v);
                row[x]=vp_byte(luma); us+=u; vs+=v; ++covered;
            } else {
                double black=to.rgb_limited?16:0, scale=to.rgb_limited?219:255;
                row+=4*(size_t)x;
                row[0]=vp_byte(black+scale*c.b); row[1]=vp_byte(black+scale*c.g);
                row[2]=vp_byte(black+scale*c.r); row[3]=255;
            }
        }
        if (covered) {
            uint8_t *uv=out.data+out.pitch*((size_t)out.height+by/2)+bx;
            uv[0]=vp_byte((us+(4-covered)*uv[0])/4);
            uv[1]=vp_byte((vs+(4-covered)*uv[1])/4);
        }
    }
}
