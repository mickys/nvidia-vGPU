/* Typed CPU-only format capability query contract. */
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
 PFND3D10DDI_CHECKFORMATSUPPORT query[]={ten.pfnCheckFormatSupport,ten_one.pfnCheckFormatSupport,eleven.pfnCheckFormatSupport};
 const UINT formats[]={1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,41,42,43,44,45,46,47,48,49,50,51,52,53,54,55,56,57,58,59,60,61,62,63,64,65,66,67,68,69,70,71,72,73,74,75,76,77,78,79,80,81,82,83,84,85,86,87,88,89,90,91,92,93,94,95,96,97,98,99,100,101,102,103,104,105,106,107,108,109,110,111,112,113,114,115,130,131,132,189,190,191};osvgpu_umd_adapter adapter={0};device.adapter=&adapter;
 for(unsigned table=0;table<3;++table){check(query[table]!=NULL,"typed callback");
 for(unsigned f=0;f<121;++f)for(unsigned rg32=0;rg32<2;++rg32)for(unsigned gate=0;gate<2;++gate)for(unsigned lost=0;lost<2;++lost){
  adapter.adapter_info.features=rg32?OSVGPU_UMD_FEATURE_RG32_FLOAT:0;device.qualify_rgba8_4x=gate;device.last_error=lost?D3DDDIERR_DEVICEREMOVED:S_OK;const unsigned prior=calls;UINT out[]={0xa5a5a5a5,0x12345678};query[table](handle,(DXGI_FORMAT)formats[f],out);
  BOOL rgba=formats[f]==28||formats[f]==29;BOOL color=formats[f]==10||formats[f]==24||rgba||formats[f]==87||formats[f]==91||(formats[f]==16&&rg32)||
    formats[f]==DXGI_FORMAT_R8_UNORM||formats[f]==DXGI_FORMAT_A8_UNORM; /* card #170 */
  UINT expected=color?(D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE|D3D10_DDI_FORMAT_SUPPORT_RENDERTARGET|D3D10_DDI_FORMAT_SUPPORT_BLENDABLE):0;
  if(formats[f]==26||formats[f]==67||formats[f]==85||formats[f]==86||formats[f]==115)expected=D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE;
  if(formats[f]==DXGI_FORMAT_R16_FLOAT||formats[f]==DXGI_FORMAT_R32_FLOAT)expected=D3D10_DDI_FORMAT_SUPPORT_RENDERTARGET|D3D10_DDI_FORMAT_SUPPORT_BLENDABLE;
  if((rgba||formats[f]==87||formats[f]==91||formats[f]==DXGI_FORMAT_D24_UNORM_S8_UINT)&&gate)expected|=D3D10_DDI_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET;
  /* RGBA8 UINT, SNORM, SINT: said only so that the runtime creates a 4x qualification device (card #155). */
  if((formats[f]==DXGI_FORMAT_R8G8B8A8_UINT||formats[f]==DXGI_FORMAT_R8G8B8A8_SNORM||formats[f]==DXGI_FORMAT_R8G8B8A8_SINT)&&gate)expected|=D3D10_DDI_FORMAT_SUPPORT_RENDERTARGET|D3D10_DDI_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET; /* RGBA8 and BGRA8 (card #140) */
  check(out[0]==expected,"existing profile capability bits preserved");check(out[1]==0x12345678,"format output guard");check(calls==prior,"known formats do not report capability error after loss");
 }
 const UINT invalid[]={0,116,129,133,188,192,0x80000000u,0xffffffffu};
 for(unsigned i=0;i<sizeof(invalid)/sizeof(invalid[0]);++i){UINT out[]={97,0x12345678};unsigned prior=calls;query[table](handle,(DXGI_FORMAT)invalid[i],out);check(calls==prior+1&&received==E_FAIL,"nonexistent format reports E_FAIL");check(out[0]==0&&out[1]==0x12345678,"invalid format output guard");}
 unsigned prior=calls;query[table](handle,DXGI_FORMAT_R8G8B8A8_UNORM,NULL);check(calls==prior+1&&received==E_INVALIDARG,"null output reports E_INVALIDARG");
 }
 device.core_callbacks=NULL;osvgpu_check_format_support(handle,DXGI_FORMAT_UNKNOWN,NULL);check(device.last_error==E_INVALIDARG,"absent callback safe");D3D10DDI_HDEVICE invalid={0};UINT out=97;osvgpu_check_format_support(invalid,DXGI_FORMAT_R8G8B8A8_UNORM,&out);check(out==0,"invalid device safe");printf("PASS format query: %u checks;121 SDK formats, RG32/4x gates, loss independence,3 typed tables and error classes\n",checks);return 0;
}
