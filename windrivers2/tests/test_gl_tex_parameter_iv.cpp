#include <cstdio>
#include <cstdlib>
#include "../src/um/osvgpu_gl_icd.cpp"

static void check(bool ok, const char *why)
{
    if (!ok) { std::fprintf(stderr, "FAIL %s\n", why); std::exit(1); }
}

int main()
{
    std::printf("PROCESS_ID %lu\\n", static_cast<unsigned long>(GetCurrentProcessId()));
    auto *ctx = new Context(nullptr, 1);
    ctx->list_space = new ListSpace;
    current = ctx;
    auto query = reinterpret_cast<void (APIENTRY *)(GLenum, GLenum, GLint *)>(
        dispatch().slots[OSVGPU_GL_GET_TEX_PARAMETER_IV]);
    auto set = reinterpret_cast<void (APIENTRY *)(GLenum, GLenum, GLint)>(
        dispatch().slots[OSVGPU_GL_TEX_PARAMETER_I]);
    check(query && set, "dispatch entries");
    GLint value = -9;
    query(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, &value);
    check(value == GL_NEAREST_MIPMAP_LINEAR && ctx->error == GL_NO_ERROR, "default min filter");
    query(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, &value);
    check(value == GL_LINEAR && ctx->error == GL_NO_ERROR, "default mag filter");
    query(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, &value);
    check(value == GL_REPEAT && ctx->error == GL_NO_ERROR, "default wrap S");
    query(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, &value);
    check(value == GL_REPEAT && ctx->error == GL_NO_ERROR, "default wrap T");
    query(GL_TEXTURE_2D, GL_TEXTURE_PRIORITY, &value);
    check(value == 1 && ctx->error == GL_NO_ERROR, "default priority");
    query(GL_TEXTURE_2D, GL_TEXTURE_RESIDENT, &value);
    check(value == GL_TRUE && ctx->error == GL_NO_ERROR, "virtual texture resident query");
    tex_parameter_f(GL_TEXTURE_2D, GL_TEXTURE_PRIORITY, 0.4f);
    query(GL_TEXTURE_2D, GL_TEXTURE_PRIORITY, &value);
    check(value == 0 && ctx->error == GL_NO_ERROR, "priority integer conversion rounds below half");
    tex_parameter_f(GL_TEXTURE_2D, GL_TEXTURE_PRIORITY, 0.6f);
    query(GL_TEXTURE_2D, GL_TEXTURE_PRIORITY, &value);
    check(value == 1 && ctx->error == GL_NO_ERROR, "priority integer conversion rounds above half");
    set(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    query(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, &value);
    check(value == GL_LINEAR && ctx->error == GL_NO_ERROR, "stored min filter");
    set(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    query(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, &value);
    check(value == GL_NEAREST && ctx->error == GL_NO_ERROR, "stored mag filter");
    value = 123;
    query(GL_TEXTURE_1D, GL_TEXTURE_MIN_FILTER, &value);
    check(ctx->error == GL_NO_ERROR && value == GL_NEAREST_MIPMAP_LINEAR,
          "independent 1D default parameter query");
    set(GL_TEXTURE_1D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    query(GL_TEXTURE_1D, GL_TEXTURE_MIN_FILTER, &value);
    check(ctx->error == GL_NO_ERROR && value == GL_NEAREST,
          "independent 1D parameter update");
    set(GL_TEXTURE_1D, GL_TEXTURE_WRAP_T, GL_CLAMP);
    check(ctx->error == GL_NO_ERROR, "1D WRAP_T remains a valid scalar parameter");
    query(GL_TEXTURE_1D, GL_TEXTURE_WRAP_T, &value);
    check(ctx->error == GL_NO_ERROR && value == GL_CLAMP,
          "1D WRAP_T scalar query roundtrip");
    query(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, &value);
    check(ctx->error == GL_NO_ERROR && value == GL_LINEAR,
          "1D parameter update leaves 2D state unchanged");
    ctx->error = GL_NO_ERROR;
    value = 123;
    query(GL_TEXTURE_2D, GL_TEXTURE_BORDER, &value);
    check(ctx->error == GL_INVALID_ENUM && value == 123, "unsupported parameter preserves output");
    ctx->error = GL_NO_ERROR;
    query(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, nullptr);
    check(ctx->error == GL_INVALID_VALUE, "null output");
    ctx->error = GL_NO_ERROR;
    ctx->drawing = true;
    value = 123;
    query(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, &value);
    check(ctx->error == GL_INVALID_OPERATION && value == 123, "Begin/End rejection");
    ctx->drawing = false;
    current = nullptr;
    delete ctx;
    std::puts("PASS glGetTexParameteriv ordinal 283 typed 1D/2D state and errors");
}
