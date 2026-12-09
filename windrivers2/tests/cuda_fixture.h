/* The CUDA library looks for nvcubins.bin beside the installed miniport. */
static int same_contents(const char *source, const char *destination)
{
    FILE *left = fopen(source, "rb");
    FILE *right = fopen(destination, "rb");
    unsigned char a[8192], b[8192];
    int match = 0;
    if (left && right) {
        size_t n;
        do {
            n = fread(a, 1, sizeof(a), left);
            if (fread(b, 1, sizeof(b), right) != n || memcmp(a, b, n))
                break;
            if (n < sizeof(a))
                match = feof(left) && feof(right) && !ferror(left) && !ferror(right);
        } while (n == sizeof(a));
    }
    if (left) fclose(left);
    if (right) fclose(right);
    return match;
}

static int stage_cubins(void)
{
    const char *source = "nvcubins.bin";
    char system_dir[MAX_PATH], pattern[2 * MAX_PATH], destination[3 * MAX_PATH];
    WIN32_FIND_DATAA entry;
    unsigned count = 0;
    UINT length = GetSystemDirectoryA(system_dir, MAX_PATH);
    if (!length || length >= MAX_PATH)
        return 0;
    snprintf(pattern, sizeof(pattern), "%s\\DriverStore\\FileRepository\\osvgpu-wddm.inf_amd64_*", system_dir);
    HANDLE search = FindFirstFileA(pattern, &entry);
    if (search == INVALID_HANDLE_VALUE)
        return 0;
    do {
        if (!(entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
            (entry.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
            continue;
        snprintf(destination, sizeof(destination), "%s\\DriverStore\\FileRepository\\%s\\nvcubins.bin",
                 system_dir, entry.cFileName);
        if ((!CopyFileA(source, destination, TRUE) && GetLastError() != ERROR_FILE_EXISTS) ||
            !same_contents(source, destination)) {
            printf("fixture copy or verification failed: %s\n", destination);
            FindClose(search);
            return 0;
        }
        ++count;
    } while (FindNextFileA(search, &entry));
    DWORD status = GetLastError();
    FindClose(search);
    printf("fixture verified directories=%u\n", count);
    return count && status == ERROR_NO_MORE_FILES;
}
