// SPDX-License-Identifier: MIT

static bool parse_adapter_guid(const wchar_t (&text)[40], uint8_t *uuid)
{
    if (text[0] != L'{' || text[37] != L'}' || text[38]) return false;
    uint8_t bytes[VK_UUID_SIZE]{};
    unsigned digit = 0;
    uint8_t nonzero = 0;
    for (unsigned i = 1; i < 37; ++i) {
        const wchar_t ch = text[i];
        if (i == 9 || i == 14 || i == 19 || i == 24) {
            if (ch != L'-') return false;
            continue;
        }
        unsigned value;
        if (ch >= L'0' && ch <= L'9') value = ch - L'0';
        else if (ch >= L'a' && ch <= L'f') value = ch - L'a' + 10;
        else if (ch >= L'A' && ch <= L'F') value = ch - L'A' + 10;
        else return false;
        bytes[digit / 2] |= static_cast<uint8_t>(value << (digit % 2 ? 0 : 4));
        nonzero |= static_cast<uint8_t>(value);
        ++digit;
    }
    if (!nonzero) return false;
    std::memcpy(uuid, bytes, sizeof(bytes));
    return true;
}

static bool query_adapter_uuid(const osvgpu_wddm_calls &calls, LUID luid, uint8_t *uuid)
{
    D3DKMT_OPENADAPTERFROMLUID adapter{};
    adapter.AdapterLuid = luid;
    if (calls.open_adapter(&adapter) != STATUS_SUCCESS) return false;

    D3DKMT_QUERY_ADAPTER_UNIQUE_GUID guid{};
    D3DKMT_QUERYADAPTERINFO query{};
    query.hAdapter = adapter.hAdapter;
    query.Type = KMTQAITYPE_QUERY_ADAPTER_UNIQUE_GUID;
    query.pPrivateDriverData = &guid;
    query.PrivateDriverDataSize = sizeof(guid);
    const NTSTATUS status = calls.query_adapter(&query);
    D3DKMT_CLOSEADAPTER close{};
    close.hAdapter = adapter.hAdapter;
    return calls.close_adapter(&close) == STATUS_SUCCESS &&
        status == STATUS_SUCCESS && parse_adapter_guid(guid.AdapterUniqueGUID, uuid);
}
