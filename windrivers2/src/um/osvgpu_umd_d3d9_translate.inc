/* Translate SM2/3 instructions to HLSL expressions over typeless register
 * values. The system compiler emits SM4 tokens for build_program(), exactly
 * as for the fixed shaders. Constants are specialized per device generation. */
#include <stdarg.h>
#include <stdio.h>
#include <d3dcompiler.h>

typedef struct volume_shader { UINT w,h,d,atlas,address[3]; BOOL min_linear,mag_linear; } volume_shader;
typedef struct d9_translation {
    char *text;
    size_t used, capacity;
    BOOL pixel, sm3, sampled, cube, failed;
    BOOL fixed_fog, fixed_specular;
    UINT face_size, input_slots;
    BOOL opaque;
    volume_shader vol[16];
    UINT volume_mask;
    UINT targets, declared, sample_mask, cube_mask, edges[16], opaque_mask;
    const char *input[16], *output[16];
} d9_translation;

static void append_shader(d9_translation *t, const char *fmt, ...)
{
    if (t->failed) return;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(t->text + t->used, t->capacity - t->used, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= t->capacity - t->used) t->failed = TRUE;
    else t->used += n;
}

static UINT reg_type(UINT token)
{
    return ((token >> D3DSP_REGTYPE_SHIFT) & 7) | ((token & D3DSP_REGTYPE_MASK2) >> 8);
}

/* Canonical attribute registers shared by the VS upload and both signatures.
 * Slots 0..10 cover position, two colours, and eight texture coordinates. */
static int semantic_slot(UINT usage, UINT index)
{
    if (usage == D3DDECLUSAGE_POSITION && !index) return 0;
    if (usage == D3DDECLUSAGE_COLOR && index < 2) return index ? 3 : 1;
    if (usage == D3DDECLUSAGE_TEXCOORD && index < 8) return index ? (int)index + 3 : 2;
    return -1;
}

static const char *d9_semantic(UINT usage, UINT index, BOOL input, BOOL pixel)
{
    static const char *const ins[] = {"v.pos","v.col","v.uv","v.col1","v.uv1","v.uv2",
        "v.uv3","v.uv4","v.uv5","v.uv6","v.uv7"};
    static const char *const outs[] = {"o.pos","o.col","o.uv","o.col1","o.uv1","o.uv2",
        "o.uv3","o.uv4","o.uv5","o.uv6","o.uv7"};
    int slot = semantic_slot(usage,index);
    if (slot < 0 || (!slot && pixel)) return NULL;
    return input ? ins[slot] : outs[slot];
}

static BOOL shader_decl(d9_translation *t, UINT semantic, UINT operand)
{
    UINT type = reg_type(operand), index = operand & D3DSP_REGNUM_MASK;
    if (index >= 16) return FALSE;
    if (type == D3DSPR_SAMPLER) {
        UINT dim=semantic&D3DSP_TEXTURETYPE_MASK;
        if (!t->pixel || index>=16 || (dim!=D3DSTT_VOLUME && dim!=D3DSTT_CUBE && dim!=D3DSTT_2D)) return FALSE;
        t->declared |= 1u<<index;
        if (dim==D3DSTT_VOLUME) t->volume_mask |= 1u<<index;
        if (dim==D3DSTT_CUBE) t->cube_mask |= 1u<<index;
        t->cube = !!(t->cube_mask&1);
        return TRUE;
    }
    if (t->pixel && !t->sm3)
        return (type == D3DSPR_TEXTURE && index < 8) || (type == D3DSPR_INPUT && index < 2);
    BOOL input = type == D3DSPR_INPUT;
    if (!input && (type != D3DSPR_OUTPUT || t->pixel || !t->sm3)) return FALSE;
    const char *name = d9_semantic(semantic & 15, (semantic >> 16) & 15, input, t->pixel);
    if (!name) return FALSE;
    (input ? t->input : t->output)[index] = name;
    return TRUE;
}

static BOOL shader_reg(d9_translation *t, UINT token, BOOL dest, char out[32])
{
    if (!(token & 0x80000000u) || token & D3DSHADER_ADDRESSMODE_MASK) return FALSE;
    UINT type = reg_type(token), n = token & D3DSP_REGNUM_MASK;
    const char *name = NULL;
    switch (type) {
    case D3DSPR_TEMP: if (n < 32) { snprintf(out,32,"r[%u]",n); return TRUE; } break;
    case D3DSPR_INPUT:
        if (!dest && n < 16) name = t->pixel && !t->sm3 ? d9_semantic(D3DDECLUSAGE_COLOR,n,TRUE,TRUE) : t->input[n];
        break;
    case D3DSPR_TEXTURE:
        if (!dest && t->pixel && !t->sm3) name = d9_semantic(D3DDECLUSAGE_TEXCOORD,n,TRUE,TRUE);
        break;
    case D3DSPR_CONST:
        if (!dest && n < (t->pixel ? (t->sm3 ? 224u : 32u) : 256u)) {
            snprintf(out,32,"c[%u]",n); return TRUE;
        }
        break;
    case D3DSPR_RASTOUT:
        if (dest && !t->pixel && !t->sm3 && !n) name = "o.pos";
        break;
    case D3DSPR_ATTROUT:
        if (dest && !t->pixel && !t->sm3) name = d9_semantic(D3DDECLUSAGE_COLOR,n,FALSE,FALSE);
        break;
    case D3DSPR_OUTPUT:
        if (dest && !t->pixel && n < 16) name = t->sm3 ? t->output[n] : d9_semantic(D3DDECLUSAGE_TEXCOORD,n,FALSE,FALSE);
        break;
    case D3DSPR_DEPTHOUT: if (dest && t->pixel && !n) name="pixelDepth"; break;
    case D3DSPR_COLOROUT:
        if (dest && t->pixel && n < 4) {
            t->targets |= 1u << n;
            snprintf(out,32,"o.c%u",n); return TRUE;
        }
        break;
    }
    if (!name) return FALSE;
    snprintf(out,32,"%s",name);
    return TRUE;
}

static BOOL shader_source(d9_translation *t, UINT token, char out[80])
{
    char reg[32], swizzle[5];
    if (!shader_reg(t, token, FALSE, reg)) return FALSE;
    for (UINT i = 0; i < 4; ++i) swizzle[i] = "xyzw"[(token >> (16+2*i)) & 3];
    swizzle[4] = 0;
    const char *fmt;
    switch (token & D3DSP_SRCMOD_MASK) {
    case D3DSPSM_NONE: fmt = "%s.%s"; break;
    case D3DSPSM_NEG: fmt = "(-%s.%s)"; break;
    case D3DSPSM_ABS: fmt = "abs(%s.%s)"; break;
    case D3DSPSM_ABSNEG: fmt = "(-abs(%s.%s))"; break;
    default: return FALSE;
    }
    snprintf(out,80,fmt,reg,swizzle);
    return TRUE;
}

static BOOL shader_alu(d9_translation *t, UINT instruction, const UINT *a, UINT count)
{
    const char *fmt;
    UINT arity;
    UINT op = instruction & 0xffffu;
    switch (op) {
    case D3DSIO_CMP: arity=3; fmt="((%s>=0.) ? %s : %s)"; break;
    case D3DSIO_DST: if (t->pixel) return FALSE; arity=2; fmt=NULL; break;
    case D3DSIO_CRS: arity=2; fmt="float4(cross(%s.xyz,%s.xyz),1.)"; break;
    case D3DSIO_DP2ADD: arity=3; fmt="(dot(%s.xy,%s.xy)+%s.x)"; break;
    case D3DSIO_M3x2: case D3DSIO_M3x3: case D3DSIO_M3x4:
    case D3DSIO_M4x3: case D3DSIO_M4x4: arity=2; fmt=NULL; break;
    case D3DSIO_MOV: arity=1; fmt="%s"; break;
    case D3DSIO_ADD: arity=2; fmt="(%s+%s)"; break;
    case D3DSIO_SUB: arity=2; fmt="(%s-%s)"; break;
    case D3DSIO_MUL: arity=2; fmt="(%s*%s)"; break;
    case D3DSIO_MAD: arity=3; fmt="mad(%s,%s,%s)"; break;
    case D3DSIO_DP3: arity=2; fmt="dot(%s.xyz,%s.xyz)"; break;
    case D3DSIO_DP4: arity=2; fmt="dot(%s,%s)"; break;
    case D3DSIO_RCP: arity=1; fmt="(1.0/%s.x)"; break;
    case D3DSIO_RSQ: arity=1; fmt="rsqrt(abs(%s.x))"; break;
    case D3DSIO_MIN: arity=2; fmt="min(%s,%s)"; break;
    case D3DSIO_MAX: arity=2; fmt="max(%s,%s)"; break;
    case D3DSIO_SLT: arity=2; fmt="float4(%s<%s)"; break;
    case D3DSIO_SGE: arity=2; fmt="float4(%s>=%s)"; break;
    case D3DSIO_LRP: arity=3; fmt="(%s*%s+(1.0-%s)*%s)"; break;
    case D3DSIO_FRC: arity=1; fmt="frac(%s)"; break;
    case D3DSIO_ABS: arity=1; fmt="abs(%s)"; break;
    case D3DSIO_NRM: arity=1; fmt="(%s*rsqrt(dot(%s.xyz,%s.xyz)))"; break;
    case D3DSIO_POW: arity=2; fmt="pow(abs(%s.x),%s.x)"; break;
    case D3DSIO_EXP: arity=1; fmt="exp2(%s.x)"; break;
    case D3DSIO_LOG: arity=1; fmt="log2(abs(%s.x))"; break;
    case D3DSIO_SINCOS: arity=t->sm3?1:3; fmt="float4(cos(%s.x),sin(%s.x),0,0)"; break;
    case D3DSIO_TEX: arity=2; fmt=NULL; break;
    default: return FALSE;
    }
    if (count != arity + 1 || (a[0] & D3DSP_DSTSHIFT_MASK) ||
        (a[0] & D3DSP_DSTMOD_MASK & ~(D3DSPDM_SATURATE|D3DSPDM_PARTIALPRECISION))) return FALSE;
    UINT controls = (instruction >> 16) & 255;
    if (controls && op != D3DSIO_TEX) return FALSE;
    char dst[32], src[3][80] = {{0}};
    if (!shader_reg(t,a[0],TRUE,dst)) return FALSE;
    for (UINT i=0; i<(op==D3DSIO_TEX ? 1u : arity); ++i)
        if (!shader_source(t,a[i+1],src[i])) return FALSE;
    char mask[5];
    UINT used=0;
    for (UINT i=0; i<4; ++i) if (a[0] & (1u << (16+i))) mask[used++]="xyzw"[i];
    mask[used]=0;
    if (!used) return FALSE;
    append_shader(t,"{float4 result=");
    if (op==D3DSIO_TEX) {
        UINT slot=a[2]&D3DSP_REGNUM_MASK;
        const UINT swizzle = a[2] & D3DSP_SWIZZLE_MASK;
        if (!t->pixel || slot>=16 || (a[2]&~(15u|D3DSP_SWIZZLE_MASK))!=0xa0000800u ||
            (!t->sm3 && swizzle!=D3DSP_NOSWIZZLE) ||
            !(t->declared&(1u<<slot)) || controls>2) return FALSE;
        t->sampled=TRUE;
        t->sample_mask |= 1u<<slot;
        if (t->volume_mask & (1u<<slot)) {
            append_shader(t,"volume%u(%s.xyz",slot,src[0]);
            if (controls==1) append_shader(t,"/%s.w",src[0]);
            append_shader(t,").xxxw");
        } else {
        append_shader(t,"tex%u.%s(samp%u,",slot,controls==2?"SampleBias":"Sample",slot);
        if (t->cube_mask & (1u<<slot)) {
            UINT edge=t->edges[slot] ? t->edges[slot] : 1;
            append_shader(t,"cubeUV(%s.xyz",src[0]);
            if (controls==1) append_shader(t,"/%s.w",src[0]);
            append_shader(t,",%u.)",edge);
        } else {
            append_shader(t,"%s.xy",src[0]);
            if (controls==1) append_shader(t,"/%s.w",src[0]);
        }
        if (controls==2) append_shader(t,",%s.w",src[0]);
        append_shader(t,")");
        }
    } else if (op==D3DSIO_DST) {
        append_shader(t,"float4(1.,%s.y*%s.y,%s.z,%s.w)",src[0],src[1],src[0],src[1]);
    } else if (!fmt) {
        UINT rows=op==D3DSIO_M3x2 ? 2 : op==D3DSIO_M3x3 || op==D3DSIO_M4x3 ? 3 : 4;
        const char *sw=op==D3DSIO_M4x4 || op==D3DSIO_M4x3 ? "xyzw" : "xyz";
        append_shader(t,"float4(");
        for (UINT i=0;i<4;++i) {
            if (i) append_shader(t,",");
            if (i>=rows) {append_shader(t,"0.");continue;}
            char row[80];
            if ((a[2]&D3DSP_REGNUM_MASK)+i>D3DSP_REGNUM_MASK || !shader_source(t,a[2]+i,row)) return FALSE;
            append_shader(t,"dot(%s.%s,%s.%s)",src[0],sw,row,sw);
        }
        append_shader(t,")");
    } else if (op==D3DSIO_LRP) append_shader(t,fmt,src[0],src[1],src[0],src[2]);
    else if (op==D3DSIO_NRM) append_shader(t,fmt,src[0],src[0],src[0]);
    else if (op==D3DSIO_SINCOS) append_shader(t,fmt,src[0],src[0]);
    else append_shader(t,fmt,src[0],src[1],src[2]);
    if (op==D3DSIO_TEX) {
        if (t->opaque_mask & (1u<<(a[2]&15)))
            append_shader(t,";result.w=1.");
        if ((a[2]&D3DSP_SWIZZLE_MASK)!=D3DSP_NOSWIZZLE) {
            char swizzle[5];
            for (UINT i=0;i<4;++i)
                swizzle[i]="xyzw"[(a[2]>>(16+2*i))&3];
            swizzle[4]=0;
            append_shader(t,";result=result.%s",swizzle);
        }
    }
    append_shader(t,";%s.%s=%s(result.%s);}\n",dst,mask,
                  a[0]&D3DSPDM_SATURATE ? "saturate" : "",mask);
    return !t->failed;
}

static void literal4(d9_translation *t, UINT n, const void *value)
{
    UINT bits[4];
    memcpy(bits,value,sizeof(bits));
    append_shader(t,"c[%u]=asfloat(uint4(%uu,%uu,%uu,%uu));\n",
                  n,bits[0],bits[1],bits[2],bits[3]);
}

static BOOL translate_shader(d9_translation *t, const osvgpu_d3d9_device *dev,
                             const UINT *code, UINT words)
{
    t->sm3 = (code[0]&0xffffu)==0x300u;
    UINT float_regs = t->pixel ? (t->sm3 ? 224 : 32) : 256;
    const float (*constants)[4] = t->pixel ? dev->ps_constants : dev->vs_constants;
    const INT (*ints)[4] = dev->int_constants[t->pixel];
    const BOOL *bools = dev->bool_constants[t->pixel];
    UINT labels[2048] = {0};
    BOOL depth_output=FALSE;
    UINT outputs=0, input_slots=3, output_slots=3;
    for (UINT at=1; at<words;) {
        UINT inst=code[at++], op=inst&0xffff, n=op==D3DSIO_COMMENT ? (inst>>16)&0x7fff : (inst>>24)&15;
        if (n>words-at) return FALSE;
        if (op==D3DSIO_LABEL) {
            if (n!=1 || reg_type(code[at])!=D3DSPR_LABEL) return FALSE;
            UINT label=code[at]&D3DSP_REGNUM_MASK;
            if (label>=ARRAYSIZE(labels) || labels[label]) return FALSE;
            labels[label]=at+1;
        }
        if (t->pixel && n && op!=D3DSIO_COMMENT && reg_type(code[at])==D3DSPR_DEPTHOUT) depth_output=TRUE;
        if (op!=D3DSIO_COMMENT && n && reg_type(code[at])==D3DSPR_COLOROUT &&
            (code[at]&D3DSP_REGNUM_MASK)<4) outputs |= 1u<<(code[at]&D3DSP_REGNUM_MASK);
        if (op==D3DSIO_DCL && n==2) {
            UINT type=reg_type(code[at+1]), idx=code[at+1]&D3DSP_REGNUM_MASK;
            int slot;
            if (t->pixel && !t->sm3)
                slot=semantic_slot(type==D3DSPR_TEXTURE ? D3DDECLUSAGE_TEXCOORD : D3DDECLUSAGE_COLOR,idx);
            else slot=semantic_slot(code[at]&15,(code[at]>>16)&15);
            if (slot>=0 && type!=D3DSPR_SAMPLER) {
                if (type==D3DSPR_OUTPUT) { if ((UINT)slot>=output_slots) output_slots=(UINT)slot+1; }
                else if ((UINT)slot>=input_slots) input_slots=(UINT)slot+1;
            }
        }
        if (!t->pixel && !t->sm3 && n && op!=D3DSIO_COMMENT) {
            UINT type=reg_type(code[at]), idx=code[at]&D3DSP_REGNUM_MASK;
            int slot=type==D3DSPR_ATTROUT ? semantic_slot(D3DDECLUSAGE_COLOR,idx) :
                type==D3DSPR_OUTPUT ? semantic_slot(D3DDECLUSAGE_TEXCOORD,idx) : -1;
            if (slot>=0 && (UINT)slot>=output_slots) output_slots=(UINT)slot+1;
        }
        at+=n;
    }
    if ((t->fixed_fog || t->fixed_specular) && input_slots<4) input_slots=4;
    t->input_slots=input_slots;
    for (UINT i=0;i<16;++i)
        append_shader(t,"Texture2D tex%u:register(t%u);SamplerState samp%u:register(s%u);",i,i,i,i);
    for (UINT i=0;i<16;++i) {
        const volume_shader *v=&t->vol[i];
        if (!v->atlas) continue;
        append_shader(t,"float voxel%u(int3 p){",i);
        const UINT dims[]={v->w,v->h,v->d};
        for (UINT a=0;a<3;++a) {
            char c="xyz"[a]; UINT n=dims[a];
            if (v->address[a]==D3DTADDRESS_CLAMP) append_shader(t,"p.%c=clamp(p.%c,0,%u);",c,c,n-1);
            else {
                UINT period=v->address[a]==D3DTADDRESS_MIRROR ? 2*n : n;
                append_shader(t,"p.%c=((p.%c%%%d)+%d)%%%d;",c,c,period,period,period);
                if (period!=n) append_shader(t,"p.%c=min(p.%c,%u-p.%c);",c,c,period-1,c);
            }
        }
        append_shader(t,"uint b=(p.z*%u+p.y)*%u+p.x;uint k=b>>2;"
            "float4 raw=tex%u.Load(int3(k%%%u,k/%u,0)).bgra;return raw[b&3];}"
            "float4 volume%u(float3 uv){float3 p=uv*float3(%u,%u,%u);",v->h,v->w,i,v->atlas,v->atlas,i,v->w,v->h,v->d);
        if (v->min_linear!=v->mag_linear) append_shader(t,
            "float3 dx=ddx(p),dy=ddy(p);if((max(dot(dx,dx),dot(dy,dy))>1.)==%s)"
            "return float4(voxel%u(int3(floor(p))),0,0,1);",v->min_linear?"false":"true",i);
        if (!v->min_linear && !v->mag_linear)
            append_shader(t,"return float4(voxel%u(int3(floor(p))),0,0,1);}",i);
        else {
            append_shader(t,"p-=0.5;int3 q=int3(floor(p));float3 f=frac(p);float c=0.;");
            for (UINT j=0;j<8;++j)
                append_shader(t,"c+=voxel%u(q+int3(%u,%u,%u))*%s*%s*%s;",i,j&1,(j>>1)&1,j>>2,
                    j&1?"f.x":"(1-f.x)",j&2?"f.y":"(1-f.y)",j&4?"f.z":"(1-f.z)");
            append_shader(t,"return float4(c,0,0,1);}");
        }
    }
    append_shader(t,"float2 cubeUV(float3 d,float edge){float3 a=abs(d);float2 q;float f;"
        "if(a.x>=a.y && a.x>=a.z){q=float2(d.x>=0?-d.z:d.z,-d.y)/a.x;f=d.x>=0?0:1;}"
        "else if(a.y>=a.z){q=float2(d.x,d.y>=0?d.z:-d.z)/a.y;f=d.y>=0?2:3;}"
        "else{q=float2(d.z>=0?d.x:-d.x,-d.y)/a.z;f=d.z>=0?4:5;}"
        "float h=0.5/edge;q=clamp(q*.5+.5,h,1.-h);return float2(q.x,(q.y+f)/6.);}"
        "struct V{float4 pos:%s;float4 col:TEXCOORD1;float4 uv:TEXCOORD2;",
        t->pixel?"SV_Position":"TEXCOORD0");
    for (UINT i=3;i<input_slots;++i) {
        const char *field = i==3 ? "col1" : d9_semantic(D3DDECLUSAGE_TEXCOORD,i-3,TRUE,FALSE)+2;
        append_shader(t,"float4 %s:TEXCOORD%u;",field,i);
    }
    append_shader(t,"};struct O{");
    if (t->pixel) {
        if (depth_output) append_shader(t,"float depth:SV_Depth;");
        for (UINT i=0;i<4;++i) if (outputs&(1u<<i)) append_shader(t,"float4 c%u:SV_Target%u;",i,i);
    } else {
        append_shader(t,"float4 pos:SV_Position;float4 col:TEXCOORD1;float4 uv:TEXCOORD2;");
        for (UINT i=3;i<output_slots;++i) {
            const char *field=i==3?"col1":d9_semantic(D3DDECLUSAGE_TEXCOORD,i-3,FALSE,FALSE)+2;
            append_shader(t,"float4 %s:TEXCOORD%u;",field,i);
        }
    }
    append_shader(t,"}; O main(V v){O o=(O)0;float4 pixelDepth=0.;float4 r[32],c[%u];int4 iv[16];bool bv[16];\n",float_regs);
    for (UINT i=0; i<float_regs; ++i) literal4(t,i,constants[i]);
    for (UINT i=0;i<16;++i)
        append_shader(t,"iv[%u]=int4(%d,%d,%d,%d);bv[%u]=%s;\n",i,
            ints[i][0],ints[i][1],ints[i][2],ints[i][3],i,bools[i]?"true":"false");
    UINT blocks[16]={0}, depth=0, instructions=0;
    struct { UINT resume, blocks; } calls[4];
    UINT call_depth=0;
    for (UINT at=1; at<words;) {
        UINT inst=code[at++], op=inst&0xffffu, n=(inst>>24)&15;
        if (op==D3DSIO_COMMENT) {
            UINT skip=(inst>>16)&0x7fff;
            if (skip>words-at) return FALSE;
            at+=skip; continue;
        }
        if (inst==D3DSIO_END) {
            if (depth_output) append_shader(t,"o.depth=pixelDepth.x;");
            if (t->fixed_specular) append_shader(t,"o.c0.rgb=saturate(o.c0.rgb+v.col1.rgb);");
            if (t->fixed_fog) {
                UINT c=dev->states[D3DDDIRS_FOGCOLOR];
                append_shader(t,"o.c0.rgb=lerp(float3(%u.,%u.,%u.)/255.,o.c0.rgb,saturate(v.col1.a));",
                              (c>>16)&255,(c>>8)&255,c&255);
            }
            if (t->pixel && (t->targets & 1) && dev->states[D3DDDIRS_ALPHATESTENABLE]) {
                const char *op[] = {NULL,"false","<","==","<=",">","!=",">=","true"};
                UINT f=dev->states[D3DDDIRS_ALPHAFUNC];
                if (!f || f>8) return FALSE;
                if (f==D3DCMP_NEVER) append_shader(t,"discard;");
                else if (f!=D3DCMP_ALWAYS) append_shader(t,"if(!(floor(saturate(o.c0.a)*255.+.5)%s%u.))discard;",
                    op[f],dev->states[D3DDDIRS_ALPHAREF]&255);
            }
            append_shader(t,"return o;}");
            return at==words && !call_depth && !depth && !t->failed && (!t->pixel || t->targets || depth_output);
        }
        if ((inst&0xf0000000u) || n>words-at || ++instructions>512) return FALSE;
        const UINT *a=code+at;
        at+=n;
        if (op==D3DSIO_CALL) {
            if (n!=1 || reg_type(a[0])!=D3DSPR_LABEL ||
                call_depth>=(t->sm3 ? ARRAYSIZE(calls) : 1u)) return FALSE;
            UINT label=a[0]&D3DSP_REGNUM_MASK;
            if (label>=ARRAYSIZE(labels) || labels[label]<=at) return FALSE;
            calls[call_depth].resume=at;
            calls[call_depth++].blocks=depth;
            at=labels[label];
        } else if (op==D3DSIO_RET) {
            if (n) return FALSE;
            if (call_depth) {
                if (depth!=calls[--call_depth].blocks) return FALSE;
                at=calls[call_depth].resume;
            } else {
                if (depth || code[words-1]!=D3DSIO_END) return FALSE;
                at=words-1;
            }
        } else if (op==D3DSIO_TEXKILL) {
            char reg[32];
            if (!t->pixel || n!=1 || !shader_reg(t,a[0],FALSE,reg)) return FALSE;
            append_shader(t,"clip(%s.xyz);",reg);
        } else if (op==D3DSIO_DCL) {
            if (n!=2 || !shader_decl(t,a[0],a[1])) return FALSE;
        } else if (op==D3DSIO_DEF || op==D3DSIO_DEFI || op==D3DSIO_DEFB) {
            if (n!=(op==D3DSIO_DEFB?2u:5u)) return FALSE;
            UINT reg=a[0]&D3DSP_REGNUM_MASK;
            UINT type=reg_type(a[0]);
            if (op==D3DSIO_DEF && type==D3DSPR_CONST && reg<float_regs) literal4(t,reg,a+1);
            else if (op==D3DSIO_DEFI && type==D3DSPR_CONSTINT && reg<16)
                append_shader(t,"iv[%u]=asint(uint4(%uu,%uu,%uu,%uu));",reg,a[1],a[2],a[3],a[4]);
            else if (op==D3DSIO_DEFB && type==D3DSPR_CONSTBOOL && reg<16)
                append_shader(t,"bv[%u]=%s;",reg,a[1]?"true":"false");
            else return FALSE;
        } else if (op==D3DSIO_IF || op==D3DSIO_REP) {
            if (n!=1 || depth==ARRAYSIZE(blocks) || (a[0]&D3DSP_REGNUM_MASK)>=16 ||
                a[0]&D3DSHADER_ADDRESSMODE_MASK) return FALSE;
            UINT reg=a[0]&D3DSP_REGNUM_MASK;
            if (op==D3DSIO_IF && reg_type(a[0])==D3DSPR_CONSTBOOL) {
                UINT mod=a[0]&D3DSP_SRCMOD_MASK;
                if (mod && mod!=D3DSPSM_NOT) return FALSE;
                append_shader(t,"if(%sbv[%u]){",mod?"!":"",reg);
            } else if (op==D3DSIO_REP && reg_type(a[0])==D3DSPR_CONSTINT && !(a[0]&D3DSP_SRCMOD_MASK))
                append_shader(t,"[loop] for(int step%u=0;step%u<iv[%u].x;++step%u){",depth,depth,reg,depth);
            else return FALSE;
            blocks[depth++]=op;
        } else if (op==D3DSIO_ELSE) {
            if (n || !depth || blocks[depth-1]!=D3DSIO_IF) return FALSE;
            blocks[depth-1]=op; append_shader(t,"}else{");
        } else if (op==D3DSIO_ENDIF || op==D3DSIO_ENDREP) {
            if (n || !depth || (op==D3DSIO_ENDREP)!=(blocks[depth-1]==D3DSIO_REP)) return FALSE;
            --depth; append_shader(t,"}");
        } else if (op!=D3DSIO_NOP || n) {
            if (!shader_alu(t,inst,a,n)) return FALSE;
        }
    }
    return FALSE;
}
