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

 // OpenGL 1.1 GL_CLAMP clamps coordinates before filtering; out-of-image
 // filter taps use the texture object's border color, and original gradients
 // still choose LOD. Verify production raster output rather than a CPU model.
 auto uniform_sample=[&](GLenum target,float s,float t,float q=1.f){check(target==GL_TEXTURE_2D?current->texture_enabled:current->texture_1d_enabled,"requested texture target is enabled");reset();begin(GL_QUADS);tex_coord4f(s,t,0,q);vertex2f(-.75f,-.75f);vertex2f(.75f,-.75f);vertex2f(.75f,.75f);vertex2f(-.75f,.75f);end();check(ctx->error==GL_NO_ERROR,"uniform texture sample");return capture();};
 auto ranged_sample=[&](float s0,float t0,float s1,float t1){reset();begin(GL_QUADS);tex_coord2f(s0,t0);vertex2f(-.75f,-.75f);tex_coord2f(s1,t0);vertex2f(.75f,-.75f);tex_coord2f(s1,t1);vertex2f(.75f,.75f);tex_coord2f(s0,t1);vertex2f(-.75f,.75f);end();check(ctx->error==GL_NO_ERROR,"gradient texture sample");return capture();};
 auto rgba=[&](const auto &pixels,int r,int g,int b,int a,const char *label){for(int y=16;y<48;++y)for(int x=16;x<48;++x){const auto*p=&pixels[(y*64+x)*4];if(std::abs(int(p[0])-r)>2||std::abs(int(p[1])-g)>2||std::abs(int(p[2])-b)>2||std::abs(int(p[3])-a)>2){std::fprintf(stderr,"CLAMP PIXEL x=%d y=%d got=%u,%u,%u,%u expected=%d,%d,%d,%d case=%s\n",x,y,p[0],p[1],p[2],p[3],r,g,b,a,label);check(false,"GL_CLAMP reference pixel");}}};
 // Make the base 1D image spatially distinct while retaining red/green/blue mips.
 const GLubyte one_pattern[]={255,0,0,255, 0,255,0,255, 0,0,255,255, 255,255,0,255};
 tex_image1d(GL_TEXTURE_1D,0,GL_RGBA,4,0,GL_RGBA,GL_UNSIGNED_BYTE,one_pattern);
 const GLfloat border1[]={.2f,.4f,.6f,.8f};tex_parameter_vector<GLfloat>(GL_TEXTURE_1D,GL_TEXTURE_BORDER_COLOR,border1);
 tex_parameter_i(GL_TEXTURE_1D,GL_TEXTURE_WRAP_S,GL_CLAMP);tex_parameter_i(GL_TEXTURE_1D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);tex_parameter_i(GL_TEXTURE_1D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
 set_capability<true>(GL_TEXTURE_1D);set_capability<false>(GL_TEXTURE_2D);
 const auto oneLeft=uniform_sample(GL_TEXTURE_1D,0,0);rgba(oneLeft,153,51,77,230,"1D exact S=0 half border/first texel");
 rgba(uniform_sample(GL_TEXTURE_1D,-3,0),153,51,77,230,"1D below range clamps coordinate before linear filtering");
 rgba(uniform_sample(GL_TEXTURE_1D,1,0),153,179,77,230,"1D exact S=1 half border/last texel");
 rgba(uniform_sample(GL_TEXTURE_1D,4,0),153,179,77,230,"1D above range clamps coordinate before linear filtering");
 tex_parameter_i(GL_TEXTURE_1D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);tex_parameter_i(GL_TEXTURE_1D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
 rgba(uniform_sample(GL_TEXTURE_1D,-.5f,0),255,0,0,255,"1D nearest below range selects edge texel");
 rgba(uniform_sample(GL_TEXTURE_1D,1.5f,0),255,255,0,255,"1D nearest above range selects edge texel");
 // Old D3D ADDRESS_CLAMP returned the edge texel here. The reference value
 // differs in all four channels, so this negative control detects that bug.
 const int old_edge[]={255,255,0,255};check(old_edge[0]!=153&&old_edge[1]!=179&&old_edge[2]!=77&&old_edge[3]!=230,"negative control: old edge-clamp result must differ from GL_CLAMP border blend");
 std::puts("NEGATIVE_CONTROL old D3D edge clamp at S=1: 255,255,0,255; GL_CLAMP reference: 153,179,77,230");
 tex_parameter_i(GL_TEXTURE_1D,GL_TEXTURE_WRAP_S,GL_REPEAT);rgba(uniform_sample(GL_TEXTURE_1D,1.125f,0),255,0,0,255,"REPEAT remains fractional-coordinate wrap");
 tex_parameter_i(GL_TEXTURE_1D,GL_TEXTURE_WRAP_S,GL_CLAMP);tex_parameter_i(GL_TEXTURE_1D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);tex_parameter_i(GL_TEXTURE_1D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
 // Texture matrices and homogeneous q are applied before clamp. A constant
 // projective coordinate s/q=1 must have the same edge blend as literal 1.
 matrix_mode(GL_TEXTURE);load_identity();translate(.5f,0.f,0.f);rgba(uniform_sample(GL_TEXTURE_1D,.5f,0),153,179,77,230,"texture matrix shifts coordinate to clamp boundary");load_identity();
 rgba(uniform_sample(GL_TEXTURE_1D,2,0,2),153,179,77,230,"projective s/q coordinate clamps after divide");
 // GL_CLAMP border state is object state and display-list captured state.
 const GLfloat list_border[]={.6f,.3f,.1f,.7f};new_list(0x9001,GL_COMPILE);tex_parameter_vector<GLfloat>(GL_TEXTURE_1D,GL_TEXTURE_BORDER_COLOR,list_border);end_list();
 GLfloat queried_border[4]={};get_tex_parameter_fv(GL_TEXTURE_1D,GL_TEXTURE_BORDER_COLOR,queried_border);check(queried_border[0]==.2f,"compiled border-color list defers mutation");call_list(0x9001);get_tex_parameter_fv(GL_TEXTURE_1D,GL_TEXTURE_BORDER_COLOR,queried_border);check(queried_border[0]==.6f&&queried_border[3]==.7f,"display-list border color executes on bound object");
 rgba(uniform_sample(GL_TEXTURE_1D,0,0),204,38,13,217,"display-list border color feeds sampler");
 bind_texture(GL_TEXTURE_1D,43);tex_image1d(GL_TEXTURE_1D,0,GL_RGBA,4,0,GL_RGBA,GL_UNSIGNED_BYTE,one_pattern);tex_parameter_i(GL_TEXTURE_1D,GL_TEXTURE_WRAP_S,GL_CLAMP);tex_parameter_i(GL_TEXTURE_1D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);tex_parameter_i(GL_TEXTURE_1D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
 GLfloat new_object_border[4]={1,1,1,1};get_tex_parameter_fv(GL_TEXTURE_1D,GL_TEXTURE_BORDER_COLOR,new_object_border);check(new_object_border[0]==0&&new_object_border[3]==0,"new 1D texture has independent default border state");rgba(uniform_sample(GL_TEXTURE_1D,0,0),128,0,0,128,"new object's default border is independent");
 bind_texture(GL_TEXTURE_1D,41);rgba(uniform_sample(GL_TEXTURE_1D,0,0),204,38,13,217,"original object's display-list border restored");
 // 2D border filtering has independent S/T weights; at the corner three
 // taps are border color and one is the green interior texel.
 bind_texture(GL_TEXTURE_2D,42);const GLfloat border2[]={.8f,.2f,.4f,.6f};tex_parameter_vector<GLfloat>(GL_TEXTURE_2D,GL_TEXTURE_BORDER_COLOR,border2);tex_parameter_i(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP);tex_parameter_i(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP);tex_parameter_i(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);tex_parameter_i(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
 set_capability<true>(GL_TEXTURE_1D);set_capability<true>(GL_TEXTURE_2D);
 rgba(uniform_sample(GL_TEXTURE_2D,0,.5f),102,153,51,204,"2D S boundary blends border and interior");
 rgba(uniform_sample(GL_TEXTURE_2D,-2,.5f),102,153,51,204,"2D below S range clamps before filtering");
 rgba(uniform_sample(GL_TEXTURE_2D,.5f,0),102,153,51,204,"2D T boundary blends border and interior");
 rgba(uniform_sample(GL_TEXTURE_2D,.5f,3),102,153,51,204,"2D above T range clamps before filtering");
 rgba(uniform_sample(GL_TEXTURE_2D,0,0),153,102,77,179,"2D corner uses product border weights");
 tex_parameter_i(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);tex_parameter_i(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
 rgba(uniform_sample(GL_TEXTURE_2D,1.5f,.5f),0,255,0,255,"2D nearest clamp uses edge texels without border blend");
 // The 1D path ignores T gradients; 2D preserves T gradients for LOD.
 tex_parameter_i(GL_TEXTURE_1D,GL_TEXTURE_MIN_FILTER,GL_NEAREST_MIPMAP_NEAREST);tex_parameter_i(GL_TEXTURE_1D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
 set_capability<false>(GL_TEXTURE_2D);rgba(ranged_sample(.5f,0,.5f,128),0,0,255,255,"1D T derivative ignored for mip/LOD");
 tex_parameter_i(GL_TEXTURE_1D,GL_TEXTURE_MIN_FILTER,GL_LINEAR_MIPMAP_NEAREST);rgba(ranged_sample(2,0,130,0),77,38,140,217,"1D original S derivatives retain minification LOD outside clamp range");
 set_capability<true>(GL_TEXTURE_2D);tex_parameter_i(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR_MIPMAP_NEAREST);tex_parameter_i(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
 rgba(ranged_sample(.5f,2,.5f,130),102,26,179,204,"2D original T derivatives retain minification LOD outside clamp range");
 set_capability<false>(GL_TEXTURE_2D);rgba(ranged_sample(2,0,130,0),77,38,140,217,"1D remains selected with 2D disabled after clamp variants");

 // GL 1.1 3.8.2: MAG_LINEAR plus either nearest-texel mip filter
 // uses lambda=.5, not zero. Base red, mip1 green, mip2 blue make
 // unintended mip mixing observable. Original S gradients survive CLAMP.
 for (GLenum target : {GL_TEXTURE_1D, GL_TEXTURE_2D}) {
  set_capability<true>(GL_TEXTURE_1D);set_capability<false>(GL_TEXTURE_2D);
  if(target==GL_TEXTURE_2D) set_capability<true>(GL_TEXTURE_2D);
  bind_texture(target,target==GL_TEXTURE_1D?51:52);
  for(int level=0;level<3;++level){int size=4>>level;GLubyte data[64]={};for(int i=0;i<(target==GL_TEXTURE_1D?size:size*size);++i){data[4*i+level]=255;data[4*i+3]=255;}
   if(target==GL_TEXTURE_1D) tex_image1d(target,level,GL_RGBA,size,0,GL_RGBA,GL_UNSIGNED_BYTE,data);
   else tex_image2d(target,level,GL_RGBA,size,size,0,GL_RGBA,GL_UNSIGNED_BYTE,data);
  }
  const GLfloat edge[]={0,0,1,1};tex_parameter_vector<GLfloat>(target,GL_TEXTURE_BORDER_COLOR,edge);
  tex_parameter_i(target,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
  tex_parameter_i(target,GL_TEXTURE_WRAP_T,GL_CLAMP);
  for(GLenum filter : {GL_NEAREST_MIPMAP_NEAREST,GL_NEAREST_MIPMAP_LINEAR}) {
   tex_parameter_i(target,GL_TEXTURE_MIN_FILTER,filter);
   tex_parameter_i(target,GL_TEXTURE_WRAP_S,GL_CLAMP);
   rgba(ranged_sample(2,.5f,2+48*.8f/4,.5f),128,0,128,255,"mixed filter rho=.8 magnifies base with border");
   rgba(ranged_sample(2,.5f,2+48*1.2f/4,.5f),128,0,128,255,"mixed filter rho=1.2 below sqrt2 uses LINEAR base, not nearest or mip blend");
   if(filter==GL_NEAREST_MIPMAP_NEAREST)
    rgba(ranged_sample(2,.5f,2+48*1.6f/4,.5f),0,255,0,255,"mixed filter rho=1.6 above sqrt2 selects nearest mip1");
   else rgba(ranged_sample(2,.5f,2+48*1.6f/4,.5f),82,173,0,255,"mixed filter rho=1.6 blends nearest base/mip1");
   tex_parameter_i(target,GL_TEXTURE_WRAP_S,GL_REPEAT);
   rgba(ranged_sample(2,.5f,2+48*1.2f/4,.5f),255,0,0,255,"mixed filter crossover applies to REPEAT too");
  }
 }
 std::puts("PASS mixed nearest-mip/linear-mag crossover 1D/2D rho=.8/1.2/1.6, CLAMP border and REPEAT");
 check(ctx->error==GL_NO_ERROR,"clamp fixture GL state");
 std::puts("PASS GL_CLAMP 1D/2D border sampling: exact edge/outside weights, nearest/linear, mip LOD from unclamped projective gradients, texture matrix/q, object/display-list border state, target selection and REPEAT; explicit border images remain unsupported");
 std::puts("PASS production 1D texture mip isolation: ignored T coordinate/derivative, active S mip choice, 2D precedence and independent cached target selection; no native public ICD/GPU claim");return 0;
}
