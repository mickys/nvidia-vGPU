#include <windows.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <GL/wglext.h>
#include <stdio.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "line %d: %s\n", __LINE__, #expr); return 1; } } while (0)
#define LOAD(type, name) type name = (type)(void *)wglGetProcAddress(#name); CHECK(name)

#include <stdint.h>
#include "gl_core_quad.h"
#include "gl_core_round4.h"
#include "gl_core_scene.h"

static int run_probe(int piece)
{
    DISPLAY_DEVICEA display = { .cb = sizeof(display) };
    DEVMODEA mode = { .dmSize = sizeof(mode) };
    int found = 0;
    for (DWORD i = 0; EnumDisplayDevicesA(NULL,i,&display,0); ++i) {
        if ((display.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) &&
            strstr(display.DeviceString,"Open Source vGPU") &&
            EnumDisplaySettingsA(display.DeviceName,ENUM_CURRENT_SETTINGS,&mode)) { found = 1; break; }
    }
    CHECK(found);
    HWND window = CreateWindowA("STATIC","GL core probe",WS_POPUP|WS_VISIBLE,
        mode.dmPosition.x+8,mode.dmPosition.y+8,64,64,NULL,NULL,NULL,NULL);
    CHECK(window);
    HDC dc = GetDC(window);
    PIXELFORMATDESCRIPTOR pfd = { .nSize = sizeof(pfd), .nVersion = 1,
        .dwFlags = PFD_DRAW_TO_WINDOW|PFD_SUPPORT_OPENGL|PFD_DOUBLEBUFFER, .cColorBits = 32 };
    if(piece==10) pfd.cDepthBits=24;
    int format = ChoosePixelFormat(dc,&pfd);
    CHECK(format && SetPixelFormat(dc,format,&pfd));
    HGLRC boot = wglCreateContext(dc);
    CHECK(boot && wglMakeCurrent(dc,boot));
    CHECK(strstr((const char *)glGetString(GL_RENDERER),"OSVGPU"));
    if(piece==18) {
        CHECK(compat_scene()==0);wglMakeCurrent(NULL,NULL);wglDeleteContext(boot);
        ReleaseDC(window,dc);DestroyWindow(window);puts("PASS gl-core-18");return 0;
    }
    LOAD(PFNWGLGETEXTENSIONSSTRINGARBPROC,wglGetExtensionsStringARB);
    const char *extensions = wglGetExtensionsStringARB(dc);
    CHECK(extensions && strstr(extensions,"WGL_ARB_create_context_profile"));
    LOAD(PFNWGLCREATECONTEXTATTRIBSARBPROC,wglCreateContextAttribsARB);
    const int attrs[] = { WGL_CONTEXT_MAJOR_VERSION_ARB,3,WGL_CONTEXT_MINOR_VERSION_ARB,3,
        WGL_CONTEXT_PROFILE_MASK_ARB,WGL_CONTEXT_CORE_PROFILE_BIT_ARB,0 };
    HGLRC core = wglCreateContextAttribsARB(dc,NULL,attrs);
    CHECK(core && wglMakeCurrent(dc,core));
    GLint profile = 0;
    glGetIntegerv(GL_CONTEXT_PROFILE_MASK,&profile);
    CHECK(profile == GL_CONTEXT_CORE_PROFILE_BIT && !strncmp((const char *)glGetString(GL_VERSION),"3.3",3));
    if(piece==17) CHECK(timer_blit()==0);
    else if(piece>=10) CHECK(scene_probe(piece)==0);
    if (piece >= 4 && piece <= 9) CHECK(quad_probe(piece)==0);
    if (piece >= 2 && piece <= 3) {
        LOAD(PFNGLCREATESHADERPROC,glCreateShader);
        LOAD(PFNGLSHADERSOURCEPROC,glShaderSource);
        LOAD(PFNGLCOMPILESHADERPROC,glCompileShader);
        LOAD(PFNGLGETSHADERIVPROC,glGetShaderiv);
        LOAD(PFNGLCREATEPROGRAMPROC,glCreateProgram);
        LOAD(PFNGLATTACHSHADERPROC,glAttachShader);
        LOAD(PFNGLLINKPROGRAMPROC,glLinkProgram);
        LOAD(PFNGLGETPROGRAMIVPROC,glGetProgramiv);
        LOAD(PFNGLUSEPROGRAMPROC,glUseProgram);
        const char *src[] = {
            "#version 330 core\nlayout(location=0) in vec4 pos; layout(location=1) in vec4 tint;"
            "out vec4 shade; void main(){gl_Position=pos; shade=tint;}",
            "#version 330 core\nin vec4 shade; out vec4 pixel; void main(){pixel=shade;}"
        };
        GLuint program = glCreateProgram();
        GLint ok = 0;
        GLuint invalid = glCreateShader(GL_VERTEX_SHADER);
        const char *bad = "#version 330 core\nvoid main(){gl_Position=;}";
        glShaderSource(invalid,1,&bad,NULL);
        glCompileShader(invalid);
        glGetShaderiv(invalid,GL_COMPILE_STATUS,&ok);
        CHECK(!ok);
        for (int i=0; i<2; ++i) {
            GLuint shader = glCreateShader(i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
            glShaderSource(shader,1,&src[i],NULL);
            glCompileShader(shader);
            glGetShaderiv(shader,GL_COMPILE_STATUS,&ok);
            CHECK(ok);
            glAttachShader(program,shader);
        }
        glLinkProgram(program);
        glGetProgramiv(program,GL_LINK_STATUS,&ok);
        CHECK(ok);
        glUseProgram(program);
    }
    if (piece == 3) {
        LOAD(PFNGLGENVERTEXARRAYSPROC,glGenVertexArrays);
        LOAD(PFNGLBINDVERTEXARRAYPROC,glBindVertexArray);
        LOAD(PFNGLGENBUFFERSPROC,glGenBuffers);
        LOAD(PFNGLBINDBUFFERPROC,glBindBuffer);
        LOAD(PFNGLBUFFERDATAPROC,glBufferData);
        LOAD(PFNGLVERTEXATTRIBPOINTERPROC,glVertexAttribPointer);
        LOAD(PFNGLENABLEVERTEXATTRIBARRAYPROC,glEnableVertexAttribArray);
        const float data[][6] = {{-1,-1,1,0,0,1},{1,-1,0,1,0,1},{0,1,0,0,1,1}};
        GLuint vao,buffer;
        glGenVertexArrays(1,&vao); glBindVertexArray(vao);
        glGenBuffers(1,&buffer); glBindBuffer(GL_ARRAY_BUFFER,buffer);
        glBufferData(GL_ARRAY_BUFFER,sizeof(data),data,GL_STATIC_DRAW);
        glVertexAttribPointer(0,2,GL_FLOAT,GL_FALSE,sizeof(data[0]),NULL);
        glVertexAttribPointer(1,4,GL_FLOAT,GL_FALSE,sizeof(data[0]),(void *)(2*sizeof(float)));
        glEnableVertexAttribArray(0); glEnableVertexAttribArray(1);
        glViewport(0,0,64,64);
        glClearColor(0,0,0,1); glClear(GL_COLOR_BUFFER_BIT);
        glDrawArrays(GL_TRIANGLES,0,3);
        unsigned char rgb[4];
        glReadPixels(32,32,1,1,GL_RGBA,GL_UNSIGNED_BYTE,rgb);
        CHECK(rgb[0]>=59 && rgb[0]<=65 && rgb[1]>=63 && rgb[1]<=69 && rgb[2]>=126 && rgb[2]<=132);
        glReadPixels(1,62,1,1,GL_RGBA,GL_UNSIGNED_BYTE,rgb);
        CHECK(!rgb[0] && !rgb[1] && !rgb[2]);
    }
    CHECK(glGetError()==GL_NO_ERROR);
    CHECK(wglMakeCurrent(NULL,NULL) && wglDeleteContext(core) && wglDeleteContext(boot));
    ReleaseDC(window,dc); DestroyWindow(window);
    printf("PASS gl-core-%d\n",piece);
    return 0;
}
