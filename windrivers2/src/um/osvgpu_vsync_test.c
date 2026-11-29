#define WIN32_LEAN_AND_MEAN
#define WIN32_NO_STATUS
#include <windows.h>
#undef WIN32_NO_STATUS
#include <winternl.h>
#include <ntstatus.h>
#include <stdio.h>
#include <string.h>
#include <d3dkmthk.h>
#include "osvgpu/umd_protocol.h"

typedef NTSTATUS (APIENTRY *enum_fn)(CONST D3DKMT_ENUMADAPTERS2 *);
typedef NTSTATUS (APIENTRY *query_fn)(CONST D3DKMT_QUERYADAPTERINFO *);
typedef NTSTATUS (APIENTRY *close_fn)(CONST D3DKMT_CLOSEADAPTER *);
typedef NTSTATUS (APIENTRY *wait_fn)(CONST D3DKMT_WAITFORVERTICALBLANKEVENT *);
typedef struct probe_state { wait_fn wait; D3DKMT_HANDLE adapter; int result; } probe_state;

static BOOL load_proc(HMODULE module, const char *name, void *out, SIZE_T bytes)
{
    FARPROC proc = GetProcAddress(module, name);
    if (proc == NULL || bytes != sizeof(proc)) return FALSE;
    memcpy(out, &proc, bytes);
    return TRUE;
}

static DWORD WINAPI wait_worker(void *context)
{
    probe_state *state = context;
    D3DKMT_WAITFORVERTICALBLANKEVENT wait = {0};
    LARGE_INTEGER frequency, begin, end;
    wait.hAdapter = state->adapter;
    wait.VidPnSourceId = 0;
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&begin);
    for (UINT sample = 0; sample < 32; ++sample) {
        NTSTATUS status = state->wait(&wait);
        QueryPerformanceCounter(&end);
        printf("VsyncWait[%u]=0x%08lx ElapsedMs=%.3f\n", sample,
            (ULONG)status, 1000.0 * (double)(end.QuadPart - begin.QuadPart) / frequency.QuadPart);
        if (status < 0) return 1;
    }
    QueryPerformanceCounter(&end);
    printf("VsyncIntervals=32 TotalMs=%.3f\n",
        1000.0 * (double)(end.QuadPart - begin.QuadPart) / frequency.QuadPart);
    state->result = 0;
    return 0;
}

int wmain(void)
{
    D3DKMT_ADAPTERINFO adapters[32] = {0};
    D3DKMT_ENUMADAPTERS2 enumerate = {_countof(adapters), adapters};
    HMODULE gdi = LoadLibraryW(L"gdi32.dll");
    enum_fn enum_adapters = NULL;
    query_fn query = NULL;
    close_fn close_adapter = NULL;
    probe_state state = {0};
    state.result = 1;
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    if (gdi == NULL || !load_proc(gdi, "D3DKMTEnumAdapters2", &enum_adapters, sizeof(enum_adapters)) ||
        !load_proc(gdi, "D3DKMTQueryAdapterInfo", &query, sizeof(query)) ||
        !load_proc(gdi, "D3DKMTCloseAdapter", &close_adapter, sizeof(close_adapter)) ||
        !load_proc(gdi, "D3DKMTWaitForVerticalBlankEvent", &state.wait, sizeof(state.wait))) return 1;
    NTSTATUS status = enum_adapters(&enumerate);
    printf("EnumAdapters=0x%08lx Count=%lu\n", (ULONG)status, enumerate.NumAdapters);
    if (status < 0 || enumerate.NumAdapters > _countof(adapters)) return 1;
    for (UINT index = 0; index < enumerate.NumAdapters; ++index) {
        osvgpu_umd_adapter_info info = {0};
        D3DKMT_QUERYADAPTERINFO args = {0};
        args.hAdapter = adapters[index].hAdapter;
        args.Type = KMTQAITYPE_UMDRIVERPRIVATE;
        args.pPrivateDriverData = &info;
        args.PrivateDriverDataSize = sizeof(info);
        if (query(&args) >= 0 && info.magic == OSVGPU_UMD_ADAPTER_INFO_MAGIC &&
            info.version == OSVGPU_UMD_ADAPTER_INFO_VERSION &&
            osvgpu_umd_adapter_info_check_size(&info) && info.device_id == 0x26b1u)
            state.adapter = adapters[index].hAdapter;
    }
    if (state.adapter != 0) {
        HANDLE thread = CreateThread(NULL, 0, wait_worker, &state, 0, NULL);
        if (thread != NULL) {
            DWORD waited = WaitForSingleObject(thread, 5000);
            if (waited != WAIT_OBJECT_0) {
                fprintf(stderr, "VsyncWaitTimeout: terminating only this probe process\n");
                TerminateProcess(GetCurrentProcess(), 2);
            }
            CloseHandle(thread);
        }
    } else fprintf(stderr, "OSVGPU adapter not found\n");
    for (UINT index = 0; index < enumerate.NumAdapters; ++index) {
        D3DKMT_CLOSEADAPTER args = {adapters[index].hAdapter};
        (void)close_adapter(&args);
    }
    printf("VsyncProbeExit=%d\n", state.result);
    return state.result;
}
