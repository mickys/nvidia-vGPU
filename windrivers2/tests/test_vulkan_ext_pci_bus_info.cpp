// SPDX-License-Identifier: MIT
#define WIN32_NO_STATUS
#include <windows.h>
#undef WIN32_NO_STATUS
#include <d3dkmthk.h>
#include <dxgi1_2.h>
#include <cstdio>
#include <cstring>
#include <vector>
#include <vulkan/vulkan.h>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (0)

int main()
{
    const char *properties2 = VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME;
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo create{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    create.pApplicationInfo = &app;
    create.enabledExtensionCount = 1;
    create.ppEnabledExtensionNames = &properties2;
    VkInstance instance{};
    CHECK(vkCreateInstance(&create, nullptr, &instance) == VK_SUCCESS);
    uint32_t count = 1;
    VkPhysicalDevice physical{};
    CHECK(vkEnumeratePhysicalDevices(instance, &count, &physical) == VK_SUCCESS && count == 1);
    CHECK(vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, nullptr) == VK_SUCCESS);
    std::vector<VkExtensionProperties> offered(count);
    CHECK(vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, offered.data()) == VK_SUCCESS);
    bool advertised = false;
    for (const auto &e : offered)
        advertised |= std::strcmp(e.extensionName, VK_EXT_PCI_BUS_INFO_EXTENSION_NAME) == 0;
    CHECK(advertised);

    auto props = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2KHR>(
        vkGetInstanceProcAddr(instance, "vkGetPhysicalDeviceProperties2KHR"));
    CHECK(props);
    VkPhysicalDevicePCIBusInfoPropertiesEXT pci{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PCI_BUS_INFO_PROPERTIES_EXT};
    pci.pciDomain = pci.pciBus = pci.pciDevice = pci.pciFunction = UINT32_MAX;
    VkPhysicalDeviceProperties2KHR out{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2_KHR};
    out.pNext = &pci;
    props(physical, &out);
    CHECK(VK_API_VERSION_MAJOR(out.properties.apiVersion) == 1 && VK_API_VERSION_MINOR(out.properties.apiVersion) == 0);
    IDXGIFactory1 *factory = nullptr;
    CHECK(SUCCEEDED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void **>(&factory))));
    LUID luid{};
    unsigned matching_adapters = 0;
    for (UINT i = 0; ; ++i) {
        IDXGIAdapter1 *entry = nullptr;
        const HRESULT result = factory->EnumAdapters1(i, &entry);
        if (result == DXGI_ERROR_NOT_FOUND) break;
        CHECK(SUCCEEDED(result));
        DXGI_ADAPTER_DESC1 description{};
        CHECK(SUCCEEDED(entry->GetDesc1(&description)));
        if (!(description.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) &&
            description.VendorId == out.properties.vendorID && description.DeviceId == out.properties.deviceID) {
            luid = description.AdapterLuid;
            ++matching_adapters;
        }
        entry->Release();
    }
    factory->Release();
    CHECK(matching_adapters == 1);
    HMODULE gdi = LoadLibraryW(L"gdi32.dll");
    CHECK(gdi);
    auto open = reinterpret_cast<decltype(&D3DKMTOpenAdapterFromLuid)>(
        reinterpret_cast<void *>(GetProcAddress(gdi, "D3DKMTOpenAdapterFromLuid")));
    auto query = reinterpret_cast<decltype(&D3DKMTQueryAdapterInfo)>(
        reinterpret_cast<void *>(GetProcAddress(gdi, "D3DKMTQueryAdapterInfo")));
    auto close = reinterpret_cast<decltype(&D3DKMTCloseAdapter)>(
        reinterpret_cast<void *>(GetProcAddress(gdi, "D3DKMTCloseAdapter")));
    CHECK(open && query && close);
    D3DKMT_OPENADAPTERFROMLUID adapter{};
    adapter.AdapterLuid = luid;
    CHECK(open(&adapter) == 0 && adapter.hAdapter);
    D3DKMT_ADAPTERADDRESS address{UINT32_MAX, UINT32_MAX, UINT32_MAX};
    D3DKMT_QUERYADAPTERINFO info{adapter.hAdapter, KMTQAITYPE_ADAPTERADDRESS, &address, sizeof(address)};
    CHECK(query(&info) == 0);
    D3DKMT_CLOSEADAPTER release{adapter.hAdapter};
    CHECK(close(&release) == 0);
    CHECK(pci.pciDomain == 0 && pci.pciBus == address.BusNumber && pci.pciDevice == address.DeviceNumber &&
        pci.pciFunction == address.FunctionNumber);
    std::printf("Vulkan and D3DKMT agree on c04 PCI address %04x:%02x:%02x.%u\n",
        pci.pciDomain, pci.pciBus, pci.pciDevice, pci.pciFunction);

    const float priority = 1.0f;
    const char *name = VK_EXT_PCI_BUS_INFO_EXTENSION_NAME;
    VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    VkDeviceCreateInfo device_info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    device_info.queueCreateInfoCount = 1;
    device_info.pQueueCreateInfos = &queue;
    device_info.enabledExtensionCount = 1;
    device_info.ppEnabledExtensionNames = &name;
    VkDevice device{};
    CHECK(vkCreateDevice(physical, &device_info, nullptr, &device) == VK_SUCCESS);
    vkDestroyDevice(device, nullptr);
    FreeLibrary(gdi);
    vkDestroyInstance(instance, nullptr);
    std::puts("PASS Vulkan 1.0 VK_EXT_pci_bus_info");
}
