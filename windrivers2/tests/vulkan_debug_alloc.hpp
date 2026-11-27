// SPDX-License-Identifier: MIT
// Allocation callbacks that account for every block. Nothing is forgiven:
// releasing a block the callbacks never returned ends the test. Allocators that
// share a ledger may release each other's blocks, and each such release is
// recorded so that a check can require exactly the ones it expects.
#pragma once
#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#ifndef VK_USE_PLATFORM_WIN32_KHR
#define VK_USE_PLATFORM_WIN32_KHR
#endif
#include <windows.h>
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_win32.h> // also when vulkan.h came in without the platform macro

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <malloc.h>
#include <map>
#include <vector>

#define WSI_CHECK(condition) \
    do { \
        if (!(condition)) { \
            std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #condition); \
            std::fflush(stdout); \
            std::exit(1); \
        } \
    } while (0)

#define WSI_INSTANCE_FN(name) \
    const auto name = reinterpret_cast<PFN_##name>(gipa(instance, #name)); \
    WSI_CHECK(name)
#define WSI_DEVICE_FN(name) \
    const auto name = reinterpret_cast<PFN_##name>(gdpa(device, #name)); \
    WSI_CHECK(name)

namespace wsi_checks {

struct Allocator;

struct Ledger {
    struct Block {
        size_t size;
        const Allocator *owner;
        bool from_driver; // requested by code in osvgpu-vulkan-icd.dll
    };
    struct CrossFree {
        void *memory;
        size_t size;
        const Allocator *from, *to;
    };
    CRITICAL_SECTION lock;
    std::map<void *, Block> blocks;
    std::vector<CrossFree> crossed;
    Ledger() { InitializeCriticalSection(&lock); }
    ~Ledger() { DeleteCriticalSection(&lock); }
    Ledger(const Ledger &) = delete;
};

inline bool called_from_driver(void *address)
{
    HMODULE caller = nullptr;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
        GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        static_cast<const char *>(address), &caller);
    const HMODULE driver = GetModuleHandleA("osvgpu-vulkan-icd.dll");
    return driver && caller == driver;
}

struct Allocator {
    Ledger own;
    Ledger &ledger;
    bool fail = false;
    unsigned refused = 0;
    bool first_refusal_from_driver = false;
    VkAllocationCallbacks callbacks{this, allocate, reallocate, release, nullptr, nullptr};

    Allocator() : ledger(own) {}
    explicit Allocator(Ledger &shared) : ledger(shared) {}
    Allocator(const Allocator &) = delete;

    void *take(size_t size, size_t alignment, bool from_driver)
    {
        EnterCriticalSection(&ledger.lock);
        void *memory = nullptr;
        if (fail) {
            if (!refused++) first_refusal_from_driver = from_driver;
        } else {
            memory = _aligned_malloc(size ? size : 1, alignment < 16 ? 16 : alignment);
            if (memory) {
                // Stale bytes must not satisfy a later content search.
                std::memset(memory, 0xa5, size);
                ledger.blocks[memory] = {size, this, from_driver};
            }
        }
        LeaveCriticalSection(&ledger.lock);
        return memory;
    }
    static void *VKAPI_CALL allocate(void *user, size_t size, size_t alignment,
        VkSystemAllocationScope)
    {
        return static_cast<Allocator *>(user)->take(size, alignment,
            called_from_driver(__builtin_return_address(0)));
    }
    static void *VKAPI_CALL reallocate(void *user, void *original, size_t size,
        size_t alignment, VkSystemAllocationScope)
    {
        auto *self = static_cast<Allocator *>(user);
        const bool from_driver = called_from_driver(__builtin_return_address(0));
        if (!original) return self->take(size, alignment, from_driver);
        if (!size) { release(user, original); return nullptr; }
        EnterCriticalSection(&self->ledger.lock);
        const auto found = self->ledger.blocks.find(original);
        WSI_CHECK(found != self->ledger.blocks.end() && found->second.owner == self);
        void *memory = self->fail ? nullptr :
            _aligned_realloc(original, size, alignment < 16 ? 16 : alignment);
        if (memory) {
            self->ledger.blocks.erase(original);
            self->ledger.blocks[memory] = {size, self, from_driver};
        }
        LeaveCriticalSection(&self->ledger.lock);
        return memory;
    }
    static void VKAPI_CALL release(void *user, void *memory)
    {
        if (!memory) return;
        auto *self = static_cast<Allocator *>(user);
        EnterCriticalSection(&self->ledger.lock);
        const auto found = self->ledger.blocks.find(memory);
        if (found == self->ledger.blocks.end()) {
            std::printf("FAIL release of %p, which these callbacks never returned\n", memory);
            std::fflush(stdout);
            std::exit(1);
        }
        if (found->second.owner != self)
            self->ledger.crossed.push_back({memory, found->second.size,
                found->second.owner, self});
        self->ledger.blocks.erase(found);
        _aligned_free(memory);
        LeaveCriticalSection(&self->ledger.lock);
    }

    unsigned live() const
    {
        EnterCriticalSection(&ledger.lock);
        unsigned count = 0;
        for (const auto &block : ledger.blocks) count += block.second.owner == this;
        LeaveCriticalSection(&ledger.lock);
        return count;
    }
    unsigned live_from_driver() const
    {
        unsigned count = 0;
        for (const auto &block : ledger.blocks)
            count += block.second.owner == this && block.second.from_driver;
        return count;
    }
    bool owns(const void *memory, size_t size) const
    {
        const auto found = ledger.blocks.find(const_cast<void *>(memory));
        return found != ledger.blocks.end() && found->second.owner == this &&
            found->second.size == size;
    }
    // Live blocks of this allocator that contain every one of the byte strings.
    unsigned holding(const void *first, size_t first_size, const void *second,
        size_t second_size) const
    {
        const auto contains = [](const void *block, size_t size, const void *bytes,
                                  size_t length) {
            for (size_t at = 0; at + length <= size; ++at)
                if (!std::memcmp(static_cast<const char *>(block) + at, bytes, length))
                    return true;
            return false;
        };
        unsigned count = 0;
        for (const auto &block : ledger.blocks)
            count += block.second.owner == this &&
                contains(block.first, block.second.size, first, first_size) &&
                contains(block.first, block.second.size, second, second_size);
        return count;
    }
    // A label is retained when one block holds both its name and its color.
    unsigned holding(const VkDebugUtilsLabelEXT &label) const
    {
        return holding(label.pLabelName, std::strlen(label.pLabelName) + 1,
            label.color, sizeof(label.color));
    }
};

// One instance object (debug messenger or report callback) created and destroyed
// with its own callbacks, every block accounted for. instance_blocks must be the
// instance's allocator and object_blocks must share its ledger.
//
// Direct: the driver takes one block from the object's callbacks and returns it
// there; nothing crosses between allocators.
//
// Khronos loader 1.4.363 (loader/debug_utils.c): the driver's block behaves the
// same and the loader adds one of its own, also balanced. The handle the loader
// returns is a 4-byte index that it takes from the instance allocator
// (loader_instance_heap_alloc in terminator_Create*) but releases through the
// object's callbacks (loader_free_with_instance_fallback(pAllocator, ...) in
// terminator_Destroy* and in the failed-create rollback). That is the one
// cross-allocator release allowed here, and only for exactly that block. With a
// null instance allocator the index comes from the C heap, so an application
// then sees a release of a block its callbacks never returned.
template <typename Handle, typename Create, typename Destroy, typename Use>
void check_object_allocations(const char *what, bool direct, Allocator &instance_blocks,
    Allocator &object_blocks, Create create, Destroy destroy, Use use)
{
    Ledger &ledger = object_blocks.ledger;
    const auto check_index_release = [&](size_t before, const void *handle) {
        WSI_CHECK(ledger.crossed.size() == before + (direct ? 0 : 1));
        if (direct) return;
        const Ledger::CrossFree &released = ledger.crossed.back();
        WSI_CHECK(released.from == &instance_blocks && released.to == &object_blocks &&
            released.size == sizeof(uint32_t) && (!handle || released.memory == handle));
    };

    size_t before = ledger.crossed.size();
    Handle object = VK_NULL_HANDLE;
    object_blocks.fail = true;
    object_blocks.refused = 0;
    WSI_CHECK(create(&object_blocks.callbacks, &object) == VK_ERROR_OUT_OF_HOST_MEMORY);
    object_blocks.fail = false;
    // The first request turned down must be the driver's, so the error is too.
    WSI_CHECK(object_blocks.refused && (direct || object_blocks.first_refusal_from_driver));
    WSI_CHECK(!object_blocks.live());
    check_index_release(before, nullptr);
    std::printf("PASS %s: failed create releases everything (%s)\n", what,
        direct ? "no cross-allocator release" : "loader releases its instance-heap index");

    before = ledger.crossed.size();
    object = VK_NULL_HANDLE;
    WSI_CHECK(create(&object_blocks.callbacks, &object) == VK_SUCCESS && object);
    const void *handle = reinterpret_cast<const void *>(object);
    if (direct) {
        WSI_CHECK(object_blocks.live() == 1);
    } else {
        WSI_CHECK(object_blocks.live() == 2 && object_blocks.live_from_driver() == 1);
        WSI_CHECK(instance_blocks.owns(handle, sizeof(uint32_t)));
    }
    WSI_CHECK(ledger.crossed.size() == before);
    use();
    destroy(object, &object_blocks.callbacks);
    WSI_CHECK(!object_blocks.live());
    check_index_release(before, handle);
    std::printf("PASS %s: destroy releases the driver's block to the creating callbacks%s\n",
        what, direct ? "" : "; the only crossed release is the loader's 4-byte handle");

    // Without its own callbacks the object lives in the instance allocator.
    before = ledger.crossed.size();
    object = VK_NULL_HANDLE;
    WSI_CHECK(create(nullptr, &object) == VK_SUCCESS && object);
    use();
    destroy(object, nullptr);
    WSI_CHECK(!object_blocks.live() && ledger.crossed.size() == before);
    std::printf("PASS %s: instance-allocator fallback\n", what);
}

} // namespace wsi_checks
