// Each suite case runs in a fresh process. Keep a bootstrap context alive
// while the selected context is current, as window libraries do.
static std::unique_ptr<wgl_probe::Window> boot_window, target_window;
static std::unique_ptr<wgl_probe::RenderingContext> boot_context, target_context;

static void setup(char group, const char *name)
{
    const POINT origin = wgl_probe::display_origin();
    boot_window = std::make_unique<wgl_probe::Window>("OSVGPU GL suite", origin, N, N, true);
    boot_window->legacy_pixel_format(true);
    boot_context = std::make_unique<wgl_probe::RenderingContext>(wgl_probe::create_context(boot_window->dc));
    boot_context->bind(boot_window->dc);
    wgl_probe::require_osvgpu();
    if (group != 'B') return;

    HDC dc = boot_window->dc;
    auto create = wgl_probe::load<PFNWGLCREATECONTEXTATTRIBSARBPROC>("wglCreateContextAttribsARB");
    if (!strcmp(name, "srgb-framebuffer")) {
        const auto choose = wgl_probe::load<PFNWGLCHOOSEPIXELFORMATARBPROC>("wglChoosePixelFormatARB");
        target_window = std::make_unique<wgl_probe::Window>("OSVGPU GL sRGB", origin, N, N, true);
        dc = target_window->dc;
        const int request[] = {WGL_FRAMEBUFFER_SRGB_CAPABLE_ARB, 1, WGL_DOUBLE_BUFFER_ARB, 1,
                               WGL_DRAW_TO_WINDOW_ARB, 1, WGL_ALPHA_BITS_ARB, 8, 0};
        int format = 0;
        UINT count = 0;
        require(choose(dc, request, nullptr, 1, &format, &count) && count == 1, "sRGB pixel format");
        target_window->pixel_format(format);
    }
    const int attributes[] = {WGL_CONTEXT_MAJOR_VERSION_ARB, 3, WGL_CONTEXT_MINOR_VERSION_ARB, 3,
                              WGL_CONTEXT_PROFILE_MASK_ARB, WGL_CONTEXT_CORE_PROFILE_BIT_ARB, 0};
    target_context = std::make_unique<wgl_probe::RenderingContext>(create(dc, nullptr, attributes));
    target_context->bind(dc);
    GLint profile = 0;
    glGetIntegerv(GL_CONTEXT_PROFILE_MASK, &profile);
    require(profile == GL_CONTEXT_CORE_PROFILE_BIT, "core profile mask");
}
