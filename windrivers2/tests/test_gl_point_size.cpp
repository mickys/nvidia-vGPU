#include <cstdio>
#include <cstdlib>
#include "../src/um/osvgpu_gl_icd.cpp"

static void check(bool value, const char *message)
{
    if (!value) { std::fprintf(stderr, "%s\n", message); std::exit(1); }
}

int main()
{
    static_assert(OSVGPU_GL_POINT_SIZE == 173, "Windows ICD PointSize ordinal");
    auto *ctx = new Context(nullptr, 1);
    ctx->list_space = new ListSpace;
    current = ctx;
    const auto &slots = dispatch().slots;
    auto set = reinterpret_cast<void (APIENTRY *)(GLfloat)>(slots[173]);
    check(slots[173] != surface_guarded_proc<unsupported>(), "ordinal is installed");
    auto get = reinterpret_cast<void (APIENTRY *)(GLenum, GLfloat *)>(slots[OSVGPU_GL_GET_FLOATV]);
    set(3.5f);
    GLfloat value = 0;
    get(GL_POINT_SIZE, &value);
    check(value == 3.5f && ctx->error == GL_NO_ERROR, "point-size query");
    GLfloat range[2] = {};
    get(GL_POINT_SIZE_RANGE, range);
    check(range[0] == 1.0f && range[1] == 64.0f, "aliased point-size range query");
    get(GL_POINT_SIZE_GRANULARITY, &value);
    check(value == 1.0f, "aliased point-size granularity query");

    set(0.25f);
    get(GL_POINT_SIZE, &value);
    check(value == 0.25f && aliased_point_width(value) == 1.0f,
          "sub-half request is retained while raster width becomes one");
    set(2.375f);
    get(GL_POINT_SIZE, &value);
    check(value == 2.375f && aliased_point_width(value) == 2.0f,
          "fractional request is retained while raster width rounds to nearest");
    set(128.0f);
    get(GL_POINT_SIZE, &value);
    check(value == 128.0f && aliased_point_width(value) == 64.0f,
          "large request is retained while raster width clamps safely");
    check(aliased_point_center(4.2f, 3.0f) == 4.5f &&
          aliased_point_center(4.2f, 4.0f) == 4.0f,
          "odd/even aliased point centers follow GL 1.1 pixel-center rules");
    for (GLfloat width : {3.0f, 4.0f, 8.0f}) {
        const GLfloat half_extent = aliased_point_clip_half_extent(width, 64);
        check(half_extent * 64.0f == width,
              "expanded quad clip-space extent maps to the requested pixel width");
    }

    set(3.5f);
    set(0);
    check(ctx->error == GL_INVALID_VALUE && ctx->point_size == 3.5f, "zero rejected without mutation");
    ctx->error = GL_NO_ERROR;
    set(-1);
    check(ctx->error == GL_INVALID_VALUE && ctx->point_size == 3.5f, "negative rejected without mutation");
    ctx->error = GL_NO_ERROR;
    set(std::numeric_limits<GLfloat>::infinity());
    check(ctx->error == GL_INVALID_VALUE && ctx->point_size == 3.5f, "infinity rejected without mutation");
    ctx->error = GL_NO_ERROR;

    push_attrib(GL_POINT_BIT);
    set(5);
    pop_attrib();
    check(ctx->point_size == 3.5f, "GL_POINT_BIT restores point size");

    new_list(7, GL_COMPILE);
    set(2.25f);
    end_list();
    check(ctx->point_size == 3.5f, "compiled PointSize does not execute");
    replay_list(7);
    check(ctx->point_size == 2.25f, "display list replays PointSize");

    ctx->drawing = true;
    set(4);
    check(ctx->error == GL_INVALID_OPERATION && ctx->point_size == 2.25f,
          "PointSize inside Begin/End leaves state unchanged");
    ctx->drawing = false;
    current = nullptr;
    delete ctx;
    std::puts("glPointSize ordinal, validation, query, list, and attribute tests passed");
}
