// Test-only translation unit: compile the production ICD implementation here
// so its private immediate-mode storage can be checked before backend use.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "../src/um/osvgpu_gl_icd.cpp"

static void check(bool ok, int ordinal, const char *phase)
{
    if (!ok) {
        std::fprintf(stderr, "%s ordinal %d failed\n", phase, ordinal);
        std::exit(1);
    }
}

template<class T> using Scalar = void (APIENTRY *)(T, T);
template<class T> using Triple = void (APIENTRY *)(T, T, T);
template<class T> using Quad = void (APIENTRY *)(T, T, T, T);
template<class T> using Vector = void (APIENTRY *)(const T *);

template<class T> static void invoke(const osvgpu_gl_dispatch &table, int ordinal,
                                     T *v, int dimensions, bool vector)
{
    const auto proc = table.slots[ordinal];
    check(proc != nullptr, ordinal, "dispatch");
    if (vector)
        reinterpret_cast<Vector<T>>(proc)(v);
    else if (dimensions == 2)
        reinterpret_cast<Scalar<T>>(proc)(v[0], v[1]);
    else if (dimensions == 3)
        reinterpret_cast<Triple<T>>(proc)(v[0], v[1], v[2]);
    else
        reinterpret_cast<Quad<T>>(proc)(v[0], v[1], v[2], v[3]);
}

static void check_position(const Context &context, int ordinal, const char *phase,
                           const GLfloat *expected)
{
    check(context.vertex_count == 1 && context.error == GL_NO_ERROR, ordinal, phase);
    for (int i = 0; i < 4; ++i)
        check(context.vertices[0].position[i] == expected[i], ordinal, phase);
}

template<class T> static void exercise(const osvgpu_gl_dispatch &table, Context &context,
                                        int ordinal, int dimensions, bool vector)
{
    T values[4] = {static_cast<T>(-7), static_cast<T>(-3),
                   static_cast<T>(-2), static_cast<T>(-5)};
    const GLfloat expected[4] = {-7, -3, dimensions >= 3 ? -2.0f : 0.0f,
                                  dimensions == 4 ? -5.0f : 1.0f};
    context.vertex_count = 0;
    context.error = GL_NO_ERROR;
    context.drawing = true;
    context.primitive = GL_POINTS;
    context.clip_transform = identity_matrix;
    invoke(table, ordinal, values, dimensions, vector);
    check_position(context, ordinal, "immediate storage", expected);
    if (!vector)
        return;

    // The production list records a value copy; replay writes through the
    // same emit_vertex path. Keep an active primitive so no backend is needed.
    context.drawing = false;
    reinterpret_cast<void (APIENTRY *)(GLuint, GLenum)>(table.slots[0])(ordinal, GL_COMPILE);
    context.compile_drawing = true; // test-only primitive boundary
    invoke(table, ordinal, values, dimensions, true);
    context.compile_drawing = false;
    reinterpret_cast<void (APIENTRY *)()>(table.slots[1])();
    check(context.error == GL_NO_ERROR, ordinal, "list compile");
    for (auto &value : values)
        value = static_cast<T>(91);
    context.vertex_count = 0;
    context.drawing = true;
    reinterpret_cast<void (APIENTRY *)(GLuint)>(table.slots[2])(ordinal);
    check_position(context, ordinal, "list replay after mutation", expected);
}

int main()
{
    auto *context = new Context(nullptr, 1);
    context->list_space = new ListSpace;
    current = context;
    const auto &table = dispatch();
    check(table.count == 336, 0, "table size");
    for (int ordinal = 126; ordinal <= 149; ++ordinal) {
        const int dimensions = 2 + (ordinal - 126) / 8;
        const bool vector = (ordinal & 1) != 0;
        switch (((ordinal - 126) % 8) / 2) {
        case 0: exercise<GLdouble>(table, *context, ordinal, dimensions, vector); break;
        case 1: exercise<GLfloat>(table, *context, ordinal, dimensions, vector); break;
        case 2: exercise<GLint>(table, *context, ordinal, dimensions, vector); break;
        case 3: exercise<GLshort>(table, *context, ordinal, dimensions, vector); break;
        }
        std::printf("ordinal %d stored and checked%s\n", ordinal,
                    vector ? ", list replay checked" : "");
    }
    current = nullptr;
    delete context;
    return 0;
}
