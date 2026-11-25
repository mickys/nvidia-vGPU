#include <cstdio>
#include <cstdlib>
#include "../src/um/osvgpu_gl_icd.cpp"

static void check(bool value, const char *why)
{
    if (!value) { std::fprintf(stderr, "%s\n", why); std::exit(1); }
}

int main()
{
    auto *ctx = new Context(nullptr, 1);
    ctx->list_space = new ListSpace;
    current = ctx;
    const auto &slots = dispatch().slots;
    auto new_list = reinterpret_cast<void (APIENTRY *)(GLuint, GLenum)>(slots[0]);
    auto end_list = reinterpret_cast<void (APIENTRY *)()>(slots[1]);
    auto call = reinterpret_cast<void (APIENTRY *)(GLuint)>(slots[2]);
    auto calls = reinterpret_cast<void (APIENTRY *)(GLsizei, GLenum, const void *)>(slots[3]);
    auto base = reinterpret_cast<void (APIENTRY *)(GLuint)>(slots[6]);
    for (GLuint i = 1; i <= 3; ++i) {
        new_list(i, GL_COMPILE);
        color4f(static_cast<GLfloat>(i) / 4, 0, 0, 1);
        end_list();
    }
    auto expect = [&](GLfloat value) { check(ctx->vertex_color[0] == value &&
                                       ctx->error == GL_NO_ERROR, "list result"); };
    base(1);
    GLint queried = -1;
    get_state(GL_LIST_BASE, &queried);
    check(queried == 1, "list base query");
    const GLubyte offsets[] = {0, 1, 2};
    calls(3, GL_UNSIGNED_BYTE, offsets); expect(.75f);
    const GLbyte signed_byte[] = {-1}; base(2); calls(1, GL_BYTE, signed_byte); expect(.25f);
    const GLshort signed_short[] = {-1}; calls(1, GL_SHORT, signed_short); expect(.25f);
    const GLushort ushort[] = {1}; calls(1, GL_UNSIGNED_SHORT, ushort); expect(.75f);
    const GLint sint[] = {-1}; calls(1, GL_INT, sint); expect(.25f);
    const GLuint uint[] = {1}; calls(1, GL_UNSIGNED_INT, uint); expect(.75f);
    const GLfloat flt[] = {.6f}; calls(1, GL_FLOAT, flt); expect(.5f);
    const GLfloat negative_fraction[] = {-.6f}; calls(1, GL_FLOAT, negative_fraction); expect(.5f);
    const GLfloat positive_fraction[] = {1.6f}; calls(1, GL_FLOAT, positive_fraction); expect(.75f);
    const GLfloat negative_mixed[] = {-1.6f}; calls(1, GL_FLOAT, negative_mixed); expect(.25f);
    const GLubyte two[] = {0, 1}, three[] = {0, 0, 1}, four[] = {0, 0, 0, 1};
    calls(1, GL_2_BYTES, two); expect(.75f);
    calls(1, GL_3_BYTES, three); expect(.75f);
    calls(1, GL_4_BYTES, four); expect(.75f);
    new_list(10, GL_COMPILE);
    GLubyte mutable_offsets[] = {0}; calls(1, GL_UNSIGNED_BYTE, mutable_offsets);
    end_list(); mutable_offsets[0] = 1; base(1); call(10); expect(.25f);
    base(2); call(10); expect(.5f);
    new_list(11, GL_COMPILE); base(3); end_list();
    base(0); call(11); check(ctx->list_base == 3, "recorded list base");
    calls(-1, GL_UNSIGNED_BYTE, offsets); check(ctx->error == GL_INVALID_VALUE, "negative count");
    ctx->error = GL_NO_ERROR;
    calls(1, GL_DOUBLE, offsets); check(ctx->error == GL_INVALID_ENUM, "invalid type");
    ctx->error = GL_NO_ERROR;
    ctx->drawing = true; base(8); check(ctx->error == GL_INVALID_OPERATION && ctx->list_base == 3,
                                        "list base in begin/end");
    ctx->drawing = false;
    current = nullptr;
    delete ctx;
    std::puts("glCallLists and glListBase ordinals passed");
}
