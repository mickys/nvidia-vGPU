#include <assert.h>
#include "../src/um/osvgpu_wgl_boundary.h"

int main(void)
{
    assert(wgl_candidate(WGL_ICD, true, true, false, false));
    assert(!wgl_candidate(WGL_ICD, true, true, true, false));
    assert(!wgl_candidate(WGL_ICD, true, true, true, true));
    assert(!wgl_candidate(WGL_ICD, false, true, false, false));
    assert(!wgl_candidate(WGL_CHOOSE, true, true, false, false));
    assert(wgl_candidate(WGL_SOFTWARE, true, false, true, false));
    assert(!wgl_candidate(WGL_SOFTWARE, true, true, true, false));
    assert(!wgl_candidate(WGL_SOFTWARE, true, false, true, true));

    const char *osvgpu = "OSVGPU hardware ICD (D3D11 triangle)";
    assert(strcmp(wgl_dispatch(false, false, osvgpu, true), "osvgpu") == 0);
    assert(strcmp(wgl_dispatch(false, false, osvgpu, false), "other") == 0);
    assert(strcmp(wgl_dispatch(true, false, osvgpu, true), "other") == 0);
    assert(strcmp(wgl_dispatch(true, false, "GDI Generic", false), "software") == 0);
    assert(strcmp(wgl_dispatch(true, true, "GDI Generic", false), "other") == 0);
    assert(strcmp(wgl_dispatch(false, false, "GDI Generic", false), "other") == 0);
    assert(strcmp(wgl_dispatch(false, false, NULL, false), "missing") == 0);
}
