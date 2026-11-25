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
 auto vertex=[](int x,int y){vertex2f(GLfloat((x+.5)/32.-1),GLfloat((y+.5)/32.-1));};
 auto vertexf=[](float x,float y){vertex2f(GLfloat(x/32.-1),GLfloat(y/32.-1));};
 auto segment=[&](int a,int b,int y){begin(GL_LINES);vertex(a,y);vertex(b,y);end();check(ctx->error==GL_NO_ERROR,"real line submission");};
 auto submit=[&](int x0,int y0,int x1,int y1){reset();begin(GL_LINES);vertex(x0,y0);vertex(x1,y1);end();check(ctx->error==GL_NO_ERROR,"line submission");return capture();};
 auto submitStrip=[&](int x0,int y0,int x1,int y1){reset();begin(GL_LINE_STRIP);vertex(x0,y0);vertex(x1,y1);end();check(ctx->error==GL_NO_ERROR,"line-strip submission");return capture();};
 auto submitFractional=[&](float x0,float y0,float x1,float y1){reset();begin(GL_LINES);vertexf(x0,y0);vertexf(x1,y1);end();check(ctx->error==GL_NO_ERROR,"fractional line submission");return capture();};
 auto compare=[&](const std::array<BYTE,64*64*4> &baseline,const std::array<BYTE,64*64*4> &actual,float x0,float y0,float x1,float y1,unsigned pattern,unsigned repeat,const char *label){
  struct Fragment{int x,y,major;};std::vector<Fragment> covered;
  const bool xmajor=std::abs(x1-x0)>=std::abs(y1-y0);const int sign=xmajor?(x1>=x0?1:-1):(y1>=y0?1:-1);
  for(int y=0;y<64;++y)for(int x=0;x<64;++x){const auto *p=&baseline[(y*64+x)*4];if(p[0])covered.push_back({x,y,xmajor?sign*x:sign*y});}
  std::sort(covered.begin(),covered.end(),[](const Fragment &a,const Fragment &b){return a.major<b.major;});
  std::array<bool,64*64> expectedPixels{};
  for(size_t rank=0;rank<covered.size();++rank){const auto &f=covered[rank];const bool lit=(pattern>>(unsigned(rank/repeat)%16))&1;expectedPixels[f.y*64+f.x]=lit;const auto *p=&actual[(f.y*64+f.x)*4];if(p[0]!=(lit?255:0)||p[1]||p[2]||p[3]!=255){std::fprintf(stderr,"PIXEL x=%d y=%d rank=%zu expected=%d RGBA=%u,%u,%u,%u pattern=%x repeat=%u case=%s\n",f.x,f.y,rank,lit?255:0,p[0],p[1],p[2],p[3],pattern,repeat,label);check(false,"paired stipple fragment rank comparison");}}
  for(int y=0;y<64;++y)for(int x=0;x<64;++x){const auto *p=&actual[(y*64+x)*4];const bool expected=expectedPixels[y*64+x];if(p[0]!=(expected?255:0)||p[1]||p[2]||p[3]!=255){std::fprintf(stderr,"COVERAGE x=%d y=%d baseline=%d expected=%d RGBA=%u,%u,%u,%u case=%s\n",x,y,baseline[(y*64+x)*4]!=0,expected,p[0],p[1],p[2],p[3],label);check(false,"stipple preserves disabled baseline coverage");}}
 };
 set_capability<false>(GL_LINE_STIPPLE);line_stipple(1,0);auto exercise=[&](int x0,int y0,int x1,int y1,const char *label){auto baseline=submit(x0,y0,x1,y1);set_capability<true>(GL_LINE_STIPPLE);for(auto test:{std::pair<unsigned,unsigned>{0x00ff,1},{0xaaaa,2}}){line_stipple(test.second,GLushort(test.first));auto actual=submit(x0,y0,x1,y1);compare(baseline,actual,x0,y0,x1,y1,test.first,test.second,label);}set_capability<false>(GL_LINE_STIPPLE);};
 exercise(8,32,56,32,"horizontal");exercise(32,8,32,56,"vertical forward");exercise(32,56,32,8,"vertical reversed");
 exercise(8,8,56,56,"diagonal forward");exercise(56,56,8,8,"diagonal reversed");
 exercise(8,56,56,8,"diagonal opposite slope");exercise(56,8,8,56,"diagonal opposite reversed");
 set_capability<false>(GL_LINE_STIPPLE);auto fractionalBase=submitFractional(8.25f,9.25f,47.25f,40.25f);set_capability<true>(GL_LINE_STIPPLE);line_stipple(1,0x00ff);compare(fractionalBase,submitFractional(8.25f,9.25f,47.25f,40.25f),8.25f,9.25f,47.25f,40.25f,0x00ff,1,"fractional diagonal start");

 for(auto ends:{std::array<float,4>{8,32,56,32},std::array<float,4>{56,32,8,32},std::array<float,4>{32,8,32,56},std::array<float,4>{32,56,32,8}}){
  set_capability<false>(GL_LINE_STIPPLE);auto base=submitFractional(ends[0],ends[1],ends[2],ends[3]);
  set_capability<true>(GL_LINE_STIPPLE);line_stipple(2,0x00ff);auto result=submitFractional(ends[0],ends[1],ends[2],ends[3]);
  compare(base,result,ends[0],ends[1],ends[2],ends[3],0x00ff,2,"integer endpoint starts counter zero");
 }
 set_capability<true>(GL_LINE_STIPPLE);
 for(GLenum shade:{GL_SMOOTH,GL_FLAT}) {shade_model(shade);for(auto test:{std::pair<unsigned,unsigned>{0xffff,1},{0,1},{0x00ff,1},{0x0001,2},{0xaaaa,3}}){line_stipple(test.second,GLushort(test.first));reset();segment(8,56,32);auto actual=capture();if(test.first==0xffff){set_capability<false>(GL_LINE_STIPPLE);auto solidBaseline=submit(8,32,56,32);set_capability<true>(GL_LINE_STIPPLE);check(actual==solidBaseline,"solid stipple matches disabled horizontal coverage");}}}
 shade_model(GL_SMOOTH);set_capability<false>(GL_LINE_STIPPLE);line_stipple(1,0x00ff);auto baseline1=submit(8,24,24,24);auto baseline2=submit(8,40,24,40);set_capability<true>(GL_LINE_STIPPLE);line_stipple(1,0x00ff);auto line1=submit(8,24,24,24);auto line2=submit(8,40,24,40);compare(baseline1,line1,8,24,24,24,0x00ff,1,"independent first");compare(baseline2,line2,8,40,24,40,0x00ff,1,"independent second");
 set_capability<false>(GL_LINE_STIPPLE);auto stripBase=submitStrip(8,32,40,32);set_capability<true>(GL_LINE_STIPPLE);line_stipple(1,0x00ff);auto strip=submitStrip(8,32,40,32);compare(stripBase,strip,8,32,40,32,0x00ff,1,"line strip");

 auto black=[&](const auto &pixels){for(unsigned i=0;i<64*64;++i)check(!pixels[i*4]&&!pixels[i*4+1]&&!pixels[i*4+2]&&pixels[i*4+3]==255,"mask removes every fragment");};
 auto populated=[&](const auto &pixels){return std::any_of(pixels.begin(),pixels.end(),[index=unsigned(0)](BYTE v)mutable{return (index++%4)==0&&v!=0;});};
 auto clearShaderCache=[&](){for(auto &v0:drawable.pixel_shaders)for(auto &v1:v0)for(auto &v2:v1)for(auto &v3:v2)for(auto &v4:v3)for(auto &v5:v4)for(auto &v6:v5)for(auto &v7:v6)for(auto &v8:v7)for(auto &v9:v8)for(auto *&ps:v9){if(ps)ps->Release();ps=nullptr;}};
 auto quad=[&](bool reverse=false){begin(GL_QUADS);vertex(8,8);if(reverse){vertex(8,40);vertex(40,40);vertex(40,8);}else{vertex(40,8);vertex(40,40);vertex(8,40);}end();check(ctx->error==GL_NO_ERROR,"polygon submission");};
 auto filled=[&](){reset();quad();return capture();};
 set_capability<false>(GL_LINE_STIPPLE);set_capability<false>(GL_POLYGON_STIPPLE);polygon_mode(GL_FRONT_AND_BACK,GL_FILL);
 auto polygonBaseline=filled();check(populated(polygonBaseline),"polygon control populated");auto lineBaseline=submit(8,32,56,32);check(populated(lineBaseline),"line control populated");
 GLubyte zeros[128]={};GLubyte ones[128];std::fill_n(ones,128,GLubyte(255));pixel_store_i(GL_UNPACK_ALIGNMENT,1);
 clearShaderCache();polygon_stipple(zeros);set_capability<true>(GL_POLYGON_STIPPLE);black(filled());
 set_capability<true>(GL_LINE_STIPPLE);line_stipple(1,0xffff);check(submit(8,32,56,32)==lineBaseline,"polygon shader cannot poison line cache");
 clearShaderCache();line_stipple(1,0);black(submit(8,32,56,32));polygon_stipple(ones);check(filled()==polygonBaseline,"line shader cannot poison polygon cache");
 set_capability<false>(GL_POLYGON_STIPPLE);set_capability<false>(GL_LINE_STIPPLE);reset();begin(GL_POINTS);vertex(32,32);end();auto pointBaseline=capture();check(populated(pointBaseline),"point control populated");
 clearShaderCache();set_capability<true>(GL_LINE_STIPPLE);line_stipple(1,0);reset();begin(GL_POINTS);vertex(32,32);end();check(capture()==pointBaseline,"line stipple never masks points");
 auto bitmapFrame=[&](){reset();raster_pos2f(0,0);const GLubyte bit=0x80;bitmap(1,1,0,0,0,0,&bit);check(ctx->error==GL_NO_ERROR,"bitmap submission");return capture();};
 set_capability<false>(GL_LINE_STIPPLE);auto bitmapBaseline=bitmapFrame();check(populated(bitmapBaseline),"bitmap control populated");clearShaderCache();set_capability<true>(GL_LINE_STIPPLE);line_stipple(1,0);check(bitmapFrame()==bitmapBaseline,"line stipple never masks bitmap");
 polygon_mode(GL_FRONT_AND_BACK,GL_LINE);set_capability<false>(GL_LINE_STIPPLE);auto outlineBaseline=filled();check(populated(outlineBaseline),"outline control populated");
 set_capability<true>(GL_LINE_STIPPLE);line_stipple(1,0);black(filled());line_stipple(1,0xffff);check(filled()==outlineBaseline,"solid stipple preserves polygon outline");
 line_stipple(2,0x00ff);auto outlineMasked=filled();check(populated(outlineMasked)&&outlineMasked!=outlineBaseline,"nontrivial polygon outline mask");
 reset();begin(GL_LINE_LOOP);vertex(8,8);vertex(40,8);vertex(40,40);vertex(8,40);end();check(capture()==outlineMasked,"outline phase matches explicit closed boundary");
 // GL_POLYGON uses the separate assembled boundary path.
 reset();begin(GL_POLYGON);vertex(8,8);vertex(40,8);vertex(40,40);vertex(8,40);end();check(capture()==outlineMasked,"assembled polygon boundary phase");
 polygon_mode(GL_FRONT,GL_LINE);polygon_mode(GL_BACK,GL_FILL);line_stipple(1,0);black(filled());reset();quad(true);check(populated(capture()),"back fill remains independent of front line mask");
 polygon_mode(GL_FRONT_AND_BACK,GL_LINE);set_capability<false>(GL_LINE_STIPPLE);reset();begin(GL_QUADS);edge_flag(GL_FALSE);vertex(8,8);edge_flag(GL_TRUE);vertex(40,8);vertex(40,40);vertex(8,40);end();auto flaggedBaseline=capture();check(populated(flaggedBaseline)&&flaggedBaseline!=outlineBaseline,"edge flag control");set_capability<true>(GL_LINE_STIPPLE);line_stipple(1,0);reset();begin(GL_QUADS);edge_flag(GL_FALSE);vertex(8,8);edge_flag(GL_TRUE);vertex(40,8);vertex(40,40);vertex(8,40);end();black(capture());
 set_capability<true>(GL_CULL_FACE);cull_face(GL_FRONT_AND_BACK);line_stipple(1,0xffff);black(filled());set_capability<false>(GL_CULL_FACE);polygon_mode(GL_FRONT_AND_BACK,GL_FILL);set_capability<false>(GL_LINE_STIPPLE);

 auto loopFrame=[&](bool stipple,bool flat,bool userPlane,bool large){
  set_capability<false>(GL_POLYGON_STIPPLE);polygon_mode(GL_FRONT_AND_BACK,GL_FILL);
  shade_model(flat?GL_FLAT:GL_SMOOTH);
  if(stipple)set_capability<true>(GL_LINE_STIPPLE);else set_capability<false>(GL_LINE_STIPPLE);
  line_stipple(1,0xffff);
  const GLdouble allInside[4]={0,0,0,1};clip_plane(GL_CLIP_PLANE0,allInside);
  if(userPlane)set_capability<true>(GL_CLIP_PLANE0);else set_capability<false>(GL_CLIP_PLANE0);
  reset();begin(GL_LINE_LOOP);
  Vertex stale={};stale.position[0]=stale.position[1]=.75f;stale.position[3]=1;stale.color[0]=stale.color[3]=1;
  if(large){ctx->vertices[max_vertices-1]=stale;for(unsigned i=0;i<4100;++i)vertex(i%2?40:8,8);}
  else {vertex(8,8);vertex(40,8);vertex(40,40);vertex(8,40);ctx->vertices[5]=stale;}
  end();check(ctx->error==GL_NO_ERROR,"loop stale-source guard submission");return capture();
 };
 for(bool large:{false,true}){
  auto loopBaseline=loopFrame(false,false,false,large);check(populated(loopBaseline),"loop baseline populated");
  for(bool flat:{false,true})for(bool clip:{false,true})
   check(loopFrame(true,flat,clip,large)==loopBaseline,"loop closure cannot read or emit poisoned stale batch vertex");
 }
 set_capability<false>(GL_CLIP_PLANE0);set_capability<false>(GL_LINE_STIPPLE);shade_model(GL_SMOOTH);
 current=nullptr;delete ctx;drawable.release_device_storage();RemovePropW(window,drawable_property);RemovePropW(window,window_generation_property);ReleaseDC(window,dc);DestroyWindow(window);FreeLibrary(client);
 std::puts("PASS line-stipple mixed cache/points/bitmap/polygon outline plus real D3D11 pixels: paired disabled baseline, directed major-axis rank masks, horizontal/vertical/reversed/diagonal/fractional-start lines, patterns/repeat, line strip, segment resets, flat/smooth; WARP requested and adapter reported, no installed ICD/GPU claim");return 0;
}
