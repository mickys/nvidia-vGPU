#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include "osvgpu_gl_icd_abi.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); exit(1); } } while (0)
#define SLOT(type,ord) ((type)table->slots[ord])
int main(void) {
    HWND win=CreateWindowA("STATIC","texenv",WS_OVERLAPPEDWINDOW|WS_VISIBLE,0,0,100,100,0,0,0,0);
    CHECK(win); HDC dc=GetDC(win); CHECK(dc);
    PIXELFORMATDESCRIPTOR p={0}; p.nSize=sizeof(p); p.nVersion=1; p.dwFlags=PFD_DRAW_TO_WINDOW|PFD_SUPPORT_OPENGL|PFD_DOUBLEBUFFER; p.iPixelType=PFD_TYPE_RGBA; p.cColorBits=32;
    HMODULE dll=LoadLibraryA(".\\osvgpu-gl-icd.dll"); CHECK(dll);
    BOOL (APIENTRY *setpf)(HDC,LONG)=(void*)GetProcAddress(dll,"DrvSetPixelFormat");
    osvgpu_gl_context_handle (APIENTRY *create)(HDC)=(void*)GetProcAddress(dll,"DrvCreateContext");
    const osvgpu_gl_dispatch *(APIENTRY *set)(HDC,osvgpu_gl_context_handle,osvgpu_gl_set_dispatch)=(void*)GetProcAddress(dll,"DrvSetContext");
    BOOL (APIENTRY *release)(osvgpu_gl_context_handle)=(void*)GetProcAddress(dll,"DrvReleaseContext");
    BOOL (APIENTRY *destroy)(osvgpu_gl_context_handle)=(void*)GetProcAddress(dll,"DrvDeleteContext");
    CHECK(setpf&&create&&set&&release&&destroy);
    CHECK(DescribePixelFormat(dc,1,sizeof(p),&p)); CHECK(setpf(dc,1)&&SetPixelFormat(dc,1,&p));
    osvgpu_gl_context_handle ctx=create(dc); CHECK(ctx);
    const osvgpu_gl_dispatch *table=set(dc,ctx,0); CHECK(table&&table->count==336);
    void (APIENTRY *getf)(GLenum,GLenum,GLfloat*)=SLOT(void(APIENTRY*)(GLenum,GLenum,GLfloat*),OSVGPU_GL_GET_TEX_ENV_FV);
    void (APIENTRY *geti)(GLenum,GLenum,GLint*)=SLOT(void(APIENTRY*)(GLenum,GLenum,GLint*),OSVGPU_GL_GET_TEX_ENV_IV);
    void (APIENTRY *setf)(GLenum,GLenum,const GLfloat*)=SLOT(void(APIENTRY*)(GLenum,GLenum,const GLfloat*),OSVGPU_GL_TEX_ENV_FV);
    void (APIENTRY *seti)(GLenum,GLenum,const GLint*)=SLOT(void(APIENTRY*)(GLenum,GLenum,const GLint*),OSVGPU_GL_TEX_ENV_IV);
    GLenum (APIENTRY *err)(void)=SLOT(GLenum(APIENTRY*)(void),OSVGPU_GL_GET_ERROR);
    void (APIENTRY *begin)(GLenum)=SLOT(void(APIENTRY*)(GLenum),OSVGPU_GL_BEGIN);
    void (APIENTRY *end)(void)=SLOT(void(APIENTRY*)(void),OSVGPU_GL_END);
    void (APIENTRY *push)(GLbitfield)=SLOT(void(APIENTRY*)(GLbitfield),OSVGPU_GL_PUSH_ATTRIB);
    void (APIENTRY *pop)(void)=SLOT(void(APIENTRY*)(void),OSVGPU_GL_POP_ATTRIB);
    GLfloat f[5]={-7,-7,-7,-7,-7}; GLint i[5]={-7,-7,-7,-7,-7};
    void (APIENTRY *scalar_mode)(GLenum,GLenum,GLfloat)=SLOT(void(APIENTRY*)(GLenum,GLenum,GLfloat),OSVGPU_GL_TEX_ENV_F);
    const GLfloat invalid_modes[]={NAN,INFINITY,-INFINITY,-1.0f,0.5f,4294967296.0f};
    for (unsigned k=0;k<sizeof(invalid_modes)/sizeof(invalid_modes[0]);++k) {
        scalar_mode(GL_TEXTURE_ENV,GL_TEXTURE_ENV_MODE,invalid_modes[k]); CHECK(err()==GL_INVALID_ENUM);
        getf(GL_TEXTURE_ENV,GL_TEXTURE_ENV_MODE,f); CHECK(f[0]==GL_MODULATE && f[1]==-7 && err()==GL_NO_ERROR);
        setf(GL_TEXTURE_ENV,GL_TEXTURE_ENV_MODE,&invalid_modes[k]); CHECK(err()==GL_INVALID_ENUM);
        getf(GL_TEXTURE_ENV,GL_TEXTURE_ENV_MODE,f); CHECK(f[0]==GL_MODULATE && f[1]==-7 && err()==GL_NO_ERROR);
    }

    getf(GL_TEXTURE_ENV,GL_TEXTURE_ENV_MODE,f); CHECK(f[0]==GL_MODULATE&&f[1]==-7&&err()==GL_NO_ERROR);
    geti(GL_TEXTURE_ENV,GL_TEXTURE_ENV_COLOR,i); CHECK(i[0]==0&&i[1]==0&&i[2]==0&&i[3]==0&&i[4]==-7&&err()==GL_NO_ERROR);
    const GLfloat color[4]={0.25f,0.5f,1.5f,-0.5f}; setf(GL_TEXTURE_ENV,GL_TEXTURE_ENV_COLOR,color); CHECK(err()==GL_NO_ERROR);
    getf(GL_TEXTURE_ENV,GL_TEXTURE_ENV_COLOR,f); CHECK(f[0]==0.25f&&f[1]==0.5f&&f[2]==1&&f[3]==0&&f[4]==-7);
    geti(GL_TEXTURE_ENV,GL_TEXTURE_ENV_COLOR,i); CHECK(i[0]>500000000&&i[1]>1000000000&&i[2]==2147483647&&i[3]==0&&i[4]==-7);
    push(GL_TEXTURE_BIT); const GLint signed_color[4]={2147483647,0,-2147483647,2147483647}; seti(GL_TEXTURE_ENV,GL_TEXTURE_ENV_COLOR,signed_color); CHECK(err()==GL_NO_ERROR);
    getf(GL_TEXTURE_ENV,GL_TEXTURE_ENV_COLOR,f); CHECK(f[0]==1&&f[1]==0&&f[2]==0&&f[3]==1); pop();
    getf(GL_TEXTURE_ENV,GL_TEXTURE_ENV_COLOR,f); CHECK(f[0]==0.25f&&f[1]==0.5f&&f[2]==1&&f[3]==0&&err()==GL_NO_ERROR);
    void (APIENTRY *newlist)(GLuint,GLenum)=SLOT(void(APIENTRY*)(GLuint,GLenum),OSVGPU_GL_NEW_LIST);
    void (APIENTRY *endlist)(void)=SLOT(void(APIENTRY*)(void),OSVGPU_GL_END_LIST);
    void (APIENTRY *calllist)(GLuint)=SLOT(void(APIENTRY*)(GLuint),OSVGPU_GL_CALL_LIST);
    const GLfloat listed[4]={0.75f,0.25f,0.5f,1.0f};
    newlist(9,GL_COMPILE); setf(GL_TEXTURE_ENV,GL_TEXTURE_ENV_COLOR,listed); endlist(); CHECK(err()==GL_NO_ERROR);
    getf(GL_TEXTURE_ENV,GL_TEXTURE_ENV_COLOR,f); CHECK(f[0]==0.25f);
    calllist(9); getf(GL_TEXTURE_ENV,GL_TEXTURE_ENV_COLOR,f); CHECK(f[0]==0.75f&&f[1]==0.25f&&f[2]==0.5f&&f[3]==1&&err()==GL_NO_ERROR);
    f[0]=-7; getf(GL_TEXTURE_2D,GL_TEXTURE_ENV_MODE,f); CHECK(err()==GL_INVALID_ENUM&&f[0]==-7);
    getf(GL_TEXTURE_ENV,GL_TEXTURE_WRAP_S,f); CHECK(err()==GL_INVALID_ENUM&&f[0]==-7);
    begin(GL_TRIANGLES); getf(GL_TEXTURE_ENV,GL_TEXTURE_ENV_MODE,f); CHECK(err()==GL_INVALID_OPERATION&&f[0]==-7); end(); CHECK(err()==GL_NO_ERROR);
    CHECK(release(ctx)&&destroy(ctx)); ReleaseDC(win,dc); DestroyWindow(win); FreeLibrary(dll); puts("PASS texenv queries"); return 0;
}
