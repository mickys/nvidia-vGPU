/* MIT. CPU-only DLL ABI/owned-DXBC adapter probe. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "osvgpu/compiler.h"
#include "osvgpu/shader.h"
#ifdef _WIN64
_Static_assert(sizeof(struct osvgpu_compile_request) == 56, "request ABI");
_Static_assert(sizeof(struct osvgpu_compiled_program) == 208, "program ABI");
#else
_Static_assert(sizeof(void *) == 4, "x86 pointer ABI");
_Static_assert(sizeof(struct osvgpu_compile_request) == 44, "request ABI");
_Static_assert(sizeof(struct osvgpu_compiled_program) == 200, "program ABI");
#endif
typedef int (*compile_fn)(const struct osvgpu_compile_request *, struct osvgpu_compiled_program *, char *, uint32_t);
typedef void (*free_fn)(struct osvgpu_compiled_program *);
static uint32_t word(const void *p) { uint32_t v; memcpy(&v,p,4); return v; }
static int save(const char *path,const void *data,size_t bytes)
{
    FILE *f=fopen(path,"wb"); if(!f)return -1;
    int status=fwrite(data,1,bytes,f)==bytes?0:-1;
    if(fclose(f))status=-1;
    return status;
}
int main(int argc,char **argv)
{
    if(argc!=5 && argc!=6)return 2;
    uint32_t expected_cb=0,expected_srv=0,expected_sampler=0;
    int bound_cb=0,frontend_failure=0,tutorial07=0,geometry=0;
    int array_sample=0, array_reject=0, array_query=0;
    const int reject_bound_texture = argc==6 && !strcmp(argv[5],"--expect-bound-texture-unsupported");
    if(argc==6 && !strncmp(argv[5],"--cb-mask=",10)){
        char *end;unsigned long mask=strtoul(argv[5]+10,&end,0);
        if(*end || end==argv[5]+10 || mask>0x3fff)return 2;
        expected_cb=(uint32_t)mask;bound_cb=1;
    }else if(argc==6 && !strcmp(argv[5],"--expect-frontend-failure")){
        bound_cb=1;frontend_failure=1;
    }else if(argc==6 && !strcmp(argv[5],"--texture-t3-s5")){
        expected_srv=1u<<3;expected_sampler=1u<<5;bound_cb=1;
    }else if(argc==6 && !strcmp(argv[5],"--array-sample")){
        expected_srv=1u<<3;expected_sampler=1u<<5;bound_cb=1;
        array_sample=1;
    }else if(argc==6 && (!strcmp(argv[5],"--array-query") ||
                         !strcmp(argv[5],"--array-query-sample") ||
                         !strcmp(argv[5],"--array-load") ||
                         !strcmp(argv[5],"--array-level"))){
        /* An array instruction on t3 that needs no sampler (a size query, a
         * Load) or the one at s5 (a query with a sample, SampleLevel). */
        array_query=1;expected_srv=1u<<3;
        expected_sampler=!strcmp(argv[5],"--array-query-sample") ||
            !strcmp(argv[5],"--array-level") ? 1u<<5 : 0;
    }else if(argc==6 && !strcmp(argv[5],"--array-unsupported")){
        array_sample=1;array_reject=1;
    }else if(argc==6 && !strcmp(argv[5],"--array-disabled")){
        array_reject=1;
    }else if(argc==6 && !strcmp(argv[5],"--tutorial07-ps")){
        expected_cb=1u<<2;expected_srv=1;expected_sampler=1;tutorial07=1;
    }else if(argc==6 && !strcmp(argv[5],"--tutorial07-vs")){
        expected_cb=7;tutorial07=1;
    }else if(argc==6 && !strcmp(argv[5],"--geometry")){
        geometry=1;
    }else if(argc==6 && !reject_bound_texture && strcmp(argv[5],"--expect-unsupported"))return 2;
    char dll_path[32768]; DWORD length=GetFullPathNameA(argv[1],sizeof(dll_path),dll_path,NULL);
    if(!length || length>=sizeof(dll_path))return 2;
    HMODULE module=LoadLibraryExA(dll_path,NULL,LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_SYSTEM32);
    if(!module){printf("LoadLibraryError=%lu\n",GetLastError());return 1;}
    FARPROC p=GetProcAddress(module,"osvgpu_compiler_compile");compile_fn compile;
    memcpy(&compile,&p,sizeof(compile));
    p=GetProcAddress(module,"osvgpu_compiler_free");free_fn release;
    memcpy(&release,&p,sizeof(release));
    if(!compile || !release)return 1;
    FILE *f=fopen(argv[2],"rb");if(!f)return 1;
    if(fseek(f,0,SEEK_END))return 1;
    long bytes=ftell(f);
    if(bytes<32 || bytes>1048576 || fseek(f,0,SEEK_SET))return 1;
    unsigned char *blob=malloc((size_t)bytes);if(!blob)return 1;
    if(fread(blob,1,(size_t)bytes,f)!=(size_t)bytes)return 1;
    fclose(f);
    if(memcmp(blob,"DXBC",4) || word(blob+24)!=(uint32_t)bytes)return 1;
    uint32_t sections=word(blob+28);if(sections>((uint32_t)bytes-32)/4)return 1;
    struct osvgpu_compiler_signature inputs[128],outputs[128];
    struct osvgpu_compile_request req={.size=sizeof(req),.abi=OSVGPU_COMPILER_ABI,.sm=89,.inputs=inputs,.outputs=outputs};
    for(uint32_t i=0;i<sections;i++){
        uint32_t offset=word(blob+32+4*i);
        if(offset%4 || offset>(uint32_t)bytes-8)return 1;
        uint32_t tag=word(blob+offset),size=word(blob+offset+4);
        if(size>(uint32_t)bytes-offset-8)return 1;
        const unsigned char *data=blob+offset+8;
        if(tag==0x52444853u || tag==0x58454853u){if(size<12 || size%4)return 1;req.code=(const uint32_t*)data;req.dwords=size/4;req.stage=word(data)>>16;}
        const int stream_signature = tag==0x3547534fu; /* OSG5 */
        if(tag==0x4e475349u || tag==0x4e47534fu || stream_signature){
            if(size<8)return 1;
            uint32_t count=word(data);
            const uint32_t stride = stream_signature ? 28 : 24;
            if(count>128 || count>(size-8)/stride)return 1;
            struct osvgpu_compiler_signature *sig=tag==0x4e475349u?inputs:outputs;
            if(tag==0x4e475349u)req.input_count=count;else req.output_count=count;
            for(uint32_t j=0;j<count;j++){
                const unsigned char *entry=data+8+j*stride;
                if(stream_signature){
                    if(word(entry)!=0)return 1;
                    entry+=4;
                }
                sig[j]=(struct osvgpu_compiler_signature){word(entry+8),word(entry+16),word(entry+20)&15};
            }
        }
    }
    if(bound_cb)req.flags=OSVGPU_COMPILE_BOUND_CBUFS;
    if(expected_srv || reject_bound_texture)req.flags|=OSVGPU_COMPILE_BOUND_TEXTURES;
    if(array_sample || array_reject)req.flags|=OSVGPU_COMPILE_BOUND_TEXTURES;
    if(array_sample)req.flags|=OSVGPU_COMPILE_ARRAY_SAMPLE;
    if(tutorial07){
        if(req.stage!=(expected_srv ? 0u : 1u))return 1;
        req.flags=OSVGPU_COMPILE_BOUND_CBUFS | OSVGPU_COMPILE_BOUND_TEXTURES |
            OSVGPU_COMPILE_ZERO_BASED_VERTEX_ID | OSVGPU_COMPILE_BUFFER_LOADS;
    }
    if(geometry && req.stage!=OSVGPU_SHADER_GEOMETRY)return 1;
    struct osvgpu_compiled_program out={.size=sizeof(out),.abi=OSVGPU_COMPILER_ABI};char error[1024]={0};
    if(array_query){
        /* The user-mode driver's call: compile_array, which also says which
         * slots are arrays. Without the opt-in the shader stays refused. */
        typedef int (*compile_array_fn)(const struct osvgpu_compile_request*,
            struct osvgpu_compiled_program*,char*,uint32_t,uint32_t[4]);
        p=GetProcAddress(module,"osvgpu_compiler_compile_array");compile_array_fn compile_array;
        memcpy(&compile_array,&p,sizeof(compile_array));
        if(!compile_array)return 1;
        req.flags=OSVGPU_COMPILE_BOUND_CBUFS|OSVGPU_COMPILE_BOUND_TEXTURES|
            OSVGPU_COMPILE_ZERO_BASED_VERTEX_ID|OSVGPU_COMPILE_BUFFER_LOADS;
        int refused=compile(&req,&out,error,sizeof(error));
        printf("WithoutOptInStatus=%d Error=%s\n",refused,error);
        if(refused!=OSVGPU_COMPILE_UNSUPPORTED || out.code)return 1;
        req.flags|=OSVGPU_COMPILE_ARRAY_SAMPLE;
        uint32_t arrays[4]={0};
        int status=compile_array(&req,&out,error,sizeof(error),arrays);
        printf("CompileStatus=%d Error=%s\n",status,error);
        if(status || !out.code || !out.code_bytes)return 1;
        printf("CodeBytes=%u Gprs=%u SrvMask0=%u ArrayMask0=%u SamplerMask=%u\n",
            out.code_bytes,out.gprs,out.srv_mask[0],arrays[0],out.sampler_mask);
        if(out.srv_mask[0]!=expected_srv || out.srv_mask[1] || out.srv_mask[2] || out.srv_mask[3] ||
           arrays[0]!=expected_srv || arrays[1] || arrays[2] || arrays[3] ||
           out.buffer_mask[0] || out.sampler_mask!=expected_sampler)return 1;
        if(save(argv[3],out.code,out.code_bytes) || save(argv[4],out.sph,sizeof(out.sph)))return 1;
        release(&out);free(blob);FreeLibrary(module);
        puts("PASS: compiles with the opt-in only, with the array mask");return 0;
    }
    int status=compile(&req,&out,error,sizeof(error));
    printf("CompileStatus=%d Error=%s\n",status,error);
    if(reject_bound_texture){
        struct osvgpu_compiled_program empty;
        memset(&empty,0,sizeof(empty));
        empty.size=sizeof(empty);empty.abi=OSVGPU_COMPILER_ABI;
        int valid=status==OSVGPU_COMPILE_UNSUPPORTED && error[0] &&
            !memcmp(&out,&empty,sizeof(out));
        release(&out);free(blob);FreeLibrary(module);
        return valid ? 0 : 1;
    }
    if(array_reject){
        int valid=status==OSVGPU_COMPILE_UNSUPPORTED && !out.code && !out.code_bytes && error[0];
        release(&out);free(blob);FreeLibrary(module);
        return valid ? 0 : 1;
    }
    if(argc==6 && !strcmp(argv[5],"--expect-unsupported")){
        int valid = status == OSVGPU_COMPILE_UNSUPPORTED && !out.code && !out.code_bytes;
        if (valid) {
            --req.dwords;
            status = compile(&req, &out, error, sizeof(error));
            printf("TruncatedCompileStatus=%d Error=%s\n", status, error);
            valid = status == OSVGPU_COMPILE_INVALID && !out.code && !out.code_bytes;
        }
        free(blob);
        FreeLibrary(module);
        return valid ? 0 : 1;
    }
    if(frontend_failure){
        for(unsigned attempt=0;attempt<16;attempt++){
            if(status!=OSVGPU_COMPILE_FAILED || out.code || !error[0])return 1;
            release(&out);
            status=compile(&req,&out,error,sizeof(error));
        }
        if(status!=OSVGPU_COMPILE_FAILED || out.code)return 1;
        release(&out);free(blob);FreeLibrary(module);
        puts("PASS: repeated frontend failure cleanup, no native output");return 0;
    }
    if(status || !out.code || !out.code_bytes || out.cb_mask!=expected_cb)return 1;
    if((expected_srv || tutorial07) && (out.srv_mask[0]!=expected_srv || out.srv_mask[1] ||
        out.srv_mask[2] || out.srv_mask[3] || out.sampler_mask!=expected_sampler))return 1;
    if(tutorial07 && (out.stage!=req.stage || out.sm!=req.sm || out.local_bytes ||
        out.code_bytes%16 || !out.gprs || out.gprs>255 || out.buffer_mask[0] ||
        out.buffer_mask[1] || out.buffer_mask[2] || out.buffer_mask[3]))return 1;
    if(geometry && (out.stage!=req.stage || out.sm!=req.sm || out.local_bytes ||
        out.code_bytes%16 || !out.gprs || out.gprs>255 || out.sampler_mask ||
        memcmp(out.srv_mask, (uint32_t[4]){0}, sizeof(out.srv_mask)) ||
        memcmp(out.buffer_mask, (uint32_t[4]){0}, sizeof(out.buffer_mask))))return 1;
    printf("Stage=%u SM=%u CodeBytes=%u Gprs=%u CbMask=%u SrvMask0=%u SamplerMask=%u\n",
        out.stage,out.sm,out.code_bytes,out.gprs,out.cb_mask,out.srv_mask[0],out.sampler_mask);
    void *owned=out.code;
    if(compile(&req,&out,error,sizeof(error))!=OSVGPU_COMPILE_INVALID || out.code!=owned)return 1;
    if(save(argv[3],out.code,out.code_bytes) || save(argv[4],out.sph,sizeof(out.sph)))return 1;
    if (geometry) {
        struct osvgpu_compiled_program runtime = {.size=sizeof(runtime),.abi=OSVGPU_COMPILER_ABI};
        req.flags = OSVGPU_COMPILE_BOUND_CBUFS | OSVGPU_COMPILE_BOUND_TEXTURES |
            OSVGPU_COMPILE_ZERO_BASED_VERTEX_ID | OSVGPU_COMPILE_BUFFER_LOADS;
        status = compile(&req, &runtime, error, sizeof(error));
        int equal = status == 0 && runtime.code && runtime.code_bytes == out.code_bytes &&
            !memcmp(runtime.code, out.code, out.code_bytes) &&
            !memcmp(runtime.sph, out.sph, sizeof(out.sph));
        release(&runtime);
        if (!equal) return 1;
    }
    release(&out);if(out.code || out.abi!=OSVGPU_COMPILER_ABI || out.cb_mask)return 1;release(&out);
    if (geometry) {
        --req.dwords;
        status = compile(&req, &out, error, sizeof(error));
        printf("TruncatedCompileStatus=%d Error=%s\n", status, error);
        if (status != OSVGPU_COMPILE_INVALID || out.code || out.code_bytes) return 1;
        ++req.dwords;
    }
    req.abi=1;if(compile(&req,&out,error,sizeof(error))!=OSVGPU_COMPILE_INVALID)return 1;
    free(blob);FreeLibrary(module);puts("PASS: compile/free/ownership/ABI");return 0;
}
