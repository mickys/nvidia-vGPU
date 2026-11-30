/* Typed CPU-only multisample capability contract; format identities from the SDK. */
#include "../src/um/osvgpu_umd_stub.c"
#include <stdio.h>
#include <stdlib.h>
static unsigned checks,calls;
static HRESULT received;
static void check(BOOL v,const char *why){++checks;if(!v){fprintf(stderr,"FAIL %s status=0x%08lx\n",why,(unsigned long)received);exit(3);}}
static void APIENTRY capability_error(D3D10DDI_HRTCORELAYER core,HRESULT hr){check(core.handle==(void*)0x1234,"runtime core identity");received=hr;++calls;}
int main(void){
 D3D10DDI_CORELAYER_DEVICECALLBACKS core={0};core.pfnSetErrorCb=capability_error;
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
 PFND3D10DDI_CHECKMULTISAMPLEQUALITYLEVELS query[]={ten.pfnCheckMultisampleQualityLevels,ten_one.pfnCheckMultisampleQualityLevels,eleven.pfnCheckMultisampleQualityLevels};
 const UINT formats[]={1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,41,42,43,44,45,46,47,48,49,50,51,52,53,54,55,56,57,58,59,60,61,62,63,64,65,66,67,68,69,70,71,72,73,74,75,76,77,78,79,80,81,82,83,84,85,86,87,88,89,90,91,92,93,94,95,96,97,98,99,100,101,102,103,104,105,106,107,108,109,110,111,112,113,114,115,130,131,132,189,190,191},counts[]={0,1,2,3,4,8,16,32,33,0xffffffffu};
 for(unsigned table=0;table<3;++table){check(query[table]!=NULL,"typed callback");
 for(unsigned f=0;f<121;++f)for(unsigned c=0;c<10;++c)for(unsigned gate=0;gate<2;++gate)for(unsigned removed=0;removed<2;++removed){
  device.qualify_rgba8_4x=gate;device.last_error=removed?D3DDDIERR_DEVICEREMOVED:S_OK;unsigned prior=calls;UINT out[]={97,0xa5a5a5a5};query[table](handle,(DXGI_FORMAT)formats[f],counts[c],out);
  BOOL rgba=formats[f]==DXGI_FORMAT_R8G8B8A8_UNORM||formats[f]==DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
  BOOL bgra=formats[f]==DXGI_FORMAT_B8G8R8A8_UNORM||formats[f]==DXGI_FORMAT_B8G8R8A8_UNORM_SRGB; /* card #140 */
  BOOL parents=formats[f]==DXGI_FORMAT_R8G8B8A8_TYPELESS||formats[f]==DXGI_FORMAT_B8G8R8A8_TYPELESS||
    formats[f]==DXGI_FORMAT_R24G8_TYPELESS||formats[f]==DXGI_FORMAT_R8G8B8A8_UINT||
    formats[f]==DXGI_FORMAT_R8G8B8A8_SNORM||formats[f]==DXGI_FORMAT_R8G8B8A8_SINT; /* card #155 */
  UINT expected=counts[c]==1?1:counts[c]==4&&gate&&(rgba||bgra||parents||formats[f]==DXGI_FORMAT_D24_UNORM_S8_UINT)?1:0;
  check(out[0]==expected,"SDK-known format quality result");check(out[1]==0xa5a5a5a5,"one output guard");check(calls==prior,"capability success independent of removal");
 }
 const UINT invalid[]={0,116,129,133,188,192,0x80000000u,0xffffffffu};
 for(unsigned i=0;i<sizeof(invalid)/sizeof(invalid[0]);++i){UINT out[]={97,0xa5a5a5a5};unsigned prior=calls;query[table](handle,(DXGI_FORMAT)invalid[i],1,out);check(calls==prior+1&&received==E_INVALIDARG&&device.last_error==E_INVALIDARG,"invalid format callback");check(out[0]==0&&out[1]==0xa5a5a5a5,"invalid format output guard");}
 unsigned prior=calls;query[table](handle,DXGI_FORMAT_R8G8B8A8_UNORM,1,NULL);check(calls==prior+1&&received==E_INVALIDARG,"null output callback");
 }
 device.core_callbacks=NULL;osvgpu_check_multisample(handle,DXGI_FORMAT_UNKNOWN,1,NULL);check(device.last_error==E_INVALIDARG,"missing callback safe");UINT out=97;D3D10DDI_HDEVICE invalid={0};osvgpu_check_multisample(invalid,DXGI_FORMAT_R8G8B8A8_UNORM,1,&out);check(out==0,"invalid handle safe");printf("PASS multisample capability: %u checks,121 SDK formats,10 counts,2 gates,2 loss states,3 typed tables\n",checks);return 0;
}
