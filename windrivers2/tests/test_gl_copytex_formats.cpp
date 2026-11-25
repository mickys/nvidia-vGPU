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


 unsigned total_queries=0;
 auto run_target=[&](GLenum target){
 const GLuint name_base=target==GL_TEXTURE_1D?10000u:20000u;
 using CopyImage=void(APIENTRY*)(GLenum,GLint,GLenum,GLint,GLint,GLsizei,GLsizei,GLint);
 auto copy_image2d=reinterpret_cast<CopyImage>(dispatch().slots[324]);
 using CopyImage1D=void(APIENTRY*)(GLenum,GLint,GLenum,GLint,GLint,GLsizei,GLint);
 auto copy_image1d=reinterpret_cast<CopyImage1D>(dispatch().slots[323]);
 auto copy_image=[&](GLenum input_target,GLint level,GLenum format,GLint sx,GLint sy,GLsizei width,GLsizei height,GLint border){if(input_target==GL_TEXTURE_1D)copy_image1d(input_target,level,format,sx,sy,width,border);else copy_image2d(input_target,level,format,sx,sy,width,height,border);};
 const double primary[]={.2,.4,.6,.3}, environment[]={.8,.6,.1,.7};
 const GLubyte source_pixel[]={64,128,192,160};std::array<BYTE,64*64*4> source{};
 for(size_t i=0;i<64*64;++i)memcpy(source.data()+4*i,source_pixel,4);
 auto restore_source=[&](){drawable.immediate->UpdateSubresource(drawable.target,0,nullptr,source.data(),64*4,0);};
 const GLfloat env[]={.8f,.6f,.1f,.7f};tex_env_vector<GLfloat>(GL_TEXTURE_ENV,GL_TEXTURE_ENV_COLOR,env);
 set_capability<false>(GL_TEXTURE_2D);set_capability<false>(GL_TEXTURE_1D);set_capability<true>(target);
 float sample_s=.5f,sample_t=.5f;
 auto draw=[&](){reset();color4f(float(primary[0]),float(primary[1]),float(primary[2]),float(primary[3]));begin(GL_QUADS);tex_coord2f(sample_s,sample_t);vertex2f(-.75f,-.75f);vertex2f(.75f,-.75f);vertex2f(.75f,.75f);vertex2f(-.75f,.75f);end();check(ctx->error==GL_NO_ERROR,"actual copied texture render");return capture();};
 auto expect=[&](const auto &pixels,const double *value,GLenum format,GLenum mode,const char *why){for(int y=16;y<48;++y)for(int x=16;x<48;++x)for(unsigned c=0;c<4;++c){int expected=int(std::lround(value[c]*255));int actual=pixels[(y*64+x)*4+c];if(std::abs(actual-expected)>2){std::fprintf(stderr,"FORMAT format=0x%x mode=0x%x pixel=%d,%d channel=%u actual=%d expected=%d case=%s\n",unsigned(format),unsigned(mode),x,y,c,actual,expected,why);check(false,"copied base-format texture environment pixel");}}};
 unsigned cases=0,query_cases=0;
 const struct {GLenum format,base;} legal_formats[]={
  {GL_ALPHA,GL_ALPHA},{GL_ALPHA4,GL_ALPHA},{GL_ALPHA8,GL_ALPHA},{GL_ALPHA12,GL_ALPHA},{GL_ALPHA16,GL_ALPHA},
  {GL_LUMINANCE,GL_LUMINANCE},{GL_LUMINANCE4,GL_LUMINANCE},{GL_LUMINANCE8,GL_LUMINANCE},{GL_LUMINANCE12,GL_LUMINANCE},{GL_LUMINANCE16,GL_LUMINANCE},
  {GL_LUMINANCE_ALPHA,GL_LUMINANCE_ALPHA},{GL_LUMINANCE4_ALPHA4,GL_LUMINANCE_ALPHA},{GL_LUMINANCE6_ALPHA2,GL_LUMINANCE_ALPHA},{GL_LUMINANCE8_ALPHA8,GL_LUMINANCE_ALPHA},{GL_LUMINANCE12_ALPHA4,GL_LUMINANCE_ALPHA},{GL_LUMINANCE12_ALPHA12,GL_LUMINANCE_ALPHA},{GL_LUMINANCE16_ALPHA16,GL_LUMINANCE_ALPHA},
  {GL_INTENSITY,GL_INTENSITY},{GL_INTENSITY4,GL_INTENSITY},{GL_INTENSITY8,GL_INTENSITY},{GL_INTENSITY12,GL_INTENSITY},{GL_INTENSITY16,GL_INTENSITY},
  {GL_RGB,GL_RGB},{GL_R3_G3_B2,GL_RGB},{GL_RGB4,GL_RGB},{GL_RGB5,GL_RGB},{GL_RGB8,GL_RGB},{GL_RGB10,GL_RGB},{GL_RGB12,GL_RGB},{GL_RGB16,GL_RGB},
  {GL_RGBA,GL_RGBA},{GL_RGBA2,GL_RGBA},{GL_RGBA4,GL_RGBA},{GL_RGB5_A1,GL_RGBA},{GL_RGBA8,GL_RGBA},{GL_RGB10_A2,GL_RGBA},{GL_RGBA12,GL_RGBA},{GL_RGBA16,GL_RGBA}};

 for(const auto &test:legal_formats){
  restore_source();bind_texture(target,name_base+100+cases);copy_image(target,0,test.format,0,0,2,2,0);check(ctx->error==GL_NO_ERROR,"copy base or sized format");
  // Table6.1 query expansion is not the texture sampling swizzle.
  const unsigned source_rgba[]={64,128,192,160};unsigned query_rgba[4];memcpy(query_rgba,source_rgba,sizeof(query_rgba));
  switch(test.base){case GL_ALPHA:query_rgba[0]=query_rgba[1]=query_rgba[2]=0;break;case GL_LUMINANCE:case GL_INTENSITY:query_rgba[1]=query_rgba[2]=0;query_rgba[3]=255;break;case GL_LUMINANCE_ALPHA:query_rgba[1]=query_rgba[2]=0;break;case GL_RGB:query_rgba[3]=255;break;default:break;}
  const GLenum outputs[]={GL_RED,GL_GREEN,GL_BLUE,GL_ALPHA,GL_RGB,GL_RGBA,GL_LUMINANCE,GL_LUMINANCE_ALPHA};
  const GLenum types[]={GL_UNSIGNED_BYTE,GL_BYTE,GL_UNSIGNED_SHORT,GL_SHORT,GL_UNSIGNED_INT,GL_INT,GL_FLOAT};const unsigned sizes[]={1,1,2,2,4,4,4};
  auto query=reinterpret_cast<void(APIENTRY*)(GLenum,GLint,GLenum,GLenum,GLvoid*)>(dispatch().slots[281]);
  pixel_transfer_f(GL_RED_SCALE,0);pixel_transfer_f(GL_GREEN_BIAS,1);pixel_transfer_i(GL_MAP_COLOR,GL_TRUE);
  for(GLenum output:outputs)for(unsigned type=0;type<7;++type)for(bool swap:{false,true}){
   unsigned channels[4]={0,0,0,0},components=1;
   switch(output){case GL_GREEN:channels[0]=1;break;case GL_BLUE:channels[0]=2;break;case GL_ALPHA:channels[0]=3;break;case GL_RGB:components=3;channels[1]=1;channels[2]=2;break;case GL_RGBA:components=4;channels[1]=1;channels[2]=2;channels[3]=3;break;case GL_LUMINANCE:channels[0]=4;break;case GL_LUMINANCE_ALPHA:components=2;channels[0]=4;channels[1]=3;break;default:break;}
   const unsigned bytes=sizes[type],pixelbytes=components*bytes,stride=target==GL_TEXTURE_1D?2*pixelbytes:(5*pixelbytes+7)&~7u;
   BYTE actual[512],expected[512];memset(actual,0xa5,sizeof(actual));memset(expected,0xa5,sizeof(expected));
   pixel_store_i(GL_PACK_ALIGNMENT,8);pixel_store_i(GL_PACK_ROW_LENGTH,5);pixel_store_i(GL_PACK_SKIP_ROWS,1);pixel_store_i(GL_PACK_SKIP_PIXELS,1);pixel_store_i(GL_PACK_SWAP_BYTES,swap);
   query(target,0,output,types[type],actual+1);check(ctx->error==GL_NO_ERROR,"logical copied texture query formats/types/pack");
   for(unsigned row=0;row<(target==GL_TEXTURE_1D?1u:2u);++row)for(unsigned col=0;col<2;++col)for(unsigned c=0;c<components;++c){unsigned channel=channels[c];unsigned v=channel==4?std::min(255u,query_rgba[0]+query_rgba[1]+query_rgba[2]):query_rgba[channel];BYTE encoded[4]={};
    if(type==6){GLfloat value=GLfloat(double(v)/255);memcpy(encoded,&value,4);}else {double maximum=bytes==1?255.:bytes==2?65535.:4294967295.;bool signed_type=type==1||type==3||type==5;double scaled=maximum*double(v)/255.;GLuint value=signed_type?GLuint(GLint(std::round((scaled-1)*.5))):GLuint(std::round(scaled));memcpy(encoded,&value,bytes);}
    if(swap&&bytes>1) { std::reverse(encoded,encoded+bytes); }
    memcpy(expected+1+(target==GL_TEXTURE_1D?0:stride)+pixelbytes+row*stride+col*pixelbytes+c*bytes,encoded,bytes);
   }
   if(memcmp(actual,expected,sizeof(actual))){std::fprintf(stderr,"QUERY internal=0x%x output=0x%x type=0x%x swap=%d\n",unsigned(test.format),unsigned(output),unsigned(types[type]),int(swap));check(false,"table6.1 logical components, scalar/pack guards and transfer bypass");}
   ++query_cases;
  }
  ctx->pixel_transfer=PixelTransferState{};ctx->pack=PixelStoreState{1};
  tex_parameter_i(target,GL_TEXTURE_MIN_FILTER,GL_NEAREST);tex_parameter_i(target,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
  const double red=64./255,green=128./255,blue=192./255,alpha=160./255;
  double texel[]={red,green,blue,alpha};
  switch(test.base){case GL_ALPHA:texel[0]=texel[1]=texel[2]=1;break;case GL_RGB:texel[3]=1;break;case GL_LUMINANCE:texel[1]=texel[2]=red;texel[3]=1;break;case GL_LUMINANCE_ALPHA:texel[1]=texel[2]=red;break;case GL_INTENSITY:for(double &v:texel)v=red;break;default:break;}
  double interior[4];memcpy(interior,texel,sizeof(interior));
  const GLfloat border_color[]={.9f,.2f,.7f,.4f};tex_parameter_vector<GLfloat>(target,GL_TEXTURE_BORDER_COLOR,border_color);
  tex_parameter_i(target,GL_TEXTURE_WRAP_S,GL_CLAMP);tex_parameter_i(target,GL_TEXTURE_WRAP_T,GL_CLAMP);
  for(bool edge:{false,true}){
   sample_s=edge?0.f:.5f;sample_t=.5f;
   tex_parameter_i(target,GL_TEXTURE_MIN_FILTER,edge?GL_LINEAR:GL_NEAREST);tex_parameter_i(target,GL_TEXTURE_MAG_FILTER,edge?GL_LINEAR:GL_NEAREST);
   memcpy(texel,interior,sizeof(interior));
   if(edge){double border[]={.9,.2,.7,.4};switch(test.base){case GL_ALPHA:border[0]=border[1]=border[2]=1;break;case GL_RGB:border[3]=1;break;case GL_LUMINANCE:border[1]=border[2]=border[0];border[3]=1;break;case GL_LUMINANCE_ALPHA:border[1]=border[2]=border[0];break;case GL_INTENSITY:border[1]=border[2]=border[3]=border[0];break;default:break;}for(unsigned c=0;c<4;++c)texel[c]=.5*(interior[c]+border[c]);}
  for(GLenum mode:{GL_REPLACE,GL_MODULATE,GL_BLEND,GL_DECAL}){
   if(mode==GL_DECAL && test.base!=GL_RGB && test.base!=GL_RGBA)continue; // Undefined by GL1.1 table3.11.
   double value[4];for(unsigned c=0;c<4;++c)value[c]=primary[c];
   if(mode==GL_REPLACE){if(test.base==GL_ALPHA)value[3]=texel[3];else {for(unsigned c=0;c<3;++c)value[c]=texel[c];if(test.base!=GL_RGB && test.base!=GL_LUMINANCE)value[3]=texel[3];}}
   if(mode==GL_MODULATE)for(unsigned c=0;c<4;++c)value[c]=primary[c]*texel[c];
   if(mode==GL_BLEND){if(test.base!=GL_ALPHA)for(unsigned c=0;c<3;++c)value[c]=primary[c]*(1-texel[c])+environment[c]*texel[c];value[3]=test.base==GL_INTENSITY?primary[3]*(1-texel[0])+environment[3]*texel[0]:primary[3]*texel[3];}
   if(mode==GL_DECAL)for(unsigned c=0;c<3;++c)value[c]=primary[c]*(1-texel[3])+texel[c]*texel[3];
   tex_env_i(GL_TEXTURE_ENV,GL_TEXTURE_ENV_MODE,mode);expect(draw(),value,test.format,mode,"GL1.1tables3.10/3.11 independent primary/texture/env formula");++cases;
  }
  }
 }
 sample_s=sample_t=.5f;
 // Same RGBA storage does not make different logical/sized formats a complete mip chain.
 for(GLenum other:{GL_RGBA,GL_ALPHA16}){
  bind_texture(target,name_base+700+other);restore_source();copy_image(target,0,GL_ALPHA8,0,0,2,2,0);restore_source();copy_image(target,1,other,0,0,1,1,0);
  tex_parameter_i(target,GL_TEXTURE_MIN_FILTER,GL_NEAREST_MIPMAP_NEAREST);tex_parameter_i(target,GL_TEXTURE_MAG_FILTER,GL_NEAREST);tex_env_i(GL_TEXTURE_ENV,GL_TEXTURE_ENV_MODE,GL_REPLACE);
  expect(draw(),primary,other,GL_REPLACE,"incomplete mixed internal-format mip chain disables texturing");++cases;
 }
 bind_texture(target,name_base+900);restore_source();copy_image(target,0,GL_ALPHA8,0,0,2,2,0);restore_source();copy_image(target,1,GL_ALPHA8,0,0,1,1,0);
 tex_parameter_i(target,GL_TEXTURE_MIN_FILTER,GL_NEAREST_MIPMAP_NEAREST);tex_parameter_i(target,GL_TEXTURE_MAG_FILTER,GL_NEAREST);tex_env_i(GL_TEXTURE_ENV,GL_TEXTURE_ENV_MODE,GL_REPLACE);double alpha_expected[]={primary[0],primary[1],primary[2],160./255};expect(draw(),alpha_expected,GL_ALPHA8,GL_REPLACE,"matching ALPHA8 mip chain remains complete");++cases;
 std::printf("PASS target=0x%x %u copied format render cases\n",unsigned(target),cases);
 std::printf("PASS target=0x%x %u logical query cases\n",unsigned(target),query_cases);total_queries+=query_cases;
 return cases;
 };
 const unsigned cases=run_target(GL_TEXTURE_1D)+run_target(GL_TEXTURE_2D);
 std::printf("PASS total %u logical queries across both texture targets\n",total_queries);
 current=nullptr;delete ctx;drawable.release_device_storage();RemovePropW(window,drawable_property);RemovePropW(window,window_generation_property);ReleaseDC(window,dc);DestroyWindow(window);FreeLibrary(client);
 std::printf("PASS %u copied base/sized-format rendered cases: REPLACE/MODULATE/BLEND, defined DECAL, distinct primary alpha/color, nonzero CLAMP border components and mip internal-format completeness. Offline resource fixture only.\n",cases);return 0;
}
