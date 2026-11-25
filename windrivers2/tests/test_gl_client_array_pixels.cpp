#include <cstdio>
#include <cstdlib>
#include "../src/um/osvgpu_gl_icd.cpp"
static unsigned draws;
static void check(bool ok,const char *why){if(!ok){std::fprintf(stderr,"FAIL %s GL=0x%x\n",why,current?unsigned(current->error):0);std::exit(3);}}
using Frame=std::array<BYTE,64*64*4>;
using Pointer=void(APIENTRY*)(GLint,GLenum,GLsizei,const GLvoid*);
static Pointer vp,cp,tp;
static void(APIENTRY *draw)(GLenum,GLint,GLsizei);
static void(APIENTRY *indexed)(GLenum,GLsizei,GLenum,const GLvoid*);
static Frame capture(){
 auto *d=current->drawable;d->immediate->CopyResource(d->readback,d->target);D3D11_MAPPED_SUBRESOURCE m={};
 check(SUCCEEDED(d->immediate->Map(d->readback,0,D3D11_MAP_READ,0,&m)),"actual target map");Frame f={};
 for(unsigned y=0;y<64;++y)memcpy(f.data()+y*64*4,static_cast<const BYTE*>(m.pData)+y*m.RowPitch,64*4);
 d->immediate->Unmap(d->readback,0);return f;
}
static void clear_target(){const FLOAT black[4]={0,0,0,1};auto*d=current->drawable;d->immediate->OMSetRenderTargets(1,&d->view,nullptr);d->immediate->ClearRenderTargetView(d->view,black);}
static void color_oracle(){auto f=capture();const auto *p=f.data()+(32*64+32)*4;
 check(p[0]>=126&&p[0]<=129&&p[1]==0&&p[2]==0&&p[3]==255,"typed vertex/color draw changes real center pixels to normalized half red");
 check(f[0]==0&&f[1]==0&&f[2]==0&&f[3]==255,"outside triangle guard remains clear");++draws;
}
template<class V,class C>static void render(GLenum vt,GLenum ct){
 const V vertex[6]={V(-1),V(-1),V(1),V(-1),V(0),V(1)};
 const C maximum=std::is_floating_point_v<C>?C(1):std::numeric_limits<C>::max();
 const C low=std::is_floating_point_v<C>?C(0):std::numeric_limits<C>::lowest();
 const C color[12]={C(maximum/2),low,low,maximum,C(maximum/2),low,low,maximum,C(maximum/2),low,low,maximum};
 vp(2,vt,0,vertex);cp(4,ct,0,color);check(current->error==GL_NO_ERROR,"public typed pointers accepted for real draw");
 current->arrays.enabled=array_vertex|array_color;
 clear_target();draw(GL_TRIANGLES,0,3);check(current->error==GL_NO_ERROR,"public DrawArrays typed inputs");color_oracle();
 const GLubyte indices[3]={2,0,1};clear_target();indexed(GL_TRIANGLES,3,GL_UNSIGNED_BYTE,indices);check(current->error==GL_NO_ERROR,"public DrawElements typed inputs");color_oracle();
}
template<class V>static void vertex_types(GLenum vt){render<V,GLbyte>(vt,GL_BYTE);render<V,GLubyte>(vt,GL_UNSIGNED_BYTE);render<V,GLshort>(vt,GL_SHORT);render<V,GLushort>(vt,GL_UNSIGNED_SHORT);render<V,GLint>(vt,GL_INT);render<V,GLuint>(vt,GL_UNSIGNED_INT);render<V,GLfloat>(vt,GL_FLOAT);render<V,GLdouble>(vt,GL_DOUBLE);}
template<class T>static void texture_type(GLenum type,const Frame&reference){
 const GLfloat vertex[6]={-1,-1,1,-1,0,1};const T tex[6]={0,0,1,0,0,1};vp(2,GL_FLOAT,0,vertex);tp(2,type,0,tex);check(current->error==GL_NO_ERROR,"typed texture pointer");
 current->arrays.enabled=array_vertex|array_texcoord;clear_target();draw(GL_TRIANGLES,0,3);check(current->error==GL_NO_ERROR,"typed texture resource draw");check(capture()==reference,"typed texture array matches independent immediate-mode resource pixels");++draws;
}
static void render_layouts(){
 struct L{GLenum format;unsigned size,vo,vc,tc,co,cc,no;bool normal,bytes;};
 const L layouts[]={
  {GL_V2F,8,0,2,0,0,0,0,false,false},{GL_V3F,12,0,3,0,0,0,0,false,false},
  {GL_C4UB_V2F,12,4,2,0,0,4,0,false,true},{GL_C4UB_V3F,16,4,3,0,0,4,0,false,true},
  {GL_C3F_V3F,24,12,3,0,0,3,0,false,false},{GL_N3F_V3F,24,12,3,0,0,0,0,true,false},
  {GL_C4F_N3F_V3F,40,28,3,0,0,4,16,true,false},{GL_T2F_V3F,20,8,3,2,0,0,0,false,false},
  {GL_T4F_V4F,32,16,4,4,0,0,0,false,false},{GL_T2F_C4UB_V3F,24,12,3,2,8,4,0,false,true},
  {GL_T2F_C3F_V3F,32,20,3,2,8,3,0,false,false},{GL_T2F_N3F_V3F,32,20,3,2,0,0,8,true,false},
  {GL_T2F_C4F_N3F_V3F,48,36,3,2,8,4,24,true,false},{GL_T4F_C4F_N3F_V4F,60,44,4,4,16,4,32,true,false}};
 const GLfloat v[3][4]={{-1,-1,0,1},{1,-1,0,1},{0,1,0,1}},color[4]={.5f,0,0,1},normal[3]={0,0,1},uv[4]={0,0,0,1};const GLubyte bytes[4]={128,0,0,255};
 auto interleave=reinterpret_cast<void(APIENTRY*)(GLenum,GLsizei,const GLvoid*)>(dispatch().slots[317]);
 for(const auto &l:layouts){GLubyte data[256]={};unsigned stride=l.size+5;for(unsigned i=0;i<3;++i){auto*p=data+1+i*stride;memcpy(p+l.vo,v[i],l.vc*4);if(l.tc)memcpy(p,uv,l.tc*4);if(l.cc)memcpy(p+l.co,l.bytes?static_cast<const void*>(bytes):static_cast<const void*>(color),l.bytes?4:l.cc*4);if(l.normal)memcpy(p+l.no,normal,12);}
  color4f(.5f,0,0,1);interleave(l.format,GLsizei(stride),data+1);check(current->error==GL_NO_ERROR,"all14 public interleaved layouts for resource draw");clear_target();draw(GL_TRIANGLES,0,3);check(current->error==GL_NO_ERROR,"interleaved resource draw");color_oracle();
 }
}
int main()
{
    HMODULE client = LoadLibraryW(L"opengl32.dll"); check(client != nullptr, "OpenGL client load");
    WNDCLASSW wc = {}; wc.style = CS_OWNDC; wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = L"OSVGPUWideLineFixture";
    check(RegisterClassW(&wc) != 0, "class");
    HWND window = CreateWindowW(wc.lpszClassName, L"Wide line fixture", WS_POPUP,
        0, 0, 64, 64, nullptr, nullptr, wc.hInstance, nullptr);
    check(window != nullptr, "window"); HDC hdc = GetDC(window); check(hdc != nullptr, "dc");
    PIXELFORMATDESCRIPTOR pfd = describe_pixel_format(1);
    check(SetPixelFormat(hdc, 1, &pfd) && GetPixelFormat(hdc) == 1, "pixel format");

    Backend backend(1, LUID{}, ERROR_SUCCESS);
    HANDLE generation = reinterpret_cast<HANDLE>(uintptr_t(1));
    Drawable drawable(window, generation);
    check(SetPropW(window, window_generation_property, generation) &&
          SetPropW(window, drawable_property, &drawable), "drawable properties");
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
        &drawable.device, nullptr, &drawable.immediate);
    std::printf("REQUESTED_DRIVER=WARP CREATE=0x%08lx\n", static_cast<unsigned long>(hr));
    check(SUCCEEDED(hr), "D3D11 WARP device");
    IDXGIDevice *dxgi = nullptr; IDXGIAdapter *adapter = nullptr;
    check(SUCCEEDED(drawable.device->QueryInterface(__uuidof(IDXGIDevice),
        reinterpret_cast<void **>(&dxgi))), "DXGI device");
    check(SUCCEEDED(dxgi->GetAdapter(&adapter)), "adapter"); DXGI_ADAPTER_DESC ad = {};
    check(SUCCEEDED(adapter->GetDesc(&ad)), "adapter desc");
    char adapter_name[256] = {}; WideCharToMultiByte(CP_UTF8, 0, ad.Description, -1,
        adapter_name, sizeof(adapter_name), nullptr, nullptr);
    std::printf("ADAPTER=%s VENDOR=0x%x DEVICE=0x%x\n", adapter_name, ad.VendorId, ad.DeviceId);
    check(SUCCEEDED(adapter->GetParent(__uuidof(IDXGIFactory1),
        reinterpret_cast<void **>(&drawable.factory))), "factory");
    adapter->Release(); dxgi->Release();

    DXGI_SWAP_CHAIN_DESC sd = {}; sd.BufferDesc.Width = sd.BufferDesc.Height = 64;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM; sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; sd.BufferCount = 1;
    sd.OutputWindow = window; sd.Windowed = TRUE; sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    check(SUCCEEDED(drawable.factory->CreateSwapChain(drawable.device, &sd, &drawable.swap)), "swap chain");
    check(SUCCEEDED(drawable.swap->GetBuffer(0, __uuidof(ID3D11Texture2D),
        reinterpret_cast<void **>(&drawable.target))), "back buffer");
    D3D11_TEXTURE2D_DESC td = {}; drawable.target->GetDesc(&td);
    td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    td.MiscFlags = 0;
    check(SUCCEEDED(drawable.device->CreateTexture2D(&td, nullptr, &drawable.readback)), "staging");
    check(SUCCEEDED(drawable.device->CreateRenderTargetView(drawable.target, nullptr, &drawable.view)), "RTV");
    drawable.width = drawable.height = 64; drawable.tried_device = true;
    drawable.device_error = ERROR_SUCCESS; drawable.has_pixels = true;
    auto *ctx = new Context(hdc, 1); ctx->list_space = new ListSpace;
    ctx->backend = &backend; ctx->drawable = &drawable; current = ctx;


    vp=reinterpret_cast<Pointer>(dispatch().slots[321]);cp=reinterpret_cast<Pointer>(dispatch().slots[308]);tp=reinterpret_cast<Pointer>(dispatch().slots[320]);
    draw=reinterpret_cast<void(APIENTRY*)(GLenum,GLint,GLsizei)>(dispatch().slots[310]);indexed=reinterpret_cast<void(APIENTRY*)(GLenum,GLsizei,GLenum,const GLvoid*)>(dispatch().slots[311]);
    viewport(0,0,64,64);
    vertex_types<GLshort>(GL_SHORT);vertex_types<GLint>(GL_INT);vertex_types<GLfloat>(GL_FLOAT);vertex_types<GLdouble>(GL_DOUBLE);
    render_layouts();
    // Distinct2x2 texture quadrants exercise both coordinate components.
    const GLubyte pixels[16]={255,0,0,255,0,255,0,255,0,0,255,255,255,255,0,255};
    bind_texture(GL_TEXTURE_2D,1);tex_image2d(GL_TEXTURE_2D,0,GL_RGBA,2,2,0,GL_RGBA,GL_UNSIGNED_BYTE,pixels);
    tex_parameter_i(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);tex_parameter_i(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
    set_capability<true>(GL_TEXTURE_2D);color4f(1,1,1,1);check(ctx->error==GL_NO_ERROR,"resource texture setup");
    clear_target();begin(GL_TRIANGLES);tex_coord2f(0,0);vertex2f(-1,-1);tex_coord2f(1,0);vertex2f(1,-1);tex_coord2f(0,1);vertex2f(0,1);end();check(ctx->error==GL_NO_ERROR,"immediate texture reference");const auto reference=capture();
    bool blue=false;for(size_t i=2;i<reference.size();i+=4)blue=blue||reference[i]>200;check(blue,"reference texture has nontrivial vertical sampling");
    texture_type<GLshort>(GL_SHORT,reference);texture_type<GLint>(GL_INT,reference);texture_type<GLfloat>(GL_FLOAT,reference);texture_type<GLdouble>(GL_DOUBLE,reference);
    set_capability<false>(GL_TEXTURE_2D);
    GLdouble vertices[6]={-1,-1,1,-1,0,1};GLushort colors[12]={32767,0,0,65535,32767,0,0,65535,32767,0,0,65535};
    vp(2,GL_DOUBLE,0,vertices);cp(4,GL_UNSIGNED_SHORT,0,colors);ctx->arrays.enabled=array_vertex|array_color;
    clear_target();draw(GL_TRIANGLES,0,3);check(ctx->error==GL_NO_ERROR,"list reference draw");const auto list_reference=capture();
    new_list(79,GL_COMPILE);draw(GL_TRIANGLES,0,3);end_list();check(ctx->error==GL_NO_ERROR,"typed array list capture");
    memset(vertices,0,sizeof(vertices));memset(colors,0,sizeof(colors));ctx->arrays.enabled=0;
    clear_target();call_list(79);check(ctx->error==GL_NO_ERROR&&capture()==list_reference,"compiled typed array owns vertex and color values independently of client memory");++draws;
    current=nullptr;delete ctx;drawable.release_device_storage();RemovePropW(window,drawable_property);RemovePropW(window,window_generation_property);ReleaseDC(window,hdc);DestroyWindow(window);FreeLibrary(client);
    std::printf("PASS client-array resource pixels: %u draws; controlled requested-WARP fixture, no physical GPU claim\n",draws);
}
