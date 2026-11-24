#ifndef OSVGPU_WGL_BOUNDARY_H
#define OSVGPU_WGL_BOUNDARY_H

#include <stdbool.h>
#include <string.h>

enum wgl_choice { WGL_CHOOSE, WGL_ICD, WGL_SOFTWARE };

static inline bool wgl_candidate(enum wgl_choice choice, bool window_rgba,
                                 bool double_buffer, bool generic, bool accelerated)
{
    if (!window_rgba || accelerated)
        return false;
    return choice == WGL_SOFTWARE ? generic && !double_buffer :
           choice == WGL_ICD && !generic && double_buffer;
}

static inline const char *wgl_dispatch(bool generic, bool accelerated,
                                       const char *renderer, bool osvgpu_image)
{
    if (!renderer)
        return "missing";
    if (generic && !accelerated && strcmp(renderer, "GDI Generic") == 0)
        return "software";
    if (!generic && !accelerated && osvgpu_image &&
        strcmp(renderer, "OSVGPU hardware ICD (D3D11 triangle)") == 0)
        return "osvgpu";
    return "other";
}

#endif
