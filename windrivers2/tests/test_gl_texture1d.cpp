#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "../src/um/osvgpu_gl_icd.cpp"

static void check(bool ok, const char *why)
{
    if (!ok) {
        std::fprintf(stderr, "FAIL %s GL=0x%x\n", why,
                     current ? static_cast<unsigned>(current->error) : 0);
        std::exit(1);
    }
}

static void check_warp_sample(Context *ctx, GLenum expected_target, BYTE red, BYTE green)
{
    ID3D11ShaderResourceView *srv = nullptr;
    ID3D11SamplerState *sampler = nullptr;
    GLenum storage = GL_NONE;
    GLenum selected_target = GL_NONE;
    const HRESULT sample_hr = ctx->acquire_texture(&srv, &sampler, storage, selected_target);
    if (FAILED(sample_hr) || !srv || !sampler)
        std::fprintf(stderr, "ACQUIRE hr=0x%08lx target=0x%x selected=0x%x srv=%p sampler=%p level=%p\n",
                     static_cast<unsigned long>(sample_hr), static_cast<unsigned>(expected_target),
                     static_cast<unsigned>(selected_target), static_cast<void *>(srv),
                     static_cast<void *>(sampler), static_cast<void *>(ctx->texture(expected_target).levels[0].rgba));
    check(SUCCEEDED(sample_hr) && srv && sampler,
          "ICD selected enabled texture and exposed its sample view");
    check(selected_target == expected_target, "ICD selected the enabled texture dimensionality");
    check((expected_target == GL_TEXTURE_1D && storage == GL_RGBA) ||
          (expected_target == GL_TEXTURE_2D && storage == GL_RGBA),
          "selected texture storage format");

    static const char shader_1d[] =
        "struct O { float4 p:SV_Position; float2 uv:TEXCOORD0; };"
        "O vs(uint id:SV_VertexID) { O o;"
        " float2 p[3]={float2(-1,-1),float2(-1,3),float2(3,-1)};"
        " o.p=float4(p[id],0,1); o.uv=float2(0.125,0.875); return o; }"
        "Texture1D image:register(t0); SamplerState samp:register(s0);"
        "float4 ps(O i):SV_Target { return image.Sample(samp,i.uv.x); }";
    static const char shader_2d[] =
        "struct O { float4 p:SV_Position; float2 uv:TEXCOORD0; };"
        "O vs(uint id:SV_VertexID) { O o;"
        " float2 p[3]={float2(-1,-1),float2(-1,3),float2(3,-1)};"
        " o.p=float4(p[id],0,1); o.uv=float2(0.125,0.125); return o; }"
        "Texture2D image:register(t0); SamplerState samp:register(s0);"
        "float4 ps(O i):SV_Target { return image.Sample(samp,i.uv); }";
    const char *shader = expected_target == GL_TEXTURE_1D ? shader_1d : shader_2d;
    ID3DBlob *vs_blob = nullptr, *ps_blob = nullptr, *vs_errors = nullptr, *ps_errors = nullptr;
    const HRESULT vs_hr = D3DCompile(shader, strlen(shader), nullptr, nullptr, nullptr,
                                     "vs", "vs_4_0", 0, 0, &vs_blob, &vs_errors);
    const HRESULT ps_hr = D3DCompile(shader, strlen(shader), nullptr, nullptr, nullptr,
                                     "ps", "ps_4_0", 0, 0, &ps_blob, &ps_errors);
    if (FAILED(vs_hr) || FAILED(ps_hr)) {
        if (vs_errors) std::fprintf(stderr, "VS_SHADER: %.*s\n", static_cast<int>(vs_errors->GetBufferSize()),
                                    static_cast<const char *>(vs_errors->GetBufferPointer()));
        if (ps_errors) std::fprintf(stderr, "PS_SHADER: %.*s\n", static_cast<int>(ps_errors->GetBufferSize()),
                                    static_cast<const char *>(ps_errors->GetBufferPointer()));
    }
    if (vs_errors) vs_errors->Release();
    if (ps_errors) ps_errors->Release();
    check(SUCCEEDED(vs_hr) && SUCCEEDED(ps_hr), "compile WARP sample shaders");
    ID3D11VertexShader *vs = nullptr;
    ID3D11PixelShader *ps = nullptr;
    check(SUCCEEDED(ctx->drawable->device->CreateVertexShader(vs_blob->GetBufferPointer(),
              vs_blob->GetBufferSize(), nullptr, &vs)) &&
          SUCCEEDED(ctx->drawable->device->CreatePixelShader(ps_blob->GetBufferPointer(),
              ps_blob->GetBufferSize(), nullptr, &ps)), "create WARP sample shaders");
    vs_blob->Release(); ps_blob->Release();

    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = desc.Height = desc.MipLevels = desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    ID3D11Texture2D *target = nullptr;
    ID3D11RenderTargetView *rtv = nullptr;
    check(SUCCEEDED(ctx->drawable->device->CreateTexture2D(&desc, nullptr, &target)) &&
          SUCCEEDED(ctx->drawable->device->CreateRenderTargetView(target, nullptr, &rtv)),
          "create WARP render target");
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D *staging = nullptr;
    check(SUCCEEDED(ctx->drawable->device->CreateTexture2D(&desc, nullptr, &staging)),
          "create WARP pixel readback");
    auto *immediate = ctx->drawable->immediate;
    D3D11_VIEWPORT viewport = {0,0,1,1,0,1};
    immediate->OMSetRenderTargets(1, &rtv, nullptr);
    immediate->RSSetViewports(1, &viewport);
    immediate->VSSetShader(vs, nullptr, 0);
    immediate->PSSetShader(ps, nullptr, 0);
    immediate->PSSetShaderResources(0, 1, &srv);
    immediate->PSSetSamplers(0, 1, &sampler);
    immediate->IASetInputLayout(nullptr);
    immediate->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    immediate->Draw(3, 0);
    immediate->CopyResource(staging, target);
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    check(SUCCEEDED(immediate->Map(staging, 0, D3D11_MAP_READ, 0, &mapped)),
          "map WARP pixel readback");
    const auto *pixel = static_cast<const BYTE *>(mapped.pData);
    check(pixel[0] == red && pixel[1] == green && pixel[3] == 255,
          "rendered WARP pixel matches selected 1D/2D object");
    immediate->Unmap(staging, 0);
    ID3D11ShaderResourceView *null_srv = nullptr;
    immediate->PSSetShaderResources(0, 1, &null_srv);
    vs->Release(); ps->Release(); rtv->Release(); target->Release(); staging->Release();
}

static GLint level(GLenum target, GLenum name)
{
    GLint value = -99;
    get_tex_level_parameter(target, 0, name, &value);
    return value;
}

int main()
{
    static_assert(OSVGPU_GL_TEX_IMAGE1D == 182, "Windows ICD TexImage1D ABI");
    static_assert(OSVGPU_GL_TEX_IMAGE2D == 183, "Windows ICD TexImage2D ABI");
    static_assert(OSVGPU_GL_TEX_SUB_IMAGE1D == 332, "Windows ICD TexSubImage1D ABI");
    static_assert(OSVGPU_GL_TEX_SUB_IMAGE2D == 333, "Windows ICD TexSubImage2D ABI");

    Drawable drawable(nullptr, reinterpret_cast<HANDLE>(uintptr_t(1)));
    const HRESULT warp_hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
        nullptr, 0, D3D11_SDK_VERSION, &drawable.device, nullptr, &drawable.immediate);
    const bool warp_available = SUCCEEDED(warp_hr);
    check(warp_available, "required WARP sampling device; no skipped pixel qualification");
    auto *ctx = new Context(nullptr, 1);
    ctx->list_space = new ListSpace;
    ctx->drawable = &drawable;
    current = ctx;
    auto &table = dispatch();
    check(table.slots[OSVGPU_GL_TEX_IMAGE1D] != nullptr &&
          table.slots[OSVGPU_GL_TEX_SUB_IMAGE1D] != nullptr,
          "literal 1D ABI slots are dispatched");

    bind_texture(GL_TEXTURE_1D, 7);
    check(ctx->error == GL_NO_ERROR, "bind 1D object");
    bind_texture(GL_TEXTURE_2D, 7);
    check(ctx->error == GL_INVALID_OPERATION && ctx->texture(GL_TEXTURE_1D).name == 7 &&
          ctx->texture(GL_TEXTURE_2D).name == 0, "first-bind target identity rejects 2D alias without mutation");
    ctx->error = GL_NO_ERROR;
    bind_texture(GL_TEXTURE_2D, 8);
    GLint binding = -1;
    get_state(GL_TEXTURE_BINDING_1D, &binding);
    check(binding == 7, "1D binding query returns independent object name");
    get_state(GL_TEXTURE_BINDING_2D, &binding);
    check(binding == 8, "2D binding query remains independent");

    tex_parameter_i(GL_TEXTURE_1D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    tex_parameter_i(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    tex_parameter_i(GL_TEXTURE_1D, GL_TEXTURE_WRAP_T, GL_CLAMP);
    check(ctx->error == GL_NO_ERROR, "independent parameters and 1D WRAP_T acceptance");
    GLint parameter = 0;
    get_tex_parameter_iv(GL_TEXTURE_1D, GL_TEXTURE_MIN_FILTER, &parameter);
    check(parameter == GL_NEAREST, "1D minification query");
    get_tex_parameter_iv(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, &parameter);
    check(parameter == GL_LINEAR, "2D minification query remains independent");
    parameter = 0;
    get_tex_parameter_iv(GL_TEXTURE_1D, GL_TEXTURE_WRAP_T, &parameter);
    check(parameter == GL_CLAMP && ctx->error == GL_NO_ERROR, "1D wrap T query");
    get_tex_parameter_iv(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, &parameter);
    check(parameter == GL_REPEAT, "2D wrap T state is independent");

    const GLubyte red1d[] = {255,0,0,255, 200,0,0,255, 150,0,0,255, 100,0,0,255};
    const GLubyte green2d[] = {0,255,0,255, 0,200,0,255,
                               0,150,0,255, 0,100,0,255};
    pixel_store_i(GL_UNPACK_ALIGNMENT, 1);
    pixel_store_i(GL_UNPACK_SKIP_ROWS, 3); // Ignored by the 1D pixel path.
    tex_image1d(GL_TEXTURE_1D, 0, GL_RGBA, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, red1d);
    check(ctx->error == GL_NO_ERROR, "1D upload");
    pixel_store_i(GL_UNPACK_SKIP_ROWS, 0);
    tex_image2d(GL_TEXTURE_2D, 0, GL_RGBA, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, green2d);
    check(ctx->error == GL_NO_ERROR, "independent 2D upload");
    check(level(GL_TEXTURE_1D, GL_TEXTURE_WIDTH) == 4 &&
          level(GL_TEXTURE_1D, GL_TEXTURE_HEIGHT) == 1, "1D level extent");
    check(level(GL_TEXTURE_2D, GL_TEXTURE_WIDTH) == 2 &&
          level(GL_TEXTURE_2D, GL_TEXTURE_HEIGHT) == 2, "2D level extent preserved");
    const GLubyte proxy[] = {1,2,3,4};
    tex_image1d(GL_PROXY_TEXTURE_1D, 0, GL_RGBA, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, proxy);
    check(ctx->error == GL_NO_ERROR && level(GL_PROXY_TEXTURE_1D, GL_TEXTURE_WIDTH) == 8 &&
          level(GL_TEXTURE_1D, GL_TEXTURE_WIDTH) == 4,
          "proxy 1D level metadata remains separate from bound texture");

    GLubyte got1d[16] = {}, got2d[16] = {};
    get_tex_image(GL_TEXTURE_1D, 0, GL_RGBA, GL_UNSIGNED_BYTE, got1d);
    check(ctx->error == GL_NO_ERROR && !std::memcmp(got1d, red1d, sizeof(red1d)),
          "1D GetTexImage selects red 1D object and ignores row skips");
    get_tex_image(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, got2d);
    check(ctx->error == GL_NO_ERROR && !std::memcmp(got2d, green2d, sizeof(green2d)),
          "2D GetTexImage remains green and independent");

    const GLubyte blue[] = {0,0,255,255};
    tex_sub_image1d(GL_TEXTURE_1D, 0, 2, 1, GL_RGBA, GL_UNSIGNED_BYTE, blue);
    check(ctx->error == GL_NO_ERROR, "1D subimage upload");
    get_tex_image(GL_TEXTURE_1D, 0, GL_RGBA, GL_UNSIGNED_BYTE, got1d);
    check(got1d[8] == 0 && got1d[9] == 0 && got1d[10] == 255 && got1d[11] == 255,
          "1D subimage mutates only addressed texel");
    const GLubyte luminance_alpha[] = {37,123};
    tex_sub_image1d(GL_TEXTURE_1D, 0, 1, 1, GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE, luminance_alpha);
    get_tex_image(GL_TEXTURE_1D, 0, GL_RGBA, GL_UNSIGNED_BYTE, got1d);
    check(got1d[4] == 37 && got1d[5] == 37 && got1d[6] == 37 && got1d[7] == 123,
          "1D luminance-alpha subimage conversion");
    get_tex_image(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, got2d);
    check(!std::memcmp(got2d, green2d, sizeof(green2d)), "1D subimage leaves 2D object unchanged");
    const GLubyte alpha_source[] = {77};
    tex_image1d(GL_TEXTURE_1D, 1, GL_RGBA, 1, 0, GL_ALPHA, GL_UNSIGNED_BYTE, alpha_source);
    GLubyte alpha_result[4] = {};
    get_tex_image(GL_TEXTURE_1D, 1, GL_RGBA, GL_UNSIGNED_BYTE, alpha_result);
    check(ctx->error == GL_NO_ERROR && alpha_result[0] == 0 && alpha_result[1] == 0 &&
          alpha_result[2] == 0 && alpha_result[3] == 77,
          "1D alpha source format is accepted and converted");
    const GLubyte luminance_alpha_image[] = {43, 91};
    tex_image1d(GL_TEXTURE_1D, 2, GL_RGBA, 1, 0, GL_LUMINANCE_ALPHA,
                GL_UNSIGNED_BYTE, luminance_alpha_image);
    get_tex_image(GL_TEXTURE_1D, 2, GL_RGBA, GL_UNSIGNED_BYTE, alpha_result);
    check(ctx->error == GL_NO_ERROR && alpha_result[0] == 43 && alpha_result[1] == 43 &&
          alpha_result[2] == 43 && alpha_result[3] == 91,
          "1D luminance-alpha source format is accepted and converted");
    const GLubyte untouched1d[16] = {255,0,0,255, 37,37,37,123, 0,0,255,255, 100,0,0,255};
    tex_sub_image1d(GL_TEXTURE_2D, 0, 0, 1, GL_RGBA, GL_UNSIGNED_BYTE, blue);
    check(ctx->error == GL_INVALID_ENUM, "wrong target rejected for 1D update");
    ctx->error = GL_NO_ERROR;
    get_tex_image(GL_TEXTURE_1D, 0, GL_RGBA, GL_UNSIGNED_BYTE, got1d);
    check(!std::memcmp(got1d, untouched1d, sizeof(untouched1d)), "invalid 1D call preserves source bytes");

    tex_parameter_i(GL_TEXTURE_1D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    tex_parameter_i(GL_TEXTURE_1D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    tex_parameter_i(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    tex_parameter_i(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    ctx->texture_1d_enabled = true;
    ctx->texture_enabled = false;
    if (warp_available) {
        check_warp_sample(ctx, GL_TEXTURE_1D, 255, 0);
        ctx->texture_enabled = true; // The existing GL 1.1 2D path takes precedence when both are enabled.
        check_warp_sample(ctx, GL_TEXTURE_2D, 0, 255);
        ctx->texture_enabled = false;
    } else {
        std::puts("WARP_PIXEL_TEST_SKIPPED: Wine D3D11CreateDevice(WARP) unavailable");
    }

    new_list(52, GL_COMPILE);
    tex_parameter_i(GL_TEXTURE_1D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
    end_list();
    get_tex_parameter_iv(GL_TEXTURE_1D, GL_TEXTURE_MIN_FILTER, &parameter);
    check(parameter == GL_LINEAR, "1D parameter list is deferred");
    call_list(52);
    get_tex_parameter_iv(GL_TEXTURE_1D, GL_TEXTURE_MIN_FILTER, &parameter);
    check(parameter == GL_NEAREST_MIPMAP_NEAREST, "1D parameter list targets its own object");
    get_tex_parameter_iv(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, &parameter);
    check(parameter == GL_LINEAR, "1D parameter list leaves 2D object unchanged");
    tex_parameter_i(GL_TEXTURE_1D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);

    const GLubyte listed[] = {255, 32, 16, 255, 192, 32, 16, 255};
    new_list(51, GL_COMPILE);
    bind_texture(GL_TEXTURE_1D, 31);
    tex_image1d(GL_TEXTURE_1D, 0, GL_RGBA, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, listed);
    end_list();
    check(ctx->error == GL_NO_ERROR && ctx->texture(GL_TEXTURE_1D).name == 7,
          "GL_COMPILE defers binding and 1D upload");
    call_list(51);
    check(ctx->error == GL_NO_ERROR && ctx->texture(GL_TEXTURE_1D).name == 31,
          "display list replays 1D target binding");
    get_tex_image(GL_TEXTURE_1D, 0, GL_RGBA, GL_UNSIGNED_BYTE, got1d);
    check(!std::memcmp(got1d, listed, sizeof(listed)), "display-list upload owns and replays source bytes");
    check(ctx->texture(GL_TEXTURE_2D).name == 8, "display-list 1D binding preserves 2D binding");

    set_capability<true>(GL_TEXTURE_1D);
    push_attrib(GL_ENABLE_BIT);
    set_capability<false>(GL_TEXTURE_1D);
    check(!ctx->texture_1d_enabled, "1D enable changed");
    pop_attrib();
    check(ctx->texture_1d_enabled, "GL_ENABLE_BIT restores 1D enable independently");

    const GLint untouched = 777;
    parameter = untouched;
    get_tex_parameter_iv(GL_PROXY_TEXTURE_1D, GL_TEXTURE_MIN_FILTER, &parameter);
    check(ctx->error == GL_INVALID_ENUM && parameter == untouched,
          "invalid target preserves query output");
    ctx->error = GL_NO_ERROR;

    current = nullptr;
    delete ctx;
    drawable.release_device_storage();
    std::puts(warp_available ?
        "PASS GL 1.1 Texture1D ABI, identity, independent storage/parameters, uploads, queries, lists, enable restore, and WARP-rendered red-1D/green-2D pixels" :
        "PASS GL 1.1 Texture1D ABI, identity, independent storage/parameters, uploads, queries, lists, and enable restore; WARP pixel portion unavailable");
}
