bool make_query(CoreState::Query &q,D3D11_QUERY kind)
{
    if(!prepare_surface()) return false;
    D3D11_QUERY_DESC desc{kind,0};
    ID3D11Query *object=nullptr;
    if(FAILED(current->drawable->device->CreateQuery(&desc,&object))) {set_error(GL_OUT_OF_MEMORY);return false;}
    if(q.object) q.object->Release();
    q.object=object;q.ended=false;return true;
}
GLsync APIENTRY coreFenceSync(GLenum condition,GLbitfield flags)
{
    if(condition!=GL_SYNC_GPU_COMMANDS_COMPLETE) {set_error(GL_INVALID_ENUM);return nullptr;}
    if(flags) {set_error(GL_INVALID_VALUE);return nullptr;}
    BackendLock lock(current->backend,current->drawable,current->handle);
    std::unique_ptr<CoreState::Query> q(new(std::nothrow) CoreState::Query);
    if(!q || !make_query(*q,D3D11_QUERY_EVENT)) return nullptr;
    current->drawable->immediate->End(q->object);
    GLsync id=reinterpret_cast<GLsync>(q.get());
    current->programmable.fences.emplace(id,std::move(q));
    return id;
}
GLboolean APIENTRY coreIsSync(GLsync id){return current->programmable.fences.count(id)?GL_TRUE:GL_FALSE;}
void APIENTRY coreDeleteSync(GLsync id)
{
    if(id && !current->programmable.fences.erase(id)) set_error(GL_INVALID_VALUE);
}
GLenum APIENTRY coreClientWaitSync(GLsync id,GLbitfield flags,GLuint64 timeout)
{
    auto &s=current->programmable;
    if(!s.fences.count(id) || (flags&~GL_SYNC_FLUSH_COMMANDS_BIT)) {set_error(GL_INVALID_VALUE);return GL_WAIT_FAILED;}
    auto start=GetTickCount64();
    bool waited=false;
    for(;;) {
        HRESULT hr;
        {
            BackendLock lock(current->backend,current->drawable,current->handle);
            auto dc=current->drawable->immediate;
            if(!waited && (flags&GL_SYNC_FLUSH_COMMANDS_BIT)) dc->Flush();
            hr=dc->GetData(s.fences.at(id)->object,nullptr,0,D3D11_ASYNC_GETDATA_DONOTFLUSH);
        }
        if(hr==S_OK) return waited?GL_CONDITION_SATISFIED:GL_ALREADY_SIGNALED;
        if(FAILED(hr)) {set_error(GL_INVALID_OPERATION);return GL_WAIT_FAILED;}
        if(!timeout || (GetTickCount64()-start)*1000000>=timeout) return GL_TIMEOUT_EXPIRED;
        waited=true;Sleep(1);
    }
}
void APIENTRY coreWaitSync(GLsync id,GLbitfield flags,GLuint64 timeout)
{
    // Commands in a context are already ordered behind its own event query.
    if(!coreIsSync(id)||flags||timeout!=GL_TIMEOUT_IGNORED) set_error(GL_INVALID_VALUE);
}
void APIENTRY coreGetSynciv(GLsync id,GLenum name,GLsizei size,GLsizei *len,GLint *values)
{
    if(!coreIsSync(id)||size<0) {set_error(GL_INVALID_VALUE);return;}
    GLint v;
    switch(name) {
    case GL_OBJECT_TYPE:v=GL_SYNC_FENCE;break;
    case GL_SYNC_CONDITION:v=GL_SYNC_GPU_COMMANDS_COMPLETE;break;
    case GL_SYNC_FLAGS:v=0;break;
    case GL_SYNC_STATUS:v=coreClientWaitSync(id,0,0)==GL_ALREADY_SIGNALED?GL_SIGNALED:GL_UNSIGNALED;break;
    default:set_error(GL_INVALID_ENUM);return;
    }
    if(size) *values=v;
    if(len) *len=size?1:0;
}
void APIENTRY coreGenQueries(GLsizei n,GLuint *ids){core_names(current->programmable.queries,n,ids);}
GLboolean APIENTRY coreIsQuery(GLuint id)
{
    auto &q=current->programmable.queries;
    return q.count(id)&&(q.at(id).object || q.at(id).cpu_timer)?GL_TRUE:GL_FALSE;
}
void APIENTRY coreDeleteQueries(GLsizei n,const GLuint *ids)
{
    if(n<0) {set_error(GL_INVALID_VALUE);return;}
    auto &s=current->programmable;
    for(GLsizei i=0;i<n;++i) {
        auto it=s.queries.find(ids[i]);
        if(it==s.queries.end()) continue;
        if(it->second.target && s.active_queries[it->second.target]==ids[i]) {set_error(GL_INVALID_OPERATION);return;}
        s.queries.erase(it);
    }
}
bool valid_query_target(GLenum t){return t==GL_TIME_ELAPSED || t==GL_SAMPLES_PASSED || t==GL_ANY_SAMPLES_PASSED;}
void APIENTRY coreBeginQuery(GLenum t,GLuint id)
{
    auto &s=current->programmable;
    if(!valid_query_target(t)) {set_error(GL_INVALID_ENUM);return;}
    if(!s.queries.count(id)||s.active_queries[t]) {set_error(GL_INVALID_OPERATION);return;}
    auto &q=s.queries.at(id);
    if(q.target && q.target!=t) {set_error(GL_INVALID_OPERATION);return;}
    BackendLock lock(current->backend,current->drawable,current->handle);
    if(t==GL_TIME_ELAPSED) {
        if(!prepare_surface())return;
        auto device=current->drawable->device;
        auto allocate=[&](ID3D11Query **out,D3D11_QUERY kind) {
            D3D11_QUERY_DESC desc{kind,0};
            return *out || SUCCEEDED(device->CreateQuery(&desc,out));
        };
        q.cpu_timer=!(allocate(&q.object,D3D11_QUERY_TIMESTAMP_DISJOINT) &&
                      allocate(&q.start,D3D11_QUERY_TIMESTAMP) && allocate(&q.stop,D3D11_QUERY_TIMESTAMP));
        q.ended=false;
        if(q.cpu_timer) {
            // Adapters without D3D timestamp queries measure submission time.
            QueryPerformanceCounter(&q.cpu_begin);q.target=t;s.active_queries[t]=id;return;
        }
    } else if(!make_query(q,D3D11_QUERY_OCCLUSION)) return;
    q.target=t;s.active_queries[t]=id;current->drawable->immediate->Begin(q.object);
    if(q.start) current->drawable->immediate->End(q.start);
}
void APIENTRY coreEndQuery(GLenum t)
{
    auto &s=current->programmable;
    if(!valid_query_target(t)) {set_error(GL_INVALID_ENUM);return;}
    if(!s.active_queries[t]) {set_error(GL_INVALID_OPERATION);return;}
    BackendLock lock(current->backend,current->drawable,current->handle);
    auto &q=s.queries.at(s.active_queries[t]);
    if(q.cpu_timer)QueryPerformanceCounter(&q.cpu_end);
    else {
        if(q.stop)current->drawable->immediate->End(q.stop);
        current->drawable->immediate->End(q.object);
    }
    q.ended=true;s.active_queries[t]=0;
}
void APIENTRY coreGetQueryiv(GLenum t,GLenum name,GLint *v)
{
    if(!valid_query_target(t)) {set_error(GL_INVALID_ENUM);return;}
    if(name==GL_CURRENT_QUERY) *v=current->programmable.active_queries[t];
    else if(name==GL_QUERY_COUNTER_BITS) *v=t==GL_ANY_SAMPLES_PASSED?1:64;
    else set_error(GL_INVALID_ENUM);
}
template<class T> void query_result(GLuint id,GLenum name,T *v)
{
    if(name!=GL_QUERY_RESULT && name!=GL_QUERY_RESULT_AVAILABLE) {set_error(GL_INVALID_ENUM);return;}
    auto &s=current->programmable;
    if(!s.queries.count(id)||!s.queries.at(id).ended) {set_error(GL_INVALID_OPERATION);return;}
    auto &q=s.queries.at(id);
    if(q.cpu_timer) {
        LARGE_INTEGER hz{};QueryPerformanceFrequency(&hz);
        *v=name==GL_QUERY_RESULT_AVAILABLE?1:T((q.cpu_end.QuadPart-q.cpu_begin.QuadPart)*(1.0e9L/hz.QuadPart));return;
    }
    for(;;) {
        UINT64 result=0;
        HRESULT hr;
        {
            BackendLock lock(current->backend,current->drawable,current->handle);
            auto dc=current->drawable->immediate;
            UINT flags=name==GL_QUERY_RESULT?0:D3D11_ASYNC_GETDATA_DONOTFLUSH;
            if(q.target==GL_TIME_ELAPSED) {
                D3D11_QUERY_DATA_TIMESTAMP_DISJOINT clock{};
                UINT64 begin=0,end=0;
                hr=dc->GetData(q.object,&clock,sizeof(clock),flags);
                if(hr==S_OK) hr=dc->GetData(q.start,&begin,sizeof(begin),flags);
                if(hr==S_OK) hr=dc->GetData(q.stop,&end,sizeof(end),flags);
                if(hr==S_OK && !clock.Disjoint && clock.Frequency && end>=begin)
                    result=UINT64((end-begin)*(1.0e9L/clock.Frequency));
            } else hr=dc->GetData(q.object,&result,sizeof(result),flags);
        }
        if(FAILED(hr)) {set_error(GL_INVALID_OPERATION);return;}
        if(name==GL_QUERY_RESULT_AVAILABLE) {*v=hr==S_OK;return;}
        if(hr==S_OK) {*v=static_cast<T>(q.target==GL_ANY_SAMPLES_PASSED?result!=0:result);return;}
        Sleep(1);
    }
}
void APIENTRY coreGetQueryObjectuiv(GLuint i,GLenum n,GLuint *v){query_result(i,n,v);}
void APIENTRY coreGetQueryObjectiv(GLuint i,GLenum n,GLint *v){query_result(i,n,v);}
void APIENTRY coreGetQueryObjectui64v(GLuint i,GLenum n,GLuint64 *v){query_result(i,n,v);}

void APIENTRY coreDisableVertexAttribArray(GLuint i)
{
    auto &s=current->programmable;
    if(i>=16){set_error(GL_INVALID_VALUE);return;}
    if((!s.vao && current->core)){set_error(GL_INVALID_OPERATION);return;}
    s.arrays.at(s.vao)[i].enabled=false;
}
void APIENTRY coreDeleteVertexArrays(GLsizei n,const GLuint *ids)
{
    auto &s=current->programmable;
    if(n<0){set_error(GL_INVALID_VALUE);return;}
    for(GLsizei i=0;i<n;++i){s.arrays.erase(ids[i]);s.used_arrays.erase(ids[i]);s.elements.erase(ids[i]);if(s.vao==ids[i])s.vao=0;}
}
GLboolean APIENTRY coreIsVertexArray(GLuint id){return current->programmable.used_arrays.count(id)?GL_TRUE:GL_FALSE;}
void APIENTRY coreDeleteBuffers(GLsizei n,const GLuint *ids)
{
    auto &s=current->programmable;
    if(n<0){set_error(GL_INVALID_VALUE);return;}
    for(GLsizei i=0;i<n;++i){
        auto id=ids[i];if(!s.buffers.erase(id))continue;
        s.used_buffers.erase(id);
        if(s.buffer==id)s.buffer=0;
        if(s.ubo==id)s.ubo=0;
        for(auto &binding:s.uniform_bindings) if(binding.buffer==id) binding={};
        for(auto &e:s.elements) if(e.second==id)e.second=0;
        for(auto &vao:s.arrays) for(auto &a:vao.second) if(a.buffer==id)a={};
        s.mappings.erase(id);
    }
}
GLboolean APIENTRY coreIsBuffer(GLuint id){return current->programmable.used_buffers.count(id)?GL_TRUE:GL_FALSE;}
GLint APIENTRY coreGetAttribLocation(GLuint id,const GLchar *name)
{
    auto &s=current->programmable;
    if(!s.programs.count(id)||!s.programs.at(id).linked){set_error(GL_INVALID_OPERATION);return -1;}
    auto &p=s.programs.at(id);
    for(auto &v:p.vs.inputs) if(v.name==name)return v.slot;
    return -1;
}
void APIENTRY coreUniform2f(GLint l,GLfloat x,GLfloat y)
{
    if(auto v=uniform_value(l,GL_FLOAT_VEC2)){v[0]=x;v[1]=y;}
}
void APIENTRY coreUniform3f(GLint l,GLfloat x,GLfloat y,GLfloat z)
{
    if(auto v=uniform_value(l,GL_FLOAT_VEC3)){v[0]=x;v[1]=y;v[2]=z;}
}
void APIENTRY coreUniform1iv(GLint loc,GLsizei count,const GLint *data)
{
    if(count<0){set_error(GL_INVALID_VALUE);return;}
    if(loc==-1 || !count)return;
    auto &s=current->programmable;
    if(!s.program || loc<0){set_error(GL_INVALID_OPERATION);return;}
    auto &values=s.programs.at(s.program).uniforms;
    if(size_t(loc)>=values.size() || unsigned(count)>values[loc].remaining){set_error(GL_INVALID_OPERATION);return;}
    for(int i=0;i<count;++i)coreUniform1i(loc+i,data[i]);
}
void *APIENTRY coreMapBuffer(GLenum target,GLenum access)
{
    auto id=core_buffer(target);
    if(!id){set_error(GL_INVALID_OPERATION);return nullptr;}
    GLbitfield flags=access==GL_READ_ONLY?GL_MAP_READ_BIT:access==GL_WRITE_ONLY?GL_MAP_WRITE_BIT:
        access==GL_READ_WRITE?GL_MAP_READ_BIT|GL_MAP_WRITE_BIT:0;
    if(!flags){set_error(GL_INVALID_ENUM);return nullptr;}
    return coreMapBufferRange(target,0,current->programmable.buffers.at(id).size(),flags);
}
void APIENTRY coreClearDepthf(GLfloat depth){clear_depth(depth);}
