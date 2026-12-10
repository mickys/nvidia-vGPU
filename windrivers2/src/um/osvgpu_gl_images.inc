uint16_t pack_half(float v)
{
    uint32_t bits;memcpy(&bits,&v,4);
    unsigned sign=(bits>>16)&0x8000,frac=bits&0x7fffff;
    int e=int((bits>>23)&255)-127;
    if(e>15) return uint16_t(sign|0x7c00|(std::isnan(v)?512:0));
    if(e < -25) return uint16_t(sign);
    if(e < -14) {
        unsigned shift=unsigned(-e-1),m=frac|0x800000;
        return uint16_t(sign|((m+((1u<<(shift-1))-1)+((m>>shift)&1))>>shift));
    }
    unsigned mant=(frac+4095+((frac>>13)&1))>>13;
    return uint16_t(sign|(((e+15)<<10)+mant));
}
void APIENTRY coreTexImage2D(GLenum target,GLint level,GLint internal,GLsizei w,GLsizei h,
                             GLint border,GLenum format,GLenum type,const void *pixels)
{
    bool cube=target>=GL_TEXTURE_CUBE_MAP_POSITIVE_X && target<=GL_TEXTURE_CUBE_MAP_NEGATIVE_Z;
    bool integer=internal==GL_RGBA8UI || internal==GL_RGBA8I;
    bool special=integer || internal==GL_R8||internal==GL_RG8||internal==GL_RGBA16F||internal==GL_DEPTH_COMPONENT||
                 internal==GL_DEPTH_COMPONENT16||internal==GL_DEPTH_COMPONENT24||internal==GL_DEPTH_COMPONENT32F;
    if(!cube && !special) {
        LONG64 revision;
        {ListLock<false> lock(current->list_space->texture_lock);revision=current->texture().revision;}
        tex_image2d(target,level,internal,w,h,border,format,type,pixels);
        if(target==GL_TEXTURE_2D && level>=0) {
            ListLock<true> lock(current->list_space->texture_lock);
            if(current->texture().revision!=revision) current->texture().typed.erase(unsigned(level));
        }
        return;
    }
    if(!cube && target!=GL_TEXTURE_2D) {set_error(GL_INVALID_ENUM);return;}
    if(level<0 || unsigned(level)>=max_texture_levels || w<0 || h<0 || w>(max_texture_size>>level) ||
       h>(max_texture_size>>level) || (cube && w!=h) || border) {set_error(GL_INVALID_VALUE);return;}
    if(integer && (format!=GL_RGBA_INTEGER || type!=(internal==GL_RGBA8UI?GL_UNSIGNED_BYTE:GL_BYTE))){
        set_error(GL_INVALID_OPERATION);return;
    }
    unsigned channels=integer?4:format==GL_RED||format==GL_DEPTH_COMPONENT?1:format==GL_RG?2:format==GL_RGB?3:format==GL_RGBA?4:0;
    unsigned scalar=type==GL_HALF_FLOAT?2:upload_scalar_size(type);
    if(!channels || !scalar) {set_error(GL_INVALID_ENUM);return;}
    Texture::TypedLevel image;
    image.width=w;image.height=h;
    switch(internal) {
    case GL_RGBA8UI:image.format=DXGI_FORMAT_R8G8B8A8_UINT;image.pixel_bytes=4;break;
    case GL_RGBA8I:image.format=DXGI_FORMAT_R8G8B8A8_SINT;image.pixel_bytes=4;break;
    case GL_R8:image.format=DXGI_FORMAT_R8_UNORM;image.pixel_bytes=1;break;
    case GL_RG8:image.format=DXGI_FORMAT_R8G8_UNORM;image.pixel_bytes=2;break;
    case GL_RGB:case GL_RGB8:case GL_RGBA:case GL_RGBA8:image.format=DXGI_FORMAT_R8G8B8A8_UNORM;image.pixel_bytes=4;break;
    case GL_RGBA16F:image.format=DXGI_FORMAT_R16G16B16A16_FLOAT;image.pixel_bytes=8;break;
    case GL_DEPTH_COMPONENT:case GL_DEPTH_COMPONENT16:case GL_DEPTH_COMPONENT24:case GL_DEPTH_COMPONENT32F:
        if(format!=GL_DEPTH_COMPONENT){set_error(GL_INVALID_OPERATION);return;}
        image.format=DXGI_FORMAT_R32_FLOAT;image.pixel_bytes=4;break;
    default:set_error(GL_INVALID_ENUM);return;
    }
    image.bytes.resize(size_t(w)*h*image.pixel_bytes);
    auto &unpack=current->unpack;
    size_t stride=(size_t(unpack.row_length?unpack.row_length:w)*channels*scalar+unpack.alignment-1)&~size_t(unpack.alignment-1);
    auto src=static_cast<const BYTE *>(pixels);
    if(src) for(int y=0;y<h;++y) for(int x=0;x<w;++x) {
        float v[4]={0,0,0,1};
        auto pixel=src+(size_t(y)+unpack.skip_rows)*stride+(size_t(x)+unpack.skip_pixels)*channels*scalar;
        if(integer){memcpy(image.bytes.data()+(size_t(y)*w+x)*4,pixel,4);continue;}
        for(unsigned k=0;k<channels;++k) {
            if(type==GL_HALF_FLOAT) {
                unsigned raw=scalar_at<uint16_t>(pixel+k*2);
                if(unpack.swap_bytes) raw=((raw&255)<<8)|(raw>>8);
                unsigned e=(raw>>10)&31,m=raw&1023;
                float f=e==31?(m?NAN:INFINITY):std::ldexp(float(m+(e?1024:0)),e?int(e)-25:-24);
                v[k]=raw&0x8000?-f:f;
            } else v[k]=float(upload_component(pixel+k*scalar,type,unpack.swap_bytes));
        }
        auto dest=image.bytes.data()+(size_t(y)*w+x)*image.pixel_bytes;
        if(image.format==DXGI_FORMAT_R32_FLOAT) {v[0]=std::clamp(v[0],0.f,1.f);memcpy(dest,v,4);}
        else if(internal==GL_RGBA16F) for(unsigned k=0;k<4;++k) {auto b=pack_half(v[k]);memcpy(dest+k*2,&b,2);}
        else for(unsigned k=0;k<image.pixel_bytes;++k) dest[k]=BYTE(std::lround(255*std::clamp(v[k],0.f,1.f)));
    }
    auto &s=current->programmable;
    ListLock<true> lock(current->list_space->texture_lock);
    auto t=cube?s.cubes[s.active_unit]:current->bound_texture;
    if(!t) {set_error(GL_INVALID_OPERATION);return;}
    unsigned face=cube?target-GL_TEXTURE_CUBE_MAP_POSITIVE_X:0;
    t->typed[face*max_texture_levels+level]=std::move(image);
    t->revision=InterlockedIncrement64(&image_revision);
}
void APIENTRY coreTexImage3D(GLenum target,GLint level,GLint internal,GLsizei w,GLsizei h,
                             GLsizei layers,GLint border,GLenum format,GLenum type,const void *pixels)
{
    if(target!=GL_TEXTURE_2D_ARRAY || (internal!=GL_RGBA8 && internal!=GL_RGBA) ||
       format!=GL_RGBA || type!=GL_UNSIGNED_BYTE){set_error(GL_INVALID_ENUM);return;}
    if(level<0 || unsigned(level)>=max_texture_levels || w<0 || h<0 || layers<0 || layers>256 ||
       w>(max_texture_size>>level) || h>(max_texture_size>>level) || border){set_error(GL_INVALID_VALUE);return;}
    auto &s=current->programmable;
    ListLock<true> lock(current->list_space->texture_lock);
    auto t=s.array_textures[s.active_unit];
    if(!t){set_error(GL_INVALID_OPERATION);return;}
    Texture::TypedLevel image;
    image.width=w;image.height=h;image.layers=layers;image.pixel_bytes=4;image.format=DXGI_FORMAT_R8G8B8A8_UNORM;
    size_t size=size_t(w)*h*layers*4;
    if(size>256u*1024*1024){set_error(GL_OUT_OF_MEMORY);return;}
    image.bytes.resize(size);
    const auto &u=current->unpack;
    size_t pitch=(size_t(u.row_length?u.row_length:w)*4+u.alignment-1)&~size_t(u.alignment-1);
    size_t rows=u.image_height?u.image_height:h;
    if(pixels && size)for(int z=0;z<layers;++z) for(int y=0;y<h;++y){
        size_t row=(size_t(z)+u.skip_images)*rows+u.skip_rows+y;
        size_t available=UINTPTR_MAX-uintptr_t(pixels);
        size_t end=(size_t(u.skip_pixels)+w)*4;
        if(end>available || row>(available-end)/pitch){set_error(GL_INVALID_OPERATION);return;}
        memcpy(image.bytes.data()+(size_t(z)*h+y)*w*4,static_cast<const BYTE*>(pixels)+row*pitch+size_t(u.skip_pixels)*4,size_t(w)*4);
    }
    t->typed[level]=std::move(image);
    t->revision=InterlockedIncrement64(&image_revision);
}
HRESULT bind_typed_texture(Texture &tex,const SamplerParameters &params,bool cube,UINT slot,bool vertex)
{
    auto &d=*current->drawable;
    bool mip=params.min_filter!=GL_NEAREST && params.min_filter!=GL_LINEAR;
    if(!tex.typed.count(0)) return E_INVALIDARG;
    auto &base=tex.typed.at(0);
    if(!base.width || !base.height) return E_INVALIDARG;
    UINT levels=1;
    if(mip) for(UINT span=std::max(base.width,base.height);span>1;span/=2) ++levels;
    bool generate=tex.generate_levels && levels>1;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width=base.width;desc.Height=base.height;bool array=tex.target==GL_TEXTURE_2D_ARRAY;desc.ArraySize=cube?6:array?base.layers:1;
    if(!desc.ArraySize)return E_INVALIDARG;
    desc.Format=base.format;desc.SampleDesc.Count=1;desc.MipLevels=levels;
    desc.BindFlags=D3D11_BIND_SHADER_RESOURCE|(generate?D3D11_BIND_RENDER_TARGET:0);
    desc.MiscFlags=(cube?D3D11_RESOURCE_MISC_TEXTURECUBE:0)|(generate?D3D11_RESOURCE_MISC_GENERATE_MIPS:0);
    std::vector<D3D11_SUBRESOURCE_DATA> data(size_t(desc.ArraySize)*levels);
    for(UINT face=0;face<desc.ArraySize;++face) for(UINT level=0;level<(generate?1:levels);++level) {
        auto it=tex.typed.find((cube?face*max_texture_levels:0)+level);
        if(it==tex.typed.end()) return E_INVALIDARG;
        auto &im=it->second;
        if(im.width!=std::max(1u,base.width>>level)||im.height!=std::max(1u,base.height>>level)||im.format!=base.format)
            return E_INVALIDARG;
        if(array && im.layers!=desc.ArraySize)return E_INVALIDARG;
        data[face*levels+level]={im.bytes.data()+(array?size_t(face)*im.width*im.height*im.pixel_bytes:0),im.width*im.pixel_bytes,0};
    }
    DrawObject<ID3D11Texture2D> texture;
    DrawObject<ID3D11ShaderResourceView> view;
    DrawObject<ID3D11SamplerState> sampler;
    HRESULT hr=d.device->CreateTexture2D(&desc,generate?nullptr:data.data(),&texture.ptr);
    if(FAILED(hr)) return hr;
    if(generate) for(UINT face=0;face<desc.ArraySize;++face) {
        auto &sub=data[face*levels];
        d.immediate->UpdateSubresource(texture.ptr,face*levels,nullptr,sub.pSysMem,sub.SysMemPitch,0);
    }
    D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
    srv.Format=desc.Format;
    if(cube){srv.ViewDimension=D3D11_SRV_DIMENSION_TEXTURECUBE;srv.TextureCube.MipLevels=levels;}
    else if(array){srv.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2DARRAY;srv.Texture2DArray.MipLevels=levels;srv.Texture2DArray.ArraySize=desc.ArraySize;}
    else {srv.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2D;srv.Texture2D.MipLevels=levels;}
    hr=d.device->CreateShaderResourceView(texture.ptr,&srv,&view.ptr);
    if(FAILED(hr)) return hr;
    if(generate) d.immediate->GenerateMips(view.ptr);
    D3D11_SAMPLER_DESC sam{};
    bool linear=params.min_filter==GL_LINEAR||params.min_filter==GL_LINEAR_MIPMAP_NEAREST||params.min_filter==GL_LINEAR_MIPMAP_LINEAR;
    sam.Filter=D3D11_ENCODE_BASIC_FILTER(linear,params.mag_filter==GL_LINEAR,
        params.min_filter==GL_NEAREST_MIPMAP_LINEAR||params.min_filter==GL_LINEAR_MIPMAP_LINEAR,D3D11_FILTER_REDUCTION_TYPE_STANDARD);
    sam.AddressU=texture_address(params.wrap_s);sam.AddressV=texture_address(params.wrap_t);sam.AddressW=texture_address(params.wrap_r);
    memcpy(sam.BorderColor,params.border_color,sizeof(sam.BorderColor));
    sam.MaxAnisotropy=1;sam.ComparisonFunc=D3D11_COMPARISON_NEVER;sam.MaxLOD=float(levels-1);
    hr=d.device->CreateSamplerState(&sam,&sampler.ptr);
    if(FAILED(hr)) return hr;
    if(vertex) {d.immediate->VSSetShaderResources(slot,1,&view.ptr);d.immediate->VSSetSamplers(slot,1,&sampler.ptr);}
    else {d.immediate->PSSetShaderResources(slot,1,&view.ptr);d.immediate->PSSetSamplers(slot,1,&sampler.ptr);}
    return S_OK;
}
