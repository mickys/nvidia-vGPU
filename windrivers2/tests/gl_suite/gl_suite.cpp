#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <GL/wglext.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>
#include "wgl_platform.h"

namespace suite {
constexpr int N=128;
struct Color {int r,g,b,a=255;};
const Color black{0,0,0}, red{255,0,0}, green{0,255,0}, blue{0,0,255}, white{255,255,255};
static unsigned char image[N*N*4];
static bool captured=false,ready=false;
static void require(bool ok,const std::string &why){if(!ok)throw std::runtime_error(why);}
static void error_check(const char *where);
#include "platform.inc"
static void error_check(const char *where){
    GLenum e=glGetError();
    if(e){char s[200];snprintf(s,sizeof(s),"%s GL error=0x%x",where,e);throw std::runtime_error(s);}
}
static std::string checkpoint;
static void capture(){
    static unsigned char next[sizeof(image)];
    error_check("before readback");
    glPixelStorei(GL_PACK_ALIGNMENT,1);
    glReadPixels(0,0,N,N,GL_RGBA,GL_UNSIGNED_BYTE,next);
    error_check("RGBA readback");
    memcpy(image,next,sizeof(image));
    captured=true;
    std::string tmp=checkpoint+".tmp";
    FILE *f=fopen(tmp.c_str(),"wb");
    require(f,"cannot open PPM checkpoint");
    fprintf(f,"P6\n%d %d\n255\n",N,N);
    unsigned char row[N*3];
    for(int y=N-1;y>=0;y--){
        for(int x=0;x<N;x++)memcpy(row+3*x,image+4*(N*y+x),3);
        fwrite(row,1,sizeof(row),f);
    }
    bool written=!ferror(f);
    require(!fclose(f)&&written&&MoveFileExA(tmp.c_str(),checkpoint.c_str(),MOVEFILE_REPLACE_EXISTING),"cannot save PPM checkpoint");
}
static void pixel(int x,int y,Color c,int tol=0){
    const auto p=image+4*(y*N+x);const int v[]={c.r,c.g,c.b,c.a};
    for(int k=0;k<4;k++)if(std::abs(int(p[k])-v[k])>tol){
        char msg[220];snprintf(msg,sizeof(msg),"pixel=(%d,%d) expected=(%d,%d,%d,%d) actual=(%u,%u,%u,%u) tolerance=%d",
            x,y,c.r,c.g,c.b,c.a,p[0],p[1],p[2],p[3],tol);throw std::runtime_error(msg);}
}
static void rect(int x0,int y0,int x1,int y1,Color c,int tol=0){
    for(int y=y0;y<y1;y++)for(int x=x0;x<x1;x++)pixel(x,y,c,tol);
}
static void solid(Color c,int tol=0){capture();rect(0,0,N,N,c,tol);}
static void box(int l,int b,int r,int t,Color inside,Color outside=black){
    capture();for(int y=0;y<N;y++)for(int x=0;x<N;x++)pixel(x,y,x>=l&&x<r&&y>=b&&y<t?inside:outside);
}
template<typename T> T proc(const char *name){
    auto p=wgl_probe::lookup(name);require(wgl_probe::valid_proc(p),std::string("missing required entry ")+name);
    return reinterpret_cast<T>(p);
}
#define EXT(n) proc<PFNGL##n##PROC>
static void clear_color(Color c){glClearColor(c.r/255.f,c.g/255.f,c.b/255.f,c.a/255.f);glClear(GL_COLOR_BUFFER_BIT);}
#include "compat.inc"
#include "core.inc"
#include "wgl_context_case.inc"
#include "gl4.inc"
#include "app.inc"
struct Case{char group;const char *name;void (*run)();};
#include "cases.inc"

static int child(const Case &c){
    try{
        checkpoint=std::string(c.name)+".ppm";setup(c.group,c.name);ready=c.group!='C';
        const auto vendor=glGetString(GL_RENDERER);require(vendor && strstr((const char*)vendor,"OSVGPU"),"required OSVGPU renderer absent");
        if(ready){glViewport(0,0,N,N);clear_color(black);error_check("initial state");capture();}
        c.run();if(wgl_probe::current_context())error_check("after test");DeleteFileA(checkpoint.c_str());printf("DETAIL %s\n", case_detail.empty() ? "analytic checks passed" : case_detail.c_str());return 0;
    }catch(const std::exception &e){if(ready){try{while(glGetError()!=GL_NO_ERROR){}capture();}catch(const std::exception &snapshot){printf("readback: %s\n",snapshot.what());}}
        std::string detail=e.what();for(char &ch:detail)if(ch=='\r'||ch=='\n')ch=' ';
        printf("DETAIL %s%s\n",detail.c_str(),captured?"":" (no framebuffer checkpoint)");return 1;}
}
static DWORD launch(const char *exe,const Case &c,const std::string &dir,std::string &detail){
    std::string path=dir+"\\"+c.name+".log";
    SECURITY_ATTRIBUTES sa{sizeof(sa),nullptr,TRUE};
    HANDLE log=CreateFileA(path.c_str(),GENERIC_WRITE,FILE_SHARE_READ,&sa,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(log==INVALID_HANDLE_VALUE){detail="cannot create child log";return 1;}
    STARTUPINFOA si{};si.cb=sizeof(si);si.dwFlags=STARTF_USESTDHANDLES;si.hStdOutput=si.hStdError=log;
    PROCESS_INFORMATION pi{};
    std::string cmd="\""+std::string(exe)+"\" --child "+c.name;
    BOOL ok=CreateProcessA(exe,cmd.data(),nullptr,nullptr,TRUE,0,nullptr,dir.c_str(),&si,&pi);
    CloseHandle(log);if(!ok){detail="CreateProcess failed";return 1;}
    DWORD waited=WaitForSingleObject(pi.hProcess,30000),rc=1;
    if(waited!=WAIT_OBJECT_0){TerminateProcess(pi.hProcess,124);WaitForSingleObject(pi.hProcess,5000);rc=124;detail="watchdog expired; last completed readback retained if available";}
    else {GetExitCodeProcess(pi.hProcess,&rc);std::ifstream in(path);std::string line;detail="child exited without detail";
        while(std::getline(in,line))if(line.rfind("DETAIL ",0)==0)detail=line.substr(7);}
    CloseHandle(pi.hThread);CloseHandle(pi.hProcess);return rc;
}
}
int main(int argc,char **argv){
    using namespace suite;setvbuf(stdout,nullptr,_IONBF,0);SetErrorMode(SEM_NOGPFAULTERRORBOX|SEM_FAILCRITICALERRORS);
    if(argc==3 && !strcmp(argv[1],"--child")){for(auto &c:cases)if(!strcmp(c.name,argv[2]))return child(c);return 2;}
    if(argc!=2 || (strcmp(argv[1],"A") && strcmp(argv[1],"B") && strcmp(argv[1],"context") && strcmp(argv[1],"gl4") && strcmp(argv[1],"app"))){puts("usage: gl_suite.exe A|B|context|gl4|app");return 2;}
    const char group = !strcmp(argv[1], "gl4") ? 'G' : !strcmp(argv[1], "context") ? 'C' : !strcmp(argv[1], "app") ? 'P' : argv[1][0];
    char exe[32768],out[32768];if(!GetModuleFileNameA(nullptr,exe,sizeof(exe)))return 2;
    std::string folder="gl-suite-"+std::string(argv[1])+"-"+std::to_string(GetCurrentProcessId())+"-"+std::to_string(GetTickCount64());
    if(!GetFullPathNameA(folder.c_str(),sizeof(out),out,nullptr)||!CreateDirectoryA(out,nullptr))return 2;
    printf("artifacts=%s\n",out);unsigned pass=0,fail=0,skip=0;
    for(auto &c:cases)if(c.group==group){std::string detail;DWORD rc=launch(exe,c,out,detail);
        if(rc==0)++pass;else if(rc==77)++skip;else ++fail;
        printf("TEST %s %s rc=%lu detail=%s\n",c.name,rc==0?"PASS":rc==77?"SKIP":"FAIL",rc,detail.c_str());}
    printf("RESULT gl suite group=%s pass=%u fail=%u skip=%u\n",argv[1],pass,fail,skip);return fail!=0;
}
