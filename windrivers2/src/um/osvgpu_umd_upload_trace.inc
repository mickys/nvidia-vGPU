/* SPDX-License-Identifier: MIT */
/* One ETW event for each operation through which the CPU reads or writes a
 * texture or buffer and may wait for the GPU: staging Map, a copy,
 * UpdateSubresource, GenerateMips and the lock Present takes on a surface the
 * GPU's copy path wrote (present-wait). Nothing is formatted unless a session has
 * enabled the keyword on the presentation provider, so a session started at
 * boot (an autologger) covers logon. tools/upload_trace_report.ps1 sums them.
 *
 * us is the whole operation, including the wait for earlier work. dst_gpu and
 * src_gpu say whether the allocation had been handed to the GPU before. */
#define OSVGPU_UPLOAD_KEYWORD 0x2ull

/* The start time of an operation to be recorded, or 0 if nothing listens. */
static LONGLONG osvgpu_upload_begin(void)
{
    LARGE_INTEGER now;
    InitOnceExecuteOnce(&osvgpu_present_trace_once, osvgpu_register_present_trace, NULL, NULL);
    if (!osvgpu_present_trace_handle ||
        !EventProviderEnabled(osvgpu_present_trace_handle, 4, OSVGPU_UPLOAD_KEYWORD) ||
        !QueryPerformanceCounter(&now))
        return 0;
    return now.QuadPart;
}

static void osvgpu_upload_end(LONGLONG begin, const char *op,
    const osvgpu_umd_resource *dst, BOOL dst_gpu,
    const osvgpu_umd_resource *src, BOOL src_gpu,
    UINT width, UINT height, HRESULT status)
{
    LARGE_INTEGER end, frequency;
    char text[320], path[MAX_PATH];
    WCHAR line[320];
    if (!begin || !dst || !QueryPerformanceCounter(&end) ||
        !QueryPerformanceFrequency(&frequency) || !frequency.QuadPart)
        return;
    const DWORD length = GetModuleFileNameA(NULL, path, sizeof(path));
    const char *exe = length && length < sizeof(path) ? path : "unknown";
    for (const char *at = exe; *at; ++at)
        if (*at == '\\') exe = at + 1;
    _snprintf(text, sizeof(text) - 1,
        "osvgpu-upload-v1 op=%s us=%llu w=%u h=%u bytes=%u fmt=%u dst_usage=%u dst_bind=0x%x "
        "dst_gpu=%u src_usage=%d src_gpu=%u status=0x%08lx dst_flags=0x%x src_flags=0x%x "
        "dst_primary=%u src_primary=%u exe=%.64s",
        op, (unsigned long long)(end.QuadPart - begin) * 1000000ull /
            (unsigned long long)frequency.QuadPart,
        width, height, dst->desc.allocation_bytes, dst->format, dst->usage, dst->bind_flags,
        (UINT)dst_gpu, src ? (int)src->usage : -1, (UINT)src_gpu, (unsigned long)status,
        dst->desc.flags, src ? src->desc.flags : 0u, (UINT)dst->scanout_primary,
        src ? (UINT)src->scanout_primary : 0u, exe);
    text[sizeof(text) - 1] = '\0';
    if (MultiByteToWideChar(CP_UTF8, 0, text, -1, line, ARRAYSIZE(line)))
        (void)EventWriteString(osvgpu_present_trace_handle, 4, OSVGPU_UPLOAD_KEYWORD, line);
}
