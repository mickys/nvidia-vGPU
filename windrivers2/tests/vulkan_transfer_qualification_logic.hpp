// SPDX-License-Identifier: MIT
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace osvgpu_transfer_qualification {
struct Identity {
    uint32_t luid_low = 0;
    int32_t luid_high = 0;
    bool software = true;
    bool osvgpu = false;
};

inline bool exact_candidate(const Identity &candidate, uint32_t low, int32_t high)
{
    return !candidate.software && candidate.osvgpu &&
        candidate.luid_low == low && candidate.luid_high == high;
}

inline void make_payload(uint8_t *bytes, size_t size, uint8_t value)
{
    for (size_t i = 0; i < size; ++i)
        bytes[i] = static_cast<uint8_t>(value + (i * 37u) % 251u);
}

inline bool verify_guarded_copy(const uint8_t *actual, const uint8_t *expected,
    size_t total, size_t offset, size_t length)
{
    if (!actual || !expected || offset > total || length > total - offset)
        return false;
    return std::memcmp(actual, expected, total) == 0;
}

// Small callback contract shared by the loader runner and offline fixture.
// Ops methods emit their own stage receipts and return false on failure.
template<class Ops>
bool run_copy(Ops &ops)
{
    bool ok = ops.select_exact_nonsoftware_osvgpu();
    if (ok) ok = ops.query_coherent_transfer_profile();
    if (ok) ok = ops.create_write_bind_buffers();
    if (ok) ok = ops.record_copy_submit_and_wait();
    if (ok) ok = ops.verify_all_bytes_and_guards();
    ops.cleanup();
    return ok;
}
}
