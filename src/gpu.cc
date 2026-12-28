// A Drawing by the graphics card (x2d/gpu.h): stencil, then cover.
//
// The stencil's byte for each sample: its top bit says "inside the clip" (set everywhere
// while nothing is clipped), the other seven count the shape being filled. A shape's
// triangles, fanned from each contour's first point, count up and down (or flip the lowest
// bit, for even-odd); the rectangle drawn over them then colours the samples whose byte is
// more than the clip bit alone, and puts the count back to nothing as it goes.

#include "x2d/gpu.h"

#include <chrono>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <map>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <unistd.h>
#include <vulkan/vulkan.h>

namespace fbx::x2d {
namespace {

constexpr uint32_t kVert[] =
#include "x2d_draw.vert.inc"
    ;
constexpr uint32_t kFrag[] =
#include "x2d_draw.frag.inc"
    ;

struct Failure {
    std::string what;
};
void check(VkResult r, const char* what) {
    if (r != VK_SUCCESS) throw Failure{std::string(what) + " failed (Vulkan " + std::to_string(static_cast<int>(r)) + ")"};
}

// (As the shaders have it.)
struct Push {
    float size[2] = {1, 1};
    uint32_t kind = 0;
    float opacity = 1;
    float color[4] = {0, 0, 0, 0};
    float m0[4] = {1, 0, 0, 0};
    float m1[4] = {0, 1, 0, 0};
    float g[4] = {0, 0, 0, 0};
};
static_assert(sizeof(Push) == 80, "as the shaders have it");
enum Kind : uint32_t { kColour = 0, kLinear = 1, kRadial = 2, kPicture = 3, kTinted = 4, kLayer = 5, kSideBySide = 6, kPart = 7 };

enum Pipe : uint8_t { kFan, kFanEvenOdd, kCover, kPlain, kClip, kPipes };
constexpr uint8_t kClipBit = 0x80, kCount = 0x7F;
constexpr uint32_t kRamp = 256;   // colours along a gradient

struct Step {
    enum class What : uint8_t { Draw, Target, ClearColour, ClearStencil } what = What::Draw;
    uint8_t pipe = 0;
    uint8_t ref = 0, compare = 0, write = 0;
    uint32_t first = 0, count = 0;
    int picture = -1;    // which of the draw's pictures (-1: the ramp)
    int layer = -1;      // or which target's picture
    int row = -1;        // its gradient's row in the ramp
    uint32_t target = 0;
    uint32_t area[4] = {0, 0, 0, 0};   // of a Target: the part of it that is drawn in (x, y, wide, high)
    Push push;
};

struct Image {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
};
struct Buffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    void* bytes = nullptr;
    VkDeviceSize size = 0;
};
// Somewhere to draw: with several samples a pixel, and those brought together.
struct Target {
    Image many, flat;
    VkFramebuffer framebuffer = VK_NULL_HANDLE;
    bool fresh = true;
};
// Somebody else's picture on this device (GpuRenderer::open), to be drawn in.
struct Theirs {
    Image image;
    VkFramebuffer framebuffer = VK_NULL_HANDLE;   // of targets[0]'s samples and the stencil, brought together in it
    uint64_t sized = 0;                           // which of those it was made for
    uint32_t w = 0, h = 0;
};
// A picture of a drawing's on the device, kept for the next drawing that has it. A picture
// given to a painter isn't changed afterwards, so it's the same one for as long as anyone
// holds it.
struct Kept {
    std::weak_ptr<const raster::Raster> from;
    uint32_t w = 0, h = 0;
    Image image;
    uint64_t used = 0;      // the last draw to show it
    bool fresh = true;      // not sent yet
    VkDeviceSize at = 0;    // where in the staging buffer, while fresh
};
// As much of pictures as is kept that the drawing in hand doesn't show.
constexpr VkDeviceSize kKeptBytes = 96u << 20;

}  // namespace

struct GpuRenderer::Impl {
    Options options;
    std::string problem, name;
    bool cpu = false;

    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    uint32_t family = 0;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer commands = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    VkPhysicalDeviceLimits limits{};
    VkPhysicalDeviceMemoryProperties memories{};
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_4_BIT;
    VkFormat stencil_format = VK_FORMAT_UNDEFINED;
    VkImageAspectFlags stencil_aspect = VK_IMAGE_ASPECT_STENCIL_BIT;

    VkRenderPass pass = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline pipes[kPipes] = {};
    VkSampler clamp = VK_NULL_HANDLE;
    VkDescriptorPool sets_pool = VK_NULL_HANDLE;
    uint32_t sets_room = 0;

    bool can_share = false;
    std::array<uint8_t, 16> device_uuid{}, driver_uuid{};
    uint64_t sized = 0;   // one more each time the targets are made anew
    bool sending = false; // the device has a drawing that nobody has waited for yet

    uint32_t width = 0, height = 0;
    Image stencil;
    bool stencil_fresh = true;
    std::vector<Target> targets;
    Buffer vertices, staging, back;

    // One draw.
    std::vector<float> points;
    std::vector<Step> steps;
    std::vector<Kept> kept;
    std::vector<std::shared_ptr<const raster::Raster>> held;   // this draw's, so none goes away under it
    uint64_t draws = 0, pictures_sent = 0;
    double waited_ms = 0;
    std::vector<const raster::GradientPaint*> gradients;
    Image ramp;
    std::map<VkImageView, VkDescriptorSet> sets;
    uint32_t targets_wanted = 1;

    ~Impl() {
        if (device) {
            vkDeviceWaitIdle(device);
            dropSent();
            dropKept();
            dropTargets();
            for (Buffer* b : {&vertices, &staging, &back}) drop(*b);
            vkDestroyDescriptorPool(device, sets_pool, nullptr);
            vkDestroySampler(device, clamp, nullptr);
            for (VkPipeline p : pipes) vkDestroyPipeline(device, p, nullptr);
            vkDestroyPipelineLayout(device, layout, nullptr);
            vkDestroyDescriptorSetLayout(device, set_layout, nullptr);
            vkDestroyRenderPass(device, pass, nullptr);
            vkDestroyFence(device, fence, nullptr);
            vkDestroyCommandPool(device, pool, nullptr);
            vkDestroyDevice(device, nullptr);
        }
        if (instance) vkDestroyInstance(instance, nullptr);
    }

    // ── the device ───────────────────────────────────────────────────────────

    void open() {
        const VkApplicationInfo app{.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .pEngineName = "x2d", .engineVersion = 1, .apiVersion = VK_API_VERSION_1_1};
        const VkInstanceCreateInfo ii{.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
        check(vkCreateInstance(&ii, nullptr, &instance), "Opening Vulkan");
        uint32_t n = 0;
        check(vkEnumeratePhysicalDevices(instance, &n, nullptr), "Looking for a graphics device");
        std::vector<VkPhysicalDevice> all(n);
        if (n) vkEnumeratePhysicalDevices(instance, &n, all.data());
        VkPhysicalDeviceProperties chosen{};
        for (VkPhysicalDevice d : all) {
            VkPhysicalDeviceProperties p;
            vkGetPhysicalDeviceProperties(d, &p);
            const bool is_cpu = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU;
            if (options.software && !is_cpu) continue;
            if (physical && (is_cpu || !cpu)) continue;   // the first; a card before the processor
            physical = d, cpu = is_cpu, chosen = p;
        }
        if (!physical) throw Failure{"There is no graphics device that can draw this"};
        name = chosen.deviceName;
        limits = chosen.limits;
        vkGetPhysicalDeviceMemoryProperties(physical, &memories);

        vkGetPhysicalDeviceQueueFamilyProperties(physical, &n, nullptr);
        std::vector<VkQueueFamilyProperties> families(n);
        vkGetPhysicalDeviceQueueFamilyProperties(physical, &n, families.data());
        while (family < n && !(families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) ++family;
        if (family == n) throw Failure{"The graphics device draws nothing"};
        const float priority = 1;
        const VkDeviceQueueCreateInfo qi{.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = family, .queueCount = 1, .pQueuePriorities = &priority};
        // Drawing in another's memory (the window's): where the device can pass memory by fd.
        vkEnumerateDeviceExtensionProperties(physical, nullptr, &n, nullptr);
        std::vector<VkExtensionProperties> extensions(n);
        vkEnumerateDeviceExtensionProperties(physical, nullptr, &n, extensions.data());
        const char* share = VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME;
        // (Only on Vulkan 1.1: which card it is, and memory of a picture's own, are of 1.1. A
        // 1.0 device draws, and is read back.)
        can_share = chosen.apiVersion >= VK_API_VERSION_1_1 &&
                    std::any_of(extensions.begin(), extensions.end(), [&](const auto& e) { return std::strcmp(e.extensionName, share) == 0; });
        if (can_share) {
            VkPhysicalDeviceIDProperties ids{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
            VkPhysicalDeviceProperties2 more{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &ids};
            vkGetPhysicalDeviceProperties2(physical, &more);
            std::memcpy(device_uuid.data(), ids.deviceUUID, 16);
            std::memcpy(driver_uuid.data(), ids.driverUUID, 16);
        }
        const VkDeviceCreateInfo di{.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qi,
                                    .enabledExtensionCount = can_share ? 1u : 0u, .ppEnabledExtensionNames = &share};
        check(vkCreateDevice(physical, &di, nullptr, &device), "Opening the graphics device");
        vkGetDeviceQueue(device, family, 0, &queue);
        const VkCommandPoolCreateInfo pi{.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = family};
        check(vkCreateCommandPool(device, &pi, nullptr, &pool), "Making a command pool");
        const VkCommandBufferAllocateInfo ci{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
        check(vkAllocateCommandBuffers(device, &ci, &commands), "Making a command buffer");
        const VkFenceCreateInfo fi{.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        check(vkCreateFence(device, &fi, nullptr, &fence), "Making a fence");

        // Four samples every device has; eight where it can and it's asked.
        const VkSampleCountFlags can = limits.framebufferColorSampleCounts & limits.framebufferStencilSampleCounts;
        if (!(can & VK_SAMPLE_COUNT_4_BIT)) throw Failure{"The graphics device can't smooth edges"};
        samples = options.samples >= 8 && (can & VK_SAMPLE_COUNT_8_BIT) ? VK_SAMPLE_COUNT_8_BIT : VK_SAMPLE_COUNT_4_BIT;
        for (const VkFormat f : {VK_FORMAT_S8_UINT, VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT_S8_UINT}) {
            VkFormatProperties fp;
            vkGetPhysicalDeviceFormatProperties(physical, f, &fp);
            if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)) continue;
            stencil_format = f;
            stencil_aspect = f == VK_FORMAT_S8_UINT ? VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
            break;
        }
        if (stencil_format == VK_FORMAT_UNDEFINED) throw Failure{"The graphics device has no stencil"};
        makePass();
        makePipelines();
    }

    uint32_t memoryType(uint32_t types, std::initializer_list<VkMemoryPropertyFlags> best_first) const {
        for (const VkMemoryPropertyFlags want : best_first)
            for (uint32_t i = 0; i < memories.memoryTypeCount; ++i)
                if ((types & (1u << i)) && (memories.memoryTypes[i].propertyFlags & want) == want) return i;
        throw Failure{"The graphics device has no memory for this"};
    }

    void makePass() {
        const VkAttachmentDescription attachments[3] = {
            // What's drawn so far is kept from one pass to the next: a layer is a pass of its own.
            {.format = VK_FORMAT_R8G8B8A8_UNORM, .samples = samples, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
             .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
             .initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, .finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL},
            {.format = stencil_format, .samples = samples, .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
             .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE,
             .initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, .finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL},
            {.format = VK_FORMAT_R8G8B8A8_UNORM, .samples = VK_SAMPLE_COUNT_1_BIT, .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
             .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
             .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED, .finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
        };
        const VkAttachmentReference colour{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL}, counts{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL},
            together{2, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        const VkSubpassDescription sub{.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS, .colorAttachmentCount = 1, .pColorAttachments = &colour,
                                       .pResolveAttachments = &together, .pDepthStencilAttachment = &counts};
        constexpr VkPipelineStageFlags drawing = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
        constexpr VkAccessFlags written = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        const VkSubpassDependency after[2] = {
            {.srcSubpass = VK_SUBPASS_EXTERNAL, .dstSubpass = 0, .srcStageMask = drawing | VK_PIPELINE_STAGE_TRANSFER_BIT, .dstStageMask = drawing | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
             .srcAccessMask = written | VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT,
             .dstAccessMask = written | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_SHADER_READ_BIT},
            {.srcSubpass = 0, .dstSubpass = VK_SUBPASS_EXTERNAL, .srcStageMask = drawing, .dstStageMask = drawing | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
             .srcAccessMask = written,
             .dstAccessMask = written | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT},
        };
        const VkRenderPassCreateInfo ri{.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .attachmentCount = 3, .pAttachments = attachments,
                                        .subpassCount = 1, .pSubpasses = &sub, .dependencyCount = 2, .pDependencies = after};
        check(vkCreateRenderPass(device, &ri, nullptr, &pass), "Making a render pass");
    }

    void makePipelines() {
        const VkDescriptorSetLayoutBinding binding{.binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT};
        const VkDescriptorSetLayoutCreateInfo li{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1, .pBindings = &binding};
        check(vkCreateDescriptorSetLayout(device, &li, nullptr, &set_layout), "Making a set layout");
        const VkPushConstantRange range{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Push)};
        const VkPipelineLayoutCreateInfo pli{.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &set_layout,
                                             .pushConstantRangeCount = 1, .pPushConstantRanges = &range};
        check(vkCreatePipelineLayout(device, &pli, nullptr, &layout), "Making a pipeline layout");
        constexpr VkSamplerAddressMode mode = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        const VkSamplerCreateInfo si{.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = VK_FILTER_LINEAR, .minFilter = VK_FILTER_LINEAR,
                                     .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST, .addressModeU = mode, .addressModeV = mode, .addressModeW = mode};
        check(vkCreateSampler(device, &si, nullptr, &clamp), "Making a sampler");

        VkShaderModule vert = VK_NULL_HANDLE, frag = VK_NULL_HANDLE;
        const VkShaderModuleCreateInfo vi{.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof(kVert), .pCode = kVert};
        const VkShaderModuleCreateInfo fi{.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof(kFrag), .pCode = kFrag};
        check(vkCreateShaderModule(device, &vi, nullptr, &vert), "Loading a shader");
        VkResult made = vkCreateShaderModule(device, &fi, nullptr, &frag);
        const VkPipelineShaderStageCreateInfo stages[2] = {
            {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vert, .pName = "main"},
            {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = frag, .pName = "main"},
        };
        const VkVertexInputBindingDescription vb{0, 2 * sizeof(float), VK_VERTEX_INPUT_RATE_VERTEX};
        const VkVertexInputAttributeDescription va{0, 0, VK_FORMAT_R32G32_SFLOAT, 0};
        const VkPipelineVertexInputStateCreateInfo input{.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, .vertexBindingDescriptionCount = 1,
                                                         .pVertexBindingDescriptions = &vb, .vertexAttributeDescriptionCount = 1, .pVertexAttributeDescriptions = &va};
        const VkPipelineInputAssemblyStateCreateInfo assembly{.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
        const VkPipelineViewportStateCreateInfo view{.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
        const VkPipelineRasterizationStateCreateInfo raster{.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .polygonMode = VK_POLYGON_MODE_FILL,
                                                            .cullMode = VK_CULL_MODE_NONE, .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE, .lineWidth = 1};
        const VkPipelineMultisampleStateCreateInfo many{.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = samples};
        const VkDynamicState moving[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK,
                                         VK_DYNAMIC_STATE_STENCIL_REFERENCE};
        const VkPipelineDynamicStateCreateInfo dynamic{.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 5, .pDynamicStates = moving};
        for (uint32_t which = 0; made == VK_SUCCESS && which < kPipes; ++which) {
            const auto op = [](VkStencilOp fail, VkStencilOp pass_op, VkCompareOp compare) {
                return VkStencilOpState{.failOp = fail, .passOp = pass_op, .depthFailOp = pass_op, .compareOp = compare};
            };
            VkPipelineDepthStencilStateCreateInfo ds{.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, .stencilTestEnable = VK_TRUE};
            switch (which) {
                case kFan:   // round one way a count more, round the other one less
                    ds.front = op(VK_STENCIL_OP_KEEP, VK_STENCIL_OP_INCREMENT_AND_WRAP, VK_COMPARE_OP_ALWAYS);
                    ds.back = op(VK_STENCIL_OP_KEEP, VK_STENCIL_OP_DECREMENT_AND_WRAP, VK_COMPARE_OP_ALWAYS);
                    break;
                case kFanEvenOdd: ds.front = ds.back = op(VK_STENCIL_OP_KEEP, VK_STENCIL_OP_INVERT, VK_COMPARE_OP_ALWAYS); break;
                case kCover:      ds.front = ds.back = op(VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_REPLACE, VK_COMPARE_OP_LESS); break;
                case kPlain:      ds.front = ds.back = op(VK_STENCIL_OP_KEEP, VK_STENCIL_OP_KEEP, VK_COMPARE_OP_EQUAL); break;
                default:          ds.front = ds.back = op(VK_STENCIL_OP_ZERO, VK_STENCIL_OP_REPLACE, VK_COMPARE_OP_LESS); break;   // kClip
            }
            const bool coloured = which == kCover || which == kPlain;
            // Premultiplied, over.
            const VkPipelineColorBlendAttachmentState over{
                .blendEnable = VK_TRUE, .srcColorBlendFactor = VK_BLEND_FACTOR_ONE, .dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, .colorBlendOp = VK_BLEND_OP_ADD,
                .srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE, .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, .alphaBlendOp = VK_BLEND_OP_ADD,
                .colorWriteMask = coloured ? VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT : 0u};
            const VkPipelineColorBlendStateCreateInfo blend{.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1, .pAttachments = &over};
            const VkGraphicsPipelineCreateInfo gi{.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .stageCount = 2, .pStages = stages, .pVertexInputState = &input,
                                                  .pInputAssemblyState = &assembly, .pViewportState = &view, .pRasterizationState = &raster, .pMultisampleState = &many,
                                                  .pDepthStencilState = &ds, .pColorBlendState = &blend, .pDynamicState = &dynamic, .layout = layout, .renderPass = pass};
            made = vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &gi, nullptr, &pipes[which]);
        }
        vkDestroyShaderModule(device, vert, nullptr);
        vkDestroyShaderModule(device, frag, nullptr);
        check(made, "Making a pipeline");
    }

    // ── memory ───────────────────────────────────────────────────────────────

    void drop(Buffer& b) noexcept {
        vkDestroyBuffer(device, b.buffer, nullptr);
        vkFreeMemory(device, b.memory, nullptr);
        b = {};
    }
    void drop(Image& i) noexcept {
        vkDestroyImageView(device, i.view, nullptr);
        vkDestroyImage(device, i.image, nullptr);
        vkFreeMemory(device, i.memory, nullptr);
        i = {};
    }
    // At least `size` bytes the processor can reach; what it had is gone if it grows.
    void room(Buffer& b, VkDeviceSize size, VkBufferUsageFlags usage) {
        if (b.size >= size && b.buffer) return;
        drop(b);
        size = std::max<VkDeviceSize>(size + size / 2, 4096);
        const VkBufferCreateInfo bi{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = usage};
        check(vkCreateBuffer(device, &bi, nullptr, &b.buffer), "Making a buffer");
        VkMemoryRequirements need;
        vkGetBufferMemoryRequirements(device, b.buffer, &need);
        const VkMemoryAllocateInfo ai{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = need.size,
                                      .memoryTypeIndex = memoryType(need.memoryTypeBits, {VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT})};
        check(vkAllocateMemory(device, &ai, nullptr, &b.memory), "Taking graphics memory");
        check(vkBindBufferMemory(device, b.buffer, b.memory, 0), "Using graphics memory");
        check(vkMapMemory(device, b.memory, 0, VK_WHOLE_SIZE, 0, &b.bytes), "Reaching graphics memory");
        b.size = size;
    }
    void make(Image& i, uint32_t w, uint32_t h, VkFormat format, VkSampleCountFlagBits count, VkImageUsageFlags usage, VkImageAspectFlags aspect) {
        const VkImageCreateInfo ii{.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = format, .extent = {w, h, 1},
                                   .mipLevels = 1, .arrayLayers = 1, .samples = count, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = usage};
        check(vkCreateImage(device, &ii, nullptr, &i.image), "Making a picture");
        VkMemoryRequirements need;
        vkGetImageMemoryRequirements(device, i.image, &need);
        const VkMemoryAllocateInfo ai{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = need.size,
                                      .memoryTypeIndex = memoryType(need.memoryTypeBits, {VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0})};
        check(vkAllocateMemory(device, &ai, nullptr, &i.memory), "Taking graphics memory for a picture");
        check(vkBindImageMemory(device, i.image, i.memory, 0), "Using graphics memory");
        const VkImageViewCreateInfo vi{.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = i.image, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = format,
                                       .subresourceRange = {aspect, 0, 1, 0, 1}};
        check(vkCreateImageView(device, &vi, nullptr, &i.view), "Making a view of a picture");
    }

    void dropTargets() noexcept {
        for (Target& t : targets) {
            vkDestroyFramebuffer(device, t.framebuffer, nullptr);
            drop(t.many);
            drop(t.flat);
        }
        targets.clear();
        drop(stencil);
        ++sized;
    }

    // ── another's picture ────────────────────────────────────────────────────

    void import(const SharedMemory& m, Theirs& t) {
        if (!can_share) throw Failure{"This device can't draw in another's memory"};
        if (m.device != device_uuid || m.driver != driver_uuid) throw Failure{"That memory is on another graphics device"};
        const uint32_t most = std::min({limits.maxImageDimension2D, limits.maxFramebufferWidth, limits.maxFramebufferHeight});
        if (m.fd < 0 || !m.width || !m.height || m.width > most || m.height > most) throw Failure{"That memory is no picture"};
        t.w = m.width, t.h = m.height;
        try {
            const VkExternalMemoryImageCreateInfo ei{.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO, .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT};
            const VkImageCreateInfo ii{.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .pNext = &ei, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_R8G8B8A8_UNORM,
                                       .extent = {m.width, m.height, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
                                       .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT};
            check(vkCreateImage(device, &ii, nullptr, &t.image.image), "Making a picture");
            VkMemoryRequirements need;
            vkGetImageMemoryRequirements(device, t.image.image, &need);
            if (need.size > m.bytes) throw Failure{"That memory is too small for its picture"};
            const VkMemoryDedicatedAllocateInfo of{.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, .image = t.image.image};
            // (A copy of the fd goes in: Vulkan's once it's taken, ours to close if it isn't.)
            VkImportMemoryFdInfoKHR from{.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR, .pNext = &of, .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT};
            from.fd = ::fcntl(m.fd, F_DUPFD_CLOEXEC, 3);
            const VkMemoryAllocateInfo ai{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &from, .allocationSize = m.bytes,
                                          .memoryTypeIndex = memoryType(need.memoryTypeBits, {VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0})};
            if (const VkResult r = from.fd < 0 ? VK_ERROR_INVALID_EXTERNAL_HANDLE : vkAllocateMemory(device, &ai, nullptr, &t.image.memory); r != VK_SUCCESS) {
                if (from.fd >= 0) ::close(from.fd);
                check(r, "Reaching the other's memory");
            }
            check(vkBindImageMemory(device, t.image.image, t.image.memory, 0), "Using the other's memory");
            const VkImageViewCreateInfo vi{.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = t.image.image, .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                           .format = VK_FORMAT_R8G8B8A8_UNORM, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
            check(vkCreateImageView(device, &vi, nullptr, &t.image.view), "Making a view of a picture");
        } catch (...) {
            drop(t);
            throw;
        }
    }
    void drop(Theirs& t) noexcept {
        if (!device) return;
        vkDeviceWaitIdle(device);
        vkDestroyFramebuffer(device, t.framebuffer, nullptr);
        drop(t.image);
        t = {};
    }
    // Its framebuffer, of the samples and the stencil there are now.
    void frame(Theirs& t) {
        if (t.framebuffer && t.sized == sized) return;
        vkDestroyFramebuffer(device, t.framebuffer, nullptr);
        t.framebuffer = VK_NULL_HANDLE;
        const VkImageView views[3] = {targets[0].many.view, stencil.view, t.image.view};
        const VkFramebufferCreateInfo fi{.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = pass, .attachmentCount = 3, .pAttachments = views,
                                         .width = t.w, .height = t.h, .layers = 1};
        check(vkCreateFramebuffer(device, &fi, nullptr, &t.framebuffer), "Making somewhere to draw");
        t.sized = sized;
    }
    // What one draw made for itself on the device.
    void dropSent() noexcept {
        drop(ramp);
        sets.clear();
    }
    void dropKept() noexcept {
        for (Kept& k : kept) drop(k.image);
        kept.clear();
    }
    // Pictures nobody holds any more go; and, past kKeptBytes, those shown longest ago
    // that the last draw didn't show.
    // (Not one that the device is showing at this moment.)
    void tidyKept() noexcept {
        std::erase_if(kept, [&](Kept& k) {
            if (!k.from.expired() || (sending && k.used == draws)) return false;
            drop(k.image);
            return true;
        });
        VkDeviceSize bytes = 0;
        for (const Kept& k : kept) bytes += static_cast<VkDeviceSize>(k.w) * k.h * 4;
        while (bytes > kKeptBytes) {
            auto oldest = kept.end();
            for (auto it = kept.begin(); it != kept.end(); ++it)
                if (it->used != draws && (oldest == kept.end() || it->used < oldest->used)) oldest = it;
            if (oldest == kept.end()) break;
            bytes -= static_cast<VkDeviceSize>(oldest->w) * oldest->h * 4;
            drop(oldest->image);
            kept.erase(oldest);
        }
    }
    void size(uint32_t w, uint32_t h) {
        if (w != width || h != height || !stencil.image) {
            dropTargets();
            width = w, height = h;
            make(stencil, w, h, stencil_format, samples, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, stencil_aspect);
            stencil_fresh = true;
        }
        while (targets.size() < targets_wanted) {
            targets.emplace_back();
            Target& t = targets.back();
            make(t.many, w, h, VK_FORMAT_R8G8B8A8_UNORM, samples, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
            make(t.flat, w, h, VK_FORMAT_R8G8B8A8_UNORM, VK_SAMPLE_COUNT_1_BIT,
                 VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
            const VkImageView views[3] = {t.many.view, stencil.view, t.flat.view};
            const VkFramebufferCreateInfo fi{.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = pass, .attachmentCount = 3, .pAttachments = views,
                                             .width = w, .height = h, .layers = 1};
            check(vkCreateFramebuffer(device, &fi, nullptr, &t.framebuffer), "Making somewhere to draw");
        }
    }

    // ── what to draw: the drawing, as steps ──────────────────────────────────

    uint32_t vertex() const { return static_cast<uint32_t>(points.size() / 2); }
    void point(float x, float y) {
        points.push_back(x);
        points.push_back(y);
    }
    void quad(float x0, float y0, float x1, float y1) {
        point(x0, y0), point(x1, y0), point(x1, y1);
        point(x0, y0), point(x1, y1), point(x0, y1);
    }
    Step& add(Pipe pipe, uint32_t first, uint8_t ref, uint8_t compare, uint8_t write) {
        steps.push_back({.what = Step::What::Draw, .pipe = pipe, .ref = ref, .compare = compare, .write = write, .first = first, .count = vertex() - first});
        Step& s = steps.back();
        s.push.size[0] = static_cast<float>(width_now), s.push.size[1] = static_cast<float>(height_now);
        return s;
    }
    uint32_t width_now = 0, height_now = 0;

    // The contours' triangles (each fanned from its first point) counted into the stencil.
    // False: there's nothing of them in the picture. `box`: where they are, within it.
    bool count(const raster::Contours& contours, bool even_odd, float box[4]) {
        float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f;
        for (const auto& c : contours)
            for (const raster::Point p : c) {
                if (!std::isfinite(p.x) || !std::isfinite(p.y)) return false;
                x0 = std::min(x0, p.x), y0 = std::min(y0, p.y), x1 = std::max(x1, p.x), y1 = std::max(y1, p.y);
            }
        box[0] = std::max(std::floor(x0) - 1, 0.0f), box[1] = std::max(std::floor(y0) - 1, 0.0f);
        box[2] = std::min(std::ceil(x1) + 1, static_cast<float>(width_now)), box[3] = std::min(std::ceil(y1) + 1, static_cast<float>(height_now));
        if (!(box[0] < box[2]) || !(box[1] < box[3])) return false;
        const uint32_t first = vertex();
        for (const auto& c : contours)
            for (size_t i = 1; i + 1 < c.size(); ++i) point(c[0].x, c[0].y), point(c[i].x, c[i].y), point(c[i + 1].x, c[i + 1].y);
        if (vertex() == first) return false;
        add(even_odd ? kFanEvenOdd : kFan, first, 0, 0, even_odd ? 1 : kCount);
        return true;
    }
    // One outline that bulges nowhere inwards and doesn't cross itself (a rectangle, a circle,
    // a rounded panel): its fan of triangles covers it once and nothing else, so it needs no
    // counting first. All its corners turn one way, and so do all the fan's triangles.
    static bool plainShape(const raster::Contours& contours) {
        if (contours.size() != 1 || contours[0].size() < 3) return false;
        const auto& c = contours[0];
        const size_t n = c.size();
        const auto cross = [](raster::Point o, raster::Point a, raster::Point b) {
            return (static_cast<double>(a.x) - o.x) * (static_cast<double>(b.y) - o.y) - (static_cast<double>(a.y) - o.y) * (static_cast<double>(b.x) - o.x);
        };
        int way = 0;
        const auto same = [&](double v) {
            if (!std::isfinite(v)) return false;
            if (v == 0) return true;
            const int now = v > 0 ? 1 : -1;
            if (way == 0) way = now;
            return way == now;
        };
        for (size_t i = 0; i < n; ++i)
            if (!same(cross(c[i], c[(i + 1) % n], c[(i + 2) % n]))) return false;
        for (size_t i = 1; i + 1 < n; ++i)
            if (!same(cross(c[0], c[i], c[i + 1]))) return false;
        return way != 0;
    }
    // Such a shape, coloured at once where the clip lets it. False: nothing of it is in the
    // picture.
    Step* plain(const raster::Contours& contours) {
        const auto& c = contours[0];
        float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f;
        for (const raster::Point p : c) x0 = std::min(x0, p.x), y0 = std::min(y0, p.y), x1 = std::max(x1, p.x), y1 = std::max(y1, p.y);
        if (!(x0 < static_cast<float>(width_now)) || !(y0 < static_cast<float>(height_now)) || !(x1 > 0) || !(y1 > 0)) return nullptr;
        const uint32_t first = vertex();
        for (size_t i = 1; i + 1 < c.size(); ++i) point(c[0].x, c[0].y), point(c[i].x, c[i].y), point(c[i + 1].x, c[i + 1].y);
        return &add(kPlain, first, kClipBit, kClipBit, 0);
    }
    // What a fill or a pattern is coloured through: at once, or counted and then covered.
    Step* shape(const Drawing::Op& op) {
        if (plainShape(op.contours)) return plain(op.contours);
        float box[4];
        return count(op.contours, op.even_odd, box) ? &cover(box) : nullptr;
    }
    // A rectangle over what was counted: coloured where the count says inside (and the clip
    // does), the count put back to nothing.
    Step& cover(const float box[4]) {
        const uint32_t first = vertex();
        quad(box[0], box[1], box[2], box[3]);
        return add(kCover, first, kClipBit, 0xFF, kCount);
    }
    static void from(Push& push, const raster::Matrix& to_canvas_inverse) {
        push.m0[0] = to_canvas_inverse.a, push.m0[1] = to_canvas_inverse.c, push.m0[2] = to_canvas_inverse.e;
        push.m1[0] = to_canvas_inverse.b, push.m1[1] = to_canvas_inverse.d, push.m1[2] = to_canvas_inverse.f;
    }
    int pictureOf(const std::shared_ptr<const raster::Raster>& r) {
        for (size_t i = 0; i < kept.size(); ++i) {
            if (kept[i].from.lock() != r) continue;
            if (kept[i].used != draws) held.push_back(r), kept[i].used = draws;
            return static_cast<int>(i);
        }
        held.push_back(r);
        kept.push_back({.from = r, .w = r->width, .h = r->height, .used = draws});
        return static_cast<int>(kept.size() - 1);
    }
    bool fits(const raster::Raster* r) const {
        return r && !r->empty() && r->width <= limits.maxImageDimension2D && r->height <= limits.maxImageDimension2D &&
               r->rgba.size() >= static_cast<size_t>(r->width) * r->height * 4;
    }
    // box: what it lies in (nothing, if nothing of it is in the picture).
    void clipTo(const Drawing::Op& op, float box[4]) {
        if (!count(op.contours, op.even_odd, box)) box[0] = box[1] = box[2] = box[3] = 0;   // (nothing is inside)
        const uint32_t first = vertex();
        quad(0, 0, static_cast<float>(width_now), static_cast<float>(height_now));
        // Inside the clip still where it was and the count says so; the count back to nothing.
        add(kClip, first, kClipBit, 0xFF, 0xFF);
    }

    void plan(const Drawing& d) {
        points.clear();
        steps.clear();
        gradients.clear();
        width_now = d.width(), height_now = d.height();
        targets_wanted = 1;
        struct Clipped {
            const Drawing::Op* op;
            float box[4];
        };
        std::vector<Clipped> clips;
        // A layer is drawn only where it can show: in what the clips there were when it began
        // leave of the layer it is in. (The counts are one picture for all layers: a clip is
        // made, and taken away, only in the part the layer of the moment draws in.)
        struct Layer {
            uint32_t target;
            float opacity;
            uint32_t area[4];
            size_t clips;          // how many there were when it began
            bool unsettled = false;   // clips from before it were taken away in it, or its own were left
        };
        std::vector<Layer> layers;
        const uint32_t whole[4] = {0, 0, width_now, height_now};
        const auto target = [&] { return layers.empty() ? 0u : layers.back().target; };
        const auto toTarget = [&] {
            Step s{.what = Step::What::Target, .target = target()};
            std::copy_n(layers.empty() ? whole : layers.back().area, 4, s.area);
            steps.push_back(s);
        };
        const auto clipAgain = [&] {
            steps.push_back({.what = Step::What::ClearStencil});
            float box[4];
            for (const Clipped& c : clips) clipTo(*c.op, box);
        };
        const auto endLayer = [&] {
            const Layer l = layers.back();
            layers.pop_back();
            toTarget();
            if (l.unsettled || clips.size() != l.clips) {
                clipAgain();
                if (!layers.empty()) layers.back().unsettled = true;
            }
            const uint32_t first = vertex();
            quad(static_cast<float>(l.area[0]), static_cast<float>(l.area[1]), static_cast<float>(l.area[0] + l.area[2]), static_cast<float>(l.area[1] + l.area[3]));
            Step& s = add(kPlain, first, 0, 0, 0);   // (what's in it was clipped as it was drawn)
            s.layer = static_cast<int>(l.target);
            s.push.kind = kLayer;
            s.push.opacity = l.opacity;
        };
        steps.push_back({.what = Step::What::ClearColour});
        steps.push_back({.what = Step::What::ClearStencil});
        for (const Drawing::Op& op : d.ops()) {
            using K = Drawing::Op::Kind;
            switch (op.kind) {
                case K::Fill: {
                    Step* drawn = shape(op);
                    if (!drawn) break;
                    Step& s = *drawn;
                    s.push.opacity = op.paint.opacity;
                    const raster::GradientPaint* g = op.paint.gradient.get();
                    const auto back = g ? g->to_canvas.inverse() : std::nullopt;
                    if (g && back && g->kind != raster::GradientPaint::Kind::Conic) {
                        from(s.push, *back);
                        s.row = static_cast<int>(gradients.size());
                        gradients.push_back(g);
                        if (g->kind == raster::GradientPaint::Kind::Linear) {
                            s.push.kind = kLinear;
                            s.push.g[0] = g->x1, s.push.g[1] = g->y1, s.push.g[2] = g->x2, s.push.g[3] = g->y2;
                        } else {
                            s.push.kind = kRadial;
                            s.push.g[0] = g->cx, s.push.g[1] = g->cy, s.push.g[2] = g->r;
                        }
                    } else {
                        const raster::Color c = g && !g->stops.empty() ? g->stops.front().color : op.paint.color;
                        s.push.color[0] = c.r / 255.0f, s.push.color[1] = c.g / 255.0f, s.push.color[2] = c.b / 255.0f, s.push.color[3] = c.a / 255.0f;
                    }
                    break;
                }
                case K::Pattern: {
                    const auto back = op.matrix.inverse();
                    Step* drawn = fits(op.picture.get()) && back ? shape(op) : nullptr;
                    if (!drawn) break;
                    Step& s = *drawn;
                    from(s.push, *back);
                    s.push.kind = kSideBySide;
                    s.push.g[0] = 1.0f / static_cast<float>(op.picture->width), s.push.g[1] = 1.0f / static_cast<float>(op.picture->height);
                    s.picture = pictureOf(op.picture);
                    break;
                }
                case K::Image: {
                    const auto back = op.matrix.inverse();
                    if (!fits(op.picture.get()) || !back) break;
                    const float w = static_cast<float>(op.picture->width), h = static_cast<float>(op.picture->height);
                    // (A part of it: that part's corners, and in the shader no further than its edge.)
                    const bool part = op.part[2] > 0;
                    const float px0 = part ? static_cast<float>(op.part[0]) : 0, py0 = part ? static_cast<float>(op.part[1]) : 0;
                    const float px1 = part ? std::min(w, px0 + static_cast<float>(op.part[2])) : w, py1 = part ? std::min(h, py0 + static_cast<float>(op.part[3])) : h;
                    if (!(px1 > px0) || !(py1 > py0)) break;
                    const raster::Point a = op.matrix.apply({px0, py0}), b = op.matrix.apply({px1, py0}), c = op.matrix.apply({px1, py1}), e = op.matrix.apply({px0, py1});
                    if (!std::isfinite(a.x + a.y + b.x + b.y + c.x + c.y + e.x + e.y)) break;
                    const uint32_t first = vertex();
                    point(a.x, a.y), point(b.x, b.y), point(c.x, c.y);
                    point(a.x, a.y), point(c.x, c.y), point(e.x, e.y);
                    Step& s = add(kPlain, first, kClipBit, kClipBit, 0);
                    from(s.push, *back);
                    s.push.kind = op.tint ? kTinted : kPicture;
                    if (op.tint) s.push.color[0] = op.tint->r / 255.0f, s.push.color[1] = op.tint->g / 255.0f, s.push.color[2] = op.tint->b / 255.0f, s.push.color[3] = 1;
                    else if (part) s.push.kind = kPart, s.push.color[0] = px0 + 0.5f, s.push.color[1] = py0 + 0.5f, s.push.color[2] = px1 - 0.5f, s.push.color[3] = py1 - 0.5f;
                    s.push.opacity = op.opacity;
                    s.push.g[0] = 1 / w, s.push.g[1] = 1 / h;
                    s.picture = pictureOf(op.picture);
                    break;
                }
                case K::Clip:
                    clips.push_back({&op, {}});
                    clipTo(op, clips.back().box);
                    break;
                case K::Unclip:
                    // A wider clip again: from nothing clipped, the ones that are left.
                    for (uint32_t i = 0; i < op.count && !clips.empty(); ++i) clips.pop_back();
                    for (Layer& l : layers)
                        if (clips.size() < l.clips) l.unsettled = true;
                    clipAgain();
                    break;
                case K::BeginLayer: {
                    Layer l{.target = static_cast<uint32_t>(layers.size() + 1), .opacity = op.opacity, .clips = clips.size()};
                    float x0 = 0, y0 = 0, x1 = static_cast<float>(width_now), y1 = static_cast<float>(height_now);
                    if (!layers.empty()) {
                        const uint32_t* a = layers.back().area;
                        x0 = static_cast<float>(a[0]), y0 = static_cast<float>(a[1]), x1 = static_cast<float>(a[0] + a[2]), y1 = static_cast<float>(a[1] + a[3]);
                    }
                    for (const Clipped& c : clips) x0 = std::max(x0, c.box[0]), y0 = std::max(y0, c.box[1]), x1 = std::min(x1, c.box[2]), y1 = std::min(y1, c.box[3]);
                    // (Nothing of it can show: a pixel of it, as a pass must be of something.)
                    if (!(x0 < x1) || !(y0 < y1)) x1 = (x0 = std::min(x0, static_cast<float>(width_now) - 1)) + 1, y1 = (y0 = std::min(y0, static_cast<float>(height_now) - 1)) + 1;
                    l.area[0] = static_cast<uint32_t>(x0), l.area[1] = static_cast<uint32_t>(y0);
                    l.area[2] = static_cast<uint32_t>(x1) - l.area[0], l.area[3] = static_cast<uint32_t>(y1) - l.area[1];
                    layers.push_back(l);
                    targets_wanted = std::max<uint32_t>(targets_wanted, static_cast<uint32_t>(layers.size() + 1));
                    toTarget();
                    steps.push_back({.what = Step::What::ClearColour});
                    break;
                }
                case K::EndLayer:
                    if (!layers.empty()) endLayer();
                    break;
                case K::Clear: steps.push_back({.what = Step::What::ClearColour}); break;
            }
        }
        while (!layers.empty()) endLayer();
    }

    // ── on the device ────────────────────────────────────────────────────────

    void move(VkImage image, VkImageAspectFlags aspect, VkImageLayout was, VkImageLayout to) {
        const auto access = [](VkImageLayout l) -> VkAccessFlags {
            switch (l) {
                case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL: return VK_ACCESS_TRANSFER_WRITE_BIT;
                case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL: return VK_ACCESS_TRANSFER_READ_BIT;
                case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL: return VK_ACCESS_SHADER_READ_BIT;
                case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL: return VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
                case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL: return VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
                default: return 0;
            }
        };
        const VkImageMemoryBarrier b{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = access(was), .dstAccessMask = access(to), .oldLayout = was, .newLayout = to,
                                     .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = image,
                                     .subresourceRange = {aspect, 0, 1, 0, 1}};
        vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    }

    VkDescriptorSet setFor(VkImageView view) {
        const auto [it, fresh] = sets.try_emplace(view);
        if (!fresh) return it->second;
        const VkDescriptorSetAllocateInfo ai{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = sets_pool, .descriptorSetCount = 1, .pSetLayouts = &set_layout};
        check(vkAllocateDescriptorSets(device, &ai, &it->second), "Making a set");
        const VkDescriptorImageInfo ii{clamp, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        const VkWriteDescriptorSet w{.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = it->second, .dstBinding = 0, .descriptorCount = 1,
                                     .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii};
        vkUpdateDescriptorSets(device, 1, &w, 0, nullptr);
        return it->second;
    }

    void send(const Image& to, uint32_t w, uint32_t h, VkDeviceSize at) {
        move(to.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        const VkBufferImageCopy copy{.bufferOffset = at, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {w, h, 1}};
        vkCmdCopyBufferToImage(commands, staging.buffer, to.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
        move(to.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }

    // Until the device has done what it was sent last.
    void settle() {
        if (!sending) return;
        const auto from = std::chrono::steady_clock::now();
        check(vkWaitForFences(device, 1, &fence, VK_TRUE, 10'000'000'000ull), "Waiting for the drawing");
        waited_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count();
        sending = false;
        dropSent();
    }

    // Into `into` if there is one, as it is (premultiplied); or to be read back from `back`.
    // It's sent when this returns; settle() waits until it's drawn.
    void render(const Drawing& d, Theirs* into, const std::function<void()>& before = {}) {
        const uint32_t w = d.width(), h = d.height();
        if (into && (into->w != w || into->h != h)) throw Failure{"The drawing is of another size than the picture it's for"};
        if (!w || !h) throw Failure{"A drawing of no size"};
        if (w > limits.maxImageDimension2D || h > limits.maxImageDimension2D) throw Failure{"The drawing is larger than the graphics device draws"};
        // The drawing before may still be on the device: what's its own there (its commands,
        // its points, the pictures it shows) stays as it is until settle(). plan() only works
        // in this program's memory, so most of the work is done by then.
        tidyKept();
        ++draws;
        held.clear();
        plan(d);
        settle();
        size(w, h);

        // The gradients' colours, a row each; and the pictures, premultiplied (so that what's
        // between a pixel that's there and one that isn't is not darkened).
        const uint32_t rows = std::max<uint32_t>(static_cast<uint32_t>(gradients.size()), 1);
        if (rows > limits.maxImageDimension2D) throw Failure{"More gradients than the graphics device takes at once"};
        VkDeviceSize bytes = static_cast<VkDeviceSize>(rows) * kRamp * 4;
        for (Kept& k : kept)
            if (k.fresh) k.at = bytes, bytes += static_cast<VkDeviceSize>(k.w) * k.h * 4;
        room(staging, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
        auto* to = static_cast<uint8_t*>(staging.bytes);
        std::memset(to, 0, static_cast<size_t>(rows) * kRamp * 4);
        for (size_t r = 0; r < gradients.size(); ++r) {
            const raster::GradientPaint& g = *gradients[r];
            for (uint32_t i = 0; i < kRamp; ++i) {
                const float t = static_cast<float>(i) / (kRamp - 1);
                const raster::Color c = g.kind == raster::GradientPaint::Kind::Linear ? g.at({g.x1 + (g.x2 - g.x1) * t, g.y1 + (g.y2 - g.y1) * t}) : g.at({g.cx + g.r * t, g.cy});
                uint8_t* px = to + (r * kRamp + i) * 4;
                px[0] = c.r, px[1] = c.g, px[2] = c.b, px[3] = c.a;
            }
        }
        for (const Kept& s : kept) {
            if (!s.fresh) continue;
            const std::shared_ptr<const raster::Raster> from = s.from.lock();   // held: it's there
            const uint8_t* in = from->rgba.data();
            uint8_t* px = to + s.at;
            for (size_t i = 0, n = static_cast<size_t>(s.w) * s.h; i < n; ++i, in += 4, px += 4) {
                const uint32_t a = in[3];
                px[0] = static_cast<uint8_t>((in[0] * a + 127) / 255), px[1] = static_cast<uint8_t>((in[1] * a + 127) / 255);
                px[2] = static_cast<uint8_t>((in[2] * a + 127) / 255), px[3] = static_cast<uint8_t>(a);
            }
        }
        constexpr VkImageUsageFlags shown = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        make(ramp, kRamp, rows, VK_FORMAT_R8G8B8A8_UNORM, VK_SAMPLE_COUNT_1_BIT, shown, VK_IMAGE_ASPECT_COLOR_BIT);
        for (Kept& k : kept)
            if (k.fresh) make(k.image, k.w, k.h, VK_FORMAT_R8G8B8A8_UNORM, VK_SAMPLE_COUNT_1_BIT, shown, VK_IMAGE_ASPECT_COLOR_BIT);

        room(vertices, std::max<size_t>(points.size(), 2) * sizeof(float), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
        if (!points.empty()) std::memcpy(vertices.bytes, points.data(), points.size() * sizeof(float));
        if (into) frame(*into);
        else room(back, static_cast<VkDeviceSize>(w) * h * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT);

        const uint32_t sets_wanted = static_cast<uint32_t>(kept.size() + 1 + targets.size());
        if (sets_wanted > sets_room) {
            vkDestroyDescriptorPool(device, sets_pool, nullptr);
            sets_pool = VK_NULL_HANDLE, sets_room = 0;
            const VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, sets_wanted * 2};
            const VkDescriptorPoolCreateInfo pi{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = sets_wanted * 2, .poolSizeCount = 1, .pPoolSizes = &ps};
            check(vkCreateDescriptorPool(device, &pi, nullptr, &sets_pool), "Making a pool of sets");
            sets_room = sets_wanted * 2;
        } else {
            check(vkResetDescriptorPool(device, sets_pool, 0), "Emptying the pool of sets");
        }

        check(vkResetCommandBuffer(commands, 0), "Starting over");
        const VkCommandBufferBeginInfo bi{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
        check(vkBeginCommandBuffer(commands, &bi), "Starting to draw");
        send(ramp, kRamp, rows, 0);
        for (const Kept& k : kept)
            if (k.fresh) send(k.image, k.w, k.h, k.at);
        if (stencil_fresh) move(stencil.image, stencil_aspect, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
        stencil_fresh = false;
        for (Target& t : targets) {
            if (t.fresh) move(t.many.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
            t.fresh = false;
        }

        // What the device was last told, in this pass: it isn't told again what hasn't changed
        // (most shapes that follow one another differ in little).
        int pipe = -1, ref = -1, compare = -1, write = -1;
        VkDescriptorSet set = VK_NULL_HANDLE;
        Push told;
        bool pushed = false;
        const VkRect2D all{{0, 0}, {w, h}};
        // What of the target is drawn in: no more is cleared, drawn or smoothed (a layer's is
        // only where it can show).
        VkClearRect everywhere{all, 0, 1};
        const auto begin = [&](uint32_t which, const VkRect2D& area) {
            const VkRenderPassBeginInfo ri{.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = pass, .framebuffer = into && which == 0 ? into->framebuffer : targets[which].framebuffer, .renderArea = area};
            vkCmdBeginRenderPass(commands, &ri, VK_SUBPASS_CONTENTS_INLINE);
            const VkViewport vp{0, 0, static_cast<float>(w), static_cast<float>(h), 0, 1};
            vkCmdSetViewport(commands, 0, 1, &vp);
            vkCmdSetScissor(commands, 0, 1, &area);
            everywhere.rect = area;
            const VkDeviceSize zero = 0;
            vkCmdBindVertexBuffers(commands, 0, 1, &vertices.buffer, &zero);
            pipe = -1, set = VK_NULL_HANDLE;
            ref = compare = write = -1, pushed = false;
        };
        // Theirs is ours while we draw (what it showed is drawn over, all of it).
        VkImageMemoryBarrier theirs{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                                    .oldLayout = VK_IMAGE_LAYOUT_GENERAL, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL, .dstQueueFamilyIndex = family,
                                    .image = into ? into->image.image : VK_NULL_HANDLE, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        if (into) vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, nullptr, 0, nullptr, 1, &theirs);
        begin(0, all);
        for (const Step& s : steps) switch (s.what) {
                case Step::What::Target:
                    vkCmdEndRenderPass(commands);
                    begin(s.target, VkRect2D{{static_cast<int32_t>(s.area[0]), static_cast<int32_t>(s.area[1])}, {s.area[2], s.area[3]}});
                    break;
                case Step::What::ClearColour: {
                    const VkClearAttachment c{.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .colorAttachment = 0};
                    vkCmdClearAttachments(commands, 1, &c, 1, &everywhere);
                    break;
                }
                case Step::What::ClearStencil: {
                    VkClearAttachment c{.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT};
                    c.clearValue.depthStencil = {0, kClipBit};
                    vkCmdClearAttachments(commands, 1, &c, 1, &everywhere);
                    break;
                }
                case Step::What::Draw: {
                    if (pipe != s.pipe) vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipes[pipe = s.pipe]);
                    if (ref != s.ref) vkCmdSetStencilReference(commands, VK_STENCIL_FACE_FRONT_AND_BACK, static_cast<uint32_t>(ref = s.ref));
                    if (compare != s.compare) vkCmdSetStencilCompareMask(commands, VK_STENCIL_FACE_FRONT_AND_BACK, static_cast<uint32_t>(compare = s.compare));
                    if (write != s.write) vkCmdSetStencilWriteMask(commands, VK_STENCIL_FACE_FRONT_AND_BACK, static_cast<uint32_t>(write = s.write));
                    const VkImageView view = s.layer >= 0 ? targets[static_cast<size_t>(s.layer)].flat.view : s.picture >= 0 ? kept[static_cast<size_t>(s.picture)].image.view : ramp.view;
                    if (const VkDescriptorSet wanted = setFor(view); wanted != set)
                        vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &(set = wanted), 0, nullptr);
                    Push push = s.push;
                    if (s.row >= 0) push.m0[3] = (static_cast<float>(s.row) + 0.5f) / static_cast<float>(rows);
                    if (!pushed || std::memcmp(&told, &push, sizeof(Push)) != 0) {
                        vkCmdPushConstants(commands, layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Push), &push);
                        told = push, pushed = true;
                    }
                    vkCmdDraw(commands, s.count, 1, s.first, 0);
                    break;
                }
            }
        vkCmdEndRenderPass(commands);
        // (A layer still open would have left us in its pass: plan() closes them all.)
        if (into) {   // and theirs again, as they gave it
            theirs.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, theirs.dstAccessMask = 0;
            theirs.oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            std::swap(theirs.srcQueueFamilyIndex, theirs.dstQueueFamilyIndex);
            vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0, nullptr, 1, &theirs);
        } else {
            move(targets[0].flat.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            const VkBufferImageCopy copy{.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {w, h, 1}};
            vkCmdCopyImageToBuffer(commands, targets[0].flat.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, back.buffer, 1, &copy);
        }
        check(vkEndCommandBuffer(commands), "Ending the drawing");
        check(vkResetFences(device, 1, &fence), "Getting ready");
        const VkSubmitInfo si{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &commands};
        if (before) before();
        check(vkQueueSubmit(queue, 1, &si, fence), "Sending the drawing");
        sending = true;
        for (Kept& k : kept)
            if (k.fresh) k.fresh = false, ++pictures_sent;
        held.clear();   // (their pixels are in `staging`)
    }
    // After a failure: whatever was half done, nothing of it is used again.
    void giveUp() noexcept {
        vkDeviceWaitIdle(device);
        sending = false;
        held.clear();
        dropSent();
        dropKept();
    }

    void draw(const Drawing& d, raster::Raster& out) {
        render(d, nullptr);
        settle();
        tidyKept();
        const uint32_t w = d.width(), h = d.height();

        // Straight again, as a Raster is.
        raster::Raster made;
        made.width = w, made.height = h;
        made.rgba.resize(static_cast<size_t>(w) * h * 4);
        const auto* in = static_cast<const uint8_t*>(back.bytes);
        uint8_t* px = made.rgba.data();
        for (size_t i = 0, n = static_cast<size_t>(w) * h; i < n; ++i, in += 4, px += 4) {
            const uint32_t a = in[3];
            if (a == 255) {
                px[0] = in[0], px[1] = in[1], px[2] = in[2], px[3] = 255;
            } else if (a == 0) {
                px[0] = px[1] = px[2] = px[3] = 0;
            } else {
                for (int c = 0; c < 3; ++c) px[c] = static_cast<uint8_t>(std::min<uint32_t>((in[c] * 255u + a / 2) / a, 255));
                px[3] = static_cast<uint8_t>(a);
            }
        }
        out = std::move(made);
    }
};

class GpuRenderer::Surface {
public:
    Surface(std::shared_ptr<Impl> of, Theirs t) : of_(std::move(of)), theirs(t) {}
    ~Surface() { of_->drop(theirs); }
    Surface(const Surface&) = delete;
    Surface& operator=(const Surface&) = delete;
    [[nodiscard]] bool isOf(const Impl* i) const noexcept { return of_.get() == i; }

private:
    std::shared_ptr<Impl> of_;

public:
    Theirs theirs;
};

GpuRenderer::GpuRenderer(std::shared_ptr<Impl> impl) : impl_(std::move(impl)) {}
GpuRenderer::~GpuRenderer() = default;

std::expected<std::unique_ptr<GpuRenderer>, std::string> GpuRenderer::create(const Options& options) {
    auto impl = std::make_shared<Impl>();
    impl->options = options;
    try {
        impl->open();
    } catch (const Failure& f) {
        return std::unexpected(f.what);
    } catch (const std::bad_alloc&) {
        return std::unexpected(std::string{"Out of memory"});
    }
    std::unique_ptr<GpuRenderer> made(new GpuRenderer(std::move(impl)));
    // Tried before it's trusted: a driver may take every call and draw nothing (one that
    // doesn't bring the samples together, say). A square on nothing, and both looked at.
    Drawing trial(16, 16);
    Drawing::Op square{.kind = Drawing::Op::Kind::Fill};
    square.contours = {{{4, 4}, {12, 4}, {12, 12}, {4, 12}}};
    square.paint.color = {255, 0, 0, 255};
    trial.ops_.push_back(std::move(square));
    raster::Raster seen;
    if (!made->draw(trial, seen)) return std::unexpected(made->problem());
    const uint8_t* in = &seen.rgba[(8 * 16 + 8) * 4];
    const uint8_t* out = &seen.rgba[(1 * 16 + 1) * 4];
    if (in[0] < 250 || in[1] > 5 || in[2] > 5 || in[3] < 250 || out[3] > 5)
        return std::unexpected(std::string{"This graphics device doesn't draw as it should: the processor will"});
    return made;
}

bool GpuRenderer::draw(const Drawing& drawing, raster::Raster& out) {
    try {
        impl_->draw(drawing, out);
        impl_->problem.clear();
        return true;
    } catch (const Failure& f) {
        impl_->problem = f.what;
    } catch (const std::bad_alloc&) {
        impl_->problem = "Out of memory";
    }
    impl_->giveUp();
    return false;
}

std::shared_ptr<GpuRenderer::Surface> GpuRenderer::open(const SharedMemory& memory) {
    Theirs t;
    try {
        impl_->import(memory, t);
        auto made = std::make_shared<Surface>(impl_, t);
        ::close(memory.fd);
        impl_->problem.clear();
        return made;
    } catch (const Failure& f) {
        impl_->problem = f.what;
    } catch (const std::bad_alloc&) {
        impl_->drop(t);
        impl_->problem = "Out of memory";
    }
    return nullptr;
}

bool GpuRenderer::draw(const Drawing& drawing, Surface& surface) { return start(drawing, surface) && finish(); }

bool GpuRenderer::finish() {
    try {
        impl_->settle();
        impl_->tidyKept();
        impl_->problem.clear();
        return true;
    } catch (const Failure& f) {
        impl_->problem = f.what;
    }
    impl_->giveUp();
    return false;
}

bool GpuRenderer::start(const Drawing& drawing, Surface& surface, const std::function<void()>& before) {
    try {
        if (!surface.isOf(impl_.get())) throw Failure{"That surface is another renderer's"};
        impl_->render(drawing, &surface.theirs, before);
        impl_->problem.clear();
        return true;
    } catch (const Failure& f) {
        impl_->problem = f.what;
    } catch (const std::bad_alloc&) {
        impl_->problem = "Out of memory";
    }
    impl_->giveUp();
    return false;
}

const std::string& GpuRenderer::problem() const noexcept { return impl_->problem; }
const std::string& GpuRenderer::deviceName() const noexcept { return impl_->name; }
bool GpuRenderer::onCpu() const noexcept { return impl_->cpu; }
int GpuRenderer::samples() const noexcept { return static_cast<int>(impl_->samples); }
uint64_t GpuRenderer::picturesSent() const noexcept { return impl_->pictures_sent; }
double GpuRenderer::waitedMs() const noexcept { return impl_->waited_ms; }

std::unique_ptr<Renderer> bestRenderer() {
    if (auto card = GpuRenderer::create(); card && !(*card)->onCpu()) return std::move(*card);
    return std::make_unique<CpuRenderer>();
}

}  // namespace fbx::x2d
