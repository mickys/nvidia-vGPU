#include <cstdio>
#include <cstring>
#include <cstdlib>
#include "../src/um/osvgpu_gl_icd.cpp"

static void check(bool ok, const char *why)
{
    if (!ok) {
        std::fprintf(stderr, "FAIL %s GL=0x%x WIN32=0x%lx\n", why,
                     current ? unsigned(current->error) : 0,
                     static_cast<unsigned long>(GetLastError()));
        std::exit(1);
    }
}

static void clear_target()
{
    const FLOAT black[4] = {0, 0, 0, 1};
    ID3D11RenderTargetView *view = current->drawable->view;
    current->drawable->immediate->OMSetRenderTargets(1, &view, nullptr);
    current->drawable->immediate->ClearRenderTargetView(current->drawable->view, black);
}

static void draw_line(GLfloat width, unsigned direction)
{
    line_width(width);
    check(current->error == GL_NO_ERROR, "positive width accepted");
    begin(GL_LINES);
    if (direction == 0) {
        vertex2f(-0.75f, 0.0f); vertex2f(0.75f, 0.0f);
    } else if (direction == 1) {
        vertex2f(0.0f, -0.75f); vertex2f(0.0f, 0.75f);
    } else {
        vertex2f(-0.65f, -0.65f); vertex2f(0.65f, 0.65f);
    }
    end();
    check(current->error == GL_NO_ERROR, "line submission");
}

static unsigned read_red_count()
{
    auto *dc = current->drawable->immediate;
    dc->CopyResource(current->drawable->readback, current->drawable->target);
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    check(SUCCEEDED(dc->Map(current->drawable->readback, 0, D3D11_MAP_READ, 0, &mapped)),
          "map staging readback");
    unsigned result = 0;
    for (unsigned y = 0; y < 64; ++y) {
        const BYTE *row = static_cast<const BYTE *>(mapped.pData) + y * mapped.RowPitch;
        for (unsigned x = 0; x < 64; ++x)
            result += row[4 * x] > 128;
    }
    dc->Unmap(current->drawable->readback, 0);
    return result;
}


static void check_minor_axis_coverage(unsigned expected, unsigned direction)
{
    auto *d = current->drawable;
    d->immediate->CopyResource(d->readback, d->target);
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    check(SUCCEEDED(d->immediate->Map(d->readback,0,D3D11_MAP_READ,0,&mapped)),"minor-axis staging map");
    for(unsigned major=16;major<48;++major){
        unsigned count=0;
        for(unsigned minor=0;minor<64;++minor){
            const unsigned x=direction==1?minor:major, y=direction==1?major:minor;
            const auto *row=static_cast<const BYTE*>(mapped.pData)+size_t(y)*mapped.RowPitch;
            count+=row[4*x]>128;
        }
        if(count!=expected){std::fprintf(stderr,"MINOR direction=%u major=%u expected=%u actual=%u\n",direction,major,expected,count);check(false,"aliased width fills exact minor-axis pixels");}
    }
    d->immediate->Unmap(d->readback,0);
}

static std::array<BYTE,64*64*4> frame()
{
    std::array<BYTE,64*64*4> result = {};
    auto *d=current->drawable;
    d->immediate->CopyResource(d->readback,d->target);
    D3D11_MAPPED_SUBRESOURCE mapped={};
    check(SUCCEEDED(d->immediate->Map(d->readback,0,D3D11_MAP_READ,0,&mapped)),"combined frame map");
    for(unsigned y=0;y<64;++y)std::memcpy(result.data()+y*64*4,static_cast<const BYTE*>(mapped.pData)+y*mapped.RowPitch,64*4);
    d->immediate->Unmap(d->readback,0);return result;
}
static void outline_shape(GLenum primitive)
{
    begin(primitive);vertex2f(-.5f,-.5f);vertex2f(.5f,-.5f);vertex2f(.5f,.5f);vertex2f(-.5f,.5f);end();
    check(current->error==GL_NO_ERROR,"combined outline submission");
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

    for (unsigned direction = 0; direction < 3; ++direction) {
        unsigned counts[4] = {};
        clear_target();
        check(read_red_count() == 0, "cleared target negative control has no covered pixels");
        for (unsigned w = 1; w <= 4; ++w) {
            clear_target(); draw_line(static_cast<GLfloat>(w), direction);
            counts[w - 1] = read_red_count();
            check_minor_axis_coverage(w, direction);
        }
        std::fprintf(stderr,"WIDTH direction=%u counts=%u,%u,%u,%u\n",direction,counts[0],counts[1],counts[2],counts[3]);
        check(counts[0] > 0 && counts[1] > counts[0] && counts[2] > counts[1] &&
              counts[3] > counts[2], "coverage grows for widths 1,2,3,4 in each orientation");
        clear_target(); draw_line(64.0f, direction);
        check(read_red_count() == counts[3], "width 64 raster coverage clamps to four pixels");
        clear_target(); draw_line(3.5f, direction);
        check(read_red_count() == counts[3], "fractional width 3.5 rounds to four aliased pixels");
    }
    for (unsigned plane = 0; plane < 4; ++plane) {
        clear_target(); line_width(4); begin(GL_LINES);
        const GLfloat edge = plane % 2 ? 1.01f : -1.01f;
        if (plane < 2) { vertex2f(edge,-.5f); vertex2f(edge,.5f); }
        else { vertex2f(-.5f,edge); vertex2f(.5f,edge); }
        end(); check(current->error == GL_NO_ERROR,"outside center-line submission");
        const unsigned outside_count = read_red_count();
        std::fprintf(stderr,"OUTSIDE plane=%u red=%u\n",plane,outside_count);
        check(outside_count==0,"wholly clipped center line cannot expand back into viewport");
    }
    clear_target(); line_width(4); begin(GL_LINES); vertex2f(-1.2f,.25f); vertex2f(0,.25f); end();
    const unsigned crossing = read_red_count();
    clear_target(); begin(GL_LINES); vertex2f(-1,.25f); vertex2f(0,.25f); end();
    check(crossing>0 && read_red_count()==crossing,"crossing center line matches explicitly clipped reference");
    const GLdouble plane[4]={1,0,0,0};clip_plane(GL_CLIP_PLANE0,plane);set_capability<true>(GL_CLIP_PLANE0);
    clear_target();begin(GL_LINES);vertex2f(-.5f,.25f);vertex2f(.5f,.25f);end();const unsigned userClipped=read_red_count();
    clear_target();begin(GL_LINES);vertex2f(0,.25f);vertex2f(.5f,.25f);end();check(userClipped>0&&read_red_count()==userClipped,"user-plane crossing matches clipped reference");set_capability<false>(GL_CLIP_PLANE0);
    set_capability<true>(GL_CULL_FACE);cull_face(GL_FRONT_AND_BACK);polygon_mode(GL_FRONT_AND_BACK,GL_LINE);
    clear_target();draw_line(4,2);check_minor_axis_coverage(4,2);
    set_capability<false>(GL_CULL_FACE);polygon_mode(GL_FRONT_AND_BACK,GL_FILL);

    set_capability<true>(GL_LINE_STIPPLE);line_stipple(2,0x00ff);
    clear_target();draw_line(4,0);const auto patterned=frame();
    for(unsigned x=16;x<48;++x){
        unsigned covered=0;for(unsigned y=0;y<64;++y)covered+=patterned[(y*64+x)*4]>128;
        const unsigned expected=(((x-8)/2)%16)<8?4:0;
        if(covered!=expected){std::fprintf(stderr,"WIDE_STIPPLE x=%u expected=%u actual=%u\n",x,expected,covered);check(false,"wide stipple applies same counter across all minor-axis replicas");}
    }
    line_stipple(1,0);clear_target();draw_line(4,2);check(read_red_count()==0,"zero mask rejects every wide-line fragment");
    line_stipple(1,0xffff);clear_target();draw_line(4,0);check_minor_axis_coverage(4,0);
    polygon_mode(GL_FRONT_AND_BACK,GL_LINE);line_stipple(2,0x3c5a);
    clear_target();outline_shape(GL_LINE_LOOP);const auto loop=frame();check(read_red_count()>0,"wide loop positive control");
    clear_target();outline_shape(GL_QUADS);check(frame()==loop,"wide stippled quad outline matches explicit loop");
    clear_target();outline_shape(GL_POLYGON);check(frame()==loop,"wide stippled assembled polygon matches explicit loop");
    line_stipple(1,0);clear_target();outline_shape(GL_QUADS);check(read_red_count()==0,"zero mask rejects every wide polygon edge");
    polygon_mode(GL_FRONT_AND_BACK,GL_POINT);set_capability<false>(GL_LINE_STIPPLE);
    line_width(1);clear_target();outline_shape(GL_QUADS);const auto polygonPoints=frame();
    line_width(4);clear_target();outline_shape(GL_QUADS);check(frame()==polygonPoints,"line width cannot expand polygon point mode");
    polygon_mode(GL_FRONT_AND_BACK,GL_FILL);
    current = nullptr; delete ctx; drawable.release_device_storage();
    RemovePropW(window, drawable_property); RemovePropW(window, window_generation_property);
    ReleaseDC(window, hdc); DestroyWindow(window); FreeLibrary(client);
    std::puts("PASS resource-backed D3D11 WARP aliased line coverage grows for horizontal, vertical, diagonal widths 1..4; 64 clamps to 4. Offline backend fixture, not physical-GPU qualification.");
}
