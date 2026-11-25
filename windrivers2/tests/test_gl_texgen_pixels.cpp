#include <cstdio>
#include <cstdlib>
#include "../src/um/osvgpu_gl_icd.cpp"
static unsigned frames;
static void check(bool ok,const char*why){if(!ok){std::fprintf(stderr,"FAIL %s GL=0x%x\n",why,current?unsigned(current->error):0);std::exit(3);}}
using Frame=std::array<BYTE,64*64*4>;
static const GLfloat positions[3][3]={{-1,-1,0},{1,-1,0},{0,1,0}};
static Frame capture(){auto*d=current->drawable;d->immediate->CopyResource(d->readback,d->target);D3D11_MAPPED_SUBRESOURCE m={};check(SUCCEEDED(d->immediate->Map(d->readback,0,D3D11_MAP_READ,0,&m)),"map real target");Frame f={};for(unsigned y=0;y<64;++y)memcpy(f.data()+y*64*4,static_cast<const BYTE*>(m.pData)+y*m.RowPitch,64*4);d->immediate->Unmap(d->readback,0);return f;}
static void clear_target(){const FLOAT black[4]={0,0,0,1};auto*d=current->drawable;d->immediate->OMSetRenderTargets(1,&d->view,nullptr);d->immediate->ClearRenderTargetView(d->view,black);}
static void reset_coordinates(){for(unsigned c=0;c<4;++c){set_capability<false>(GL_TEXTURE_GEN_S+c);}matrix_mode(GL_TEXTURE);load_identity();matrix_mode(GL_MODELVIEW);load_identity();tex_coord4f(0,0,0,1);normal3(0.0f,0.0f,1.0f);color4f(1,1,1,1);}
static Frame reference(unsigned mode){reset_coordinates();clear_target();begin(GL_TRIANGLES);for(const auto&p:positions){GLfloat s=.5f*p[0]+.5f,t=.5f*p[1]+.5f,q=1,z=0;if(mode==1){s-=.125f;t-=.25f;}if(mode==2)q=2;if(mode==3){z=-.5f;const double length=std::sqrt(double(p[0])*p[0]+double(p[1])*p[1]+.25);const double ux=p[0]/length,uy=p[1]/length,uz=-.5/length;const double denom=2*std::sqrt(ux*ux+uy*uy+(1-uz)*(1-uz));s=GLfloat(.5+ux/denom);t=GLfloat(.5+uy/denom);}tex_coord4f(s,t,0,q);vertex3f(p[0],p[1],z);}end();check(current->error==GL_NO_ERROR,"explicit coordinate reference");return capture();}
static void configure(unsigned mode){reset_coordinates();const GLdouble sp[4]={.5,0,0,.5},tp[4]={0,.5,0,.5},qp[4]={0,0,0,2};
 if(mode==1){translate(.25f,.5f,0.0f);tex_gen_mode_vector(GL_S,GL_EYE_PLANE,sp);tex_gen_mode_vector(GL_T,GL_EYE_PLANE,tp);tex_gen_mode(GL_S,GL_TEXTURE_GEN_MODE,GL_EYE_LINEAR);tex_gen_mode(GL_T,GL_TEXTURE_GEN_MODE,GL_EYE_LINEAR);load_identity();}
 else if(mode==2){tex_gen_mode_vector(GL_R,GL_OBJECT_PLANE,sp);tex_gen_mode_vector(GL_T,GL_OBJECT_PLANE,tp);tex_gen_mode_vector(GL_Q,GL_OBJECT_PLANE,qp);for(GLenum c:{GL_R,GL_T,GL_Q}){tex_gen_mode(c,GL_TEXTURE_GEN_MODE,GL_OBJECT_LINEAR);}set_capability<true>(GL_TEXTURE_GEN_R);set_capability<true>(GL_TEXTURE_GEN_Q);matrix_mode(GL_TEXTURE);Matrix m=identity_matrix;m.values[0]=0;m.values[8]=1;load_matrix(m.values);matrix_mode(GL_MODELVIEW);}
 else if(mode==3){tex_gen_mode(GL_S,GL_TEXTURE_GEN_MODE,GL_SPHERE_MAP);tex_gen_mode(GL_T,GL_TEXTURE_GEN_MODE,GL_SPHERE_MAP);}
 else{tex_gen_mode_vector(GL_S,GL_OBJECT_PLANE,sp);tex_gen_mode_vector(GL_T,GL_OBJECT_PLANE,tp);tex_gen_mode(GL_S,GL_TEXTURE_GEN_MODE,GL_OBJECT_LINEAR);tex_gen_mode(GL_T,GL_TEXTURE_GEN_MODE,GL_OBJECT_LINEAR);}
 if(mode!=2){set_capability<true>(GL_TEXTURE_GEN_S);}set_capability<true>(GL_TEXTURE_GEN_T);check(current->error==GL_NO_ERROR,"generated coordinate configuration");
}
static Frame generated(unsigned mode,unsigned path){clear_target();if(path==0){begin(GL_TRIANGLES);for(const auto&p:positions)vertex3f(p[0],p[1],mode==3?-.5f:0);end();}
 else{array_pointer<array_vertex>(3,GL_FLOAT,0,positions);current->arrays.enabled=array_vertex;if(path==1)draw_arrays(GL_TRIANGLES,0,3);else{const GLubyte indices[3]={2,0,1};draw_elements(GL_TRIANGLES,3,GL_UNSIGNED_BYTE,indices);}}check(current->error==GL_NO_ERROR,"generated coordinate resource submission");++frames;return capture();}
int main()
{
    HMODULE client = LoadLibraryW(L"opengl32.dll"); check(client != nullptr, "OpenGL client load");
    WNDCLASSW wc = {}; wc.style = CS_OWNDC; wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = L"OSVGPUTexGenFixture";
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


 viewport(0,0,64,64);const GLubyte pixels[16]={255,0,0,255,0,255,0,255,0,0,255,255,255,255,0,255};bind_texture(GL_TEXTURE_2D,1);tex_image2d(GL_TEXTURE_2D,0,GL_RGBA,2,2,0,GL_RGBA,GL_UNSIGNED_BYTE,pixels);tex_parameter_i(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);tex_parameter_i(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);set_capability<true>(GL_TEXTURE_2D);
 const auto object=reference(0),eye=reference(1),rq=reference(2),sphere=reference(3);check(object!=eye&&object!=rq,"reference shifts and Q projection produce distinguishable frames");
 configure(0);for(unsigned path=0;path<3;++path)check(generated(0,path)==object,"objectplanes match explicit coordinates in immediate/array/indexed draws");
 configure(1);check(generated(1,0)==eye,"captured eyeplanes match explicit shifted coordinates");
 configure(2);for(unsigned path=0;path<3;++path)check(generated(2,path)==rq,"R generation and Q projection match explicit coordinates");
 raster_position(.25,.5,0,1);check(ctx->raster_position.valid,"raster position remains valid");GLfloat raster_uv[4]={};get_state(GL_CURRENT_RASTER_TEXTURE_COORDS,raster_uv);check(std::fabs(raster_uv[0]-.625f)<1e-6f&&std::fabs(raster_uv[1]-.75f)<1e-6f&&std::fabs(raster_uv[2]-.625f)<1e-6f&&std::fabs(raster_uv[3]-2)<1e-6f,"raster coordinates include generation and texture matrix");
 push_attrib(GL_TEXTURE_BIT);const GLdouble zero[4]={};for(unsigned c=0;c<4;++c){tex_gen_mode_vector(GL_S+c,GL_OBJECT_PLANE,zero);set_capability<false>(GL_TEXTURE_GEN_S+c);}pop_attrib();check(generated(2,0)==rq,"texture attrib restores R/Q planes and enables before resource draw");
 reset_coordinates();translate(.125f,.25f,0.0f);const GLdouble sp[4]={.5,0,0,.5},tp[4]={0,.5,0,.5};new_list(80,GL_COMPILE);tex_gen_mode_vector(GL_S,GL_EYE_PLANE,sp);tex_gen_mode_vector(GL_T,GL_EYE_PLANE,tp);tex_gen_mode(GL_S,GL_TEXTURE_GEN_MODE,GL_EYE_LINEAR);tex_gen_mode(GL_T,GL_TEXTURE_GEN_MODE,GL_EYE_LINEAR);set_capability<true>(GL_TEXTURE_GEN_S);set_capability<true>(GL_TEXTURE_GEN_T);end_list();load_identity();translate(.25f,.5f,0.0f);call_list(80);load_identity();check(generated(1,0)==eye,"plane display list transforms at execution not compile time");
 configure(3);check(generated(3,0)==sphere,"sphere mapping matches independent reflection reference");
 current=nullptr;delete ctx;drawable.release_device_storage();RemovePropW(window,drawable_property);RemovePropW(window,window_generation_property);ReleaseDC(window,hdc);DestroyWindow(window);FreeLibrary(client);std::printf("PASS TexGen resource paths: %u frames; Wine/requested-WARP fixture only, no public ICD or physical GPU claim\n",frames);
}
