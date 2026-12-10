// SPDX-License-Identifier: MIT
#pragma once
#include <windows.h>
#include <dxgi.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <vector>
using Microsoft::WRL::ComPtr;
enum Case { Clear, Solid, Colors, Indexed, Depth, Alpha, Add, Scissor, Viewport,
    CullFront, CullBack, Wire, Point, Bilinear, Wrap, Clamp, Mirror, Mip, Constants,
    Instancing, MRT, CopyBox, UpdateBox, Dynamic, Pitch, Array, Cube, BGRA, SRGB,
    Half, Float, MSAA, Generate, SO, Occlusion, Predicate, Bias, Stencil, Coverage, Integer, GS };
struct Spec { Case id; const char *name; int tolerance; };
constexpr Spec cases[] = {
    {Clear,"clear",0},{Solid,"solid-triangle",0},{Colors,"vertex-colours",1},
    {Indexed,"indexed-quad",0},{Depth,"depth-less-clear",0},{Alpha,"src-alpha",1},
    {Add,"additive",1},{Scissor,"scissor",0},{Viewport,"viewport-offset",0},
    {CullFront,"cull-front",0},{CullBack,"cull-back",0},{Wire,"wireframe",0},
    {Point,"point-2x2",0},{Bilinear,"bilinear",2},{Wrap,"wrap",0},{Clamp,"clamp",0},
    {Mirror,"mirror",0},{Mip,"explicit-lod",0},{Constants,"constant-buffers",0},
    {Instancing,"instancing",0},{MRT,"two-render-targets",0},{CopyBox,"copy-box",0},
    {UpdateBox,"update-box",0},{Dynamic,"dynamic-buffer",0},{Pitch,"staging-pitch",0},
    {Array,"texture-array",0},{Cube,"cube-map",0},{BGRA,"bgra-target",0},
    {SRGB,"srgb-target",1},{Half,"r16f-target",1},{Float,"r32f-target",1},
    {MSAA,"msaa4-resolve",1},{Generate,"generate-mips",1},{SO,"stream-output-drawauto",1},
    {Occlusion,"occlusion-query",0},{Predicate,"predication",0},{Bias,"depth-bias",0},
    {Stencil,"stencil-ops",0},{Coverage,"alpha-to-coverage",1},{Integer,"integer-load",0},
    {GS,"geometry-pass",1}
};
constexpr unsigned side=256;
using Image=std::vector<uint8_t>;
struct Frame { std::vector<Image> images; UINT64 samples=0; };
struct Unsupported : std::runtime_error { using std::runtime_error::runtime_error; };
inline void checked(HRESULT hr,const char* operation) {
    if(FAILED(hr)) {
        char msg[256]; snprintf(msg,sizeof(msg),"%s hr=0x%08lx",operation,(unsigned long)hr);
        throw std::runtime_error(msg);
    }
}
#define CHECK(call) checked((call),#call)
ComPtr<IDXGIAdapter> adapter();
Frame scene11(Case id,bool warp);
Frame scene10(Case id,bool warp);

// A shifted texel or a missing RowPitch increment must change the bytes.
inline uint32_t pitchPixel(unsigned x,unsigned y) {
    return 0xff000000u | (x<<16) | (y<<8) | (x^y);
}
