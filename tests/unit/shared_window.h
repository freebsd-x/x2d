#pragma once

// For the tests and x2d_bench: the window's side of a shared picture.
#include <algorithm>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#include <unistd.h>
#include <vulkan/vulkan.h>

#include "x2d/gpu.h"

namespace fbx::x2d::bench {

using fbx::raster::Raster;

// The window's side of a shared picture, as xkit's engine makes one: a device of its own on
// the same card, a picture whose memory it gives away by fd, and its pixels read back.
struct Window {
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer commands = VK_NULL_HANDLE;
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE, back_memory = VK_NULL_HANDLE;
    VkBuffer back = VK_NULL_HANDLE;
    uint32_t family = 0, w = 0, h = 0;
    SharedMemory shared;
    std::string why;   // not made

    Window(uint32_t width, uint32_t height, const std::string& device_name) : w(width), h(height) { make(device_name); }
    void make(const std::string& device_name) {
        const VkApplicationInfo app{.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_1};
        const VkInstanceCreateInfo ii{.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
        if (vkCreateInstance(&ii, nullptr, &instance) != VK_SUCCESS) return void(why = "no Vulkan");
        uint32_t n = 0;
        vkEnumeratePhysicalDevices(instance, &n, nullptr);
        std::vector<VkPhysicalDevice> all(n);
        vkEnumeratePhysicalDevices(instance, &n, all.data());
        for (VkPhysicalDevice d : all) {
            VkPhysicalDeviceProperties p;
            vkGetPhysicalDeviceProperties(d, &p);
            if (device_name == p.deviceName && p.apiVersion >= VK_API_VERSION_1_1) physical = d;
        }
        if (!physical) return void(why = "the renderer's device isn't one of Vulkan 1.1");
        vkEnumerateDeviceExtensionProperties(physical, nullptr, &n, nullptr);
        std::vector<VkExtensionProperties> have(n);
        vkEnumerateDeviceExtensionProperties(physical, nullptr, &n, have.data());
        const char* share = VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME;
        if (std::none_of(have.begin(), have.end(), [&](const auto& e) { return std::strcmp(e.extensionName, share) == 0; }))
            return void(why = "this device passes no memory by fd");
        VkPhysicalDeviceIDProperties ids{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
        VkPhysicalDeviceProperties2 more{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &ids};
        vkGetPhysicalDeviceProperties2(physical, &more);
        std::memcpy(shared.device.data(), ids.deviceUUID, 16);
        std::memcpy(shared.driver.data(), ids.driverUUID, 16);
        vkGetPhysicalDeviceQueueFamilyProperties(physical, &n, nullptr);
        std::vector<VkQueueFamilyProperties> families(n);
        vkGetPhysicalDeviceQueueFamilyProperties(physical, &n, families.data());
        while (family < n && !(families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) ++family;
        const float priority = 1;
        const VkDeviceQueueCreateInfo qi{.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = family, .queueCount = 1, .pQueuePriorities = &priority};
        const VkDeviceCreateInfo di{.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qi,
                                    .enabledExtensionCount = 1, .ppEnabledExtensionNames = &share};
        if (vkCreateDevice(physical, &di, nullptr, &device) != VK_SUCCESS) return void(why = "no device");
        vkGetDeviceQueue(device, family, 0, &queue);
        const VkCommandPoolCreateInfo pi{.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = family};
        vkCreateCommandPool(device, &pi, nullptr, &pool);
        const VkCommandBufferAllocateInfo ci{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
        vkAllocateCommandBuffers(device, &ci, &commands);

        VkPhysicalDeviceMemoryProperties memories;
        vkGetPhysicalDeviceMemoryProperties(physical, &memories);
        const auto type = [&](uint32_t bits, VkMemoryPropertyFlags want) {
            for (uint32_t i = 0; i < memories.memoryTypeCount; ++i)
                if ((bits & (1u << i)) && (memories.memoryTypes[i].propertyFlags & want) == want) return i;
            return 0u;
        };
        const VkExternalMemoryImageCreateInfo ei{.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO, .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT};
        const VkImageCreateInfo im{.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .pNext = &ei, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = {w, h, 1},
                                   .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
                                   .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT};
        if (vkCreateImage(device, &im, nullptr, &image) != VK_SUCCESS) return void(why = "no picture to share");
        VkMemoryRequirements need;
        vkGetImageMemoryRequirements(device, image, &need);
        const VkMemoryDedicatedAllocateInfo of{.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, .image = image};
        const VkExportMemoryAllocateInfo out{.sType = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO, .pNext = &of, .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT};
        const VkMemoryAllocateInfo ai{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &out, .allocationSize = need.size, .memoryTypeIndex = type(need.memoryTypeBits, 0)};
        if (vkAllocateMemory(device, &ai, nullptr, &memory) != VK_SUCCESS) return void(why = "no memory to share");
        vkBindImageMemory(device, image, memory, 0);
        const auto get_fd = reinterpret_cast<PFN_vkGetMemoryFdKHR>(vkGetDeviceProcAddr(device, "vkGetMemoryFdKHR"));
        const VkMemoryGetFdInfoKHR gi{.sType = VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR, .memory = memory, .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT};
        if (!get_fd || get_fd(device, &gi, &shared.fd) != VK_SUCCESS) return void(why = "its memory isn't given away");
        shared.bytes = need.size, shared.width = w, shared.height = h;

        const VkBufferCreateInfo bi{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = static_cast<VkDeviceSize>(w) * h * 4, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
        vkCreateBuffer(device, &bi, nullptr, &back);
        vkGetBufferMemoryRequirements(device, back, &need);
        const VkMemoryAllocateInfo ba{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = need.size,
                                      .memoryTypeIndex = type(need.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)};
        vkAllocateMemory(device, &ba, nullptr, &back_memory);
        vkBindBufferMemory(device, back, back_memory, 0);
        run([&] { move(VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL); });   // as it's lent
    }
    ~Window() {
        if (device) {
            vkDeviceWaitIdle(device);
            vkDestroyBuffer(device, back, nullptr);
            vkFreeMemory(device, back_memory, nullptr);
            vkDestroyImage(device, image, nullptr);
            vkFreeMemory(device, memory, nullptr);
            vkDestroyCommandPool(device, pool, nullptr);
            vkDestroyDevice(device, nullptr);
        }
        if (shared.fd >= 0) ::close(shared.fd);
        if (instance) vkDestroyInstance(instance, nullptr);
    }
    void move(VkImageLayout from, VkImageLayout to) {
        const VkImageMemoryBarrier b{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT, .oldLayout = from, .newLayout = to,
                                     .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = image,
                                     .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    }
    void run(const std::function<void()>& what) {
        vkResetCommandBuffer(commands, 0);
        const VkCommandBufferBeginInfo bi{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
        vkBeginCommandBuffer(commands, &bi);
        what();
        vkEndCommandBuffer(commands);
        const VkSubmitInfo si{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &commands};
        vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE);
        vkQueueWaitIdle(queue);
    }
    // What's in the picture, as it is there (premultiplied).
    Raster read() {
        run([&] {
            const VkBufferImageCopy copy{.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {w, h, 1}};
            vkCmdCopyImageToBuffer(commands, image, VK_IMAGE_LAYOUT_GENERAL, back, 1, &copy);
        });
        Raster r;
        r.width = w, r.height = h;
        r.rgba.resize(static_cast<size_t>(w) * h * 4);
        void* bytes = nullptr;
        vkMapMemory(device, back_memory, 0, VK_WHOLE_SIZE, 0, &bytes);
        std::memcpy(r.rgba.data(), bytes, r.rgba.size());
        vkUnmapMemory(device, back_memory);
        return r;
    }
};

}  // namespace fbx::x2d::bench
