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
 WNDCLASSW cls={.style=CS_OWNDC,.lpfnWndProc=DefWindowProcW,.hInstance=GetModuleHandleW(NULL),.lpszClassName=L"TexParameterQuery"}; CHECK(RegisterClassW(&cls));
 HWND win=CreateWindowW(cls.lpszClassName,cls.lpszClassName,WS_POPUP,0,0,16,16,NULL,NULL,cls.hInstance,NULL); CHECK(win);
 HDC dc=GetDC(win); CHECK(dc && DrvSetPixelFormat(dc,1));
 PIXELFORMATDESCRIPTOR pfd; CHECK(DescribePixelFormat(dc,1,sizeof(pfd),&pfd)); CHECK(SetPixelFormat(dc,1,&pfd));
 osvgpu_gl_context_handle ctx=DrvCreateContext(dc); CHECK(ctx);
 const osvgpu_gl_dispatch *table=DrvSetContext(dc,ctx,NULL); CHECK(table && table->count==336);
 void (APIENTRY *set)(GLenum,GLenum,GLint)=(void *)table->slots[OSVGPU_GL_TEX_PARAMETER_I];
 void (APIENTRY *get)(GLenum,GLenum,GLfloat *)=(void *)table->slots[OSVGPU_GL_GET_TEX_PARAMETER_FV];
 void (APIENTRY *begin)(GLenum)=(void *)table->slots[OSVGPU_GL_BEGIN];
 void (APIENTRY *end)(void)=(void *)table->slots[OSVGPU_GL_END];
 GLenum (APIENTRY *error)(void)=(void *)table->slots[OSVGPU_GL_GET_ERROR];
 CHECK(set && get && begin && end && error);
 GLfloat value=-1;
 get(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,&value); CHECK(error()==GL_NO_ERROR && value==GL_NEAREST_MIPMAP_LINEAR);
 get(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,&value); CHECK(error()==GL_NO_ERROR && value==GL_LINEAR);
 get(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,&value); CHECK(error()==GL_NO_ERROR && value==GL_REPEAT);
 get(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,&value); CHECK(error()==GL_NO_ERROR && value==GL_REPEAT);
 set(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR); CHECK(error()==GL_NO_ERROR);
 get(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,&value); CHECK(error()==GL_NO_ERROR && value==GL_LINEAR);
 set(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST); CHECK(error()==GL_NO_ERROR);
 get(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,&value); CHECK(error()==GL_NO_ERROR && value==GL_NEAREST);
 value=123; get(GL_TEXTURE_1D,GL_TEXTURE_MIN_FILTER,&value); CHECK(error()==GL_INVALID_ENUM && value==123);
 get(GL_TEXTURE_2D,GL_TEXTURE_BORDER_COLOR,&value); CHECK(error()==GL_INVALID_ENUM && value==123);
 get(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,NULL); CHECK(error()==GL_INVALID_VALUE);
 begin(GL_TRIANGLES); get(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,&value); end(); CHECK(error()==GL_INVALID_OPERATION && value==123);
 CHECK(DrvReleaseContext(ctx)); CHECK(DrvDeleteContext(ctx)); ReleaseDC(win,dc); DestroyWindow(win);
 puts("texture parameter float query passed"); return 0;
}
