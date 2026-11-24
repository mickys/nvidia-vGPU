#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <stdio.h>
#include <stdlib.h>
#include "osvgpu_gl_icd_abi.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); exit(1); } } while (0)
#define PROC(n,r,a) r (APIENTRY *n) a = (void *)GetProcAddress(dll,#n); CHECK(n)
int main(void)
{
    HMODULE dll=LoadLibraryW(L".\\osvgpu-gl-icd.dll"); CHECK(dll);
    PROC(DrvSetPixelFormat,BOOL,(HDC,LONG));
    PROC(DrvCreateContext,osvgpu_gl_context_handle,(HDC));
    PROC(DrvSetContext,const osvgpu_gl_dispatch *,(HDC,osvgpu_gl_context_handle,osvgpu_gl_set_dispatch));
    PROC(DrvDeleteContext,BOOL,(osvgpu_gl_context_handle));
    PROC(DrvReleaseContext,BOOL,(osvgpu_gl_context_handle));
    WNDCLASSW cls={.style=CS_OWNDC,.lpfnWndProc=DefWindowProcW,.hInstance=GetModuleHandleW(NULL),.lpszClassName=L"MaterialQuery"};
    CHECK(RegisterClassW(&cls));
    HWND win=CreateWindowW(cls.lpszClassName,cls.lpszClassName,WS_POPUP,0,0,16,16,NULL,NULL,cls.hInstance,NULL); CHECK(win);
    HDC dc=GetDC(win); CHECK(dc && DrvSetPixelFormat(dc,1));
    PIXELFORMATDESCRIPTOR pfd; CHECK(DescribePixelFormat(dc,1,sizeof(pfd),&pfd)); CHECK(SetPixelFormat(dc,1,&pfd));
    osvgpu_gl_context_handle ctx=DrvCreateContext(dc); CHECK(ctx);
    const osvgpu_gl_dispatch *table=DrvSetContext(dc,ctx,NULL); CHECK(table && table->count==336);
    void (APIENTRY *set)(GLenum,GLenum,const GLfloat *)=(void *)table->slots[OSVGPU_GL_MATERIALFV];
    void (APIENTRY *getf)(GLenum,GLenum,GLfloat *)=(void *)table->slots[OSVGPU_GL_GET_MATERIALFV];
    void (APIENTRY *geti)(GLenum,GLenum,GLint *)=(void *)table->slots[OSVGPU_GL_GET_MATERIALIV];
    void (APIENTRY *begin)(GLenum)=(void *)table->slots[OSVGPU_GL_BEGIN];
    void (APIENTRY *end)(void)=(void *)table->slots[OSVGPU_GL_END];
    GLenum (APIENTRY *error)(void)=(void *)table->slots[OSVGPU_GL_GET_ERROR];
    CHECK(set && getf && geti && begin && end && error);
    const GLfloat color[4]={0.f,.5f,1.f,.25f}; GLfloat fv[4]={}; GLint iv[4]={};
    set(GL_BACK,GL_DIFFUSE,color); CHECK(error()==GL_NO_ERROR);
    getf(GL_BACK,GL_DIFFUSE,fv); CHECK(error()==GL_NO_ERROR);
    CHECK(fv[0]==0.f && fv[1]==.5f && fv[2]==1.f && fv[3]==.25f);
    geti(GL_BACK,GL_DIFFUSE,iv); CHECK(error()==GL_NO_ERROR);
    CHECK(iv[1]==1073741823 && iv[2]==2147483647 && iv[3]==536870911);
    // Literal expectations computed from ((2^32 - 1) * f - 1) / 2, then rounded.
    const GLfloat samples[2][4]={{-1.f,-.75f,-.5f,-.25f},
                                  {.25f,.5f,.75f,1.f}};
    const GLint expected[2][4]={{(-2147483647-1),-1610612736,-1073741824,-536870912},
                                {536870911,1073741823,1610612735,2147483647}};
    for (unsigned row=0; row<2; ++row) {
        set(GL_BACK,GL_AMBIENT,samples[row]); CHECK(error()==GL_NO_ERROR);
        geti(GL_BACK,GL_AMBIENT,iv); CHECK(error()==GL_NO_ERROR);
        for (unsigned col=0; col<4; ++col) CHECK(iv[col]==expected[row][col]);
    }
    iv[0]=123;
    geti(GL_FRONT_AND_BACK,GL_DIFFUSE,iv); // Leave GL_INVALID_ENUM pending.
    geti(GL_BACK,GL_AMBIENT,iv);
    CHECK(iv[0]==536870911 && iv[1]==1073741823 && iv[2]==1610612735 &&
          iv[3]==2147483647);
    CHECK(error()==GL_INVALID_ENUM);
    CHECK(error()==GL_NO_ERROR);
    const GLfloat shine=37.f; set(GL_FRONT,GL_SHININESS,&shine); CHECK(error()==GL_NO_ERROR);
    geti(GL_FRONT,GL_SHININESS,iv); CHECK(error()==GL_NO_ERROR && iv[0]==37);
    iv[0]=123; geti(GL_FRONT_AND_BACK,GL_DIFFUSE,iv); CHECK(error()==GL_INVALID_ENUM && iv[0]==123);
    geti(GL_FRONT,GL_AMBIENT_AND_DIFFUSE,iv); CHECK(error()==GL_INVALID_ENUM && iv[0]==123);
    geti(GL_FRONT,GL_DIFFUSE,NULL); CHECK(error()==GL_INVALID_VALUE);
    fv[0]=123.f; getf(GL_FRONT_AND_BACK,GL_DIFFUSE,fv); CHECK(error()==GL_INVALID_ENUM && fv[0]==123.f);
    getf(GL_FRONT,GL_AMBIENT_AND_DIFFUSE,fv); CHECK(error()==GL_INVALID_ENUM && fv[0]==123.f);
    getf(GL_FRONT,GL_DIFFUSE,NULL); CHECK(error()==GL_INVALID_VALUE);
    begin(GL_TRIANGLES); geti(GL_FRONT,GL_DIFFUSE,iv); end(); CHECK(error()==GL_INVALID_OPERATION);
    begin(GL_TRIANGLES); getf(GL_FRONT,GL_DIFFUSE,fv); end(); CHECK(error()==GL_INVALID_OPERATION);
    CHECK(DrvReleaseContext(ctx)); CHECK(DrvDeleteContext(ctx)); ReleaseDC(win,dc); DestroyWindow(win);
    puts("material query ordinals passed"); return 0;
}
