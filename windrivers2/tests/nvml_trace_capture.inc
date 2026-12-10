/* SPDX-License-Identifier: MIT */
/* The 664 TSV/sidecar recorder is a consumer of the shared hook. */
static LONG call_sequence;
static BOOL snapshot(const void *src, void *out, SIZE_T bytes)
{
    SIZE_T got;
    return src && ReadProcessMemory(GetCurrentProcess(), src, out, bytes, &got) && got == bytes;
}

static long long qpc(void)
{
    LARGE_INTEGER tick;
    QueryPerformanceCounter(&tick);
    return tick.QuadPart;
}

static SRWLOCK trace_lock=SRWLOCK_INIT;
static FILE *rows,*body;
static char current[96];
static unsigned used;
static long long frequency;
static int trace_open(void)
{
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f); frequency=f.QuadPart;
    rows=fopen(TRACE_BASE ".tsv","wb"); body=fopen(TRACE_BASE ".bin","wb");
    if(!rows || !body) { perror("open trace"); return 0; }
    fprintf(rows,"seq\tthread\tquery\tapi\tevent\tstatus\tms\tbuffer\tsize\toffset\tsaved\thex64\tdetails\n");
    fflush(rows);
    return 1;
}
static void phase(const char *label)
{
    AcquireSRWLockExclusive(&trace_lock);
    snprintf(current,sizeof current,"%s",label?label:"");
    fprintf(rows,"%ld\t%lu\t%s\t-\tmarker\t-\t-\t-\t0\t0\t0\t-\t-\n",
            ++call_sequence,GetCurrentThreadId(),label?label:"end");
    fflush(rows);
    ReleaseSRWLockExclusive(&trace_lock);
}
typedef struct { const char *name; const void *ptr; unsigned size; } region;
static void capture(long seq,const char *label,const char *name,const char *event,
                    region r,unsigned allowance)
{
    unsigned char bytes[32768];
    unsigned n=min(min(r.size,allowance),4194304u-used);
    unsigned prefix=min(64u,r.size);
    unsigned read=max(n,prefix);
    if(read && !snapshot(r.ptr,bytes,read)) {
        n=0;
        if(!snapshot(r.ptr,bytes,prefix)) prefix=0;
    }
    unsigned offset=used;
    if(n) { n=(unsigned)fwrite(bytes,1,n,body); used+=n; fflush(body); }
    fprintf(rows,"%ld\t%lu\t%s\tD3DKMT%s\t%s\t-\t-\t%s\t%u\t%u\t%u\t",
            seq,GetCurrentThreadId(),label,name,event,r.name,r.size,offset,n);
    for(unsigned i=0;i<prefix;i++) fprintf(rows,"%02x",bytes[i]);
    fputs("\t-\n",rows);
}
static unsigned word(const void *p) { unsigned v; memcpy(&v,p,sizeof v); return v; }
static LONG capture_call(const char *name, size_t argument_bytes, void *arg,
                         kmtring_original original)
{
    DWORD incoming=GetLastError();
    char label[sizeof current],detail[512]="-";
    AcquireSRWLockExclusive(&trace_lock);
    if(!current[0]) {
        ReleaseSRWLockExclusive(&trace_lock);
        SetLastError(incoming); return original(arg);
    }
    strcpy(label,current);
    LONG seq=++call_sequence;
    region r[3]={{"argument",arg,(unsigned)argument_bytes}};
    unsigned nr=(unsigned)argument_bytes?1:0;
    D3DKMT_ESCAPE esc;
    D3DKMT_QUERYADAPTERINFO q;
    D3DKMT_CREATEALLOCATION a;
    D3DDDI_MAPGPUVIRTUALADDRESS m;
    if(!strcmp(name,"Escape") && snapshot(arg,&esc,sizeof esc)) {
        r[0]=(region){"escape",esc.pPrivateDriverData,esc.PrivateDriverDataSize}; nr=1;
        BYTE h[80];
        if(r[0].size==sizeof h && snapshot(r[0].ptr,h,sizeof h) &&
           word(h)==0x4e564441 && word(h+16)==0x05000024) {
            void *ptr; memcpy(&ptr,h+64,sizeof ptr);
            r[nr++]=(region){"NVOS54.params",ptr,word(h+72)};
        }
        snprintf(detail,sizeof detail,"type=%u flags=%#x hadapter=%#x hdevice=%#x hcontext=%#x",
                 esc.Type,esc.Flags.Value,esc.hAdapter,esc.hDevice,esc.hContext);
    } else if(!strcmp(name,"QueryAdapterInfo") && snapshot(arg,&q,sizeof q)) {
        r[0]=(region){"adapter-info",q.pPrivateDriverData,q.PrivateDriverDataSize}; nr=1;
        snprintf(detail,sizeof detail,"type=%u hadapter=%#x",q.Type,q.hAdapter);
    } else if((!strcmp(name,"CreateAllocation") || !strcmp(name,"CreateAllocation2")) && snapshot(arg,&a,sizeof a)) {
        snprintf(detail,sizeof detail,"count=%u flags=%#x runtime_bytes=%u driver_bytes=%u",
                 a.NumAllocations,word(&a.Flags),a.PrivateRuntimeDataSize,a.PrivateDriverDataSize);
        for(unsigned i=0;i<a.NumAllocations && i<256;i++) {
            D3DDDI_ALLOCATIONINFO first;
            D3DDDI_ALLOCATIONINFO2 second;
            unsigned len,flags; const void *ptr;
            if(!strcmp(name,"CreateAllocation2") && snapshot(a.pAllocationInfo2+i,&second,sizeof second)) {
                len=second.PrivateDriverDataSize; flags=word(&second.Flags); ptr=second.pPrivateDriverData;
            } else if(!strcmp(name,"CreateAllocation") && snapshot(a.pAllocationInfo+i,&first,sizeof first)) {
                len=first.PrivateDriverDataSize; flags=word(&first.Flags); ptr=first.pPrivateDriverData;
            } else break;
            BYTE hdr[20];
            fprintf(rows,"%ld\t%lu\t%s\tD3DKMT%s\talloc\t-\t-\tdescriptor\t%u\t0\t0\t\tindex=%u flags=%#x",
                    seq,GetCurrentThreadId(),label,name,len,i,flags);
            if(len>=sizeof hdr && snapshot(ptr,hdr,sizeof hdr)) {
                fprintf(rows," word_10=%#x",word(hdr+16));
                if(len==0x24e && word(hdr)==0x4e564441 && word(hdr+4)==0x10004) {
                    unsigned long long bytes;
                    if(snapshot((const BYTE *)ptr+0xc6,&bytes,sizeof bytes))
                        fprintf(rows," kind=%#x bytes_c6=%llu",word(hdr+16),bytes);
                }
            }
            fputc('\n',rows);
        }
    } else if(!strcmp(name,"MapGpuVirtualAddress") && snapshot(arg,&m,sizeof m)) {
        snprintf(detail,sizeof detail,"allocation=%#x pages=%llu offset_pages=%llu base=%#llx min=%#llx max=%#llx protection=%#llx driver_protection=%#llx",
                 m.hAllocation,m.SizeInPages,m.OffsetInPages,m.BaseAddress,m.MinimumAddress,m.MaximumAddress,
                 (unsigned long long)m.Protection.Value,m.DriverProtection);
    }
    fprintf(rows,"%ld\t%lu\t%s\tD3DKMT%s\tenter\t-\t-\t-\t0\t0\t0\t\t%s\n",
            seq,GetCurrentThreadId(),label,name,detail);
    unsigned limits[3]={32768,0,0};
    if(nr>1) limits[1]=32768-min(32768u,r[0].size);
    for(unsigned i=0;i<nr;i++) capture(seq,label,name,"in",r[i],limits[i]);
    fflush(rows);
    ReleaseSRWLockExclusive(&trace_lock);
    long long start=qpc();
    SetLastError(incoming);
    NTSTATUS st=original(arg);
    DWORD outgoing=GetLastError();
    long long end=qpc();
    AcquireSRWLockExclusive(&trace_lock);
    for(unsigned i=0;i<nr;i++) capture(seq,label,name,"out",r[i],limits[i]);
    fprintf(rows,"%ld\t%lu\t%s\tD3DKMT%s\treturn\t%08lx\t%.3f\t-\t0\t0\t0\t\t-\n",
            seq,GetCurrentThreadId(),label,name,(DWORD)st,1000.0*(end-start)/frequency);
    fflush(rows);
    ReleaseSRWLockExclusive(&trace_lock);
    SetLastError(outgoing); return st;
}
