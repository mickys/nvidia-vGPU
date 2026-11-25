#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "../src/um/osvgpu_gl_icd.cpp"

static void check(bool ok, const char *what)
{
    if (!ok) {
        std::fprintf(stderr, "FAIL %s error=0x%x\n", what,
                     current ? static_cast<unsigned>(current->error) : 0);
        std::exit(1);
    }
}
static void clear_error() { current->error = GL_NO_ERROR; }

static void render_uploaded_texture(Context *ctx, GLenum expected_target, const BYTE expected[4])
{
    ID3D11ShaderResourceView *srv=nullptr; ID3D11SamplerState *sampler=nullptr;
    GLenum format=GL_NONE,target=GL_NONE;
    const HRESULT acquire_hr=ctx->acquire_texture(&srv,&sampler,format,target);
    if(FAILED(acquire_hr)||!srv||!sampler||target!=expected_target)
        std::fprintf(stderr,"ACQUIRE hr=0x%08lx target=0x%x format=0x%x srv=%p sampler=%p width=%u height=%u storage=0x%x\n",static_cast<unsigned long>(acquire_hr),static_cast<unsigned>(target),static_cast<unsigned>(format),static_cast<void*>(srv),static_cast<void*>(sampler),ctx->texture(expected_target).levels[0].width,ctx->texture(expected_target).levels[0].height,static_cast<unsigned>(ctx->texture(expected_target).levels[0].format));
    check(SUCCEEDED(acquire_hr)&&srv&&sampler&&target==expected_target,"upload becomes a production shader resource of the requested dimensionality");
    static const char shader_2d[]=
        "struct O{float4 p:SV_Position;float2 uv:TEXCOORD0;};"
        "O vs(uint id:SV_VertexID){O o;float2 p[3]={float2(-1,-1),float2(-1,3),float2(3,-1)};"
        "o.p=float4(p[id],0,1);o.uv=float2(.5,.5);return o;}"
        "Texture2D image:register(t0);SamplerState samp:register(s0);"
        "float4 ps(O i):SV_Target{return image.Sample(samp,i.uv);}";
    static const char shader_1d[]=
        "struct O{float4 p:SV_Position;float2 uv:TEXCOORD0;};"
        "O vs(uint id:SV_VertexID){O o;float2 p[3]={float2(-1,-1),float2(-1,3),float2(3,-1)};"
        "o.p=float4(p[id],0,1);o.uv=float2(.5,.5);return o;}"
        "Texture1D image:register(t0);SamplerState samp:register(s0);"
        "float4 ps(O i):SV_Target{return image.Sample(samp,i.uv.x);}";
    const char *shader=expected_target==GL_TEXTURE_1D?shader_1d:shader_2d;
    ID3DBlob *vsb=nullptr,*psb=nullptr,*errors=nullptr;
    HRESULT hr=D3DCompile(shader,strlen(shader),nullptr,nullptr,nullptr,"vs","vs_4_0",0,0,&vsb,&errors);
    if (errors) errors->Release();
    errors=nullptr;
    check(SUCCEEDED(hr),"compile WARP upload vertex shader");
    hr=D3DCompile(shader,strlen(shader),nullptr,nullptr,nullptr,"ps","ps_4_0",0,0,&psb,&errors);
    if (errors) errors->Release();
    check(SUCCEEDED(hr),"compile WARP upload pixel shader");
    ID3D11VertexShader *vs=nullptr;ID3D11PixelShader *ps=nullptr;
    check(SUCCEEDED(ctx->drawable->device->CreateVertexShader(vsb->GetBufferPointer(),vsb->GetBufferSize(),nullptr,&vs))&&
          SUCCEEDED(ctx->drawable->device->CreatePixelShader(psb->GetBufferPointer(),psb->GetBufferSize(),nullptr,&ps)),"create WARP upload shaders");
    vsb->Release();psb->Release();
    D3D11_TEXTURE2D_DESC d={};d.Width=d.Height=d.MipLevels=d.ArraySize=1;d.Format=DXGI_FORMAT_R8G8B8A8_UNORM;d.SampleDesc.Count=1;d.Usage=D3D11_USAGE_DEFAULT;d.BindFlags=D3D11_BIND_RENDER_TARGET;
    ID3D11Texture2D *target_tex=nullptr;ID3D11RenderTargetView *rtv=nullptr;
    check(SUCCEEDED(ctx->drawable->device->CreateTexture2D(&d,nullptr,&target_tex))&&SUCCEEDED(ctx->drawable->device->CreateRenderTargetView(target_tex,nullptr,&rtv)),"create upload WARP target");
    d.Usage=D3D11_USAGE_STAGING;d.BindFlags=0;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;ID3D11Texture2D *staging=nullptr;
    check(SUCCEEDED(ctx->drawable->device->CreateTexture2D(&d,nullptr,&staging)),"create upload WARP staging texture");
    auto *immediate=ctx->drawable->immediate;D3D11_VIEWPORT vp={0,0,1,1,0,1};immediate->OMSetRenderTargets(1,&rtv,nullptr);immediate->RSSetViewports(1,&vp);
    immediate->VSSetShader(vs,nullptr,0);immediate->PSSetShader(ps,nullptr,0);immediate->PSSetShaderResources(0,1,&srv);immediate->PSSetSamplers(0,1,&sampler);immediate->IASetInputLayout(nullptr);immediate->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);immediate->Draw(3,0);immediate->CopyResource(staging,target_tex);
    D3D11_MAPPED_SUBRESOURCE mapped={};check(SUCCEEDED(immediate->Map(staging,0,D3D11_MAP_READ,0,&mapped)),"read uploaded WARP pixel");
    const auto *actual=static_cast<const BYTE*>(mapped.pData);if(std::memcmp(actual,expected,4))std::fprintf(stderr,"WARP_PIXEL target=0x%x expected=%u,%u,%u,%u actual=%u,%u,%u,%u\n",static_cast<unsigned>(expected_target),expected[0],expected[1],expected[2],expected[3],actual[0],actual[1],actual[2],actual[3]);check(!std::memcmp(actual,expected,4),"actual WARP-rendered uploaded resource pixel equals independent CPU oracle");immediate->Unmap(staging,0);
    ID3D11ShaderResourceView *null_srv=nullptr;immediate->PSSetShaderResources(0,1,&null_srv);vs->Release();ps->Release();rtv->Release();target_tex->Release();staging->Release(); // acquire_texture returns DrawableStorage-owned cached views.
    IDXGIDevice *dxgi=nullptr;IDXGIAdapter *adapter=nullptr;DXGI_ADAPTER_DESC desc={};
    if(SUCCEEDED(ctx->drawable->device->QueryInterface(__uuidof(IDXGIDevice),reinterpret_cast<void**>(&dxgi)))&&SUCCEEDED(dxgi->GetAdapter(&adapter))&&SUCCEEDED(adapter->GetDesc(&desc)))
        std::printf("REQUESTED_DRIVER=WARP ADAPTER=%ls VENDOR=0x%x DEVICE=0x%x EXECUTION_CLASS=CONTROLLED_WINDOWS_WARP_NO_PHYSICAL_GPU_CLAIM\n",desc.Description,desc.VendorId,desc.DeviceId);
    if (adapter) adapter->Release();
    if (dxgi) dxgi->Release();
}

int main()
{
    Drawable drawable(nullptr, reinterpret_cast<HANDLE>(uintptr_t(1)));
    const HRESULT warp_hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
        nullptr, 0, D3D11_SDK_VERSION, &drawable.device, nullptr, &drawable.immediate);
    check(SUCCEEDED(warp_hr), "required native/Wine WARP device for rendered upload pixel");
    auto *ctx = new Context(nullptr, 1);
    ctx->list_space = new ListSpace;
    ctx->drawable = &drawable;
    current = ctx;
    bind_texture(GL_TEXTURE_2D, 4);
    pixel_store_i(GL_UNPACK_ALIGNMENT, 1);
    check(ctx->error == GL_NO_ERROR, "internal context and texture setup");

    const GLenum internals[] = {
        GL_ALPHA, GL_ALPHA4, GL_ALPHA8, GL_ALPHA12, GL_ALPHA16,
        GL_LUMINANCE, GL_LUMINANCE4, GL_LUMINANCE8, GL_LUMINANCE12, GL_LUMINANCE16,
        GL_LUMINANCE_ALPHA, GL_LUMINANCE4_ALPHA4, GL_LUMINANCE6_ALPHA2,
        GL_LUMINANCE8_ALPHA8, GL_LUMINANCE12_ALPHA4, GL_LUMINANCE12_ALPHA12,
        GL_LUMINANCE16_ALPHA16, GL_INTENSITY, GL_INTENSITY4, GL_INTENSITY8,
        GL_INTENSITY12, GL_INTENSITY16, GL_R3_G3_B2, GL_RGB, GL_RGB4, GL_RGB5,
        GL_RGB8, GL_RGB10, GL_RGB12, GL_RGB16, GL_RGBA, GL_RGBA2, GL_RGBA4,
        GL_RGB5_A1, GL_RGBA8, GL_RGB10_A2, GL_RGBA12, GL_RGBA16, 1, 2, 3, 4
    };
    const GLubyte rgba[] = {64, 128, 192, 224};
    for (GLenum f : internals) {
        tex_image2d(GL_TEXTURE_2D, 0, static_cast<GLint>(f), 1, 1, 0,
                    GL_RGBA, GL_UNSIGNED_BYTE, rgba);
        check(ctx->error == GL_NO_ERROR, "legal base, sized, and numeric internal format accepted");
        const GLenum logical = (f == 1 || f == GL_LUMINANCE || f == GL_LUMINANCE4 || f == GL_LUMINANCE8 || f == GL_LUMINANCE12 || f == GL_LUMINANCE16) ? GL_LUMINANCE :
            (f == 2 || f == GL_LUMINANCE_ALPHA || f == GL_LUMINANCE4_ALPHA4 || f == GL_LUMINANCE6_ALPHA2 || f == GL_LUMINANCE8_ALPHA8 || f == GL_LUMINANCE12_ALPHA4 || f == GL_LUMINANCE12_ALPHA12 || f == GL_LUMINANCE16_ALPHA16) ? GL_LUMINANCE_ALPHA :
            (f == GL_INTENSITY || f == GL_INTENSITY4 || f == GL_INTENSITY8 || f == GL_INTENSITY12 || f == GL_INTENSITY16) ? GL_INTENSITY :
            (f == 3 || f == GL_RGB || f == GL_R3_G3_B2 || f == GL_RGB4 || f == GL_RGB5 || f == GL_RGB8 || f == GL_RGB10 || f == GL_RGB12 || f == GL_RGB16) ? GL_RGB :
            (f == GL_ALPHA || f == GL_ALPHA4 || f == GL_ALPHA8 || f == GL_ALPHA12 || f == GL_ALPHA16) ? GL_ALPHA : GL_RGBA;
        const auto &image = ctx->texture(GL_TEXTURE_2D).levels[0];
        check(image.requested_format == f && image.format == logical, "requested internal format and logical storage base");
        const GLubyte *p = image.rgba;
        if (logical == GL_ALPHA) check(p[0] == 0 && p[3] == 224, "alpha internal expansion");
        if (logical == GL_LUMINANCE) check(p[0] == 64 && p[1] == 64 && p[2] == 64 && p[3] == 255, "luminance internal expansion");
        if (logical == GL_LUMINANCE_ALPHA) check(p[0] == 64 && p[1] == 64 && p[2] == 64 && p[3] == 224, "luminance alpha internal expansion");
        if (logical == GL_INTENSITY) check(p[0] == 64 && p[1] == 64 && p[2] == 64 && p[3] == 64, "intensity internal expansion");
        if (logical == GL_RGB) check(p[0] == 64 && p[1] == 128 && p[2] == 192 && p[3] == 255, "RGB internal expansion");
    }

    const struct { GLenum format; GLubyte rgba[4]; GLubyte expected[4]; } source_formats[] = {
        {GL_RED,{64,0,0,0},{64,0,0,255}}, {GL_GREEN,{64,0,0,0},{0,64,0,255}},
        {GL_BLUE,{64,0,0,0},{0,0,64,255}}, {GL_ALPHA,{64,0,0,0},{0,0,0,64}},
        {GL_RGB,{64,128,192,0},{64,128,192,255}},
        {GL_LUMINANCE,{64,0,0,0},{64,64,64,255}},
        {GL_LUMINANCE_ALPHA,{64,128,0,0},{64,64,64,128}},
        {GL_RGBA,{64,128,192,224},{64,128,192,224}}
    };
    for (const auto &c : source_formats) {
        const GLubyte *input = c.rgba;
        tex_image2d(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, c.format,
                    GL_UNSIGNED_BYTE, input);
        check(ctx->error == GL_NO_ERROR && !std::memcmp(ctx->texture(GL_TEXTURE_2D).levels[0].rgba, c.expected, 4),
              "all eight legal color input formats expand correctly");
    }

    const struct { GLenum type; const void *data; GLubyte expected; } scalar_cases[] = {
        {GL_UNSIGNED_BYTE, (const GLubyte[]){255}, 255},
        {GL_BYTE, (const GLbyte[]){-128}, 0},
        {GL_UNSIGNED_SHORT, (const GLushort[]){65535}, 255},
        {GL_SHORT, (const GLshort[]){-32768}, 0},
        {GL_UNSIGNED_INT, (const GLuint[]){0xffffffffu}, 255},
        {GL_INT, (const GLint[]){INT32_MIN}, 0},
        {GL_FLOAT, (const GLfloat[]){1.5f}, 255}
    };
    for (const auto &c : scalar_cases) {
        tex_image2d(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RED, c.type, c.data);
        check(ctx->error == GL_NO_ERROR && ctx->texture(GL_TEXTURE_2D).levels[0].rgba[0] == c.expected,
              "all scalar types normalize and clamp into RGBA8 storage");
    }
    const GLubyte subimage_seed[] = {9, 8, 7, 6};
    for (const auto &c : scalar_cases) {
        tex_image2d(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, subimage_seed);
        tex_sub_image2d(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RED, c.type, c.data);
        const auto *pixel = ctx->texture(GL_TEXTURE_2D).levels[0].rgba;
        check(ctx->error == GL_NO_ERROR && pixel[0] == c.expected && pixel[1] == 0 &&
              pixel[2] == 0 && pixel[3] == 255,
              "all scalar types are decoded consistently by 2D subimage uploads");
    }
    const GLushort swapped[] = {0x3412};
    pixel_store_i(GL_UNPACK_SWAP_BYTES, GL_TRUE);
    tex_image2d(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RED, GL_UNSIGNED_SHORT, swapped);
    check(ctx->error == GL_NO_ERROR && ctx->texture(GL_TEXTURE_2D).levels[0].rgba[0] == 18,
          "UNPACK_SWAP_BYTES applies within 16 bit component");
    pixel_store_i(GL_UNPACK_SWAP_BYTES, GL_FALSE);

    const GLubyte rows[] = {10,20,30, 40,50,60};
    pixel_store_i(GL_UNPACK_ROW_LENGTH, 3);
    pixel_store_i(GL_UNPACK_SKIP_ROWS, 1);
    pixel_store_i(GL_UNPACK_SKIP_PIXELS, 1);
    tex_image2d(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RED, GL_UNSIGNED_BYTE, rows);
    check(ctx->error == GL_NO_ERROR && ctx->texture(GL_TEXTURE_2D).levels[0].rgba[0] == 50,
          "row length and skip rows/pixels select exact source byte");
    pixel_store_i(GL_UNPACK_ROW_LENGTH, 4);
    const GLubyte one_d[] = {7,8,9,10,11};
    tex_image1d(GL_TEXTURE_1D, 0, GL_LUMINANCE, 1, 0, GL_RED, GL_UNSIGNED_BYTE, one_d);
    check(ctx->error == GL_NO_ERROR && ctx->texture(GL_TEXTURE_1D).levels[0].rgba[0] == 8,
          "1D ignores row length and skip rows but keeps skip pixels");
    pixel_store_i(GL_UNPACK_ROW_LENGTH, 0);
    pixel_store_i(GL_UNPACK_SKIP_ROWS, 0);
    pixel_store_i(GL_UNPACK_SKIP_PIXELS, 0);

    const GLubyte overlap_pixels[] = {10,20,30,40, 50,60,70,80, 90,100,110,120};
    pixel_store_i(GL_UNPACK_ALIGNMENT, 1);
    pixel_store_i(GL_UNPACK_ROW_LENGTH, 1);
    tex_image2d(GL_TEXTURE_2D, 0, GL_RGBA, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, overlap_pixels);
    const GLubyte overlap_expected[] = {10,20,30,40, 50,60,70,80, 50,60,70,80, 90,100,110,120};
    GLubyte overlap_readback[sizeof(overlap_expected)] = {};
    pixel_store_i(GL_PACK_ALIGNMENT, 1); pixel_store_i(GL_PACK_ROW_LENGTH, 0);
    get_tex_image(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, overlap_readback);
    check(ctx->error == GL_NO_ERROR && !std::memcmp(overlap_readback, overlap_expected, sizeof(overlap_expected)),
          "2x2 RGBA image accepts row length 1 and reads overlapping P0/P1 then P1/P2 rows with tight pack");
    pixel_store_i(GL_UNPACK_ROW_LENGTH, 0);
    const GLubyte preserve_seed[64] = {
        1,2,3,4, 5,6,7,8, 9,10,11,12, 13,14,15,16, 17,18,19,20, 21,22,23,24,
        25,26,27,28, 29,30,31,32, 33,34,35,36, 37,38,39,40, 41,42,43,44,
        45,46,47,48, 49,50,51,52, 53,54,55,56, 57,58,59,60, 61,62,63,64};
    tex_image2d(GL_TEXTURE_2D, 0, GL_RGBA, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, preserve_seed);
    pixel_store_i(GL_UNPACK_ROW_LENGTH, 1);
    tex_sub_image2d(GL_TEXTURE_2D, 0, 0, 0, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, overlap_pixels);
    GLubyte sub_overlap[64] = {};
    get_tex_image(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, sub_overlap);
    const GLubyte sub_overlap_expected[64] = {
        10,20,30,40, 50,60,70,80, 9,10,11,12, 13,14,15,16,
        50,60,70,80, 90,100,110,120, 25,26,27,28, 29,30,31,32,
        33,34,35,36, 37,38,39,40, 41,42,43,44, 45,46,47,48,
        49,50,51,52, 53,54,55,56, 57,58,59,60, 61,62,63,64};
    if (ctx->error != GL_NO_ERROR || std::memcmp(sub_overlap, sub_overlap_expected, sizeof(sub_overlap))) {
        std::fprintf(stderr, "SUBIMAGE_OVERLAP actual:");
        for (size_t i = 0; i < sizeof(sub_overlap); ++i) std::fprintf(stderr, " %u", unsigned(sub_overlap[i]));
        std::fprintf(stderr, "\nexpected:");
        for (size_t i = 0; i < sizeof(sub_overlap_expected); ++i) std::fprintf(stderr, " %u", unsigned(sub_overlap_expected[i]));
        std::fprintf(stderr, "\n");
    }
    check(ctx->error == GL_NO_ERROR && !std::memcmp(sub_overlap, sub_overlap_expected, sizeof(sub_overlap)),
          "overlapping 2D subimage rows update exactly their destination texels and preserve others");
    pixel_store_i(GL_UNPACK_ROW_LENGTH, 0); pixel_store_i(GL_PACK_ALIGNMENT, 4);

    pixel_transfer_f(GL_RED_BIAS, 0.001f);
    tex_image2d(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RED, GL_FLOAT, (const GLfloat[]){0.001f});
    check(ctx->error == GL_NO_ERROR && ctx->texture(GL_TEXTURE_2D).levels[0].rgba[0] == 1,
          "float transfer keeps source precision until final quantization");
    pixel_transfer_f(GL_RED_BIAS, 0.0f);

    const GLubyte bitmap[] = {0x40};
    pixel_store_i(GL_UNPACK_SKIP_PIXELS, 1);
    const GLfloat map_r[] = {0.25f, 0.75f};
    pixel_map(GL_PIXEL_MAP_I_TO_R, 2, map_r);
    tex_image2d(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_COLOR_INDEX, GL_BITMAP, bitmap);
    check(ctx->error == GL_NO_ERROR && ctx->texture(GL_TEXTURE_2D).levels[0].rgba[0] == 191,
          "bitmap index respects skip bit and index-to-red map");
    pixel_store_i(GL_UNPACK_LSB_FIRST, GL_TRUE);
    tex_image2d(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_COLOR_INDEX, GL_BITMAP, bitmap);
    check(ctx->error == GL_NO_ERROR && ctx->texture(GL_TEXTURE_2D).levels[0].rgba[0] == 64,
          "UNPACK_LSB_FIRST reverses bitmap bit order");
    pixel_store_i(GL_UNPACK_LSB_FIRST, GL_FALSE);
    pixel_store_i(GL_UNPACK_SKIP_PIXELS, 0);
    const GLfloat bitmap_map[] = {0.0f, 1.0f};
    pixel_map(GL_PIXEL_MAP_I_TO_R, 2, bitmap_map);
    const GLubyte overlapping_bitmap[] = {0x80, 0x01, 0x80};
    pixel_store_i(GL_UNPACK_ROW_LENGTH, 1);
    tex_image2d(GL_TEXTURE_2D, 0, GL_RGBA, 16, 2, 0, GL_COLOR_INDEX, GL_BITMAP, overlapping_bitmap);
    const auto *bitmap_rgba = ctx->texture(GL_TEXTURE_2D).levels[0].rgba;
    check(ctx->error == GL_NO_ERROR && bitmap_rgba[0] == 255 && bitmap_rgba[15 * 4] == 255 &&
          bitmap_rgba[(16 + 7) * 4] == 255 && bitmap_rgba[(16 + 8) * 4] == 255 &&
          bitmap_rgba[4] == 0 && bitmap_rgba[(16 + 6) * 4] == 0,
          "COLOR_INDEX bitmap width 16 row length 1 validates 3-byte overlapping bit spans and maps row bits");
    pixel_store_i(GL_UNPACK_ROW_LENGTH, 0);
    const GLfloat index_red[] = {0.0f, 0.25f, 0.5f, 0.75f};
    pixel_map(GL_PIXEL_MAP_I_TO_R, 4, index_red);
    pixel_transfer_i(GL_INDEX_SHIFT, 1);
    const GLubyte index_byte[] = {1};
    tex_image2d(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_COLOR_INDEX, GL_UNSIGNED_BYTE, index_byte);
    check(ctx->error == GL_NO_ERROR && ctx->texture(GL_TEXTURE_2D).levels[0].rgba[0] == 128,
          "color-index byte applies index shift before map lookup");
    pixel_transfer_i(GL_INDEX_SHIFT, 0);
    const GLuint index_uint[] = {3};
    tex_image2d(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_COLOR_INDEX, GL_UNSIGNED_INT, index_uint);
    check(ctx->error == GL_NO_ERROR && ctx->texture(GL_TEXTURE_2D).levels[0].rgba[0] == 191,
          "32-bit color-index upload maps an unsigned index without component normalization");
    const GLfloat index_float[] = {2.6f};
    tex_image2d(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_COLOR_INDEX, GL_FLOAT, index_float);
    check(ctx->error == GL_NO_ERROR && ctx->texture(GL_TEXTURE_2D).levels[0].rgba[0] == 191,
          "float color-index input rounds to integer before map lookup");
    const GLfloat negative_index_float[] = {-1.0f};
    tex_image2d(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_COLOR_INDEX, GL_FLOAT,
                negative_index_float);
    check(ctx->error == GL_NO_ERROR && ctx->texture(GL_TEXTURE_2D).levels[0].rgba[0] == 191,
          "negative GL_FLOAT color index -1 wraps through four-entry map as entry 3");
    const GLbyte negative_byte_index[] = {-1};
    const GLshort negative_short_index[] = {-1};
    const GLint negative_int_index[] = {-1};
    tex_image2d(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_COLOR_INDEX, GL_BYTE, negative_byte_index);
    check(ctx->error == GL_NO_ERROR && ctx->texture(GL_TEXTURE_2D).levels[0].rgba[0] == 191,
          "negative GL_BYTE color index matches float -1 map address");
    tex_image2d(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_COLOR_INDEX, GL_SHORT, negative_short_index);
    check(ctx->error == GL_NO_ERROR && ctx->texture(GL_TEXTURE_2D).levels[0].rgba[0] == 191,
          "negative GL_SHORT color index matches float -1 map address");
    tex_image2d(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_COLOR_INDEX, GL_INT, negative_int_index);
    check(ctx->error == GL_NO_ERROR && ctx->texture(GL_TEXTURE_2D).levels[0].rgba[0] == 191,
          "negative GL_INT color index matches float -1 map address");
    const GLfloat fractional_shift_index[] = {1.375f};
    pixel_transfer_i(GL_INDEX_SHIFT, 1);
    pixel_transfer_i(GL_INDEX_OFFSET, 0);
    tex_image2d(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_COLOR_INDEX, GL_FLOAT,
                fractional_shift_index);
    check(ctx->error == GL_NO_ERROR && ctx->texture(GL_TEXTURE_2D).levels[0].rgba[0] == 191,
          "exact binary fraction is shifted before final nearest-integer map lookup");
    const GLfloat shifted_offset_index[] = {-1.0f};
    pixel_transfer_i(GL_INDEX_OFFSET, 1);
    tex_image2d(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_COLOR_INDEX, GL_FLOAT,
                shifted_offset_index);
    check(ctx->error == GL_NO_ERROR && ctx->texture(GL_TEXTURE_2D).levels[0].rgba[0] == 191,
          "negative float shift is applied before signed index offset");
    pixel_transfer_i(GL_INDEX_SHIFT, 0);
    pixel_transfer_i(GL_INDEX_OFFSET, 0);
    tex_sub_image2d(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_COLOR_INDEX, GL_FLOAT,
                    negative_index_float);
    check(ctx->error == GL_NO_ERROR && ctx->texture(GL_TEXTURE_2D).levels[0].rgba[0] == 191,
          "2D TexSubImage maps negative float index -1 to entry 3");

    const GLubyte replacement[] = {255, 0, 0, 255};
    tex_sub_image2d(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, replacement);
    check(ctx->error == GL_NO_ERROR && ctx->texture(GL_TEXTURE_2D).levels[0].rgba[0] == 255,
          "typed subimage updates existing resource storage");

    const GLubyte invalid_before[] = {255, 0, 0, 255};
    GLubyte invalid_data[] = {0, 0, 0, 255};
    tex_image2d(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_BYTE, invalid_data);
    check(ctx->error == GL_INVALID_ENUM && !std::memcmp(ctx->texture(GL_TEXTURE_2D).levels[0].rgba, invalid_before, 4),
          "depth input format rejects without texture mutation");
    clear_error();
    tex_image2d(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_DOUBLE, rgba);
    check(ctx->error == GL_INVALID_ENUM && !std::memcmp(ctx->texture(GL_TEXTURE_2D).levels[0].rgba, invalid_before, 4),
          "unsupported source type rejects without mutation");
    clear_error();
    tex_image2d(GL_TEXTURE_2D, 0, 0x7fffffff, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, invalid_data);
    check(ctx->error == GL_INVALID_VALUE && !std::memcmp(ctx->texture(GL_TEXTURE_2D).levels[0].rgba, invalid_before, 4),
          "invalid internal format rejects without texture mutation");
    clear_error();
    tex_image2d(GL_PROXY_TEXTURE_2D, 0, GL_RGBA, max_texture_size * 2,
                max_texture_size * 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, invalid_data);
    GLint proxy_width = -1;
    get_tex_level_parameter(GL_PROXY_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &proxy_width);
    check(ctx->error == GL_NO_ERROR && proxy_width == 0 &&
          !std::memcmp(ctx->texture(GL_TEXTURE_2D).levels[0].rgba, invalid_before, 4),
          "unsupported proxy extent reports zero dimensions without error or bound texture mutation");

    const GLuint list = 7;
    GLubyte owned[] = {1};
    new_list(list, GL_COMPILE);
    tex_image2d(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RED, GL_UNSIGNED_BYTE, owned);
    end_list();
    owned[0] = 255;
    pixel_transfer_f(GL_RED_BIAS, 0.001f);
    call_list(list);
    check(ctx->error == GL_NO_ERROR && ctx->texture(GL_TEXTURE_2D).levels[0].rgba[0] == 1,
          "list owns source at compile time and uses execution-time pixel transfer");
    pixel_transfer_f(GL_RED_BIAS, 0.0f);
    GLfloat owned_float[] = {0.001f};
    new_list(list + 1, GL_COMPILE);
    tex_image2d(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RED, GL_FLOAT, owned_float);
    end_list();
    owned_float[0] = 0.9f;
    pixel_transfer_f(GL_RED_BIAS, 0.001f);
    call_list(list + 1);
    check(ctx->error == GL_NO_ERROR && ctx->texture(GL_TEXTURE_2D).levels[0].rgba[0] == 1,
          "display list owns decoded float precision and applies transfer at execution time");
    pixel_transfer_f(GL_RED_BIAS, 0.0f);
    GLuint owned_index[] = {3};
    new_list(list + 2, GL_COMPILE);
    tex_image2d(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_COLOR_INDEX, GL_UNSIGNED_INT, owned_index);
    end_list();
    owned_index[0] = 0;
    call_list(list + 2);
    check(ctx->error == GL_NO_ERROR && ctx->texture(GL_TEXTURE_2D).levels[0].rgba[0] == 191,
          "display list retains the full color-index source kind and applies execution-time index mapping");
    tex_parameter_i(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    tex_parameter_i(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    bind_texture(GL_TEXTURE_1D, 5);
    const GLfloat negative_1d_indices[] = {-1.0f, 0.0f};
    tex_image1d(GL_TEXTURE_1D, 0, GL_RGBA, 2, 0, GL_COLOR_INDEX, GL_FLOAT,
                negative_1d_indices);
    check(ctx->error == GL_NO_ERROR && ctx->texture(GL_TEXTURE_1D).levels[0].rgba[0] == 191,
          "1D TexImage maps negative float index -1 to entry 3");
    tex_sub_image1d(GL_TEXTURE_1D, 0, 1, 1, GL_COLOR_INDEX, GL_FLOAT,
                    negative_index_float);
    check(ctx->error == GL_NO_ERROR && ctx->texture(GL_TEXTURE_1D).levels[0].rgba[4] == 191,
          "1D TexSubImage maps negative float index -1 to entry 3");
    const GLuint negative_lists[] = {list + 3, list + 4, list + 5, list + 6};
    GLfloat list_negative_float[] = {-1.0f};
    new_list(negative_lists[0], GL_COMPILE);
    tex_image1d(GL_TEXTURE_1D, 0, GL_RGBA, 1, 0, GL_COLOR_INDEX, GL_FLOAT,
                list_negative_float);
    end_list();
    list_negative_float[0] = 3.0f;
    call_list(negative_lists[0]);
    check(ctx->error == GL_NO_ERROR && ctx->texture(GL_TEXTURE_1D).levels[0].rgba[0] == 191,
          "1D TexImage display list owns negative float index bytes");
    const GLubyte clear_1d[] = {0,0,0,0};
    tex_image1d(GL_TEXTURE_1D, 0, GL_RGBA, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, clear_1d);
    list_negative_float[0] = -1.0f;
    new_list(negative_lists[1], GL_COMPILE);
    tex_sub_image1d(GL_TEXTURE_1D, 0, 0, 1, GL_COLOR_INDEX, GL_FLOAT,
                    list_negative_float);
    end_list();
    list_negative_float[0] = 2.0f;
    pixel_transfer_i(GL_INDEX_SHIFT, 1);
    call_list(negative_lists[1]);
    check(ctx->error == GL_NO_ERROR && ctx->texture(GL_TEXTURE_1D).levels[0].rgba[0] == 128,
          "1D TexSubImage display list owns float source and applies execution-time shift");
    pixel_transfer_i(GL_INDEX_SHIFT, 0);
    const GLfloat clear_2d[] = {0.0f,0.0f,0.0f,1.0f};
    tex_image2d(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_FLOAT, clear_2d);
    list_negative_float[0] = -1.0f;
    new_list(negative_lists[2], GL_COMPILE);
    tex_image2d(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_COLOR_INDEX, GL_FLOAT,
                list_negative_float);
    end_list();
    list_negative_float[0] = 1.0f;
    call_list(negative_lists[2]);
    check(ctx->error == GL_NO_ERROR && ctx->texture(GL_TEXTURE_2D).levels[0].rgba[0] == 191,
          "2D TexImage display list owns negative float index bytes");
    tex_image2d(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_FLOAT, clear_2d);
    list_negative_float[0] = -1.0f;
    new_list(negative_lists[3], GL_COMPILE);
    tex_sub_image2d(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_COLOR_INDEX, GL_FLOAT,
                    list_negative_float);
    end_list();
    list_negative_float[0] = 2.0f;
    call_list(negative_lists[3]);
    check(ctx->error == GL_NO_ERROR && ctx->texture(GL_TEXTURE_2D).levels[0].rgba[0] == 191,
          "2D TexSubImage display list owns negative float index bytes");
    const GLfloat typed_1d[] = {0.25f, 0.5f, 0.75f};
    tex_image1d(GL_TEXTURE_1D, 0, GL_RGB, 1, 0, GL_RGB, GL_FLOAT, typed_1d);
    check(ctx->error == GL_NO_ERROR, "typed float 1D texture upload reaches production storage");
    tex_parameter_i(GL_TEXTURE_1D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    tex_parameter_i(GL_TEXTURE_1D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    const BYTE rendered_1d_expected[4] = {64,128,191,255};
    logic_op(GL_NOOP); set_capability<true>(GL_COLOR_LOGIC_OP);
    set_capability<true>(GL_TEXTURE_1D); set_capability<false>(GL_TEXTURE_2D);
    if (!std::getenv("OSVGPU_SKIP_UPLOAD_WARP_PIXEL"))
        render_uploaded_texture(ctx, GL_TEXTURE_1D, rendered_1d_expected);
    tex_image1d(GL_TEXTURE_1D, 0, GL_RGBA, 1, 0, GL_COLOR_INDEX, GL_FLOAT,
                negative_index_float);
    const BYTE negative_rendered_expected[4] = {191,0,0,0};
    if (!std::getenv("OSVGPU_SKIP_UPLOAD_WARP_PIXEL"))
        render_uploaded_texture(ctx, GL_TEXTURE_1D, negative_rendered_expected);
    set_capability<false>(GL_TEXTURE_1D);
    set_capability<true>(GL_TEXTURE_2D);
    tex_image2d(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_COLOR_INDEX, GL_FLOAT,
                negative_index_float);
    if (!std::getenv("OSVGPU_SKIP_UPLOAD_WARP_PIXEL"))
        render_uploaded_texture(ctx, GL_TEXTURE_2D, negative_rendered_expected);
    set_capability<false>(GL_COLOR_LOGIC_OP);

    std::puts("UPLOAD_FIXTURE_BEFORE_CONTEXT_CLEANUP"); std::fflush(stdout);
    current = nullptr;
    delete ctx;
    std::puts("UPLOAD_FIXTURE_AFTER_CONTEXT_CLEANUP"); std::fflush(stdout);
    drawable.release_device_storage();
    std::puts(std::getenv("OSVGPU_SKIP_UPLOAD_WARP_PIXEL") ?
        "PASS texture upload type/format CPU oracles (WARP pixel subfixture explicitly skipped)" :
        "PASS texture upload type/format CPU oracles and actual 1D/2D WARP resource pixels");
}
