#include <cstdio>
#include <cstdlib>
#include <vector>
#include "../src/um/osvgpu_gl_icd.cpp"
static void check(bool ok,const char *why){if(!ok){std::fprintf(stderr,"FAIL %s GL=0x%x WIN32=0x%lx\n",why,current?unsigned(current->error):0,static_cast<unsigned long>(GetLastError()));std::exit(1);}}
int main(){
 HMODULE client=LoadLibraryW(L"opengl32.dll");check(client!=nullptr,"OpenGL client load");
 WNDCLASSW wc={};wc.style=CS_OWNDC;wc.lpfnWndProc=DefWindowProcW;wc.hInstance=GetModuleHandleW(nullptr);wc.lpszClassName=L"OSVGPUReadbackCoreFixture";check(RegisterClassW(&wc)!=0,"class");
 HWND window=CreateWindowW(wc.lpszClassName,L"Readback core fixture",WS_POPUP,0,0,64,64,nullptr,nullptr,wc.hInstance,nullptr);check(window!=nullptr,"window");HDC dc=GetDC(window);check(dc!=nullptr,"dc");
 PIXELFORMATDESCRIPTOR pfd=describe_pixel_format(1);check(SetPixelFormat(dc,1,&pfd)&&GetPixelFormat(dc)==1,"GDI format assignment");
 Backend backend(1,LUID{},ERROR_SUCCESS);HANDLE generation=reinterpret_cast<HANDLE>(uintptr_t(1));Drawable drawable(window,generation);
 check(SetPropW(window,window_generation_property,generation)&&SetPropW(window,drawable_property,&drawable),"drawable ownership properties");
 HRESULT hr=D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,nullptr,0,D3D11_SDK_VERSION,&drawable.device,nullptr,&drawable.immediate);
 std::printf("REQUESTED_DRIVER=WARP CREATE=0x%08lx\n",static_cast<unsigned long>(hr));check(SUCCEEDED(hr),"software-requested device");
 IDXGIDevice *dxgi=nullptr;IDXGIAdapter *adapter=nullptr;check(SUCCEEDED(drawable.device->QueryInterface(__uuidof(IDXGIDevice),reinterpret_cast<void**>(&dxgi))),"DXGI device");check(SUCCEEDED(dxgi->GetAdapter(&adapter)),"adapter");DXGI_ADAPTER_DESC ad={};check(SUCCEEDED(adapter->GetDesc(&ad)),"adapter description");char name[256]={};WideCharToMultiByte(CP_UTF8,0,ad.Description,-1,name,sizeof(name),nullptr,nullptr);std::printf("ADAPTER=%s VENDOR=0x%x DEVICE=0x%x LUID=%08lx:%08lx\n",name,ad.VendorId,ad.DeviceId,static_cast<unsigned long>(ad.AdapterLuid.HighPart),static_cast<unsigned long>(ad.AdapterLuid.LowPart));
 check(SUCCEEDED(adapter->GetParent(__uuidof(IDXGIFactory1),reinterpret_cast<void**>(&drawable.factory))),"factory");adapter->Release();dxgi->Release();
 DXGI_SWAP_CHAIN_DESC sd={};sd.BufferDesc.Width=sd.BufferDesc.Height=64;sd.BufferDesc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;sd.SampleDesc.Count=1;sd.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT;sd.BufferCount=1;sd.OutputWindow=window;sd.Windowed=TRUE;sd.SwapEffect=DXGI_SWAP_EFFECT_DISCARD;
 hr=drawable.factory->CreateSwapChain(drawable.device,&sd,&drawable.swap);std::printf("SWAP_CREATE=0x%08lx\n",static_cast<unsigned long>(hr));check(SUCCEEDED(hr),"real swap chain");
 check(SUCCEEDED(drawable.swap->GetBuffer(0,__uuidof(ID3D11Texture2D),reinterpret_cast<void**>(&drawable.target))),"back buffer");D3D11_TEXTURE2D_DESC td={};drawable.target->GetDesc(&td);check(td.Width==64&&td.Height==64&&td.Format==DXGI_FORMAT_R8G8B8A8_UNORM,"target dimensions and format");td.Usage=D3D11_USAGE_STAGING;td.BindFlags=0;td.CPUAccessFlags=D3D11_CPU_ACCESS_READ;td.MiscFlags=0;check(SUCCEEDED(drawable.device->CreateTexture2D(&td,nullptr,&drawable.readback)),"staging resource");
 drawable.width=drawable.height=64;drawable.tried_device=true;drawable.device_error=ERROR_SUCCESS;drawable.has_pixels=true;
 auto *ctx=new Context(dc,1);ctx->list_space=new ListSpace;ctx->backend=&backend;ctx->drawable=&drawable;current=ctx;
 check(SUCCEEDED(drawable.device->CreateRenderTargetView(drawable.target,nullptr,&drawable.view)),"real render target view");
 viewport(0,0,64,64);pixel_store_i(GL_PACK_ALIGNMENT,1);color4f(1,0,0,1);


 using CopyImage=void(APIENTRY*)(GLenum,GLint,GLenum,GLint,GLint,GLsizei,GLsizei,GLint);
 auto copy_image=reinterpret_cast<CopyImage>(dispatch().slots[324]);
 const BYTE rgba[]={64,128,192,160};std::array<BYTE,64*64*4> source{};for(size_t i=0;i<64*64;++i)memcpy(source.data()+4*i,rgba,4);
 unsigned level_queries=0;
  auto get_level_i=reinterpret_cast<void(APIENTRY*)(GLenum,GLint,GLenum,GLint*)>(dispatch().slots[285]);
  auto get_level_f=reinterpret_cast<void(APIENTRY*)(GLenum,GLint,GLenum,GLfloat*)>(dispatch().slots[284]);
 const struct {GLenum format,base;} legal_formats[]={
  {GL_ALPHA,GL_ALPHA},{GL_ALPHA4,GL_ALPHA},{GL_ALPHA8,GL_ALPHA},{GL_ALPHA12,GL_ALPHA},{GL_ALPHA16,GL_ALPHA},
  {GL_LUMINANCE,GL_LUMINANCE},{GL_LUMINANCE4,GL_LUMINANCE},{GL_LUMINANCE8,GL_LUMINANCE},{GL_LUMINANCE12,GL_LUMINANCE},{GL_LUMINANCE16,GL_LUMINANCE},
  {GL_LUMINANCE_ALPHA,GL_LUMINANCE_ALPHA},{GL_LUMINANCE4_ALPHA4,GL_LUMINANCE_ALPHA},{GL_LUMINANCE6_ALPHA2,GL_LUMINANCE_ALPHA},{GL_LUMINANCE8_ALPHA8,GL_LUMINANCE_ALPHA},{GL_LUMINANCE12_ALPHA4,GL_LUMINANCE_ALPHA},{GL_LUMINANCE12_ALPHA12,GL_LUMINANCE_ALPHA},{GL_LUMINANCE16_ALPHA16,GL_LUMINANCE_ALPHA},
  {GL_INTENSITY,GL_INTENSITY},{GL_INTENSITY4,GL_INTENSITY},{GL_INTENSITY8,GL_INTENSITY},{GL_INTENSITY12,GL_INTENSITY},{GL_INTENSITY16,GL_INTENSITY},
  {GL_RGB,GL_RGB},{GL_R3_G3_B2,GL_RGB},{GL_RGB4,GL_RGB},{GL_RGB5,GL_RGB},{GL_RGB8,GL_RGB},{GL_RGB10,GL_RGB},{GL_RGB12,GL_RGB},{GL_RGB16,GL_RGB},
  {GL_RGBA,GL_RGBA},{GL_RGBA2,GL_RGBA},{GL_RGBA4,GL_RGBA},{GL_RGB5_A1,GL_RGBA},{GL_RGBA8,GL_RGBA},{GL_RGB10_A2,GL_RGBA},{GL_RGBA12,GL_RGBA},{GL_RGBA16,GL_RGBA}};

 for(const auto &test:legal_formats){
  drawable.immediate->UpdateSubresource(drawable.target,0,nullptr,source.data(),64*4,0);
  bind_texture(GL_TEXTURE_2D,101);copy_image(GL_TEXTURE_2D,0,test.format,0,0,2,2,0);check(ctx->error==GL_NO_ERROR,"actual copied texture component setup");
  const GLenum params[]={GL_TEXTURE_RED_SIZE,GL_TEXTURE_GREEN_SIZE,GL_TEXTURE_BLUE_SIZE,GL_TEXTURE_ALPHA_SIZE,GL_TEXTURE_LUMINANCE_SIZE,GL_TEXTURE_INTENSITY_SIZE,GL_TEXTURE_WIDTH,GL_TEXTURE_HEIGHT,GL_TEXTURE_INTERNAL_FORMAT};
  int bits[6]={};switch(test.base){case GL_ALPHA:bits[3]=8;break;case GL_LUMINANCE:bits[4]=8;break;case GL_LUMINANCE_ALPHA:bits[3]=bits[4]=8;break;case GL_INTENSITY:bits[5]=8;break;case GL_RGB:bits[0]=bits[1]=bits[2]=8;break;case GL_RGBA:bits[0]=bits[1]=bits[2]=bits[3]=8;break;default:check(false,"format oracle definition");}
  for(unsigned index=0;index<9;++index){GLint want=index<6?bits[index]:index<8?2:GLint(test.format);GLint integer=-77;GLfloat floating=-77;get_level_i(GL_TEXTURE_2D,0,params[index],&integer);get_level_f(GL_TEXTURE_2D,0,params[index],&floating);check(ctx->error==GL_NO_ERROR,"both level component query entry points");if(integer!=want || floating!=GLfloat(want)){std::fprintf(stderr,"LEVEL internal=0x%x parameter=0x%x int=%d float=%g expected=%d\n",unsigned(test.format),unsigned(params[index]),integer,double(floating),want);check(false,"logical texture component size public iv/fv query");}level_queries+=2;}
 }
 // Supported proxy formats share the same component metadata; unallocated proxies have zero resolution.
 for(GLint format:{GLint(GL_RGB),GLint(GL_RGBA),3,4}){
  tex_image2d(GL_PROXY_TEXTURE_2D,0,format,2,2,0,GL_RGBA,GL_UNSIGNED_BYTE,nullptr);check(ctx->error==GL_NO_ERROR,"proxy component setup");
  for(GLenum parameter:{GL_TEXTURE_RED_SIZE,GL_TEXTURE_GREEN_SIZE,GL_TEXTURE_BLUE_SIZE,GL_TEXTURE_ALPHA_SIZE,GL_TEXTURE_LUMINANCE_SIZE,GL_TEXTURE_INTENSITY_SIZE}){GLint want=parameter==GL_TEXTURE_LUMINANCE_SIZE || parameter==GL_TEXTURE_INTENSITY_SIZE?0:parameter==GL_TEXTURE_ALPHA_SIZE?(format==GL_RGBA||format==4?8:0):8;GLint value=-1;get_level_i(GL_PROXY_TEXTURE_2D,0,parameter,&value);check(ctx->error==GL_NO_ERROR && value==want,"proxy logical component resolution");++level_queries;}
 }
 for(GLenum parameter:{GL_TEXTURE_RED_SIZE,GL_TEXTURE_GREEN_SIZE,GL_TEXTURE_BLUE_SIZE,GL_TEXTURE_ALPHA_SIZE,GL_TEXTURE_LUMINANCE_SIZE,GL_TEXTURE_INTENSITY_SIZE}){GLint value=-1;get_level_i(GL_PROXY_TEXTURE_2D,1,parameter,&value);check(ctx->error==GL_NO_ERROR && value==0,"undefined proxy component resolution zero");++level_queries;}

 current=nullptr;delete ctx;drawable.release_device_storage();RemovePropW(window,drawable_property);RemovePropW(window,window_generation_property);ReleaseDC(window,dc);DestroyWindow(window);FreeLibrary(client);
 std::printf("PASS %u logical component/dimension/internal-format queries through public iv/fv and proxy defaults; offline resource fixture only.\n",level_queries);return 0;
}
