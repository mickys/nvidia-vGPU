/* Fixed-function transform and one enabled directional light. */
static D3DMATRIX matrix_product(const D3DMATRIX *a, const D3DMATRIX *b)
{
    D3DMATRIX result={0};
    for (UINT i=0;i<4;++i)
        for (UINT j=0;j<4;++j)
            for (UINT k=0;k<4;++k) result.m[i][j]+=a->m[i][k]*b->m[k][j];
    return result;
}

static D3DMATRIX *transform_slot(osvgpu_d3d9_device *dev,D3DTRANSFORMSTATETYPE type)
{
    if (!dev) return NULL;
    switch ((UINT)type & ~0x80000000u) {
    case D3DTS_WORLD: return &dev->world;
    case D3DTS_VIEW: return &dev->view;
    case D3DTS_PROJECTION: return &dev->projection;
    default: return NULL;
    }
}

static HRESULT APIENTRY set_transform(HANDLE handle,const D3DDDIARG_SETTRANSFORM *args)
{
    osvgpu_d3d9_device *dev=handle;
    D3DMATRIX *slot=args ? transform_slot(dev,args->TransformType) : NULL;
    if (!slot) return D3DERR_NOTAVAILABLE;
    *slot=args->Matrix;
    ++dev->shader_generation[0];
    return S_OK;
}

static HRESULT APIENTRY multiply_transform(HANDLE handle,const D3DDDIARG_MULTIPLYTRANSFORM *args)
{
    osvgpu_d3d9_device *dev=handle;
    D3DMATRIX *slot=args ? transform_slot(dev,args->TransformType) : NULL;
    if (!slot) return D3DERR_NOTAVAILABLE;
    *slot=matrix_product(&args->Matrix,slot);
    ++dev->shader_generation[0];
    return S_OK;
}

static HRESULT APIENTRY set_material(HANDLE handle,const D3DDDIARG_SETMATERIAL *args)
{
    osvgpu_d3d9_device *dev=handle;
    if (!dev || !args) return E_INVALIDARG;
    dev->material=*args;
    ++dev->shader_generation[0];
    return S_OK;
}

static HRESULT APIENTRY create_light(HANDLE handle,const D3DDDIARG_CREATELIGHT *args)
{
    osvgpu_d3d9_device *dev=handle;
    if (!dev || !args || args->Index>=ARRAYSIZE(dev->lights) || dev->lights[args->Index].live)
        return E_INVALIDARG;
    dev->lights[args->Index].live=TRUE;
    return S_OK;
}

static HRESULT APIENTRY destroy_light(HANDLE handle,const D3DDDIARG_DESTROYLIGHT *args)
{
    osvgpu_d3d9_device *dev=handle;
    if (!dev || !args || args->Index>=ARRAYSIZE(dev->lights) || !dev->lights[args->Index].live)
        return E_INVALIDARG;
    memset(&dev->lights[args->Index],0,sizeof(dev->lights[0]));
    ++dev->shader_generation[0];
    return S_OK;
}

static HRESULT APIENTRY set_light(HANDLE handle,const D3DDDIARG_SETLIGHT *args,const D3DDDI_LIGHT *data)
{
    osvgpu_d3d9_device *dev=handle;
    if (!dev || !args || args->Index>=ARRAYSIZE(dev->lights) || !dev->lights[args->Index].live)
        return E_INVALIDARG;
    if (args->DataType==D3DDDI_SETLIGHT_DATA) {
        if (!data || data->Type!=D3DLIGHT_DIRECTIONAL) return D3DERR_NOTAVAILABLE;
        dev->lights[args->Index].data=*data;
    } else if (args->DataType==D3DDDI_SETLIGHT_ENABLE) {
        for (UINT i=0;i<ARRAYSIZE(dev->lights);++i)
            if (i!=args->Index && dev->lights[i].enabled) return D3DERR_NOTAVAILABLE;
        dev->lights[args->Index].enabled=TRUE;
    } else if (args->DataType==D3DDDI_SETLIGHT_DISABLE)
        dev->lights[args->Index].enabled=FALSE;
    else return E_INVALIDARG;
    ++dev->shader_generation[0];
    return S_OK;
}

static void fixed_vector(d9_translation *t,const char *name,const void *value)
{
    UINT bits[4];
    memcpy(bits,value,sizeof(bits));
    append_shader(t,"float4 %s=asfloat(uint4(%uu,%uu,%uu,%uu));",name,bits[0],bits[1],bits[2],bits[3]);
}

static BOOL fixed_vertex_source(d9_translation *t,const osvgpu_d3d9_device *dev)
{
    D3DMATRIX wv=matrix_product(&dev->world,&dev->view);
    D3DMATRIX wvp=matrix_product(&wv,&dev->projection);
    const UINT slots = dev->fixed_vs->input_slots;
    append_shader(t,"struct V{float4 p:TEXCOORD0;float4 c:TEXCOORD1;float4 uv:TEXCOORD2;float4 n:TEXCOORD3;");
    for (UINT i=4;i<min(slots,11u);++i) append_shader(t,"float4 u%u:TEXCOORD%u;",i,i);
    if (slots==12) append_shader(t,"float4 spec:TEXCOORD11;");
    append_shader(t,"};struct O{float4 p:SV_Position;float4 c:TEXCOORD1;float4 uv:TEXCOORD2;");
    if (slots>4 || dev->states[D3DDDIRS_FOGENABLE] || dev->states[D3DDDIRS_SPECULARENABLE]) append_shader(t,"float4 pad:TEXCOORD3;");
    for (UINT i=4;i<min(slots,11u);++i) append_shader(t,"float4 u%u:TEXCOORD%u;",i,i);
    append_shader(t,"};O main(V v){O o;o.uv=v.uv;");
    if (slots>4 || dev->states[D3DDDIRS_FOGENABLE] || dev->states[D3DDDIRS_SPECULARENABLE]) append_shader(t,"o.pad=0.;");
    for (UINT i=4;i<min(slots,11u);++i) append_shader(t,"o.u%u=v.u%u;",i,i);
    fixed_vector(t,"r0",wvp.m[0]); fixed_vector(t,"r1",wvp.m[1]);
    fixed_vector(t,"r2",wvp.m[2]); fixed_vector(t,"r3",wvp.m[3]);
    append_shader(t,"o.p=v.p.x*r0+v.p.y*r1+v.p.z*r2+v.p.w*r3;");
    if (!dev->states[D3DDDIRS_LIGHTING]) append_shader(t,"o.c=v.c;");
    else {
        const D3DDDI_LIGHT *light=NULL;
        for (UINT i=0;i<ARRAYSIZE(dev->lights);++i)
            if (dev->lights[i].enabled) light=&dev->lights[i].data;
        fixed_vector(t,"diff",&dev->material.Diffuse);
        fixed_vector(t,"amb",&dev->material.Ambient);
        fixed_vector(t,"emit",&dev->material.Emissive);
        BOOL color=dev->states[D3DDDIRS_COLORVERTEX] && dev->fixed_color;
        const char *diff=color && dev->states[D3DDDIRS_DIFFUSEMATERIALSOURCE]==D3DMCS_COLOR1 ? "v.c" : "diff";
        const char *amb=color && dev->states[D3DDDIRS_AMBIENTMATERIALSOURCE]==D3DMCS_COLOR1 ? "v.c" : "amb";
        DWORD rgb=dev->states[D3DDDIRS_AMBIENT];
        append_shader(t,"float3 ambient=float3(%u.,%u.,%u.)/255.;float3 direct=0.;",
            (rgb>>16)&255,(rgb>>8)&255,rgb&255);
        if (light) {
            float dir[4]={-light->Direction.x,-light->Direction.y,-light->Direction.z,0};
            fixed_vector(t,"direction",dir); fixed_vector(t,"lightColor",&light->Diffuse);
            fixed_vector(t,"lightAmbient",&light->Ambient);
            fixed_vector(t,"wx",wv.m[0]);fixed_vector(t,"wy",wv.m[1]);fixed_vector(t,"wz",wv.m[2]);
            fixed_vector(t,"vx",dev->view.m[0]);fixed_vector(t,"vy",dev->view.m[1]);fixed_vector(t,"vz",dev->view.m[2]);
            append_shader(t,"float3 x=cross(wy.xyz,wz.xyz),y=cross(wz.xyz,wx.xyz),z=cross(wx.xyz,wy.xyz);"
                "float3 normal=(v.n.x*x+v.n.y*y+v.n.z*z)/dot(wx.xyz,x);"
                "float3 l=normalize(direction.x*vx.xyz+direction.y*vy.xyz+direction.z*vz.xyz);"
                "direct=lightColor.rgb*max(0.,dot(%s,l));ambient+=lightAmbient.rgb;",
                dev->states[D3DDDIRS_NORMALIZENORMALS]?"normalize(normal)":"normal");
            if (dev->states[D3DDDIRS_SPECULARENABLE]) {
                fixed_vector(t,"ms",&dev->material.Specular); fixed_vector(t,"ls",&light->Specular);
                fixed_vector(t,"wt",wv.m[3]);
                const DWORD source=dev->states[D3DDDIRS_SPECULARMATERIALSOURCE];
                const char *spec=color && source==D3DMCS_COLOR1 ? "v.c" :
                    dev->states[D3DDDIRS_COLORVERTEX] && slots==12 && source==D3DMCS_COLOR2 ? "v.spec" : "ms";
                UINT power;
                memcpy(&power,&dev->material.Power,sizeof(power));
                append_shader(t,"float3 viewer=%s;float ndh=dot(%s,normalize(viewer+l));"
                    "o.pad.rgb=saturate(%s.rgb*ls.rgb*pow(saturate(ndh),asfloat(%uu)));",
                    dev->states[D3DDDIRS_LOCALVIEWER] ?
                    "normalize(-(v.p.x*wx+v.p.y*wy+v.p.z*wz+v.p.w*wt).xyz)" : "float3(0,0,1)",
                    dev->states[D3DDDIRS_NORMALIZENORMALS]?"normalize(normal)":"normal",spec,power);
            }
        }
        append_shader(t,"o.c=saturate(float4(emit.rgb+%s.rgb*ambient+%s.rgb*direct,%s.a));",amb,diff,diff);
    }
    if (slots==12) append_shader(t,dev->states[D3DDDIRS_LIGHTING] ? "o.pad.a=v.spec.a;" : "o.pad=v.spec;");
    if (dev->states[D3DDDIRS_FOGENABLE]) {
        fixed_vector(t,"eyeZ",(float[4]){wv.m[0][2],wv.m[1][2],wv.m[2][2],wv.m[3][2]});
        if (dev->states[D3DDDIRS_RANGEFOGENABLE]) {
            fixed_vector(t,"eyeX",(float[4]){wv.m[0][0],wv.m[1][0],wv.m[2][0],wv.m[3][0]});
            fixed_vector(t,"eyeY",(float[4]){wv.m[0][1],wv.m[1][1],wv.m[2][1],wv.m[3][1]});
            append_shader(t,"float dist=length(float3(dot(v.p,eyeX),dot(v.p,eyeY),dot(v.p,eyeZ)));");
        } else append_shader(t,"float dist=abs(dot(v.p,eyeZ));");
        append_shader(t,"float start=asfloat(%uu),end=asfloat(%uu),density=asfloat(%uu);",
            dev->states[D3DDDIRS_FOGSTART],dev->states[D3DDDIRS_FOGEND],dev->states[D3DDDIRS_FOGDENSITY]);
        switch (dev->states[D3DDDIRS_FOGVERTEXMODE]) {
        case D3DFOG_NONE: if (slots!=12) append_shader(t,"o.pad.a=1.;"); break;
        case D3DFOG_LINEAR: append_shader(t,"o.pad.a=saturate((end-dist)/(end-start));"); break;
        case D3DFOG_EXP: append_shader(t,"o.pad.a=saturate(exp(-density*dist));"); break;
        case D3DFOG_EXP2: append_shader(t,"o.pad.a=saturate(exp(-density*density*dist*dist));"); break;
        default: return FALSE;
        }
    }
    append_shader(t,"return o;}");
    return !t->failed;
}

#include "osvgpu_umd_d3d9_stages.inc"

static HRESULT fixed_shaders(osvgpu_d3d9_device *dev, BOOL transform)
{
    if (transform && !dev->fixed_vs) {
        osvgpu_d3d9_shader *vs=HeapAlloc(GetProcessHeap(),HEAP_ZERO_MEMORY,sizeof(*vs));
        if (!vs) return E_OUTOFMEMORY;
        vs->translated=TRUE;
        vs->input_slots=4;
        vs->next=dev->shaders; dev->shaders=vs; dev->fixed_vs=vs;
    }
    fixed_stage stages[FIXED_STAGES];
    for (UINT i=0;i<FIXED_STAGES;++i) {
        const DWORD *s=i ? dev->extra_stage[i-1] : dev->stage;
        osvgpu_d3d9_resource *tex=find_resource(dev,i ? dev->extra_textures[i-1] : dev->texture);
        stages[i]=(fixed_stage){
            .color={s[D3DDDITSS_COLOROP],s[D3DDDITSS_COLORARG1],s[D3DDDITSS_COLORARG2]},
            .alpha={s[D3DDDITSS_ALPHAOP],s[D3DDDITSS_ALPHAARG1],s[D3DDDITSS_ALPHAARG2]},
            .coord=s[D3DDDITSS_TEXTURETRANSFORMFLAGS] ? UINT_MAX : s[D3DDDITSS_TEXCOORDINDEX],
            .bound=tex ? 1+!!tex->volume : 0,
        };
    }
    UINT code[FIXED_SHADER_WORDS], words=fixed_stage_code(stages,code);
    if (!words) return D3DERR_NOTAVAILABLE;
    osvgpu_d3d9_shader *old=dev->fixed_ps;
    if (!old || old->words!=words || memcmp(code,old->code,words*sizeof(UINT))) {
        HANDLE replacement;
        HRESULT hr=create_shader(dev,TRUE,words*sizeof(UINT),code,&replacement);
        if (FAILED(hr)) return hr;
        if (old) delete_ps(dev,old);
        dev->fixed_ps=replacement;
    }
    if (dev->states[D3DDDIRS_FOGENABLE] || dev->states[D3DDDIRS_SPECULARENABLE])
        dev->fixed_ps->input_slots=max(dev->fixed_ps->input_slots,4u);
    if (transform) {
        UINT slots=4;
        for (UINT i=0;i<FIXED_STAGES && stages[i].color.op!=D3DTOP_DISABLE;++i)
            if (stages[i].bound && stages[i].coord<FIXED_STAGES) slots=max(slots,stages[i].coord+4);
        if (dev->states[D3DDDIRS_SPECULARENABLE] || dev->states[D3DDDIRS_FOGENABLE])
            for (UINT i=0;i<dev->decl->count;++i)
                if (dev->decl->elements[i].Usage==D3DDECLUSAGE_COLOR && dev->decl->elements[i].UsageIndex==1)
                    slots=12;
        if (dev->fixed_vs->input_slots!=slots) {
            dev->fixed_vs->input_slots=slots;
            ++dev->shader_generation[0];
        }
    }
    dev->vertex_shader=transform ? dev->fixed_vs : NULL;
    dev->pixel_shader=dev->fixed_ps;
    return S_OK;
}
