#pragma once
#include <windows.h>

/* Private, process-local qualification ABI. The compiler belongs to the
 * device whose bound VS and PS were compiled and submitted. */
struct osvgpu_wow64_draw_receipt {
    ULONG_PTR created;
    ULONG_PTR drawn;
    UINT draws;
    HMODULE compiler;
};

typedef BOOL (WINAPI *osvgpu_wow64_draw_receipt_fn)(
    struct osvgpu_wow64_draw_receipt *);
