/*
 * vkmsaspectcopy <libvulkan.1.dylib>: check that vkCmdCopyImage of only the
 * depth or only the stencil of multisampled D32_SFLOAT_S8_UINT images copies
 * every sample and leaves the other aspect of the destination alone. Metal
 * keeps both in one texture, and its texture-to-texture copy always copies
 * both. Single-sampled images (smoke/vkaspectcopy.c) can go through a buffer
 * instead, but Metal has no copy between multisampled textures and buffers, so
 * KosmicKrisp has to copy a single aspect of them with shaders.
 *
 * Every case runs with 2, 4 and 8 samples, as far as the device has them. It
 * draws a depth and a stencil of its own to every sample of two images of
 * 16x16 texels and two layers, records its regions in one vkCmdCopyImage,
 * reads every sample of both images back with a compute shader and compares
 * them with what the regions should have left. The cases:
 *
 *   depth       the depth of some texels to other texels of another layer
 *   stencil     the same for the stencil
 *   same-image  the depth and the stencil within one image, from different
 *               texels and layers to the same texels
 *   same-layer  the depth and the stencil within one layer of one image
 *   mixed       a stencil region, a depth region to the same texels, and a
 *               region of both aspects
 *   layers      both layers at once, the depth of the whole image and the
 *               stencil of a part of it
 *   both        both aspects in one region
 *   passes      both aspects of a layer right after many render passes that
 *               each load it, clear one texel and store it. A copy that does
 *               not wait for them misses the texels of the last ones.
 *   passes-one  the same, but the depth to one layer and the stencil to the
 *               other
 *
 * The color cases copy between multisampled images of different formats of the
 * same size. Metal's texture-to-texture copy wants equal formats, so
 * KosmicKrisp has to take a way around for these too. The copy has to keep
 * the bits, so the samples hold NaNs with payloads and denormals of the float
 * formats, and their bits are written and read through views of an integer
 * format. Only the images that the cases draw to and read from have the
 * MUTABLE_FORMAT flag such views need. The two images of the copy do not, and
 * are filled and read with copies of the same format.
 *
 *   whole       both layers of images of 16x16 texels
 *   offset      some texels of one layer to other texels of the other layer
 *   large       a region of 32.5 MiB, which is more than KosmicKrisp copies at
 *               once
 *
 * Prints a line per case and sample count. Exits with 2 as soon as a case
 * cannot run, a failed setup, submit or wait included, or when the watchdog
 * ends it, else with 1 when a case left a wrong sample, 0 otherwise. Build it
 * against the Vulkan headers (-I) the loader was built with.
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

#include "vkmsaspectcopy.comp.h"
#include "vkmsaspectcopy.frag.h"
#include "vkmsaspectcopy.vert.h"
#include "vkmsaspectcopy_color.comp.h"
#include "vkmsaspectcopy_color.frag.h"

#define SIZE 16
#define LAYERS 2
#define IMAGES 2
#define MAX_SAMPLES 8
#define MAX_REGIONS 3
#define PASSES 64
/* The size of the `large` images: 32.5 MiB for each sample count. */
#define LARGE_WIDTH 2048
#define LARGE_HEIGHT(samples) (4160 / (samples))
#define COLOR_READBACK_SIZE (LARGE_WIDTH * 4160 * 4)
#define FORMAT VK_FORMAT_D32_SFLOAT_S8_UINT
#define WAIT_NS 3000000000ull
/* Above the wait, so work that does not end is reported as such. */
#define WATCHDOG_SECONDS 5

#define D VK_IMAGE_ASPECT_DEPTH_BIT
#define S VK_IMAGE_ASPECT_STENCIL_BIT

#define FUNCS(X)                                                                                   \
    X(vkEnumeratePhysicalDevices)                                                                  \
    X(vkGetPhysicalDeviceProperties)                                                               \
    X(vkGetPhysicalDeviceMemoryProperties)                                                         \
    X(vkGetPhysicalDeviceQueueFamilyProperties)                                                    \
    X(vkCreateDevice)                                                                              \
    X(vkGetDeviceQueue)                                                                            \
    X(vkCreateBuffer)                                                                              \
    X(vkGetBufferMemoryRequirements)                                                               \
    X(vkBindBufferMemory)                                                                          \
    X(vkCreateImage)                                                                               \
    X(vkDestroyImage)                                                                              \
    X(vkDestroyImageView)                                                                          \
    X(vkFreeMemory)                                                                                \
    X(vkGetImageMemoryRequirements)                                                                \
    X(vkBindImageMemory)                                                                           \
    X(vkCreateImageView)                                                                           \
    X(vkAllocateMemory)                                                                            \
    X(vkMapMemory)                                                                                 \
    X(vkCreateShaderModule)                                                                        \
    X(vkCreateDescriptorSetLayout)                                                                 \
    X(vkCreateDescriptorPool)                                                                      \
    X(vkAllocateDescriptorSets)                                                                    \
    X(vkUpdateDescriptorSets)                                                                      \
    X(vkCreatePipelineLayout)                                                                      \
    X(vkCreateGraphicsPipelines)                                                                   \
    X(vkCreateComputePipelines)                                                                    \
    X(vkCreateCommandPool)                                                                         \
    X(vkAllocateCommandBuffers)                                                                    \
    X(vkBeginCommandBuffer)                                                                        \
    X(vkEndCommandBuffer)                                                                          \
    X(vkCreateFence)                                                                               \
    X(vkWaitForFences)                                                                             \
    X(vkQueueSubmit)                                                                               \
    X(vkCmdBeginRendering)                                                                         \
    X(vkCmdEndRendering)                                                                           \
    X(vkCmdClearAttachments)                                                                       \
    X(vkCmdBindPipeline)                                                                           \
    X(vkCmdBindDescriptorSets)                                                                     \
    X(vkCmdPushConstants)                                                                          \
    X(vkCmdSetViewport)                                                                            \
    X(vkCmdSetScissor)                                                                             \
    X(vkCmdDraw)                                                                                   \
    X(vkCmdDispatch)                                                                               \
    X(vkCmdCopyImage)                                                                              \
    X(vkCmdPipelineBarrier)

#define DECLARE(name) static PFN_##name name;
FUNCS(DECLARE)
#undef DECLARE

/* A sample as vkmsaspectcopy.comp writes it. */
struct sample
{
    float depth;
    uint32_t stencil;
};

struct samples
{
    struct sample image[IMAGES][LAYERS][SIZE][SIZE][MAX_SAMPLES];
};

struct region
{
    VkImageAspectFlags aspects;
    uint32_t src_layer, src_x, src_y;
    uint32_t dst_layer, dst_x, dst_y;
    uint32_t width, height, layers;
};

/* The regions go from the first image to the second, or within the first. */
struct copy_case
{
    const char *name;
    bool same_image;
    uint32_t region_count;
    struct region regions[MAX_REGIONS];
    /* Whether the render passes of record_passes come before the copy. */
    bool passes;
};

static const struct copy_case cases[] = {
    { "depth", false, 2, { { D, 0, 2, 3, 1, 9, 8, 1, 1, 1 }, { D, 1, 5, 1, 0, 4, 10, 4, 3, 1 } } },
    { "stencil",
      false,
      2,
      { { S, 0, 2, 3, 1, 9, 8, 1, 1, 1 }, { S, 1, 5, 1, 0, 4, 10, 4, 3, 1 } } },
    { "same-image",
      true,
      2,
      { { D, 0, 1, 1, 1, 8, 8, 2, 2, 1 }, { S, 1, 3, 4, 1, 8, 8, 2, 2, 1 } } },
    { "same-layer",
      true,
      2,
      { { D, 0, 0, 0, 0, 8, 8, 7, 6, 1 }, { S, 1, 9, 1, 1, 1, 9, 6, 7, 1 } } },
    { "mixed",
      false,
      3,
      { { S, 0, 0, 0, 0, 7, 7, 3, 3, 1 },
        { D, 1, 4, 4, 0, 7, 7, 3, 3, 1 },
        { D | S, 1, 0, 9, 1, 1, 1, 5, 2, 1 } } },
    { "layers",
      false,
      2,
      { { D, 0, 0, 0, 0, 0, 0, SIZE, SIZE, LAYERS }, { S, 0, 1, 2, 0, 5, 6, 7, 9, LAYERS } } },
    { "both", false, 1, { { D | S, 0, 1, 2, 1, 6, 5, 4, 4, 1 } } },
    { "passes", false, 1, { { D | S, 0, 0, 0, 1, 0, 0, SIZE, SIZE, 1 } }, true },
    { "passes-one",
      false,
      2,
      { { D, 0, 0, 0, 0, 0, 0, SIZE, SIZE, 1 }, { S, 0, 0, 0, 1, 0, 0, SIZE, SIZE, 1 } },
      true },
};

/* Two formats of a size, and the integer format of that size. */
struct color_formats
{
    const char *name;
    VkFormat src, dst, bits;
    /* How far the bits are shifted from the top of 32 bits, and the exponent of
     * the float format: all ones make a NaN, all zeros a denormal. */
    uint32_t shift, exponent;
};

static const struct color_formats color_formats[] = {
    { "r32-sfloat to r32-uint", VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32_UINT, VK_FORMAT_R32_UINT, 0,
      0x7f800000 },
    { "r32-uint to r32-sfloat", VK_FORMAT_R32_UINT, VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32_UINT, 0,
      0x7f800000 },
    { "r16-sfloat to r16-uint", VK_FORMAT_R16_SFLOAT, VK_FORMAT_R16_UINT, VK_FORMAT_R16_UINT, 16,
      0x7c00 },
    { "a2b10g10r10-unorm to r8g8b8a8-unorm", VK_FORMAT_A2B10G10R10_UNORM_PACK32,
      VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R32_UINT, 0, 0 },
    { "r8g8b8a8-srgb to r8g8b8a8-unorm", VK_FORMAT_R8G8B8A8_SRGB, VK_FORMAT_R8G8B8A8_UNORM,
      VK_FORMAT_R32_UINT, 0, 0 },
    { "r8g8b8a8-srgb to r8g8b8a8-uint", VK_FORMAT_R8G8B8A8_SRGB, VK_FORMAT_R8G8B8A8_UINT,
      VK_FORMAT_R32_UINT, 0, 0 },
};

struct color_image
{
    VkImage image;
    VkDeviceMemory memory;
};

/* The images of a color case, the source at 0 and the destination at 1. */
struct color_target
{
    VkSampleCountFlagBits samples;
    uint32_t width, height, layers;
    /* The images that the case draws to and reads from, and their views. */
    struct color_image bits[IMAGES];
    VkImageView draw[IMAGES][LAYERS], read;
    /* The images of the copy. */
    struct color_image images[IMAGES];
};

/* What a sample count needs. */
struct target
{
    VkSampleCountFlagBits samples;
    VkImage images[IMAGES];
    VkImageView layers[IMAGES][LAYERS];
    VkDescriptorSet sets[IMAGES];
    VkPipeline fill;
};

static VkInstance instance;
static VkPhysicalDevice physical;
static VkPhysicalDeviceMemoryProperties memory_properties;
static VkSampleCountFlags sample_counts, color_sample_counts;
static uint32_t queue_family;
static VkDevice device;
static VkQueue queue;
static VkCommandPool command_pool;
static VkDescriptorPool descriptor_pool;
static VkDescriptorSetLayout set_layout;
static VkPipelineLayout fill_layout, read_layout;
static VkShaderModule vert, frag;
static VkShaderModule color_frag;
static VkPipeline read_pipeline, color_read_pipeline;
static VkBuffer readback, color_readback;
static struct samples *readback_map;
static uint32_t *color_readback_map;
static VkDescriptorSet color_set;

static bool ok(VkResult result, const char *what)
{
    if (result == VK_SUCCESS) return true;
    printf("vkmsaspectcopy: %s failed: %d\n", what, (int)result);
    return false;
}

static void on_alarm(int sig)
{
    static const char text[] = "vkmsaspectcopy: no result within the watchdog's limit\n";

    (void)sig;
    write(STDOUT_FILENO, text, sizeof(text) - 1);
    _exit(2);
}

static bool allocate(VkMemoryRequirements req, VkMemoryPropertyFlags flags, VkDeviceMemory *out)
{
    VkMemoryAllocateInfo info = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                  .allocationSize = req.size };
    uint32_t i;

    for (i = 0; i < memory_properties.memoryTypeCount; i++)
        if ((req.memoryTypeBits & (1u << i)) &&
            (memory_properties.memoryTypes[i].propertyFlags & flags) == flags)
            break;
    if (i == memory_properties.memoryTypeCount)
    {
        printf("vkmsaspectcopy: no memory type with flags %#x in %#x\n", flags,
               req.memoryTypeBits);
        return false;
    }
    info.memoryTypeIndex = i;
    return ok(vkAllocateMemory(device, &info, NULL, out), "vkAllocateMemory");
}

static bool create_device(void)
{
    const char *extension = VK_EXT_SHADER_STENCIL_EXPORT_EXTENSION_NAME;
    float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                           .queueCount = 1,
                                           .pQueuePriorities = &priority };
    VkPhysicalDeviceVulkan13Features vulkan13 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
        .dynamicRendering = VK_TRUE
    };
    VkPhysicalDeviceFeatures features = { .sampleRateShading = VK_TRUE };
    VkDeviceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                .pNext = &vulkan13,
                                .queueCreateInfoCount = 1,
                                .pQueueCreateInfos = &queue_info,
                                .enabledExtensionCount = 1,
                                .ppEnabledExtensionNames = &extension,
                                .pEnabledFeatures = &features };
    VkCommandPoolCreateInfo pool = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    VkQueueFamilyProperties families[16];
    VkPhysicalDeviceProperties props;
    uint32_t count = 1;
    VkResult res;

    res = vkEnumeratePhysicalDevices(instance, &count, &physical);
    if ((res != VK_SUCCESS && res != VK_INCOMPLETE) || !count)
    {
        printf("vkmsaspectcopy: no Vulkan device, result %d\n", (int)res);
        return false;
    }
    vkGetPhysicalDeviceProperties(physical, &props);
    vkGetPhysicalDeviceMemoryProperties(physical, &memory_properties);
    printf("vkmsaspectcopy: device %s, driverVersion %#x\n", props.deviceName, props.driverVersion);
    sample_counts =
        props.limits.framebufferDepthSampleCounts & props.limits.framebufferStencilSampleCounts &
        props.limits.sampledImageDepthSampleCounts & props.limits.sampledImageStencilSampleCounts;
    color_sample_counts = props.limits.framebufferColorSampleCounts &
                          props.limits.sampledImageColorSampleCounts &
                          props.limits.sampledImageIntegerSampleCounts;
    count = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    for (queue_family = 0; queue_family < count; queue_family++)
        if (families[queue_family].queueFlags & VK_QUEUE_GRAPHICS_BIT) break;
    if (queue_family == count)
    {
        printf("vkmsaspectcopy: no queue family with graphics\n");
        return false;
    }
    queue_info.queueFamilyIndex = queue_family;
    pool.queueFamilyIndex = queue_family;
    if (!ok(vkCreateDevice(physical, &info, NULL, &device), "vkCreateDevice")) return false;
    vkGetDeviceQueue(device, queue_family, 0, &queue);
    return ok(vkCreateCommandPool(device, &pool, NULL, &command_pool), "vkCreateCommandPool");
}

static bool create_readback(VkDeviceSize size, VkBuffer *buffer, void **map)
{
    VkBufferCreateInfo info = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                .size = size,
                                .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT };
    VkMemoryRequirements req;
    VkDeviceMemory memory;

    if (!ok(vkCreateBuffer(device, &info, NULL, buffer), "vkCreateBuffer")) return false;
    vkGetBufferMemoryRequirements(device, *buffer, &req);
    return allocate(req,
                    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                    &memory) &&
           ok(vkBindBufferMemory(device, *buffer, memory, 0), "vkBindBufferMemory") &&
           ok(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, map), "vkMapMemory");
}

static bool create_shader(const uint32_t *code, size_t size, VkShaderModule *module)
{
    VkShaderModuleCreateInfo info = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                      .codeSize = size,
                                      .pCode = code };

    return ok(vkCreateShaderModule(device, &info, NULL, module), "vkCreateShaderModule");
}

static bool create_layouts(void)
{
    VkDescriptorSetLayoutBinding bindings[] = {
        { 0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
    };
    VkDescriptorSetLayoutCreateInfo set_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 3,
        .pBindings = bindings
    };
    /* A set for each image of each sample count, and one for the color cases */
    VkDescriptorPoolSize sizes[] = { { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, (3 * IMAGES + 1) * 2 },
                                     { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 3 * IMAGES + 1 } };
    VkDescriptorPoolCreateInfo pool = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                        .maxSets = 3 * IMAGES + 1,
                                        .poolSizeCount = 2,
                                        .pPoolSizes = sizes };
    VkPushConstantRange push = { VK_SHADER_STAGE_FRAGMENT_BIT, 0, 4 * sizeof(uint32_t) };
    VkPipelineLayoutCreateInfo info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                        .pushConstantRangeCount = 1,
                                        .pPushConstantRanges = &push };

    if (!ok(vkCreateDescriptorSetLayout(device, &set_info, NULL, &set_layout),
            "vkCreateDescriptorSetLayout") ||
        !ok(vkCreateDescriptorPool(device, &pool, NULL, &descriptor_pool),
            "vkCreateDescriptorPool") ||
        !ok(vkCreatePipelineLayout(device, &info, NULL, &fill_layout), "vkCreatePipelineLayout"))
        return false;
    push.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    info.setLayoutCount = 1;
    info.pSetLayouts = &set_layout;
    return ok(vkCreatePipelineLayout(device, &info, NULL, &read_layout), "vkCreatePipelineLayout");
}

static bool create_read_pipeline(const uint32_t *code, size_t size, VkPipeline *pipeline)
{
    VkComputePipelineCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                   .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                   .pName = "main" },
        .layout = read_layout
    };

    return create_shader(code, size, &info.stage.module) &&
           ok(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &info, NULL, pipeline),
              "vkCreateComputePipelines");
}

/* The pipeline that draws to every sample: a depth and a stencil, or bits to
 * the integer format <color> if there is one. */
static bool create_fill_pipeline(VkSampleCountFlagBits samples, VkFormat color,
                                 VkPipeline *pipeline)
{
    const bool has_color = color != VK_FORMAT_UNDEFINED;
    VkPipelineShaderStageCreateInfo stages[] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_VERTEX_BIT,
          .module = vert,
          .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
          .module = has_color ? color_frag : frag,
          .pName = "main" },
    };
    VkPipelineVertexInputStateCreateInfo vertex = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO
    };
    VkPipelineInputAssemblyStateCreateInfo assembly = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST
    };
    VkPipelineViewportStateCreateInfo viewports = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1,
        .scissorCount = 1
    };
    VkDynamicState dynamic_states[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dynamic = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
        .dynamicStateCount = 2,
        .pDynamicStates = dynamic_states
    };
    VkPipelineColorBlendAttachmentState blend_attachment = { .colorWriteMask = 0xf };
    VkPipelineColorBlendStateCreateInfo blend = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = has_color,
        .pAttachments = &blend_attachment
    };
    VkPipelineRasterizationStateCreateInfo raster = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .lineWidth = 1
    };
    VkPipelineMultisampleStateCreateInfo multisample = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = samples
    };
    VkStencilOpState replace = { .passOp = VK_STENCIL_OP_REPLACE,
                                 .compareOp = VK_COMPARE_OP_ALWAYS,
                                 .compareMask = 0xff,
                                 .writeMask = 0xff };
    VkPipelineDepthStencilStateCreateInfo depth_stencil = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
        .depthTestEnable = !has_color,
        .depthWriteEnable = !has_color,
        .depthCompareOp = VK_COMPARE_OP_ALWAYS,
        .stencilTestEnable = !has_color,
        .front = replace,
        .back = replace
    };
    VkPipelineRenderingCreateInfo rendering = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
        .colorAttachmentCount = has_color,
        .pColorAttachmentFormats = &color,
        .depthAttachmentFormat = has_color ? VK_FORMAT_UNDEFINED : FORMAT,
        .stencilAttachmentFormat = has_color ? VK_FORMAT_UNDEFINED : FORMAT
    };
    VkGraphicsPipelineCreateInfo info = { .sType =
                                              VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
                                          .pNext = &rendering,
                                          .stageCount = 2,
                                          .pStages = stages,
                                          .pVertexInputState = &vertex,
                                          .pInputAssemblyState = &assembly,
                                          .pViewportState = &viewports,
                                          .pRasterizationState = &raster,
                                          .pMultisampleState = &multisample,
                                          .pDepthStencilState = &depth_stencil,
                                          .pColorBlendState = &blend,
                                          .pDynamicState = &dynamic,
                                          .layout = fill_layout };

    return ok(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, NULL, pipeline),
              "vkCreateGraphicsPipelines");
}

static bool create_view(VkImage image, VkFormat format, VkImageAspectFlags aspects, uint32_t first,
                        uint32_t count, VkImageView *view)
{
    VkImageViewCreateInfo info = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                   .image = image,
                                   .viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY,
                                   .format = format,
                                   .subresourceRange = { aspects, 0, 1, first, count } };

    return ok(vkCreateImageView(device, &info, NULL, view), "vkCreateImageView");
}

static bool create_image(struct target *target, uint32_t i)
{
    VkImageCreateInfo info = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                               .imageType = VK_IMAGE_TYPE_2D,
                               .format = FORMAT,
                               .extent = { SIZE, SIZE, 1 },
                               .mipLevels = 1,
                               .arrayLayers = LAYERS,
                               .samples = target->samples,
                               .tiling = VK_IMAGE_TILING_OPTIMAL,
                               .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                        VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                        VK_IMAGE_USAGE_SAMPLED_BIT |
                                        VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT };
    VkMemoryRequirements req;
    VkDeviceMemory memory;
    uint32_t l;

    if (!ok(vkCreateImage(device, &info, NULL, &target->images[i]), "vkCreateImage")) return false;
    vkGetImageMemoryRequirements(device, target->images[i], &req);
    if (!allocate(req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &memory) ||
        !ok(vkBindImageMemory(device, target->images[i], memory, 0), "vkBindImageMemory"))
        return false;
    for (l = 0; l < LAYERS; l++)
        if (!create_view(target->images[i], FORMAT, D | S, l, 1, &target->layers[i][l]))
            return false;
    return true;
}

/* The descriptors that read image <i> back. */
static bool create_set(struct target *target, uint32_t i)
{
    VkDescriptorSetAllocateInfo info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                         .descriptorPool = descriptor_pool,
                                         .descriptorSetCount = 1,
                                         .pSetLayouts = &set_layout };
    VkDescriptorImageInfo depth = { .imageLayout = VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo stencil = { .imageLayout = VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorBufferInfo buffer = { readback, 0, VK_WHOLE_SIZE };
    VkWriteDescriptorSet writes[] = {
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
          .dstBinding = 0,
          .descriptorCount = 1,
          .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
          .pImageInfo = &depth },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
          .dstBinding = 1,
          .descriptorCount = 1,
          .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
          .pImageInfo = &stencil },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
          .dstBinding = 2,
          .descriptorCount = 1,
          .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
          .pBufferInfo = &buffer },
    };
    uint32_t w;

    if (!create_view(target->images[i], FORMAT, D, 0, LAYERS, &depth.imageView) ||
        !create_view(target->images[i], FORMAT, S, 0, LAYERS, &stencil.imageView) ||
        !ok(vkAllocateDescriptorSets(device, &info, &target->sets[i]), "vkAllocateDescriptorSets"))
        return false;
    for (w = 0; w < 3; w++)
        writes[w].dstSet = target->sets[i];
    vkUpdateDescriptorSets(device, 3, writes, 0, NULL);
    return true;
}

static bool create_target(struct target *target)
{
    uint32_t i;

    for (i = 0; i < IMAGES; i++)
        if (!create_image(target, i) || !create_set(target, i)) return false;
    return create_fill_pipeline(target->samples, VK_FORMAT_UNDEFINED, &target->fill);
}

/* What vkmsaspectcopy.frag draws. */
static float sample_depth(uint32_t image, uint32_t layer, uint32_t texel, uint32_t sample)
{
    return (float)(((image * LAYERS + layer) * SIZE * SIZE + texel) * MAX_SAMPLES + sample) / 16384;
}

static uint32_t sample_stencil(uint32_t image, uint32_t layer, uint32_t texel, uint32_t sample)
{
    return (texel + image * 128 + layer * 72 + sample * 37) & 255;
}

static void fill(struct samples *samples)
{
    uint32_t i, l, t, s;

    for (i = 0; i < IMAGES; i++)
        for (l = 0; l < LAYERS; l++)
            for (t = 0; t < SIZE * SIZE; t++)
                for (s = 0; s < MAX_SAMPLES; s++)
                {
                    struct sample *sample = &samples->image[i][l][t / SIZE][t % SIZE][s];
                    sample->depth = sample_depth(i, l, t, s);
                    sample->stencil = sample_stencil(i, l, t, s);
                }
}

/* What pass <i> of record_passes clears its texel to. */
static struct sample pass_sample(uint32_t i)
{
    return (struct sample){ .depth = 1 - (float)i / 1024, .stencil = 255 - i };
}

/* What record_passes leaves in <samples>. */
static void apply_passes(struct samples *samples)
{
    uint32_t i, s;

    for (i = 0; i < PASSES; i++)
        for (s = 0; s < MAX_SAMPLES; s++)
            samples->image[0][0][i / SIZE][i % SIZE][s] = pass_sample(i);
}

/* What <c> leaves in <expected>, which holds the values of <initial>. */
static void apply(const struct copy_case *c, const struct samples *initial,
                  struct samples *expected)
{
    uint32_t dst_image = c->same_image ? 0 : 1, i, l, x, y, s;

    for (i = 0; i < c->region_count; i++)
    {
        const struct region *r = &c->regions[i];
        for (l = 0; l < r->layers; l++)
            for (y = 0; y < r->height; y++)
                for (x = 0; x < r->width; x++)
                    for (s = 0; s < MAX_SAMPLES; s++)
                    {
                        const struct sample *src =
                            &initial->image[0][r->src_layer + l][r->src_y + y][r->src_x + x][s];
                        struct sample *dst = &expected->image[dst_image][r->dst_layer + l]
                                                             [r->dst_y + y][r->dst_x + x][s];
                        if (r->aspects & D) dst->depth = src->depth;
                        if (r->aspects & S) dst->stencil = src->stencil;
                    }
    }
}

static void barrier(VkCommandBuffer cmd, VkPipelineStageFlags src, VkAccessFlags src_access,
                    VkPipelineStageFlags dst, VkAccessFlags dst_access)
{
    VkMemoryBarrier memory = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                               .srcAccessMask = src_access,
                               .dstAccessMask = dst_access };

    vkCmdPipelineBarrier(cmd, src, dst, 0, 1, &memory, 0, NULL, 0, NULL);
}

static void begin_rendering(VkCommandBuffer cmd, VkImageView view, VkAttachmentLoadOp load)
{
    VkRenderingAttachmentInfo attachment = { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                             .imageView = view,
                                             .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
                                             .loadOp = load,
                                             .storeOp = VK_ATTACHMENT_STORE_OP_STORE };
    VkRenderingInfo info = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                             .renderArea = { .extent = { SIZE, SIZE } },
                             .layerCount = 1,
                             .pDepthAttachment = &attachment,
                             .pStencilAttachment = &attachment };

    vkCmdBeginRendering(cmd, &info);
}

static void set_area(VkCommandBuffer cmd, uint32_t width, uint32_t height)
{
    VkViewport viewport = { 0, 0, (float)width, (float)height, 0, 1 };
    VkRect2D scissor = { .extent = { width, height } };

    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdSetScissor(cmd, 0, 1, &scissor);
}

static void record_fill(VkCommandBuffer cmd, const struct target *target)
{
    VkImageMemoryBarrier to_general[IMAGES];
    uint32_t i, l;

    for (i = 0; i < IMAGES; i++)
        to_general[i] =
            (VkImageMemoryBarrier){ .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                    .dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                                    .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                                    .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                    .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                    .image = target->images[i],
                                    .subresourceRange = { D | S, 0, 1, 0, LAYERS } };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                         VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                             VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                         0, 0, NULL, 0, NULL, IMAGES, to_general);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, target->fill);
    set_area(cmd, SIZE, SIZE);
    for (i = 0; i < IMAGES; i++)
        for (l = 0; l < LAYERS; l++)
        {
            uint32_t push[2] = { i, l };

            begin_rendering(cmd, target->layers[i][l], VK_ATTACHMENT_LOAD_OP_DONT_CARE);
            vkCmdPushConstants(cmd, fill_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push),
                               push);
            vkCmdDraw(cmd, 3, 1, 0, 0);
            vkCmdEndRendering(cmd);
        }
}

/* Render passes over the first layer of the first image, one per texel. */
static void record_passes(VkCommandBuffer cmd, const struct target *target)
{
    const VkPipelineStageFlags tests =
        VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    uint32_t i;

    for (i = 0; i < PASSES; i++)
    {
        const struct sample sample = pass_sample(i);
        VkClearAttachment clear = {
            .aspectMask = D | S,
            .clearValue = { .depthStencil = { sample.depth, sample.stencil } }
        };
        VkClearRect rect = { { { (int32_t)(i % SIZE), (int32_t)(i / SIZE) }, { 1, 1 } }, 0, 1 };

        barrier(cmd, tests, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, tests,
                VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                    VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
        begin_rendering(cmd, target->layers[0][0], VK_ATTACHMENT_LOAD_OP_LOAD);
        vkCmdClearAttachments(cmd, 1, &clear, 1, &rect);
        vkCmdEndRendering(cmd);
    }
}

static void record_copy(VkCommandBuffer cmd, const struct target *target,
                        const struct copy_case *c)
{
    VkImageCopy copies[MAX_REGIONS];
    uint32_t i;

    for (i = 0; i < c->region_count; i++)
    {
        const struct region *r = &c->regions[i];
        copies[i] =
            (VkImageCopy){ .srcSubresource = { r->aspects, 0, r->src_layer, r->layers },
                           .srcOffset = { (int32_t)r->src_x, (int32_t)r->src_y, 0 },
                           .dstSubresource = { r->aspects, 0, r->dst_layer, r->layers },
                           .dstOffset = { (int32_t)r->dst_x, (int32_t)r->dst_y, 0 },
                           .extent = { r->width, r->height, 1 } };
    }
    vkCmdCopyImage(cmd, target->images[0], VK_IMAGE_LAYOUT_GENERAL,
                   target->images[c->same_image ? 0 : 1], VK_IMAGE_LAYOUT_GENERAL, c->region_count,
                   copies);
}

static void record_readback(VkCommandBuffer cmd, const struct target *target)
{
    uint32_t i;

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, read_pipeline);
    for (i = 0; i < IMAGES; i++)
    {
        uint32_t push[2] = { i * LAYERS * SIZE * SIZE * MAX_SAMPLES, target->samples };

        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, read_layout, 0, 1,
                                &target->sets[i], 0, NULL);
        vkCmdPushConstants(cmd, read_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), push);
        vkCmdDispatch(cmd, SIZE / 8, SIZE / 8, LAYERS);
    }
}

static bool begin_commands(VkCommandBuffer *cmd)
{
    VkCommandBufferAllocateInfo info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                         .commandPool = command_pool,
                                         .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                         .commandBufferCount = 1 };
    VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                       .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };

    return ok(vkAllocateCommandBuffers(device, &info, cmd), "vkAllocateCommandBuffers") &&
           ok(vkBeginCommandBuffer(*cmd, &begin), "vkBeginCommandBuffer");
}

static bool submit_and_wait(VkCommandBuffer cmd)
{
    VkFenceCreateInfo fence_info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                            .commandBufferCount = 1,
                            .pCommandBuffers = &cmd };
    VkFence fence;

    return ok(vkEndCommandBuffer(cmd), "vkEndCommandBuffer") &&
           ok(vkCreateFence(device, &fence_info, NULL, &fence), "vkCreateFence") &&
           ok(vkQueueSubmit(queue, 1, &submit, fence), "vkQueueSubmit") &&
           ok(vkWaitForFences(device, 1, &fence, VK_TRUE, WAIT_NS), "vkWaitForFences");
}

static bool run_copies(const struct target *target, const struct copy_case *c)
{
    VkCommandBuffer cmd;

    if (!begin_commands(&cmd)) return false;
    record_fill(cmd, target);
    if (c->passes) record_passes(cmd, target);
    barrier(cmd, VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
            VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
    record_copy(cmd, target, c);
    barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
    record_readback(cmd, target);
    barrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
            VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
    return submit_and_wait(cmd);
}

/* Prints the result line of <c>; returns whether every sample is as expected. */
static bool compare(const struct copy_case *c, uint32_t samples, const struct samples *expected)
{
    uint32_t depth_wrong = 0, stencil_wrong = 0, i, l, t, s;
    char first[200] = "";

    for (i = 0; i < IMAGES; i++)
        for (l = 0; l < LAYERS; l++)
            for (t = 0; t < SIZE * SIZE; t++)
                for (s = 0; s < samples; s++)
                {
                    const struct sample *want = &expected->image[i][l][t / SIZE][t % SIZE][s];
                    const struct sample *got = &readback_map->image[i][l][t / SIZE][t % SIZE][s];
                    bool bad_d = want->depth != got->depth, bad_s = want->stencil != got->stencil;

                    if ((bad_d || bad_s) && !first[0])
                        snprintf(first, sizeof(first),
                                 "; first at image %u layer %u texel %u,%u sample %u: depth %f "
                                 "for %f, stencil %u for %u",
                                 i, l, t % SIZE, t / SIZE, s, got->depth, want->depth, got->stencil,
                                 want->stencil);
                    depth_wrong += bad_d;
                    stencil_wrong += bad_s;
                }
    if (!depth_wrong && !stencil_wrong)
    {
        printf("vkmsaspectcopy: %s, %u samples: ok\n", c->name, samples);
        return true;
    }
    printf("vkmsaspectcopy: %s, %u samples: %u depth and %u stencil samples wrong%s\n", c->name,
           samples, depth_wrong, stencil_wrong, first);
    return false;
}

/* What vkmsaspectcopy_color.frag draws to a sample, <n> being the index of the
 * texel among those of all images and layers, times MAX_SAMPLES, plus the
 * sample. */
static uint32_t color_bits(const struct color_formats *f, uint32_t n)
{
    uint32_t bits = ((n + 1) * 0x9e3779b1u) >> f->shift;

    if (n % 4 == 1) return bits | f->exponent;
    if (n % 4 == 2) return bits & ~f->exponent;
    return bits;
}

static bool create_color_image(const struct color_target *t, VkFormat format, bool bits,
                               struct color_image *image)
{
    VkImageCreateInfo info = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                               .flags = bits ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT : 0,
                               .imageType = VK_IMAGE_TYPE_2D,
                               .format = format,
                               .extent = { t->width, t->height, 1 },
                               .mipLevels = 1,
                               .arrayLayers = t->layers,
                               .samples = t->samples,
                               .tiling = VK_IMAGE_TILING_OPTIMAL,
                               .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                        VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                        VK_IMAGE_USAGE_SAMPLED_BIT |
                                        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT };
    VkMemoryRequirements req;

    if (!ok(vkCreateImage(device, &info, NULL, &image->image), "vkCreateImage")) return false;
    vkGetImageMemoryRequirements(device, image->image, &req);
    return allocate(req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &image->memory) &&
           ok(vkBindImageMemory(device, image->image, image->memory, 0), "vkBindImageMemory");
}

static bool create_color_target(const struct color_formats *f, struct color_target *t)
{
    VkDescriptorImageInfo read = { .imageLayout = VK_IMAGE_LAYOUT_GENERAL };
    VkWriteDescriptorSet write = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                   .dstSet = color_set,
                                   .descriptorCount = 1,
                                   .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                                   .pImageInfo = &read };
    uint32_t i, l;

    for (i = 0; i < IMAGES; i++)
    {
        VkFormat format = i ? f->dst : f->src;
        if (!create_color_image(t, format, true, &t->bits[i]) ||
            !create_color_image(t, format, false, &t->images[i]))
            return false;
        for (l = 0; l < t->layers; l++)
            if (!create_view(t->bits[i].image, f->bits, VK_IMAGE_ASPECT_COLOR_BIT, l, 1,
                             &t->draw[i][l]))
                return false;
    }
    if (!create_view(t->bits[1].image, f->bits, VK_IMAGE_ASPECT_COLOR_BIT, 0, t->layers, &t->read))
        return false;
    read.imageView = t->read;
    vkUpdateDescriptorSets(device, 1, &write, 0, NULL);
    return true;
}

static void destroy_color_target(const struct color_target *t)
{
    uint32_t i, l;

    vkDestroyImageView(device, t->read, NULL);
    for (i = 0; i < IMAGES; i++)
    {
        for (l = 0; l < t->layers; l++)
            vkDestroyImageView(device, t->draw[i][l], NULL);
        vkDestroyImage(device, t->bits[i].image, NULL);
        vkFreeMemory(device, t->bits[i].memory, NULL);
        vkDestroyImage(device, t->images[i].image, NULL);
        vkFreeMemory(device, t->images[i].memory, NULL);
    }
}

static bool create_color_set(void)
{
    VkDescriptorSetAllocateInfo info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                         .descriptorPool = descriptor_pool,
                                         .descriptorSetCount = 1,
                                         .pSetLayouts = &set_layout };
    VkDescriptorBufferInfo buffer = { color_readback, 0, VK_WHOLE_SIZE };
    VkWriteDescriptorSet write = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                   .dstBinding = 2,
                                   .descriptorCount = 1,
                                   .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                   .pBufferInfo = &buffer };

    if (!ok(vkAllocateDescriptorSets(device, &info, &color_set), "vkAllocateDescriptorSets"))
        return false;
    write.dstSet = color_set;
    vkUpdateDescriptorSets(device, 1, &write, 0, NULL);
    return true;
}

static void record_color_fill(VkCommandBuffer cmd, const struct color_formats *f,
                              const struct color_target *t, VkPipeline pipeline)
{
    VkImageMemoryBarrier to_general[2 * IMAGES];
    uint32_t i, l;

    for (i = 0; i < 2 * IMAGES; i++)
        to_general[i] = (VkImageMemoryBarrier){
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            .newLayout = VK_IMAGE_LAYOUT_GENERAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = i < IMAGES ? t->bits[i].image : t->images[i - IMAGES].image,
            .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, t->layers }
        };
    vkCmdPipelineBarrier(
        cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL,
        0, NULL, 2 * IMAGES, to_general);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    set_area(cmd, t->width, t->height);
    for (i = 0; i < IMAGES; i++)
        for (l = 0; l < t->layers; l++)
        {
            uint32_t push[4] = { (i * t->layers + l) * t->width * t->height, t->width, f->shift,
                                 f->exponent };
            VkRenderingAttachmentInfo attachment = {
                .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                .imageView = t->draw[i][l],
                .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
                .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                .storeOp = VK_ATTACHMENT_STORE_OP_STORE
            };
            VkRenderingInfo rendering = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                                          .renderArea = { .extent = { t->width, t->height } },
                                          .layerCount = 1,
                                          .colorAttachmentCount = 1,
                                          .pColorAttachments = &attachment };

            vkCmdBeginRendering(cmd, &rendering);
            vkCmdPushConstants(cmd, fill_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push),
                               push);
            vkCmdDraw(cmd, 3, 1, 0, 0);
            vkCmdEndRendering(cmd);
        }
}

/* Copies <r> between images, after the copies before it. */
static void record_color_copy(VkCommandBuffer cmd, VkImage src, VkImage dst,
                              const struct region *r)
{
    VkImageCopy copy = {
        .srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, r->src_layer, r->layers },
        .srcOffset = { (int32_t)r->src_x, (int32_t)r->src_y, 0 },
        .dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, r->dst_layer, r->layers },
        .dstOffset = { (int32_t)r->dst_x, (int32_t)r->dst_y, 0 },
        .extent = { r->width, r->height, 1 }
    };

    barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
    vkCmdCopyImage(cmd, src, VK_IMAGE_LAYOUT_GENERAL, dst, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
}

static bool run_color_copy(const struct color_formats *f, const struct color_target *t,
                           const struct region *region, VkPipeline pipeline)
{
    const struct region all = { .width = t->width, .height = t->height, .layers = t->layers };
    uint32_t push[4] = { t->width, t->height, t->samples, 0 };
    VkCommandBuffer cmd;

    if (!begin_commands(&cmd)) return false;
    record_color_fill(cmd, f, t, pipeline);
    barrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
    record_color_copy(cmd, t->bits[0].image, t->images[0].image, &all);
    record_color_copy(cmd, t->bits[1].image, t->images[1].image, &all);
    record_color_copy(cmd, t->images[0].image, t->images[1].image, region);
    record_color_copy(cmd, t->images[1].image, t->bits[1].image, &all);
    barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, color_read_pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, read_layout, 0, 1, &color_set, 0,
                            NULL);
    vkCmdPushConstants(cmd, read_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), push);
    vkCmdDispatch(cmd, t->width / 8, t->height / 8, t->layers);
    barrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
            VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
    return submit_and_wait(cmd);
}

/* Prints the result line of the case; returns whether every sample of the
 * destination has the bits it should. */
static bool compare_color(const struct color_formats *f, const char *name,
                          const struct color_target *t, const struct region *r)
{
    const uint32_t layer_texels = t->width * t->height;
    uint32_t wrong = 0, l, x, y, s;
    const uint32_t *got = color_readback_map;
    char first[160] = "";

    for (l = 0; l < t->layers; l++)
        for (y = 0; y < t->height; y++)
            for (x = 0; x < t->width; x++)
            {
                /* The unsigned differences are large for texels before the region. */
                bool copied = l - r->dst_layer < r->layers && y - r->dst_y < r->height &&
                              x - r->dst_x < r->width;
                uint32_t texel =
                    copied ? (l - r->dst_layer + r->src_layer) * layer_texels +
                                 (y - r->dst_y + r->src_y) * t->width + x - r->dst_x + r->src_x
                           : (t->layers + l) * layer_texels + y * t->width + x;

                for (s = 0; s < t->samples; s++, got++)
                {
                    uint32_t want = color_bits(f, texel * MAX_SAMPLES + s);

                    if (*got == want) continue;
                    if (!wrong++)
                        snprintf(first, sizeof(first),
                                 "; first at layer %u texel %u,%u sample %u: %#x for %#x", l, x, y,
                                 s, *got, want);
                }
            }
    if (!wrong)
        printf("vkmsaspectcopy: %s, %s, %u samples: ok\n", f->name, name, t->samples);
    else
        printf("vkmsaspectcopy: %s, %s, %u samples: %u samples wrong%s\n", f->name, name,
               t->samples, wrong, first);
    return !wrong;
}

/* Returns the number of failed color cases, or -1 if one could not run. */
static int run_color_case(const struct color_formats *f, const char *name, struct color_target t,
                          const struct region *region, VkPipeline pipeline)
{
    bool passed;

    if (!create_color_target(f, &t)) return -1;
    memset(color_readback_map, 0xa5, (size_t)t.width * t.height * t.layers * t.samples * 4);
    if (!run_color_copy(f, &t, region, pipeline)) return -1;
    passed = compare_color(f, name, &t, region);
    destroy_color_target(&t);
    return !passed;
}

/* The color cases of a sample count. Returns as run_color_case does. */
static int run_color_cases(VkSampleCountFlagBits samples)
{
    const struct color_target small = { samples, SIZE, SIZE, LAYERS },
                              large = { samples, LARGE_WIDTH, LARGE_HEIGHT(samples), 1 };
    const struct region whole = { .width = SIZE, .height = SIZE, .layers = LAYERS },
                        offset = { 0, 0, 2, 3, 1, 7, 5, 6, 9, 1 },
                        all_large = { .width = large.width, .height = large.height, .layers = 1 };
    VkPipeline bits32, bits16;
    int failed = 0, result;
    size_t i;

    if (!create_fill_pipeline(samples, VK_FORMAT_R32_UINT, &bits32) ||
        !create_fill_pipeline(samples, VK_FORMAT_R16_UINT, &bits16))
        return -1;
    for (i = 0; i < sizeof(color_formats) / sizeof(color_formats[0]); i++)
    {
        const struct color_formats *f = &color_formats[i];
        VkPipeline pipeline = f->bits == VK_FORMAT_R16_UINT ? bits16 : bits32;

        if ((result = run_color_case(f, "whole", small, &whole, pipeline)) < 0) return -1;
        failed += result;
        if ((result = run_color_case(f, "offset", small, &offset, pipeline)) < 0) return -1;
        failed += result;
    }
    result = run_color_case(&color_formats[0], "large", large, &all_large, bits32);
    return result < 0 ? -1 : failed + result;
}

int main(int argc, char **argv)
{
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                              .pApplicationName = "mach9 vkmsaspectcopy",
                              .apiVersion = VK_API_VERSION_1_3 };
    VkInstanceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                                  .pApplicationInfo = &app };
    static struct samples initial, drawn, expected;
    PFN_vkGetInstanceProcAddr get_instance_proc;
    PFN_vkCreateInstance create_instance;
    uint32_t samples;
    void *loader;
    int failed = 0;
    size_t i;

    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc != 2)
    {
        printf("usage: %s <libvulkan.1.dylib>\n", argv[0]);
        return 2;
    }
    signal(SIGALRM, on_alarm);
    alarm(WATCHDOG_SECONDS);
    if (!(loader = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL)))
    {
        printf("vkmsaspectcopy: cannot load %s: %s\n", argv[1], dlerror());
        return 2;
    }
    get_instance_proc = (PFN_vkGetInstanceProcAddr)dlsym(loader, "vkGetInstanceProcAddr");
    if (!get_instance_proc)
    {
        printf("vkmsaspectcopy: %s has no vkGetInstanceProcAddr\n", argv[1]);
        return 2;
    }
    create_instance = (PFN_vkCreateInstance)get_instance_proc(NULL, "vkCreateInstance");
    if (!create_instance || !ok(create_instance(&info, NULL, &instance), "vkCreateInstance"))
        return 2;
#define LOAD(name)                                                                                 \
    if (!(name = (PFN_##name)get_instance_proc(instance, #name)))                                  \
    {                                                                                              \
        printf("vkmsaspectcopy: the loader has no %s\n", #name);                                   \
        return 2;                                                                                  \
    }
    FUNCS(LOAD)
#undef LOAD
    if (!create_device() ||
        !create_readback(sizeof(struct samples), &readback, (void **)&readback_map) ||
        !create_readback(COLOR_READBACK_SIZE, &color_readback, (void **)&color_readback_map) ||
        !create_layouts() || !create_color_set() ||
        !create_shader(vkmsaspectcopy_vert, sizeof(vkmsaspectcopy_vert), &vert) ||
        !create_shader(vkmsaspectcopy_frag, sizeof(vkmsaspectcopy_frag), &frag) ||
        !create_shader(vkmsaspectcopy_color_frag, sizeof(vkmsaspectcopy_color_frag),
                       &color_frag) ||
        !create_read_pipeline(vkmsaspectcopy_comp, sizeof(vkmsaspectcopy_comp), &read_pipeline) ||
        !create_read_pipeline(vkmsaspectcopy_color_comp, sizeof(vkmsaspectcopy_color_comp),
                              &color_read_pipeline))
        return 2;
    if (!(sample_counts & VK_SAMPLE_COUNT_4_BIT))
    {
        printf("vkmsaspectcopy: no 4 samples for depth and stencil, only %#x\n", sample_counts);
        return 2;
    }

    fill(&initial);
    for (samples = 2; samples <= MAX_SAMPLES; samples *= 2)
    {
        struct target target = { .samples = (VkSampleCountFlagBits)samples };

        if (!(sample_counts & samples)) continue;
        if (!create_target(&target)) return 2;
        for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
        {
            drawn = initial;
            if (cases[i].passes) apply_passes(&drawn);
            expected = drawn;
            apply(&cases[i], &drawn, &expected);
            memset(readback_map, 0xff, sizeof(*readback_map));
            if (!run_copies(&target, &cases[i])) return 2;
            if (!compare(&cases[i], samples, &expected)) failed++;
        }
    }
    for (samples = 2; samples <= MAX_SAMPLES; samples *= 2)
    {
        int result = color_sample_counts & samples
                         ? run_color_cases((VkSampleCountFlagBits)samples)
                         : 0;

        if (result < 0) return 2;
        failed += result;
    }
    if (failed)
        printf("vkmsaspectcopy: FAIL, %d cases failed\n", failed);
    else
        printf("vkmsaspectcopy: PASS\n");
    /* The process exits without destroying the rest. */
    return failed ? 1 : 0;
}
