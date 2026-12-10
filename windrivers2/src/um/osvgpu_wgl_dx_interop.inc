#if OSVGPU_INTERNAL_INTEROP_BACKING
void dx_swap_red_blue(BYTE *dst, const BYTE *src, size_t count)
{
    for (size_t i = 0; i < count; ++i, dst += 4, src += 4) {
        dst[0] = src[2];
        dst[1] = src[1];
        dst[2] = src[0];
        dst[3] = src[3];
    }
}

constexpr GLenum dx_read_only = 0, dx_read_write = 1, dx_write_discard = 2;

struct DxInteropDevice {
    CoreResource<ID3D11Device> device;
    CoreResource<ID3D11DeviceContext> queue;
    CoreQueryPtr handoff;
    LUID adapter{};
    size_t registrations = 0;
};

struct DxInteropObject {
    DxInteropDevice *device = nullptr;
    Context *context = nullptr;
    CoreResource<ID3D11Resource> resource, staging;
    CoreResource<IUnknown> identity;
    std::shared_ptr<CoreBuffer> buffer;
    Texture *texture = nullptr; // One reference held under texture_lock.
    GLuint name = 0;
    GLenum type = GL_NONE, access = dx_read_only;
    UINT row_bytes = 0, rows = 1;
    bool bgra = false, locked = false;
};

// One ownership lock per Direct3D resource, including aliases registered on
// other GL contexts or through a second handle for the same D3D11 device.
SRWLOCK dx_registry_lock = SRWLOCK_INIT;
std::map<HANDLE, std::unique_ptr<DxInteropDevice>> dx_devices;
std::map<HANDLE, std::unique_ptr<DxInteropObject>> dx_objects;

BOOL dx_fail(DWORD error)
{
    SetLastError(error);
    return FALSE;
}

HANDLE dx_fail_handle(DWORD error)
{
    SetLastError(error);
    return nullptr;
}

bool dx_valid_access(GLenum access)
{
    return access == dx_read_only || access == dx_read_write || access == dx_write_discard;
}

bool dx_adapter_luid(ID3D11Device *device, LUID &luid)
{
    IDXGIDevice *dxgi_raw = nullptr;
    if (FAILED(device->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void **>(&dxgi_raw))))
        return false;
    CoreResource<IDXGIDevice> dxgi(dxgi_raw);
    IDXGIAdapter *adapter_raw = nullptr;
    if (FAILED(dxgi->GetAdapter(&adapter_raw)))
        return false;
    CoreResource<IDXGIAdapter> adapter(adapter_raw);
    DXGI_ADAPTER_DESC desc{};
    if (FAILED(adapter->GetDesc(&desc)))
        return false;
    luid = desc.AdapterLuid;
    return true;
}

BOOL WINAPI dx_set_resource_share_handle(void *resource, HANDLE)
{
    // Interop2 makes this a no-op for D3D11 resources.
    if (!resource) return dx_fail(ERROR_INVALID_DATA);
    ID3D11Resource *checked = nullptr;
    if (FAILED(static_cast<IUnknown *>(resource)->QueryInterface(
            __uuidof(ID3D11Resource), reinterpret_cast<void **>(&checked))))
        return dx_fail(ERROR_NOT_SUPPORTED);
    checked->Release();
    return TRUE;
}

HANDLE WINAPI dx_open_device(void *device)
{
    if (!device) return dx_fail_handle(ERROR_NOT_SUPPORTED);
    ID3D11Device *raw = nullptr;
    if (FAILED(static_cast<IUnknown *>(device)->QueryInterface(
            __uuidof(ID3D11Device), reinterpret_cast<void **>(&raw))))
        return dx_fail_handle(ERROR_NOT_SUPPORTED);
    CoreResource<ID3D11Device> owner(raw);
    if (owner->GetCreationFlags() & D3D11_CREATE_DEVICE_SINGLETHREADED)
        return dx_fail_handle(ERROR_NOT_SUPPORTED);

    std::unique_ptr<DxInteropDevice> opened(new (std::nothrow) DxInteropDevice);
    if (!opened) return dx_fail_handle(ERROR_OUTOFMEMORY);
    if (!dx_adapter_luid(raw, opened->adapter) ||
        (current && !same_adapter(current->backend->adapter_luid, opened->adapter)))
        return dx_fail_handle(ERROR_NOT_SUPPORTED);
    const D3D11_QUERY_DESC query_desc{D3D11_QUERY_EVENT, 0};
    ID3D11Query *event = nullptr;
    if (FAILED(raw->CreateQuery(&query_desc, &event)))
        return dx_fail_handle(ERROR_OPEN_FAILED);
    opened->handoff.reset(event);
    ID3D11DeviceContext *queue = nullptr;
    raw->GetImmediateContext(&queue);
    opened->queue.reset(queue);
    opened->device = std::move(owner);
    const HANDLE handle = opened.get();
    ListLock<true> lock(dx_registry_lock);
    dx_devices.emplace(handle, std::move(opened));
    return handle;
}

BOOL WINAPI dx_close_device(HANDLE handle)
{
    ListLock<true> lock(dx_registry_lock);
    const auto it = dx_devices.find(handle);
    if (it == dx_devices.end()) return dx_fail(ERROR_INVALID_HANDLE);
    if (it->second->registrations) return dx_fail(ERROR_INVALID_DATA);
    dx_devices.erase(it);
    return TRUE;
}

HRESULT dx_create_staging(DxInteropObject &object, UINT &width)
{
    auto *device = object.device->device.get();
    D3D11_RESOURCE_DIMENSION dimension{};
    object.resource->GetType(&dimension);
    if (object.type == GL_NONE && dimension == D3D11_RESOURCE_DIMENSION_BUFFER) {
        D3D11_BUFFER_DESC desc{};
        ID3D11Buffer *raw = nullptr;
        const HRESULT query = object.resource->QueryInterface(__uuidof(ID3D11Buffer),
                                                               reinterpret_cast<void **>(&raw));
        if (FAILED(query)) return query;
        CoreResource<ID3D11Buffer> buffer(raw);
        buffer->GetDesc(&desc);
        if (desc.Usage != D3D11_USAGE_DEFAULT || desc.MiscFlags || !desc.ByteWidth ||
            desc.ByteWidth > 64u * 1024u * 1024u)
            return E_INVALIDARG;
        object.row_bytes = desc.ByteWidth;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE;
        ID3D11Buffer *staging = nullptr;
        const HRESULT hr = device->CreateBuffer(&desc, nullptr, &staging);
        if (SUCCEEDED(hr)) object.staging.reset(staging);
        return hr;
    }
    if ((object.type != GL_TEXTURE_2D && object.type != GL_RENDERBUFFER) ||
        dimension != D3D11_RESOURCE_DIMENSION_TEXTURE2D)
        return E_INVALIDARG;

    D3D11_TEXTURE2D_DESC desc{};
    ID3D11Texture2D *raw = nullptr;
    const HRESULT query = object.resource->QueryInterface(__uuidof(ID3D11Texture2D),
                                                           reinterpret_cast<void **>(&raw));
    if (FAILED(query)) return query;
    CoreResource<ID3D11Texture2D> texture(raw);
    texture->GetDesc(&desc);
    object.bgra = desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM;
    if (desc.Usage != D3D11_USAGE_DEFAULT || desc.MipLevels != 1 || desc.ArraySize != 1 ||
        desc.SampleDesc.Count != 1 || desc.SampleDesc.Quality || !desc.Width || !desc.Height ||
        desc.Width > max_texture_size || desc.Height > max_texture_size ||
        (!object.bgra && desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM))
        return E_INVALIDARG;

    width = desc.Width;
    object.rows = desc.Height;
    object.row_bytes = width * 4;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = desc.MiscFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE;
    ID3D11Texture2D *staging = nullptr;
    const HRESULT hr = device->CreateTexture2D(&desc, nullptr, &staging);
    if (SUCCEEDED(hr)) object.staging.reset(staging);
    return hr;
}

DWORD dx_associate_name(DxInteropObject &object, UINT width)
{
    auto &state = current->programmable;
    if (object.type == GL_NONE) {
        const auto it = state.buffers.find(object.name);
        if (it == state.buffers.end())
            return ERROR_INVALID_DATA;
        auto &buffer = it->second;
        if (buffer && (buffer->dx_registered || buffer->immutable || buffer->map_access ||
                       core_buffer_feedback_active(*buffer)))
            return ERROR_INVALID_DATA;
        std::unique_ptr<GLubyte[]> bytes(new (std::nothrow) GLubyte[object.row_bytes]{});
        if (!bytes) return ERROR_OUTOFMEMORY;
        if (!buffer) {
            buffer.reset(new (std::nothrow) CoreBuffer);
            if (!buffer) return ERROR_OUTOFMEMORY;
        }
        buffer->bytes = std::move(bytes);
        buffer->byte_count = object.row_bytes;
        buffer->dx_registered = true;
        object.buffer = buffer;
        return ERROR_SUCCESS;
    }

    ListLock<true> lock(current->list_space->texture_lock);
    CoreRenderbuffer *renderbuffer = nullptr;
    Texture *texture = nullptr;
    if (object.type == GL_RENDERBUFFER) {
        const auto it = state.renderbuffers.find(object.name);
        if (it == state.renderbuffers.end() || it->second.dx_color || it->second.width)
            return ERROR_INVALID_DATA;
        renderbuffer = &it->second;
    } else {
        texture = *find_texture(object.name);
        if (!texture || texture->dx_registered ||
            (texture->target != GL_NONE && texture->target != GL_TEXTURE_2D) ||
            std::any_of(std::begin(texture->levels), std::end(texture->levels),
                        [](const TextureLevel &level) { return level.rgba != nullptr; }))
            return ERROR_INVALID_DATA;
    }
    std::unique_ptr<BYTE[]> bytes(new (std::nothrow) BYTE[size_t(object.row_bytes) * object.rows]{});
    if (!bytes) return ERROR_OUTOFMEMORY;
    if (renderbuffer) {
        texture = new (std::nothrow) Texture;
        if (!texture) return ERROR_OUTOFMEMORY;
        renderbuffer->dx_color = texture;
    } else {
        ++texture->refs;
    }
    auto &level = texture->levels[0];
    level.width = width;
    level.height = object.rows;
    level.format = GL_RGBA;
    level.requested_format = GL_RGBA8;
    level.rgba = bytes.release();
    texture->target = GL_TEXTURE_2D;
    texture->defined = texture->dx_registered = true;
    texture->revision = InterlockedIncrement64(&image_revision);
    object.texture = texture;
    return ERROR_SUCCESS;
}

HANDLE WINAPI dx_register_object(HANDLE handle, void *resource, GLuint name,
                                 GLenum type, GLenum access)
{
    if (!current) return dx_fail_handle(ERROR_INVALID_HANDLE);
    if (in_surface_setup || !outside_primitive() || !resource || !name || !dx_valid_access(access))
        return dx_fail_handle(ERROR_INVALID_DATA);

    ListLock<true> lock(dx_registry_lock);
    const auto it = dx_devices.find(handle);
    if (it == dx_devices.end()) return dx_fail_handle(ERROR_INVALID_HANDLE);
    auto *device = it->second.get();
    if (!same_adapter(current->backend->adapter_luid, device->adapter))
        return dx_fail_handle(ERROR_OPEN_FAILED);
    std::unique_ptr<DxInteropObject> object(new (std::nothrow) DxInteropObject);
    if (!object) return dx_fail_handle(ERROR_OUTOFMEMORY);
    ID3D11Resource *raw = nullptr;
    if (FAILED(static_cast<IUnknown *>(resource)->QueryInterface(
            __uuidof(ID3D11Resource), reinterpret_cast<void **>(&raw))))
        return dx_fail_handle(ERROR_OPEN_FAILED);
    object->resource.reset(raw);
    ID3D11Device *owner_raw = nullptr;
    raw->GetDevice(&owner_raw);
    CoreResource<ID3D11Device> owner(owner_raw);
    if (owner.get() != device->device.get()) return dx_fail_handle(ERROR_OPEN_FAILED);
    IUnknown *identity = nullptr;
    if (FAILED(raw->QueryInterface(__uuidof(IUnknown), reinterpret_cast<void **>(&identity))))
        return dx_fail_handle(ERROR_OPEN_FAILED);
    object->identity.reset(identity);
    object->device = device;
    object->context = current;
    object->name = name;
    object->type = type;
    object->access = access;
    UINT width = 0;
    const HRESULT hr = dx_create_staging(*object, width);
    if (FAILED(hr)) return dx_fail_handle(hr == E_INVALIDARG ? ERROR_INVALID_DATA : ERROR_OPEN_FAILED);
    const DWORD status = dx_associate_name(*object, width);
    if (status != ERROR_SUCCESS) return dx_fail_handle(status);
    const HANDLE result = object.get();
    dx_objects.emplace(result, std::move(object));
    ++device->registrations;
    return result;
}

void dx_remove_association(DxInteropObject &object)
{
    auto &context = *object.context;
    if (object.texture) {
        ListLock<true> lock(context.list_space->texture_lock);
        if (object.type == GL_RENDERBUFFER) {
            context.programmable.renderbuffers.at(object.name).dx_color = nullptr;
            for (auto &entry : context.programmable.framebuffers)
                for (auto &color : entry.second.colors)
                    if (color.texture == object.texture) {
                        color.texture->release();
                        color = {};
                    }
        }
        object.texture->dx_registered = object.texture->dx_locked = false;
        object.texture->release();
    } else {
        object.buffer->dx_registered = object.buffer->dx_locked = false;
    }
    --object.device->registrations;
}

void destroy_dx_registrations(Context &context)
{
    ListLock<true> lock(dx_registry_lock);
    for (auto it = dx_objects.begin(); it != dx_objects.end();) {
        if (it->second->context != &context) {
            ++it;
            continue;
        }
        dx_remove_association(*it->second);
        it = dx_objects.erase(it);
    }
}

BOOL WINAPI dx_unregister_object(HANDLE device, HANDLE handle)
{
    ListLock<true> lock(dx_registry_lock);
    const auto it = dx_objects.find(handle);
    if (it == dx_objects.end() || it->second->device != device || it->second->context != current)
        return dx_fail(ERROR_INVALID_DATA);
    if (it->second->locked) return dx_fail(ERROR_BUSY);
    dx_remove_association(*it->second);
    dx_objects.erase(it);
    return TRUE;
}

BOOL WINAPI dx_object_access(HANDLE handle, GLenum access)
{
    if (!dx_valid_access(access)) return dx_fail(ERROR_INVALID_DATA);
    ListLock<true> lock(dx_registry_lock);
    const auto it = dx_objects.find(handle);
    if (it == dx_objects.end()) return dx_fail(ERROR_INVALID_HANDLE);
    if (it->second->locked) return dx_fail(ERROR_BUSY);
    it->second->access = access;
    return TRUE;
}

struct DxMappedObject {
    DxInteropObject *object = nullptr;
    D3D11_MAPPED_SUBRESOURCE mapped{};
    bool mapped_active = false;
};

void dx_copy_rows(const DxMappedObject &task, bool lock)
{
    auto &object = *task.object;
    auto *mapped = static_cast<BYTE *>(task.mapped.pData);
    if (!object.texture) {
        auto *data = object.buffer->data();
        if (lock) memcpy(data, mapped, object.row_bytes);
        else memcpy(mapped, data, object.row_bytes);
        return;
    }
    auto *data = object.texture->levels[0].rgba;
    for (UINT y = 0; y < object.rows; ++y) {
        auto *gl_row = data + size_t(object.rows - y - 1) * object.row_bytes;
        auto *dx_row = mapped + size_t(y) * task.mapped.RowPitch;
        auto *dst = lock ? gl_row : dx_row;
        const auto *src = lock ? dx_row : gl_row;
        if (object.bgra) dx_swap_red_blue(dst, src, object.row_bytes / 4);
        else memcpy(dst, src, object.row_bytes);
    }
}

BOOL dx_transfer_objects(HANDLE handle, GLint count, const HANDLE *handles, bool lock_objects)
{
    if (!current || in_surface_setup || count < 0 || (count && !handles) || !outside_primitive())
        return dx_fail(ERROR_INVALID_DATA);

    ListLock<true> lock(dx_registry_lock);
    const auto it = dx_devices.find(handle);
    if (it == dx_devices.end()) return dx_fail(ERROR_INVALID_HANDLE);
    auto &device = *it->second;
    if (size_t(count) > device.registrations) return dx_fail(ERROR_INVALID_DATA);
    if (!count) return TRUE;
    std::unique_ptr<DxMappedObject[]> tasks(new (std::nothrow) DxMappedObject[count]);
    if (!tasks) return dx_fail(ERROR_OUTOFMEMORY);
    for (GLint i = 0; i < count; ++i) {
        const auto found = dx_objects.find(handles[i]);
        if (found == dx_objects.end() || found->second->device != &device ||
            found->second->context != current)
            return dx_fail(ERROR_INVALID_DATA);
        auto &object = *found->second;
        if (object.locked == lock_objects) return dx_fail(lock_objects ? ERROR_BUSY : ERROR_NOT_LOCKED);
        if (std::any_of(tasks.get(), tasks.get() + i, [&](const DxMappedObject &prior) {
                return prior.object->identity.get() == object.identity.get();
            }))
            return dx_fail(ERROR_INVALID_DATA);
        if (lock_objects && std::any_of(dx_objects.begin(), dx_objects.end(), [&](const auto &entry) {
                return entry.second->locked && entry.second->identity.get() == object.identity.get();
            }))
            return dx_fail(ERROR_BUSY);
        if (object.buffer && (object.buffer->map_access || core_buffer_feedback_active(*object.buffer)))
            return dx_fail(ERROR_LOCK_FAILED);
        tasks[i].object = &object;
    }

    auto *queue = device.queue.get();
    bool success = true, writeback = false;
    for (GLint i = 0; i < count; ++i) {
        auto &task = tasks[i];
        auto &object = *task.object;
        if (!lock_objects && object.access == dx_read_only) continue;
        // Preserving old contents for WRITE_DISCARD is permitted. Reading
        // through staging also waits for prior Direct3D writes on lock.
        if (lock_objects) queue->CopyResource(object.staging.get(), object.resource.get());
        const HRESULT hr = queue->Map(object.staging.get(), 0,
            lock_objects ? D3D11_MAP_READ : D3D11_MAP_WRITE, 0, &task.mapped);
        task.mapped_active = SUCCEEDED(hr);
        if (!task.mapped_active || !task.mapped.pData ||
            (object.texture && task.mapped.RowPitch < object.row_bytes)) {
            success = false;
            break;
        }
        writeback |= !lock_objects;
    }

    // Prepare the whole batch before changing either side's storage.
    ListLock<true> texture_lock(current->list_space->texture_lock);
    for (GLint i = 0; i < count; ++i) {
        auto &task = tasks[i];
        if (!task.mapped_active) continue;
        if (success) dx_copy_rows(task, lock_objects);
        queue->Unmap(task.object->staging.get(), 0);
    }
    if (!success) return dx_fail(ERROR_LOCK_FAILED);
    if (writeback) {
        for (GLint i = 0; i < count; ++i) {
            const auto &object = *tasks[i].object;
            if (object.access != dx_read_only)
                queue->CopyResource(object.resource.get(), object.staging.get());
        }
        queue->End(device.handoff.get());
        queue->Flush();
        if (poll_core_query(queue, device.handoff.get(), nullptr, 0, 5000000000ull) != S_OK)
            return dx_fail(ERROR_LOCK_FAILED);
    }
    for (GLint i = 0; i < count; ++i) {
        auto &object = *tasks[i].object;
        object.locked = lock_objects;
        if (object.texture) {
            object.texture->dx_locked = lock_objects;
            if (lock_objects) object.texture->revision = InterlockedIncrement64(&image_revision);
        } else {
            object.buffer->dx_locked = lock_objects;
        }
    }
    return TRUE;
}

BOOL WINAPI dx_lock_objects(HANDLE device, GLint count, HANDLE *objects)
{
    return dx_transfer_objects(device, count, objects, true);
}

BOOL WINAPI dx_unlock_objects(HANDLE device, GLint count, HANDLE *objects)
{
    return dx_transfer_objects(device, count, objects, false);
}

PROC dx_interop_proc(LPCSTR name)
{
    if (!strcmp(name, "wglDXSetResourceShareHandleNV")) return reinterpret_cast<PROC>(dx_set_resource_share_handle);
    if (!strcmp(name, "wglDXOpenDeviceNV")) return reinterpret_cast<PROC>(dx_open_device);
    if (!strcmp(name, "wglDXCloseDeviceNV")) return reinterpret_cast<PROC>(dx_close_device);
    if (!strcmp(name, "wglDXRegisterObjectNV")) return reinterpret_cast<PROC>(dx_register_object);
    if (!strcmp(name, "wglDXUnregisterObjectNV")) return reinterpret_cast<PROC>(dx_unregister_object);
    if (!strcmp(name, "wglDXObjectAccessNV")) return reinterpret_cast<PROC>(dx_object_access);
    if (!strcmp(name, "wglDXLockObjectsNV")) return reinterpret_cast<PROC>(dx_lock_objects);
    if (!strcmp(name, "wglDXUnlockObjectsNV")) return reinterpret_cast<PROC>(dx_unlock_objects);
    return nullptr;
}
#endif
