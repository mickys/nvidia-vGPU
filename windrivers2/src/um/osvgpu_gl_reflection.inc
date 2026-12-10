CoreProgram *linked_program(GLuint id)
{
    auto &s=current->programmable;
    auto it=s.programs.find(id);
    if(it==s.programs.end() || !it->second.linked) {set_error(GL_INVALID_OPERATION);return nullptr;}
    return &it->second;
}
GLenum reflection_type(const std::string &name)
{
    static const std::map<std::string,GLenum> types={{"float",GL_FLOAT},{"vec2",GL_FLOAT_VEC2},{"vec3",GL_FLOAT_VEC3},
        {"vec4",GL_FLOAT_VEC4},{"int",GL_INT},{"mat3",GL_FLOAT_MAT3},{"mat4",GL_FLOAT_MAT4},{"bool",GL_BOOL}};
    auto it=types.find(name);return it==types.end()?0:it->second;
}
void APIENTRY coreGetUniformIndices(GLuint id,GLsizei n,const GLchar *const *names,GLuint *indices)
{
    if(n<0){set_error(GL_INVALID_VALUE);return;}
    auto p=linked_program(id);if(!p)return;
    for(GLsizei i=0;i<n;++i) {
        auto loc=p->locations.find(names[i]);
        if(loc!=p->locations.end()){indices[i]=GLuint(loc->second);continue;}
        auto it=std::find_if(p->members.begin(),p->members.end(),[&](auto &m){return m.name==names[i];});
        indices[i]=it==p->members.end()?GL_INVALID_INDEX:GLuint(p->uniforms.size()+(it-p->members.begin()));
    }
}
std::string uniform_name(const CoreProgram &p,GLuint index)
{
    if(index>=p.uniforms.size()) return p.members[index-p.uniforms.size()].name;
    for(auto &loc:p.locations) if(GLuint(loc.second)==index)return loc.first;
    return {};
}
void APIENTRY coreGetActiveUniformName(GLuint id,GLuint index,GLsizei size,GLsizei *len,GLchar *out)
{
    auto p=linked_program(id);if(!p)return;
    if(index>=p->uniforms.size()+p->members.size()){set_error(GL_INVALID_VALUE);return;}
    shader_log(uniform_name(*p,index),size,len,out);
}
void APIENTRY coreGetActiveUniformsiv(GLuint id,GLsizei n,const GLuint *indices,GLenum name,GLint *out)
{
    if(n<0){set_error(GL_INVALID_VALUE);return;}
    auto p=linked_program(id);if(!p)return;
    for(GLsizei i=0;i<n;++i) {
        GLuint j=indices[i];
        if(j>=p->uniforms.size()+p->members.size()){set_error(GL_INVALID_VALUE);return;}
        auto m=j<p->uniforms.size()?nullptr:&p->members[j-p->uniforms.size()];
        switch(name) {
        case GL_UNIFORM_TYPE:out[i]=m?reflection_type(m->type):p->uniforms[j].type;break;
        case GL_UNIFORM_SIZE:out[i]=m?m->count:1;break;
        case GL_UNIFORM_NAME_LENGTH:out[i]=GLint(uniform_name(*p,j).size()+1);break;
        case GL_UNIFORM_BLOCK_INDEX:out[i]=m?GLint(std::find(p->blocks.begin(),p->blocks.end(),m->block)-p->blocks.begin()):-1;break;
        case GL_UNIFORM_OFFSET:out[i]=m?int(m->offset):-1;break;
        case GL_UNIFORM_MATRIX_STRIDE:out[i]=m?(m->type.rfind("mat",0)==0?16:0):-1;break;
        case GL_UNIFORM_ARRAY_STRIDE:out[i]=m?int(m->stride):-1;break;
        case GL_UNIFORM_IS_ROW_MAJOR:out[i]=0;break;
        default:set_error(GL_INVALID_ENUM);return;
        }
    }
}
void APIENTRY coreGetActiveUniformBlockName(GLuint id,GLuint block,GLsizei size,GLsizei *len,GLchar *out)
{
    auto p=linked_program(id);if(!p)return;
    if(block>=p->blocks.size()){set_error(GL_INVALID_VALUE);return;}
    shader_log(p->blocks[block],size,len,out);
}
void APIENTRY coreGetActiveUniformBlockiv(GLuint id,GLuint index,GLenum name,GLint *out)
{
    auto p=linked_program(id);if(!p)return;
    if(index>=p->blocks.size()){set_error(GL_INVALID_VALUE);return;}
    const auto &block=p->blocks[index];
    switch(name) {
    case GL_UNIFORM_BLOCK_BINDING:*out=p->block_bindings[index];break;
    case GL_UNIFORM_BLOCK_NAME_LENGTH:*out=GLint(block.size()+1);break;
    case GL_UNIFORM_BLOCK_DATA_SIZE:*out=p->block_sizes.at(block);break;
    case GL_UNIFORM_BLOCK_ACTIVE_UNIFORMS:case GL_UNIFORM_BLOCK_ACTIVE_UNIFORM_INDICES:{
        GLint n=0;
        for(size_t j=0;j<p->members.size();++j) if(p->members[j].block==block) {
            if(name==GL_UNIFORM_BLOCK_ACTIVE_UNIFORM_INDICES)out[n]=GLint(p->uniforms.size()+j);
            ++n;
        }
        if(name==GL_UNIFORM_BLOCK_ACTIVE_UNIFORMS)*out=n;
        break;
    }
    case GL_UNIFORM_BLOCK_REFERENCED_BY_VERTEX_SHADER:*out=p->vs.sizes.count(block)!=0;break;
    case GL_UNIFORM_BLOCK_REFERENCED_BY_FRAGMENT_SHADER:*out=p->fs.sizes.count(block)!=0;break;
    case GL_UNIFORM_BLOCK_REFERENCED_BY_GEOMETRY_SHADER:*out=0;break;
    default:set_error(GL_INVALID_ENUM);
    }
}
void APIENTRY coreGetIntegeri_v(GLenum name,GLuint index,GLint *out)
{
    auto &s=current->programmable;
    if(index>=s.uniform_bindings.size()){set_error(GL_INVALID_VALUE);return;}
    auto &r=s.uniform_bindings[index];
    if(name==GL_UNIFORM_BUFFER_BINDING)*out=r.buffer;
    else if(name==GL_UNIFORM_BUFFER_START)*out=GLint(r.offset);
    else if(name==GL_UNIFORM_BUFFER_SIZE)*out=!r.buffer?0:GLint(r.size==SIZE_MAX?s.buffers.at(r.buffer).size():r.size);
    else set_error(GL_INVALID_ENUM);
}
void reap_shaders()
{
    auto &s=current->programmable;
    for(auto it=s.shaders.begin();it!=s.shaders.end();) {
        if(it->second.deleted && std::none_of(s.programs.begin(),s.programs.end(),[&](auto &p){
            return p.second.vertex==it->first || p.second.fragment==it->first;
        })) it=s.shaders.erase(it);
        else ++it;
    }
}
void APIENTRY coreDeleteShader(GLuint id)
{
    if(!id)return;
    auto &s=current->programmable;
    if(!s.shaders.count(id)){set_error(GL_INVALID_VALUE);return;}
    s.shaders[id].deleted=true;reap_shaders();
}
void APIENTRY coreDeleteProgram(GLuint id)
{
    if(!id)return;
    auto &s=current->programmable;
    if(!s.programs.count(id)){set_error(GL_INVALID_VALUE);return;}
    if(s.program==id)s.programs[id].deleted=true;
    else {s.programs.erase(id);reap_shaders();}
}
void APIENTRY coreDetachShader(GLuint id,GLuint shader)
{
    auto &s=current->programmable;
    if(!s.programs.count(id)||!s.shaders.count(shader)){set_error(GL_INVALID_VALUE);return;}
    auto &p=s.programs.at(id);
    if(p.vertex==shader)p.vertex=0;
    else if(p.fragment==shader)p.fragment=0;
    else {set_error(GL_INVALID_OPERATION);return;}
    reap_shaders();
}
