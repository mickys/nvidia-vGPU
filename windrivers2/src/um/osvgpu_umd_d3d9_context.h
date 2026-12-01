#ifndef OSVGPU_UMD_D3D9_CONTEXT_H
#define OSVGPU_UMD_D3D9_CONTEXT_H

#include <d3dumddi.h>

/* timestamps: the miniport takes OSVGPU_WDDM_COMMAND_TIMESTAMP. occlusion: it
 * takes OSVGPU_WDDM_COMMAND_COUNTED_DRAW. level_views: a textured draw may name
 * a smaller level of a linear chain (OSVGPU_TEXTURE_LINEAR_LEVEL_VIEW).
 * mip_copies: it takes the level copy and the one that names a source level,
 * which a mip-filtered draw of a chain needs. */
HRESULT osvgpu_d3d9_create_device_state(D3DDDIARG_CREATEDEVICE *args, BOOL timestamps,
                                        BOOL occlusion, BOOL level_views, BOOL mip_copies);

#if OSVGPU_DDI_TRACE
/* One line in the process's trace log (osvgpu_umd_stub.c). */
void osvgpu_d3d9_trace(const char *label, const UINT *words, UINT count);
#define OSVGPU_D3D9_TRACE(label, ...) do { \
    const UINT words_[] = {__VA_ARGS__}; \
    osvgpu_d3d9_trace(label, words_, (UINT)(sizeof(words_) / sizeof(words_[0]))); \
} while (0)
#else
#define OSVGPU_D3D9_TRACE(label, ...) ((void)0)
#endif

#endif
