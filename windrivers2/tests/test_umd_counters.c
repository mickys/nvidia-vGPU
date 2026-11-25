/* Typed CPU-only DDI counter capability contract. No GPU or fabricated counters. */
#include "../src/um/osvgpu_umd_stub.c"
#include <stdio.h>
#include <stdlib.h>
static unsigned checks,calls;
static HRESULT received;
static void check(BOOL v,const char *why){++checks;if(!v){fprintf(stderr,"FAIL %s status=0x%08lx\n",why,(unsigned long)received);exit(3);}}
static void APIENTRY counter_error(D3D10DDI_HRTCORELAYER core,HRESULT hr){check(core.handle==(void*)0x1234,"runtime core identity");received=hr;++calls;}
int main(void){
 D3D10DDI_CORELAYER_DEVICECALLBACKS core={0};core.pfnSetErrorCb=counter_error;
 osvgpu_umd_device device={0};device.magic=OSVGPU_UMD_DEVICE_HANDLE_MAGIC;device.core_callbacks=&core;device.runtime_core.handle=(void*)0x1234;
 D3D10DDI_HDEVICE handle={&device};D3D10DDI_DEVICEFUNCS ten={0};D3D10_1DDI_DEVICEFUNCS ten_one={0};D3D11DDI_DEVICEFUNCS eleven={0};
#define OSVGPU_DDI_COMMON(slot,callback) ten.slot=callback;ten_one.slot=callback;
#define OSVGPU_DDI_QUALIFIED(slot,callback)
#define OSVGPU_DDI_10_1(slot,callback) ten_one.slot=callback;
#include "../src/um/osvgpu_umd_device_slots.inc"
#undef OSVGPU_DDI_COMMON
#undef OSVGPU_DDI_QUALIFIED
#undef OSVGPU_DDI_10_1
 osvgpu_init_11_table(&eleven,&device);
 PFND3D10DDI_CHECKCOUNTER query[]={ten.pfnCheckCounter,ten_one.pfnCheckCounter,eleven.pfnCheckCounter};
 PFND3D10DDI_CHECKCOUNTERINFO info[]={ten.pfnCheckCounterInfo,ten_one.pfnCheckCounterInfo,eleven.pfnCheckCounterInfo};
 for(unsigned table=0;table<3;++table){
  check(query[table]&&info[table],"typed callback entries");
  struct {D3D10DDI_COUNTER_INFO info;UINT guard;} caps;memset(&caps,0xa5,sizeof(caps));info[table](handle,&caps.info);
  check(caps.info.LastDeviceDependentCounter==0&&caps.info.NumSimultaneousCounters==0&&caps.info.NumDetectableParallelUnits==0,"no advertised counters");check(caps.guard==0xa5a5a5a5u,"capability output guard");
  for(UINT id=D3D10DDI_COUNTER_GPU_IDLE;id<=D3D10DDI_COUNTER_TEXTURE_CACHE_HIT_RATE;++id)for(unsigned removed=0;removed<2;++removed){
   struct {D3D10DDI_COUNTER_TYPE type;UINT active,name_length,units_length,description_length;char text[24];} out,before;memset(&out,0xa5,sizeof(out));before=out;
   device.last_error=removed?D3DDDIERR_DEVICEREMOVED:S_OK;received=S_OK;const unsigned prior=calls;
   query[table](handle,(D3D10DDI_QUERY)id,&out.type,&out.active,out.text,&out.name_length,out.text+8,&out.units_length,out.text+16,&out.description_length);
   check(calls==prior+1&&received==DXGI_DDI_ERR_UNSUPPORTED&&device.last_error==received,"unsupported runtime counter callback even after loss");check(!memcmp(&out,&before,sizeof(out)),"failed capability query leaves outputs untouched");
  }
  const UINT invalid[]={0,0xfff,0x1012,0x3fffffffu,D3D10DDI_COUNTER_DEVICE_DEPENDENT_0,D3D10DDI_COUNTER_DEVICE_DEPENDENT_0+1u,0xffffffffu};
  for(unsigned i=0;i<sizeof(invalid)/sizeof(invalid[0]);++i){received=S_OK;unsigned prior=calls;query[table](handle,(D3D10DDI_QUERY)invalid[i],NULL,NULL,NULL,NULL,NULL,NULL,NULL,NULL);check(calls==prior+1&&received==E_INVALIDARG,"invalid counter ID distinct from optional unsupported");}
 }
 device.core_callbacks=NULL;device.last_error=S_OK;osvgpu_check_counter(handle,D3D10DDI_COUNTER_GPU_IDLE,NULL,NULL,NULL,NULL,NULL,NULL,NULL,NULL);check(device.last_error==DXGI_DDI_ERR_UNSUPPORTED,"missing runtime callback remains safe");
 printf("PASS D3D counters: %u checks, D3D10/10.1/11 typed tables, all18 optional counters, invalid IDs, device-loss capability checks and guarded outputs\n",checks);return 0;
}
