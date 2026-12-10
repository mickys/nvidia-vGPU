// SPDX-License-Identifier: MIT
#include <windows.h>
#include <d3d9.h>
#include <d3dumddi.h>
#include <stdio.h>

#define REQUIRE(call) do { if (!(call)) { puts(#call); return 1; } } while (0)

/* The context replay supplies three vertices and a clipped viewport. */
int check_index_callback(HANDLE device, const D3DDDI_DEVICEFUNCS *funcs)
{
    D3DDDIARG_DRAWINDEXEDPRIMITIVE draw = {.PrimitiveType = D3DPT_TRIANGLELIST,
        .NumVertices = 3, .PrimitiveCount = 1};
    WORD words[] = {0, 1, 2};
    D3DDDI_SURFACEINFO surface = {.Width = sizeof(words), .Height = 1,
        .SysMemPitch = sizeof(words), .pSysMem = words};
    D3DDDIARG_CREATERESOURCE2 buffer = {.Format = D3DDDIFMT_INDEX16,
        .Pool = D3DDDIPOOL_SYSTEMMEM, .pSurfList = &surface, .SurfCount = 1,
        .Flags = {.IndexBuffer = 1}, .hResource = &surface};
    REQUIRE(funcs->pfnCreateResource2(device, &buffer) == S_OK);
    D3DDDIARG_SETINDICES bind = {.hIndexBuffer = buffer.hResource, .Stride = 2};
    REQUIRE(funcs->pfnSetIndices(device, &bind) == S_OK);
    REQUIRE(funcs->pfnDrawIndexedPrimitive(device, &draw) == S_OK);
    bind.Stride = 4;
    REQUIRE(funcs->pfnSetIndices(device, &bind) == E_INVALIDARG);
    draw.StartIndex = 1;
    REQUIRE(funcs->pfnDrawIndexedPrimitive(device, &draw) == E_INVALIDARG);
    REQUIRE(funcs->pfnDestroyResource(device, buffer.hResource) == S_OK);
    REQUIRE(funcs->pfnDrawIndexedPrimitive(device, &draw) == E_INVALIDARG);
    puts("d3d9-set-indices PASS");
    return 0;
}
