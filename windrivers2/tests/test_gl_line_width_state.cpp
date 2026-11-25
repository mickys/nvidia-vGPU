#include <cstdio>
#include <cstdlib>
#include "../src/um/osvgpu_gl_icd.cpp"

static void check(bool ok, const char *why)
{
    if (!ok) {
        std::fprintf(stderr, "FAIL %s GL=0x%x\n", why,
                     current ? unsigned(current->error) : 0);
        std::exit(1);
    }
}

int main()
{
    auto *ctx = new Context(nullptr, 1);
    ctx->list_space = new ListSpace;
    current = ctx;

    auto &table = dispatch();
    auto call_width = reinterpret_cast<void (APIENTRY *)(GLfloat)>(
        table.slots[168]);
    check(table.count == OSVGPU_GL_DISPATCH_COUNT &&
          table.slots[168] != nullptr,
          "literal ICD slot 168 is implemented");

    GLfloat f = 0;
    GLdouble d = 0;
    GLint i = 0;
    GLboolean b = GL_FALSE;
    get_state(GL_LINE_WIDTH, &f); check(f == 1.0f, "default float query");
    get_state(GL_LINE_WIDTH, &d); check(d == 1.0, "default double query");
    get_state(GL_LINE_WIDTH, &i); check(i == 1, "default integer query");
    get_state(GL_LINE_WIDTH, &b); check(b == GL_TRUE, "default boolean query");

    call_width(2.0f);
    call_width(0.0f); check(get_error() == GL_INVALID_VALUE, "zero rejected");
    get_state(GL_LINE_WIDTH, &f); check(f == 2.0f, "zero error leaves requested width unchanged");
    call_width(-1.0f); check(get_error() == GL_INVALID_VALUE, "negative rejected");
    get_state(GL_LINE_WIDTH, &f); check(f == 2.0f, "negative error leaves requested width unchanged");
    call_width(std::numeric_limits<GLfloat>::quiet_NaN());
    check(get_error() == GL_INVALID_VALUE, "NaN rejected without a representable positive ordering");
    get_state(GL_LINE_WIDTH, &f); check(f == 2.0f, "NaN error leaves requested width unchanged");
    call_width(std::numeric_limits<GLfloat>::infinity());
    check(get_error() == GL_NO_ERROR, "positive infinity is not <= zero and is accepted");
    get_state(GL_LINE_WIDTH, &f); check(std::isinf(f), "positive infinity query retained");
    call_width(2.0f); check(get_error() == GL_NO_ERROR, "width two accepted");
    get_state(GL_LINE_WIDTH, &f); check(f == 2.0f, "width two query retained");
    call_width(3.5f); check(get_error() == GL_NO_ERROR, "fractional width accepted");
    get_state(GL_LINE_WIDTH, &f); check(f == 3.5f, "fractional request query retained");
    get_state(GL_LINE_WIDTH, &d); check(d == 3.5, "fractional double query retained");
    get_state(GL_LINE_WIDTH, &i); check(i == 4, "fractional integer query rounds to nearest");
    get_state(GL_LINE_WIDTH, &b); check(b == GL_TRUE, "positive boolean query is true");
    call_width(64.0f); check(get_error() == GL_NO_ERROR, "large positive width accepted");
    get_state(GL_LINE_WIDTH, &f); check(f == 64.0f, "large request query retained");
    call_width(1.0f);

    call_width(2.0f);
    begin(GL_LINES);
    call_width(3.5f);
    check(get_error() == GL_INVALID_OPERATION, "Begin rejects state mutation");
    end();
    get_state(GL_LINE_WIDTH, &f); check(f == 2.0f, "Begin error leaves state unchanged");

    call_width(1.0f);
    check(get_error() == GL_NO_ERROR, "supported width succeeds");
    call_width(2.0f);
    push_attrib(GL_LINE_BIT);
    call_width(3.0f); check(get_error() == GL_NO_ERROR, "width changes within line bit");
    pop_attrib();
    get_state(GL_LINE_WIDTH, &f); check(f == 2.0f, "line bit restores exact width");

    const GLuint list = gen_lists(1);
    check(list != 0, "display list allocation");
    new_list(list, GL_COMPILE);
    call_width(3.5f);
    end_list();
    check(get_error() == GL_NO_ERROR, "display-list compile");
    get_state(GL_LINE_WIDTH, &f); check(f == 2.0f, "compile-only list defers requested state change");
    call_list(list);
    check(get_error() == GL_NO_ERROR, "display-list execute");
    get_state(GL_LINE_WIDTH, &f); check(f == 3.5f, "display-list execution preserves exact requested width");

    current = nullptr;
    delete ctx;
    std::puts("PASS glLineWidth slot 168, validation, query conversions, Begin rejection, GL_LINE_BIT restore and display-list state; raster width clamps and quantizes to aliased 1..4 pixels");
}
