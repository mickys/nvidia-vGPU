// SPDX-License-Identifier: MIT
#define VK_USE_PLATFORM_WIN32_KHR
#include <windows.h>
#include <vulkan/vulkan.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "../src/um/vulkan/present_pixels.hpp"
#include "vulkan_present_window.hpp"

static void check(const char *call, VkResult r) {
    std::printf("%s VkResult=%d\n", call, int(r));
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) std::exit(1);
}
#define VK(x) check(#x,(x))
static void need(bool ok,const char *reason) {
    if (!ok) { std::fprintf(stderr,"FAIL %s\n",reason); std::exit(1); }
}
static const unsigned w=32,h=24,bytes=w*h*4;
static uint32_t type(VkPhysicalDevice gpu,uint32_t mask,VkMemoryPropertyFlags flags) {
    VkPhysicalDeviceMemoryProperties m{};
    vkGetPhysicalDeviceMemoryProperties(gpu,&m);
    for (uint32_t i=0;i<m.memoryTypeCount;++i)
        if ((mask&(1u<<i)) && (m.memoryTypes[i].propertyFlags&flags)==flags) return i;
    need(false,"no compatible memory type"); return 0;
}
static VkDeviceMemory memory(VkPhysicalDevice gpu,VkDevice dev,VkMemoryRequirements req,VkMemoryPropertyFlags flags) {
    VkMemoryAllocateInfo a{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    a.allocationSize=req.size; a.memoryTypeIndex=type(gpu,req.memoryTypeBits,flags);
    VkDeviceMemory m{}; VK(vkAllocateMemory(dev,&a,nullptr,&m)); return m;
}
struct Buffer {VkBuffer b{}; VkDeviceMemory m{};};
static Buffer buffer(VkPhysicalDevice gpu,VkDevice dev,VkBufferUsageFlags usage) {
    VkBufferCreateInfo ci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO}; ci.size=bytes;ci.usage=usage;
    Buffer b; VK(vkCreateBuffer(dev,&ci,nullptr,&b.b));VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(dev,b.b,&req);
    b.m=memory(gpu,dev,req,VK_MEMORY_PROPERTY_HOST_COHERENT_BIT|VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
    VK(vkBindBufferMemory(dev,b.b,b.m,0));return b;
}
static void barrier(VkCommandBuffer cb,VkImage image,VkImageLayout before,VkImageLayout after,
                    VkPipelineStageFlags src,VkPipelineStageFlags dst,VkAccessFlags previous,VkAccessFlags next) {
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcQueueFamilyIndex=b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
    b.srcAccessMask=previous;b.dstAccessMask=next;b.oldLayout=before;b.newLayout=after;b.image=image;
    b.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
    vkCmdPipelineBarrier(cb,src,dst,0,0,nullptr,0,nullptr,1,&b);
}
int main(int argc,char **argv) {
    setvbuf(stdout,nullptr,_IONBF,0);
    const char *mode=argc==1?"--auto":argv[1];
    const bool direct=!std::strcmp(mode,"--swapchain-clear");
    const bool inventory=!std::strcmp(mode,"--inventory");
    need(argc<=2 && (direct || inventory || !std::strcmp(mode,"--auto") || !std::strcmp(mode,"--clear-image") || !std::strcmp(mode,"--transfer-copy")),"expected --auto, --clear-image, --transfer-copy, --swapchain-clear or --inventory");
    const char *exts[]={VK_KHR_SURFACE_EXTENSION_NAME,VK_KHR_WIN32_SURFACE_EXTENSION_NAME,VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME,VK_KHR_DEVICE_GROUP_CREATION_EXTENSION_NAME};
    VkInstanceCreateInfo ii{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};ii.enabledExtensionCount=inventory?4:2;ii.ppEnabledExtensionNames=exts;
    VkInstance ins{};VK(vkCreateInstance(&ii,nullptr,&ins));
    uint32_t n=0;VK(vkEnumeratePhysicalDevices(ins,&n,nullptr));need(n,"no physical device");
    std::vector<VkPhysicalDevice> devices(n);VK(vkEnumeratePhysicalDevices(ins,&n,devices.data()));
    VkPhysicalDevice gpu{};
    for(auto g:devices){VkPhysicalDeviceProperties p{};vkGetPhysicalDeviceProperties(g,&p);
        std::printf("adapter=%s vendor=%04x device=%04x API=%u.%u\n",p.deviceName,p.vendorID,p.deviceID,VK_VERSION_MAJOR(p.apiVersion),VK_VERSION_MINOR(p.apiVersion));
        if(std::strstr(p.deviceName,"Open Source vGPU")) gpu=g;}
    need(gpu,"project ICD not selected");
    VK(vkEnumerateDeviceExtensionProperties(gpu,nullptr,&n,nullptr));std::vector<VkExtensionProperties> ex(n);
    VK(vkEnumerateDeviceExtensionProperties(gpu,nullptr,&n,ex.data()));bool swap=false;
    for(const auto &e:ex){std::printf("device-extension %s revision=%u\n",e.extensionName,e.specVersion);if(!std::strcmp(e.extensionName,VK_KHR_SWAPCHAIN_EXTENSION_NAME))swap=true;}
    vkGetPhysicalDeviceQueueFamilyProperties(gpu,&n,nullptr);std::vector<VkQueueFamilyProperties> families(n);
    vkGetPhysicalDeviceQueueFamilyProperties(gpu,&n,families.data());need(n,"no queues");
    for(unsigned i=0;i<n;++i)std::printf("family=%u flags=0x%x count=%u\n",i,families[i].queueFlags,families[i].queueCount);
    need(families[0].queueCount,"empty family zero");
    const bool clear=std::strcmp(mode,"--transfer-copy") && (families[0].queueFlags&(VK_QUEUE_GRAPHICS_BIT|VK_QUEUE_COMPUTE_BIT));
    if(!clear && (!std::strcmp(mode,"--clear-image")||direct))need(false,"vkCmdClearColorImage requires GRAPHICS or COMPUTE");
    const char *devExts[2]{}; uint32_t enabled=0; float priority=1;
    VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};qi.queueCount=1;qi.pQueuePriorities=&priority;
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};di.queueCreateInfoCount=1;di.pQueueCreateInfos=&qi;
    if(direct){need(swap,"VK_KHR_swapchain unavailable"); devExts[enabled++]=VK_KHR_SWAPCHAIN_EXTENSION_NAME;}
    if(clear && !direct && !inventory) {
        bool supported=false;
        for(const auto& e:ex) if(!std::strcmp(e.extensionName,VK_KHR_MAINTENANCE1_EXTENSION_NAME)) supported=true;
        need(supported,"linear transfer-image creation requires VK_KHR_maintenance1 on this ICD");
        devExts[enabled++]=VK_KHR_MAINTENANCE1_EXTENSION_NAME;
    }
    di.enabledExtensionCount=enabled; di.ppEnabledExtensionNames=devExts;
    VkDevice dev{};VK(vkCreateDevice(gpu,&di,nullptr,&dev));VkQueue queue{};vkGetDeviceQueue(dev,0,0,&queue);
    if(inventory){
        uint32_t count=0;VK(vkEnumerateInstanceExtensionProperties(nullptr,&count,nullptr));std::vector<VkExtensionProperties> all(count);
        VK(vkEnumerateInstanceExtensionProperties(nullptr,&count,all.data()));for(auto &e:all)std::printf("instance-extension %s revision=%u\n",e.extensionName,e.specVersion);
#include "vk_present_632_inventory.inc"
        vkDestroyDevice(dev,nullptr);vkDestroyInstance(ins,nullptr);return 0;
    }
    HWND hwnd=CreateWindowExW(WS_EX_TOPMOST|WS_EX_TOOLWINDOW,L"STATIC",L"vk_present_632",WS_POPUP|WS_VISIBLE,32,32,w,h,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
    if(!hwnd) {std::fprintf(stderr,"CreateWindowExW Win32=%lu\n",GetLastError());return 1;} UpdateWindow(hwnd);
    VkWin32SurfaceCreateInfoKHR si{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};si.hwnd=hwnd;si.hinstance=GetModuleHandleW(nullptr);
    VkSurfaceKHR surface{};VK(vkCreateWin32SurfaceKHR(ins,&si,nullptr,&surface));
    VkBool32 presents=0;VK(vkGetPhysicalDeviceSurfaceSupportKHR(gpu,0,surface,&presents));std::printf("family0 present=%u\n",presents);
    VkSwapchainKHR chain{};VkImage img{};VkDeviceMemory im{};uint32_t index=0;VkFence acquired{};
    if(direct){
        need(presents,"family has no Win32 present support");
        VkSurfaceCapabilitiesKHR caps{};VK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu,surface,&caps));
        std::printf("swapchain usage=0x%x\n",caps.supportedUsageFlags);need(caps.supportedUsageFlags&VK_IMAGE_USAGE_TRANSFER_DST_BIT,"swapchain TRANSFER_DST absent");
        VK(vkGetPhysicalDeviceSurfaceFormatsKHR(gpu,surface,&n,nullptr));need(n,"no surface formats");std::vector<VkSurfaceFormatKHR> fmt(n);VK(vkGetPhysicalDeviceSurfaceFormatsKHR(gpu,surface,&n,fmt.data()));
        VkSwapchainCreateInfoKHR sc{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};sc.surface=surface;sc.minImageCount=caps.minImageCount;sc.imageFormat=fmt[0].format;sc.imageColorSpace=fmt[0].colorSpace;
        need(sc.imageFormat==VK_FORMAT_B8G8R8A8_UNORM||sc.imageFormat==VK_FORMAT_R8G8B8A8_UNORM,"expected UNORM surface");
        sc.imageExtent={w,h};sc.imageArrayLayers=1;sc.imageUsage=VK_IMAGE_USAGE_TRANSFER_DST_BIT;sc.preTransform=caps.currentTransform;sc.compositeAlpha=VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;sc.presentMode=VK_PRESENT_MODE_FIFO_KHR;sc.clipped=VK_TRUE;
        VK(vkCreateSwapchainKHR(dev,&sc,nullptr,&chain));VK(vkGetSwapchainImagesKHR(dev,chain,&n,nullptr));std::vector<VkImage> images(n);VK(vkGetSwapchainImagesKHR(dev,chain,&n,images.data()));
        VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};VK(vkCreateFence(dev,&fi,nullptr,&acquired));VK(vkAcquireNextImageKHR(dev,chain,3000000000ULL,VK_NULL_HANDLE,acquired,&index));
        VK(vkWaitForFences(dev,1,&acquired,VK_TRUE,3000000000ULL));img=images.at(index);
    }else if(clear){
        VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};ci.imageType=VK_IMAGE_TYPE_2D;ci.format=VK_FORMAT_R8G8B8A8_UNORM;ci.extent={w,h,1};ci.mipLevels=ci.arrayLayers=1;ci.samples=VK_SAMPLE_COUNT_1_BIT;ci.tiling=VK_IMAGE_TILING_LINEAR;ci.usage=VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        VK(vkCreateImage(dev,&ci,nullptr,&img));VkMemoryRequirements req{};vkGetImageMemoryRequirements(dev,img,&req);im=memory(gpu,dev,req,0);VK(vkBindImageMemory(dev,img,im,0));
    }
    Buffer src{},dst{}; if(!direct) dst=buffer(gpu,dev,VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    VkCommandPoolCreateInfo pc{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};VkCommandPool pool{};VK(vkCreateCommandPool(dev,&pc,nullptr,&pool));
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};ai.commandPool=pool;ai.commandBufferCount=1;VkCommandBuffer cb{};VK(vkAllocateCommandBuffers(dev,&ai,&cb));
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};VK(vkBeginCommandBuffer(cb,&bi));
    if(clear){
        barrier(cb,img,VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,VK_ACCESS_TRANSFER_WRITE_BIT);
        VkClearColorValue c{};c.float32[0]=1.f;c.float32[3]=1.f;VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
        puts("record vkCmdClearColorImage red");vkCmdClearColorImage(cb,img,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,&c,1,&range);
        if(direct)barrier(cb,img,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,VK_ACCESS_TRANSFER_WRITE_BIT,0);
        else{barrier(cb,img,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_TRANSFER_READ_BIT);
            VkBufferImageCopy copy{};copy.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};copy.imageExtent={w,h,1};puts("record vkCmdCopyImageToBuffer");vkCmdCopyImageToBuffer(cb,img,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,dst.b,1,&copy);}
    }else{
        src=buffer(gpu,dev,VK_BUFFER_USAGE_TRANSFER_SRC_BIT);void *p=nullptr;VK(vkMapMemory(dev,src.m,0,bytes,0,&p));
        for(unsigned i=0;i<w*h;++i) static_cast<uint32_t*>(p)[i]=0xff0000ff;
        vkUnmapMemory(dev,src.m);
        VkBufferCopy region{0,0,bytes};puts("record vkCmdCopyBuffer CPU-authored RGBA red");vkCmdCopyBuffer(cb,src.b,dst.b,1,&region);
    }
    if(!direct){VkMemoryBarrier b{VK_STRUCTURE_TYPE_MEMORY_BARRIER};b.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;b.dstAccessMask=VK_ACCESS_HOST_READ_BIT;vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&b,0,nullptr,0,nullptr);}
    VK(vkEndCommandBuffer(cb));VkSubmitInfo sub{VK_STRUCTURE_TYPE_SUBMIT_INFO};sub.commandBufferCount=1;sub.pCommandBuffers=&cb;VK(vkQueueSubmit(queue,1,&sub,VK_NULL_HANDLE));VK(vkQueueWaitIdle(queue));
    if(direct){VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};pi.swapchainCount=1;pi.pSwapchains=&chain;pi.pImageIndices=&index;VK(vkQueuePresentKHR(queue,&pi));VK(vkQueueWaitIdle(queue));}
    else{void *p=nullptr;VK(vkMapMemory(dev,dst.m,0,bytes,0,&p));std::vector<uint8_t> dib(bytes);
        need(osvgpu_pack_present_pixels(static_cast<uint8_t*>(p),bytes,w*4,dib.data(),bytes,w,h,false),"BGRA pack failed");vkUnmapMemory(dev,dst.m);
        for(unsigned i=0;i<bytes;i+=4)need(dib[i]==0&&dib[i+1]==0&&dib[i+2]==255,"unexpected GPU readback RGB");
        BITMAPINFO b{};b.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);b.bmiHeader.biWidth=w;b.bmiHeader.biHeight=-int(h);b.bmiHeader.biPlanes=1;b.bmiHeader.biBitCount=32;
        HDC dc=GetDC(hwnd);need(dc,"GetDC");int rows=SetDIBitsToDevice(dc,0,0,w,h,0,0,0,h,dib.data(),&b,DIB_RGB_COLORS);ReleaseDC(hwnd,dc);std::printf("SetDIBitsToDevice rows=%d\n",rows);need(rows==int(h)&&GdiFlush(),"GDI presentation failed");}
    need(check_present_client_pixels(hwnd,w,h,[](int,int){return RGB(255,0,0);}),"client RGB mismatch");
    std::printf("RESULT PASS path=%s red_pixels=%u\n",direct?"swapchain-transfer":clear?"clear-image-readback-GDI":"copy-buffer-readback-GDI",w*h);
    vkDestroyCommandPool(dev,pool,nullptr);
    if(chain){vkDestroyFence(dev,acquired,nullptr);vkDestroySwapchainKHR(dev,chain,nullptr);}
    if(im){vkDestroyImage(dev,img,nullptr);vkFreeMemory(dev,im,nullptr);}
    for(auto b:{src,dst})if(b.b){vkDestroyBuffer(dev,b.b,nullptr);vkFreeMemory(dev,b.m,nullptr);}
    vkDestroyDevice(dev,nullptr);vkDestroySurfaceKHR(ins,surface,nullptr);vkDestroyInstance(ins,nullptr);DestroyWindow(hwnd);return 0;
}
