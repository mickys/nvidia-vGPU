#ifndef OSVGPU_UMD_COMPILER_LOADER_INC
#define OSVGPU_UMD_COMPILER_LOADER_INC
/* The compiler's Mesa makes a scratch file in the temporary directory for
 * every compile (u_memstream_open: GetTempPathA, GetTempFileNameA, fopen) and
 * fails the compile when it cannot. A sandboxed or low-integrity process, such
 * as a browser's GPU process, cannot write there, so every shader failed and
 * the device was reported removed (card #586). The file only receives debug
 * text that is never read back in this build. When Windows cannot make it,
 * name the null device, which any process may open. */
static UINT (WINAPI *osvgpu_real_temp_file_name)(LPCSTR, LPCSTR, UINT, LPSTR);

static UINT WINAPI osvgpu_compiler_temp_file_name(LPCSTR directory, LPCSTR prefix,
    UINT unique, LPSTR name)
{
    const UINT made = osvgpu_real_temp_file_name(directory, prefix, unique, name);
    if (made != 0 || name == NULL)
        return made;
    memcpy(name, "NUL", sizeof("NUL"));
    return 1;
}

/* Points the compiler module's import of GetTempFileNameA at the function
 * above. Pin the UMD as well as the compiler so the import target and its
 * saved function pointer survive device destruction and UMD release. */
static void osvgpu_redirect_compiler_scratch(HMODULE module)
{
    static SRWLOCK lock = SRWLOCK_INIT;
    BYTE *base = (BYTE *)module;
    const IMAGE_DOS_HEADER *dos = (const IMAGE_DOS_HEADER *)base;
    HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
    FARPROC real = kernel ? GetProcAddress(kernel, "GetTempFileNameA") : NULL;
    if (real == NULL || dos->e_magic != IMAGE_DOS_SIGNATURE)
        return;
    const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS *)(base + dos->e_lfanew);
    const IMAGE_DATA_DIRECTORY *imports =
        &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (nt->Signature != IMAGE_NT_SIGNATURE || imports->VirtualAddress == 0)
        return;
    AcquireSRWLockExclusive(&lock);
    for (const IMAGE_IMPORT_DESCRIPTOR *entry =
            (const IMAGE_IMPORT_DESCRIPTOR *)(base + imports->VirtualAddress);
        entry->Name != 0; ++entry) {
        if (_stricmp((const char *)(base + entry->Name), "KERNEL32.dll") != 0)
            continue;
        for (IMAGE_THUNK_DATA *thunk = (IMAGE_THUNK_DATA *)(base + entry->FirstThunk);
            thunk->u1.Function != 0; ++thunk) {
            DWORD protection;
            HMODULE owner;
            if ((FARPROC)(ULONG_PTR)thunk->u1.Function != real)
                continue;
            if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                    GET_MODULE_HANDLE_EX_FLAG_PIN,
                    (LPCWSTR)(ULONG_PTR)&osvgpu_compiler_temp_file_name, &owner) &&
                VirtualProtect(&thunk->u1.Function, sizeof(thunk->u1.Function),
                    PAGE_READWRITE, &protection)) {
                memcpy(&osvgpu_real_temp_file_name, &real, sizeof(real));
                thunk->u1.Function = (ULONG_PTR)osvgpu_compiler_temp_file_name;
                (void)VirtualProtect(&thunk->u1.Function, sizeof(thunk->u1.Function),
                    protection, &protection);
            }
        }
    }
    ReleaseSRWLockExclusive(&lock);
}

/* Resolve the compiler only beside the installed UMD. */
static HRESULT osvgpu_open_compiler(HMODULE *module)
{
    static const WCHAR name[] = L"osvgpu-shader-compiler.dll";
    const DWORD capacity = 32768;
    HMODULE owner = NULL;
    WCHAR *path;
    DWORD length, directory = 0;
    HRESULT status = E_FAIL;
    path = HeapAlloc(GetProcessHeap(), 0, capacity * sizeof(WCHAR));
    if (path == NULL) return E_OUTOFMEMORY;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            (LPCWSTR)(ULONG_PTR)&osvgpu_open_compiler, &owner)) {
        status = HRESULT_FROM_WIN32(GetLastError()); goto done;
    }
    length = GetModuleFileNameW(owner, path, capacity);
    if (!length) {
        status = HRESULT_FROM_WIN32(GetLastError()); goto done;
    }
    if (length >= capacity) {
        status = HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER); goto done;
    }
    for (DWORD i = 0; i < length; ++i) if (path[i] == L'\\') directory = i + 1;
    if (!directory || directory + sizeof(name) / sizeof(name[0]) > capacity) {
        status = HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER); goto done;
    }
    memcpy(path + directory, name, sizeof(name));
    *module = LoadLibraryExW(path, NULL,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (*module == NULL) {
        status = HRESULT_FROM_WIN32(GetLastError()); goto done;
    }
    status = S_OK;
done:
    HeapFree(GetProcessHeap(), 0, path);
    return status;
}
#endif
