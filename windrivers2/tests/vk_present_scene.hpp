// SPDX-License-Identifier: MIT
#pragma once
#define VK_USE_PLATFORM_WIN32_KHR
#include <windows.h>
#include <vulkan/vulkan.h>
#include <cstdio>
#include <cstring>
#include <functional>
#include <stdexcept>
#include <vector>
#include "vulkan_present_window.hpp"
#include "vk653/shaders.inc"
#include "vk653/cube.inc"

namespace {
constexpr unsigned width=32, height=24;
constexpr VkExtent2D extent{width,height};
constexpr VkFormat bgra=VK_FORMAT_B8G8R8A8_UNORM;
constexpr VkImageSubresourceRange color{VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
void require(bool condition,const char *message) { if (!condition) throw std::runtime_error(message); }
void check(const char *name,VkResult r) {
    std::printf("%s VkResult=%d\n",name,int(r));
    require(r==VK_SUCCESS || r==VK_SUBOPTIMAL_KHR,name);
}
#define VK(call) check(#call,(call))
struct Context {
    VkInstance instance{}; VkPhysicalDevice gpu{}; VkDevice dev{}; VkQueue queue{};
    HWND hwnd{}; VkSurfaceKHR surface{}; VkSwapchainKHR chain{};
    VkCommandPool pool{}; std::vector<VkImage> images;
    std::vector<std::function<void()>> cleanup;
    bool submission_pending{};
    ~Context() {
        if (!submission_pending) {
            if(dev) vkDeviceWaitIdle(dev);
            for(auto it=cleanup.rbegin();it!=cleanup.rend();++it) (*it)();
            if(pool) vkDestroyCommandPool(dev,pool,nullptr);
            if(chain) vkDestroySwapchainKHR(dev,chain,nullptr);
        }
        if(dev) vkDestroyDevice(dev,nullptr);
        if(surface) vkDestroySurfaceKHR(instance,surface,nullptr);
        if(hwnd) DestroyWindow(hwnd);
        if(instance) vkDestroyInstance(instance,nullptr);
    }
    void open() {
        const char *ie[]={VK_KHR_SURFACE_EXTENSION_NAME,VK_KHR_WIN32_SURFACE_EXTENSION_NAME};
        VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        ci.enabledExtensionCount=2;ci.ppEnabledExtensionNames=ie;VK(vkCreateInstance(&ci,nullptr,&instance));
        uint32_t n=0;VK(vkEnumeratePhysicalDevices(instance,&n,nullptr));
        std::vector<VkPhysicalDevice> adapters(n);VK(vkEnumeratePhysicalDevices(instance,&n,adapters.data()));
        for(auto a:adapters) {VkPhysicalDeviceProperties props{};vkGetPhysicalDeviceProperties(a,&props);
            std::printf("adapter=%s\n",props.deviceName);if(std::strstr(props.deviceName,"Open Source vGPU")) gpu=a;}
        require(gpu,"project ICD absent");
        hwnd=CreateWindowExW(WS_EX_TOPMOST|WS_EX_TOOLWINDOW,L"STATIC",L"vk653",WS_VISIBLE|WS_POPUP,32,32,width,height,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
        require(hwnd,"CreateWindowExW");UpdateWindow(hwnd);
        VkWin32SurfaceCreateInfoKHR si{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};si.hwnd=hwnd;si.hinstance=GetModuleHandleW(nullptr);
        VK(vkCreateWin32SurfaceKHR(instance,&si,nullptr,&surface));
        VkBool32 present{};VK(vkGetPhysicalDeviceSurfaceSupportKHR(gpu,0,surface,&present));require(present,"family 0 cannot present");
        vkGetPhysicalDeviceQueueFamilyProperties(gpu,&n,nullptr);
        std::vector<VkQueueFamilyProperties> families(n);vkGetPhysicalDeviceQueueFamilyProperties(gpu,&n,families.data());
        require(n && (families[0].queueFlags&VK_QUEUE_GRAPHICS_BIT),"family 0 lacks GRAPHICS");
        const float priority=1;VkDeviceQueueCreateInfo q{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        q.queueCount=1;q.pQueuePriorities=&priority;
        const char *de=VK_KHR_SWAPCHAIN_EXTENSION_NAME;
        VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};di.queueCreateInfoCount=1;di.pQueueCreateInfos=&q;
        di.enabledExtensionCount=1;di.ppEnabledExtensionNames=&de;VK(vkCreateDevice(gpu,&di,nullptr,&dev));vkGetDeviceQueue(dev,0,0,&queue);
        VkSurfaceCapabilitiesKHR caps{};VK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu,surface,&caps));
        const VkImageUsageFlags use=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        std::printf("surface usage=0x%x\n",caps.supportedUsageFlags);require((caps.supportedUsageFlags&use)==use,"surface lacks COLOR_ATTACHMENT or TRANSFER_DST");
        VK(vkGetPhysicalDeviceSurfaceFormatsKHR(gpu,surface,&n,nullptr));std::vector<VkSurfaceFormatKHR> formats(n);
        VK(vkGetPhysicalDeviceSurfaceFormatsKHR(gpu,surface,&n,formats.data()));bool found=false;
        for(auto f:formats)found|=f.format==bgra && f.colorSpace==VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
        require(found,"BGRA8/standard color space absent");
        VkSwapchainCreateInfoKHR sc{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};sc.surface=surface;
        sc.minImageCount=caps.minImageCount;sc.imageFormat=bgra;sc.imageColorSpace=VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
        sc.imageExtent=extent;sc.imageArrayLayers=1;sc.imageUsage=use;sc.preTransform=caps.currentTransform;
        sc.compositeAlpha=VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;sc.presentMode=VK_PRESENT_MODE_FIFO_KHR;sc.clipped=VK_TRUE;
        VK(vkCreateSwapchainKHR(dev,&sc,nullptr,&chain));VK(vkGetSwapchainImagesKHR(dev,chain,&n,nullptr));
        images.resize(n);VK(vkGetSwapchainImagesKHR(dev,chain,&n,images.data()));
        VkCommandPoolCreateInfo pc{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};VK(vkCreateCommandPool(dev,&pc,nullptr,&pool));
    }
    VkCommandBuffer begin() {
        VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ai.commandPool=pool;ai.commandBufferCount=1;VkCommandBuffer cb{};VK(vkAllocateCommandBuffers(dev,&ai,&cb));
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};VK(vkBeginCommandBuffer(cb,&bi));return cb;
    }
    void submit(VkCommandBuffer cb) {
        VK(vkEndCommandBuffer(cb));VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};si.commandBufferCount=1;si.pCommandBuffers=&cb;
        VK(vkQueueSubmit(queue,1,&si,VK_NULL_HANDLE));VK(vkQueueWaitIdle(queue));vkFreeCommandBuffers(dev,pool,1,&cb);
    }
    uint32_t acquire() {
        VkFence f{};VkFenceCreateInfo ci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};VK(vkCreateFence(dev,&ci,nullptr,&f));
        cleanup.emplace_back([=]{vkDestroyFence(dev,f,nullptr);});uint32_t i{};
        VK(vkAcquireNextImageKHR(dev,chain,3000000000ull,VK_NULL_HANDLE,f,&i));VK(vkWaitForFences(dev,1,&f,VK_TRUE,3000000000ull));return i;
    }
    void present(uint32_t index) {
        VkPresentInfoKHR p{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};p.swapchainCount=1;p.pSwapchains=&chain;p.pImageIndices=&index;
        VK(vkQueuePresentKHR(queue,&p));VK(vkQueueWaitIdle(queue));
    }
    VkDeviceMemory memory(VkMemoryRequirements req,VkMemoryPropertyFlags flags) {
        VkPhysicalDeviceMemoryProperties props{};vkGetPhysicalDeviceMemoryProperties(gpu,&props);
        uint32_t i=0;while(i<props.memoryTypeCount && (!(req.memoryTypeBits&(1u<<i)) || (props.memoryTypes[i].propertyFlags&flags)!=flags)) ++i;
        require(i<props.memoryTypeCount,"no compatible memory type");
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};ai.allocationSize=req.size;ai.memoryTypeIndex=i;
        VkDeviceMemory m{};VK(vkAllocateMemory(dev,&ai,nullptr,&m));return m;
    }
    VkImageView view(VkImage im,VkFormat format,VkImageAspectFlags aspect) {
        VkImageViewCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};ci.image=im;ci.viewType=VK_IMAGE_VIEW_TYPE_2D;
        ci.format=format;ci.subresourceRange={aspect,0,1,0,1};VkImageView v{};VK(vkCreateImageView(dev,&ci,nullptr,&v));
        cleanup.emplace_back([=]{vkDestroyImageView(dev,v,nullptr);});return v;
    }
    VkImage image(VkFormat format,VkExtent2D size,VkImageUsageFlags usage,bool host,VkDeviceMemory &m) {
        VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};ci.format=format;ci.extent={size.width,size.height,1};
        ci.imageType=VK_IMAGE_TYPE_2D;ci.arrayLayers=ci.mipLevels=1;ci.samples=VK_SAMPLE_COUNT_1_BIT;ci.usage=usage;
        ci.tiling=host?VK_IMAGE_TILING_LINEAR:VK_IMAGE_TILING_OPTIMAL;
        ci.initialLayout=host?VK_IMAGE_LAYOUT_PREINITIALIZED:VK_IMAGE_LAYOUT_UNDEFINED;
        VkImage im{};VK(vkCreateImage(dev,&ci,nullptr,&im));VkMemoryRequirements req{};vkGetImageMemoryRequirements(dev,im,&req);
        m=memory(req,host?VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT:0);
        cleanup.emplace_back([=]{vkDestroyImage(dev,im,nullptr);vkFreeMemory(dev,m,nullptr);});
        VK(vkBindImageMemory(dev,im,m,0));return im;
    }
};
static void transition(VkCommandBuffer cb,VkImage im,VkImageLayout old,VkImageLayout next,
    VkPipelineStageFlags src,VkPipelineStageFlags dst,VkAccessFlags previous,VkAccessFlags access) {
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};b.image=im;b.subresourceRange=color;
    b.oldLayout=old;b.newLayout=next;b.srcAccessMask=previous;b.dstAccessMask=access;
    b.srcQueueFamilyIndex=b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
    vkCmdPipelineBarrier(cb,src,dst,0,0,nullptr,0,nullptr,1,&b);
}
struct Scene {
    Context &c; VkRenderPass pass{}; VkFramebuffer fb{}; VkPipelineLayout layout{};
    VkDescriptorSetLayout dsl{};VkDescriptorSet descriptors{};VkBuffer vb{};
    explicit Scene(Context &context):c(context){}
    void targets(VkImage im,unsigned stage) {
        VkAttachmentDescription a[2]{};a[0].format=bgra;a[0].samples=VK_SAMPLE_COUNT_1_BIT;
        a[0].loadOp=VK_ATTACHMENT_LOAD_OP_CLEAR;a[0].storeOp=VK_ATTACHMENT_STORE_OP_STORE;
        a[0].stencilLoadOp=VK_ATTACHMENT_LOAD_OP_DONT_CARE;a[0].stencilStoreOp=VK_ATTACHMENT_STORE_OP_DONT_CARE;
        a[0].initialLayout=stage==0?VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:VK_IMAGE_LAYOUT_UNDEFINED;
        a[0].finalLayout=VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        VkImageView views[2]={c.view(im,bgra,VK_IMAGE_ASPECT_COLOR_BIT),{}};
        VkAttachmentReference col{0,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL},depth{1,VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
        VkSubpassDescription sub{};sub.pipelineBindPoint=VK_PIPELINE_BIND_POINT_GRAPHICS;sub.colorAttachmentCount=1;sub.pColorAttachments=&col;
        unsigned count=1;
        if(stage==2) {
            VkDeviceMemory m{};VkImage z=c.image(VK_FORMAT_D16_UNORM,extent,VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,false,m);
            views[1]=c.view(z,VK_FORMAT_D16_UNORM,VK_IMAGE_ASPECT_DEPTH_BIT);a[1]=a[0];a[1].format=VK_FORMAT_D16_UNORM;
            a[1].initialLayout=VK_IMAGE_LAYOUT_UNDEFINED;a[1].finalLayout=depth.layout;sub.pDepthStencilAttachment=&depth;count=2;
        }
        VkRenderPassCreateInfo ri{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};ri.attachmentCount=count;ri.pAttachments=a;ri.subpassCount=1;ri.pSubpasses=&sub;
        VK(vkCreateRenderPass(c.dev,&ri,nullptr,&pass));auto dev=c.dev;auto rp=pass;c.cleanup.emplace_back([=]{vkDestroyRenderPass(dev,rp,nullptr);});
        VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};fi.renderPass=pass;fi.attachmentCount=count;fi.pAttachments=views;fi.width=width;fi.height=height;fi.layers=1;
        VK(vkCreateFramebuffer(dev,&fi,nullptr,&fb));auto f=fb;c.cleanup.emplace_back([=]{vkDestroyFramebuffer(dev,f,nullptr);});
    }
    void textured(bool cube = false);
    VkDeviceMemory transform{};
    VkPipeline pipeline(bool quad, bool cube = false, bool depth = true);
};
void Scene::textured(bool cube) {
    auto dev=c.dev;
    VkDeviceMemory tm{};
    auto tex=c.image(VK_FORMAT_R8G8B8A8_UNORM,{2,1},VK_IMAGE_USAGE_SAMPLED_BIT,true,tm);
    VkImageSubresource sub{VK_IMAGE_ASPECT_COLOR_BIT,0,0};VkSubresourceLayout sublayout{};
    vkGetImageSubresourceLayout(dev,tex,&sub,&sublayout);
    require(sublayout.rowPitch>=8,"sampled image row pitch");
    void *p{};VK(vkMapMemory(dev,tm,0,VK_WHOLE_SIZE,0,&p));
    const uint8_t pixels[8]={255,0,255,255,0,255,255,255};
    std::memcpy(static_cast<uint8_t*>(p)+sublayout.offset,pixels,sizeof(pixels));vkUnmapMemory(dev,tm);
    auto cb=c.begin();
    transition(cb,tex,VK_IMAGE_LAYOUT_PREINITIALIZED,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        VK_PIPELINE_STAGE_HOST_BIT,VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,VK_ACCESS_HOST_WRITE_BIT,VK_ACCESS_SHADER_READ_BIT);
    c.submit(cb);
    auto tv=c.view(tex,VK_FORMAT_R8G8B8A8_UNORM,VK_IMAGE_ASPECT_COLOR_BIT);
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.addressModeU=si.addressModeV=si.addressModeW=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    si.maxAnisotropy=1;VkSampler sampler{};VK(vkCreateSampler(dev,&si,nullptr,&sampler));
    c.cleanup.emplace_back([=]{vkDestroySampler(dev,sampler,nullptr);});
    const VkDescriptorSetLayoutBinding bindings[] = {
        {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr},
    };
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};li.bindingCount=cube?2:1;li.pBindings=bindings;
    VK(vkCreateDescriptorSetLayout(dev,&li,nullptr,&dsl));auto dl=dsl;c.cleanup.emplace_back([=]{vkDestroyDescriptorSetLayout(dev,dl,nullptr);});
    const VkDescriptorPoolSize sizes[] = {{bindings[0].descriptorType,1},{bindings[1].descriptorType,1}};VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.maxSets=1;pi.poolSizeCount=cube?2:1;pi.pPoolSizes=sizes;VkDescriptorPool dp{};VK(vkCreateDescriptorPool(dev,&pi,nullptr,&dp));
    c.cleanup.emplace_back([=]{vkDestroyDescriptorPool(dev,dp,nullptr);});
    VkDescriptorSetAllocateInfo alloc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};alloc.descriptorPool=dp;alloc.descriptorSetCount=1;alloc.pSetLayouts=&dsl;
    VK(vkAllocateDescriptorSets(dev,&alloc,&descriptors));
    VkDescriptorImageInfo info{sampler,tv,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};write.dstSet=descriptors;write.descriptorCount=1;
    write.descriptorType=bindings[0].descriptorType;write.pImageInfo=&info;vkUpdateDescriptorSets(dev,1,&write,0,nullptr);

    // Left half near, then full screen far. The second draw must fail depth
    // on the left but sample the other texel on the right.
    struct Vertex{float x,y,z,w;};
    std::vector<Vertex> vertices;
    auto quad=[&](float right,float z) {
        for(auto v: {Vertex{-1,-1,z,1.f},Vertex{right,-1,z,1.f},Vertex{right,1,z,1.f},
                     Vertex{-1,-1,z,1.f},Vertex{right,1,z,1.f},Vertex{-1,1,z,1.f}}) vertices.push_back(v);
    };
    if (cube) {
        const Vertex corners[] = {
            {-1,-1,-1,1}, {1,-1,-1,1}, {1,1,-1,1}, {-1,1,-1,1},
            {-1,-1, 1,1}, {1,-1, 1,1}, {1,1, 1,1}, {-1,1, 1,1},
        };
        const unsigned faces[][4] = {
            {0,1,2,3}, {4,5,6,7}, {0,1,5,4},
            {2,3,7,6}, {0,3,7,4}, {1,2,6,5},
        };
        for (const auto &face : faces) {
            for (unsigned i : {0,1,2,0,2,3}) {
                Vertex vertex = corners[face[i]];
                vertex.w = (i == 0 || i == 3) ? 0.125f : 0.875f;
                vertices.push_back(vertex);
            }
        }

        VkBufferCreateInfo buffer_info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        buffer_info.size=64;
        buffer_info.usage=VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
        VkBuffer uniform{};
        VK(vkCreateBuffer(dev,&buffer_info,nullptr,&uniform));
        VkMemoryRequirements requirements{};
        vkGetBufferMemoryRequirements(dev,uniform,&requirements);
        transform=c.memory(requirements,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        auto memory=transform;
        c.cleanup.emplace_back([=]{vkDestroyBuffer(dev,uniform,nullptr);vkFreeMemory(dev,memory,nullptr);});
        VK(vkBindBufferMemory(dev,uniform,transform,0));
        VkDescriptorBufferInfo uniform_info{uniform,0,buffer_info.size};
        write.dstBinding=1;
        write.descriptorType=bindings[1].descriptorType;
        write.pImageInfo=nullptr;
        write.pBufferInfo=&uniform_info;
        vkUpdateDescriptorSets(dev,1,&write,0,nullptr);
    } else {
        quad(0,0.25f);
        quad(1,0.75f);
    }
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};bi.size=vertices.size()*sizeof(Vertex);bi.usage=VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    VK(vkCreateBuffer(dev,&bi,nullptr,&vb));VkMemoryRequirements req{};vkGetBufferMemoryRequirements(dev,vb,&req);
    auto mem=c.memory(req,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    auto buf=vb;c.cleanup.emplace_back([=]{vkDestroyBuffer(dev,buf,nullptr);vkFreeMemory(dev,mem,nullptr);});
    VK(vkBindBufferMemory(dev,vb,mem,0));VK(vkMapMemory(dev,mem,0,bi.size,0,&p));std::memcpy(p,vertices.data(),bi.size);vkUnmapMemory(dev,mem);
}
VkPipeline Scene::pipeline(bool quad, bool cube, bool depth) {
    auto dev=c.dev;
    auto module=[&](const uint32_t *words,size_t bytes) {
        VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};mi.pCode=words;mi.codeSize=bytes;
        VkShaderModule mod{};VK(vkCreateShaderModule(dev,&mi,nullptr,&mod));
        c.cleanup.emplace_back([=]{vkDestroyShaderModule(dev,mod,nullptr);});return mod;
    };
    VkPipelineShaderStageCreateInfo sh[2]{};
    for(auto &s:sh) {s.sType=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;s.pName="main";}
    sh[0].stage=VK_SHADER_STAGE_VERTEX_BIT;sh[1].stage=VK_SHADER_STAGE_FRAGMENT_BIT;
    sh[0].module=cube?module(cube_vert,sizeof(cube_vert)):quad?module(quad_vert,sizeof(quad_vert)):module(triangle_vert,sizeof(triangle_vert));
    sh[1].module=quad?module(quad_frag,sizeof(quad_frag)):module(triangle_frag,sizeof(triangle_frag));
    VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    if(quad){li.setLayoutCount=1;li.pSetLayouts=&dsl;}
    VK(vkCreatePipelineLayout(dev,&li,nullptr,&layout));auto pl=layout;c.cleanup.emplace_back([=]{vkDestroyPipelineLayout(dev,pl,nullptr);});
    VkVertexInputBindingDescription binding{0,16,VK_VERTEX_INPUT_RATE_VERTEX};
    VkVertexInputAttributeDescription attr{0,0,VK_FORMAT_R32G32B32A32_SFLOAT,0};
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    if(quad){vi.vertexBindingDescriptionCount=vi.vertexAttributeDescriptionCount=1;vi.pVertexBindingDescriptions=&binding;vi.pVertexAttributeDescriptions=&attr;}
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};ia.topology=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkViewport viewport{0,0,float(width),float(height),0,1};VkRect2D rect{{0,0},extent};
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};vp.viewportCount=vp.scissorCount=1;vp.pViewports=&viewport;vp.pScissors=&rect;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};rs.lineWidth=1;rs.frontFace=VK_FRONT_FACE_COUNTER_CLOCKWISE;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};ms.rasterizationSamples=VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState blend{};blend.colorWriteMask=0xf;
    VkPipelineColorBlendStateCreateInfo bs{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};bs.attachmentCount=1;bs.pAttachments=&blend;
    VkPipelineDepthStencilStateCreateInfo z{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};z.depthTestEnable=z.depthWriteEnable=quad && depth;z.depthCompareOp=VK_COMPARE_OP_LESS;z.maxDepthBounds=1;
    VkGraphicsPipelineCreateInfo pc{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};pc.stageCount=2;pc.pStages=sh;
    pc.pVertexInputState=&vi;pc.pInputAssemblyState=&ia;pc.pViewportState=&vp;pc.pRasterizationState=&rs;
    pc.pMultisampleState=&ms;pc.pColorBlendState=&bs;pc.pDepthStencilState=&z;pc.layout=layout;pc.renderPass=pass;
    VkPipeline pipeline{};VK(vkCreateGraphicsPipelines(dev,VK_NULL_HANDLE,1,&pc,nullptr,&pipeline));
    c.cleanup.emplace_back([=]{vkDestroyPipeline(dev,pipeline,nullptr);});return pipeline;
}
} // namespace
