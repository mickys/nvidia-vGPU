// SPDX-License-Identifier: MIT
#ifdef _WIN32
#define VK_USE_PLATFORM_WIN32_KHR
#endif
#include <vulkan/vulkan.h>
#include <vulkan/vk_icd.h>
#include "vulkan_transfer_qualification_logic.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cerrno>
#include <climits>
#include <string>
#ifdef _WIN32
#include <windows.h>
#endif

using namespace osvgpu_transfer_qualification;

#ifndef _WIN32
int main() { std::puts("transfer qualification runner requires Windows"); return 2; }
#else
#define LOAD(type, name) reinterpret_cast<PFN_##type>(gipa(instance, #name))
struct Runner {
    HMODULE loader_module = nullptr, icd_module = nullptr;
    PFN_vkGetInstanceProcAddr gipa = nullptr;
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer command = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    VkBuffer source = VK_NULL_HANDLE, destination = VK_NULL_HANDLE;
    VkDeviceMemory source_memory = VK_NULL_HANDLE, destination_memory = VK_NULL_HANDLE;
    void *source_mapping = nullptr, *destination_mapping = nullptr;
    bool submitted = false;
    PFN_vkDestroyInstance destroy_instance = nullptr;
    PFN_vkDestroyDevice destroy_device = nullptr;
    PFN_vkDestroyCommandPool destroy_pool = nullptr;
    PFN_vkDestroyFence destroy_fence = nullptr;
    PFN_vkDestroyBuffer destroy_buffer = nullptr;
    PFN_vkFreeMemory free_memory = nullptr;
    uint32_t luid_low = 0, luid_high = 0;
    uint32_t queue_family = UINT32_MAX;
    VkQueueFamilyProperties selected_queue{};
    VkPhysicalDeviceMemoryProperties memory{};
    PFN_vkGetDeviceProcAddr gdpa = nullptr;
    uint8_t expected[256]{};
    uint32_t timeout_ms = 10000;
    bool failed = false;
    bool native_mode = false;

    bool stage(bool ok, const char *name, const char *detail = "") {
        std::printf("stage=%s result=%s%s%s\n", name, ok ? "ok" : "fail",
            detail[0] ? " detail=" : "", detail);
        if (!ok) failed = true;
        return ok;
    }
    template<class T> T dev(const char *name) {
        return reinterpret_cast<T>(gdpa ? gdpa(device, name) : nullptr);
    }
    bool select_exact_nonsoftware_osvgpu() {
        FARPROC raw_icd_gipa = GetProcAddress(icd_module, "vk_icdGetInstanceProcAddr");
        static_assert(sizeof(raw_icd_gipa) == sizeof(PFN_vkGetInstanceProcAddrLUNARG), "function pointer size mismatch");
        PFN_vkGetInstanceProcAddrLUNARG icd_gipa = nullptr;
        std::memcpy(&icd_gipa, &raw_icd_gipa, sizeof(icd_gipa));
        VkDirectDriverLoadingInfoLUNARG driver{};
        driver.sType = VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_INFO_LUNARG;
        driver.pfnGetInstanceProcAddr = icd_gipa;
        VkDirectDriverLoadingListLUNARG list{};
        list.sType = VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_LIST_LUNARG;
        list.mode = VK_DIRECT_DRIVER_LOADING_MODE_EXCLUSIVE_LUNARG;
        list.driverCount = 1; list.pDrivers = &driver;
        if (native_mode) {
            using Configure = BOOL (WINAPI *)(LUID);
            FARPROC raw = GetProcAddress(icd_module, "osvgpu_vulkan_configure_exact_luid");
            Configure configure = nullptr;
            static_assert(sizeof(raw) == sizeof(configure), "function pointer size mismatch");
            std::memcpy(&configure, &raw, sizeof(configure));
            LUID wanted{}; wanted.LowPart = luid_low;
            std::memcpy(&wanted.HighPart, &luid_high, sizeof(luid_high));
            if (!configure || !configure(wanted) || configure(wanted))
                return stage(false, "identity", "exact LUID configuration failed or allowed reconfiguration");
        }
        const char *exts[] = { VK_LUNARG_DIRECT_DRIVER_LOADING_EXTENSION_NAME,
            VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME,
            VK_KHR_EXTERNAL_MEMORY_CAPABILITIES_EXTENSION_NAME };
        VkApplicationInfo app{}; app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
        app.apiVersion = VK_API_VERSION_1_0;
        VkInstanceCreateInfo ci{}; ci.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
        ci.pNext = &list; ci.pApplicationInfo = &app;
        ci.enabledExtensionCount = native_mode ? 2 : 3; ci.ppEnabledExtensionNames = exts;
        const auto create = reinterpret_cast<PFN_vkCreateInstance>(gipa(nullptr, "vkCreateInstance"));
        if (!icd_gipa || !create) return stage(false, "instance", "direct-loader entry point missing");
        const VkResult create_result = create(&ci, nullptr, &instance);
        if (create_result != VK_SUCCESS) {
            char detail[96]{};
            std::snprintf(detail, sizeof(detail), "direct-loader instance creation returned %d", static_cast<int>(create_result));
            return stage(false, "instance", detail);
        }
        destroy_instance = reinterpret_cast<PFN_vkDestroyInstance>(gipa(instance, "vkDestroyInstance"));
        const auto enumerate = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(gipa(instance, "vkEnumeratePhysicalDevices"));
        const auto get_properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2KHR>(gipa(instance, "vkGetPhysicalDeviceProperties2KHR"));
        if (!enumerate || (!native_mode && !get_properties)) return stage(false, "identity", "loader dispatch missing device enumeration/properties2");
        LUID wanted{}; wanted.LowPart = luid_low; std::memcpy(&wanted.HighPart, &luid_high, sizeof(luid_high));
        uint32_t count = 0; VkResult result = enumerate(instance, &count, nullptr);
        if (result != VK_SUCCESS || !count) return stage(false, "identity", "loader returned zero devices");
        if (native_mode && count != 1) return stage(false, "identity", "native ICD must expose exactly one device");
        VkPhysicalDevice *devices = static_cast<VkPhysicalDevice *>(std::calloc(count, sizeof(*devices)));
        if (!devices) return stage(false, "identity", "host allocation failed");
        result = enumerate(instance, &count, devices);
        if (native_mode) {
            if (result != VK_SUCCESS || count != 1) { std::free(devices); return stage(false, "identity", "native device count changed"); }
            physical = devices[0]; std::free(devices);
            return stage(physical != VK_NULL_HANDLE, "identity", "exclusive ICD exact LUID and private KMT probe");
        }
        uint32_t matches = 0;
        for (uint32_t i = 0; result == VK_SUCCESS && i < count; ++i) {
            VkPhysicalDeviceIDProperties id{}; id.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
            VkPhysicalDeviceProperties2 properties{}; properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
            properties.pNext = &id;
            get_properties(devices[i], &properties);
            const auto &props = properties.properties;
            if (id.deviceLUIDValid && !std::memcmp(id.deviceLUID, &wanted, VK_LUID_SIZE) &&
                props.deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU &&
                std::strstr(props.deviceName, "Open Source vGPU") &&
                props.vendorID == 0x10de && props.deviceID == 0x26b1) {
                physical = devices[i]; ++matches;
            }
        }
        std::free(devices);
        if (result != VK_SUCCESS || matches != 1) {
            physical = VK_NULL_HANDLE;
            return stage(false, "identity", "loader identity must match exactly one hardware OSVGPU device");
        }
        return stage(true, "identity", "loader-dispatched nonsoftware exact-LUID match");
    }
    bool query_coherent_transfer_profile() {
        const auto queues = reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(gipa(instance, "vkGetPhysicalDeviceQueueFamilyProperties"));
        const auto memories = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(gipa(instance, "vkGetPhysicalDeviceMemoryProperties"));
        if (!queues || !memories) return stage(false, "profile", "loader query entry point missing");
        uint32_t count = 0; queues(physical, &count, nullptr);
        VkQueueFamilyProperties *families = static_cast<VkQueueFamilyProperties *>(std::calloc(count, sizeof(*families)));
        if (!families || !count) { std::free(families); return stage(false, "profile", "no queue families"); }
        queues(physical, &count, families);
        for (uint32_t i = 0; i < count; ++i) {
            if (families[i].queueCount && families[i].queueFlags == VK_QUEUE_TRANSFER_BIT) {
                queue_family = i; selected_queue = families[i]; break;
            }
        }
        std::free(families);
        memories(physical, &memory);
        uint32_t coherent_types = 0;
        for (uint32_t i = 0; i < memory.memoryTypeCount; ++i)
            if ((memory.memoryTypes[i].propertyFlags & (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) ==
                (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) ++coherent_types;
        if (queue_family == UINT32_MAX || !coherent_types) return stage(false, "profile", "transfer queue and coherent host-visible memory not both available");
        char detail[160]{};
        std::snprintf(detail, sizeof(detail), "family=%u flags=0x%x queues=%u coherent_types=%u",
            queue_family, selected_queue.queueFlags, selected_queue.queueCount, coherent_types);
        return stage(true, "profile", detail);
    }
    bool create_write_bind_buffers() {
        // Detailed Vulkan setup follows in helper below; all proc addresses come from loader GDPA.
        const auto create_device = reinterpret_cast<PFN_vkCreateDevice>(gipa(instance, "vkCreateDevice"));
        if (!create_device) return stage(false, "create", "vkCreateDevice missing");
        float priority = 1.0f;
        VkDeviceQueueCreateInfo q{}; q.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        q.queueFamilyIndex = queue_family; q.queueCount = 1; q.pQueuePriorities = &priority;
        VkDeviceCreateInfo ci{}; ci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO; ci.queueCreateInfoCount = 1; ci.pQueueCreateInfos = &q;
        if (create_device(physical, &ci, nullptr, &device) != VK_SUCCESS) return stage(false, "create", "vkCreateDevice failed");
        gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(gipa(instance, "vkGetDeviceProcAddr"));
        if (!gdpa) return stage(false, "create", "loader vkGetDeviceProcAddr missing");
        auto get_queue = dev<PFN_vkGetDeviceQueue>("vkGetDeviceQueue");
        destroy_device = dev<PFN_vkDestroyDevice>("vkDestroyDevice");
        auto create_buffer = dev<PFN_vkCreateBuffer>("vkCreateBuffer");
        auto reqs = dev<PFN_vkGetBufferMemoryRequirements>("vkGetBufferMemoryRequirements");
        auto alloc = dev<PFN_vkAllocateMemory>("vkAllocateMemory");
        auto bind = dev<PFN_vkBindBufferMemory>("vkBindBufferMemory");
        auto map = dev<PFN_vkMapMemory>("vkMapMemory");
        if (!get_queue || !destroy_device || !create_buffer || !reqs || !alloc || !bind || !map)
            return stage(false, "create", "required device dispatch missing");
        get_queue(device, queue_family, 0, &queue);
        VkBufferCreateInfo bi{}; bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO; bi.size = sizeof(expected);
        bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (create_buffer(device, &bi, nullptr, &source) != VK_SUCCESS || create_buffer(device, &bi, nullptr, &destination) != VK_SUCCESS)
            return stage(false, "buffer", "vkCreateBuffer failed");
        VkMemoryRequirements sr{}, dr{}; reqs(device, source, &sr); reqs(device, destination, &dr);
        auto alloc_bind = [&](VkMemoryRequirements &r, VkDeviceMemory &m, VkBuffer b) {
            uint32_t type = UINT32_MAX;
            for (uint32_t i=0; i<memory.memoryTypeCount; ++i)
                if ((r.memoryTypeBits & (1u<<i)) && (memory.memoryTypes[i].propertyFlags & (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) == (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) { type=i; break; }
            if (type == UINT32_MAX) return false;
            VkMemoryAllocateInfo ai{}; ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO; ai.allocationSize=r.size; ai.memoryTypeIndex=type;
            return alloc(device, &ai, nullptr, &m)==VK_SUCCESS && bind(device,b,m,0)==VK_SUCCESS;
        };
        if (!alloc_bind(sr, source_memory, source) || !alloc_bind(dr, destination_memory, destination))
            return stage(false, "memory", "host-visible coherent allocation/bind failed");
        void *src = nullptr, *dst = nullptr;
        if (map(device, source_memory, 0, sizeof(expected), 0, &src)!=VK_SUCCESS)
            return stage(false, "map", "source vkMapMemory failed");
        source_mapping = src;
        if (map(device,destination_memory,0,sizeof(expected),0,&dst)!=VK_SUCCESS)
            return stage(false, "map", "destination vkMapMemory failed");
        destination_mapping = dst;
        auto *s = static_cast<uint8_t *>(src); auto *d = static_cast<uint8_t *>(dst);
        std::memset(s, 0xa7, sizeof(expected)); std::memset(d, 0x5c, sizeof(expected));
        make_payload(expected + 32, 192, 0x13); std::memcpy(s + 32, expected + 32, 192);
        auto unmap = dev<PFN_vkUnmapMemory>("vkUnmapMemory");
        if (unmap) { unmap(device, source_memory); unmap(device, destination_memory); }
        source_mapping = destination_mapping = nullptr;
        return stage(true, "buffers", "2 host-coherent buffers bound; payload and guards initialized");
    }
    bool record_copy_submit_and_wait() {
        auto create_pool=dev<PFN_vkCreateCommandPool>("vkCreateCommandPool"); auto alloc_cmd=dev<PFN_vkAllocateCommandBuffers>("vkAllocateCommandBuffers");
        auto begin=dev<PFN_vkBeginCommandBuffer>("vkBeginCommandBuffer"); auto copy=dev<PFN_vkCmdCopyBuffer>("vkCmdCopyBuffer");
        auto end=dev<PFN_vkEndCommandBuffer>("vkEndCommandBuffer"); auto create_f=dev<PFN_vkCreateFence>("vkCreateFence");
        auto submit=dev<PFN_vkQueueSubmit>("vkQueueSubmit"); auto wait=dev<PFN_vkWaitForFences>("vkWaitForFences");
        if(!create_pool||!alloc_cmd||!begin||!copy||!end||!create_f||!submit||!wait) return stage(false,"record","required loader device dispatch missing");
        VkCommandPoolCreateInfo pi{}; pi.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO; pi.queueFamilyIndex=queue_family;
        if(create_pool(device,&pi,nullptr,&pool)!=VK_SUCCESS) return stage(false,"record","vkCreateCommandPool failed");
        VkCommandBufferAllocateInfo ai{}; ai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO; ai.commandPool=pool; ai.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY; ai.commandBufferCount=1;
        if(alloc_cmd(device,&ai,&command)!=VK_SUCCESS) return stage(false,"record","vkAllocateCommandBuffers failed");
        VkCommandBufferBeginInfo begin_info{}; begin_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        if(begin(command,&begin_info)!=VK_SUCCESS) return stage(false,"record","vkBeginCommandBuffer failed");
        VkBufferCopy region{32,32,192}; copy(command,source,destination,1,&region);
        if(end(command)!=VK_SUCCESS) return stage(false,"record","vkEndCommandBuffer failed");
        VkFenceCreateInfo fi{}; fi.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO; if(create_f(device,&fi,nullptr,&fence)!=VK_SUCCESS) return stage(false,"fence","vkCreateFence failed");
        VkSubmitInfo si{}; si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO; si.commandBufferCount=1; si.pCommandBuffers=&command;
        // A failed submission may still have reached the driver. Retain everything
        // until process termination unless the fence proves completion.
        submitted = true;
        if(submit(queue,1,&si,fence)!=VK_SUCCESS) return stage(false,"submit","vkQueueSubmit failed");
        const VkResult result=wait(device,1,&fence,VK_TRUE,static_cast<uint64_t>(timeout_ms)*1000000ull);
        if(result!=VK_SUCCESS) return stage(false,"wait",result==VK_TIMEOUT?"fence timeout":"vkWaitForFences failed");
        submitted = false;
        return stage(true,"wait","fence signaled within bound");
    }
    bool verify_all_bytes_and_guards() {
        auto map=dev<PFN_vkMapMemory>("vkMapMemory"); if(!map) return stage(false,"verify","vkMapMemory missing");
        void *ptr=nullptr; if(map(device,destination_memory,0,sizeof(expected),0,&ptr)!=VK_SUCCESS) return stage(false,"verify","destination map failed");
        destination_mapping = ptr;
        uint8_t actual[sizeof(expected)]; std::memcpy(actual,ptr,sizeof(actual));
        auto unmap=dev<PFN_vkUnmapMemory>("vkUnmapMemory");
        if(unmap) unmap(device,destination_memory);
        destination_mapping = nullptr;
        std::memset(expected,0x5c,32); std::memset(expected+224,0x5c,32);
        const bool ok=verify_guarded_copy(actual,expected,sizeof(actual),32,192);
        return stage(ok,"verify",ok?"all bytes and both guards match":"byte mismatch");
    }
    void cleanup() {
        if(!device) {
            if(instance&&destroy_instance) destroy_instance(instance,nullptr);
            instance=VK_NULL_HANDLE;
            return;
        }
        if(submitted) {
            stage(false, "cleanup", "submission may be live; terminating without Vulkan destruction or DLL unload");
            std::fflush(nullptr);
            TerminateProcess(GetCurrentProcess(), 1);
            return;
        }
        auto unmap = dev<PFN_vkUnmapMemory>("vkUnmapMemory");
        if(unmap && source_mapping && source_memory) { unmap(device,source_memory); source_mapping=nullptr; }
        if(unmap && destination_mapping && destination_memory) { unmap(device,destination_memory); destination_mapping=nullptr; }
        if(pool) { destroy_pool=dev<PFN_vkDestroyCommandPool>("vkDestroyCommandPool"); if(destroy_pool) destroy_pool(device,pool,nullptr); pool=VK_NULL_HANDLE; }
        if(fence) { destroy_fence=dev<PFN_vkDestroyFence>("vkDestroyFence"); if(destroy_fence) destroy_fence(device,fence,nullptr); fence=VK_NULL_HANDLE; }
        if(source) { destroy_buffer=dev<PFN_vkDestroyBuffer>("vkDestroyBuffer"); if(destroy_buffer) destroy_buffer(device,source,nullptr); source=VK_NULL_HANDLE; }
        if(destination) { if(destroy_buffer) destroy_buffer(device,destination,nullptr); destination=VK_NULL_HANDLE; }
        if(source_memory) { free_memory=dev<PFN_vkFreeMemory>("vkFreeMemory"); if(free_memory) free_memory(device,source_memory,nullptr); source_memory=VK_NULL_HANDLE; }
        if(destination_memory) { if(free_memory) free_memory(device,destination_memory,nullptr); destination_memory=VK_NULL_HANDLE; }
        if(destroy_device) destroy_device(device,nullptr);
        device=VK_NULL_HANDLE;
        if(instance&&destroy_instance) destroy_instance(instance,nullptr);
        instance=VK_NULL_HANDLE;
    }
};

struct NegativeOps {
    bool select_exact_nonsoftware_osvgpu() { Identity none{}; const bool ok=exact_candidate(none,7,9); std::puts(ok?"negative identity unexpectedly matched":"stage=identity result=expected-failure detail=zero-device control"); return ok; }
    bool query_coherent_transfer_profile(){return false;} bool create_write_bind_buffers(){return false;}
    bool record_copy_submit_and_wait(){return false;} bool verify_all_bytes_and_guards(){return false;} void cleanup(){}
};
static bool parse_u32(const char *text, int base, uint32_t &value) {
    if (!text || !*text) return false;
    for (const char *p = text; *p; ++p) {
        const char c = *p;
        if (!((c >= '0' && c <= '9') || (base == 16 &&
              ((c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))))) return false;
    }
    errno = 0;
    char *end = nullptr;
    const unsigned long long parsed = std::strtoull(text, &end, base);
    if (errno == ERANGE || !end || *end || parsed > UINT32_MAX) return false;
    value = static_cast<uint32_t>(parsed);
    return true;
}

static DWORD WINAPI deadline_thread(void *parameter) {
    const auto deadline = static_cast<DWORD>(reinterpret_cast<uintptr_t>(parameter));
    Sleep(deadline);
    // Use a distinct status and avoid the CRT entirely: the stalled thread
    // may own a stream lock or be blocked in a write.
    constexpr DWORD deadline_exit = 3;
    TerminateProcess(GetCurrentProcess(), deadline_exit);
    return deadline_exit;
}

int main(int argc,char **argv) {
    if(argc==2 && !std::strcmp(argv[1],"offline-negative")){NegativeOps ops; const bool result=run_copy(ops); if(!result){std::puts("offline-negative result=pass zero-device was rejected");return 0;} std::puts("offline-negative result=fail false success");return 1;}
    const bool native_mode = argc == 7 && !std::strcmp(argv[1], "native");
    if (native_mode) { --argc; ++argv; }
    if(argc!=6){std::fprintf(stderr,"usage: %s <vulkan-1.dll> <osvgpu-vulkan-icd.dll> <luid-low-hex> <luid-high-hex> <timeout-ms>\n",argv[0]);return 2;}
    Runner r{}; r.native_mode = native_mode;
    if (!parse_u32(argv[3], 16, r.luid_low) || !parse_u32(argv[4], 16, r.luid_high) ||
        !parse_u32(argv[5], 10, r.timeout_ms) || !r.timeout_ms || r.timeout_ms >= INFINITE - 30000u) {
        std::puts("stage=args result=fail"); return 2;
    }
    const DWORD deadline = r.timeout_ms + 30000u;
    HANDLE watchdog = CreateThread(nullptr, 0, deadline_thread,
        reinterpret_cast<void *>(static_cast<uintptr_t>(deadline)), 0, nullptr);
    if (!watchdog) { std::puts("stage=deadline result=fail watchdog creation failed"); return 2; }
    CloseHandle(watchdog);
    r.loader_module=LoadLibraryA(argv[1]); r.icd_module=LoadLibraryA(argv[2]);
    if(!r.loader_module||!r.icd_module){std::fprintf(stderr,"stage=load result=fail loader=%lu icd=%lu\n",GetLastError(),GetLastError());return 2;}
    FARPROC raw_gipa=GetProcAddress(r.loader_module,"vkGetInstanceProcAddr");
    static_assert(sizeof(raw_gipa)==sizeof(r.gipa), "function pointer size mismatch");
    std::memcpy(&r.gipa,&raw_gipa,sizeof(r.gipa));
    if(!r.gipa||!r.timeout_ms){std::puts("stage=args result=fail");return 2;}
    const bool ok=run_copy(r); FreeLibrary(r.icd_module); FreeLibrary(r.loader_module);
    return ok&&!r.failed?0:1;
}
#endif
