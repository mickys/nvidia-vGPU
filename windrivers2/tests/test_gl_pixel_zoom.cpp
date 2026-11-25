#include <cstdio>
#include <cstdlib>
#include "../src/um/osvgpu_gl_icd.cpp"

static void check(bool ok, const char *why)
{
    if (!ok) { std::fprintf(stderr, "%s\n", why); std::exit(1); }
}

int main()
{
    static_assert(246 == 246, "Windows ICD PixelZoom ordinal");
    auto *ctx = new Context(nullptr, 1);
    ctx->list_space = new ListSpace;
    current = ctx;
    const auto &slots = dispatch();
    check(slots.count == 336 && slots.slots[246], "PixelZoom dispatch slot");
    auto zoom = reinterpret_cast<void (APIENTRY *)(GLfloat, GLfloat)>(slots.slots[246]);
    auto getf = reinterpret_cast<void (APIENTRY *)(GLenum, GLfloat *)>(slots.slots[OSVGPU_GL_GET_FLOATV]);
    GLfloat x = -1, y = -1;
    getf(GL_ZOOM_X, &x); getf(GL_ZOOM_Y, &y);
    check(x == 1.0f && y == 1.0f, "initial pixel zoom factors are one");

    zoom(-2.5f, 0.0f);
    getf(GL_ZOOM_X, &x); getf(GL_ZOOM_Y, &y);
    check(x == -2.5f && y == 0.0f && ctx->error == GL_NO_ERROR, "negative and zero factors round-trip");

    push_attrib(GL_PIXEL_MODE_BIT);
    zoom(3.0f, -4.0f);
    pop_attrib();
    getf(GL_ZOOM_X, &x); getf(GL_ZOOM_Y, &y);
    check(x == -2.5f && y == 0.0f, "pixel mode attribute restores pixel zoom");

    new_list(71, GL_COMPILE);
    zoom(2.0f, 5.0f);
    end_list();
    getf(GL_ZOOM_X, &x); getf(GL_ZOOM_Y, &y);
    check(x == -2.5f && y == 0.0f && ctx->error == GL_NO_ERROR, "compiled list defers pixel zoom");
    zoom(7.0f, 8.0f);
    call_list(71);
    getf(GL_ZOOM_X, &x); getf(GL_ZOOM_Y, &y);
    check(x == 2.0f && y == 5.0f, "display list replays pixel zoom");

    ctx->drawing = true;
    zoom(11.0f, 12.0f);
    ctx->drawing = false;
    getf(GL_ZOOM_X, &x); getf(GL_ZOOM_Y, &y);
    check(ctx->error == GL_INVALID_OPERATION && x == 2.0f && y == 5.0f,
          "PixelZoom inside Begin/End errors without changing state");

    current = nullptr;
    std::puts("PASS PixelZoom state, query, PixelMode restore and display-list replay; raster effects not implemented");
}
