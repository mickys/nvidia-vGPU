#ifndef OSVGPU_WGL_CONTEXT_H
#define OSVGPU_WGL_CONTEXT_H

/* WGL_ARB_create_context tokens plus the standard profile token, accepted
 * for validation even when no standard profile context can be created. */
enum osvgpu_wgl_context_attribute {
    OSWGL_MAJOR = 0x2091, OSWGL_MINOR = 0x2092, OSWGL_LAYER = 0x2093,
    OSWGL_FLAGS = 0x2094, OSWGL_PROFILE = 0x9126
};
enum osvgpu_wgl_context_choice {
    OSWGL_LEGACY, OSWGL_CORE, OSWGL_CORE_FORWARD, OSWGL_CORE_DEBUG, OSWGL_CORE_FORWARD_DEBUG,
    OSWGL_BAD_VERSION, OSWGL_BAD_PROFILE, OSWGL_BAD_PARAMETER, OSWGL_BAD_PIXEL_FORMAT
};
enum osvgpu_wgl_context_flags {
    OSWGL_DEBUG = 1, OSWGL_FORWARD = 2,
};

static inline enum osvgpu_wgl_context_choice osvgpu_choose_context(const int *attributes)
{
    enum { core_profile = 1, compatibility_profile = 2 };
    int major = 1, minor = 0, profile = core_profile, flags = 0, layer = 0;
    for (const int *p = attributes; p && *p; p += 2) {
        switch (*p) {
        case OSWGL_MAJOR: major = p[1]; break;
        case OSWGL_MINOR: minor = p[1]; break;
        case OSWGL_PROFILE: profile = p[1]; break;
        case OSWGL_FLAGS: flags = p[1]; break;
        case OSWGL_LAYER: layer = p[1]; break;
        default: return OSWGL_BAD_PARAMETER;
        }
    }
    if (flags & ~(OSWGL_DEBUG | OSWGL_FORWARD)) return OSWGL_BAD_PARAMETER;
    const int has_profile = major > 3 || (major == 3 && minor >= 2);
    if (has_profile && profile != core_profile && profile != compatibility_profile)
        return OSWGL_BAD_PROFILE;
    if (major != 1 || minor < 0 || minor > 1 || (flags & OSWGL_FORWARD)) return OSWGL_BAD_VERSION;
    if (layer || (flags & OSWGL_DEBUG)) return OSWGL_BAD_PIXEL_FORMAT;
    return OSWGL_LEGACY;
}

/* Private opt-in to a partial modern dispatch table. This is intentionally
 * independent of minimum-version semantics in wglCreateContextAttribsARB. */
static inline enum osvgpu_wgl_context_choice osvgpu_choose_experimental_context(unsigned flags)
{
    if (flags & ~(unsigned)(OSWGL_DEBUG | OSWGL_FORWARD)) return OSWGL_BAD_PARAMETER;
    if (flags & OSWGL_FORWARD) return flags & OSWGL_DEBUG ? OSWGL_CORE_FORWARD_DEBUG : OSWGL_CORE_FORWARD;
    return flags & OSWGL_DEBUG ? OSWGL_CORE_DEBUG : OSWGL_CORE;
}
#endif
