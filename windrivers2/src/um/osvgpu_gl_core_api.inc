GLuint core_buffer(GLenum target)
{
    auto &s=current->programmable;
    if(target==GL_ARRAY_BUFFER) return s.buffer;
    if(target==GL_ELEMENT_ARRAY_BUFFER) return s.elements[s.vao];
    if(target==GL_UNIFORM_BUFFER) return s.ubo;
    set_error(GL_INVALID_ENUM);return 0;
}
bool buffer_range(GLuint id, GLintptr offset, GLsizeiptr length)
{
    auto &s=current->programmable;
    if(!id) {set_error(GL_INVALID_OPERATION); return false;}
    auto size=s.buffers.at(id).size();
    if(offset<0 || length<0 || size_t(offset)>size || size_t(length)>size-size_t(offset)) {
        set_error(GL_INVALID_VALUE);return false;
    }
    if(s.mappings.count(id)) {set_error(GL_INVALID_OPERATION);return false;}
    return true;
}
void APIENTRY coreBufferSubData(GLenum target, GLintptr offset, GLsizeiptr size,const void *data)
{
    auto id=core_buffer(target);
    if(buffer_range(id,offset,size) && data && size) memcpy(current->programmable.buffers.at(id).data()+offset,data,size);
}
void *APIENTRY coreMapBufferRange(GLenum target, GLintptr offset, GLsizeiptr length, GLbitfield flags)
{
    auto id=core_buffer(target);
    if(!buffer_range(id,offset,length)) return nullptr;
    constexpr GLbitfield allowed=GL_MAP_READ_BIT|GL_MAP_WRITE_BIT|GL_MAP_INVALIDATE_RANGE_BIT|
        GL_MAP_INVALIDATE_BUFFER_BIT|GL_MAP_FLUSH_EXPLICIT_BIT|GL_MAP_UNSYNCHRONIZED_BIT;
    if(flags&~allowed) {set_error(GL_INVALID_VALUE);return nullptr;}
    if(!length || !(flags&(GL_MAP_READ_BIT|GL_MAP_WRITE_BIT)) ||
       ((flags&GL_MAP_READ_BIT) && (flags&(GL_MAP_INVALIDATE_BUFFER_BIT|GL_MAP_INVALIDATE_RANGE_BIT|GL_MAP_UNSYNCHRONIZED_BIT))) ||
       ((flags&GL_MAP_FLUSH_EXPLICIT_BIT) && !(flags&GL_MAP_WRITE_BIT))) {set_error(GL_INVALID_OPERATION);return nullptr;}
    auto &s=current->programmable;
    s.mappings[id]={flags,size_t(offset),size_t(length)};
    return s.buffers.at(id).data()+offset;
}
void APIENTRY coreFlushMappedBufferRange(GLenum target, GLintptr offset, GLsizeiptr length)
{
    auto &s=current->programmable;
    auto it=s.mappings.find(core_buffer(target));
    if(it==s.mappings.end() || !(it->second.buffer&GL_MAP_FLUSH_EXPLICIT_BIT)) {set_error(GL_INVALID_OPERATION);return;}
    if(offset<0||length<0||size_t(offset)>it->second.size||size_t(length)>it->second.size-size_t(offset)) set_error(GL_INVALID_VALUE);
}
GLboolean APIENTRY coreUnmapBuffer(GLenum target)
{
    auto id=core_buffer(target);
    if(!current->programmable.mappings.erase(id)) {set_error(GL_INVALID_OPERATION);return GL_FALSE;}
    return GL_TRUE;
}
void APIENTRY coreBindBufferRange(GLenum target,GLuint binding,GLuint id,GLintptr offset,GLsizeiptr size)
{
    auto &s=current->programmable;
    if(target!=GL_UNIFORM_BUFFER) {set_error(GL_INVALID_ENUM);return;}
    if(binding>=s.uniform_bindings.size() || (id && (offset%16 || size<=0))) {set_error(GL_INVALID_VALUE);return;}
    if(id && !s.buffers.count(id)) {set_error(GL_INVALID_OPERATION);return;}
    if(id && !buffer_range(id,offset,size)) return;
    s.uniform_bindings[binding]={id,size_t(offset),size_t(size)};
    s.ubo=id;
}
void APIENTRY coreBindBufferBase(GLenum target, GLuint binding, GLuint id)
{
    auto &s=current->programmable;
    if(target!=GL_UNIFORM_BUFFER) {set_error(GL_INVALID_ENUM);return;}
    if(binding>=s.uniform_bindings.size()) {set_error(GL_INVALID_VALUE);return;}
    if(id && !s.buffers.count(id)) {set_error(GL_INVALID_OPERATION);return;}
    s.uniform_bindings[binding]={id,0,SIZE_MAX}; s.ubo=id;
}
GLuint APIENTRY coreGetUniformBlockIndex(GLuint program,const GLchar *name)
{
    auto &s=current->programmable;
    if(!s.programs.count(program)) {set_error(GL_INVALID_VALUE);return GL_INVALID_INDEX;}
    auto &blocks=s.programs.at(program).blocks;
    auto it=std::find(blocks.begin(),blocks.end(),name);
    return it==blocks.end()?GL_INVALID_INDEX:GLuint(it-blocks.begin());
}
void APIENTRY coreUniformBlockBinding(GLuint program,GLuint index,GLuint binding)
{
    auto &s=current->programmable;
    if(!s.programs.count(program)||index>=s.programs.at(program).blocks.size()||binding>=s.uniform_bindings.size()) {
        set_error(GL_INVALID_VALUE);return;
    }
    s.programs.at(program).block_bindings[index]=binding;
}
void APIENTRY coreActiveTexture(GLenum unit)
{
    auto &s=current->programmable;
    if(unit<GL_TEXTURE0||unit>=GL_TEXTURE0+s.other_units.size()) {set_error(GL_INVALID_ENUM);return;}
    std::swap(current->bound_texture,s.other_units[s.active_unit]);
    s.active_unit=unit-GL_TEXTURE0;
    std::swap(current->bound_texture,s.other_units[s.active_unit]);
}
void APIENTRY coreGenerateMipmap(GLenum target)
{
    if(target!=GL_TEXTURE_2D && target!=GL_TEXTURE_CUBE_MAP) {set_error(GL_INVALID_ENUM);return;}
    ListLock<true> lock(current->list_space->texture_lock);
    auto &s=current->programmable;
    auto ptr=target==GL_TEXTURE_CUBE_MAP?s.cubes[s.active_unit]:&current->texture();
    if(!ptr) {set_error(GL_INVALID_OPERATION);return;}
    auto &tex=*ptr;
    if(tex.typed.count(0)) {tex.generate_levels=true;return;}
    if(!tex.levels[0].rgba) {set_error(GL_INVALID_OPERATION);return;}
    for(unsigned i=1;i<max_texture_levels;++i) {
        auto &src=tex.levels[i-1], &dst=tex.levels[i];
        if(src.width==1 && src.height==1) break;
        unsigned w=std::max(1u,src.width/2),h=std::max(1u,src.height/2);
        auto pixels=new(std::nothrow) GLubyte[size_t(w)*h*4];
        if(!pixels) {set_error(GL_OUT_OF_MEMORY);return;}
        for(unsigned y=0;y<h;++y) for(unsigned x=0;x<w;++x) for(unsigned k=0;k<4;++k) {
            unsigned sum=0;
            for(unsigned dy=0;dy<2;++dy) for(unsigned dx=0;dx<2;++dx)
                sum+=src.rgba[4*(std::min(src.height-1,2*y+dy)*src.width+std::min(src.width-1,2*x+dx))+k];
            pixels[4*(y*w+x)+k]=(sum+2)/4;
        }
        delete[] dst.rgba;dst.rgba=pixels;dst.width=w;dst.height=h;
        dst.format=src.format;dst.requested_format=src.requested_format;
    }
    tex.revision=InterlockedIncrement64(&image_revision);
}
void APIENTRY coreVertexAttribDivisor(GLuint index,GLuint divisor)
{
    auto &s=current->programmable;
    if(index>=16) {set_error(GL_INVALID_VALUE);return;}
    if((!s.vao && current->core)) {set_error(GL_INVALID_OPERATION);return;}
    s.arrays.at(s.vao)[index].divisor=divisor;
}
unsigned attrib_width(GLenum type)
{
    if(type==GL_BYTE||type==GL_UNSIGNED_BYTE) return 1;
    if(type==GL_SHORT||type==GL_UNSIGNED_SHORT||type==GL_HALF_FLOAT) return 2;
    if(type==GL_DOUBLE) return 8;
    if(type==GL_FIXED||type==GL_INT||type==GL_UNSIGNED_INT||type==GL_FLOAT||type==GL_INT_2_10_10_10_REV||type==GL_UNSIGNED_INT_2_10_10_10_REV) return 4;
    return 0;
}
bool packed_attrib(GLenum t) { return t==GL_INT_2_10_10_10_REV||t==GL_UNSIGNED_INT_2_10_10_10_REV; }
size_t attrib_bytes(const CoreAttribute &a) { return attrib_width(a.type)*(packed_attrib(a.type)?1:a.components); }
template<class T> T scalar_at(const BYTE *ptr) { T v; memcpy(&v,ptr,sizeof(v));return v; }
template<class T> float attrib_integer(T value,bool norm) {
    if(!norm) return static_cast<float>(value);
    return static_cast<float>(std::max(-1.,double(value)/std::numeric_limits<T>::max()));
}
void read_attribute(const CoreAttribute &a,size_t index,float *out)
{
    auto &s=current->programmable;
    out[0]=out[1]=out[2]=0;out[3]=1;
    if(!a.enabled) return;
    const auto *base=a.buffer?s.buffers.at(a.buffer).data()+a.offset:reinterpret_cast<const BYTE *>(a.offset);
    const auto *ptr=base+(a.divisor?s.instance/a.divisor:index)*a.stride;
    for(int k=0;k<a.components;++k) {
        if(packed_attrib(a.type)) {
            unsigned bits=k==3?2:10,mask=(1u<<bits)-1;
            unsigned raw=(scalar_at<uint32_t>(ptr)>>(10*k))&mask;
            int value=raw;
            bool sign=a.type==GL_INT_2_10_10_10_REV;
            if(sign && (raw&(1u<<(bits-1)))) value-=1<<bits;
            out[k]=a.normalized?std::max(-1.f,float(value)/(sign?mask/2:mask)):float(value);
            continue;
        }
        switch(a.type) {
        case GL_BYTE:out[k]=attrib_integer(scalar_at<int8_t>(ptr),a.normalized);break;
        case GL_UNSIGNED_BYTE:out[k]=attrib_integer(*ptr,a.normalized);break;
        case GL_SHORT:out[k]=attrib_integer(scalar_at<int16_t>(ptr),a.normalized);break;
        case GL_UNSIGNED_SHORT:out[k]=attrib_integer(scalar_at<uint16_t>(ptr),a.normalized);break;
        case GL_INT:out[k]=attrib_integer(scalar_at<int32_t>(ptr),a.normalized);break;
        case GL_UNSIGNED_INT:out[k]=attrib_integer(scalar_at<uint32_t>(ptr),a.normalized);break;
        case GL_FIXED:out[k]=float(scalar_at<int32_t>(ptr))/65536.f;break;
        case GL_FLOAT:out[k]=scalar_at<float>(ptr);break;
        case GL_DOUBLE:out[k]=static_cast<float>(scalar_at<double>(ptr));break;
        case GL_HALF_FLOAT: {
            unsigned raw=scalar_at<uint16_t>(ptr),exp=(raw>>10)&31,frac=raw&1023;
            float v=exp==31?(frac?NAN:INFINITY):std::ldexp(float(frac+(exp?1024:0)),exp?int(exp)-25:-24);
            out[k]=(raw&0x8000)?-v:v;break;
        }}
        ptr+=attrib_width(a.type);
    }
    if(a.bgra) std::swap(out[0],out[2]);
}
bool attrib_in_range(const CoreAttribute &a,size_t last)
{
    if(!a.enabled) return true;
    auto &s=current->programmable;
    if((!a.buffer && (current->core || !a.offset)) || s.mappings.count(a.buffer))return false;
    auto bytes=a.buffer?s.buffers.at(a.buffer).size():SIZE_MAX,width=attrib_bytes(a);
    auto index=a.divisor?s.instance/a.divisor:last;
    return a.offset<=bytes && width<=bytes-a.offset && a.stride && index<=(bytes-a.offset-width)/a.stride;
}
void APIENTRY coreBlendEquation(GLenum mode)
{
    D3D11_BLEND_OP op;
    switch(mode) {
    case GL_FUNC_ADD:op=D3D11_BLEND_OP_ADD;break;
    case GL_FUNC_SUBTRACT:op=D3D11_BLEND_OP_SUBTRACT;break;
    case GL_FUNC_REVERSE_SUBTRACT:op=D3D11_BLEND_OP_REV_SUBTRACT;break;
    case GL_MIN:op=D3D11_BLEND_OP_MIN;break;
    case GL_MAX:op=D3D11_BLEND_OP_MAX;break;
    default:set_error(GL_INVALID_ENUM);return;
    }
    current->programmable.equation=op;current->invalidate_blend_state();
}
void APIENTRY coreBlendFuncSeparate(GLenum src,GLenum dst,GLenum sa,GLenum da)
{
    auto valid=[](GLenum f){return f==GL_ZERO||f==GL_ONE||(f>=GL_SRC_COLOR && f<=GL_SRC_ALPHA_SATURATE);};
    if(!valid(src)||!valid(dst)||!valid(sa)||!valid(da)) {set_error(GL_INVALID_ENUM);return;}
    current->blend_src=src;current->blend_dst=dst;
    current->programmable.src_alpha=sa;current->programmable.dst_alpha=da;
    current->invalidate_blend_state();
}
template<class Update>
void separate_stencil(GLenum face,Update update)
{
    if(face!=GL_FRONT && face!=GL_BACK && face!=GL_FRONT_AND_BACK){set_error(GL_INVALID_ENUM);return;}
    if(face!=GL_BACK)update(current->stencil);
    if(face!=GL_FRONT)update(current->back_stencil);
    current->invalidate_depth_state();
}
void APIENTRY coreStencilFuncSeparate(GLenum face,GLenum func,GLint ref,GLuint mask)
{
    if(func<GL_NEVER || func>GL_ALWAYS){set_error(GL_INVALID_ENUM);return;}
    separate_stencil(face,[&](StencilState &s){s.func=func;s.ref=std::clamp(ref,0,255);s.read_mask=mask;});
}
void APIENTRY coreStencilMaskSeparate(GLenum face,GLuint mask)
{
    separate_stencil(face,[&](StencilState &s){s.write_mask=mask;});
}
void APIENTRY coreStencilOpSeparate(GLenum face,GLenum fail,GLenum zfail,GLenum pass)
{
    if(!stencil_operation(fail)||!stencil_operation(zfail)||!stencil_operation(pass)) {set_error(GL_INVALID_ENUM);return;}
    separate_stencil(face,[&](StencilState &s){s.fail=fail;s.depth_fail=zfail;s.pass=pass;});
}
void APIENTRY coreStencilFunc(GLenum f,GLint ref,GLuint mask){coreStencilFuncSeparate(GL_FRONT_AND_BACK,f,ref,mask);}
void APIENTRY coreStencilMask(GLuint mask){coreStencilMaskSeparate(GL_FRONT_AND_BACK,mask);}
void APIENTRY coreStencilOp(GLenum f,GLenum z,GLenum p){coreStencilOpSeparate(GL_FRONT_AND_BACK,f,z,p);}
void APIENTRY coreGetVertexAttribiv(GLuint index,GLenum name,GLint *v)
{
    auto &s=current->programmable;
    if(index>=16){set_error(GL_INVALID_VALUE);return;}
    if((!s.vao && current->core)){set_error(GL_INVALID_OPERATION);return;}
    auto &a=s.arrays.at(s.vao)[index];
    switch(name) {
    case GL_VERTEX_ATTRIB_ARRAY_DIVISOR:*v=a.divisor;break;
    case GL_VERTEX_ATTRIB_ARRAY_ENABLED:*v=a.enabled;break;
    case GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING:*v=a.buffer;break;
    case GL_VERTEX_ATTRIB_ARRAY_NORMALIZED:*v=a.normalized;break;
    case GL_VERTEX_ATTRIB_ARRAY_TYPE:*v=a.type;break;
    case GL_VERTEX_ATTRIB_ARRAY_SIZE:*v=a.bgra?GL_BGRA:a.components;break;
    case GL_VERTEX_ATTRIB_ARRAY_STRIDE:*v=GLint(a.stride);break;
    default:set_error(GL_INVALID_ENUM);
    }
}
