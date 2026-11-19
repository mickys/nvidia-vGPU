#ifndef OSVGPU_GL_ICD_ABI_H
#define OSVGPU_GL_ICD_ABI_H

/* The ICD's DHGLRC is a 32-bit driver handle, including on amd64. */
typedef ULONG osvgpu_gl_context_handle;

/* Windows OpenGL 1.1 ICD client dispatch ordinals, zero-based. */
enum osvgpu_gl_slot {
    OSVGPU_GL_BEGIN = 7,
    OSVGPU_GL_COLOR3F = 13,
    OSVGPU_GL_COLOR3UB = 19,
    OSVGPU_GL_COLOR4F = 29,
    OSVGPU_GL_COLOR4UB = 35,
    OSVGPU_GL_END = 43,
    OSVGPU_GL_VERTEX2F = 128,
    OSVGPU_GL_VERTEX3F = 136,
    OSVGPU_GL_VERTEX4F = 144,
    OSVGPU_GL_CLEAR = 203,
    OSVGPU_GL_CLEAR_COLOR = 206,
    OSVGPU_GL_FINISH = 216,
    OSVGPU_GL_FLUSH = 217,
    OSVGPU_GL_READ_PIXELS = 256,
    OSVGPU_GL_GET_ERROR = 261,
    OSVGPU_GL_GET_INTEGERV = 263,
    OSVGPU_GL_GET_STRING = 275,
    OSVGPU_GL_FRUSTUM = 289,
    OSVGPU_GL_LOAD_IDENTITY = 290,
    OSVGPU_GL_LOAD_MATRIXF = 291,
    OSVGPU_GL_LOAD_MATRIXD = 292,
    OSVGPU_GL_MATRIX_MODE = 293,
    OSVGPU_GL_MULT_MATRIXF = 294,
    OSVGPU_GL_MULT_MATRIXD = 295,
    OSVGPU_GL_ORTHO = 296,
    OSVGPU_GL_POP_MATRIX = 297,
    OSVGPU_GL_PUSH_MATRIX = 298,
    OSVGPU_GL_ROTATEF = 300,
    OSVGPU_GL_ROTATED = 299,
    OSVGPU_GL_SCALEF = 302,
    OSVGPU_GL_SCALED = 301,
    OSVGPU_GL_TRANSLATEF = 304,
    OSVGPU_GL_TRANSLATED = 303,
    OSVGPU_GL_VIEWPORT = 305,
    OSVGPU_GL_DISPATCH_COUNT = 336,
};

typedef struct osvgpu_gl_dispatch {
    int count;
    PROC slots[OSVGPU_GL_DISPATCH_COUNT];
} osvgpu_gl_dispatch;

typedef void (APIENTRY *osvgpu_gl_set_dispatch)(osvgpu_gl_dispatch *);

#endif
