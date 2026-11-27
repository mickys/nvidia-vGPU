// SPDX-License-Identifier: MIT
//
// Command pool lifetime scenarios across threads, shared by
// test_vulkan_core_basics.cpp (real adapter, through a loader) and
// test_vulkan_core_lifetime.cpp (the ICD linked with WDDM callbacks).
//
// Applications synchronize each command pool themselves, not the device. A
// driver that resets a secondary and then looks for the primaries referring to
// it must not touch another pool's recordings, which their owner may be
// changing or freeing at that moment.
#pragma once

#include <vulkan/vulkan.h>
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstdio>

namespace pool_lifetime {

// Application allocator for command pools. Every block has its own pages, and a
// freed block is decommitted but stays reserved, so any later driver access
// faults. The handler counts the fault, maps a zeroed page and lets the thread
// continue, so one stale read is reported instead of ending the run.
struct Guard {
    static constexpr uint64_t magic = 0x6f737667'67756172ull;
    static constexpr size_t page = 4096;
    std::atomic<long> live{0}, total{0};
    // When not negative, the number of allocations that still succeed.
    std::atomic<long> fail_after{-1};
    // Called on the freeing thread, after the block became inaccessible.
    void (*after_free)(void *) = nullptr;
    void *after_free_context = nullptr;
    VkAllocationCallbacks callbacks{};

    static std::atomic<long> &violations()
    {
        static std::atomic<long> count{0};
        return count;
    }
    static LONG CALLBACK handler(EXCEPTION_POINTERS *exception)
    {
        const EXCEPTION_RECORD &record = *exception->ExceptionRecord;
        if (record.ExceptionCode != static_cast<DWORD>(EXCEPTION_ACCESS_VIOLATION) ||
            record.NumberParameters < 2) return EXCEPTION_CONTINUE_SEARCH;
        const auto address = static_cast<uintptr_t>(record.ExceptionInformation[1]);
        MEMORY_BASIC_INFORMATION region{};
        if (!VirtualQuery(reinterpret_cast<void *>(address), &region, sizeof(region)) ||
            region.State != MEM_RESERVE || !region.AllocationBase ||
            *static_cast<const uint64_t *>(region.AllocationBase) != magic)
            return EXCEPTION_CONTINUE_SEARCH;
        if (!VirtualAlloc(reinterpret_cast<void *>(address & ~(page - 1)), page,
                MEM_COMMIT, PAGE_READWRITE)) return EXCEPTION_CONTINUE_SEARCH;
        ++violations();
        return EXCEPTION_CONTINUE_EXECUTION;
    }

    Guard()
    {
        static void *const installed = AddVectoredExceptionHandler(1, handler);
        (void)installed;
        callbacks.pUserData = this;
        callbacks.pfnAllocation = allocate;
        callbacks.pfnReallocation = reallocate;
        callbacks.pfnFree = release;
    }
    static void *VKAPI_CALL allocate(void *user, size_t size, size_t alignment,
        VkSystemAllocationScope)
    {
        auto *self = static_cast<Guard *>(user);
        const long left = self->fail_after.load();
        if (!left || alignment > page) return nullptr;
        if (left > 0) self->fail_after = left - 1;
        const size_t bytes = (size + page - 1) & ~(page - 1);
        auto *base = static_cast<uint8_t *>(VirtualAlloc(nullptr, bytes + page,
            MEM_RESERVE, PAGE_NOACCESS));
        if (!base || !VirtualAlloc(base, bytes + page, MEM_COMMIT, PAGE_READWRITE))
            return nullptr;
        reinterpret_cast<uint64_t *>(base)[0] = magic;
        reinterpret_cast<uint64_t *>(base)[1] = bytes;
        ++self->live;
        ++self->total;
        return base + page;
    }
    static void *VKAPI_CALL reallocate(void *, void *, size_t, size_t,
        VkSystemAllocationScope)
    {
        return nullptr;
    }
    static void VKAPI_CALL release(void *user, void *pointer)
    {
        if (!pointer) return;
        auto *self = static_cast<Guard *>(user);
        auto *base = static_cast<uint8_t *>(pointer) - page;
        VirtualFree(pointer, reinterpret_cast<uint64_t *>(base)[1], MEM_DECOMMIT);
        --self->live;
        if (self->after_free) self->after_free(self->after_free_context);
    }
};

struct Table {
    VkDevice device = VK_NULL_HANDLE;
    PFN_vkCreateCommandPool CreateCommandPool = nullptr;
    PFN_vkDestroyCommandPool DestroyCommandPool = nullptr;
    PFN_vkResetCommandPool ResetCommandPool = nullptr;
    PFN_vkAllocateCommandBuffers AllocateCommandBuffers = nullptr;
    PFN_vkFreeCommandBuffers FreeCommandBuffers = nullptr;
    PFN_vkBeginCommandBuffer BeginCommandBuffer = nullptr;
    PFN_vkEndCommandBuffer EndCommandBuffer = nullptr;
    PFN_vkResetCommandBuffer ResetCommandBuffer = nullptr;
    PFN_vkCmdPipelineBarrier CmdPipelineBarrier = nullptr;
    PFN_vkCmdExecuteCommands CmdExecuteCommands = nullptr;
    bool complete() const
    {
        return CreateCommandPool && DestroyCommandPool && ResetCommandPool &&
            AllocateCommandBuffers && FreeCommandBuffers && BeginCommandBuffer &&
            EndCommandBuffer && ResetCommandBuffer && CmdPipelineBarrier &&
            CmdExecuteCommands;
    }
};

inline VkCommandPool make_pool(const Table &vk, const VkAllocationCallbacks *allocator)
{
    VkCommandPoolCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    VkCommandPool pool = VK_NULL_HANDLE;
    if (vk.CreateCommandPool(vk.device, &info, allocator, &pool) != VK_SUCCESS)
        return VK_NULL_HANDLE;
    return pool;
}

inline VkCommandBuffer make_buffer(const Table &vk, VkCommandPool pool,
    VkCommandBufferLevel level)
{
    VkCommandBufferAllocateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    info.commandPool = pool;
    info.level = level;
    info.commandBufferCount = 1;
    VkCommandBuffer buffer = VK_NULL_HANDLE;
    if (vk.AllocateCommandBuffers(vk.device, &info, &buffer) != VK_SUCCESS)
        return VK_NULL_HANDLE;
    return buffer;
}

inline VkResult begin(const Table &vk, VkCommandBuffer buffer, bool secondary)
{
    VkCommandBufferInheritanceInfo inheritance{};
    inheritance.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO;
    VkCommandBufferBeginInfo info{};
    info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    if (secondary) info.pInheritanceInfo = &inheritance;
    return vk.BeginCommandBuffer(buffer, &info);
}

// Adds recorded commands that own separate allocations and need no resources.
inline void record_barriers(const Table &vk, VkCommandBuffer buffer, unsigned count)
{
    VkMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    for (unsigned i = 0; i < count; ++i)
        vk.CmdPipelineBarrier(buffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);
}

// One thread resets, re-records or empties pool A's primary. From inside each
// free callback of that operation, a second thread resets and re-records a
// secondary of pool B that the primary never referred to, and the first thread
// waits for it. This fixes the interleaving: the primary's commands are being
// freed while the driver looks for the secondary's dependents.
struct Elsewhere {
    const Table *vk = nullptr;
    VkCommandBuffer secondary = VK_NULL_HANDLE;
    HANDLE go = nullptr, done = nullptr;
    DWORD owner = 0;
    std::atomic<bool> armed{false}, quit{false};
    std::atomic<unsigned> handoffs{0}, timeouts{0}, errors{0};

    static void on_free(void *context)
    {
        auto *self = static_cast<Elsewhere *>(context);
        if (!self->armed || GetCurrentThreadId() != self->owner) return;
        SetEvent(self->go);
        if (WaitForSingleObject(self->done, 10000) != WAIT_OBJECT_0) {
            ++self->timeouts;
            self->armed = false;
        } else ++self->handoffs;
    }
    static DWORD WINAPI worker(void *context)
    {
        auto *self = static_cast<Elsewhere *>(context);
        for (;;) {
            if (WaitForSingleObject(self->go, INFINITE) != WAIT_OBJECT_0) return 1;
            if (self->quit) return 0;
            const Table &vk = *self->vk;
            if (vk.ResetCommandBuffer(self->secondary, 0) != VK_SUCCESS ||
                begin(vk, self->secondary, true) != VK_SUCCESS) ++self->errors;
            else {
                record_barriers(vk, self->secondary, 1);
                if (vk.EndCommandBuffer(self->secondary) != VK_SUCCESS) ++self->errors;
            }
            SetEvent(self->done);
        }
    }
};

struct ElsewhereResult {
    unsigned handoffs = 0, timeouts = 0, errors = 0;
    long violations = 0, live_after = 0;
    bool setup = false;
};

inline ElsewhereResult reset_while_recording_elsewhere(const Table &vk)
{
    ElsewhereResult result;
    Guard guard;
    Elsewhere shared;
    shared.vk = &vk;
    shared.owner = GetCurrentThreadId();
    shared.go = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    shared.done = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    const VkCommandPool mine = make_pool(vk, &guard.callbacks);
    const VkCommandPool other = make_pool(vk, nullptr);
    if (!shared.go || !shared.done || !mine || !other) return result;
    const VkCommandBuffer primary = make_buffer(vk, mine, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
    shared.secondary = make_buffer(vk, other, VK_COMMAND_BUFFER_LEVEL_SECONDARY);
    if (!primary || !shared.secondary || begin(vk, shared.secondary, true) != VK_SUCCESS ||
        vk.EndCommandBuffer(shared.secondary) != VK_SUCCESS) return result;
    HANDLE thread = CreateThread(nullptr, 0, Elsewhere::worker, &shared, 0, nullptr);
    if (!thread) return result;
    guard.after_free = Elsewhere::on_free;
    guard.after_free_context = &shared;
    const long before = Guard::violations();
    result.setup = true;
    // The three ways an owner discards a recording while keeping the buffer.
    for (unsigned method = 0; method < 3; ++method) {
        if (begin(vk, primary, false) != VK_SUCCESS) ++shared.errors;
        record_barriers(vk, primary, 4);
        if (vk.EndCommandBuffer(primary) != VK_SUCCESS) ++shared.errors;
        shared.armed = true;
        if (method == 0) {
            if (vk.ResetCommandBuffer(primary, 0) != VK_SUCCESS) ++shared.errors;
        } else if (method == 1) {
            if (begin(vk, primary, false) != VK_SUCCESS) ++shared.errors;
        } else if (vk.ResetCommandPool(vk.device, mine, 0) != VK_SUCCESS) ++shared.errors;
        shared.armed = false;
        if (method == 1 && vk.EndCommandBuffer(primary) != VK_SUCCESS) ++shared.errors;
    }
    // The primary is still usable after all of it.
    if (begin(vk, primary, false) != VK_SUCCESS ||
        vk.EndCommandBuffer(primary) != VK_SUCCESS) ++shared.errors;
    shared.quit = true;
    SetEvent(shared.go);
    if (WaitForSingleObject(thread, 10000) != WAIT_OBJECT_0) ++shared.timeouts;
    CloseHandle(thread);
    vk.DestroyCommandPool(vk.device, other, nullptr);
    vk.DestroyCommandPool(vk.device, mine, &guard.callbacks);
    CloseHandle(shared.go);
    CloseHandle(shared.done);
    result.handoffs = shared.handoffs;
    result.timeouts = shared.timeouts;
    result.errors = shared.errors;
    result.violations = Guard::violations() - before;
    result.live_after = guard.live;
    return result;
}

// Several threads, each with a pool of primaries and a pool of secondaries.
// While one primary of each thread is being recorded, the thread (and every
// other thread) resets, frees and destroys secondaries, which makes the driver
// search all pools. The primary that refers to no secondary must always end
// successfully.
struct Stress {
    const Table *vk = nullptr;
    unsigned rounds = 0;
    std::atomic<unsigned> errors{0}, unrelated_ended{0}, dependent_ended{0},
        secondary_resets{0};
    Guard guard;

    static DWORD WINAPI worker(void *context)
    {
        auto *self = static_cast<Stress *>(context);
        const Table &vk = *self->vk;
        const auto fail = [self] { ++self->errors; };
        const VkCommandPool primaries = make_pool(vk, &self->guard.callbacks);
        VkCommandPool secondaries = make_pool(vk, nullptr);
        if (!primaries || !secondaries) { fail(); return 1; }
        const VkCommandBuffer unrelated =
            make_buffer(vk, primaries, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
        const VkCommandBuffer dependent =
            make_buffer(vk, primaries, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
        VkCommandBuffer secondary =
            make_buffer(vk, secondaries, VK_COMMAND_BUFFER_LEVEL_SECONDARY);
        if (!unrelated || !dependent || !secondary) { fail(); return 1; }
        const auto record_secondary = [&] {
            if (begin(vk, secondary, true) != VK_SUCCESS) return fail();
            record_barriers(vk, secondary, 2);
            if (vk.EndCommandBuffer(secondary) != VK_SUCCESS) fail();
        };
        record_secondary();
        for (unsigned round = 0; round < self->rounds; ++round) {
            // Implicit reset of both primaries frees the previous recordings.
            if (begin(vk, unrelated, false) != VK_SUCCESS) fail();
            record_barriers(vk, unrelated, 2);
            // A dependency on a secondary that lives in another pool.
            if (begin(vk, dependent, false) != VK_SUCCESS) fail();
            vk.CmdExecuteCommands(dependent, 1, &secondary);
            if (vk.EndCommandBuffer(dependent) == VK_SUCCESS) ++self->dependent_ended;
            else fail();
            record_barriers(vk, unrelated, 1);
            switch (round % 4) {
            case 0:
                if (vk.ResetCommandBuffer(secondary, 0) != VK_SUCCESS) fail();
                break;
            case 1:
                if (vk.ResetCommandPool(vk.device, secondaries, 0) != VK_SUCCESS) fail();
                break;
            case 2:
                vk.FreeCommandBuffers(vk.device, secondaries, 1, &secondary);
                secondary = make_buffer(vk, secondaries, VK_COMMAND_BUFFER_LEVEL_SECONDARY);
                if (!secondary) { fail(); return 1; }
                break;
            default:
                vk.DestroyCommandPool(vk.device, secondaries, nullptr);
                secondaries = make_pool(vk, nullptr);
                secondary = secondaries ? make_buffer(vk, secondaries,
                    VK_COMMAND_BUFFER_LEVEL_SECONDARY) : VK_NULL_HANDLE;
                if (!secondary) { fail(); return 1; }
                break;
            }
            ++self->secondary_resets;
            record_barriers(vk, unrelated, 1);
            if (vk.EndCommandBuffer(unrelated) == VK_SUCCESS) ++self->unrelated_ended;
            else fail();
            record_secondary();
        }
        vk.DestroyCommandPool(vk.device, primaries, &self->guard.callbacks);
        vk.DestroyCommandPool(vk.device, secondaries, nullptr);
        return 0;
    }
};

struct StressResult {
    unsigned threads = 0, rounds = 0, errors = 0, unrelated_ended = 0,
        dependent_ended = 0, secondary_resets = 0;
    long violations = 0, live_after = 0, allocations = 0;
    bool finished = false;
};

inline StressResult cross_pool_stress(const Table &vk, unsigned rounds)
{
    constexpr unsigned thread_count = 8;
    Stress shared;
    shared.vk = &vk;
    shared.rounds = rounds;
    StressResult result;
    result.threads = thread_count;
    result.rounds = rounds;
    const long before = Guard::violations();
    HANDLE threads[thread_count]{};
    unsigned started = 0;
    for (; started < thread_count; ++started) {
        threads[started] = CreateThread(nullptr, 0, Stress::worker, &shared, 0, nullptr);
        if (!threads[started]) break;
    }
    // On a timeout the caller must report and end the process: the threads
    // still use this frame.
    result.finished = started == thread_count &&
        WaitForMultipleObjects(started, threads, TRUE, 180000) < WAIT_OBJECT_0 + started;
    if (!result.finished) {
        std::fputs("FAIL cross-pool stress did not finish\n", stdout);
        std::fflush(stdout);
        TerminateProcess(GetCurrentProcess(), 3);
    }
    for (HANDLE thread : threads) CloseHandle(thread);
    result.errors = shared.errors;
    result.unrelated_ended = shared.unrelated_ended;
    result.dependent_ended = shared.dependent_ended;
    result.secondary_resets = shared.secondary_resets;
    result.violations = Guard::violations() - before;
    result.live_after = shared.guard.live;
    result.allocations = shared.guard.total;
    return result;
}

} // namespace pool_lifetime
