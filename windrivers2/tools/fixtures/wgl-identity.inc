/* Native E2 receipt. Expected values come from the authenticated release manifest. */
#include <wincrypt.h>
#include <psapi.h>
#include <string.h>

static void identity_fail(const char *reason);

static HANDLE identity_file = INVALID_HANDLE_VALUE;
static HMODULE identity_module;
static FILE_ID_INFO identity_id;
static FILETIME identity_birth;
static char identity_nt_path[32768];
static char identity_dos_path[32768];

static void identity_finish(void)
{
   FILE_ID_INFO final_id;
   FILETIME created, exited, kernel, user;
   char mapped[32768], installed[32768];
   HANDLE current;
   FILE_ID_INFO current_id;
   DWORD n;
   if (identity_file == INVALID_HANDLE_VALUE) return; /* Generic control. */
   if (GetModuleHandleA("osvgpu-gl-icd.dll") != identity_module ||
       !GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user) ||
       CompareFileTime(&created, &identity_birth) ||
       !GetFileInformationByHandleEx(identity_file, FileIdInfo, &final_id, sizeof(final_id)) ||
       memcmp(&identity_id, &final_id, sizeof(final_id)))
      identity_fail("lifetime-or-file-id-changed");
   n = GetMappedFileNameA(GetCurrentProcess(), identity_module, mapped, sizeof(mapped));
   if (!n || n >= sizeof(mapped) || _stricmp(mapped, identity_nt_path))
      identity_fail("mapped-file-changed");
   n = GetFinalPathNameByHandleA(identity_file, installed, sizeof(installed), VOLUME_NAME_NT);
   if (!n || n >= sizeof(installed) || _stricmp(installed, identity_nt_path))
      identity_fail("installed-file-changed");
   current = CreateFileA(identity_dos_path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                         NULL, OPEN_EXISTING, 0, NULL);
   if (current == INVALID_HANDLE_VALUE ||
       !GetFileInformationByHandleEx(current, FileIdInfo, &current_id, sizeof(current_id)) ||
       memcmp(&identity_id, &current_id, sizeof(current_id)))
      identity_fail("installed-name-file-id-changed");
   CloseHandle(current);
   printf("IdentityContinuity=1 ProcessId=%lu FileVolume=%llu FileId=", GetCurrentProcessId(),
          (unsigned long long)identity_id.VolumeSerialNumber);
   for (unsigned i = 0; i < sizeof(identity_id.FileId.Identifier); ++i)
      printf("%02x", identity_id.FileId.Identifier[i]);
   printf("\nIdentityAccepted=1\n");
   CloseHandle(identity_file);
   identity_file = INVALID_HANDLE_VALUE;
   FreeLibrary(identity_module);
}

static void identity_fail(const char *reason) { printf("IdentityReject=%s\n", reason); exit(16); }

static void native_identity(int generic)
{
   FILETIME created, exited, kernel, user;
   ULARGE_INTEGER birth;
   char expected_path[32768], expected_hash[65], path[32768], hex[65];
   DWORD n, length;
   HMODULE icd;
   PROC (APIENTRY *dispatch_address)(void);
   PROC renderer;
   MEMORY_BASIC_INFORMATION memory;
   HMODULE owner = NULL;
   HANDLE file;
   HCRYPTPROV provider = 0;
   HCRYPTHASH hash = 0;
   BYTE buffer[65536], digest[32];
   DWORD size = sizeof(digest);
   const GLubyte *(APIENTRY *renderer_call)(GLenum);
   const char *actual, *through_icd;

   if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user))
      identity_fail("process-birth");
   birth.LowPart = created.dwLowDateTime;
   birth.HighPart = created.dwHighDateTime;
   printf("ProcessId=%lu ProcessBirthFiletime=%llu\n", GetCurrentProcessId(), birth.QuadPart);
   if (generic) { printf("IdentityControl=Generic\n"); return; }
   identity_birth = created;
   length = GetEnvironmentVariableA("OSVGPU_EXPECTED_ICD_PATH", expected_path, sizeof(expected_path));
   if (!length || length >= sizeof(expected_path)) identity_fail("expected-path-missing");
   length = GetEnvironmentVariableA("OSVGPU_EXPECTED_ICD_SHA256", expected_hash, sizeof(expected_hash));
   if (length != 64) identity_fail("expected-hash-missing");
   icd = GetModuleHandleA("osvgpu-gl-icd.dll");
   if (!icd) identity_fail("icd-absent");
   length = GetModuleFileNameA(icd, path, sizeof(path));
   if (!length || length >= sizeof(path) || _stricmp(path, expected_path)) identity_fail("icd-path");
   strcpy(identity_dos_path, path);
   dispatch_address = (PROC (APIENTRY *)(void))GetProcAddress(icd, "OsvgpuRendererDispatchAddress");
   if (!dispatch_address || !(renderer = dispatch_address())) identity_fail("dispatch-source");
   if (!VirtualQuery((LPCVOID)renderer, &memory, sizeof(memory)) || memory.State != MEM_COMMIT ||
       !(memory.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) ||
       !GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                           (LPCSTR)renderer, &owner) || owner != icd || memory.AllocationBase != icd)
      identity_fail("renderer-owner");
   printf("RendererAddressSource=DrvSetContext.client_dispatch.glGetString RendererAddress=%p OwnerBase=%p\n",
          (void *)renderer, (void *)owner);
   renderer_call = (const GLubyte *(APIENTRY *)(GLenum))renderer;
   actual = (const char *)glGetString(GL_RENDERER);
   through_icd = (const char *)renderer_call(GL_RENDERER);
   if (!actual || !through_icd || strcmp(actual, through_icd) ||
       strcmp(actual, "OSVGPU hardware ICD (D3D11 triangle)"))
      identity_fail("renderer-conflict");
   printf("RendererTrampoline=%s RendererICD=%s\n", actual, through_icd);
   file = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ,
                      NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
   if (file == INVALID_HANDLE_VALUE) identity_fail("icd-open");
   if (!GetFileInformationByHandleEx(file, FileIdInfo, &identity_id, sizeof(identity_id)))
      identity_fail("file-id");
   length = GetFinalPathNameByHandleA(file, identity_nt_path, sizeof(identity_nt_path), VOLUME_NAME_NT);
   if (!length || length >= sizeof(identity_nt_path)) identity_fail("file-nt-path");
   {
      char mapped[32768];
      length = GetMappedFileNameA(GetCurrentProcess(), icd, mapped, sizeof(mapped));
      if (!length || length >= sizeof(mapped) || _stricmp(mapped, identity_nt_path))
         identity_fail("mapped-file-path");
   }
   if (!CryptAcquireContextA(&provider, NULL, NULL, PROV_RSA_AES, CRYPT_VERIFYCONTEXT) ||
       !CryptCreateHash(provider, CALG_SHA_256, 0, 0, &hash)) identity_fail("hash-init");
   BOOL read_ok;
   while ((read_ok = ReadFile(file, buffer, sizeof(buffer), &n, NULL)) && n) {
      if (!CryptHashData(hash, buffer, n, 0)) identity_fail("hash-data");
   }
   if (!read_ok) identity_fail("hash-read");
   if (!CryptGetHashParam(hash, HP_HASHVAL, digest, &size, 0) || size != 32) identity_fail("hash-final");
   for (unsigned i = 0; i < 32; ++i) sprintf(hex + 2*i, "%02x", digest[i]);
   hex[64] = 0;
   printf("ICDPath=%s ICDSHA256=%s\n", path, hex);
   if (_stricmp(hex, expected_hash)) identity_fail("icd-hash");
   CryptDestroyHash(hash);
   CryptReleaseContext(provider, 0);
   identity_file = file;
   /* The renderer lookup holds the module through context teardown. */
   identity_module = owner;
   printf("IdentityBegin=1 InstalledSHA256=%s LoadedBytes=unproven\n", hex);
}
