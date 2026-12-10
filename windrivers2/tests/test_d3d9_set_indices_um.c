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
    UINT indices[] = {0, 1, 2};
    REQUIRE(funcs->pfnSetIndicesUm(device, sizeof(UINT), indices) == S_OK);
    REQUIRE(funcs->pfnSetIndicesUm(device, 3, indices) == E_INVALIDARG);
    REQUIRE(funcs->pfnDrawIndexedPrimitive(device, &draw) == S_OK);
    const D3DDDIARG_SETINDICES clear = {0};
    REQUIRE(funcs->pfnSetIndices(device, &clear) == S_OK);
    REQUIRE(funcs->pfnDrawIndexedPrimitive(device, &draw) == E_INVALIDARG);
    puts("d3d9-set-indices-um PASS");
    return 0;
}
