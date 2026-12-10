using osvgpu_gl_compute::Resource;

bool compile_core_compute(CoreShader &shader)
{
    shader.compute.reset();
    shader.log.clear();
    auto module = std::make_shared<osvgpu_gl_compute::Module>();
    std::string hlsl;
    osvgpu_gl_compute::Parser parser(shader.source, *module);
    if (!parser.translate(hlsl, shader.log)) return false;

    HMODULE compiler = LoadLibraryExW(L"d3dcompiler_47.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!compiler) {
        shader.log = "The D3D11 compute shader compiler is unavailable.";
        return false;
    }
    const auto compile = reinterpret_cast<decltype(&D3DCompile)>(GetProcAddress(compiler, "D3DCompile"));
    ID3DBlob *code = nullptr, *diagnostic = nullptr;
    const HRESULT hr = compile ? compile(hlsl.data(), hlsl.size(), nullptr, nullptr, nullptr,
        "main", "cs_5_0", D3DCOMPILE_ENABLE_STRICTNESS, 0, &code, &diagnostic) : E_FAIL;
    if (SUCCEEDED(hr) && code) {
        const auto *bytes = static_cast<const unsigned char *>(code->GetBufferPointer());
        module->bytecode.assign(bytes, bytes + code->GetBufferSize());
        shader.compute = std::move(module);
    } else if (diagnostic && diagnostic->GetBufferSize()) {
        const auto *message = static_cast<const char *>(diagnostic->GetBufferPointer());
        shader.log.assign(message, strnlen(message, diagnostic->GetBufferSize()));
    } else shader.log = "HLSL compute compilation failed.";
    if (diagnostic) diagnostic->Release();
    if (code) code->Release();
    FreeLibrary(compiler);
    return shader.compute != nullptr;
}

bool acquire_compute_device(Drawable &drawable, ID3D11Device **device, ID3D11DeviceContext **queue)
{
    if (drawable.device->GetFeatureLevel() >= D3D_FEATURE_LEVEL_11_0) {
        *device = drawable.device;
        *queue = drawable.immediate;
        return true;
    }
    if (!drawable.compute_device) {
        IDXGIDevice *dxgi_raw = nullptr;
        if (FAILED(drawable.device->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void **>(&dxgi_raw))))
            return false;
        CoreResource<IDXGIDevice> dxgi(dxgi_raw);
        IDXGIAdapter *adapter_raw = nullptr;
        if (FAILED(dxgi->GetAdapter(&adapter_raw))) return false;
        CoreResource<IDXGIAdapter> adapter(adapter_raw);
        const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
        ID3D11Device *created = nullptr;
        ID3D11DeviceContext *immediate = nullptr;
        if (FAILED(D3D11CreateDevice(adapter.get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0,
                                    &level, 1, D3D11_SDK_VERSION, &created, nullptr, &immediate)))
            return false;
        drawable.compute_device = created;
        drawable.compute_queue = immediate;
    }
    *device = drawable.compute_device;
    *queue = drawable.compute_queue;
    return true;
}

void APIENTRY coreBindBufferRange(GLenum target, GLuint index, GLuint name, GLintptr offset, GLsizeiptr size)
{
    const bool uniform = target == GL_UNIFORM_BUFFER;
    if (!uniform && target != GL_SHADER_STORAGE_BUFFER) { set_error(GL_INVALID_ENUM); return; }
    const GLuint count = uniform ? core_uniform_bindings : osvgpu_gl_compute::binding_count;
    const GLuint alignment = uniform ? core_uniform_offset_alignment : 4;
    if (index >= count || (name && (offset < 0 || size <= 0 || offset % alignment))) {
        set_error(GL_INVALID_VALUE); return;
    }
    auto &state = current->programmable;
    BufferBinding buffer;
    if (!core_buffer_binding(name, buffer)) return;
    if (name && !core_buffer_range(*buffer.object, offset, size)) return;
    const CoreIndexedBufferBinding range{buffer, name ? size_t(offset) : 0, name ? size_t(size) : 0};
    if (uniform) {
        state.uniform_buffers[index] = range;
        state.uniform_buffer = buffer;
    } else {
        state.storage_buffers[index] = range;
        state.storage_buffer = buffer;
    }
}

void APIENTRY coreBindImageTexture(GLuint unit, GLuint name, GLint level, GLboolean layered,
                                  GLint layer, GLenum access, GLenum format)
{
    if (unit >= osvgpu_gl_compute::binding_count || level < 0 || level >= GLint(max_texture_levels) || layer < 0) {
        set_error(GL_INVALID_VALUE); return;
    }
    if ((access != GL_READ_ONLY && access != GL_WRITE_ONLY && access != GL_READ_WRITE) || format != GL_R32UI) {
        set_error(GL_INVALID_ENUM); return;
    }
    ListLock<true> lock(current->list_space->texture_lock);
    auto *texture = name ? *find_texture(name) : nullptr;
    if (name && (!texture || texture->target != GL_TEXTURE_2D || layered || layer)) {
        set_error(GL_INVALID_OPERATION); return;
    }
    if (texture) ++texture->refs;
    auto &image = current->programmable.images[unit];
    if (image.texture) image.texture->release();
    image = {texture, static_cast<GLuint>(level), access};
}

struct CoreComputeResource {
    CoreResource<ID3D11Resource> gpu, staging;
    CoreResource<ID3D11UnorderedAccessView> uav;
    Texture *texture = nullptr;
    TextureLevel *image = nullptr;
    GLubyte *bytes = nullptr;
    size_t span = 0;
    UINT width = 0, height = 0;
    bool write = false;
    std::unique_ptr<GLubyte[]> result;
};

bool create_compute_buffer(ID3D11Device &device, CoreComputeResource &resource)
{
    D3D11_BUFFER_DESC desc{};
    desc.ByteWidth = static_cast<UINT>(resource.span);
    desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    D3D11_SUBRESOURCE_DATA data{resource.bytes, 0, 0};
    ID3D11Buffer *buffer = nullptr;
    if (FAILED(device.CreateBuffer(&desc, &data, &buffer))) return false;
    resource.gpu.reset(buffer);
    D3D11_UNORDERED_ACCESS_VIEW_DESC view{};
    view.Format = DXGI_FORMAT_R32_UINT;
    view.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
    view.Buffer.NumElements = desc.ByteWidth / sizeof(GLuint);
    ID3D11UnorderedAccessView *uav = nullptr;
    if (FAILED(device.CreateUnorderedAccessView(buffer, &view, &uav))) return false;
    resource.uav.reset(uav);
    if (resource.write) {
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ID3D11Buffer *staging = nullptr;
        if (FAILED(device.CreateBuffer(&desc, nullptr, &staging))) return false;
        resource.staging.reset(staging);
    }
    return true;
}

bool create_compute_image(ID3D11Device &device, CoreComputeResource &resource)
{
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = resource.width;
    desc.Height = resource.height;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_R32_UINT;
    desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    D3D11_SUBRESOURCE_DATA data{resource.bytes, resource.width * static_cast<UINT>(sizeof(GLuint)), 0};
    ID3D11Texture2D *image = nullptr;
    if (FAILED(device.CreateTexture2D(&desc, &data, &image))) return false;
    resource.gpu.reset(image);
    ID3D11UnorderedAccessView *uav = nullptr;
    if (FAILED(device.CreateUnorderedAccessView(image, nullptr, &uav))) return false;
    resource.uav.reset(uav);
    if (resource.write) {
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ID3D11Texture2D *staging = nullptr;
        if (FAILED(device.CreateTexture2D(&desc, nullptr, &staging))) return false;
        resource.staging.reset(staging);
    }
    return true;
}

bool resolve_compute_resources(const CoreProgram &program,
    std::array<CoreComputeResource, osvgpu_gl_compute::binding_count> &resolved)
{
    const auto &state = current->programmable;
    for (size_t i = 0; i < program.compute->resources.size(); ++i) {
        const auto &declaration = program.compute->resources[i];
        const GLuint binding = program.compute_bindings[i];
        auto &resource = resolved[i];
        resource.write = declaration.access != Resource::Access::read_only;
        if (declaration.kind == Resource::Kind::buffer) {
            const auto &bound = state.storage_buffers[binding];
            const auto &buffer = bound.buffer.object;
            if (!buffer || buffer->blocks_gpu_access() || core_buffer_feedback_active(*buffer) ||
                bound.offset > buffer->size()) return false;
            const size_t span = bound.size ? bound.size : buffer->size();
            if (!span || span % sizeof(GLuint) || span > buffer->size() - bound.offset) return false;
            resource.bytes = buffer->data() + bound.offset;
            resource.span = span;
        } else {
            const auto &bound = state.images[binding];
            if (!bound.texture || (resource.write && bound.access == GL_READ_ONLY) ||
                (declaration.access != Resource::Access::write_only && bound.access == GL_WRITE_ONLY)) return false;
            auto &image = bound.texture->levels[bound.level];
            if (!image.rgba() || !image.width || !image.height || image.requested_format != GL_R32UI)
                return false;
            resource.texture = bound.texture;
            resource.image = &image;
            resource.bytes = image.rgba();
            resource.width = image.width;
            resource.height = image.height;
            resource.span = size_t(image.width) * image.height * sizeof(GLuint);
        }
        const auto begin = reinterpret_cast<uintptr_t>(resource.bytes);
        for (size_t j = 0; j < i; ++j) {
            const auto &previous = resolved[j];
            const auto other = reinterpret_cast<uintptr_t>(previous.bytes);
            if ((resource.write || previous.write) && begin < other + previous.span &&
                other < begin + resource.span) return false;
        }
        if (resource.write) {
            resource.result.reset(new (std::nothrow) GLubyte[resource.span]);
            if (!resource.result) { set_error(GL_OUT_OF_MEMORY); return false; }
        }
    }
    return true;
}

void APIENTRY coreDispatchCompute(GLuint x, GLuint y, GLuint z)
{
    if (x > osvgpu_gl_compute::max_dispatch || y > osvgpu_gl_compute::max_dispatch ||
        z > osvgpu_gl_compute::max_dispatch) { set_error(GL_INVALID_VALUE); return; }
    auto &state = current->programmable;
    if (!state.program || !state.programs.at(state.program).linked ||
        !state.programs.at(state.program).compute) { set_error(GL_INVALID_OPERATION); return; }
    if (!x || !y || !z) return;
    const auto &program = state.programs.at(state.program);
    BackendLock backend(current->backend, current->drawable, current->handle);
    if (!prepare_surface()) return;
    ID3D11Device *device = nullptr;
    ID3D11DeviceContext *queue = nullptr;
    if (!acquire_compute_device(*current->drawable, &device, &queue)) {
        set_error(GL_INVALID_OPERATION); return;
    }
    const auto &module = *program.compute;
    ID3D11ComputeShader *raw_shader = nullptr;
    if (FAILED(device->CreateComputeShader(module.bytecode.data(), module.bytecode.size(), nullptr, &raw_shader))) {
        set_error(GL_INVALID_OPERATION); return;
    }
    CoreResource<ID3D11ComputeShader> shader(raw_shader);
    ListLock<true> texture_lock(current->list_space->texture_lock);
    std::array<CoreComputeResource, osvgpu_gl_compute::binding_count> resources{};
    if (!resolve_compute_resources(program, resources)) { set_error(GL_INVALID_OPERATION); return; }
    std::array<ID3D11UnorderedAccessView *, osvgpu_gl_compute::binding_count> views{};
    const auto count = static_cast<UINT>(module.resources.size());
    for (UINT i = 0; i < count; ++i) {
        auto &resource = resources[i];
        if (!(resource.texture ? create_compute_image(*device, resource) : create_compute_buffer(*device, resource))) {
            set_error(GL_INVALID_OPERATION); return;
        }
        views[i] = resource.uav.get();
    }
    queue->CSSetShader(shader.get(), nullptr, 0);
    if (count) queue->CSSetUnorderedAccessViews(0, count, views.data(), nullptr);
    queue->Dispatch(x, y, z);
    views.fill(nullptr);
    if (count) queue->CSSetUnorderedAccessViews(0, count, views.data(), nullptr);
    queue->CSSetShader(nullptr, nullptr, 0);
    for (auto &resource : resources)
        if (resource.write) queue->CopyResource(resource.staging.get(), resource.gpu.get());
    for (auto &resource : resources) {
        if (!resource.write) continue;
        D3D11_MAPPED_SUBRESOURCE mapped{};
        const HRESULT hr = queue->Map(resource.staging.get(), 0, D3D11_MAP_READ, 0, &mapped);
        const size_t row_bytes = size_t(resource.width) * sizeof(GLuint);
        if (FAILED(hr) || !mapped.pData || (resource.texture && mapped.RowPitch < row_bytes)) {
            if (SUCCEEDED(hr)) queue->Unmap(resource.staging.get(), 0);
            set_error(GL_INVALID_OPERATION); return;
        }
        const auto *data = static_cast<const GLubyte *>(mapped.pData);
        if (resource.texture) {
            for (UINT row = 0; row < resource.height; ++row)
                memcpy(resource.result.get() + row * row_bytes, data + size_t(row) * mapped.RowPitch, row_bytes);
        } else memcpy(resource.result.get(), data, resource.span);
        queue->Unmap(resource.staging.get(), 0);
    }
    if (FAILED(device->GetDeviceRemovedReason())) { set_error(GL_INVALID_OPERATION); return; }
    for (auto &resource : resources) {
        if (!resource.write) continue;
        memcpy(resource.bytes, resource.result.get(), resource.span);
        if (resource.texture) mark_texture_level(*resource.texture, *resource.image);
    }
}

void APIENTRY coreDispatchComputeIndirect(GLintptr offset)
{
    const auto &buffer = current->programmable.dispatch_indirect_buffer.object;
    GLuint counts[3]{};
    if (offset < 0 || offset % 4) { set_error(GL_INVALID_VALUE); return; }
    if (!buffer || buffer->blocks_gpu_access() || size_t(offset) > buffer->size() ||
        sizeof(counts) > buffer->size() - size_t(offset)) { set_error(GL_INVALID_OPERATION); return; }
    memcpy(counts, buffer->data() + offset, sizeof(counts));
    coreDispatchCompute(counts[0], counts[1], counts[2]);
}

void APIENTRY coreMemoryBarrier(GLbitfield barriers)
{
    constexpr GLbitfield understood = GL_VERTEX_ATTRIB_ARRAY_BARRIER_BIT | GL_ELEMENT_ARRAY_BARRIER_BIT |
        GL_UNIFORM_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT | GL_SHADER_IMAGE_ACCESS_BARRIER_BIT |
        GL_COMMAND_BARRIER_BIT | GL_PIXEL_BUFFER_BARRIER_BIT | GL_TEXTURE_UPDATE_BARRIER_BIT |
        GL_BUFFER_UPDATE_BARRIER_BIT | GL_FRAMEBUFFER_BARRIER_BIT | GL_TRANSFORM_FEEDBACK_BARRIER_BIT |
        GL_ATOMIC_COUNTER_BARRIER_BIT | GL_SHADER_STORAGE_BARRIER_BIT;
    if (barriers != GL_ALL_BARRIER_BITS && (barriers & ~understood)) set_error(GL_INVALID_VALUE);
    // Each compute dispatch copies completed writes into the ICD's backing stores
    // before returning. Subsequent consumers already see those writes.
}

void APIENTRY coreGetIntegeri_v(GLenum pname, GLuint index, GLint *out)
{
    const auto &state = current->programmable;
    switch (pname) {
    case GL_MAX_COMPUTE_WORK_GROUP_COUNT: case GL_MAX_COMPUTE_WORK_GROUP_SIZE:
        if (index >= 3) { set_error(GL_INVALID_VALUE); return; }
        *out = pname == GL_MAX_COMPUTE_WORK_GROUP_COUNT ? osvgpu_gl_compute::max_dispatch :
            osvgpu_gl_compute::work_group_size[index];
        return;
    case GL_UNIFORM_BUFFER_BINDING:
    case GL_UNIFORM_BUFFER_START:
    case GL_UNIFORM_BUFFER_SIZE: {
        if (index >= core_uniform_bindings) { set_error(GL_INVALID_VALUE); return; }
        const auto &binding = state.uniform_buffers[index];
        const size_t value = pname == GL_UNIFORM_BUFFER_BINDING ? binding.buffer.name :
            pname == GL_UNIFORM_BUFFER_START ? binding.offset : binding.size;
        *out = static_cast<GLint>(std::min<size_t>(value, INT_MAX));
        return;
    }
    case GL_SHADER_STORAGE_BUFFER_BINDING:
        if (index >= osvgpu_gl_compute::binding_count) { set_error(GL_INVALID_VALUE); return; }
        *out = state.storage_buffers[index].buffer.name;
        return;
    case GL_IMAGE_BINDING_NAME: case GL_IMAGE_BINDING_LEVEL: case GL_IMAGE_BINDING_ACCESS:
    case GL_IMAGE_BINDING_FORMAT: case GL_IMAGE_BINDING_LAYER: case GL_IMAGE_BINDING_LAYERED: {
        if (index >= osvgpu_gl_compute::binding_count) { set_error(GL_INVALID_VALUE); return; }
        const auto &image = state.images[index];
        if (pname == GL_IMAGE_BINDING_NAME) *out = image.texture ? image.texture->name : 0;
        else if (pname == GL_IMAGE_BINDING_LEVEL) *out = image.level;
        else if (pname == GL_IMAGE_BINDING_ACCESS) *out = image.access;
        else if (pname == GL_IMAGE_BINDING_FORMAT) *out = GL_R32UI;
        else *out = 0;
        return;
    }
    default:
        set_error(GL_INVALID_ENUM);
    }
}

GLuint APIENTRY coreGetProgramResourceIndex(GLuint id, GLenum program_interface, const GLchar *name)
{
    const auto &programs = current->programmable.programs;
    const auto it = programs.find(id);
    if (it == programs.end()) { set_error(GL_INVALID_VALUE); return GL_INVALID_INDEX; }
    if (program_interface != GL_SHADER_STORAGE_BLOCK) { set_error(GL_INVALID_ENUM); return GL_INVALID_INDEX; }
    if (!it->second.linked || !it->second.compute || !name) return GL_INVALID_INDEX;
    GLuint index = 0;
    for (const auto &resource : it->second.compute->resources) {
        if (resource.kind != Resource::Kind::buffer) continue;
        if (resource.name == name) return index;
        ++index;
    }
    return GL_INVALID_INDEX;
}

void APIENTRY coreShaderStorageBlockBinding(GLuint id, GLuint index, GLuint binding)
{
    auto &programs = current->programmable.programs;
    const auto it = programs.find(id);
    if (it == programs.end() || !it->second.linked || !it->second.compute ||
        binding >= osvgpu_gl_compute::binding_count) { set_error(GL_INVALID_VALUE); return; }
    auto &program = it->second;
    for (size_t i = 0; i < program.compute->resources.size(); ++i)
        if (program.compute->resources[i].kind == Resource::Kind::buffer && !index--) {
            program.compute_bindings[i] = binding;
            return;
        }
    set_error(GL_INVALID_VALUE);
}
