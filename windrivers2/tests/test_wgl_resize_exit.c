#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include "native_harness/harness.h"
#include <stdint.h>
#include <string.h>

enum { width = 32, height = 16 };
static int generic_callback_rgb, armed, callback_seen, callback_dimensions, callback_pixel_exact;
static int callback_old_width, callback_old_height, callback_new_width, callback_new_height;
static unsigned callback_pixel[4], callback_gl_error;
static const GLubyte green[4] = {0,255,0,255};
static LRESULT CALLBACK proc(HWND wnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_SIZE && armed) {
        RECT client = {0}; GLint before[4] = {0}; GLubyte pixel[4] = {0};
        callback_seen = 1;
        glGetIntegerv(GL_VIEWPORT, before);
        callback_dimensions = GetClientRect(wnd, &client) && before[2] == width && before[3] == height &&
            client.right == width*2 && client.bottom == height*2 &&
            LOWORD(lp) == width*2 && HIWORD(lp) == height*2;
        if (callback_dimensions) {
            glViewport(0,0,client.right,client.bottom);
            glClearColor(0,1,0,1); glClear(GL_COLOR_BUFFER_BIT);
            glReadPixels(client.right-1,client.bottom-1,1,1,GL_RGBA,GL_UNSIGNED_BYTE,pixel);
            callback_gl_error=(unsigned)glGetError();
            callback_pixel_exact = callback_gl_error==GL_NO_ERROR && memcmp(pixel,green,generic_callback_rgb?3:4)==0;
        }
        callback_old_width=before[2]; callback_old_height=before[3];
        callback_new_width=client.right; callback_new_height=client.bottom;
        for (int j=0;j<4;j++) callback_pixel[j]=pixel[j];

    }
    return DefWindowProcW(wnd,msg,wp,lp);
}
struct resize_args {
    bool generic;
    const char *display;
    const char *adapter;
    const char *receipt;
};

static int parse_resize(int argc, char *const argv[], void *data)
{
    (void)argc;
    struct resize_args *args = data;
    const char *arg = argv[0];
    if (!args->generic && !strcmp(arg, "--generic")) args->generic = true;
    else if (!args->display && !strncmp(arg, "--display=", 10) && arg[10])
        args->display = arg + 10;
    else if (!args->adapter && !strncmp(arg, "--adapter=", 10) && arg[10])
        args->adapter = arg + 10;
    else if (!args->receipt && !strncmp(arg, "--receipt=", 10) && arg[10])
        args->receipt = arg + 10;
    else return 0;
    return 1;
}

static int finish(const char *label, int status)
{
    probe_result(stdout, label, status == 0);
    return probe_finish(stdout, status);
}

static int resize_probe(int generic, const WCHAR *display, const WCHAR *adapter,
                        const WCHAR *receipt)
{
    DISPLAY_DEVICEW dd={0}; dd.cb=sizeof(dd); DEVMODEW mode={0}; mode.dmSize=sizeof(mode);
    int matched=0;
    for (DWORD i=0; EnumDisplayDevicesW(NULL,i,&dd,0);i++) {
        if (!lstrcmpiW(dd.DeviceName,display) && !lstrcmpW(dd.DeviceString,adapter) &&
            (dd.StateFlags&DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) &&
            EnumDisplaySettingsExW(dd.DeviceName,ENUM_CURRENT_SETTINGS,&mode,0) &&
            mode.dmPelsWidth>=width*2 && mode.dmPelsHeight>=height*2) {matched=1;break;}
        ZeroMemory(&dd,sizeof(dd)); dd.cb=sizeof(dd);
    }
    if (!matched) return 4;
    generic_callback_rgb=generic;
    WNDCLASSW wc={0}; wc.style=CS_OWNDC; wc.lpfnWndProc=proc;
    wc.hInstance=GetModuleHandleW(NULL); wc.lpszClassName=L"OSVGPU focused resize";
    if (!RegisterClassW(&wc)) return 10;
    HWND wnd=CreateWindowExW(WS_EX_TOPMOST|WS_EX_TOOLWINDOW,wc.lpszClassName,
                           L"OSVGPU focused resize",WS_POPUP,
                           mode.dmPosition.x+16,mode.dmPosition.y+16,width,height,
                           NULL,NULL,wc.hInstance,NULL);
    if (!wnd) return 11;
    ShowWindow(wnd,SW_SHOWNOACTIVATE);
    UpdateWindow(wnd);
    RECT wr={0}, intersection={0}; MONITORINFOEXW mi={0}; mi.cbSize=sizeof(mi);
    HMONITOR mon=MonitorFromWindow(wnd,MONITOR_DEFAULTTONULL);
    if (!IsWindowVisible(wnd) || !mon || !GetMonitorInfoW(mon,(MONITORINFO*)&mi) ||
        lstrcmpiW(mi.szDevice,dd.DeviceName) || !GetWindowRect(wnd,&wr) ||
        !IntersectRect(&intersection,&wr,&mi.rcMonitor) ||
        intersection.right<=intersection.left || intersection.bottom<=intersection.top) return 27;
    HDC dc=GetDC(wnd); if (!dc) return 12;
    PIXELFORMATDESCRIPTOR pfd={0}, selected={0}; int format=0;
    int count=DescribePixelFormat(dc,1,sizeof(pfd),&pfd);
    if (count<1) return 13;
    int limit=count<64?count:64;
    for (int i=1;i<=limit;i++) {
        if (!DescribePixelFormat(dc,i,sizeof(pfd),&pfd)) continue;
        DWORD required=PFD_DRAW_TO_WINDOW|PFD_SUPPORT_OPENGL;
        int candidate=(pfd.dwFlags&required)==required &&
            !!(pfd.dwFlags&PFD_GENERIC_FORMAT)==generic &&
            !(pfd.dwFlags&PFD_GENERIC_ACCELERATED) && pfd.iPixelType==PFD_TYPE_RGBA &&
            pfd.cRedBits>=8 && pfd.cGreenBits>=8 && pfd.cBlueBits>=8 &&
            (generic || pfd.cAlphaBits>=8);
        if (candidate && !format) {format=i; selected=pfd;}
    }
    if (!format) return 13;
    if (!SetPixelFormat(dc,format,&selected)) return 14;
    HGLRC rc=wglCreateContext(dc); if (!rc) return 15;
    if (!wglMakeCurrent(dc,rc)) return 16;
    const char *renderer=(const char*)glGetString(GL_RENDERER);
    if (!renderer || strcmp(renderer,generic?"GDI Generic":"OSVGPU hardware ICD (D3D11 triangle)")) return 17;
    if (!generic) {
        HMODULE icd=NULL; WCHAR path[32768];
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|
             GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,(LPCWSTR)renderer,&icd)) return 18;
        if (!GetModuleFileNameW(icd,path,32768)) return 19;
        WCHAR expected[32768]; DWORD len=GetEnvironmentVariableW(L"OSVGPU_EXPECT_ICD",expected,32768);
        if (!len || len>=32768 || CompareStringOrdinal(path,-1,expected,-1,TRUE)!=CSTR_EQUAL) return 20;
    }
    glViewport(0,0,width,height); glClearColor(1,0,0,1); glClear(GL_COLOR_BUFFER_BIT);
    GLubyte pixel[4]={0}; const GLubyte red[4]={255,0,0,255};
    glReadPixels(width-1,height-1,1,1,GL_RGBA,GL_UNSIGNED_BYTE,pixel);
    GLubyte before_pixel[4]; memcpy(before_pixel,pixel,4);
    int before_exact=glGetError()==GL_NO_ERROR && memcmp(pixel,red,generic?3:4)==0;

    armed=1; BOOL moved=SetWindowPos(wnd,NULL,0,0,width*2,height*2,
                                     SWP_NOMOVE|SWP_NOZORDER|SWP_NOACTIVATE);
    armed=0;
    if (!moved) return 22;
    RECT client={0}; if (!GetClientRect(wnd,&client) || client.right!=width*2 || client.bottom!=height*2) return 23;
    if (!IsWindowVisible(wnd) || MonitorFromWindow(wnd,MONITOR_DEFAULTTONULL)!=mon ||
        !GetWindowRect(wnd,&wr) || !IntersectRect(&intersection,&wr,&mi.rcMonitor) ||
        intersection.right<=intersection.left || intersection.bottom<=intersection.top) return 28;
    glViewport(0,0,client.right,client.bottom); glClearColor(0,1,0,1); glClear(GL_COLOR_BUFFER_BIT);
    memset(pixel,0,sizeof(pixel));
    glReadPixels(width*2-1,height*2-1,1,1,GL_RGBA,GL_UNSIGNED_BYTE,pixel);
    GLubyte post_pixel[4]; memcpy(post_pixel,pixel,4);
    int post_exact=glGetError()==GL_NO_ERROR && memcmp(pixel,green,generic?3:4)==0;
    wglMakeCurrent(NULL,NULL); wglDeleteContext(rc); ReleaseDC(wnd,dc); DestroyWindow(wnd);
    int code = !before_exact ? 29 : !callback_seen ? 24 :
        !callback_dimensions ? 25 : !callback_pixel_exact ? 30 : !post_exact ? 26 : 0;
    char record[512];
    int len=wsprintfA(record,
        "code=%d generic=%d format=%d pfd_count=%d before=%d before_rgba=%02x%02x%02x%02x callback_seen=%d callback_dimensions=%d callback_exact=%d old=%dx%d new=%dx%d callback_rgba=%02x%02x%02x%02x callback_gl_error=%u post=%d post_rgba=%02x%02x%02x%02x\n",
        code,generic,format,count,before_exact,before_pixel[0],before_pixel[1],before_pixel[2],before_pixel[3],
        callback_seen,callback_dimensions,callback_pixel_exact,callback_old_width,callback_old_height,
        callback_new_width,callback_new_height,callback_pixel[0],callback_pixel[1],callback_pixel[2],callback_pixel[3],
        callback_gl_error,post_exact,post_pixel[0],post_pixel[1],post_pixel[2],post_pixel[3]);
    if (len<=0 || (size_t)len>=sizeof(record)) return 31;
    HANDLE file=CreateFileW(receipt,GENERIC_WRITE,0,NULL,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,NULL);
    if (file==INVALID_HANDLE_VALUE) return 32;
    DWORD written=0; BOOL ok=WriteFile(file,record,(DWORD)len,&written,NULL);
    if (!CloseHandle(file) || !ok || written!=(DWORD)len) return 33;
    return code;
}

int main(int argc, char **argv)
{
    struct resize_args args = {0};
    struct probe_options options;
    WCHAR display[32], adapter[128], receipt[MAX_PATH];
    char default_receipt[MAX_PATH];
    if (!probe_parse(argc, argv, parse_resize, &args, &options) ||
        options.adapter != PROBE_OURS || !args.display || !args.adapter)
        return finish("arguments", 2);
    if (!args.receipt && options.out_dir) {
        const int length = snprintf(default_receipt, sizeof(default_receipt),
            "%s\\wgl-resize.txt", options.out_dir);
        if (length > 0 && (size_t)length < sizeof(default_receipt))
            args.receipt = default_receipt;
    }
    if (!args.receipt ||
        !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, args.receipt, -1, receipt, MAX_PATH) ||
        wcslen(receipt) < 4 || receipt[1] != L':' || receipt[2] != L'\\' ||
        !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, args.display, -1, display, 32) ||
        !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, args.adapter, -1, adapter, 128))
        return finish("arguments", 2);
    if (args.generic && probe_running_under_wine())
        return finish("reference setup", 2);

    const int detail = resize_probe(args.generic, display, adapter, receipt);
    if (detail)
        fprintf(stderr, "WGL resize detail=%d\n", detail);
    if ((detail > 0 && detail <= 20) || detail == 27 || detail >= 31)
        return finish("resize setup", 2);
    return finish("wgl resize", detail ? 1 : 0);
}
