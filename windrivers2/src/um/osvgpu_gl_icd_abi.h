#ifndef OSVGPU_GL_ICD_ABI_H
#define OSVGPU_GL_ICD_ABI_H

/* Windows OpenGL 1.1 ICD client dispatch ordinals, zero-based. */
enum osvgpu_gl_slot {
    OSVGPU_GL_CLEAR = 203,
    OSVGPU_GL_CLEAR_COLOR = 206,
    OSVGPU_GL_FINISH = 216,
    OSVGPU_GL_FLUSH = 217,
    OSVGPU_GL_READ_PIXELS = 256,
    OSVGPU_GL_GET_ERROR = 261,
    OSVGPU_GL_GET_STRING = 275,
    OSVGPU_GL_DISPATCH_COUNT = 336,
};

typedef struct osvgpu_gl_dispatch {
    int count;
    PROC slots[OSVGPU_GL_DISPATCH_COUNT];
} osvgpu_gl_dispatch;

typedef void (APIENTRY *osvgpu_gl_set_dispatch)(osvgpu_gl_dispatch *);

#endif
