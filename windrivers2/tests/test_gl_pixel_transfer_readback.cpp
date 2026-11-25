#include <cstdio>
#include <cstdlib>
#include "../src/um/osvgpu_gl_icd.cpp"
static void check(bool ok,const char *why){if(!ok){std::fprintf(stderr,"FAIL %s GL=0x%x WIN32=0x%lx\n",why,current?unsigned(current->error):0,static_cast<unsigned long>(GetLastError()));std::exit(1);}}
static BYTE channel(unsigned x,unsigned y,unsigned c){switch(c){case 0:return BYTE(4*x+1);case 1:return BYTE(4*y+2);case 2:return BYTE((3*x+5*y)&255);default:return BYTE(64+(x+y)%128);}}
static BYTE transformed(BYTE value,unsigned c){switch(c){case 0:return BYTE(std::min(255u,2u*value+32u));case 1:return BYTE((2u*value+257u)/4u);case 2:return BYTE(255u-value);default:return BYTE((unsigned(value)+1u)/2u);}}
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
 BYTE source[64*64*4];for(unsigned y=0;y<64;++y)for(unsigned x=0;x<64;++x)for(unsigned c=0;c<4;++c)source[(y*64+x)*4+c]=channel(x,y,c);drawable.immediate->UpdateSubresource(drawable.target,0,nullptr,source,64*4,0);
 drawable.width=drawable.height=64;drawable.tried_device=true;drawable.device_error=ERROR_SUCCESS;drawable.has_pixels=true;
 auto *ctx=new Context(dc,1);ctx->list_space=new ListSpace;ctx->backend=&backend;ctx->drawable=&drawable;current=ctx;
 pixel_transfer_f(GL_RED_SCALE,2);pixel_transfer_f(GL_RED_BIAS,0.125f);pixel_transfer_f(GL_GREEN_SCALE,0.5f);pixel_transfer_f(GL_GREEN_BIAS,0.25f);pixel_transfer_f(GL_BLUE_SCALE,-1);pixel_transfer_f(GL_BLUE_BIAS,1);pixel_transfer_f(GL_ALPHA_SCALE,0.5f);pixel_transfer_f(GL_ALPHA_BIAS,0);
 pixel_store_i(GL_PACK_ALIGNMENT,8);pixel_store_i(GL_PACK_ROW_LENGTH,5);pixel_store_i(GL_PACK_SKIP_ROWS,1);pixel_store_i(GL_PACK_SKIP_PIXELS,1);
 for(GLenum format:{GL_RGB,GL_RGBA})for(unsigned x:{7u,40u}){
  BYTE actual[256],expected[256];memset(actual,0xa5,sizeof(actual));memset(expected,0xa5,sizeof(expected));const unsigned components=format==GL_RGBA?4:3;const unsigned stride=(5*components+7)&~7u;
  read_pixels(x,4,2,2,format,GL_UNSIGNED_BYTE,actual);check(ctx->error==GL_NO_ERROR,"real resource-backed ReadPixels");
  for(unsigned row=0;row<2;++row)for(unsigned col=0;col<2;++col)for(unsigned c=0;c<components;++c)expected[stride+components+row*stride+col*components+c]=transformed(channel(x+col,63-4-row,c),c);
  check(!memcmp(actual,expected,sizeof(actual)),"independent byte oracle, GL row orientation and pack guards");
 }
 BYTE untouched[256];memset(untouched,0xa5,sizeof(untouched));read_pixels(63,0,2,1,GL_RGBA,GL_UNSIGNED_BYTE,untouched);check(ctx->error==GL_INVALID_VALUE,"out-of-range rectangle");for(BYTE v:untouched)check(v==0xa5,"invalid rectangle leaves output unchanged");ctx->error=GL_NO_ERROR;
 ctx->pixel_transfer=PixelTransferState{};pixel_store_i(GL_PACK_ALIGNMENT,1);pixel_store_i(GL_PACK_ROW_LENGTH,0);pixel_store_i(GL_PACK_SKIP_ROWS,0);pixel_store_i(GL_PACK_SKIP_PIXELS,0);BYTE identity[4]={};read_pixels(3,2,1,1,GL_RGBA,GL_UNSIGNED_BYTE,identity);check(ctx->error==GL_NO_ERROR,"identity readback");for(unsigned c=0;c<4;++c)check(identity[c]==channel(3,61,c),"identity transfer byte oracle");
 current=nullptr;delete ctx;drawable.release_device_storage();RemovePropW(window,drawable_property);RemovePropW(window,window_generation_property);ReleaseDC(window,dc);DestroyWindow(window);FreeLibrary(client);
 std::puts("PASS ReadPixels core with real D3D11 swap/staging resources with WARP requested (backend identity reported separately), RGB/RGBA transfer, row orientation and pack guards; not public WGL or native GPU qualification");return 0;
}
