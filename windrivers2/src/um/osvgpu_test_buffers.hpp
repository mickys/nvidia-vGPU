#pragma once

/* Exercise the runtime allocation, upload, dynamic map and staging readback
 * paths independently of shader execution. Every byte must survive the copy. */
static HRESULT osvgpu_test_buffers(ID3D11Device *device, ID3D11DeviceContext *context)
{
    constexpr UINT size = 256;
    BYTE expected[size];
    for (UINT i = 0; i < size; ++i) expected[i] = static_cast<BYTE>(i ^ 0xa5);
    for (UINT kind = 0; kind < 3; ++kind) {
        ID3D11Buffer *buffer = nullptr, *staging = nullptr;
        D3D11_BUFFER_DESC desc = {};
        desc.ByteWidth = size;
        desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        desc.Usage = kind == 0 ? D3D11_USAGE_IMMUTABLE :
            kind == 1 ? D3D11_USAGE_DEFAULT : D3D11_USAGE_DYNAMIC;
        desc.CPUAccessFlags = kind == 2 ? D3D11_CPU_ACCESS_WRITE : 0;
        D3D11_SUBRESOURCE_DATA initial = {};
        initial.pSysMem = expected;
        HRESULT status = device->CreateBuffer(&desc, kind == 0 ? &initial : nullptr, &buffer);
        printf("BufferCreate kind=%u hr=0x%08lx\n", kind, static_cast<unsigned long>(status));
        if (FAILED(status)) return status;
        if (kind == 1) context->UpdateSubresource(buffer, 0, nullptr, expected, 0, 0);
        if (kind == 2) {
            D3D11_MAPPED_SUBRESOURCE mapped = {};
            status = context->Map(buffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
            if (SUCCEEDED(status)) {
                memcpy(mapped.pData, expected, size);
                context->Unmap(buffer, 0);
            }
        }
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (SUCCEEDED(status)) status = device->CreateBuffer(&desc, nullptr, &staging);
        if (SUCCEEDED(status)) {
            context->CopyResource(staging, buffer);
            D3D11_MAPPED_SUBRESOURCE mapped = {};
            status = context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped);
            if (SUCCEEDED(status)) {
                if (!mapped.pData || memcmp(mapped.pData, expected, size) != 0) status = E_FAIL;
                context->Unmap(staging, 0);
            }
        }
        if (staging) staging->Release();
        buffer->Release();
        printf("BufferReadback kind=%u bytes=%u hr=0x%08lx\n", kind, size,
            static_cast<unsigned long>(status));
        if (FAILED(status)) return status;
    }
    return S_OK;
}
