/* SPDX-License-Identifier: MIT */
/* Stand-in DDI callbacks capture the real user-mode packet and feed the same
 * C997 encoder used by the miniport. GPU program uploads are accepted into
 * CPU backing allocations. No hardware commands leave the fixture. */
#include "../src/um/osvgpu_umd_stub.c"
#include <d3dcompiler.h>
#include <d3d11shader.h>
#include <stdio.h>
#include <stdlib.h>
#include "sunshine_ddi_fixture.h"

struct allocation {
    osvgpu_umd_resource_desc desc;
    void *pixels;
};
struct fixture {
    osvgpu_umd_device device;
    osvgpu_umd_adapter adapter;
    D3D11DDI_DEVICEFUNCS table;
    D3DDDI_DEVICECALLBACKS callbacks;
    struct allocation allocations[24];
    unsigned used, submitted;
    D3DDDI_ALLOCATIONLIST refs[OSVGPU_DRAW_MAX_ALLOCATIONS];
    union {
        struct osvgpu_wddm_viewport_draw viewport;
        struct osvgpu_wddm_textured_draw textured;
    } command;
    const struct sunshine_ddi_case *test;
    struct sunshine_ddi_result *result;
};
static struct fixture *active;

static HRESULT APIENTRY allocate_cb(HANDLE handle, D3DDDICB_ALLOCATE *args)
{
    (void)handle;
    if (args->NumAllocations != 1 || active->used == ARRAYSIZE(active->allocations))
        return E_FAIL;
    D3DDDI_ALLOCATIONINFO2 *info = args->pAllocationInfo2;
    if (!info->pPrivateDriverData || !info->pSystemMem ||
        info->PrivateDriverDataSize != sizeof(osvgpu_umd_resource_desc))
        return E_INVALIDARG;
    struct allocation *a = &active->allocations[active->used++];
    memcpy(&a->desc, info->pPrivateDriverData, sizeof(a->desc));
    a->pixels = (void *)info->pSystemMem;
    info->hAllocation = active->used;
    return S_OK;
}

static HRESULT APIENTRY deallocate_cb(HANDLE handle, const D3DDDICB_DEALLOCATE *args)
{ (void)handle; (void)args; return S_OK; }

static HRESULT APIENTRY resident_cb(HANDLE handle, D3DDDI_MAKERESIDENT *args)
{ (void)handle; args->PagingFenceValue = 0; return S_OK; }

static HRESULT APIENTRY lock_cb(HANDLE handle, D3DDDICB_LOCK *args)
{
    (void)handle;
    if (!args->hAllocation || args->hAllocation > active->used) return E_INVALIDARG;
    args->pData = active->allocations[args->hAllocation - 1].pixels;
    return S_OK;
}

static HRESULT APIENTRY unlock_cb(HANDLE handle, const D3DDDICB_UNLOCK *args)
{ (void)handle; (void)args; return S_OK; }

static void APIENTRY error_cb(D3D10DDI_HRTCORELAYER handle, HRESULT hr)
{ (void)handle; active->device.last_error = hr; }

static struct osvgpu_draw_allocation describe(unsigned handle)
{
    const osvgpu_umd_resource_desc *d = &active->allocations[handle - 1].desc;
    return (struct osvgpu_draw_allocation){
        UINT64_C(0x1000000) * handle, d->allocation_bytes, d->flags,
        d->width, d->height, d->pitch, d->format,
    };
}

static HRESULT APIENTRY capture_draw(HANDLE handle, D3DDDICB_RENDER *args)
{
    (void)handle;
    struct fixture *f = active;
    const struct sunshine_ddi_case *t = f->test;
    struct sunshine_ddi_result *r = f->result;
    const struct osvgpu_wddm_textured_draw *p = &f->command.textured;
    const struct osvgpu_wddm_draw *d = &p->draw;
    if (args->CommandLength != (t->planes == 3 ? sizeof(f->command.viewport) : sizeof(*p)) ||
        d->size != args->CommandLength || d->operation != OSVGPU_WDDM_COMMAND_TEXTURED_DRAW ||
        args->NumAllocations > ARRAYSIZE(f->refs) || d->target >= args->NumAllocations ||
        d->width * (t->format == 49 || t->format == 35 ? 2 : 1) != t->width ||
        d->height * (t->format == 49 || t->format == 35 ? 2 : 1) != t->height ||
        d->format != t->format || d->topology != 4 || d->count != 3 * t->planes ||
        d->first || d->instances != 1 || d->first_instance ||
        d->blend.enable != (t->blend != 0) || d->blend.write_mask != 15 ||
        p->textures.srv_mask[1][0] != 1 || p->textures.sampler_mask[1] != 1)
        return E_FAIL;
    struct osvgpu_draw_allocation views[OSVGPU_DRAW_MAX_ALLOCATIONS] = {0};
    for (unsigned i = 0; i < args->NumAllocations; ++i) {
        const unsigned id = f->refs[i].hAllocation;
        if (!id || id > f->used || f->refs[i].WriteOperation != (i == d->target))
            return E_FAIL;
        views[i] = describe(id);
    }
    const unsigned source = p->textures.allocations[1][0];
    if (source >= args->NumAllocations || views[source].format != t->input_format ||
        views[source].width != t->input_width || views[source].height != t->input_width)
        return E_FAIL;
    const struct allocation *image = &f->allocations[f->refs[source].hAllocation - 1];
    if (image->desc.flags || image->desc.pitch < t->input_pitch) return E_FAIL;
    for (unsigned y = 0; y < t->input_width; ++y)
        if (memcmp((const uint8_t *)image->pixels + (size_t)y * image->desc.pitch,
                   (const uint8_t *)t->input + (size_t)y * t->input_pitch, t->input_pitch))
            return E_FAIL;

    const struct osvgpu_texture_sampler *sampler = &p->textures.samplers[1][0];
    if (!sampler->min_linear || !sampler->mag_linear || sampler->address_u != 3 ||
        sampler->address_v != 3 || sampler->mip_filter != 1)
        return E_FAIL;
    if (t->blend && (d->blend.color_op != D3D10_DDI_BLEND_OP_ADD ||
        d->blend.alpha_op != D3D10_DDI_BLEND_OP_ADD ||
        d->blend.alpha_src != D3D10_DDI_BLEND_ZERO || d->blend.alpha_dst != D3D10_DDI_BLEND_ZERO ||
        d->blend.color_src != (t->blend == 1 ? D3D10_DDI_BLEND_SRC_ALPHA : D3D10_DDI_BLEND_INV_DEST_COLOR) ||
        d->blend.color_dst != (t->blend == 1 ? D3D10_DDI_BLEND_INV_SRC_ALPHA : D3D10_DDI_BLEND_INV_SRC_COLOR)))
        return E_FAIL;

    /* Check every bound CB against the fixture's input, including stage and
     * slot. Mock GPU addresses never override the UMD's allocation indices. */
    const uint32_t zero[4] = {0};
    const void *expected[2][4] = {{t->offset, zero, zero, t->matrix}, {t->matrix, t->white}};
    for (unsigned s = 0; s < 2; ++s) {
        if (d->cb_mask[s] & ~15u) return E_FAIL;
        for (unsigned i = 0; i < 4; ++i) {
            if (!(d->cb_mask[s] & (1u << i))) continue;
            const struct osvgpu_draw_cbuf *cb = &d->cbufs[s][i];
            const unsigned bytes = (s == 0 ? i == 3 : i == 0) ? 64 : 16;
            if (!expected[s][i] || cb->allocation >= args->NumAllocations || cb->offset ||
                memcmp(active->allocations[f->refs[cb->allocation].hAllocation - 1].pixels,
                       expected[s][i], bytes)) return E_FAIL;
        }
    }

    struct osvgpu_draw_allocation *target = &views[d->target];
    const uint64_t parent_va = target->gpu_va;
    const unsigned parent_bytes = (unsigned)target->bytes;
    if (target->format != t->parent || (target->format != d->format &&
        !osvgpu_draw_plane_view(target, d->format))) return E_FAIL;

    uint32_t push[OSVGPU_C997_DRAW_MAX_DWORDS], reason = 0;
    struct osvgpu_texture_pools pools;
    size_t words = 0;
    const int status = osvgpu_textured_draw_prepare(p, args->CommandLength, views,
        args->NumAllocations, UINT64_C(0x800000), &pools, push, ARRAYSIZE(push), &words, &reason);
    if (status) {
        fprintf(stderr, "C997 encode %d (reason %u, format %u)\n", status, reason, d->format);
        return E_FAIL;
    }
    const uint32_t selector = d->format == 61 ? 0xf3 : d->format == 49 ? 0xea :
        d->format == 56 ? 0xee : d->format == 35 ? 0xda : d->format == 30 ? 0xd9 :
        d->format == 25 ? 0xd2 : d->format == 57 ? 0xf1 : d->format == 87 ? 0xcf : 0xca;
    unsigned draw_count = 0, target_seen = 0, view_count = 0, blend_seen = 0;
    for (size_t i = 0; i < words;) {
        const uint32_t header = push[i++], method = (header & 0x1fffu) * 4;
        if ((header >> 29) == 4) continue;
        const unsigned n = (header >> 16) & 0x1fff;
        if (!n || n > words - i) return E_FAIL;
        if (method == 0x0800 && n == 2 &&
            push[i] == (uint32_t)(target->gpu_va >> 32) && push[i + 1] == (uint32_t)target->gpu_va)
            target_seen |= 1;
        if (method == 0x0810 && n == 2 && push[i] == selector)
            target_seen |= 2;
        if (method >= 0x0a00 && method <= 0x0a40 && !(method & 31u) && n == 8) {
            const unsigned slot = (method - 0x0a00) / 32;
            float v[6];
            memcpy(v, push + i, sizeof(v));
            if (slot != view_count || v[0] * 2 != (float)d->width ||
                -v[1] * 2 * t->planes != (float)d->height) return E_FAIL;
            r->viewports[slot][0] = v[3] - v[0];
            r->viewports[slot][1] = v[4] + v[1];
            r->viewports[slot][2] = v[0] * 2;
            r->viewports[slot][3] = -v[1] * 2;
            r->viewports[slot][4] = v[5];
            r->viewports[slot][5] = v[5] + v[2];
            if (r->viewports[slot][1] != slot * r->viewports[slot][3]) return E_FAIL;
            ++view_count;
        }
        if (method == 0x1e00 && n == 7 && push[i] == 1 &&
            push[i + 2] == d->blend.color_src && push[i + 3] == d->blend.color_dst)
            blend_seen = 1;
        if (method == 0x0270 && n == 2 && !push[i]) draw_count = push[i + 1];
        i += n;
    }
    if (draw_count != d->count || target_seen != 3 || view_count != t->planes ||
        blend_seen != (t->blend != 0) ||
        pools.textures[128][1] != views[source].gpu_va) return E_FAIL;
    r->pitch = target->pitch;
    r->offset = (unsigned)(target->gpu_va - parent_va);
    r->bytes = parent_bytes;
    r->width = target->width;
    r->height = target->height;
    r->count = draw_count;
    r->planes = view_count;
    r->texel_bytes = osvgpu_plane_bpp(target->format);
    if (!r->texel_bytes) r->texel_bytes = osvgpu_color_texel_bytes(target->format);
    if (!r->texel_bytes || r->texel_bytes > 8 ||
        r->width * r->height > ARRAYSIZE(r->pixel_offsets)) return E_FAIL;
    struct osvgpu_mip_layout layout;
    if (target->flags && osvgpu_mip_layout_from_resource(target->format, target->width,
            target->height, target->pitch, parent_bytes, target->flags, &layout))
        return E_FAIL;
    for (unsigned y = 0; y < r->height; ++y) {
        for (unsigned x = 0; x < r->width; ++x) {
            uint32_t offset = r->offset + y * r->pitch + x * r->texel_bytes;
            if (target->flags && osvgpu_mip_texel_offset(&layout, 0, x, y, &offset)) return E_FAIL;
            if (offset > r->bytes || r->texel_bytes > r->bytes - offset) return E_FAIL;
            r->pixel_offsets[y * r->width + x] = offset;
        }
    }
    r->words = (unsigned)words;
    ++f->submitted;
    return S_OK;
}

static HRESULT create_shader(struct fixture *f, int vs, const uint32_t *blob,
    size_t bytes, D3D10DDI_HSHADER *shader)
{
    const UINT *code = NULL;
    for (unsigned i = 0; i < blob[7]; ++i) {
        const UINT *chunk = blob + blob[8 + i] / 4;
        if (chunk[0] == 0x52444853 || chunk[0] == 0x58454853) {
            code = chunk + 2;
            break;
        }
    }
    if (!code) return E_INVALIDARG;
    ID3D11ShaderReflection *reflection = NULL;
    HRESULT hr = D3DReflect(blob, bytes, &IID_ID3D11ShaderReflection, (void **)&reflection);
    if (FAILED(hr)) return hr;
    D3D11_SHADER_DESC desc;
    hr = reflection->lpVtbl->GetDesc(reflection, &desc);
    D3D10DDIARG_SIGNATURE_ENTRY in[16], out[16];
    if (SUCCEEDED(hr) && (desc.InputParameters > ARRAYSIZE(in) ||
        desc.OutputParameters > ARRAYSIZE(out))) hr = E_INVALIDARG;
    for (unsigned output = 0; output < 2 && SUCCEEDED(hr); ++output) {
        const unsigned count = output ? desc.OutputParameters : desc.InputParameters;
        for (unsigned i = 0; i < count && SUCCEEDED(hr); ++i) {
            D3D11_SIGNATURE_PARAMETER_DESC param;
            hr = output ? reflection->lpVtbl->GetOutputParameterDesc(reflection, i, &param) :
                reflection->lpVtbl->GetInputParameterDesc(reflection, i, &param);
            if (FAILED(hr)) break;
            (output ? out : in)[i] = (D3D10DDIARG_SIGNATURE_ENTRY){
                param.SystemValueType == D3D_NAME_TARGET ? 0 : param.SystemValueType,
                param.Register, param.Mask,
            };
        }
    }
    reflection->lpVtbl->Release(reflection);
    if (FAILED(hr)) return hr;
    const D3D10DDIARG_STAGE_IO_SIGNATURES sig = {in, desc.InputParameters, out, desc.OutputParameters};
    const D3D10DDI_HDEVICE h = {&f->device};
    const SIZE_T size = f->table.pfnCalcPrivateShaderSize(h, code, &sig);
    if (!size || size == (SIZE_T)-1) return E_FAIL;
    shader->pDrvPrivate = calloc(1, size);
    if (!shader->pDrvPrivate) return E_OUTOFMEMORY;
    if (vs) f->table.pfnCreateVertexShader(h, code, *shader, (D3D10DDI_HRTSHADER){0}, &sig);
    else f->table.pfnCreatePixelShader(h, code, *shader, (D3D10DDI_HRTSHADER){0}, &sig);
    return f->device.last_error;
}

static HRESULT resource(struct fixture *f, osvgpu_umd_resource *r, DXGI_FORMAT format,
    unsigned width, unsigned height, unsigned bind, const void *pixels, unsigned pitch, BOOL staging)
{
    const D3D10DDI_MIPINFO mip = {width, height, 1, width, height, 1};
    const D3D10_DDIARG_SUBRESOURCE_UP init = {(void *)pixels, pitch, pitch * height};
    D3D11DDIARG_CREATERESOURCE a = {
        .pMipInfoList = &mip, .pInitialDataUP = pixels ? &init : NULL,
        .ResourceDimension = format ? D3D10DDIRESOURCE_TEXTURE2D : D3D10DDIRESOURCE_BUFFER,
        .Usage = staging ? D3D10_DDI_USAGE_STAGING :
            pixels ? D3D10_DDI_USAGE_IMMUTABLE : D3D10_DDI_USAGE_DEFAULT,
        .MapFlags = staging ? D3D10_DDI_CPU_ACCESS_READ : 0,
        .BindFlags = bind, .Format = format, .SampleDesc = {1, 0}, .MipLevels = 1, .ArraySize = 1,
    };
    const D3D10DDI_HDEVICE h = {&f->device};
    if (f->table.pfnCalcPrivateResourceSize(h, &a) != sizeof(*r)) return E_FAIL;
    f->table.pfnCreateResource(h, &a, (D3D10DDI_HRESOURCE){r}, (D3D10DDI_HRTRESOURCE){r});
    return r->allocated ? S_OK : FAILED(f->device.last_error) ? f->device.last_error : E_FAIL;
}

static HRESULT create_srv(struct fixture *f, osvgpu_umd_resource *r, UINT format, osvgpu_umd_srv *srv)
{
    const D3D10DDI_HDEVICE h = {&f->device};
    const D3D11DDIARG_CREATESHADERRESOURCEVIEW a = {
        .hDrvResource = {r}, .Format = format, .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D,
        .Tex2D = {.MipLevels = 1, .ArraySize = 1},
    };
    if (f->table.pfnCalcPrivateShaderResourceViewSize(h, &a) != sizeof(*srv)) return E_FAIL;
    f->table.pfnCreateShaderResourceView(h, &a, (D3D10DDI_HSHADERRESOURCEVIEW){srv},
        (D3D10DDI_HRTSHADERRESOURCEVIEW){0});
    return srv->resource == r ? S_OK : E_FAIL;
}

static osvgpu_compiler_compile_fn sunshine_compile;

static int compile_with_diagnostics(const struct osvgpu_compile_request *request,
    struct osvgpu_compiled_program *program, char *error, uint32_t bytes)
{
    const int result = sunshine_compile(request, program, error, bytes);
    if (result)
        fprintf(stderr, "Sunshine shader stage %u: %s (%d)\n", request->stage, error, result);
    return result;
}

long sunshine_ddi_draw(const struct sunshine_ddi_case *t, struct sunshine_ddi_result *out,
    sunshine_raster_fn raster, void *raster_context)
{
    struct fixture *f = calloc(1, sizeof(*f));
    if (!f) return E_OUTOFMEMORY;
    active = f;
    f->test = t;
    f->result = out;
    f->callbacks = (D3DDDI_DEVICECALLBACKS){
        .pfnAllocateCb = allocate_cb, .pfnDeallocateCb = deallocate_cb, .pfnMakeResidentCb = resident_cb,
        .pfnLockCb = lock_cb, .pfnUnlockCb = unlock_cb, .pfnRenderCb = capture_draw,
    };
    static const D3D10DDI_CORELAYER_DEVICECALLBACKS core = {.pfnSetErrorCb = error_cb};
    f->device = (osvgpu_umd_device){
        .magic = OSVGPU_UMD_DEVICE_HANDLE_MAGIC, .callbacks = &f->callbacks,
        .core_callbacks = (const void *)&core, .adapter = &f->adapter,
        .context_created = TRUE, .paging_queue_created = TRUE, .context = (HANDLE)1,
        .command_buffer = &f->command, .command_buffer_size = sizeof(f->command),
        .allocation_list = f->refs, .allocation_list_size = ARRAYSIZE(f->refs),
        .sample_mask = UINT_MAX, .fl11_trial_device = TRUE, .d3d11_viewport_draws = TRUE,
    };
    osvgpu_init_11_0_table(&f->table, &f->device);
    const D3D10DDI_HDEVICE h = {&f->device};
    D3D10DDI_HSHADER vs = {0}, ps = {0};
    osvgpu_umd_resource target = {0}, input = {0}, cbuf[4] = {0}, white = {0}, staging = {0};
    osvgpu_umd_srv srv = {0}, plane_srvs[2] = {0};
    osvgpu_umd_rtv rtv = {0};
    osvgpu_umd_sampler sampler = {0};
    osvgpu_umd_blend blend = {0};
    HRESULT hr = S_OK;
#define REQUIRE(what, expr) do {out->step = (what); hr = (expr); if (FAILED(hr)) goto done;} while (0)
    REQUIRE("compiler load", osvgpu_load_compiler(&f->device));
    sunshine_compile = f->device.compile_native;
    f->device.compile_native = compile_with_diagnostics;
    REQUIRE("VS DXBC DDI", create_shader(f, 1, t->vs, t->vs_bytes, &vs));
    REQUIRE("PS DXBC DDI", create_shader(f, 0, t->ps, t->ps_bytes, &ps));
    UINT support = 0;
    f->table.pfnCheckFormatSupport(h, t->parent, &support);
    REQUIRE("target format support", support & D3D10_DDI_FORMAT_SUPPORT_RENDERTARGET ? S_OK : E_FAIL);
    REQUIRE("strict texture", resource(f, &target, t->parent, t->width, t->height,
        D3D10_DDI_BIND_RENDER_TARGET | (osvgpu_planar(t->parent) ? D3D10_DDI_BIND_SHADER_RESOURCE : 0),
        NULL, 0, FALSE));
    REQUIRE("source texture", resource(f, &input, t->input_format, t->input_width,
        t->input_width, D3D10_DDI_BIND_SHADER_RESOURCE, t->input, t->input_pitch, FALSE));
    REQUIRE("source SRV", create_srv(f, &input, t->input_format, &srv));
    if (osvgpu_planar(t->parent)) {
        const unsigned formats[] = {osvgpu_plane_view_format(t->parent), t->parent == 103 ? 49 : 35};
        for (unsigned i = 0; i < 2; ++i) {
            REQUIRE("plane SRV", create_srv(f, &target, formats[i], &plane_srvs[i]));
            struct osvgpu_draw_allocation a = describe(target.allocation);
            const struct osvgpu_buffer_view view = {plane_srvs[i].format, 0, 0};
            uint32_t tic[8];
            const uint64_t address = a.gpu_va + (i ? (uint64_t)a.pitch * a.height : 0);
            REQUIRE("plane SRV TIC", !osvgpu_resource_view_header(&a, &view, tic) &&
                tic[1] == (uint32_t)address &&
                (tic[4] & 0xffffu) + 1 == (a.width >> i) &&
                (tic[5] & 0xffffu) + 1 == (a.height >> i) ? S_OK : E_FAIL);
        }
    }
    const D3D10DDIARG_CREATERENDERTARGETVIEW view = {
        .hDrvResource = {&target}, .Format = t->format, .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D,
        .Tex2D = {.ArraySize = 1},
    };
    REQUIRE("plane RTV size", f->table.pfnCalcPrivateRenderTargetViewSize(h, &view) == sizeof(rtv) ? S_OK : E_FAIL);
    f->table.pfnCreateRenderTargetView(h, &view, (D3D10DDI_HRENDERTARGETVIEW){&rtv},
        (D3D10DDI_HRTRENDERTARGETVIEW){0});
    REQUIRE("plane RTV", rtv.resource == &target ? S_OK : E_FAIL);
    const D3D10DDI_HRENDERTARGETVIEW rt = {&rtv};
    f->table.pfnSetRenderTargets(h, &rt, 1, 0, (D3D10DDI_HDEPTHSTENCILVIEW){0}, NULL, NULL, 1, 0, 1, 0);
    const uint32_t zero[4] = {0};
    const void *values[] = {t->offset, zero, zero, t->matrix};
    D3D10DDI_HRESOURCE cb[4];
    for (unsigned i = 0; i < 4; ++i) {
        const unsigned bytes = i == 3 ? 64 : 16;
        REQUIRE("VS constants", resource(f, &cbuf[i], DXGI_FORMAT_UNKNOWN, bytes, 1,
            D3D10_DDI_BIND_CONSTANT_BUFFER, values[i], bytes, FALSE));
        cb[i].pDrvPrivate = &cbuf[i];
    }
    REQUIRE("PS constants", resource(f, &white, DXGI_FORMAT_UNKNOWN, 16, 1,
        D3D10_DDI_BIND_CONSTANT_BUFFER, t->white, 16, FALSE));
    const D3D10DDI_HRESOURCE ps_cb[] = {{&cbuf[3]}, {&white}};
    f->table.pfnVsSetConstantBuffers(h, 0, 4, cb);
    f->table.pfnPsSetConstantBuffers(h, 0, 2, ps_cb);
    f->table.pfnVsSetShader(h, vs);
    f->table.pfnPsSetShader(h, ps);
    const D3D10DDI_HSHADERRESOURCEVIEW src = {&srv};
    f->table.pfnPsSetShaderResources(h, 0, 1, &src);
    const D3D10_DDI_SAMPLER_DESC samp = {
        .Filter = D3D10_DDI_FILTER_MIN_MAG_LINEAR_MIP_POINT,
        .AddressU = D3D10_DDI_TEXTURE_ADDRESS_CLAMP, .AddressV = D3D10_DDI_TEXTURE_ADDRESS_CLAMP,
        .AddressW = D3D10_DDI_TEXTURE_ADDRESS_CLAMP, .ComparisonFunc = D3D10_DDI_COMPARISON_NEVER,
        .MaxLOD = 3.402823466e+38f,
    };
    const D3D10DDI_HSAMPLER hs = {&sampler};
    f->table.pfnCreateSampler(h, &samp, hs, (D3D10DDI_HRTSAMPLER){0});
    f->table.pfnPsSetSamplers(h, 0, 1, &hs);
    if (t->blend) {
        const D3D10_1_DDI_BLEND_DESC desc = {.RenderTarget[0] = {
            .BlendEnable = TRUE,
            .SrcBlend = t->blend == 1 ? D3D10_DDI_BLEND_SRC_ALPHA : D3D10_DDI_BLEND_INV_DEST_COLOR,
            .DestBlend = t->blend == 1 ? D3D10_DDI_BLEND_INV_SRC_ALPHA : D3D10_DDI_BLEND_INV_SRC_COLOR,
            .BlendOp = D3D10_DDI_BLEND_OP_ADD, .BlendOpAlpha = D3D10_DDI_BLEND_OP_ADD,
            .SrcBlendAlpha = D3D10_DDI_BLEND_ZERO, .DestBlendAlpha = D3D10_DDI_BLEND_ZERO,
            .RenderTargetWriteMask = 15,
        }};
        const D3D10DDI_HBLENDSTATE hb = {&blend};
        f->table.pfnCreateBlendState(h, &desc, hb, (D3D10DDI_HRTBLENDSTATE){0});
        const float factor[4] = {0};
        f->table.pfnSetBlendState(h, hb, factor, UINT_MAX);
    }
    const unsigned uv = t->format == 49 || t->format == 35;
    const float w = (float)(t->width >> uv), hgt = (float)(t->height >> uv) / t->planes;
    D3D10_DDI_VIEWPORT v[3] = {0};
    for (unsigned i = 0; i < t->planes; ++i)
        v[i] = (D3D10_DDI_VIEWPORT){0, hgt * i, w, hgt, 0, 1};
    f->table.pfnSetViewports(h, t->planes, 0, v);
    f->table.pfnIaSetTopology(h, D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    f->table.pfnDraw(h, 3 * t->planes, 0);
    REQUIRE(f->device.refusal_reason ? f->device.refusal_reason : "encode draw",
        f->submitted == 1 ? S_OK : FAILED(f->device.last_error) ? f->device.last_error : E_FAIL);
    REQUIRE("software raster replay", raster(raster_context, out, target.pixels));
    const uint8_t *backing = target.pixels;
    if (target.plane_storage) {
        REQUIRE("strict staging texture", resource(f, &staging, t->parent, t->width, t->height,
            0, NULL, 0, TRUE));
        const D3D10DDI_HRESOURCE stage = {&staging};
        f->table.pfnResourceCopy(h, stage, (D3D10DDI_HRESOURCE){&target});
        REQUIRE("plane ResourceCopy", f->device.last_error);
        D3D10DDI_MAPPED_SUBRESOURCE mapped = {0};
        f->table.pfnStagingResourceMap(h, stage, 0, D3D10_DDI_MAP_READ, 0, &mapped);
        REQUIRE("plane StagingResourceMap",
            mapped.pData && mapped.RowPitch == out->pitch && mapped.DepthPitch == out->bytes ? S_OK : E_FAIL);
        backing = mapped.pData;
    }
    for (unsigned i = 0; i < out->width * out->height; ++i)
        memcpy(out->readback + i * out->texel_bytes, backing + out->pixel_offsets[i], out->texel_bytes);
    if (staging.allocated)
        f->table.pfnStagingResourceUnmap(h, (D3D10DDI_HRESOURCE){&staging}, 0);
done:
    for (unsigned i = 0; i < ARRAYSIZE(plane_srvs); ++i)
        if (plane_srvs[i].resource) f->table.pfnDestroyShaderResourceView(h, (D3D10DDI_HSHADERRESOURCEVIEW){&plane_srvs[i]});
    if (srv.resource) f->table.pfnDestroyShaderResourceView(h, (D3D10DDI_HSHADERRESOURCEVIEW){&srv});
    if (rtv.resource) f->table.pfnDestroyRenderTargetView(h, (D3D10DDI_HRENDERTARGETVIEW){&rtv});
    if (vs.pDrvPrivate && ((osvgpu_umd_shader *)vs.pDrvPrivate)->magic)
        f->table.pfnDestroyShader(h, vs);
    if (ps.pDrvPrivate && ((osvgpu_umd_shader *)ps.pDrvPrivate)->magic)
        f->table.pfnDestroyShader(h, ps);
    free(vs.pDrvPrivate);
    free(ps.pDrvPrivate);
    osvgpu_destroy_shader_compiler(&f->device);
    osvgpu_umd_resource *resources[] = {&target, &input, &staging, &white, &cbuf[0], &cbuf[1], &cbuf[2], &cbuf[3]};
    for (unsigned i = 0; i < ARRAYSIZE(resources); ++i)
        if (resources[i]->allocated)
            f->table.pfnDestroyResource(h, (D3D10DDI_HRESOURCE){resources[i]});
    free(f);
    active = NULL;
    return hr;
#undef REQUIRE
}
