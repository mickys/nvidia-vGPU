// SPDX-License-Identifier: MIT
// Card #586: why Edge's GPU process finds its D3D11 device removed.
//
// With a driver built with OSVGPU_DDI_TRACE (profile "trace") the user-mode
// driver writes one log per process to C:\ProgramData\osvgpu\trace when that
// folder exists. This program makes the folder writable for a sandboxed GPU
// process, then:
//   A  makes a D3D11 device as ANGLE does and calls DCompositionCreateDevice3,
//      -2 and DCompositionCreateDevice on it, printing GetDeviceRemovedReason
//      after each;
//   B  runs Edge on a WebGL page twice (GPU sandbox on, then off);
//   C  prints each trace log's SetErrorCb/refused lines with the lines before
//      the first one, and copies the logs and chrome_debug.log to
//      ROUNDS_OUT_DIR;
//   D  prints recent System, Application and DxgKrnl events.
// It judges nothing but its own setup: exit 0 with "RESULT edge gpu trace DONE".
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

const char trace_dir[] = "C:\\ProgramData\\osvgpu\\trace";

std::string out_dir()
{
    const char *out = getenv("ROUNDS_OUT_DIR");
    if (out && *out) return out;
    char temp[MAX_PATH] = ".";
    GetTempPathA(sizeof(temp), temp);
    return temp;
}

void run(const std::string &command)
{
    printf("RUN %s\n", command.c_str());
    FILE *pipe = _popen((command + " 2>&1").c_str(), "r");
    if (!pipe) {
        printf("RUN failed to start\n");
        return;
    }
    char line[1024];
    unsigned lines = 0;
    while (fgets(line, sizeof(line), pipe))
        if (++lines <= 400) fputs(line, stdout);
    const int status = _pclose(pipe);
    printf("RUN exit=%d lines=%u\n", status, lines);
}

std::vector<std::string> read_lines(const std::string &path, size_t limit)
{
    std::vector<std::string> lines;
    FILE *file = fopen(path.c_str(), "rb");
    if (!file) return lines;
    std::string data(limit, '\0');
    data.resize(fread(&data[0], 1, limit, file));
    fclose(file);
    size_t start = 0;
    while (start < data.size()) {
        size_t end = data.find('\n', start);
        if (end == std::string::npos) end = data.size();
        std::string line = data.substr(start, end - start);
        while (!line.empty() && (line.back() == '\r' || line.back() == '\0')) line.pop_back();
        lines.push_back(line);
        start = end + 1;
    }
    return lines;
}

bool interesting(const std::string &line)
{
    if (line.find("MakeResidentCb") == std::string::npos && line.find(" 0x8") != std::string::npos) return true;
    return line.find("SetErrorCb") != std::string::npos || line.find("efused") != std::string::npos ||
        line.find("Load shader compiler") != std::string::npos ||
        line.find("D3D11 stub") != std::string::npos || line.find("failed") != std::string::npos ||
        line.find("rejected") != std::string::npos;
}

void report_trace_logs(const std::string &out)
{
    WIN32_FIND_DATAA found;
    HANDLE find = FindFirstFileA((std::string(trace_dir) + "\\*.log").c_str(), &found);
    if (find == INVALID_HANDLE_VALUE) {
        printf("TRACE no logs in %s error=%lu\n", trace_dir, GetLastError());
        return;
    }
    do {
        const std::string path = std::string(trace_dir) + "\\" + found.cFileName;
        const std::vector<std::string> lines = read_lines(path, 48u << 20);
        printf("TRACE file=%s bytes=%lu lines=%zu\n", found.cFileName, found.nFileSizeLow, lines.size());
        size_t first = lines.size();
        unsigned shown = 0, hits = 0;
        for (size_t i = 0; i < lines.size(); ++i) {
            if (!interesting(lines[i])) continue;
            ++hits;
            if (lines[i].find("SetErrorCb status") != std::string::npos && first == lines.size()) first = i;
            if (shown < 120) {
                printf("TRACE %s:%zu: %s\n", found.cFileName, i + 1, lines[i].c_str());
                ++shown;
            }
        }
        printf("TRACE file=%s hits=%u first_set_error_line=%zu\n", found.cFileName, hits,
            first == lines.size() ? (size_t)0 : first + 1);
        if (first != lines.size()) {
            const size_t from = first > 150 ? first - 150 : 0;
            const size_t to = first + 12 < lines.size() ? first + 12 : lines.size();
            for (size_t i = from; i < to; ++i)
                printf("CONTEXT %s:%zu: %s\n", found.cFileName, i + 1, lines[i].c_str());
        } else {
            const size_t from = lines.size() > 30 ? lines.size() - 30 : 0;
            for (size_t i = from; i < lines.size(); ++i)
                printf("TAIL %s:%zu: %s\n", found.cFileName, i + 1, lines[i].c_str());
        }
        if (found.nFileSizeLow <= (32u << 20) && found.nFileSizeHigh == 0)
            CopyFileA(path.c_str(), (out + "\\trace-" + found.cFileName).c_str(), FALSE);
    } while (FindNextFileA(find, &found));
    FindClose(find);
}

void removed_reason(ID3D11Device *device, const char *when)
{
    printf("INPROC GetDeviceRemovedReason %s = 0x%08lx\n", when, (unsigned long)device->GetDeviceRemovedReason());
}

void in_process()
{
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0, D3D_FEATURE_LEVEL_9_3};
    ID3D11Device *device = nullptr;
    ID3D11DeviceContext *context = nullptr;
    D3D_FEATURE_LEVEL level = (D3D_FEATURE_LEVEL)0;
    HRESULT status = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 5, D3D11_SDK_VERSION,
        &device, &level, &context);
    if (status == E_INVALIDARG)
        status = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels + 1, 4, D3D11_SDK_VERSION,
            &device, &level, &context);
    printf("INPROC D3D11CreateDevice = 0x%08lx level=0x%x\n", (unsigned long)status, (unsigned)level);
    if (FAILED(status)) return;
    IDXGIDevice *dxgi = nullptr;
    status = device->QueryInterface(__uuidof(IDXGIDevice), (void **)&dxgi);
    printf("INPROC QueryInterface IDXGIDevice = 0x%08lx\n", (unsigned long)status);
    if (FAILED(status)) return;
    IDXGIAdapter *adapter = nullptr;
    if (SUCCEEDED(dxgi->GetAdapter(&adapter))) {
        DXGI_ADAPTER_DESC desc = {};
        adapter->GetDesc(&desc);
        printf("INPROC adapter=%ls vendor=0x%04x device=0x%04x\n", desc.Description, desc.VendorId, desc.DeviceId);
        adapter->Release();
    }
    removed_reason(device, "after create");
    static const GUID desktop_device = {0x5f4633fe, 0x1e08, 0x4cb8, {0x8c, 0x75, 0xce, 0x24, 0x33, 0x3f, 0x56, 0x02}};
    static const GUID plain_device = {0xc37ea93a, 0xe7aa, 0x450d, {0xb1, 0x6f, 0x97, 0x46, 0xcb, 0x04, 0x07, 0xf3}};
    typedef HRESULT (WINAPI *create_fn)(IUnknown *, REFIID, void **);
    HMODULE dcomp = LoadLibraryA("dcomp.dll");
    const struct { const char *name; const GUID *iid; } calls[] = {
        {"DCompositionCreateDevice3", &desktop_device},
        {"DCompositionCreateDevice2", &desktop_device},
        {"DCompositionCreateDevice", &plain_device},
    };
    for (const auto &call : calls) {
        FARPROC raw = dcomp ? GetProcAddress(dcomp, call.name) : nullptr;
        if (!raw) {
            printf("INPROC %s missing\n", call.name);
            continue;
        }
        create_fn create;
        memcpy(&create, &raw, sizeof(create));
        IUnknown *made = nullptr;
        status = create(dxgi, *call.iid, (void **)&made);
        printf("INPROC %s = 0x%08lx\n", call.name, (unsigned long)status);
        removed_reason(device, call.name);
        if (made) made->Release();
    }
    context->Flush();
    removed_reason(device, "after flush");
    dxgi->Release();
    context->Release();
    device->Release();
}

std::string edge_path()
{
    const char *paths[] = {"C:\\Program Files (x86)\\Microsoft\\Edge\\Application\\msedge.exe",
        "C:\\Program Files\\Microsoft\\Edge\\Application\\msedge.exe"};
    for (const char *path : paths)
        if (GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES) return path;
    return "";
}

void run_edge(const std::string &edge, const std::string &out, const char *tag, const char *extra, const std::string &page)
{
    char temp[MAX_PATH] = "";
    GetTempPathA(sizeof(temp), temp);
    const std::string profile = std::string(temp) + "edge586-" + tag + "-" + std::to_string(GetCurrentProcessId());
    std::string command = "\"" + edge + "\" \"--user-data-dir=" + profile + "\" --no-first-run "
        "--no-default-browser-check --disable-features=msEdgeWelcomePage --enable-logging --v=1 " + extra +
        " \"file:///" + page + "\"";
    printf("EDGE %s start: %s\n", tag, command.c_str());
    STARTUPINFOA startup = {};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process = {};
    std::vector<char> mutable_command(command.begin(), command.end());
    mutable_command.push_back('\0');
    if (!CreateProcessA(nullptr, mutable_command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process)) {
        printf("EDGE %s CreateProcess error=%lu\n", tag, GetLastError());
        return;
    }
    printf("EDGE %s browser pid=%lu (0x%08lx)\n", tag, process.dwProcessId, process.dwProcessId);
    Sleep(20000);
    run("taskkill /F /T /IM msedge.exe");
    WaitForSingleObject(process.hProcess, 5000);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    Sleep(1000);
    const std::string log = profile + "\\chrome_debug.log";
    const std::vector<std::string> lines = read_lines(log, 16u << 20);
    printf("EDGE %s chrome_debug.log lines=%zu\n", tag, lines.size());
    unsigned shown = 0;
    size_t after_fatal = 0;
    for (size_t i = 0; i < lines.size() && shown < 220; ++i) {
        const std::string &line = lines[i];
        const bool fatal = line.find(":FATAL:") != std::string::npos;
        if (fatal) after_fatal = i + 10;
        if (!fatal && i > after_fatal && line.find(":ERROR:") == std::string::npos &&
            line.find("GPU process") == std::string::npos && line.find("CONSOLE") == std::string::npos &&
            line.find("angle_platform_impl") == std::string::npos)
            continue;
        if (line.find("CopySharedImage") != std::string::npos || line.find("Unable to initialize SkSurface") != std::string::npos) {
            static unsigned repeats;
            if (++repeats > 6) continue;
        }
        printf("EDGE %s log:%zu: %.600s\n", tag, i + 1, line.c_str());
        ++shown;
    }
    CopyFileA(log.c_str(), (out + "\\chrome_debug-" + tag + ".log").c_str(), FALSE);
}

} // namespace

int main()
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    const std::string out = out_dir();
    printf("OUT %s\n", out.c_str());
    CreateDirectoryA("C:\\ProgramData\\osvgpu", nullptr);
    const BOOL made = CreateDirectoryA(trace_dir, nullptr);
    printf("TRACE dir made=%d error=%lu\n", made, made ? 0ul : GetLastError());
    run(std::string("cmd /c del /q \"") + trace_dir + "\\*.log\"");
    // Everyone and ALL APPLICATION PACKAGES, and a low integrity label, for the GPU sandbox.
    run(std::string("icacls \"") + trace_dir + "\" /grant *S-1-1-0:(OI)(CI)F /grant *S-1-15-2-1:(OI)(CI)F /grant *S-1-15-2-2:(OI)(CI)F");
    run(std::string("icacls \"") + trace_dir + "\" /setintegritylevel (OI)(CI)low");

    in_process();

    const std::string page = out + "\\webgl586.html";
    if (FILE *file = fopen(page.c_str(), "wb")) {
        fputs("<!doctype html><title>starting</title><canvas id=c width=160 height=120></canvas><script>\n"
            "const c=document.getElementById('c');let n=0,lost=0;\n"
            "c.addEventListener('webglcontextlost',e=>{lost++;});\n"
            "const gl=c.getContext('webgl');\n"
            "function f(){if(gl){gl.clearColor((n%60)/60,0.5,0.2,1);gl.clear(gl.COLOR_BUFFER_BIT);}\n"
            "const x=gl&&gl.getExtension('WEBGL_debug_renderer_info');\n"
            "document.title='frames='+(++n)+' lost='+lost+' renderer='+(x?gl.getParameter(x.UNMASKED_RENDERER_WEBGL):'none');\n"
            "if(n%120==1)console.log('PAGE '+document.title);\n"
            "requestAnimationFrame(f);}f();</script>\n", file);
        fclose(file);
    }
    std::string url = page;
    for (char &c : url) if (c == '\\') c = '/';
    const std::string edge = edge_path();
    if (edge.empty()) {
        printf("EDGE not installed\n");
    } else {
        run_edge(edge, out, "sandbox", "", url);
        run_edge(edge, out, "nosandbox", "--disable-gpu-sandbox", url);
    }

    report_trace_logs(out);

    const char recent[] = "/q:\"*[System[TimeCreated[timediff(@SystemTime) <= 240000]]]\" /c:60 /rd:true /f:text";
    run(std::string("wevtutil qe System ") + recent);
    run(std::string("wevtutil qe Application ") + recent);
    run(std::string("wevtutil qe Microsoft-Windows-DxgKrnl-Admin ") + recent);
    run(std::string("wevtutil qe Microsoft-Windows-DxgKrnl-Operational ") + recent);
    run("cmd /c dir /a \"C:\\ProgramData\\osvgpu\" \"C:\\ProgramData\\osvgpu\\trace\"");
    puts("RESULT edge gpu trace DONE");
    return 0;
}
