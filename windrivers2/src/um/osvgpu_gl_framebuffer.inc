// The texture namespace keeps CPU-side RGBA8 levels. Stage a level into a
// D3D11 render target for submission and publish its pixels back afterwards.
void APIENTRY coreGenFramebuffers(GLsizei n, GLuint *ids)
{
    core_names(current->programmable.framebuffers,n,ids);
}
void APIENTRY coreGenRenderbuffers(GLsizei n, GLuint *ids)
{
    core_names(current->programmable.depths,n,ids);
}
void APIENTRY coreDeleteFramebuffers(GLsizei count, const GLuint *ids)
{
    if (count < 0) { set_error(GL_INVALID_VALUE); return; }
    auto &s = current->programmable;
    ListLock<true> lock(current->list_space->texture_lock);
    for (GLsizei i = 0; i < count; ++i) {
        auto it = s.framebuffers.find(ids[i]);
        if (it == s.framebuffers.end()) continue;
        if (s.draw_fbo == ids[i]) s.draw_fbo = 0;
        if (s.read_fbo == ids[i]) s.read_fbo = 0;
        for(auto t:it->second.colors) if(t) t->release();
        s.framebuffers.erase(it);
    }
}
void APIENTRY coreDeleteRenderbuffers(GLsizei count, const GLuint *ids)
{
    if (count < 0) { set_error(GL_INVALID_VALUE); return; }
    auto &s = current->programmable;
    for (GLsizei i = 0; i < count; ++i) {
        if (!s.depths.erase(ids[i])) continue;
        if (s.renderbuffer == ids[i]) s.renderbuffer = 0;
        for (auto &f : s.framebuffers) {
            if(f.second.depth==ids[i]) f.second.depth=0;
            for(auto &rb:f.second.color_rb) if(rb==ids[i]) rb=0;
        }
    }
}
GLuint *framebuffer_binding(GLenum target)
{
    auto &s = current->programmable;
    if (target == GL_FRAMEBUFFER || target == GL_DRAW_FRAMEBUFFER) return &s.draw_fbo;
    if (target == GL_READ_FRAMEBUFFER) return &s.read_fbo;
    set_error(GL_INVALID_ENUM); return nullptr;
}
void APIENTRY coreBindFramebuffer(GLenum target, GLuint id)
{
    auto &s = current->programmable;
    auto binding = framebuffer_binding(target);
    if (!binding) return;
    if (id && !s.framebuffers.count(id)) { set_error(GL_INVALID_OPERATION); return; }
    *binding = id;
    if (target == GL_FRAMEBUFFER) s.read_fbo = id;
}
void APIENTRY coreBindRenderbuffer(GLenum target, GLuint id)
{
    auto &s = current->programmable;
    if (target != GL_RENDERBUFFER) { set_error(GL_INVALID_ENUM); return; }
    if (id && !s.depths.count(id)) { set_error(GL_INVALID_OPERATION); return; }
    s.renderbuffer = id;
}
void APIENTRY coreRenderbufferStorageMultisample(GLenum target, GLsizei samples, GLenum format, GLsizei w, GLsizei h)
{
    auto &s = current->programmable;
    if (target != GL_RENDERBUFFER || (format != GL_DEPTH_COMPONENT24 && format != GL_DEPTH_COMPONENT16 && format!=GL_RGBA8)) {
        set_error(GL_INVALID_ENUM); return;
    }
    if (!s.renderbuffer) { set_error(GL_INVALID_OPERATION); return; }
    if (samples<0 || samples>4 || w < 0 || h < 0 || w > max_texture_size || h > max_texture_size) { set_error(GL_INVALID_VALUE); return; }
    auto &z = s.depths.at(s.renderbuffer);
    BackendLock lock(current->backend,current->drawable,current->handle);
    if (!prepare_surface()) return;
    ID3D11DepthStencilView *view = nullptr;
    ID3D11RenderTargetView *color=nullptr;
    if (w && h) {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width=w; desc.Height=h; desc.MipLevels=desc.ArraySize=desc.SampleDesc.Count=1;
        desc.Format=format==GL_DEPTH_COMPONENT16 ? DXGI_FORMAT_D16_UNORM : DXGI_FORMAT_D24_UNORM_S8_UINT;
        desc.SampleDesc.Count=std::max(1,samples);
        desc.BindFlags=D3D11_BIND_DEPTH_STENCIL;
        if(format==GL_RGBA8) { desc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;desc.BindFlags=D3D11_BIND_RENDER_TARGET; }
        auto device=current->drawable->device;
        ID3D11Texture2D *storage=nullptr;
        HRESULT hr=device->CreateTexture2D(&desc,nullptr,&storage);
        if (SUCCEEDED(hr)) {
            hr=format==GL_RGBA8 ? device->CreateRenderTargetView(storage,nullptr,&color) : device->CreateDepthStencilView(storage,nullptr,&view);
            storage->Release();
        }
        if (FAILED(hr)) { set_error(GL_OUT_OF_MEMORY); return; }
    }
    if (z.view) z.view->Release();
    if(z.color) z.color->Release();
    z.view=view;z.color=color;z.width=w;z.height=h;z.samples=std::max(1,samples);
}
void APIENTRY coreRenderbufferStorage(GLenum t,GLenum f,GLsizei w,GLsizei h)
{
    coreRenderbufferStorageMultisample(t,0,f,w,h);
}
void APIENTRY coreDrawBuffers(GLsizei n,const GLenum *bufs)
{
    if(n<0||n>8) {set_error(GL_INVALID_VALUE);return;}
    auto &s=current->programmable;
    if(!s.draw_fbo) {
        if(n>1){set_error(GL_INVALID_OPERATION);return;}
        draw_buffer(n?bufs[0]:GL_NONE);return;
    }
    std::array<GLenum,8> slots{};
    for(GLsizei i=0;i<n;++i) {
        auto b=bufs[i];
        if(b!=GL_NONE && (b<GL_COLOR_ATTACHMENT0 || b>=GL_COLOR_ATTACHMENT0+8 ||
           std::find(slots.begin(),slots.begin()+i,b)!=slots.begin()+i)) {set_error(GL_INVALID_OPERATION);return;}
        slots[i]=b;
    }
    s.framebuffers.at(s.draw_fbo).draws=slots;
}
void APIENTRY coreFramebufferTexture2D(GLenum target, GLenum attachment, GLenum textarget, GLuint id, GLint level)
{
    auto binding=framebuffer_binding(target);
    if (!binding) return;
    if (!*binding) { set_error(GL_INVALID_OPERATION); return; }
    if (attachment<GL_COLOR_ATTACHMENT0 || attachment>=GL_COLOR_ATTACHMENT0+8 || textarget!=GL_TEXTURE_2D) { set_error(GL_INVALID_ENUM); return; }
    if (level!=0) { set_error(GL_INVALID_VALUE); return; }
    ListLock<true> lock(current->list_space->texture_lock);
    Texture *texture = id ? *find_texture(id) : nullptr;
    if (id && (!texture || texture->target != GL_TEXTURE_2D)) {
        set_error(GL_INVALID_OPERATION); return;
    }
    auto &f=current->programmable.framebuffers.at(*binding);
    auto slot=attachment-GL_COLOR_ATTACHMENT0;
    f.color_rb[slot]=0;
    auto &attachment_texture=f.colors[slot];
    if (texture) ++texture->refs;
    if (attachment_texture) attachment_texture->release();
    attachment_texture = texture;
}
void APIENTRY coreFramebufferRenderbuffer(GLenum target, GLenum attachment, GLenum rbtarget, GLuint id)
{
    auto binding=framebuffer_binding(target);
    if (!binding) return;
    auto &s=current->programmable;
    if (!*binding || (id && !s.depths.count(id))) { set_error(GL_INVALID_OPERATION); return; }
    if ((attachment!=GL_DEPTH_ATTACHMENT && (attachment<GL_COLOR_ATTACHMENT0 || attachment>=GL_COLOR_ATTACHMENT0+8)) || rbtarget!=GL_RENDERBUFFER) { set_error(GL_INVALID_ENUM); return; }
    auto &f=s.framebuffers.at(*binding);
    if(attachment==GL_DEPTH_ATTACHMENT) f.depth=id;
    else {
        unsigned slot=attachment-GL_COLOR_ATTACHMENT0;
        ListLock<true> lock(current->list_space->texture_lock);
        if(f.colors[slot]) f.colors[slot]->release();
        f.colors[slot]=nullptr;f.color_rb[slot]=id;
    }
}
// Caller holds the texture lock.
GLenum framebuffer_status(GLuint id)
{
    if (!id) return GL_FRAMEBUFFER_COMPLETE;
    auto &s=current->programmable;
    auto &f=s.framebuffers.at(id);
    UINT width=0,height=0,samples=0;
    auto extent=[&](UINT w,UINT h,UINT n) {
        if(!width) {width=w;height=h;samples=n;}
        return width==w && height==h && samples==n;
    };
    for(unsigned i=0;i<8;++i) {
        if(auto t=f.colors[i]) {
            auto &im=t->levels[0];
            if(!im.rgba || !extent(im.width,im.height,1)) return GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT;
        } else if(auto rb=f.color_rb[i]) {
            auto &c=s.depths.at(rb);
            if(!c.color || !extent(c.width,c.height,c.samples)) return GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT;
        }
    }
    if(f.depth) {
        auto &z=s.depths.at(f.depth);
        if(!z.view||!extent(z.width,z.height,z.samples)) return GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT;
    }
    if(!width) return GL_FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT;
    for(auto sel:f.draws) if(sel && !f.colors[sel-GL_COLOR_ATTACHMENT0] && !f.color_rb[sel-GL_COLOR_ATTACHMENT0])
        return GL_FRAMEBUFFER_INCOMPLETE_DRAW_BUFFER;
    if(f.read && !f.colors[f.read-GL_COLOR_ATTACHMENT0] && !f.color_rb[f.read-GL_COLOR_ATTACHMENT0])
        return GL_FRAMEBUFFER_INCOMPLETE_READ_BUFFER;
    return GL_FRAMEBUFFER_COMPLETE;
}
GLenum APIENTRY coreCheckFramebufferStatus(GLenum target)
{
    auto binding=framebuffer_binding(target);
    if (!binding) return 0;
    ListLock<false> lock(current->list_space->texture_lock);
    return framebuffer_status(*binding);
}

struct CoreSurface {
    ID3D11Texture2D *target=nullptr, *readback=nullptr;
    ID3D11RenderTargetView *view=nullptr;
    ~CoreSurface() {
        if (view) view->Release();
        if (target) target->Release();
        if (readback) readback->Release();
    }
};
bool load_surface(CoreSurface &surface,Texture *texture,CoreState::Depth *rb,UINT &w,UINT &h)
{
    auto &d=*current->drawable;
    D3D11_TEXTURE2D_DESC desc{};
    desc.MipLevels=desc.ArraySize=desc.SampleDesc.Count=1;
    desc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;desc.BindFlags=D3D11_BIND_RENDER_TARGET;
    HRESULT hr=S_OK;
    if(rb) {
        w=rb->width;h=rb->height;
        surface.view=rb->color;surface.view->AddRef();
        ID3D11Resource *res=nullptr;surface.view->GetResource(&res);
        surface.target=static_cast<ID3D11Texture2D *>(res);
    } else {
        auto &image=texture->levels[0];w=image.width;h=image.height;
        std::vector<BYTE> rows(size_t(w)*h*4);
        for(UINT y=0;y<h;++y) memcpy(rows.data()+size_t(h-1-y)*w*4,image.rgba+size_t(y)*w*4,w*4);
        D3D11_SUBRESOURCE_DATA data{rows.data(),w*4,0};desc.Width=w;desc.Height=h;
        hr=d.device->CreateTexture2D(&desc,&data,&surface.target);
        if(SUCCEEDED(hr)) hr=d.device->CreateRenderTargetView(surface.target,nullptr,&surface.view);
    }
    desc.Width=w;desc.Height=h;desc.BindFlags=0;desc.Usage=D3D11_USAGE_STAGING;desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    if(SUCCEEDED(hr)) hr=d.device->CreateTexture2D(&desc,nullptr,&surface.readback);
    if(FAILED(hr)) set_error(GL_OUT_OF_MEMORY);
    return SUCCEEDED(hr);
}
template<class Operation>
void core_target(GLuint id,bool write,Operation operation)
{
    if(!id) {operation();return;}
    auto &s=current->programmable;
    BackendLock backend(current->backend,current->drawable,current->handle);
    if(!prepare_surface()) return;
    auto &d=*current->drawable;
    auto f=s.framebuffers.at(id);
    std::array<CoreSurface,8> surfaces{};
    std::array<Texture *,8> textures{};
    std::array<LONG64,8> revisions{};
    UINT width=0,height=0,used=1;
    std::array<ID3D11RenderTargetView *,8> views{};
    {
        ListLock<false> lock(current->list_space->texture_lock);
        if(framebuffer_status(id)!=GL_FRAMEBUFFER_COMPLETE) {set_error(GL_INVALID_FRAMEBUFFER_OPERATION);return;}
        for(unsigned i=0;i<(write?8u:1u);++i) {
            auto sel=write?f.draws[i]:f.read;
            if(sel==GL_NONE) continue;
            unsigned a=sel-GL_COLOR_ATTACHMENT0;
            textures[i]=f.colors[a];
            auto rb=f.color_rb[a]?&s.depths.at(f.color_rb[a]):nullptr;
            if(!write && rb && rb->samples>1) {set_error(GL_INVALID_OPERATION);return;}
            if(!load_surface(surfaces[i],textures[i],rb,width,height)) return;
            views[i]=surfaces[i].view;used=i+1;
            if(textures[i]) revisions[i]=textures[i]->revision;
        }
    }
    auto depth=f.depth?s.depths.at(f.depth).view:nullptr;
    if(!width && f.depth) {width=s.depths.at(f.depth).width;height=s.depths.at(f.depth).height;}
    if(!width) return;
    ID3D11RenderTargetView *srgb=nullptr;
    bool pixels=true;
    GLenum draw=views[0]?GL_BACK:GL_NONE,read=f.read?GL_BACK:GL_NONE;
    auto swap=[&] {
        std::swap(draw,current->draw_buffer);std::swap(read,current->read_buffer);
        std::swap(surfaces[0].target,d.target);std::swap(surfaces[0].readback,d.readback);
        std::swap(surfaces[0].view,d.view);std::swap(srgb,d.srgb_view);std::swap(depth,d.depth_view);
        std::swap(width,d.width);std::swap(height,d.height);std::swap(pixels,d.has_pixels);
    };
    swap();s.offscreen=true;s.mrt_count=used;s.mrt_views=views;
    operation();
    d.immediate->OMSetRenderTargets(0,nullptr,nullptr);
    s.offscreen=false;s.mrt_views.fill(nullptr);swap();
    if(write) for(unsigned i=0;i<used;++i) {
        if(!textures[i]) continue;
        auto &surface=surfaces[i];
        auto mapped=map_readback(surface.readback,surface.target,width*4);
        if(!mapped.pData) continue;
        ListLock<true> lock(current->list_space->texture_lock);
        auto t=textures[i];
        if(t->revision==revisions[i]) {
            for(UINT y=0;y<height;++y) memcpy(t->levels[0].rgba+size_t(y)*width*4,
                static_cast<BYTE *>(mapped.pData)+size_t(height-1-y)*mapped.RowPitch,width*4);
            t->revision=InterlockedIncrement64(&image_revision);
        }
        d.immediate->Unmap(surface.readback,0);
    }
}
void APIENTRY coreClear(GLbitfield mask)
{
    auto &s=current->programmable;
    core_target(s.draw_fbo,true,[&]{
        clear(mask);
        if(s.offscreen && (mask&GL_COLOR_BUFFER_BIT)) {
            auto &d=*current->drawable;
            auto old=d.view;auto buffer=current->draw_buffer;current->draw_buffer=GL_BACK;
            for(unsigned i=1;i<s.mrt_count;++i) if((d.view=s.mrt_views[i])) clear(GL_COLOR_BUFFER_BIT);
            d.view=old;current->draw_buffer=buffer;
        }
    });
}
void APIENTRY coreReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum fmt, GLenum type, void *data)
{
    auto &s = current->programmable;
    if (s.read_fbo && s.framebuffers.at(s.read_fbo).read == GL_NONE) { set_error(GL_INVALID_OPERATION); return; }
    core_target(s.read_fbo,false,[&]{ read_pixels(x,y,w,h,fmt,type,data); });
}
void APIENTRY coreBlitFramebuffer(GLint sx,GLint sy,GLint ex,GLint ey,GLint dx,GLint dy,GLint fx,GLint fy,
                                  GLbitfield mask,GLenum filter)
{
    auto &s=current->programmable;
    if(!mask)return;
    if(mask!=GL_COLOR_BUFFER_BIT) {set_error(GL_INVALID_OPERATION);return;}
    if(filter!=GL_NEAREST && filter!=GL_LINEAR) {set_error(GL_INVALID_ENUM);return;}
    BackendLock backend(current->backend,current->drawable,current->handle);
    if(!prepare_surface()) return;
    auto &d=*current->drawable;
    CoreSurface source,resolved;
    UINT width=0,height=0,samples=1;
    if(s.read_fbo) {
        ListLock<false> lock(current->list_space->texture_lock);
        if(framebuffer_status(s.read_fbo)!=GL_FRAMEBUFFER_COMPLETE) {set_error(GL_INVALID_FRAMEBUFFER_OPERATION);return;}
        auto &f=s.framebuffers.at(s.read_fbo);
        if(!f.read) {set_error(GL_INVALID_OPERATION);return;}
        auto slot=f.read-GL_COLOR_ATTACHMENT0;
        auto rb=f.color_rb[slot]?&s.depths.at(f.color_rb[slot]):nullptr;
        if(!load_surface(source,f.colors[slot],rb,width,height))return;
        if(rb)samples=rb->samples;
    } else {
        const bool front=current->read_buffer==GL_FRONT || current->read_buffer==GL_FRONT_LEFT;
        source.target=front?d.front:d.target;source.readback=front?d.front_readback:d.readback;
        if(source.target)source.target->AddRef();
        if(source.readback)source.readback->AddRef();
        if(!source.target || !source.readback || current->read_buffer==GL_NONE){set_error(GL_INVALID_OPERATION);return;}
        width=d.width;height=d.height;
    }
    if(sx==ex || sy==ey || dx==fx || dy==fy)return;
    const bool direct=sx>=0 && sy>=0 && ex>sx && ey>sy && ex<=int(width) && ey<=int(height) &&
                      dx>=0 && dy>=0 && double(ex)-sx==double(fx)-dx && double(ey)-sy==double(fy)-dy;
    if(samples>1 && (std::abs(double(ex)-sx)!=std::abs(double(fx)-dx) ||
                     std::abs(double(ey)-sy)!=std::abs(double(fy)-dy))) {set_error(GL_INVALID_OPERATION);return;}
    d.immediate->OMSetRenderTargets(0,nullptr,nullptr);
    auto input=source.target;
    if(samples>1) {
        D3D11_TEXTURE2D_DESC desc{};source.target->GetDesc(&desc);
        desc.SampleDesc.Count=1;desc.SampleDesc.Quality=0;
        if(FAILED(d.device->CreateTexture2D(&desc,nullptr,&resolved.target))) {set_error(GL_OUT_OF_MEMORY);return;}
        d.immediate->ResolveSubresource(resolved.target,0,source.target,0,desc.Format);
        input=resolved.target;
    }
    D3D11_TEXTURE2D_DESC input_desc{};input->GetDesc(&input_desc);
    D3D11_BOX box{UINT(sx),height-UINT(ey),0,UINT(ex),height-UINT(sy),1};
    core_target(s.draw_fbo,true,[&]{

        auto copy=[&](ID3D11Texture2D *dest) {
            D3D11_TEXTURE2D_DESC desc{};dest->GetDesc(&desc);
            if(desc.SampleDesc.Count!=1) {set_error(GL_INVALID_OPERATION);return;}
            if(direct && dest!=input && input_desc.Format==desc.Format && !current->scissor.enabled && fx<=int(d.width) && fy<=int(d.height)) {
                d.immediate->CopySubresourceRegion(dest,0,UINT(dx),d.height-UINT(fy),0,input,0,&box);
                return;
            }
            int left=std::max(0,std::min(dx,fx)),right=std::min(int(d.width),std::max(dx,fx));
            int bottom=std::max(0,std::min(dy,fy)),top=std::min(int(d.height),std::max(dy,fy));
            if(current->scissor.enabled) {
                auto rect=current->drawable_scissor();
                left=std::max(left,int(rect.left));right=std::min(right,int(rect.right));
                bottom=std::max(bottom,int(d.height)-int(rect.bottom));top=std::min(top,int(d.height)-int(rect.top));
            }
            auto position=[](int pixel,int a,int b,int c,int e){
                return c+(pixel+0.5-a)*(double(e)-c)/(double(b)-a);
            };
            auto inside=[](double n,UINT size){return n>=0 && n<size;};
            while(left<right && !inside(position(left,dx,fx,sx,ex),width))++left;
            while(left<right && !inside(position(right-1,dx,fx,sx,ex),width))--right;
            while(bottom<top && !inside(position(bottom,dy,fy,sy,ey),height))++bottom;
            while(bottom<top && !inside(position(top-1,dy,fy,sy,ey),height))--top;
            if(left>=right || bottom>=top)return;
            d.immediate->CopyResource(source.readback,input);
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if(FAILED(d.immediate->Map(source.readback,0,D3D11_MAP_READ,0,&mapped))){set_error(GL_INVALID_OPERATION);return;}
            std::vector<BYTE> rows(size_t(right-left)*(top-bottom)*4);
            auto sample=[&](int x,int y,int c) {
                x=std::clamp(x,0,int(width)-1);y=std::clamp(y,0,int(height)-1);
                if(input_desc.Format==DXGI_FORMAT_B8G8R8A8_UNORM && c<3)c=2-c;
                return static_cast<BYTE *>(mapped.pData)[size_t(height-1-y)*mapped.RowPitch+4*x+c];
            };
            for(int y=bottom;y<top;++y)for(int x=left;x<right;++x) {
                double u=position(x,dx,fx,sx,ex),v=position(y,dy,fy,sy,ey);
                int ix=int(floor(u-.5)),iy=int(floor(v-.5));
                double a=u-.5-ix,b=v-.5-iy;
                for(int c=0;c<4;++c) {
                    double color=filter==GL_NEAREST?sample(int(u),int(v),c):
                        (1-b)*((1-a)*sample(ix,iy,c)+a*sample(ix+1,iy,c))+
                        b*((1-a)*sample(ix,iy+1,c)+a*sample(ix+1,iy+1,c));
                    unsigned channel=desc.Format==DXGI_FORMAT_B8G8R8A8_UNORM && c<3?2-c:c;
                    rows[(size_t(top-1-y)*(right-left)+x-left)*4+channel]=BYTE(color+.5);
                }
            }
            d.immediate->Unmap(source.readback,0);
            D3D11_BOX region{UINT(left),d.height-UINT(top),0,UINT(right),d.height-UINT(bottom),1};
            d.immediate->UpdateSubresource(dest,0,&region,rows.data(),4*(right-left),0);
        };
        if(!s.draw_fbo) {if(current->draw_buffer!=GL_NONE)copy(d.target);}
        else for(unsigned i=0;i<s.mrt_count;++i) if(s.mrt_views[i]) {
            ID3D11Resource *res=nullptr;s.mrt_views[i]->GetResource(&res);
            copy(static_cast<ID3D11Texture2D *>(res));res->Release();
        }
        d.has_pixels=true;
    });
}
