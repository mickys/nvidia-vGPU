template<class T> struct DrawObject {
    T *ptr=nullptr;
    ~DrawObject(){if(ptr) ptr->Release();}
    DrawObject()=default;
    DrawObject(const DrawObject &)=delete;
    DrawObject &operator=(const DrawObject &)=delete;
};
#include "osvgpu_gl_images.inc"

HRESULT shader_buffer(ID3D11Device *device,UINT bind,const void *data,UINT bytes,ID3D11Buffer **buffer)
{
    D3D11_BUFFER_DESC desc{};
    desc.ByteWidth=bytes;desc.Usage=D3D11_USAGE_IMMUTABLE;desc.BindFlags=bind;
    D3D11_SUBRESOURCE_DATA content{data,0,0};
    return device->CreateBuffer(&desc,&content,buffer);
}
bool bind_stage(const ShaderModule &stage,CoreProgram &program,bool vs)
{
    auto &s=current->programmable;
    auto &d=*current->drawable;
    std::array<Matrix,17> constants{};
    memcpy(constants[16].values,&s.instance,4);
    constants[16].values[4]=float(d.height);
    constants[16].values[5]=current->seamless_cube?1.f:0.f;
    for(auto &var:stage.uniforms) {
        auto &u=program.uniforms.at(program.locations.at(var.name));
        if(u.type!=GL_SAMPLER_2D && u.type!=GL_SAMPLER_CUBE && u.type!=GL_SAMPLER_2D_ARRAY && u.type!=GL_UNSIGNED_INT_SAMPLER_2D && u.type!=GL_INT_SAMPLER_2D) {constants[var.slot]=u.value;continue;}
        auto unit=GLuint(u.value.values[0]);
        bool cube=u.type==GL_SAMPLER_CUBE;
        auto image=u.type==GL_SAMPLER_2D_ARRAY?s.array_textures[unit]:cube?s.cubes[unit]:unit==s.active_unit?current->bound_texture:s.other_units[unit];
        {
            ListLock<false> lock(current->list_space->texture_lock);
            if(cube || u.type==GL_SAMPLER_2D_ARRAY || (image && image->typed.count(0))) {
                if(!image || FAILED(bind_typed_texture(*image,s.sampler_units[unit]?*s.sampler_units[unit]:static_cast<const SamplerParameters &>(*image),cube,var.slot,vs))) {set_error(GL_INVALID_OPERATION);return false;}
                continue;
            }
        }
        auto active=s.active_unit;
        coreActiveTexture(GL_TEXTURE0+GLuint(u.value.values[0]));
        auto enabled=current->texture_enabled;current->texture_enabled=true;
        ID3D11ShaderResourceView *view=nullptr;
        ID3D11SamplerState *sampler=nullptr;
        GLenum format,target;
        HRESULT hr=current->acquire_texture(&view,&sampler,format,target);
        current->texture_enabled=enabled;coreActiveTexture(GL_TEXTURE0+active);
        if(FAILED(hr)) {set_error(GL_INVALID_OPERATION);return false;}
        if(vs) {d.immediate->VSSetShaderResources(var.slot,1,&view);d.immediate->VSSetSamplers(var.slot,1,&sampler);}
        else {d.immediate->PSSetShaderResources(var.slot,1,&view);d.immediate->PSSetSamplers(var.slot,1,&sampler);}
    }
    auto bind=[&](UINT slot,const void *data,UINT bytes){
        DrawObject<ID3D11Buffer> buffer;
        if(FAILED(shader_buffer(d.device,D3D11_BIND_CONSTANT_BUFFER,data,bytes,&buffer.ptr))) {
            set_error(GL_OUT_OF_MEMORY);return false;
        }
        if(vs) d.immediate->VSSetConstantBuffers(slot,1,&buffer.ptr);
        else d.immediate->PSSetConstantBuffers(slot,1,&buffer.ptr);
        return true;
    };
    if(!bind(0,constants.data(),sizeof(constants))) return false;
    for(auto &block:stage.blocks) {
        auto index=std::find(program.blocks.begin(),program.blocks.end(),block.name)-program.blocks.begin();
        auto &range=s.uniform_bindings[program.block_bindings[index]];
        if(!range.buffer || s.mappings.count(range.buffer)) {set_error(GL_INVALID_OPERATION);return false;}
        auto &bytes=s.buffers.at(range.buffer);
        if(range.offset>bytes.size()) {set_error(GL_INVALID_OPERATION);return false;}
        size_t available=bytes.size()-range.offset;
        size_t size=range.size==SIZE_MAX?available:range.size;
        if(!size || size>available || size>65536) {set_error(GL_INVALID_OPERATION);return false;}
        std::vector<BYTE> padded((size+15)&~size_t(15));
        memcpy(padded.data(),bytes.data()+range.offset,size);
        if(!bind(block.slot,padded.data(),UINT(padded.size()))) return false;
    }
    return true;
}
bool core_polygon_points(const CoreProgram &program,ID3D11GeometryShader **shader,bool expand=false)
{
    std::string source="struct V {float4 p:SV_Position;";
    if(expand)source+="float size:GLSIZE;";
    for(auto &v:program.vs.outputs)
        source+=(v.flat?"nointerpolation ":"")+GLSLCompiler::htype(v.type)+" f_"+v.name+":GLV_"+v.name+";";
    if(expand) {
        source+="};[maxvertexcount(4)] void entry(point V v[1],inout TriangleStream<V> stream){"
                "V o=v[0]; float2 d=max(1.0,o.size)*o.p.w/float2("+std::to_string(std::max(1,current->viewport_width))+
                ","+std::to_string(std::max(1,current->viewport_height))+");";
        for(auto corner:{"-1,1","1,1","-1,-1","1,-1"})
            source+="o.p.xy=v[0].p.xy+d*float2("+std::string(corner)+");stream.Append(o);";
        source+="}";
    } else {
        source+="};[maxvertexcount(3)] void entry(triangle V v[3],inout PointStream<V> points){";
        if(current->cull) {
            source+="float2 a=v[1].p.xy/v[1].p.w-v[0].p.xy/v[0].p.w;"
                    "float2 b=v[2].p.xy/v[2].p.w-v[0].p.xy/v[0].p.w;";
            bool reject_positive=(current->front_face==GL_CCW)==(current->cull_face==GL_FRONT);
            source+=std::string("if(a.x*b.y-a.y*b.x")+(reject_positive?">=0":"<=0")+")return;";
        }
        source+="points.Append(v[0]);points.Append(v[1]);points.Append(v[2]);}";
    }
    auto dll=LoadLibraryExW(L"d3dcompiler_47.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
    auto compile=dll?reinterpret_cast<decltype(&D3DCompile)>(GetProcAddress(dll,"D3DCompile")):nullptr;
    DrawObject<ID3DBlob> code;
    HRESULT hr=compile?compile(source.data(),source.size(),"PolygonMode",nullptr,nullptr,"entry","gs_4_0",
                                D3DCOMPILE_ENABLE_STRICTNESS,0,&code.ptr,nullptr):E_FAIL;
    if(SUCCEEDED(hr)) hr=current->drawable->device->CreateGeometryShader(code.ptr->GetBufferPointer(),
        code.ptr->GetBufferSize(),nullptr,shader);
    if(dll) FreeLibrary(dll);
    if(FAILED(hr)) set_error(GL_INVALID_OPERATION);
    return SUCCEEDED(hr);
}
template<class Index>
void draw_native(CoreProgram &p,GLenum mode,GLsizei count,size_t last,Index index_at)
{
    auto &s=current->programmable;
    D3D11_PRIMITIVE_TOPOLOGY topology;
    switch(mode) {
    case GL_POINTS:topology=D3D11_PRIMITIVE_TOPOLOGY_POINTLIST;break;
    case GL_LINES:topology=D3D11_PRIMITIVE_TOPOLOGY_LINELIST;break;
    case GL_LINE_STRIP:topology=D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP;break;
    case GL_TRIANGLES:topology=D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;break;
    case GL_TRIANGLE_STRIP:case GL_TRIANGLE_FAN:topology=D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;break;
    default:set_error(GL_INVALID_ENUM);return;
    }
    UINT stride=UINT(4+16*p.vs.inputs.size());
    bool expand=mode==GL_TRIANGLE_STRIP||mode==GL_TRIANGLE_FAN;
    if(expand && count<3) return;
    size_t vertices=expand?size_t(count-2)*3:size_t(count);
    if(vertices>64*1024*1024/stride) {set_error(GL_OUT_OF_MEMORY);return;}
    std::vector<BYTE> stream(vertices*stride);
    auto &attributes=s.arrays.at(s.vao);
    std::vector<D3D11_INPUT_ELEMENT_DESC> layout;
    layout.push_back({"GLID",0,DXGI_FORMAT_R32_UINT,0,0,D3D11_INPUT_PER_VERTEX_DATA,0});
    for(auto &input:p.vs.inputs) {
        if(!attrib_in_range(attributes[input.slot],last)) {set_error(GL_INVALID_OPERATION);return;}
        layout.push_back({"ATTR",UINT(input.slot),DXGI_FORMAT_R32G32B32A32_FLOAT,0,
                          UINT(4+(layout.size()-1)*16),D3D11_INPUT_PER_VERTEX_DATA,0});
    }
    for(size_t i=0;i<vertices;++i) {
        auto row=stream.data()+i*stride;
        size_t src=i,tri=i/3,k=i%3;
        if(mode==GL_TRIANGLE_FAN) src=k==0?0:tri+k;
        else if(mode==GL_TRIANGLE_STRIP) src=tri+((tri%2 && k<2)?1-k:k);
        UINT index=UINT(index_at(GLsizei(src))); memcpy(row,&index,4);
        for(size_t n=0;n<p.vs.inputs.size();++n) {
            float value[4];read_attribute(attributes[p.vs.inputs[n].slot],index,value);
            memcpy(row+4+n*16,value,16);
        }
    }
    core_target(s.draw_fbo,true,[&]{
        BackendLock lock(current->backend,current->drawable,current->handle);
        if(!prepare_surface()) return;
        auto &d=*current->drawable;auto dc=d.immediate;
        DrawObject<ID3D11GeometryShader> points;
        if(mode==GL_POINTS && current->program_point_size && !core_polygon_points(p,&points.ptr,true))return;
        if(current->polygon_mode[0]==GL_POINT && topology==D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST &&
           !core_polygon_points(p,&points.ptr)) return;
        if(current->cull && current->cull_face==GL_FRONT_AND_BACK && mode>=GL_TRIANGLES) return;
        DrawObject<ID3D11VertexShader> vs;
        DrawObject<ID3D11PixelShader> ps;
        DrawObject<ID3D11InputLayout> il;
        DrawObject<ID3D11Buffer> vb;
        auto &v=p.vs.code;auto &f=p.fs.code;
        if(FAILED(d.device->CreateVertexShader(v.data(),v.size(),nullptr,&vs.ptr)) ||
           FAILED(d.device->CreatePixelShader(f.data(),f.size(),nullptr,&ps.ptr)) ||
           FAILED(d.device->CreateInputLayout(layout.data(),UINT(layout.size()),v.data(),v.size(),&il.ptr)) ||
           FAILED(shader_buffer(d.device,D3D11_BIND_VERTEX_BUFFER,stream.data(),UINT(stream.size()),&vb.ptr))) {
            set_error(GL_INVALID_OPERATION);return;
        }
        if(!bind_stage(p.vs,p,true)||!bind_stage(p.fs,p,false)) return;
        ID3D11RasterizerState *raster=nullptr;
        if(FAILED(current->acquire_raster(&raster,current->cull?current->cull_face:GL_NONE,true)) ||
           FAILED(current->acquire_blend_state()) || FAILED(current->acquire_depth_state())) {
            set_error(GL_INVALID_OPERATION);return;
        }
        DrawObject<ID3D11RasterizerState> wire;
        if(current->polygon_mode[0]==GL_LINE) {
            D3D11_RASTERIZER_DESC desc{};raster->GetDesc(&desc);desc.FillMode=D3D11_FILL_WIREFRAME;
            if(FAILED(d.device->CreateRasterizerState(&desc,&wire.ptr))) {set_error(GL_INVALID_OPERATION);return;}
            raster=wire.ptr;
        }
        UINT offset=0;
        dc->IASetInputLayout(il.ptr);dc->IASetVertexBuffers(0,1,&vb.ptr,&stride,&offset);
        dc->IASetPrimitiveTopology(topology);dc->VSSetShader(vs.ptr,nullptr,0);dc->PSSetShader(ps.ptr,nullptr,0);
        D3D11_VIEWPORT viewport{float(current->viewport_x),float(double(d.height)-current->viewport_y-current->viewport_height),
            float(current->viewport_width),float(current->viewport_height),float(current->depth_range[0]),float(current->depth_range[1])};
        dc->RSSetState(raster);dc->RSSetViewports(1,&viewport);
        if(current->scissor.enabled) {auto rect=current->drawable_scissor();dc->RSSetScissorRects(1,&rect);}
        dc->OMSetBlendState(d.blend_state,nullptr,~0u);
        dc->OMSetDepthStencilState(d.depth_state,current->stencil.ref);
        auto view=current->draw_buffer==GL_NONE?nullptr:current->color_view();
        std::array<ID3D11RenderTargetView *,8> targets=s.mrt_views;
        if(!s.offscreen) targets[0]=view;
        dc->OMSetRenderTargets(s.offscreen?s.mrt_count:1,targets.data(),d.depth_view);
        auto &front=current->stencil, &back=current->back_stencil;
        bool split=topology==D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST && front.enabled && current->has_stencil() &&
            (front.ref!=back.ref || front.read_mask!=back.read_mask || front.write_mask!=back.write_mask);
        dc->GSSetShader(points.ptr,nullptr,0);
        if(split && !points.ptr) {
            // D3D shares the reference and masks between faces. Preserve GL
            // primitive order and select each face with a culling pass.
            D3D11_DEPTH_STENCIL_DESC ds{};d.depth_state->GetDesc(&ds);
            DrawObject<ID3D11DepthStencilState> back_state;
            ds.StencilReadMask=BYTE(back.read_mask);ds.StencilWriteMask=BYTE(back.write_mask);
            if(FAILED(d.device->CreateDepthStencilState(&ds,&back_state.ptr))){set_error(GL_INVALID_OPERATION);return;}
            DrawObject<ID3D11RasterizerState> faces[2];
            D3D11_RASTERIZER_DESC rs{};raster->GetDesc(&rs);
            for(unsigned face=0;face<2;++face) {
                rs.CullMode=face?D3D11_CULL_FRONT:D3D11_CULL_BACK;
                if(FAILED(d.device->CreateRasterizerState(&rs,&faces[face].ptr))){set_error(GL_INVALID_OPERATION);return;}
            }
            for(UINT vtx=0;vtx+2<vertices;vtx+=3) for(unsigned face=0;face<2;++face) {
                if(current->cull && current->cull_face==(face?GL_BACK:GL_FRONT))continue;
                dc->RSSetState(faces[face].ptr);
                dc->OMSetDepthStencilState(face?back_state.ptr:d.depth_state,face?back.ref:front.ref);
                dc->Draw(3,vtx);
            }
        } else dc->Draw(UINT(vertices),0);
        if(points.ptr) dc->GSSetShader(nullptr,nullptr,0);
        d.has_pixels=true;
    });
}
