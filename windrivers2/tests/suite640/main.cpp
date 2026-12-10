// SPDX-License-Identifier: MIT
#include "suite.hpp"
#include <string>
ComPtr<IDXGIAdapter> adapter() {
    ComPtr<IDXGIFactory> f;CHECK(CreateDXGIFactory(IID_PPV_ARGS(&f)));
    ComPtr<IDXGIAdapter> vendor;
    for(UINT i=0;;i++){
        ComPtr<IDXGIAdapter> a;HRESULT hr=f->EnumAdapters(i,&a);if(hr==DXGI_ERROR_NOT_FOUND)break;
        CHECK(hr);DXGI_ADAPTER_DESC desc;CHECK(a->GetDesc(&desc));
        if(wcsstr(desc.Description,L"Open Source vGPU"))return a;
        if(!vendor && desc.VendorId==0x10de)vendor=a;
    }
    if(!vendor)throw std::runtime_error("vGPU adapter absent");
    return vendor;
}
struct Diff {int worst=0;size_t first=SIZE_MAX;};
static Diff compare(const Image& ref,const Image& got,int tolerance){
    if(ref.size()!=side*side*4 || got.size()!=ref.size())throw std::runtime_error("invalid image shape");
    Diff diff;
    for(size_t i=0;i<ref.size();i++){
        int delta=abs(int(ref[i])-int(got[i]));diff.worst=std::max(diff.worst,delta);
        if(delta>tolerance && diff.first==SIZE_MAX)diff.first=i/4;
    }
    return diff;
}
// These masks paint the center magenta and leave the top-left clear.
static bool maskFixture(Case id) { return id==BGRA || id==Bias || id==Stencil; }
static bool maskPixels(const Image& image) {
    const size_t center=4*((side/2)*side+side/2);
    return image[center]==255 && !image[center+1] && image[center+2]==255 &&
        image[center+3]==255 && image[0]<image[1] && image[1]<image[2] && image[3]==255;
}
static void ppm(const std::string& path,const Image& image) {
    FILE* f=fopen(path.c_str(),"wb");if(!f)throw std::runtime_error("cannot open "+path);
    bool ok=fprintf(f,"P6\n%u %u\n255\n",side,side)>0;
    for(unsigned y=0;y<side;y++) {
        BYTE row[side*3];for(unsigned x=0;x<side;x++)memcpy(row+x*3,&image[(y*side+x)*4],3);
        ok=(fwrite(row,1,sizeof(row),f)==sizeof(row)) && ok;
    }
    if(fclose(f)!=0 || !ok)throw std::runtime_error("cannot save "+path);
}
static int child(const Spec& s,const char* group,bool nullAdapter) {
    auto scene=strcmp(group,"A10")==0?scene10:scene11;
    Frame ref,got;
    printf("RUN %s reference=WARP\n",s.name);
    try{ref=scene(s.id,true);}catch(const std::exception& e){printf("REFERENCE FAIL %s\n",e.what());return 2;}
    printf("RUN %s candidate=%s\n",s.name,nullAdapter?"WARP":"vGPU");
    try{got=scene(s.id,nullAdapter);}
    catch(const Unsupported& e){printf("CAPABILITY %s\n",e.what());return 77;}
    if(got.images.size()!=ref.images.size() || ref.images.empty())throw std::runtime_error("attachment count");
    bool failed=false;int maximum=0;
    for(size_t n=0;n<ref.images.size();n++){
        Diff diff=compare(ref.images[n],got.images[n],s.tolerance);maximum=std::max(maximum,diff.worst);
        bool countMismatch=got.samples!=ref.samples || (s.id==Occlusion && ref.samples==0);
        bool maskMismatch=maskFixture(s.id) && (!maskPixels(ref.images[n]) || !maskPixels(got.images[n]));
        if(diff.first==SIZE_MAX && !countMismatch && !maskMismatch)continue;
        if(maskMismatch)printf("MASK center or clear corner differs from fixture\n");
        failed=true;
        if(diff.first!=SIZE_MAX){
            size_t i=diff.first*4;const BYTE* a=&got.images[n][i];const BYTE* b=&ref.images[n][i];
            printf("DIFF rt=%zu xy=%zu,%zu candidate=%u,%u,%u,%u warp=%u,%u,%u,%u max=%d tolerance=%d\n",
                n,diff.first%side,diff.first/side,a[0],a[1],a[2],a[3],b[0],b[1],b[2],b[3],diff.worst,s.tolerance);
        }
        if(countMismatch)printf("QUERY candidate=%llu warp=%llu\n",got.samples,ref.samples);
        std::string base=std::string("d3d11-suite-")+group+"-"+s.name+"-rt"+std::to_string(n);
        ppm(base+"-candidate.ppm",got.images[n]);ppm(base+"-warp.ppm",ref.images[n]);
        printf("DUMP %s-candidate.ppm %s-warp.ppm\n",base.c_str(),base.c_str());
    }
    if(!failed)printf("COMPARE %s max=%d tolerance=%d samples=%llu\n",s.name,maximum,s.tolerance,got.samples);
    return failed?1:0;
}
static DWORD launch(const std::string& args,DWORD timeout) {
    char exe[MAX_PATH];DWORD n=GetModuleFileNameA(nullptr,exe,MAX_PATH);
    if(!n || n>=MAX_PATH)throw std::runtime_error("executable path");
    std::string cmd="\""+std::string(exe)+"\" "+args;
    STARTUPINFOA si={};si.cb=sizeof(si);PROCESS_INFORMATION pi={};
    fflush(nullptr);
    if(!CreateProcessA(exe,cmd.data(),nullptr,nullptr,TRUE,0,nullptr,nullptr,&si,&pi))
        throw std::runtime_error("CreateProcess error "+std::to_string(GetLastError()));
    CloseHandle(pi.hThread);
    DWORD rc=0,wait=WaitForSingleObject(pi.hProcess,timeout);
    if(wait!=WAIT_OBJECT_0){
        TerminateProcess(pi.hProcess,124);WaitForSingleObject(pi.hProcess,2000);
        rc=wait==WAIT_TIMEOUT?124:125;
    } else if(!GetExitCodeProcess(pi.hProcess,&rc))rc=125;
    CloseHandle(pi.hProcess);return rc;
}
static bool validGroup(const char* g){return !strcmp(g,"A") || !strcmp(g,"A10") || !strcmp(g,"B");}
static bool member(const Spec& s,const char* g){return (s.id>=Array)==(!strcmp(g,"B"));}
int main(int argc,char** argv) {
    setvbuf(stdout,nullptr,_IONBF,0);
    SetErrorMode(SEM_FAILCRITICALERRORS|SEM_NOGPFAULTERRORBOX|SEM_NOOPENFILEERRORBOX);
    try {
        if(argc==2 && !strcmp(argv[1],"--fixture-wait")){Sleep(10000);return 1;}
        if(argc==2 && !strcmp(argv[1],"--fixture-compare")){
            Image a(side*side*4,17),b=a;b[7]=19;auto diff=compare(a,b,1);
            if(diff.first!=1 || diff.worst!=2 || compare(a,b,2).first!=SIZE_MAX)return 1;
            if(!maskFixture(BGRA) || !maskFixture(Bias) || !maskFixture(Stencil))return 1;
            const size_t center=4*((side/2)*side+side/2);
            a[0]=32;a[1]=64;a[2]=191;a[3]=255;
            a[center]=a[center+2]=a[center+3]=255;a[center+1]=0;
            if(!maskPixels(a))return 1;
            std::swap(a[0],a[2]);if(maskPixels(a))return 1;
            std::swap(a[0],a[2]);a[center+1]=1;if(maskPixels(a))return 1;
            // Keep the staging oracle byte-exact and sensitive to either axis.
            for(unsigned y=0;y<side;y++)for(unsigned x=0;x<side;x++) {
                uint32_t pixel=pitchPixel(x,y);
                memcpy(&a[(y*side+x)*4],&pixel,4);
            }
            b=a;b[4*(side+3)]^=1;
            if(compare(a,b,0).first!=side+3 || pitchPixel(1,2)==pitchPixel(2,1))return 1;
            for(const auto& s:cases)
                if((s.id==Clear || s.id==CopyBox || s.id==Point || s.id==Pitch) && s.tolerance)return 1;
            return 0;
        }
        if(argc==2 && !strcmp(argv[1],"--self-test")){
            if(launch("--fixture-compare",10000)!=0 || launch("--fixture-wait",200)!=124)return 1;
            puts("RESULT suite harness PASS");return 0;
        }
        if(argc==5 && !strcmp(argv[1],"--child") && validGroup(argv[2]) &&
            (!strcmp(argv[4],"hardware") || !strcmp(argv[4],"warp"))){
            for(auto& s:cases)if(member(s,argv[2]) && !strcmp(s.name,argv[3]))
                return child(s,argv[2],!strcmp(argv[4],"warp"));
            return 2;
        }
        if((argc!=3 && argc!=4) || strcmp(argv[1],"--group") || !validGroup(argv[2]) ||
            (argc==4 && strcmp(argv[3],"--null-adapter"))){
            puts("usage: d3d11_suite_640.exe --group A|A10|B [--null-adapter]");return 2;
        }
        if(GetProcAddress(GetModuleHandleW(L"ntdll.dll"),"wine_get_version")){
            puts("Microsoft WARP reference requires native Windows");return 2;
        }
        printf("CONFIG group=%s candidate=%s reference=Microsoft-WARP watchdog_ms=30000\n",
            argv[2],argc==4?"WARP":"vGPU");
        unsigned pass=0,fail=0,skip=0;
        for(auto& s:cases)if(member(s,argv[2])){
            printf("TEST %s BEGIN\n",s.name);
            auto rc=launch(std::string("--child ")+argv[2]+" "+s.name+(argc==4?" warp":" hardware"),30000);
            if(rc==0)pass++;else if(rc==77)skip++;else fail++;
            const char* detail=rc==0?"warp-match":rc==77?"capability":rc==124?"watchdog":
                rc==1?"mismatch":rc==2?"setup-or-reference":"child-error";
            printf("TEST %s %s rc=%lu detail=%s\n",s.name,rc==0?"PASS":rc==77?"SKIP":"FAIL",rc,detail);
        }
        printf("RESULT d3d11 suite group=%s pass=%u fail=%u skip=%u\n",argv[2],pass,fail,skip);
        return (fail || !pass)?1:0;
    } catch(const std::exception& e){printf("ERROR %s\n",e.what());return 2;}
}
