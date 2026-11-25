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
 auto capture=[&](){std::array<BYTE,64*64*4> pixels{};read_pixels(0,0,64,64,GL_RGBA,GL_UNSIGNED_BYTE,pixels.data());check(ctx->error==GL_NO_ERROR,"resource-backed pixel capture");return pixels;};
 auto reset=[&](){clear_color(0,0,0,1);clear(GL_COLOR_BUFFER_BIT);check(ctx->error==GL_NO_ERROR,"real target clear");};


 color4f(1,1,1,1);tex_env_i(GL_TEXTURE_ENV,GL_TEXTURE_ENV_MODE,GL_REPLACE);
 bind_texture(GL_TEXTURE_1D,41);
 for(int level=0;level<3;++level){const int width=4>>level;GLubyte data[16]={};for(int i=0;i<width;++i){data[4*i+level]=255;data[4*i+3]=255;}tex_image1d(GL_TEXTURE_1D,level,GL_RGBA,width,0,GL_RGBA,GL_UNSIGNED_BYTE,data);}
 tex_parameter_i(GL_TEXTURE_1D,GL_TEXTURE_MIN_FILTER,GL_NEAREST_MIPMAP_NEAREST);tex_parameter_i(GL_TEXTURE_1D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
 bind_texture(GL_TEXTURE_2D,42);
 for(int level=0;level<3;++level){const int size=4>>level;GLubyte data[64]={};for(int i=0;i<size*size;++i){data[4*i+(level?2:1)]=255;data[4*i+3]=255;}tex_image2d(GL_TEXTURE_2D,level,GL_RGBA,size,size,0,GL_RGBA,GL_UNSIGNED_BYTE,data);}
 tex_parameter_i(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST_MIPMAP_NEAREST);tex_parameter_i(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);check(ctx->error==GL_NO_ERROR,"complete target-isolated mip chains");
 auto frame=[&](float sSpan,float tSpan){reset();begin(GL_QUADS);tex_coord2f(.125f,.125f);vertex2f(-.75f,-.75f);tex_coord2f(.125f+sSpan,.125f+tSpan);vertex2f(.75f,-.75f);tex_coord2f(.125f+sSpan,.125f+tSpan);vertex2f(.75f,.75f);tex_coord2f(.125f,.125f);vertex2f(-.75f,.75f);end();check(ctx->error==GL_NO_ERROR,"production textured quad");return capture();};
 auto color=[&](const auto &pixels,unsigned channel,const char *label){for(int y=16;y<48;++y)for(int x=16;x<48;++x){const auto*p=&pixels[(y*64+x)*4];if(p[channel]!=255||p[(channel+1)%3]||p[(channel+2)%3]||p[3]!=255){std::fprintf(stderr,"TEXTURE x=%d y=%d actual=%u,%u,%u,%u expectedChannel=%u case=%s\n",x,y,p[0],p[1],p[2],p[3],channel,label);check(false,"production target-specific mip sample");}}};
 set_capability<true>(GL_TEXTURE_1D);set_capability<false>(GL_TEXTURE_2D);
 auto oneBase=frame(0,0);color(oneBase,0,"1D magnification red");auto oneVaryT=frame(0,128);color(oneVaryT,0,"1D ignores T derivative");check(oneVaryT==oneBase,"1D T coordinate and derivative cannot alter any pixel");color(frame(128,0),2,"1D S derivative selects blue mip");
 set_capability<true>(GL_TEXTURE_2D);color(frame(0,0),1,"2D takes precedence and base is green");color(frame(0,128),2,"2D T derivative selects blue mip");set_capability<false>(GL_TEXTURE_2D);color(frame(0,128),0,"return to cached1D with T ignored");
 std::puts("PASS production 1D texture mip isolation: ignored T coordinate/derivative, active S mip choice, 2D precedence and independent cached target selection; no native public ICD/GPU claim");return 0;
}
