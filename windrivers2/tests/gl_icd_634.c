#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <setupapi.h>
#include <tlhelp32.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <GL/wglext.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static int failures;
static int result(const char *step, int ok)
{
    printf("RESULT %s %s\n",step,ok?"PASS":"FAIL");
    failures+=!ok;
    return ok;
}

static HKEY adapter_key(const DISPLAY_DEVICEA *display)
{
    const GUID display_class={0x4d36e968,0xe325,0x11ce,{0xbf,0xc1,8,0,0x2b,0xe1,3,0x18}};
    HDEVINFO devices=SetupDiGetClassDevsA(&display_class,NULL,NULL,DIGCF_PRESENT);
    if(devices==INVALID_HANDLE_VALUE)return NULL;
    HKEY key=NULL;
    SP_DEVINFO_DATA info={.cbSize=sizeof(info)};
    for(DWORD i=0;SetupDiEnumDeviceInfo(devices,i,&info);++i){
        char ids[4096]={0},driver[512]={0};
        if(!SetupDiGetDeviceRegistryPropertyA(devices,&info,SPDRP_HARDWAREID,NULL,
                (BYTE *)ids,sizeof(ids)-2,NULL))continue;
        char instance[512]={0};
        int match=SetupDiGetDeviceInstanceIdA(devices,&info,instance,sizeof(instance),NULL) &&
                  !_stricmp(instance,display->DeviceID);
        for(char *id=ids;*id;id+=strlen(id)+1)
            if(!_stricmp(id,display->DeviceID))match=1;
        if(!match)continue;
        SetupDiGetDeviceRegistryPropertyA(devices,&info,SPDRP_DRIVER,NULL,(BYTE *)driver,sizeof(driver),NULL);
        printf("adapter_class_key=HKLM\\SYSTEM\\CurrentControlSet\\Control\\Class\\%s\n",driver);
        key=SetupDiOpenDevRegKey(devices,&info,DICS_FLAG_GLOBAL,0,DIREG_DRV,KEY_QUERY_VALUE);
        if(key==INVALID_HANDLE_VALUE)key=NULL;
        break;
    }
    SetupDiDestroyDeviceInfoList(devices);
    return key;
}

static void registry(const DISPLAY_DEVICEA *display,char *path,DWORD capacity)
{
    HKEY key=adapter_key(display);
    DWORD type=0,size=capacity;
    LONG rc=key?RegQueryValueExA(key,"OpenGLDriverName",NULL,&type,(BYTE *)path,&size):ERROR_FILE_NOT_FOUND;
    printf("OpenGLDriverName type=%lu status=%ld value=%s\n",type,rc,rc==ERROR_SUCCESS && type==REG_SZ?path:"(absent)");
    result("OpenGLDriverName",rc==ERROR_SUCCESS && type==REG_SZ && *path);
    const char *names[]={"OpenGLVersion","OpenGLFlags"};
    for(unsigned i=0;i<2;++i){
        DWORD value=0;size=sizeof(value);type=0;
        rc=key?RegQueryValueExA(key,names[i],NULL,&type,(BYTE *)&value,&size):ERROR_FILE_NOT_FOUND;
        printf("%s type=%lu status=%ld value=%lu\n",names[i],type,rc,value);
        result(names[i],rc==ERROR_SUCCESS && type==REG_DWORD && size==sizeof(value) && value==1);
    }
    if(key)RegCloseKey(key);
}

static int file_id(const char *path,BY_HANDLE_FILE_INFORMATION *id)
{
    HANDLE f=CreateFileA(path,FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
                         NULL,OPEN_EXISTING,0,NULL);
    if(f==INVALID_HANDLE_VALUE)return 0;
    int ok=GetFileInformationByHandle(f,id);CloseHandle(f);return ok;
}

static void identity(const char *profile,const char *expected)
{
    const char *vendor=(const char *)glGetString(GL_VENDOR);
    const char *renderer=(const char *)glGetString(GL_RENDERER);
    const char *version=(const char *)glGetString(GL_VERSION);
    printf("%s GL_VENDOR=%s GL_RENDERER=%s GL_VERSION=%s\n",profile,
           vendor?vendor:"(null)",renderer?renderer:"(null)",version?version:"(null)");
    result("GL_identity",vendor && renderer && version && strstr(renderer,"OSVGPU"));
    HMODULE dispatch=NULL,strings=NULL;
    if(renderer)GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,renderer,&strings);
    PROC fn=wglGetProcAddress("glCreateShader");
    if(fn)GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                             (LPCSTR)(uintptr_t)fn,&dispatch);
    HANDLE snap=CreateToolhelp32Snapshot(TH32CS_SNAPMODULE,GetCurrentProcessId());
    MODULEENTRY32 entry={.dwSize=sizeof(entry)};
    BY_HANDLE_FILE_INFORMATION registered={0},loaded={0};
    int found=0,backs_context=0,have_file=file_id(expected,&registered);
    if(snap!=INVALID_HANDLE_VALUE){
        for(BOOL ok=Module32First(snap,&entry);ok;ok=Module32Next(snap,&entry)){
            printf("module=%s%s%s\n",entry.szExePath,dispatch==entry.hModule?" [glCreateShader]":"",
                   strings==entry.hModule?" [GL_RENDERER]":"");
            if(!_stricmp(entry.szModule,"osvgpu-gl-icd.dll") && have_file && file_id(entry.szExePath,&loaded) &&
               registered.dwVolumeSerialNumber==loaded.dwVolumeSerialNumber &&
               registered.nFileIndexHigh==loaded.nFileIndexHigh && registered.nFileIndexLow==loaded.nFileIndexLow){
                found=1;backs_context=dispatch==entry.hModule || strings==entry.hModule;
            }
        }
        CloseHandle(snap);
    }
    result("registered_ICD_loaded",found);
    result("context_module",backs_context);
}

#define LOAD(type,name) type name=(type)(void *)wglGetProcAddress(#name); if(!result(#name,name!=NULL))return 0
static int core_triangle(void)
{
    LOAD(PFNGLCREATESHADERPROC,glCreateShader);
    LOAD(PFNGLSHADERSOURCEPROC,glShaderSource);
    LOAD(PFNGLCOMPILESHADERPROC,glCompileShader);
    LOAD(PFNGLGETSHADERIVPROC,glGetShaderiv);
    LOAD(PFNGLGETSHADERINFOLOGPROC,glGetShaderInfoLog);
    LOAD(PFNGLCREATEPROGRAMPROC,glCreateProgram);
    LOAD(PFNGLATTACHSHADERPROC,glAttachShader);
    LOAD(PFNGLLINKPROGRAMPROC,glLinkProgram);
    LOAD(PFNGLGETPROGRAMIVPROC,glGetProgramiv);
    LOAD(PFNGLGETPROGRAMINFOLOGPROC,glGetProgramInfoLog);
    LOAD(PFNGLUSEPROGRAMPROC,glUseProgram);
    LOAD(PFNGLGENVERTEXARRAYSPROC,glGenVertexArrays);
    LOAD(PFNGLBINDVERTEXARRAYPROC,glBindVertexArray);
    const char *sources[]={"#version 330 core\nvoid main(){vec2 p=vec2(-.8,-.8);"
        "if(gl_VertexID==1)p=vec2(.8,-.8);if(gl_VertexID==2)p=vec2(0.,.8);gl_Position=vec4(p,0.,1.);}",
        "#version 330 core\nout vec4 pixel;void main(){pixel=vec4(0.,1.,0.,1.);}"};
    GLuint program=glCreateProgram(),vao;
    GLint ok=0;
    for(int i=0;i<2;++i){
        GLuint shader=glCreateShader(i?GL_FRAGMENT_SHADER:GL_VERTEX_SHADER);
        glShaderSource(shader,1,&sources[i],NULL);glCompileShader(shader);glGetShaderiv(shader,GL_COMPILE_STATUS,&ok);
        if(!ok){char log[2048]={0};glGetShaderInfoLog(shader,sizeof(log),NULL,log);puts(log);}
        if(!result(i?"fragment_compile":"vertex_compile",ok))return 0;
        glAttachShader(program,shader);
    }
    glLinkProgram(program);glGetProgramiv(program,GL_LINK_STATUS,&ok);
    if(!ok){char log[2048]={0};glGetProgramInfoLog(program,sizeof(log),NULL,log);puts(log);}
    if(!result("link",ok))return 0;
    glUseProgram(program);glGenVertexArrays(1,&vao);glBindVertexArray(vao);
    glDrawArrays(GL_TRIANGLES,0,3);
    return glGetError()==GL_NO_ERROR;
}

static void frame(HDC dc,int core)
{
    glViewport(0,0,64,64);glClearColor(0,0,0,1);glClear(GL_COLOR_BUFFER_BIT);
    int ok=1;
    if(core)ok=core_triangle();
    else {
        glBegin(GL_TRIANGLES);glColor3f(1,0,0);
        glVertex2f(-.8f,-.8f);glVertex2f(.8f,-.8f);glVertex2f(0,.8f);glEnd();
        ok=glGetError()==GL_NO_ERROR;
    }
    result(core?"core_draw":"default_draw",ok);
    GLubyte inside[4]={0},outside[4]={0};
    glReadBuffer(GL_BACK);
    glReadPixels(32,32,1,1,GL_RGBA,GL_UNSIGNED_BYTE,inside);
    glReadPixels(1,62,1,1,GL_RGBA,GL_UNSIGNED_BYTE,outside);
    printf("pixel center=%u,%u,%u background=%u,%u,%u\n",inside[0],inside[1],inside[2],
           outside[0],outside[1],outside[2]);
    result(core?"core_pixels":"default_pixels",glGetError()==GL_NO_ERROR && inside[core?1:0]>250 &&
           inside[core?0:1]<5 && inside[2]<5 && outside[0]<5 && outside[1]<5 && outside[2]<5);
    result(core?"core_swap":"default_swap",SwapBuffers(dc));
}

int main(void)
{
    setvbuf(stdout,NULL,_IONBF,0);
    DISPLAY_DEVICEA display={.cb=sizeof(display)};DEVMODEA mode={.dmSize=sizeof(mode)};
    int found=0;
    for(DWORD i=0;EnumDisplayDevicesA(NULL,i,&display,0);++i){
        if((display.StateFlags&DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) &&
           (strstr(display.DeviceString,"Open Source vGPU") ||
            !_strnicmp(display.DeviceID,"PCI\\VEN_10DE&DEV_26B1&SUBSYS_170E10DE",sizeof("PCI\\VEN_10DE&DEV_26B1&SUBSYS_170E10DE")-1)) &&
           EnumDisplaySettingsA(display.DeviceName,ENUM_CURRENT_SETTINGS,&mode)){found=1;break;}
    }
    if(!result("active_adapter",found))return 1;
    printf("adapter=%s hardware=%s\n",display.DeviceName,display.DeviceID);
    char path[2048]={0};registry(&display,path,sizeof(path)-1);
    WNDCLASSA wc={.style=CS_OWNDC,.lpfnWndProc=DefWindowProcA,.hInstance=GetModuleHandleA(NULL),
                  .lpszClassName="GlIcd634"};
    if(!result("RegisterClass",RegisterClassA(&wc)!=0))return 1;
    HWND win=CreateWindowA(wc.lpszClassName,"ICD 634",WS_POPUP|WS_VISIBLE,mode.dmPosition.x+8,mode.dmPosition.y+8,
                           64,64,NULL,NULL,wc.hInstance,NULL);
    if(!result("CreateWindow",win!=NULL))return 1;
    HDC dc=GetDC(win);if(!result("GetDC",dc!=NULL))return 1;
    PIXELFORMATDESCRIPTOR request={.nSize=sizeof(request),.nVersion=1,
        .dwFlags=PFD_DRAW_TO_WINDOW|PFD_SUPPORT_OPENGL|PFD_DOUBLEBUFFER,.iPixelType=PFD_TYPE_RGBA,
        .cColorBits=24,.cAlphaBits=8,.cDepthBits=24,.cStencilBits=8},pfd={0};
    int format=ChoosePixelFormat(dc,&request);
    if(!result("ChoosePixelFormat",format>0))return 1;
    if(!result("DescribePixelFormat",DescribePixelFormat(dc,format,sizeof(pfd),&pfd)>0))return 1;
    printf("format=%d flags=%lx rgba=%u/%u/%u/%u depth=%u stencil=%u\n",format,pfd.dwFlags,
           pfd.cRedBits,pfd.cGreenBits,pfd.cBlueBits,pfd.cAlphaBits,pfd.cDepthBits,pfd.cStencilBits);
    result("hardware_RGBA8_D24S8",(pfd.dwFlags&request.dwFlags)==request.dwFlags && !(pfd.dwFlags&PFD_GENERIC_FORMAT) &&
        pfd.cRedBits==8 && pfd.cGreenBits==8 && pfd.cBlueBits==8 && pfd.cAlphaBits==8 && pfd.cDepthBits==24 && pfd.cStencilBits==8);
    if(!result("SetPixelFormat",SetPixelFormat(dc,format,&pfd)))return 1;
    HGLRC boot=wglCreateContext(dc);if(!result("default_create",boot!=NULL))return 1;
    if(!result("default_current",wglMakeCurrent(dc,boot)))return 1;
    identity("default",path);frame(dc,0);
    PFNWGLCREATECONTEXTATTRIBSARBPROC create=(void *)wglGetProcAddress("wglCreateContextAttribsARB");
    HGLRC core=NULL;
    if(result("wglCreateContextAttribsARB",create!=NULL)){
        const int defaults[]={0};
        HGLRC compat=create(dc,NULL,defaults);
        if(result("GLFW_default_create",compat!=NULL))result("GLFW_default_delete",wglDeleteContext(compat));
        const int attrs[]={WGL_CONTEXT_MAJOR_VERSION_ARB,3,WGL_CONTEXT_MINOR_VERSION_ARB,3,
                          WGL_CONTEXT_PROFILE_MASK_ARB,WGL_CONTEXT_CORE_PROFILE_BIT_ARB,0};
        core=create(dc,NULL,attrs);
    }
    if(result("core_create",core!=NULL) && result("core_current",wglMakeCurrent(dc,core))){
        identity("core",path);
        GLint profile=0;glGetIntegerv(GL_CONTEXT_PROFILE_MASK,&profile);
        const char *version=(const char *)glGetString(GL_VERSION);
        result("core_3_3",profile==GL_CONTEXT_CORE_PROFILE_BIT && version && !strncmp(version,"3.3",3));
        frame(dc,1);
    }
    result("unbind",wglMakeCurrent(NULL,NULL));
    if(core)result("core_delete",wglDeleteContext(core));
    result("default_delete",wglDeleteContext(boot));
    ReleaseDC(win,dc);DestroyWindow(win);
    printf("RESULT gl_icd_634 %s\n",failures?"FAIL":"PASS");return failures!=0;
}
