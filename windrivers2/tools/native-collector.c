#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <evntrace.h>
#include <winevt.h>
#include <objbase.h>
#include <bcrypt.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <wchar.h>
#include <string.h>

#define MAX_XML (1024u*1024u)
#define MAX_EVENTS 100000u
#define MAX_SECONDS 1800u
static const GUID provider={0x22fb2cd6,0x0e7b,0x422b,{0xa0,0xc7,0x2f,0xad,0x1f,0xd0,0xe7,0x16}};
static const wchar_t *channel=L"Microsoft-Windows-CodeIntegrity/Operational";
static volatile LONG interrupted=0;
static BOOL WINAPI on_ctrl(DWORD type) { if(type==CTRL_C_EVENT || type==CTRL_BREAK_EVENT || type==CTRL_CLOSE_EVENT){InterlockedExchange(&interrupted,1);return TRUE;}return FALSE; }
static int stamp(FILETIME *ft, LARGE_INTEGER *q) { if(!QueryPerformanceCounter(q))return 0; GetSystemTimePreciseAsFileTime(ft); return 1; }
static uint64_t ticks(FILETIME f){ ULARGE_INTEGER u;u.LowPart=f.dwLowDateTime;u.HighPart=f.dwHighDateTime;return u.QuadPart; }
static FILETIME from_ticks(uint64_t n){ULARGE_INTEGER u;FILETIME f;u.QuadPart=n;f.dwLowDateTime=u.LowPart;f.dwHighDateTime=u.HighPart;return f;}
static void iso(FILETIME f, char out[64]) { SYSTEMTIME s;FileTimeToSystemTime(&f,&s);snprintf(out,64,"%04u-%02u-%02uT%02u:%02u:%02u.%07lluZ",s.wYear,s.wMonth,s.wDay,s.wHour,s.wMinute,s.wSecond,(unsigned long long)(ticks(f)%10000000)); }
static int join(wchar_t *dst,size_t n,const wchar_t *dir,const wchar_t *file){return swprintf(dst,n,L"%ls\\%ls",dir,file)>0 && wcslen(dst)<n-1;}
static int json_hash(const wchar_t *path,char digest[65]) { HANDLE f=CreateFileW(path,GENERIC_READ,FILE_SHARE_READ,NULL,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,NULL);if(f==INVALID_HANDLE_VALUE)return 0;BCRYPT_ALG_HANDLE alg=NULL;BCRYPT_HASH_HANDLE hash=NULL;BYTE buf[65536],sum[32];DWORD got;int ok=0;if(BCryptOpenAlgorithmProvider(&alg,BCRYPT_SHA256_ALGORITHM,NULL,0)!=0)goto done;if(BCryptCreateHash(alg,&hash,NULL,0,NULL,0,0)!=0)goto done;for(;;){if(!ReadFile(f,buf,sizeof(buf),&got,NULL))goto done;if(!got)break;if(BCryptHashData(hash,buf,got,0)!=0)goto done;}if(BCryptFinishHash(hash,sum,sizeof(sum),0)!=0)goto done;for(int i=0;i<32;i++)sprintf(digest+i*2,"%02x",sum[i]);digest[64]=0;ok=1;done:if(hash)BCryptDestroyHash(hash);if(alg)BCryptCloseAlgorithmProvider(alg,0);CloseHandle(f);return ok;}
static int elevated(void){HANDLE t=NULL;TOKEN_ELEVATION e;DWORD n=0;if(!OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&t))return 0;BOOL ok=GetTokenInformation(t,TokenElevation,&e,sizeof(e),&n);CloseHandle(t);return ok && e.TokenIsElevated;}
static int ci_enabled(void){EVT_HANDLE h=EvtOpenChannelConfig(NULL,channel,0);if(!h)return 0;EVT_VARIANT v;DWORD used=0;BOOL ok=EvtGetChannelConfigProperty(h,EvtChannelConfigEnabled,0,sizeof(v),&v,&used);EvtClose(h);return ok && v.BooleanVal;}
static int render_xml(EVT_HANDLE event,wchar_t **xml){DWORD used=0,count=0;EvtRender(NULL,event,EvtRenderEventXml,0,NULL,&used,&count);if(GetLastError()!=ERROR_INSUFFICIENT_BUFFER || used>MAX_XML)return 0;*xml=malloc(used+sizeof(wchar_t));if(!*xml)return 0;if(!EvtRender(NULL,event,EvtRenderEventXml,used,*xml,&used,&count)){free(*xml);*xml=NULL;return 0;}return 1;}
static int field_u64(const wchar_t *s,const wchar_t *open,const wchar_t *close,uint64_t *out){const wchar_t *a=wcsstr(s,open);if(!a)return 0;a+=wcslen(open);wchar_t *end;unsigned long long v=wcstoull(a,&end,10);if(end==a || wcsncmp(end,close,wcslen(close)))return 0;*out=v;return 1;}
static int xml_time(const wchar_t *s,FILETIME *out){const wchar_t *p=wcsstr(s,L"SystemTime='");if(!p)p=wcsstr(s,L"SystemTime=\"");if(!p)return 0;p+=12;unsigned y,mo,d,h,mi,se; if(swscanf(p,L"%4u-%2u-%2uT%2u:%2u:%2u",&y,&mo,&d,&h,&mi,&se)!=6)return 0;SYSTEMTIME st={0};st.wYear=(WORD)y;st.wMonth=(WORD)mo;st.wDay=(WORD)d;st.wHour=(WORD)h;st.wMinute=(WORD)mi;st.wSecond=(WORD)se;if(!SystemTimeToFileTime(&st,out))return 0;const wchar_t *dot=p+19;if(*dot==L'.'){uint64_t frac=0;int digits=0;dot++;while(*dot>=L'0'&&*dot<=L'9'&&digits<7){frac=frac*10+(unsigned)(*dot-L'0');dot++;digits++;}while(digits++<7)frac*=10;*out=from_ticks(ticks(*out)+frac);}return 1;}
static int bookmark(uint64_t *id,FILETIME *time){EVT_HANDLE q=EvtQuery(NULL,channel,L"*",EvtQueryChannelPath|EvtQueryReverseDirection);if(!q)return 0;EVT_HANDLE e=NULL;DWORD got=0;int ok=0;if(EvtNext(q,1,&e,0,0,&got)&&got){wchar_t *xml=NULL;if(render_xml(e,&xml)){ok=field_u64(xml,L"<EventRecordID>",L"</EventRecordID>",id)&&xml_time(xml,time);free(xml);}EvtClose(e);}EvtClose(q);return ok;}
static int export_xml(const wchar_t *path,const wchar_t *output,uint32_t *count){EVT_HANDLE q=EvtQuery(NULL,path,L"*",EvtQueryFilePath|EvtQueryForwardDirection);if(!q)return 0;FILE *f=_wfopen(output,L"wb");if(!f){EvtClose(q);return 0;}*count=0;int ok=1;for(;;){EVT_HANDLE e=NULL;DWORD got=0;if(!EvtNext(q,1,&e,0,0,&got)){if(GetLastError()!=ERROR_NO_MORE_ITEMS)ok=0;break;}wchar_t *xml=NULL;if(!render_xml(e,&xml)){EvtClose(e);ok=0;break;}int len=WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,xml,-1,NULL,0,NULL,NULL);char *utf=len>0?malloc((size_t)len):NULL;if(!utf || !WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,xml,-1,utf,len,NULL,NULL)){ok=0;}else {for(int i=0;i<len-1;i++)if(utf[i]=='\n'||utf[i]=='\r')ok=0;if(ok && ((uint64_t)ftell(f)+(size_t)len>512u*1024u*1024u || fwrite(utf,1,(size_t)len-1,f)!=(size_t)len-1 || fputc('\n',f)==EOF))ok=0;}free(utf);free(xml);EvtClose(e);if(!ok || ++*count>MAX_EVENTS){ok=0;break;}}if(fclose(f))ok=0;EvtClose(q);return ok;}
static int ci_export_has_bookmarks(const wchar_t *path,uint64_t before,FILETIME before_time,
    uint64_t after,FILETIME after_time){
 EVT_HANDLE q=EvtQuery(NULL,path,L"*",EvtQueryFilePath|EvtQueryForwardDirection);
 if(!q)return 0;
 int ok=1,found_before=0,found_after=0;uint32_t count=0;
 for(;;){
  EVT_HANDLE e=NULL;DWORD got=0;
  if(!EvtNext(q,1,&e,0,0,&got)){if(GetLastError()!=ERROR_NO_MORE_ITEMS)ok=0;break;}
  if(got!=1||!e){ok=0;break;}
  wchar_t *xml=NULL;uint64_t id=0;FILETIME when={0};
  if(!render_xml(e,&xml)||!field_u64(xml,L"<EventRecordID>",L"</EventRecordID>",&id)||
     !xml_time(xml,&when))ok=0;
  else {
   if(id==before&&ticks(when)==ticks(before_time))found_before=1;
   if(id==after&&ticks(when)==ticks(after_time))found_after=1;
  }
  free(xml);EvtClose(e);
  if(!ok||++count>MAX_EVENTS){ok=0;break;}
 }
 EvtClose(q);return ok&&found_before&&found_after;
}
static int run_reader(const wchar_t *exe,const wchar_t *etl,const wchar_t *output){wchar_t cmd[32768];if(swprintf(cmd,32768,L"\"%ls\" \"%ls\"",exe,etl)<=0)return 0;HANDLE f=CreateFileW(output,GENERIC_WRITE,0,NULL,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,NULL);if(f==INVALID_HANDLE_VALUE)return 0;SetHandleInformation(f,HANDLE_FLAG_INHERIT,HANDLE_FLAG_INHERIT);STARTUPINFOW si={0};si.cb=sizeof(si);si.dwFlags=STARTF_USESTDHANDLES;si.hStdOutput=f;si.hStdError=GetStdHandle(STD_ERROR_HANDLE);si.hStdInput=GetStdHandle(STD_INPUT_HANDLE);PROCESS_INFORMATION pi={0};BOOL ok=CreateProcessW(exe,cmd,NULL,NULL,TRUE,CREATE_NO_WINDOW,NULL,NULL,&si,&pi);CloseHandle(f);if(!ok)return 0;DWORD w=WaitForSingleObject(pi.hProcess,60000),code=1;if(w==WAIT_TIMEOUT)TerminateProcess(pi.hProcess,1);if(w==WAIT_OBJECT_0)GetExitCodeProcess(pi.hProcess,&code);CloseHandle(pi.hThread);CloseHandle(pi.hProcess);WIN32_FILE_ATTRIBUTE_DATA a;return w==WAIT_OBJECT_0 && code==0 && GetFileAttributesExW(output,GetFileExInfoStandard,&a) && a.nFileSizeHigh==0 && a.nFileSizeLow<=65536;}
static int counter(const char *json,const char *key,unsigned long long *v){char needle[80];sprintf(needle,"\"%s\"",key);const char *p=strstr(json,needle);if(!p)return 0;p=strchr(p,':');if(!p)return 0;*v=strtoull(p+1,NULL,10);return 1;}
static int read_counters(const wchar_t *path,unsigned long long v[4]){FILE *f=_wfopen(path,L"rb");if(!f)return 0;char b[65537];size_t n=fread(b,1,65536,f);fclose(f);b[n]=0;return counter(b,"events_lost",v)&&counter(b,"buffers_lost",v+1)&&counter(b,"buffers_written",v+2)&&counter(b,"provider_records",v+3);}
static int wait_for_enter(HANDLE input){
 DWORD mode=0; if(input==INVALID_HANDLE_VALUE || !GetConsoleMode(input,&mode))return 0;
 ULONGLONG begin=GetTickCount64();
 while(!interrupted && GetTickCount64()-begin<(ULONGLONG)MAX_SECONDS*1000){
  DWORD wait=WaitForSingleObject(input,500);
  if(wait==WAIT_TIMEOUT)continue;
  if(wait!=WAIT_OBJECT_0)return 0;
  INPUT_RECORD records[16];DWORD n=0;
  if(!ReadConsoleInputW(input,records,16,&n)||!n)return 0;
  for(DWORD i=0;i<n;i++)if(records[i].EventType==KEY_EVENT && records[i].Event.KeyEvent.bKeyDown &&
   records[i].Event.KeyEvent.wVirtualKeyCode==VK_RETURN)return 1;
 }
 return 0;
}
static int stop_owned(TRACEHANDLE trace,const wchar_t *name,EVENT_TRACE_PROPERTIES *p,DWORD *status){
 *status=ControlTraceW(trace,name,p,EVENT_TRACE_CONTROL_STOP);
 return *status==ERROR_SUCCESS;
}
static int write_utf8(const wchar_t *path,const char *data){
 HANDLE h=CreateFileW(path,GENERIC_WRITE,FILE_SHARE_READ,NULL,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL|FILE_FLAG_WRITE_THROUGH,NULL);
 if(h==INVALID_HANDLE_VALUE)return 0;
 DWORD n=(DWORD)strlen(data),written=0;
 int ok=WriteFile(h,data,n,&written,NULL)&&written==n&&FlushFileBuffers(h);CloseHandle(h);return ok;
}
static int name_matches(EVENT_TRACE_PROPERTIES *p,size_t bytes,const wchar_t *name){
 ULONG off=p->LoggerNameOffset;if(off<sizeof(*p)||off>=bytes||off%sizeof(wchar_t))return 0;
 const wchar_t *v=(const wchar_t*)((const BYTE*)p+off);size_t n=(bytes-off)/sizeof(wchar_t);
 return wmemchr(v,0,n)!=NULL&&wcscmp(v,name)==0;
}
static int file_matches(EVENT_TRACE_PROPERTIES *p,size_t bytes,const wchar_t *file){
 ULONG off=p->LogFileNameOffset;if(off<sizeof(*p)||off>=bytes||off%sizeof(wchar_t))return 0;
 const wchar_t *v=(const wchar_t*)((const BYTE*)p+off);size_t n=(bytes-off)/sizeof(wchar_t);
 return wmemchr(v,0,n)!=NULL&&wcscmp(v,file)==0;
}
static void print_guid(const char *label, const GUID *g){
 fprintf(stderr,"%s=%08lx-%04x-%04x-%02x%02x%02x%02x%02x%02x%02x%02x\n",label,
 (unsigned long)g->Data1,g->Data2,g->Data3,g->Data4[0],g->Data4[1],g->Data4[2],g->Data4[3],g->Data4[4],g->Data4[5],g->Data4[6],g->Data4[7]);
}
static void print_string_field(const char *label,EVENT_TRACE_PROPERTIES *p,size_t bytes,ULONG off){
 fprintf(stderr,"%s_offset=%lu ",label,(unsigned long)off);
 if(off<sizeof(*p)||off>=bytes||off%sizeof(wchar_t)){fprintf(stderr,"invalid_offset\n");return;}
 const wchar_t *v=(const wchar_t*)((const BYTE*)p+off);size_t n=(bytes-off)/sizeof(wchar_t);
 const wchar_t *end=wmemchr(v,0,n);
 if(!end){fprintf(stderr,"unterminated capacity=%zu\n",n);return;}
 fprintf(stderr,"length=%zu value=%ls\n",(size_t)(end-v),v);
}
static int query_identity(TRACEHANDLE trace,const wchar_t *name,const GUID *id,const wchar_t *etl,EVENT_TRACE_PROPERTIES *p,size_t bytes){
 fprintf(stderr,"QUERY before: handle=%llu allocation=%zu Wnode.BufferSize=%lu LoggerNameOffset=%lu LogFileNameOffset=%lu ClientContext=%lu BufferSize=%lu MaximumFileSize=%lu\n",
 (unsigned long long)trace,bytes,(unsigned long)p->Wnode.BufferSize,(unsigned long)p->LoggerNameOffset,(unsigned long)p->LogFileNameOffset,(unsigned long)p->Wnode.ClientContext,(unsigned long)p->BufferSize,(unsigned long)p->MaximumFileSize);
 print_guid("QUERY expected GUID",id);fprintf(stderr,"QUERY expected name=%ls file=%ls\n",name,etl);
 DWORD status=ControlTraceW(trace,name,p,EVENT_TRACE_CONTROL_QUERY);
 fprintf(stderr,"QUERY status=%lu Wnode.BufferSize=%lu LoggerNameOffset=%lu LogFileNameOffset=%lu ClientContext=%lu BufferSize=%lu MaximumFileSize=%lu\n",
 (unsigned long)status,(unsigned long)p->Wnode.BufferSize,(unsigned long)p->LoggerNameOffset,(unsigned long)p->LogFileNameOffset,(unsigned long)p->Wnode.ClientContext,(unsigned long)p->BufferSize,(unsigned long)p->MaximumFileSize);
 print_guid("QUERY actual GUID",&p->Wnode.Guid);
 print_string_field("QUERY name",p,bytes,p->LoggerNameOffset);
 print_string_field("QUERY file",p,bytes,p->LogFileNameOffset);
 int gm=IsEqualGUID(&p->Wnode.Guid,id),nm=name_matches(p,bytes,name),fm=file_matches(p,bytes,etl),cc=p->Wnode.ClientContext==1,bs=p->BufferSize==64,fs=p->MaximumFileSize==128;
 fprintf(stderr,"QUERY comparisons status=%d guid=%d name=%d file=%d client_context=%d buffer_size=%d maximum_file_size=%d\n",status==ERROR_SUCCESS,gm,nm,fm,cc,bs,fs);
 return status==ERROR_SUCCESS&&gm&&nm&&fm&&cc&&bs&&fs;
}
static int lifecycle_receipt(const wchar_t *path,const wchar_t *name,const GUID *id,const wchar_t *etl,const char *state,DWORD status){
 char escaped[MAX_PATH*2];size_t pos=0;
 for(const wchar_t *c=etl;*c;c++){if(*c>127||pos+3>=sizeof(escaped))return 0;if(*c==L'\\')escaped[pos++]='\\';escaped[pos++]=(char)*c;}escaped[pos]=0;
 char data[2048];int n=snprintf(data,sizeof(data),
  "{\"logger\":\"%ls\",\"guid\":\"%08lx-%04x-%04x-%02x%02x%02x%02x%02x%02x%02x%02x\",\"etl\":\"%s\",\"state\":\"%s\",\"stop_status\":%lu}\n",
  name,(unsigned long)id->Data1,id->Data2,id->Data3,id->Data4[0],id->Data4[1],id->Data4[2],id->Data4[3],id->Data4[4],id->Data4[5],id->Data4[6],id->Data4[7],escaped,state,(unsigned long)status);
 return n>0&&(size_t)n<sizeof(data)&&write_utf8(path,data);
}
static unsigned parse_duration(const wchar_t *value)
{
    unsigned seconds = 0;
    if (!*value) return 0;
    for (; *value; ++value) {
        if (*value < L'0' || *value > L'9') return 0;
        seconds = seconds * 10u + (unsigned)(*value - L'0');
        if (seconds > MAX_SECONDS) return 0;
    }
    return seconds;
}

static int wait_for_duration(unsigned seconds)
{
    ULONGLONG deadline = GetTickCount64() + (ULONGLONG)seconds * 1000;
    while (!interrupted) {
        ULONGLONG now = GetTickCount64();
        if (now >= deadline) return 1;
        ULONGLONG remaining = deadline - now;
        Sleep((DWORD)(remaining > 100 ? 100 : remaining));
    }
    return 0;
}

int wmain(int argc,wchar_t **argv){int rc=1,started=0,handler=0,stop_ok=0,identity_ok=0;DWORD stop_status=ERROR_INVALID_FUNCTION;wchar_t out[MAX_PATH],etl[MAX_PATH],evtx[MAX_PATH],kernel[MAX_PATH],ci[MAX_PATH],counts[MAX_PATH],meta[MAX_PATH],clockfile[MAX_PATH],stopfile[MAX_PATH],sessionfile[MAX_PATH],partialfile[MAX_PATH],name[100]={0};EVENT_TRACE_PROPERTIES *p=NULL;TRACEHANDLE trace=0;GUID id={0};size_t props_bytes=0;FILETIME boot1,boot2,start,end,ci_before_time={0},ci_after_time={0};LARGE_INTEGER qstart={0},qend={0},frequency={0};uint64_t before=0,after=0;DWORD reason=0;uint32_t nk=0,nc=0;unsigned long long counters[4]={0};char hashes[4][65],bs[64],ss[64],es[64],cb[64],ca[64];
 unsigned duration = 0;
 if ((argc != 4 && argc != 6) || wcscmp(argv[1], L"--output") ||
     (argc == 6 && (wcscmp(argv[4], L"--duration-seconds") ||
                    !(duration = parse_duration(argv[5]))))) {
     fwprintf(stderr,L"usage: native-collector.exe --output NEW_DIRECTORY browser-etl-loss.exe [--duration-seconds N]\n");
     return 2;
 }
 if(!elevated()||!ci_enabled()){fwprintf(stderr,L"Elevated token and enabled CI Operational channel required\n");return 2;}
 if(GetFileAttributesW(argv[2])!=INVALID_FILE_ATTRIBUTES){fwprintf(stderr,L"Output already exists\n");return 2;}
 if(!GetFullPathNameW(argv[2],MAX_PATH,out,NULL)||!GetFullPathNameW(argv[3],MAX_PATH,meta,NULL)||GetFileAttributesW(meta)==INVALID_FILE_ATTRIBUTES){fwprintf(stderr,L"Invalid paths\n");return 2;}
 wchar_t reader[MAX_PATH];wcscpy(reader,meta);if(!CreateDirectoryW(out,NULL)){fwprintf(stderr,L"Cannot create output: %lu\n",GetLastError());return 2;}
 if(!join(etl,MAX_PATH,out,L"kernel.etl")||!join(evtx,MAX_PATH,out,L"ci.evtx")||!join(kernel,MAX_PATH,out,L"kernel.xml.txt")||!join(ci,MAX_PATH,out,L"ci.xml.txt")||!join(counts,MAX_PATH,out,L"reader.json")||!join(meta,MAX_PATH,out,L"capture.json")||!join(clockfile,MAX_PATH,out,L"clock.json")||!join(stopfile,MAX_PATH,out,L"stop.json")||!join(sessionfile,MAX_PATH,out,L"session.json")||!join(partialfile,MAX_PATH,out,L"etl-evidence.json"))goto done;
 fwprintf(stderr,L"ETL=%ls\nEVTX=%ls\nKernelXML=%ls\nCIXML=%ls\nMetadata=%ls\n",etl,evtx,kernel,ci,meta);
 if(!QueryPerformanceFrequency(&frequency)||frequency.QuadPart<=0)goto done;
 SYSTEMTIME now;GetSystemTime(&now);FILETIME t;SystemTimeToFileTime(&now,&t);boot1=from_ticks(ticks(t)-GetTickCount64()*10000ULL);
 if(!bookmark(&before,&ci_before_time)){fwprintf(stderr,L"CI pre-bookmark unavailable\n");goto done;}
 if(CoCreateGuid(&id)!=S_OK)goto done;
 swprintf(name,100,L"OSVGPU-browser-%08lx-%04x-%04x-%02x%02x%02x%02x%02x%02x%02x%02x",id.Data1,id.Data2,id.Data3,id.Data4[0],id.Data4[1],id.Data4[2],id.Data4[3],id.Data4[4],id.Data4[5],id.Data4[6],id.Data4[7]);
 size_t nb=(wcslen(name)+1)*sizeof(wchar_t),pb=(wcslen(etl)+1)*sizeof(wchar_t),sz=sizeof(*p)+nb+pb;props_bytes=sz;p=calloc(1,sz);if(!p)goto done;p->Wnode.BufferSize=(ULONG)sz;p->Wnode.Guid=id;p->Wnode.Flags=WNODE_FLAG_TRACED_GUID;p->Wnode.ClientContext=1;p->BufferSize=64;p->MinimumBuffers=32;p->MaximumBuffers=128;p->MaximumFileSize=128;p->LogFileMode=EVENT_TRACE_FILE_MODE_SEQUENTIAL;p->LoggerNameOffset=sizeof(*p);p->LogFileNameOffset=(ULONG)(sizeof(*p)+nb);memcpy((BYTE*)p+p->LoggerNameOffset,name,nb);memcpy((BYTE*)p+p->LogFileNameOffset,etl,pb);
 if(!lifecycle_receipt(sessionfile,name,&id,etl,"planned",ERROR_SUCCESS)){fwprintf(stderr,L"Cannot persist planned ETW session identity\n");goto done;}
 reason=StartTraceW(&trace,name,p);if(reason){fwprintf(stderr,L"StartTraceW: %lu\n",reason);goto done;}started=1;if(!SetConsoleCtrlHandler(on_ctrl,TRUE)){fwprintf(stderr,L"Console control handler registration failed: %lu\n",GetLastError());goto done;}handler=1;
 ENABLE_TRACE_PARAMETERS ep={0};ep.Version=ENABLE_TRACE_PARAMETERS_VERSION;reason=EnableTraceEx2(trace,&provider,EVENT_CONTROL_CODE_ENABLE_PROVIDER,4,0x50,0,0,&ep);if(reason){fwprintf(stderr,L"EnableTraceEx2: %lu\n",reason);goto done;}
 identity_ok=query_identity(trace,name,&id,etl,p,props_bytes);if(!identity_ok){fwprintf(stderr,L"ETW session identity mismatch\n");goto done;}
 if(!lifecycle_receipt(sessionfile,name,&id,etl,"active-verified",ERROR_SUCCESS))goto done;
 if(!stamp(&start,&qstart)){fwprintf(stderr,L"Start clock sample failed\n");goto done;}
 if(ticks(boot1)<20000000ULL || ticks(ci_before_time)<ticks(boot1)-20000000ULL || ticks(ci_before_time)>ticks(start)){fwprintf(stderr,L"CI pre-bookmark outside boot/start\n");goto done;}
 int entered;
 if (duration) {
     fwprintf(stderr,L"Session %ls active for %u seconds.\n", name, duration);
     entered = wait_for_duration(duration);
 } else {
     fwprintf(stderr,L"Session %ls active; launch and close browser, then press Enter (30 minute limit).\n", name);
     entered = wait_for_enter(GetStdHandle(STD_INPUT_HANDLE));
 }
 if(!stamp(&end,&qend)){fwprintf(stderr,L"End clock sample failed\n");goto done;}
 if(!entered||interrupted||qend.QuadPart<qstart.QuadPart||ticks(end)<ticks(start)){fwprintf(stderr,L"Input, interruption, or clock lifecycle error\n");goto done;}
 identity_ok=query_identity(trace,name,&id,etl,p,props_bytes);if(!identity_ok){fwprintf(stderr,L"ETW identity changed before stop\n");goto done;}
 stop_ok=stop_owned(trace,name,p,&stop_status);started=!stop_ok;
 if(!stop_ok){fwprintf(stderr,L"ETW stop failed: %lu\n",stop_status);goto done;}
 if(!lifecycle_receipt(stopfile,name,&id,etl,"stopped-verified",stop_status)||
    !lifecycle_receipt(sessionfile,name,&id,etl,"stopped-verified",stop_status)){fwprintf(stderr,L"Stop receipt write failed\n");goto done;}
 if(!run_reader(reader,etl,counts)||!read_counters(counts,counters)){fwprintf(stderr,L"Native reader failed\n");goto done;}
 WIN32_FILE_ATTRIBUTE_DATA partial_attr;if(!GetFileAttributesExW(etl,GetFileExInfoStandard,&partial_attr)||
    (partial_attr.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT))||
    partial_attr.nFileSizeHigh||partial_attr.nFileSizeLow>=127u*1024u*1024u||!json_hash(etl,hashes[0]))goto done;
 SYSTEMTIME partial_finish;GetSystemTime(&partial_finish);SystemTimeToFileTime(&partial_finish,&t);
 boot2=from_ticks(ticks(t)-GetTickCount64()*10000ULL);uint64_t partial_delta=ticks(boot1)>ticks(boot2)?ticks(boot1)-ticks(boot2):ticks(boot2)-ticks(boot1);
 iso(boot1,bs);iso(start,ss);iso(end,es);FILE *partial_clock=_wfopen(clockfile,L"wb");if(!partial_clock)goto done;
 fprintf(partial_clock,"{\"state\":\"etl-finalized-ci-pending\",\"boot_method\":\"system_utc_minus_GetTickCount64\",\"boot_uncertainty_ms\":2000,\"boot_before\":\"%s\",\"boot_after_delta_100ns\":%llu,\"qpc_frequency\":%lld,\"start_qpc\":%lld,\"end_qpc\":%lld,\"start_utc\":\"%s\",\"end_utc\":\"%s\",\"ci_before_record\":%llu}\n",bs,(unsigned long long)partial_delta,(long long)frequency.QuadPart,(long long)qstart.QuadPart,(long long)qend.QuadPart,ss,es,(unsigned long long)before);
 if(fclose(partial_clock)||partial_delta>20000000ULL)goto done;
 char partial_data[1024];int partial_n=snprintf(partial_data,sizeof(partial_data),"{\"state\":\"etl-finalized-ci-pending\",\"etl_sha256\":\"%s\",\"etl_bytes\":%lu,\"events_lost\":%llu,\"buffers_lost\":%llu,\"buffers_written\":%llu,\"provider_records\":%llu}\n",hashes[0],partial_attr.nFileSizeLow,counters[0],counters[1],counters[2],counters[3]);
 if(partial_n<=0||(size_t)partial_n>=sizeof(partial_data)||!write_utf8(partialfile,partial_data))goto done;
 for(int i=0;i<30&&!interrupted;i++){uint64_t candidate=0;FILETIME when={0};if(bookmark(&candidate,&when)&&candidate>before&&ticks(when)>=ticks(end)){after=candidate;ci_after_time=when;break;}Sleep(1000);}if(!after || after<=before || after-before>MAX_EVENTS || ticks(ci_after_time)<ticks(end)){fwprintf(stderr,L"CI post-bookmark unavailable\n");goto done;}
 SYSTEMTIME finish;GetSystemTime(&finish);SystemTimeToFileTime(&finish,&t);boot2=from_ticks(ticks(t)-GetTickCount64()*10000ULL);uint64_t delta=ticks(boot1)>ticks(boot2)?ticks(boot1)-ticks(boot2):ticks(boot2)-ticks(boot1);if(delta>20000000ULL){fwprintf(stderr,L"Boot estimate changed\n");goto done;}
 wchar_t xpath[256];swprintf(xpath,256,L"*[System[EventRecordID >= %llu and EventRecordID <= %llu]]",(unsigned long long)before,(unsigned long long)after);if(!EvtExportLog(NULL,channel,xpath,evtx,EvtExportLogChannelPath)){fwprintf(stderr,L"EvtExportLog: %lu\n",GetLastError());goto done;}
 if(!export_xml(etl,kernel,&nk)||!export_xml(evtx,ci,&nc)||
    !ci_export_has_bookmarks(evtx,before,ci_before_time,after,ci_after_time)){
  fwprintf(stderr,L"XML export or CI bookmark validation failed\n");goto done;
 }
 WIN32_FILE_ATTRIBUTE_DATA a;if(!GetFileAttributesExW(etl,GetFileExInfoStandard,&a)||a.nFileSizeHigh||a.nFileSizeLow>=127u*1024u*1024u||counters[0]||counters[1]||counters[3]!=nk){fwprintf(stderr,L"ETL loss, cap or record mismatch\n");goto done;}
 if(!json_hash(etl,hashes[0])||!json_hash(evtx,hashes[1])||!json_hash(kernel,hashes[2])||!json_hash(ci,hashes[3]))goto done;
 iso(boot1,bs);iso(start,ss);iso(end,es);iso(ci_before_time,cb);iso(ci_after_time,ca);
 FILE *f=_wfopen(clockfile,L"wb");if(!f)goto done;fprintf(f,"{\"boot_method\":\"system_utc_minus_GetTickCount64\",\"boot_uncertainty_ms\":2000,\"boot_before\":\"%s\",\"boot_after_delta_100ns\":%llu,\"qpc_frequency\":%lld,\"start_qpc\":%lld,\"end_qpc\":%lld,\"ci_before\":{\"record\":%llu,\"utc\":\"%s\"},\"ci_after\":{\"record\":%llu,\"utc\":\"%s\"}}\n",bs,(unsigned long long)delta,(long long)frequency.QuadPart,(long long)qstart.QuadPart,(long long)qend.QuadPart,(unsigned long long)before,cb,(unsigned long long)after,ca);if(fclose(f))goto done;
 wchar_t computer_w[MAX_COMPUTERNAME_LENGTH+1];DWORD computer_len=MAX_COMPUTERNAME_LENGTH+1;char computer[256];if(!GetComputerNameW(computer_w,&computer_len)||!WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,computer_w,-1,computer,sizeof(computer),NULL,NULL))goto done;f=_wfopen(meta,L"wb");if(!f)goto done;fprintf(f,"{\"computer\":\"%s\",\"boot\":\"%s\",\"logger\":\"%ls\",\"start\":\"%s\",\"end\":\"%s\",\"events_lost\":%llu,\"buffers_lost\":%llu,\"buffers_written\":%llu,\"provider_records\":%llu,\"size_limited\":false,\"kernel_records\":%u,\"ci_records\":%u,\"ci_xpath\":\"*[System[EventRecordID >= %llu and EventRecordID <= %llu]]\",\"etl_sha256\":\"%s\",\"ci_evtx_sha256\":\"%s\",\"kernel_sha256\":\"%s\",\"ci_sha256\":\"%s\"}\n",computer,bs,name,ss,es,counters[0],counters[1],counters[2],counters[3],nk,nc,(unsigned long long)before,(unsigned long long)after,hashes[0],hashes[1],hashes[2],hashes[3]);if(fclose(f))goto done;rc=0;
 done:if(started){stop_ok=stop_owned(trace,name,p,&stop_status);fwprintf(stderr,L"Owned session stop: %lu\n",stop_status);if(!stop_ok)rc=1;}
 if(trace && name[0]){if(!lifecycle_receipt(stopfile,name,&id,etl,stop_ok?(identity_ok?"stopped-verified":"stopped-unverified"):"stop-failed",stop_status)){fwprintf(stderr,L"Stop receipt unavailable; logger %ls, STOP status %lu\n",name,stop_status);rc=1;}}
 if(handler)SetConsoleCtrlHandler(on_ctrl,FALSE);
 free(p);if(rc)fwprintf(stderr,L"Capture incomplete; owned output retained: %ls\n",out);return rc;}
