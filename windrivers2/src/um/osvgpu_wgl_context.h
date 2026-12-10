#ifndef OSVGPU_WGL_CONTEXT_H
#define OSVGPU_WGL_CONTEXT_H

/* WGL_ARB_create_context and WGL_ARB_create_context_profile tokens. */
enum osvgpu_wgl_context_attribute {
    OSWGL_MAJOR = 0x2091, OSWGL_MINOR = 0x2092, OSWGL_LAYER = 0x2093,
    OSWGL_FLAGS = 0x2094, OSWGL_PROFILE = 0x9126
};
enum osvgpu_wgl_context_choice {
    OSWGL_LEGACY, OSWGL_CORE, OSWGL_CORE_FORWARD, OSWGL_CORE_DEBUG, OSWGL_CORE_FORWARD_DEBUG,
    OSWGL_BAD_VERSION, OSWGL_BAD_PROFILE,
    OSWGL_BAD_PARAMETER, OSWGL_BAD_PIXEL_FORMAT
};

static inline enum osvgpu_wgl_context_choice osvgpu_choose_context(const int *attributes)
{
    enum { core_profile = 1, compatibility_profile = 2, debug = 1, forward = 2 };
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
    if (flags & ~(debug | forward)) return OSWGL_BAD_PARAMETER;
    const int has_profile = major > 3 || (major == 3 && minor >= 2);
    if (has_profile && profile != core_profile && profile != compatibility_profile)
        return OSWGL_BAD_PROFILE;
    if (major < 1 || major > 3 || minor < 0 ||
        (major == 1 && minor > 1) || major == 2 || (major == 3 && minor > 3))
        return OSWGL_BAD_VERSION;
    if (major < 3 && (flags & forward)) return OSWGL_BAD_VERSION;
    if (has_profile && profile == compatibility_profile) return OSWGL_BAD_PROFILE;
    if (major == 3 && (minor == 0 || ((flags & forward) && minor != 3))) return OSWGL_BAD_VERSION;
    if (layer || (major < 3 && (flags & debug))) return OSWGL_BAD_PIXEL_FORMAT;
    if (major < 3) return OSWGL_LEGACY;
    if (flags & forward) return flags & debug ? OSWGL_CORE_FORWARD_DEBUG : OSWGL_CORE_FORWARD;
    return flags & debug ? OSWGL_CORE_DEBUG : OSWGL_CORE;
}
#endif
