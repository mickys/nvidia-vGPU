// SPDX-License-Identifier: MIT
// Lists DXGI adapters and the physical devices a Vulkan loader reports.
// usage: osvgpu-vulkan-enum [vulkan-1.dll]
#include <vulkan/vulkan.h>
#include <windows.h>
#include <dxgi.h>
#include <cstdio>

int main(int argc, char **argv)
{
    IDXGIFactory1 *factory = nullptr;
    if (SUCCEEDED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void **>(&factory)))) {
        IDXGIAdapter1 *adapter = nullptr;
        for (UINT i = 0; factory->EnumAdapters1(i, &adapter) == S_OK; ++i) {
            DXGI_ADAPTER_DESC1 desc{};
            if (SUCCEEDED(adapter->GetDesc1(&desc)))
                std::printf("dxgi index=%u vendor=%04x device=%04x flags=%u luid_low=%08lx luid_high=%08lx name=%ls\n",
                    i, desc.VendorId, desc.DeviceId, desc.Flags,
                    static_cast<unsigned long>(desc.AdapterLuid.LowPart),
                    static_cast<unsigned long>(desc.AdapterLuid.HighPart), desc.Description);
            adapter->Release();
        }
        factory->Release();
    }
    const char *path = argc > 1 ? argv[1] : "vulkan-1.dll";
    HMODULE loader = LoadLibraryA(path);
    if (!loader) { std::printf("loader=%s load_error=%lu\nVULKAN_ENUM=FAIL\n", path, GetLastError()); return 1; }
    char resolved[MAX_PATH]{};
    GetModuleFileNameA(loader, resolved, sizeof(resolved));
    std::printf("loader=%s\n", resolved);
    const auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
        reinterpret_cast<void *>(GetProcAddress(loader, "vkGetInstanceProcAddr")));
    if (!gipa) { std::puts("VULKAN_ENUM=FAIL"); return 1; }
    const auto create = reinterpret_cast<PFN_vkCreateInstance>(gipa(nullptr, "vkCreateInstance"));
    VkApplicationInfo app{}; app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO; app.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo info{}; info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO; info.pApplicationInfo = &app;
    VkInstance instance = VK_NULL_HANDLE;
    const VkResult created = create ? create(&info, nullptr, &instance) : VK_ERROR_INITIALIZATION_FAILED;
    std::printf("create_instance=%d\n", static_cast<int>(created));
    if (created != VK_SUCCESS) { std::puts("VULKAN_ENUM=FAIL"); return 1; }
    const auto enumerate = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(gipa(instance, "vkEnumeratePhysicalDevices"));
    const auto properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(gipa(instance, "vkGetPhysicalDeviceProperties"));
    const auto destroy = reinterpret_cast<PFN_vkDestroyInstance>(gipa(instance, "vkDestroyInstance"));
    VkPhysicalDevice devices[8]{};
    uint32_t count = 8;
    const VkResult result = enumerate(instance, &count, devices);
    std::printf("enumerate=%d count=%u\n", static_cast<int>(result), count);
    bool found = false;
    if (result == VK_SUCCESS || result == VK_INCOMPLETE) {
        for (uint32_t i = 0; i < count; ++i) {
            VkPhysicalDeviceProperties p{};
            properties(devices[i], &p);
            std::printf("device index=%u vendor=%04x device=%04x type=%d api=%u.%u.%u driver=%08x name=%s\n",
                i, p.vendorID, p.deviceID, static_cast<int>(p.deviceType), VK_VERSION_MAJOR(p.apiVersion),
                VK_VERSION_MINOR(p.apiVersion), VK_VERSION_PATCH(p.apiVersion), p.driverVersion, p.deviceName);
            if (p.vendorID == 0x10de && p.deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU) found = true;
        }
    }
    destroy(instance, nullptr);
    std::puts(found ? "VULKAN_ENUM=PASS" : "VULKAN_ENUM=FAIL");
    return found ? 0 : 1;
}
