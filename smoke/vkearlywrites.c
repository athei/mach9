/*
 * vkearlywrites <libvulkan.1.dylib>: check what a fragment shader with
 * early_fragment_tests writes to images and texel buffers, on targets with 1,
 * 2, 4 and 8 samples. Metal drops every texture write of such a function if the
 * target has more than one sample (#635). Each draw is a triangle whose shader
 * writes the texel of its pixel in an R32_UINT, an R32G32_UINT and an
 * R8G8B8A8_UNORM image and in a texel buffer. It loads the texel of a second
 * R32_UINT image before and after it writes it, and stores what it loaded and a
 * count of its runs in a storage buffer, which Metal does not drop:
 *
 *   no depth buffer
 *   test off       with a depth buffer, but no test
 *   test           a depth test that the right half of the target fails
 *   discard        half of the pixels are discarded. An occlusion query has to
 *                  count the samples of all of them, as early tests come first
 *
 * Each texel has to hold its value where the shader ran, and 0 elsewhere. The
 * shader has to load 0 before its write and the value after it, and to run once
 * for a pixel. The shader also writes outside of its views, which must change
 * nothing: past the width and the height of an image and of a view of mip 1,
 * past the layers of a view of the middle two of four, past the elements of a
 * view of half of a buffer, and to null descriptors.
 *
 * With more than one sample KosmicKrisp still loses the writes to
 * the R32G32_UINT and R8G8B8A8_UNORM images in the last two cases: Metal has no
 * atomic store for them. Those are not checked.
 *
 * Prints a line per draw. Exits with 2 when a draw cannot run (a missing
 * feature, a failed setup, submit or wait) or the watchdog fires, else with 1
 * when a draw has a wrong result, 0 otherwise. Build it against the Vulkan
 * headers (-I) the loader was built with.
 */
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <dlfcn.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "vkearlywrites-discards.frag.h"
#include "vkearlywrites.frag.h"
#include "vkearlywrites.vert.h"

#define SIDE 64u /* as in vkearlywrites.frag */
#define PIXELS (SIDE * SIDE)
#define LAYERS 4u /* of the image of which the shader has a view of a part */
#define PART_LAYER 1u
#define PART_LAYERS 2u /* as in vkearlywrites.frag */
#define MIN_RUNS 500u
#define WAIT_NS 3000000000ull
#define WATCHDOG_SECONDS 15

enum { NO_DEPTH, TEST_OFF, TEST, DISCARD, CASES };
enum { TEXELS, PAIRS, COLORS, AGAIN, PART, IMAGES };
enum { ELEMENTS = IMAGES, RUNS, NO_IMAGE, NO_ELEMENTS, BINDINGS };

static const char *const case_names[CASES] = { "no depth buffer", "test off", "test", "discard" };
static const VkFormat formats[IMAGES] = { VK_FORMAT_R32_UINT, VK_FORMAT_R32G32_UINT,
                                          VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R32_UINT,
                                          VK_FORMAT_R32_UINT };

#define FUNCS(X)                                                                                   \
    X(vkEnumeratePhysicalDevices)                                                                  \
    X(vkGetPhysicalDeviceProperties)                                                               \
    X(vkGetPhysicalDeviceFeatures2)                                                                \
    X(vkGetPhysicalDeviceMemoryProperties)                                                         \
    X(vkGetPhysicalDeviceQueueFamilyProperties)                                                    \
    X(vkCreateDevice)                                                                              \
    X(vkDestroyDevice)                                                                             \
    X(vkGetDeviceQueue)                                                                            \
    X(vkCreateBuffer)                                                                              \
    X(vkGetBufferMemoryRequirements)                                                               \
    X(vkBindBufferMemory)                                                                          \
    X(vkCreateBufferView)                                                                          \
    X(vkAllocateMemory)                                                                            \
    X(vkMapMemory)                                                                                 \
    X(vkCreateImage)                                                                               \
    X(vkGetImageMemoryRequirements)                                                                \
    X(vkBindImageMemory)                                                                           \
    X(vkCreateImageView)                                                                           \
    X(vkCreateQueryPool)                                                                           \
    X(vkGetQueryPoolResults)                                                                       \
    X(vkCreateShaderModule)                                                                        \
    X(vkCreateDescriptorSetLayout)                                                                 \
    X(vkCreatePipelineLayout)                                                                      \
    X(vkCreateGraphicsPipelines)                                                                   \
    X(vkCreateDescriptorPool)                                                                      \
    X(vkAllocateDescriptorSets)                                                                    \
    X(vkUpdateDescriptorSets)                                                                      \
    X(vkCreateCommandPool)                                                                         \
    X(vkAllocateCommandBuffers)                                                                    \
    X(vkBeginCommandBuffer)                                                                        \
    X(vkEndCommandBuffer)                                                                          \
    X(vkCreateFence)                                                                               \
    X(vkResetFences)                                                                               \
    X(vkWaitForFences)                                                                             \
    X(vkQueueSubmit)                                                                               \
    X(vkCmdBeginQuery)                                                                             \
    X(vkCmdBeginRendering)                                                                         \
    X(vkCmdBindDescriptorSets)                                                                     \
    X(vkCmdBindPipeline)                                                                           \
    X(vkCmdClearAttachments)                                                                       \
    X(vkCmdClearColorImage)                                                                        \
    X(vkCmdCopyImageToBuffer)                                                                      \
    X(vkCmdDraw)                                                                                   \
    X(vkCmdEndQuery)                                                                               \
    X(vkCmdEndRendering)                                                                           \
    X(vkCmdPipelineBarrier)                                                                        \
    X(vkCmdResetQueryPool)

#define DECLARE(name) static PFN_##name name;
FUNCS(DECLARE)
#undef DECLARE

/* What a draw leaves: the shader's two buffers and copies of its images. */
struct results
{
    uint32_t runs[PIXELS], loaded[PIXELS];
    uint32_t elements[PIXELS], behind[PIXELS]; /* the view, and what is behind it */
    uint32_t texels[PIXELS], pairs[PIXELS][2], colors[PIXELS], again[PIXELS];
    /* the two mips of the image of which the shader has a view of a part */
    uint32_t mip0[LAYERS][4 * PIXELS], part[LAYERS][PIXELS];
};

struct image
{
    VkImage image;
    VkImageView view;
};

static VkInstance instance;
static VkPhysicalDevice physical;
static VkDevice device;
static VkQueue queue;
static uint32_t queue_family;
static VkSampleCountFlags sample_counts;
static struct image images[IMAGES];
static VkBuffer buffer;
static VkBufferView elements;
static struct results *results;
static VkQueryPool queries;
static VkPipelineLayout pipeline_layout;
static VkShaderModule vert, frag, frag_discards;
static VkDescriptorSet set;
static VkCommandBuffer cmd;
static VkFence fence;

static bool ok(VkResult result, const char *what)
{
    if (result == VK_SUCCESS) return true;
    printf("vkearlywrites: %s failed: %d\n", what, (int)result);
    return false;
}

static void watchdog(int sig)
{
    static const char message[] = "vkearlywrites: no result within the watchdog's limit\n";

    (void)sig;
    (void)write(STDOUT_FILENO, message, sizeof(message) - 1);
    _exit(2);
}

static bool create_device(void)
{
    float priority = 1.0f;
    static const char *const extension = VK_EXT_ROBUSTNESS_2_EXTENSION_NAME;
    VkPhysicalDeviceRobustness2FeaturesEXT has_robust = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT
    };
    VkPhysicalDeviceVulkan13Features has13 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, .pNext = &has_robust
    };
    VkPhysicalDeviceFeatures2 has = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
                                      .pNext = &has13 };
    /* what vkd3d-proton turns on, too */
    VkPhysicalDeviceRobustness2FeaturesEXT use_robust = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT,
        .robustBufferAccess2 = VK_TRUE,
        .robustImageAccess2 = VK_TRUE,
        .nullDescriptor = VK_TRUE
    };
    VkPhysicalDeviceVulkan13Features use13 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
        .pNext = &use_robust,
        .dynamicRendering = VK_TRUE
    };
    VkPhysicalDeviceFeatures2 use = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
        .pNext = &use13,
        .features = { .robustBufferAccess = VK_TRUE,
                      .occlusionQueryPrecise = VK_TRUE,
                      .fragmentStoresAndAtomics = VK_TRUE,
                      .shaderStorageImageWriteWithoutFormat = VK_TRUE }
    };
    VkDeviceQueueCreateInfo queue_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                           .queueCount = 1,
                                           .pQueuePriorities = &priority };
    VkDeviceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                .pNext = &use,
                                .queueCreateInfoCount = 1,
                                .pQueueCreateInfos = &queue_info,
                                .enabledExtensionCount = 1,
                                .ppEnabledExtensionNames = &extension };
    VkPhysicalDeviceProperties props;
    VkQueueFamilyProperties families[16];
    uint32_t count = 1;
    VkResult res;

    res = vkEnumeratePhysicalDevices(instance, &count, &physical);
    if ((res != VK_SUCCESS && res != VK_INCOMPLETE) || !count)
    {
        printf("vkearlywrites: no Vulkan device, result %d\n", (int)res);
        return false;
    }
    vkGetPhysicalDeviceProperties(physical, &props);
    printf("vkearlywrites: device %s, driverVersion %#x\n", props.deviceName, props.driverVersion);
    sample_counts = props.limits.framebufferColorSampleCounts & props.limits.framebufferDepthSampleCounts;
    vkGetPhysicalDeviceFeatures2(physical, &has);
    if (!has.features.occlusionQueryPrecise || !has.features.fragmentStoresAndAtomics ||
        !has.features.shaderStorageImageWriteWithoutFormat || !has13.dynamicRendering ||
        !has_robust.robustBufferAccess2 || !has_robust.robustImageAccess2 ||
        !has_robust.nullDescriptor ||
        !(sample_counts & VK_SAMPLE_COUNT_4_BIT))
    {
        printf("vkearlywrites: a feature the draws need is missing\n");
        return false;
    }
    count = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    while (queue_family < count && !(families[queue_family].queueFlags & VK_QUEUE_GRAPHICS_BIT))
        queue_family++;
    if (queue_family == count)
    {
        printf("vkearlywrites: no queue family with graphics\n");
        return false;
    }
    queue_info.queueFamilyIndex = queue_family;
    if (!ok(vkCreateDevice(physical, &info, NULL, &device), "vkCreateDevice")) return false;
    vkGetDeviceQueue(device, queue_family, 0, &queue);
    return true;
}

/* The buffer of the results, mapped, and the view of its elements. Like all
 * else they are left to the end of the process. */
static bool create_results(void)
{
    const VkMemoryPropertyFlags flags =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    VkBufferCreateInfo info = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                .size = sizeof(*results),
                                .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                         VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT |
                                         VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                .sharingMode = VK_SHARING_MODE_EXCLUSIVE };
    VkBufferViewCreateInfo view_info = { .sType = VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO,
                                         .format = VK_FORMAT_R32_UINT,
                                         .offset = offsetof(struct results, elements),
                                         .range = sizeof(results->elements) };
    VkMemoryAllocateInfo alloc = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    VkPhysicalDeviceMemoryProperties types;
    VkMemoryRequirements req;
    VkDeviceMemory memory;
    uint32_t i = 0;

    if (!ok(vkCreateBuffer(device, &info, NULL, &buffer), "vkCreateBuffer")) return false;
    vkGetBufferMemoryRequirements(device, buffer, &req);
    vkGetPhysicalDeviceMemoryProperties(physical, &types);
    while (i < types.memoryTypeCount && (!(req.memoryTypeBits & (1u << i)) ||
                                         (types.memoryTypes[i].propertyFlags & flags) != flags))
        i++;
    if (i == types.memoryTypeCount)
    {
        printf("vkearlywrites: no host-visible coherent memory type in %#x\n", req.memoryTypeBits);
        return false;
    }
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = i;
    view_info.buffer = buffer;
    return ok(vkAllocateMemory(device, &alloc, NULL, &memory), "vkAllocateMemory") &&
           ok(vkBindBufferMemory(device, buffer, memory, 0), "vkBindBufferMemory") &&
           ok(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, (void **)&results), "vkMapMemory") &&
           ok(vkCreateBufferView(device, &view_info, NULL, &elements), "vkCreateBufferView");
}

/* An image and its view: of all of it, or with <part> of mip 1 and the middle
 * layers. */
static bool create_image(struct image *image, VkFormat format, VkSampleCountFlagBits samples,
                         VkImageUsageFlags usage, bool part)
{
    /* vkd3d-proton makes the images of unordered access views so */
    const VkImageCreateFlags flags =
        usage & VK_IMAGE_USAGE_STORAGE_BIT ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT : 0;
    VkImageCreateInfo info = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                               .flags = flags,
                               .imageType = VK_IMAGE_TYPE_2D,
                               .format = format,
                               .extent = { part ? 2 * SIDE : SIDE, part ? 2 * SIDE : SIDE, 1 },
                               .mipLevels = part ? 2 : 1,
                               .arrayLayers = part ? LAYERS : 1,
                               .samples = samples,
                               .usage = usage };
    VkMemoryAllocateInfo alloc = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    VkImageViewCreateInfo view_info = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .viewType = part ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D,
        .format = format,
        .subresourceRange = { format == VK_FORMAT_D32_SFLOAT ? VK_IMAGE_ASPECT_DEPTH_BIT
                                                             : VK_IMAGE_ASPECT_COLOR_BIT,
                              part ? 1 : 0, 1, part ? PART_LAYER : 0, part ? PART_LAYERS : 1 }
    };
    VkMemoryRequirements req;
    VkDeviceMemory memory;

    if (!ok(vkCreateImage(device, &info, NULL, &image->image), "vkCreateImage")) return false;
    vkGetImageMemoryRequirements(device, image->image, &req);
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = (uint32_t)__builtin_ctz(req.memoryTypeBits);
    view_info.image = image->image;
    return ok(vkAllocateMemory(device, &alloc, NULL, &memory), "vkAllocateMemory") &&
           ok(vkBindImageMemory(device, image->image, memory, 0), "vkBindImageMemory") &&
           ok(vkCreateImageView(device, &view_info, NULL, &image->view), "vkCreateImageView");
}

/* The set with the images, the elements, the runs and the null descriptors. */
static bool create_set(void)
{
    const VkDescriptorBufferInfo buffer_info = { buffer, 0,
                                                 offsetof(struct results, elements) };
    const VkBufferView no_elements = VK_NULL_HANDLE;
    VkDescriptorImageInfo image_infos[BINDINGS];
    VkDescriptorSetLayoutBinding bindings[BINDINGS];
    VkWriteDescriptorSet writes[BINDINGS];
    VkDescriptorSetLayoutCreateInfo set_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = BINDINGS,
        .pBindings = bindings
    };
    VkDescriptorSetLayout set_layout;
    VkPipelineLayoutCreateInfo layout_info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                               .setLayoutCount = 1,
                                               .pSetLayouts = &set_layout };
    VkDescriptorPoolSize pool_sizes[] = { { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, IMAGES + 1 },
                                          { VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, 2 },
                                          { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 } };
    VkDescriptorPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                             .maxSets = 1,
                                             .poolSizeCount = 3,
                                             .pPoolSizes = pool_sizes };
    VkDescriptorSetAllocateInfo set_alloc = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                              .descriptorSetCount = 1,
                                              .pSetLayouts = &set_layout };
    VkDescriptorPool pool;
    uint32_t i;

    for (i = 0; i < BINDINGS; i++)
    {
        const VkDescriptorType type =
            i == RUNS                             ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER
            : i == ELEMENTS || i == NO_ELEMENTS ? VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER
                                                  : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;

        image_infos[i] = (VkDescriptorImageInfo){ .imageView = i < IMAGES ? images[i].view
                                                                          : VK_NULL_HANDLE,
                                                  .imageLayout = VK_IMAGE_LAYOUT_GENERAL };
        bindings[i] =
            (VkDescriptorSetLayoutBinding){ i, type, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL };
        writes[i] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                            .dstBinding = i,
                                            .descriptorCount = 1,
                                            .descriptorType = type,
                                            .pImageInfo = &image_infos[i],
                                            .pTexelBufferView =
                                                i == ELEMENTS ? &elements : &no_elements,
                                            .pBufferInfo = &buffer_info };
    }
    if (!ok(vkCreateDescriptorSetLayout(device, &set_info, NULL, &set_layout),
            "vkCreateDescriptorSetLayout") ||
        !ok(vkCreatePipelineLayout(device, &layout_info, NULL, &pipeline_layout),
            "vkCreatePipelineLayout") ||
        !ok(vkCreateDescriptorPool(device, &pool_info, NULL, &pool), "vkCreateDescriptorPool"))
        return false;
    set_alloc.descriptorPool = pool;
    if (!ok(vkAllocateDescriptorSets(device, &set_alloc, &set), "vkAllocateDescriptorSets"))
        return false;
    for (i = 0; i < BINDINGS; i++) writes[i].dstSet = set;
    vkUpdateDescriptorSets(device, BINDINGS, writes, 0, NULL);
    return true;
}

static bool create_module(const uint32_t *code, size_t size, VkShaderModule *module)
{
    VkShaderModuleCreateInfo info = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                      .codeSize = size,
                                      .pCode = code };

    return ok(vkCreateShaderModule(device, &info, NULL, module), "vkCreateShaderModule");
}

static bool create_pipeline(uint32_t kind, VkSampleCountFlagBits samples, VkPipeline *pipeline)
{
    const VkFormat format = VK_FORMAT_R32_UINT;
    const VkViewport viewport = { 0.0f, 0.0f, SIDE, SIDE, 0.0f, 1.0f };
    const VkRect2D scissor = { { 0, 0 }, { SIDE, SIDE } };
    const VkPipelineShaderStageCreateInfo stages[2] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_VERTEX_BIT,
          .module = vert,
          .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
          .module = kind == DISCARD ? frag_discards : frag,
          .pName = "main" }
    };
    const VkPipelineVertexInputStateCreateInfo input = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO
    };
    const VkPipelineInputAssemblyStateCreateInfo assembly = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST
    };
    const VkPipelineViewportStateCreateInfo viewports = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1,
        .pViewports = &viewport,
        .scissorCount = 1,
        .pScissors = &scissor
    };
    const VkPipelineRasterizationStateCreateInfo raster = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .lineWidth = 1.0f
    };
    const VkPipelineMultisampleStateCreateInfo multisample = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = samples
    };
    const VkPipelineDepthStencilStateCreateInfo depth = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
        .depthTestEnable = kind == TEST,
        .depthCompareOp = VK_COMPARE_OP_LESS
    };
    const VkPipelineColorBlendAttachmentState mask = { .colorWriteMask = VK_COLOR_COMPONENT_R_BIT };
    const VkPipelineColorBlendStateCreateInfo blend = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = 1,
        .pAttachments = &mask
    };
    const VkPipelineRenderingCreateInfo rendering = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
        .colorAttachmentCount = 1,
        .pColorAttachmentFormats = &format,
        .depthAttachmentFormat =
            kind == TEST || kind == TEST_OFF ? VK_FORMAT_D32_SFLOAT : VK_FORMAT_UNDEFINED
    };
    const VkGraphicsPipelineCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .pNext = &rendering,
        .stageCount = 2,
        .pStages = stages,
        .pVertexInputState = &input,
        .pInputAssemblyState = &assembly,
        .pViewportState = &viewports,
        .pRasterizationState = &raster,
        .pMultisampleState = &multisample,
        .pDepthStencilState = &depth,
        .pColorBlendState = &blend,
        .layout = pipeline_layout
    };

    return ok(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, NULL, pipeline),
              "vkCreateGraphicsPipelines");
}

static bool create_commands(void)
{
    VkCommandPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                          .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
                                          .queueFamilyIndex = queue_family };
    VkCommandBufferAllocateInfo cmd_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                             .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                             .commandBufferCount = 1 };
    VkFenceCreateInfo fence_info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkQueryPoolCreateInfo query_info = { .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
                                         .queryType = VK_QUERY_TYPE_OCCLUSION,
                                         .queryCount = 1 };
    VkCommandPool pool;

    if (!ok(vkCreateCommandPool(device, &pool_info, NULL, &pool), "vkCreateCommandPool"))
        return false;
    cmd_info.commandPool = pool;
    return ok(vkAllocateCommandBuffers(device, &cmd_info, &cmd), "vkAllocateCommandBuffers") &&
           ok(vkCreateFence(device, &fence_info, NULL, &fence), "vkCreateFence") &&
           ok(vkCreateQueryPool(device, &query_info, NULL, &queries), "vkCreateQueryPool");
}

/* Orders all before it with all after it. */
static void barrier(VkImage image, VkImageAspectFlags aspect, VkImageLayout from)
{
    const VkImageMemoryBarrier info = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
        .oldLayout = from,
        .newLayout = VK_IMAGE_LAYOUT_GENERAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = image,
        .subresourceRange = { aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS }
    };

    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                         0, 0, NULL, 0, NULL, 1, &info);
}

static void record(uint32_t kind, VkPipeline pipeline, const struct image *target,
                   const struct image *depth)
{
    static const VkDeviceSize offsets[IMAGES] = { offsetof(struct results, texels),
                                                  offsetof(struct results, pairs),
                                                  offsetof(struct results, colors),
                                                  offsetof(struct results, again),
                                                  offsetof(struct results, part) };
    const VkBufferImageCopy mip0 = { .bufferOffset = offsetof(struct results, mip0),
                                     .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, LAYERS },
                                     .imageExtent = { 2 * SIDE, 2 * SIDE, 1 } };
    const VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS,
                                            0, VK_REMAINING_ARRAY_LAYERS };
    const VkClearColorValue zero = { { 0 } };
    const VkRenderingAttachmentInfo color_info = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
        .imageView = target->view,
        .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE
    };
    const VkRenderingAttachmentInfo depth_info = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
        .imageView = depth->view,
        .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        .clearValue.depthStencil.depth = 1.0f
    };
    const bool has_depth = kind == TEST || kind == TEST_OFF;
    const VkRenderingInfo rendering = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                                        .renderArea = { { 0, 0 }, { SIDE, SIDE } },
                                        .layerCount = 1,
                                        .colorAttachmentCount = 1,
                                        .pColorAttachments = &color_info,
                                        .pDepthAttachment = has_depth ? &depth_info : NULL };
    const VkClearAttachment near = { .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT };
    const VkClearRect right = { { { SIDE / 2, 0 }, { SIDE / 2, SIDE } }, 0, 1 };
    uint32_t i;

    vkCmdResetQueryPool(cmd, queries, 0, 1);
    for (i = 0; i < IMAGES; i++)
    {
        barrier(images[i].image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED);
        vkCmdClearColorImage(cmd, images[i].image, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &range);
        barrier(images[i].image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_GENERAL);
    }
    barrier(target->image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED);
    barrier(depth->image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_UNDEFINED);
    vkCmdBeginRendering(cmd, &rendering);
    if (has_depth) vkCmdClearAttachments(cmd, 1, &near, 1, &right);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout, 0, 1, &set, 0,
                            NULL);
    vkCmdBeginQuery(cmd, queries, 0, VK_QUERY_CONTROL_PRECISE_BIT);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    vkCmdEndQuery(cmd, queries, 0);
    vkCmdEndRendering(cmd);
    for (i = 0; i < IMAGES; i++)
    {
        const VkBufferImageCopy copy = { .bufferOffset = offsets[i],
                                         .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, i == PART, 0,
                                                               i == PART ? LAYERS : 1 },
                                         .imageExtent = { SIDE, SIDE, 1 } };

        barrier(images[i].image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_GENERAL);
        vkCmdCopyImageToBuffer(cmd, images[i].image, VK_IMAGE_LAYOUT_GENERAL, buffer, 1, &copy);
    }
    vkCmdCopyImageToBuffer(cmd, images[PART].image, VK_IMAGE_LAYOUT_GENERAL, buffer, 1, &mip0);
}

/* Runs one draw, and gives the samples its query counts. */
static bool draw(uint32_t kind, VkPipeline pipeline, const struct image *target,
                 const struct image *depth, uint64_t *passed)
{
    const VkCommandBufferBeginInfo begin = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT
    };
    const VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                                  .commandBufferCount = 1,
                                  .pCommandBuffers = &cmd };

    memset(results, 0, sizeof(*results));
    if (!ok(vkBeginCommandBuffer(cmd, &begin), "vkBeginCommandBuffer")) return false;
    record(kind, pipeline, target, depth);
    return ok(vkEndCommandBuffer(cmd), "vkEndCommandBuffer") &&
           ok(vkQueueSubmit(queue, 1, &submit, fence), "vkQueueSubmit") &&
           ok(vkWaitForFences(device, 1, &fence, VK_TRUE, WAIT_NS), "vkWaitForFences") &&
           ok(vkResetFences(device, 1, &fence), "vkResetFences") &&
           ok(vkGetQueryPoolResults(device, queries, 0, 1, sizeof(*passed), passed, sizeof(*passed),
                                    VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT),
              "vkGetQueryPoolResults");
}

/* Whether the draw left what it has to. <all> is the count of the first case,
 * whose samples all pass. */
static bool check(uint32_t kind, uint32_t samples, uint64_t passed, uint64_t all)
{
    const bool all_formats = samples == 1 || (kind != TEST && kind != DISCARD);
    uint32_t i, layer, ran = 0, wrong_runs = 0, texels = 0, pairs = 0, colors = 0, lost = 0;
    uint32_t loads = 0, parts = 0, outside = 0;
    bool counted = kind == TEST ? passed && passed < all : passed == all;
    bool right;

    for (i = 0; i < PIXELS; i++)
    {
        const uint32_t run = results->runs[i], x = i % SIDE;
        const uint32_t value = run ? i + 1 : 0;

        ran += run != 0;
        wrong_runs += run > 1 || (run && kind == TEST && x >= SIDE / 2) ||
                      (run && kind == DISCARD && x % 2 == 1);
        texels += results->texels[i] != value;
        pairs += results->pairs[i][0] != value || results->pairs[i][1] != (run ? ~i : 0);
        colors += results->colors[i] != (run ? 0xffff00ffu : 0);
        lost += results->elements[i] != value;
        loads += results->again[i] != value || results->loaded[i] != value;
        parts += results->part[PART_LAYER][i] != value;
        outside += results->behind[i] != 0;
        for (layer = 0; layer < LAYERS; layer++)
            outside += layer != PART_LAYER && results->part[layer][i];
    }
    for (layer = 0; layer < LAYERS; layer++)
        for (i = 0; i < 4 * PIXELS; i++) outside += results->mip0[layer][i] != 0;
    right = ran >= MIN_RUNS && !wrong_runs && counted && !texels && !lost && !loads && !parts &&
            !outside && (!all_formats || !(pairs || colors));
    printf("vkearlywrites: %s, %u samples: %s, %u pixels, %u with wrong runs, %llu of %llu samples "
           "counted, wrong texels: R32_UINT %u, buffer %u, loaded again %u, in a part %u, outside "
           "of the views %u, R32G32_UINT %u, R8G8B8A8_UNORM %u%s\n",
           case_names[kind], samples, right ? "ok" : "WRONG", ran, wrong_runs,
           (unsigned long long)passed, (unsigned long long)all, texels, lost, loads, parts, outside,
           pairs, colors, all_formats ? "" : " (the last two not checked)");
    return right;
}

int main(int argc, char **argv)
{
    static const VkImageUsageFlags usage = VK_IMAGE_USAGE_STORAGE_BIT |
                                           VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                           VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                              .apiVersion = VK_API_VERSION_1_3 };
    VkInstanceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                                  .pApplicationInfo = &app };
    PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr;
    PFN_vkCreateInstance vkCreateInstance;
    uint32_t i, kind, samples;
    bool right = true;
    void *lib;

    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGALRM, watchdog);
    alarm(WATCHDOG_SECONDS);
    if (argc != 2)
    {
        printf("usage: vkearlywrites <libvulkan.1.dylib>\n");
        return 2;
    }
    if (!(lib = dlopen(argv[1], RTLD_NOW)))
    {
        printf("vkearlywrites: %s\n", dlerror());
        return 2;
    }
    vkGetInstanceProcAddr = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vkGetInstanceProcAddr");
    vkCreateInstance = (PFN_vkCreateInstance)vkGetInstanceProcAddr(NULL, "vkCreateInstance");
    if (!ok(vkCreateInstance(&info, NULL, &instance), "vkCreateInstance")) return 2;
#define LOAD(name) name = (PFN_##name)vkGetInstanceProcAddr(instance, #name);
    FUNCS(LOAD)
#undef LOAD

    if (!create_device() || !create_results()) return 2;
    for (i = 0; i < IMAGES; i++)
        if (!create_image(&images[i], formats[i], VK_SAMPLE_COUNT_1_BIT, usage, i == PART)) return 2;
    if (!create_set() || !create_commands() ||
        !create_module(vkearlywrites_vert, sizeof(vkearlywrites_vert), &vert) ||
        !create_module(vkearlywrites_frag, sizeof(vkearlywrites_frag), &frag) ||
        !create_module(vkearlywrites_discards_frag, sizeof(vkearlywrites_discards_frag),
                       &frag_discards))
        return 2;
    for (samples = 1; samples <= 8; samples *= 2)
    {
        struct image target, depth;
        uint64_t passed, all = 0;

        if (!(sample_counts & samples)) continue;
        if (!create_image(&target, VK_FORMAT_R32_UINT, (VkSampleCountFlagBits)samples,
                          VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, false) ||
            !create_image(&depth, VK_FORMAT_D32_SFLOAT, (VkSampleCountFlagBits)samples,
                          VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, false))
            return 2;
        for (kind = 0; kind < CASES; kind++)
        {
            VkPipeline pipeline;

            if (!create_pipeline(kind, (VkSampleCountFlagBits)samples, &pipeline) ||
                !draw(kind, pipeline, &target, &depth, &passed))
                return 2;
            if (kind == NO_DEPTH) all = passed;
            right &= check(kind, samples, passed, all);
        }
    }
    vkDestroyDevice(device, NULL);
    return right ? 0 : 1;
}
