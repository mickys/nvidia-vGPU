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

 auto draw=[&](float request,float wx,float wy,float homogeneous_w=1.f){
  reset();point_size(request);begin(GL_POINTS);
  vertex4f((wx/32.f-1.f)*homogeneous_w,(wy/32.f-1.f)*homogeneous_w,0,homogeneous_w);end();
  check(ctx->error==GL_NO_ERROR,"point submission");return capture();
 };
 auto square=[&](const auto &pixels,int left,int bottom,int width){
  unsigned red=0;
  for(int y=0;y<64;++y)for(int x=0;x<64;++x){
   const auto *p=&pixels[(y*64+x)*4];const bool lit=x>=left&&x<left+width&&y>=bottom&&y<bottom+width;
   if(p[0]!=(lit?255:0)||p[1]||p[2]||p[3]!=255){std::fprintf(stderr,"POINT PIXEL x=%d y=%d expected=%d got=%u,%u,%u,%u left=%d bottom=%d width=%d\n",x,y,lit?255:0,p[0],p[1],p[2],p[3],left,bottom,width);check(false,"exact point square pixels");}
   red+=p[0]==255;
  }
  check(red==unsigned(width*width),"exact lit fragment count");
 };
 square(draw(3,32,32),31,31,3);square(draw(4,32,32),30,30,4);square(draw(8,32,32),28,28,8);
 square(draw(.25f,32,32),32,32,1);square(draw(2.375f,32,32),31,31,2);
 square(draw(3,32.75f,32.75f),31,31,3);square(draw(4,32.75f,32.75f),31,31,4);
 square(draw(4,32,32,2),30,30,4);square(draw(128,32,32),0,0,64);
 GLfloat raw=0;get_state<GLfloat>(GL_POINT_SIZE,&raw);check(raw==128,"requested size remains queryable after raster clamp");
 set_capability<true>(GL_CULL_FACE);cull_face(GL_FRONT_AND_BACK);polygon_mode(GL_FRONT_AND_BACK,GL_LINE);
 square(draw(3,32,32),31,31,3);set_capability<false>(GL_CULL_FACE);polygon_mode(GL_FRONT_AND_BACK,GL_FILL);
 auto black=[&](const auto &pixels){for(unsigned i=0;i<64*64;++i)check(pixels[i*4]==0&&pixels[i*4+1]==0&&pixels[i*4+2]==0,"clipped center no fragments");};
 black(draw(8,64.25f,32));black(draw(8,-.25f,32));
 const GLdouble plane[4]={1,0,0,0};clip_plane(GL_CLIP_PLANE0,plane);set_capability<true>(GL_CLIP_PLANE0);black(draw(8,31.75f,32));set_capability<false>(GL_CLIP_PLANE0);
 set_capability<true>(GL_LINE_STIPPLE);line_stipple(1,0);square(draw(3,32,32),31,31,3);set_capability<false>(GL_LINE_STIPPLE);
 GLubyte zeroStipple[128]={};polygon_stipple(zeroStipple);set_capability<true>(GL_POLYGON_STIPPLE);square(draw(4,32,32),30,30,4);set_capability<false>(GL_POLYGON_STIPPLE);
 std::puts("PASS point-size internal D3D11 pixels: exact 3/4/8 squares, fractional/odd/even centers, rounding/clamp with raw query, homogeneous w, cull/polygon isolation, original and user-plane clipping; no native public ICD/GPU claim");
 return 0;
}
