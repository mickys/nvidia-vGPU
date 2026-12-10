/* Temporary #594 machine setting for the two nvumd profiles. Called elevated. */
#include <setupapi.h>
#include <wchar.h>
#include <stdlib.h>

#define CUDA_ENV_KEY L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Environment"
#define CUDA_ENV_VAR L"CUDA_DEVICE_MAX_CONNECTIONS"
#define CUDA_BACKUP_KEY L"SOFTWARE\\OsVgpu\\Card594"
#define CUDA_INF L"nvumd-cuda-env.inf"

static LONG apply_env_section(HINF inf, BOOL remove)
{
    if (!SetupInstallFromInfSectionW(NULL,inf,remove ? L"RemoveConnections" : L"SetConnections",
            SPINST_REGISTRY,NULL,NULL,0,NULL,NULL,NULL,NULL))
        return GetLastError();
    return ERROR_SUCCESS;
}

/* Store the original type, presence, and bytes as a single registry value.
 * The saved value survives repeat installs and a failed setup/restore. */
struct saved_env { DWORD present, type; BYTE data[]; };

static LONG change_cuda_env(HINF inf, BOOL remove)
{
    HKEY machine=NULL, backup=NULL;
    struct saved_env *saved=NULL;
    DWORD size=0, type=0;
    LONG rc=RegOpenKeyExW(HKEY_LOCAL_MACHINE,CUDA_ENV_KEY,0,KEY_QUERY_VALUE|KEY_SET_VALUE,&machine);
    if (rc) goto done;
    if (remove) {
        rc=RegOpenKeyExW(HKEY_LOCAL_MACHINE,CUDA_BACKUP_KEY,0,KEY_QUERY_VALUE|KEY_SET_VALUE,&backup);
        if (rc==ERROR_FILE_NOT_FOUND) {rc=0; goto done;}
    } else {
        rc=RegCreateKeyExW(HKEY_LOCAL_MACHINE,CUDA_BACKUP_KEY,0,NULL,0,KEY_QUERY_VALUE|KEY_SET_VALUE,
                           NULL,&backup,NULL);
    }
    if (rc) goto done;
    rc=RegQueryValueExW(backup,L"Previous",NULL,&type,NULL,&size);
    if (!rc) {
        if (type!=REG_BINARY || size<sizeof(*saved)) {rc=ERROR_INVALID_DATA; goto done;}
        saved=malloc(size);
        if (!saved) {rc=ERROR_OUTOFMEMORY; goto done;}
        rc=RegQueryValueExW(backup,L"Previous",NULL,NULL,(BYTE *)saved,&size);
        if (rc) goto done;
        if (saved->present>1) {rc=ERROR_INVALID_DATA; goto done;}
    } else if (rc==ERROR_FILE_NOT_FOUND) {
        if (remove) {rc=0; goto done;}
        DWORD bytes=0;
        rc=RegQueryValueExW(machine,CUDA_ENV_VAR,NULL,&type,NULL,&bytes);
        BOOL present=rc==ERROR_SUCCESS;
        if (!present && rc!=ERROR_FILE_NOT_FOUND) goto done;
        if (bytes>MAXDWORD-sizeof(*saved)) {rc=ERROR_INVALID_DATA; goto done;}
        size=sizeof(*saved)+bytes;
        saved=calloc(1,size);
        if (!saved) {rc=ERROR_OUTOFMEMORY; goto done;}
        saved->present=present;
        if (present) {
            rc=RegQueryValueExW(machine,CUDA_ENV_VAR,NULL,&saved->type,saved->data,&bytes);
            if (rc) goto done;
            size=sizeof(*saved)+bytes;
        }
        rc=RegSetValueExW(backup,L"Previous",0,REG_BINARY,(BYTE *)saved,size);
        if (rc) goto done;
    } else goto done;

    if (!remove) {
        rc=apply_env_section(inf,FALSE);
        if (rc) goto done;
    }
    WCHAR current[2];
    DWORD bytes=sizeof(current);
    rc=RegQueryValueExW(machine,CUDA_ENV_VAR,NULL,&type,(BYTE *)current,&bytes);
    BOOL ours=!rc && type==REG_SZ && bytes==sizeof(current) && current[0]==L'1' && !current[1];
    if (rc && rc!=ERROR_FILE_NOT_FOUND && rc!=ERROR_MORE_DATA) goto done;
    if (!remove) { rc=ours ? ERROR_SUCCESS : ERROR_INVALID_DATA; goto done; }
    rc=ERROR_SUCCESS;
    if (ours) {
        if (saved->present)
            rc=RegSetValueExW(machine,CUDA_ENV_VAR,0,saved->type,saved->data,size-sizeof(*saved));
        else rc=apply_env_section(inf,TRUE);
    }
    /* Leave a subsequent administrator edit in place. */
    if (!rc) rc=RegDeleteValueW(backup,L"Previous");
done:
    free(saved);
    if (backup) RegCloseKey(backup);
    if (machine) RegCloseKey(machine);
    return rc;
}

/* Load the administrative INF staged beside this privileged installation tool. */
static HINF open_cuda_inf(void)
{
    WCHAR path[32768];
    DWORD n=GetModuleFileNameW(NULL,path,32768);
    if (!n || n>=32768) return INVALID_HANDLE_VALUE;
    WCHAR *name=wcsrchr(path,L'\\');
    if (!name || name-path+1+sizeof(CUDA_INF)/sizeof(WCHAR)>32768) {
        SetLastError(ERROR_BAD_PATHNAME);
        return INVALID_HANDLE_VALUE;
    }
    wcscpy(name+1,CUDA_INF);
    return SetupOpenInfFileW(path,NULL,INF_STYLE_WIN4,NULL);
}
