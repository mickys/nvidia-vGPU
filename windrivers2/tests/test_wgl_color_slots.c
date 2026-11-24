#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "osvgpu_gl_icd_abi.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
#define PROC(name, result, args) result (APIENTRY *name) args = (void *)GetProcAddress(dll, #name); CHECK(name)
static const osvgpu_gl_dispatch *table;
static void verify(const char *name, const float *expected)
{
    void (APIENTRY *get)(GLenum, GLfloat *) = (void *)table->slots[OSVGPU_GL_GET_FLOATV];
    GLenum (APIENTRY *error)(void) = (void *)table->slots[OSVGPU_GL_GET_ERROR];
    GLfloat actual[4] = {};
    get(GL_CURRENT_COLOR, actual);
    CHECK(error() == GL_NO_ERROR);
    for (unsigned i = 0; i < 4; ++i)
        if (fabsf(actual[i] - expected[i]) > 2e-6f) {
            fprintf(stderr, "%s channel %u: %g != %g\n", name, i, actual[i], expected[i]);
            exit(1);
        }
}
#define TEST3(suffix, type, a,b,c, x,y,z) do { \
    void (APIENTRY *f)(type,type,type) = (void *)table->slots[OSVGPU_GL_COLOR3##suffix]; \
    type v[3] = {a,b,c}; const float want[4] = {x,y,z,1}; CHECK(f); \
    f(v[0],v[1],v[2]); verify("3" #suffix, want); \
    void (APIENTRY *fv)(const type *) = (void *)table->slots[OSVGPU_GL_COLOR3##suffix##V]; CHECK(fv); \
    fv(v); verify("3" #suffix "v", want); \
} while (0)
#define TEST4(suffix, type, a,b,c,d, x,y,z,w) do { \
    void (APIENTRY *f)(type,type,type,type) = (void *)table->slots[OSVGPU_GL_COLOR4##suffix]; \
    type v[4] = {a,b,c,d}; const float want[4] = {x,y,z,w}; CHECK(f); \
    f(v[0],v[1],v[2],v[3]); verify("4" #suffix, want); \
    void (APIENTRY *fv)(const type *) = (void *)table->slots[OSVGPU_GL_COLOR4##suffix##V]; CHECK(fv); \
    fv(v); verify("4" #suffix "v", want); \
} while (0)
int main(void)
{
    HMODULE dll = LoadLibraryW(L".\\osvgpu-gl-icd.dll"); CHECK(dll);
    PROC(DrvSetPixelFormat, BOOL, (HDC,LONG));
    PROC(DrvCreateContext, osvgpu_gl_context_handle, (HDC));
    PROC(DrvSetContext, const osvgpu_gl_dispatch *, (HDC,osvgpu_gl_context_handle,osvgpu_gl_set_dispatch));
    PROC(DrvDeleteContext, BOOL, (osvgpu_gl_context_handle));
    PROC(DrvReleaseContext, BOOL, (osvgpu_gl_context_handle));
    WNDCLASSW cls = {.style=CS_OWNDC, .lpfnWndProc=DefWindowProcW, .hInstance=GetModuleHandleW(NULL), .lpszClassName=L"ColorSlots"};
    CHECK(RegisterClassW(&cls));
    HWND win = CreateWindowW(cls.lpszClassName,cls.lpszClassName,WS_POPUP,0,0,16,16,NULL,NULL,cls.hInstance,NULL); CHECK(win);
    HDC dc = GetDC(win); CHECK(dc && DrvSetPixelFormat(dc,1));
    PIXELFORMATDESCRIPTOR pfd; CHECK(DescribePixelFormat(dc,1,sizeof(pfd),&pfd));
    CHECK(SetPixelFormat(dc,1,&pfd));
    osvgpu_gl_context_handle ctx = DrvCreateContext(dc); CHECK(ctx);
    table = DrvSetContext(dc,ctx,NULL); CHECK(table && table->count == 336);
    TEST3(B,GLbyte,-128,0,127,-1,1.f/255,1);
    TEST3(D,GLdouble,-.375,.625,1.25,-.375,.625,1.25);
    TEST3(F,GLfloat,-.25,.75,1.5,-.25,.75,1.5);
    TEST3(I,GLint,(-2147483647-1),0,2147483647,-1,1.f/4294967295.,1);
    TEST3(S,GLshort,-32768,0,32767,-1,1.f/65535,1);
    TEST3(UB,GLubyte,0,73,255,0,73.f/255,1);
    TEST3(UI,GLuint,0,1234567890u,4294967295u,0,1234567890.f/4294967295.,1);
    TEST3(US,GLushort,0,12345,65535,0,12345.f/65535,1);
    TEST4(B,GLbyte,-128,0,63,127,-1,1.f/255,127.f/255,1);
    TEST4(D,GLdouble,-.5,.25,1.5,.875,-.5,.25,1.5,.875);
    TEST4(F,GLfloat,-.75,.125,1.25,.5,-.75,.125,1.25,.5);
    TEST4(I,GLint,(-2147483647-1),0,1073741823,2147483647,-1,1.f/4294967295.,0.5f,1);
    TEST4(S,GLshort,-32768,0,16383,32767,-1,1.f/65535,16383.5f/32767.5f,1);
    TEST4(UB,GLubyte,0,37,171,255,0,37.f/255,171.f/255,1);
    TEST4(UI,GLuint,0,123456789u,3000000000u,4294967295u,0,123456789.f/4294967295.,3000000000.f/4294967295.,1);
    TEST4(US,GLushort,0,1234,54321,65535,0,1234.f/65535,54321.f/65535,1);
    void (APIENTRY *new_list)(GLuint,GLenum)=(void *)table->slots[OSVGPU_GL_NEW_LIST];
    void (APIENTRY *end_list)(void)=(void *)table->slots[OSVGPU_GL_END_LIST];
    void (APIENTRY *call_list)(GLuint)=(void *)table->slots[OSVGPU_GL_CALL_LIST];
    void (APIENTRY *color)(const GLshort *)=(void *)table->slots[OSVGPU_GL_COLOR4SV];
    GLshort v[4]={-32768,0,16383,32767}; const float want[4]={-1,1.f/65535,16383.5f/32767.5f,1};
    new_list(1,GL_COMPILE); color(v); end_list();
    for(unsigned i=0;i<4;++i) v[i]=0;
    call_list(1); verify("list vector copy",want);
    CHECK(DrvReleaseContext(ctx)); CHECK(DrvDeleteContext(ctx));
    ReleaseDC(win,dc); DestroyWindow(win);
    puts("32 color slots and display list vector copy passed"); return 0;
}
