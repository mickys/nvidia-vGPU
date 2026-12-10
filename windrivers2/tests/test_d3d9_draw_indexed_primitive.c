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
    WORD indices[] = {500, 1, 2, 3};
    REQUIRE(funcs->pfnSetIndicesUm(device, sizeof(WORD), indices) == S_OK);
    draw.BaseVertexIndex = -1;
    draw.StartIndex = 1;
    draw.MinIndex = 1;
    REQUIRE(funcs->pfnDrawIndexedPrimitive(device, &draw) == S_OK);
    draw.StartIndex = 0;
    REQUIRE(funcs->pfnDrawIndexedPrimitive(device, &draw) == E_INVALIDARG);
    const D3DDDIARG_SETINDICES clear = {0};
    REQUIRE(funcs->pfnSetIndices(device, &clear) == S_OK);
    puts("d3d9-draw-indexed-primitive PASS");
    return 0;
}
