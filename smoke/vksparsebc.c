/*
 * vksparsebc <libvulkan.1.dylib>: check sparse residency images of
 * block-compressed formats, which vkd3d-proton makes D3D12's reserved BC
 * textures of. The cases:
 *
 *   shape       every BC format has one sparse block shape for 2D images,
 *               the standard one, which D3D12's tiles have
 *   <format> tile
 *               an image of 1024x1024 texels, two layers and all levels,
 *               with memory for one tile of one layer: a copy of the whole
 *               level writes that tile alone, sampling and copying it back
 *               give its blocks there and zero elsewhere, and the residency
 *               code says which texels have memory
 *   <format> tail
 *               the same for the mip tail of one layer
 *   <format> copy
 *               the mip tail of the layer without memory copied to that of
 *               the other one, which then holds zeros
 *   <format> move
 *               the tile's memory bound to another tile, whose texels are
 *               the old one's, and nothing left where it was
 *
 * The formats are BC1 and BC7, with blocks of 8 and 16 bytes. The images are
 * sRGB and sampled through a UNORM view, as D3D12's typeless ones are.
 *
 * Prints a line per case. Exits with 2 as soon as a case cannot run, a failed
 * setup, submit or wait included, or when the watchdog ends it, else with 1
 * when a case gave a wrong result, 0 otherwise. Build it against the Vulkan
 * headers (-I) the loader was built with.
 */
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <dlfcn.h>
#include <math.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "vksparsebc.comp.h"

#define SIZE 1024
#define BLOCKS (SIZE / 4)
#define LAYERS 2
#define LEVELS 11
#define PAGE 65536
/* The layer whose tiles get memory; the other one never has any. */
#define LAYER 1
/* The tile that gets memory first, in tiles. */
#define TILE_X 1
#define TILE_Y 2
#define MAX_TAIL_PAGES 8
#define WAIT_NS 3000000000ull
/* Above the wait, so work that does not end is reported as such. */
#define WATCHDOG_SECONDS 5

#define FUNCS(X)                                                                                   \
    X(vkEnumeratePhysicalDevices)                                                                  \
    X(vkGetPhysicalDeviceFeatures)                                                                 \
    X(vkGetPhysicalDeviceProperties)                                                               \
    X(vkGetPhysicalDeviceMemoryProperties)                                                         \
    X(vkGetPhysicalDeviceQueueFamilyProperties)                                                    \
    X(vkGetPhysicalDeviceImageFormatProperties)                                                    \
    X(vkGetPhysicalDeviceSparseImageFormatProperties2)                                             \
    X(vkCreateDevice)                                                                              \
    X(vkGetDeviceQueue)                                                                            \
    X(vkCreateBuffer)                                                                              \
    X(vkGetBufferMemoryRequirements)                                                               \
    X(vkBindBufferMemory)                                                                          \
    X(vkCreateImage)                                                                               \
    X(vkGetImageMemoryRequirements)                                                                \
    X(vkGetImageSparseMemoryRequirements)                                                          \
    X(vkCreateImageView)                                                                           \
    X(vkCreateSampler)                                                                             \
    X(vkAllocateMemory)                                                                            \
    X(vkMapMemory)                                                                                 \
    X(vkCreateDescriptorSetLayout)                                                                 \
    X(vkCreateDescriptorPool)                                                                      \
    X(vkAllocateDescriptorSets)                                                                    \
    X(vkUpdateDescriptorSets)                                                                      \
    X(vkCreatePipelineLayout)                                                                      \
    X(vkCreateShaderModule)                                                                        \
    X(vkCreateComputePipelines)                                                                    \
    X(vkCreateCommandPool)                                                                         \
    X(vkAllocateCommandBuffers)                                                                    \
    X(vkBeginCommandBuffer)                                                                        \
    X(vkEndCommandBuffer)                                                                          \
    X(vkCreateFence)                                                                               \
    X(vkWaitForFences)                                                                             \
    X(vkQueueSubmit)                                                                               \
    X(vkQueueBindSparse)                                                                           \
    X(vkCmdBindPipeline)                                                                           \
    X(vkCmdBindDescriptorSets)                                                                     \
    X(vkCmdPushConstants)                                                                          \
    X(vkCmdDispatch)                                                                               \
    X(vkCmdCopyBufferToImage)                                                                      \
    X(vkCmdCopyImage)                                                                              \
    X(vkCmdCopyImageToBuffer)                                                                      \
    X(vkCmdPipelineBarrier)

#define DECLARE(name) static PFN_##name name;
FUNCS(DECLARE)
#undef DECLARE

struct format
{
    const char *name;
    VkFormat image, view;
    uint32_t block_size;
    /* The standard sparse block in texels. */
    uint32_t tile_width, tile_height;
};

static const struct format formats[] = {
    { "BC1", VK_FORMAT_BC1_RGBA_SRGB_BLOCK, VK_FORMAT_BC1_RGBA_UNORM_BLOCK, 8, 512, 256 },
    { "BC7", VK_FORMAT_BC7_SRGB_BLOCK, VK_FORMAT_BC7_UNORM_BLOCK, 16, 256, 256 },
};

struct params
{
    uint32_t blocks_x, blocks_y, level, layer;
};

/* A sampled color, with 1 as alpha where the residency code says that the
 * texel has memory (vksparsebc.comp). */
struct texel
{
    float r, g, b, resident;
};

struct image
{
    const struct format *format;
    VkImage image;
    VkDeviceMemory memory;
    VkDescriptorSet set;
    VkSparseImageMemoryRequirements sparse;
};

static VkInstance instance;
static VkPhysicalDevice physical;
static VkPhysicalDeviceMemoryProperties memory_properties;
static uint32_t queue_family;
static VkDevice device;
static VkQueue queue;
static VkCommandPool command_pool;
static VkDescriptorPool descriptor_pool;
static VkDescriptorSetLayout set_layout;
static VkPipelineLayout pipeline_layout;
static VkPipeline pipeline;
static VkSampler sampler;

/* The blocks a level is filled from, those copied back, and its samples. */
static VkBuffer upload, readback, samples;
static uint8_t *upload_map, *readback_map;
static struct texel *samples_map;

static bool ok(VkResult result, const char *what)
{
    if (result == VK_SUCCESS) return true;
    printf("vksparsebc: %s failed: %d\n", what, (int)result);
    return false;
}

static void on_alarm(int sig)
{
    static const char text[] = "vksparsebc: no result within the watchdog's limit\n";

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
        printf("vksparsebc: no memory type with flags %#x in %#x\n", flags, req.memoryTypeBits);
        return false;
    }
    info.memoryTypeIndex = i;
    return ok(vkAllocateMemory(device, &info, NULL, out), "vkAllocateMemory");
}

/* Every BC format, in the order of their values. */
static bool check_shapes(void)
{
    uint32_t wrong = 0, format;

    for (format = VK_FORMAT_BC1_RGB_UNORM_BLOCK; format <= VK_FORMAT_BC7_SRGB_BLOCK; format++)
    {
        bool small = format <= VK_FORMAT_BC1_RGBA_SRGB_BLOCK ||
                     format == VK_FORMAT_BC4_UNORM_BLOCK || format == VK_FORMAT_BC4_SNORM_BLOCK;
        VkPhysicalDeviceSparseImageFormatInfo2 info = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SPARSE_IMAGE_FORMAT_INFO_2,
            .format = (VkFormat)format,
            .type = VK_IMAGE_TYPE_2D,
            .samples = VK_SAMPLE_COUNT_1_BIT,
            .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
            .tiling = VK_IMAGE_TILING_OPTIMAL
        };
        VkSparseImageFormatProperties2 props = {
            .sType = VK_STRUCTURE_TYPE_SPARSE_IMAGE_FORMAT_PROPERTIES_2
        };
        const VkExtent3D *shape = &props.properties.imageGranularity;
        VkImageFormatProperties image_props;
        uint32_t count = 1;
        VkResult res;

        res = vkGetPhysicalDeviceImageFormatProperties(
            physical, info.format, info.type, info.tiling, info.usage,
            VK_IMAGE_CREATE_SPARSE_BINDING_BIT | VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT, &image_props);
        vkGetPhysicalDeviceSparseImageFormatProperties2(physical, &info, &count, &props);
        if (res == VK_SUCCESS && count == 1 && !props.properties.flags &&
            props.properties.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT &&
            shape->width == (small ? 512 : 256) && shape->height == 256 && shape->depth == 1)
            continue;
        printf("vksparsebc: format %u: result %d, %u shapes, %ux%ux%u, flags %#x\n", format,
               (int)res, count, shape->width, shape->height, shape->depth, props.properties.flags);
        wrong++;
    }
    if (wrong)
        printf("vksparsebc: shape: %u BC formats without the standard sparse block shape\n", wrong);
    else
        printf("vksparsebc: shape: ok\n");
    return !wrong;
}

static bool create_device(void)
{
    float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                           .queueCount = 1,
                                           .pQueuePriorities = &priority };
    VkPhysicalDeviceFeatures features, enabled = { .sparseBinding = VK_TRUE,
                                                   .sparseResidencyImage2D = VK_TRUE,
                                                   .shaderResourceResidency = VK_TRUE };
    VkDeviceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                .queueCreateInfoCount = 1,
                                .pQueueCreateInfos = &queue_info,
                                .pEnabledFeatures = &enabled };
    VkCommandPoolCreateInfo pool = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    const VkQueueFlags flags = VK_QUEUE_COMPUTE_BIT | VK_QUEUE_SPARSE_BINDING_BIT;
    VkQueueFamilyProperties families[16];
    VkPhysicalDeviceProperties props;
    uint32_t count = 1;
    VkResult res;

    res = vkEnumeratePhysicalDevices(instance, &count, &physical);
    if ((res != VK_SUCCESS && res != VK_INCOMPLETE) || !count)
    {
        printf("vksparsebc: no Vulkan device, result %d\n", (int)res);
        return false;
    }
    vkGetPhysicalDeviceProperties(physical, &props);
    vkGetPhysicalDeviceMemoryProperties(physical, &memory_properties);
    printf("vksparsebc: device %s, driverVersion %#x\n", props.deviceName, props.driverVersion);
    vkGetPhysicalDeviceFeatures(physical, &features);
    if (!features.sparseBinding || !features.sparseResidencyImage2D ||
        !features.shaderResourceResidency)
    {
        printf("vksparsebc: the device has no sparse residency of 2D images\n");
        return false;
    }
    count = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    for (queue_family = 0; queue_family < count; queue_family++)
        if ((families[queue_family].queueFlags & flags) == flags) break;
    if (queue_family == count)
    {
        printf("vksparsebc: no queue family with compute and sparse binding\n");
        return false;
    }
    queue_info.queueFamilyIndex = queue_family;
    pool.queueFamilyIndex = queue_family;
    if (!ok(vkCreateDevice(physical, &info, NULL, &device), "vkCreateDevice")) return false;
    vkGetDeviceQueue(device, queue_family, 0, &queue);
    return ok(vkCreateCommandPool(device, &pool, NULL, &command_pool), "vkCreateCommandPool");
}

static bool create_buffer(VkDeviceSize size, VkBufferUsageFlags usage, VkBuffer *buffer, void **map)
{
    VkBufferCreateInfo info = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                .size = size,
                                .usage = usage };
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

static bool create_pipeline(void)
{
    VkDescriptorSetLayoutBinding bindings[2] = {
        { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL }
    };
    VkDescriptorSetLayoutCreateInfo set_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 2,
        .pBindings = bindings
    };
    VkDescriptorPoolSize sizes[2] = { { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2 },
                                      { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2 } };
    VkDescriptorPoolCreateInfo pool = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                        .maxSets = 2,
                                        .poolSizeCount = 2,
                                        .pPoolSizes = sizes };
    VkPushConstantRange range = { VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(struct params) };
    VkPipelineLayoutCreateInfo layout = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                          .setLayoutCount = 1,
                                          .pSetLayouts = &set_layout,
                                          .pushConstantRangeCount = 1,
                                          .pPushConstantRanges = &range };
    VkShaderModuleCreateInfo module = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                        .codeSize = sizeof(vksparsebc_comp),
                                        .pCode = vksparsebc_comp };
    VkComputePipelineCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                   .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                   .pName = "main" }
    };
    VkSamplerCreateInfo sampler_info = { .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
                                         .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                         .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                         .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                         .maxLod = VK_LOD_CLAMP_NONE };

    if (!ok(vkCreateDescriptorSetLayout(device, &set_info, NULL, &set_layout),
            "vkCreateDescriptorSetLayout") ||
        !ok(vkCreateDescriptorPool(device, &pool, NULL, &descriptor_pool),
            "vkCreateDescriptorPool") ||
        !ok(vkCreatePipelineLayout(device, &layout, NULL, &pipeline_layout),
            "vkCreatePipelineLayout") ||
        !ok(vkCreateShaderModule(device, &module, NULL, &info.stage.module),
            "vkCreateShaderModule") ||
        !ok(vkCreateSampler(device, &sampler_info, NULL, &sampler), "vkCreateSampler"))
        return false;
    info.layout = pipeline_layout;
    return ok(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &info, NULL, &pipeline),
              "vkCreateComputePipelines");
}

/* An image without memory, its view, and memory for a tile and its mip tail. */
static bool create_image(const struct format *format, struct image *image)
{
    VkImageCreateInfo info = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                               .flags = VK_IMAGE_CREATE_SPARSE_BINDING_BIT |
                                        VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT |
                                        VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT,
                               .imageType = VK_IMAGE_TYPE_2D,
                               .format = format->image,
                               .extent = { SIZE, SIZE, 1 },
                               .mipLevels = LEVELS,
                               .arrayLayers = LAYERS,
                               .samples = VK_SAMPLE_COUNT_1_BIT,
                               .tiling = VK_IMAGE_TILING_OPTIMAL,
                               .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                        VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                        VK_IMAGE_USAGE_SAMPLED_BIT };
    VkImageViewCreateInfo view = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                   .viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY,
                                   .format = format->view,
                                   .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, LEVELS, 0,
                                                         LAYERS } };
    VkDescriptorSetAllocateInfo set = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                        .descriptorPool = descriptor_pool,
                                        .descriptorSetCount = 1,
                                        .pSetLayouts = &set_layout };
    VkDescriptorImageInfo image_info = { .sampler = sampler,
                                         .imageLayout = VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorBufferInfo buffer_info = { samples, 0, VK_WHOLE_SIZE };
    VkMemoryRequirements req;
    uint32_t count = 1;

    image->format = format;
    if (!ok(vkCreateImage(device, &info, NULL, &image->image), "vkCreateImage")) return false;
    vkGetImageMemoryRequirements(device, image->image, &req);
    vkGetImageSparseMemoryRequirements(device, image->image, &count, &image->sparse);
    if (count != 1 || req.alignment != PAGE || image->sparse.imageMipTailSize % PAGE ||
        !image->sparse.imageMipTailSize || image->sparse.imageMipTailSize > MAX_TAIL_PAGES * PAGE ||
        image->sparse.formatProperties.imageGranularity.width != format->tile_width ||
        image->sparse.formatProperties.imageGranularity.height != format->tile_height)
    {
        printf("vksparsebc: %s: %u sparse requirements, alignment %llu, tile %ux%u, mip tail of "
               "%llu bytes\n",
               format->name, count, (unsigned long long)req.alignment,
               image->sparse.formatProperties.imageGranularity.width,
               image->sparse.formatProperties.imageGranularity.height,
               (unsigned long long)image->sparse.imageMipTailSize);
        return false;
    }
    req.size = PAGE + image->sparse.imageMipTailSize;
    if (!allocate(req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &image->memory)) return false;
    view.image = image->image;
    if (!ok(vkCreateImageView(device, &view, NULL, &image_info.imageView), "vkCreateImageView") ||
        !ok(vkAllocateDescriptorSets(device, &set, &image->set), "vkAllocateDescriptorSets"))
        return false;
    VkWriteDescriptorSet writes[2] = {
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
          .dstSet = image->set,
          .dstBinding = 0,
          .descriptorCount = 1,
          .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
          .pImageInfo = &image_info },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
          .dstSet = image->set,
          .dstBinding = 1,
          .descriptorCount = 1,
          .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
          .pBufferInfo = &buffer_info },
    };
    vkUpdateDescriptorSets(device, 2, writes, 0, NULL);
    return true;
}

static uint32_t level_blocks(uint32_t level)
{
    uint32_t size = SIZE >> level;

    return size > 4 ? size / 4 : 1;
}

/* The RGB565 color of block <x>, <y> of <level>: its blue is never 0. */
static uint32_t block_color(uint32_t level, uint32_t x, uint32_t y)
{
    return (((y * BLOCKS + x) * 40503u + level * 977u) & 0xffff) | 1;
}

/* A block whose texels all have the RGB565 color <color>. */
static void encode_block(uint32_t block_size, uint32_t color, uint8_t *block)
{
    uint32_t r = color >> 11, g = color >> 5 & 63, b = color & 31;
    uint64_t low;

    memset(block, 0, block_size);
    if (block_size == 8)
    {
        /* BC1: the first of two colors, and index 0 for every texel. */
        block[0] = (uint8_t)color;
        block[1] = (uint8_t)(color >> 8);
        return;
    }
    /* BC7 mode 6: a one after six zeros, two endpoints of 7 bits for each of
     * red, green, blue and alpha, and a shared low bit for each endpoint. All
     * indices are 0, so the second endpoint is unused. */
    low = 1ull << 6 | (uint64_t)(r << 2) << 7 | (uint64_t)(g << 1) << 21 |
          (uint64_t)(b << 2) << 35 | 127ull << 49 | 1ull << 63;
    memcpy(block, &low, sizeof(low));
}

static struct texel decoded_color(uint32_t block_size, uint32_t color)
{
    uint32_t r = color >> 11, g = color >> 5 & 63, b = color & 31;

    if (block_size == 8)
        return (struct texel){ (float)r / 31, (float)g / 63, (float)b / 31, 1.0f };
    return (struct texel){ (float)(r << 3 | 1) / 255, (float)(g << 2 | 1) / 255,
                           (float)(b << 3 | 1) / 255, 1.0f };
}

static bool wait_fence(VkFence fence, const char *what)
{
    return ok(vkWaitForFences(device, 1, &fence, VK_TRUE, WAIT_NS), what);
}

/* Bind <memory> at <offset>, or no memory, to one tile of level 0 of LAYER,
 * and with <tail> to the layer's whole mip tail instead. */
static bool bind(const struct image *image, bool tail, uint32_t x, uint32_t y,
                 VkDeviceMemory memory, VkDeviceSize offset)
{
    const struct format *format = image->format;
    VkSparseImageMemoryBind tile = {
        .subresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, LAYER },
        .offset = { (int32_t)(x * format->tile_width), (int32_t)(y * format->tile_height), 0 },
        .extent = { format->tile_width, format->tile_height, 1 },
        .memory = memory,
        .memoryOffset = offset
    };
    VkSparseMemoryBind opaque = { .resourceOffset = image->sparse.imageMipTailOffset +
                                                    LAYER * image->sparse.imageMipTailStride,
                                  .size = image->sparse.imageMipTailSize,
                                  .memory = memory,
                                  .memoryOffset = offset };
    VkSparseImageMemoryBindInfo tile_info = { image->image, 1, &tile };
    VkSparseImageOpaqueMemoryBindInfo tail_info = { image->image, 1, &opaque };
    VkBindSparseInfo info = { .sType = VK_STRUCTURE_TYPE_BIND_SPARSE_INFO,
                              .imageOpaqueBindCount = tail ? 1 : 0,
                              .pImageOpaqueBinds = &tail_info,
                              .imageBindCount = tail ? 0 : 1,
                              .pImageBinds = &tile_info };
    VkFenceCreateInfo fence_info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkFence fence;

    return ok(vkCreateFence(device, &fence_info, NULL, &fence), "vkCreateFence") &&
           ok(vkQueueBindSparse(queue, 1, &info, fence), "vkQueueBindSparse") &&
           wait_fence(fence, "vkWaitForFences of a sparse bind");
}

static void barrier(VkCommandBuffer cmd)
{
    VkMemoryBarrier memory = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                               .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                               .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT |
                                                VK_ACCESS_MEMORY_WRITE_BIT };

    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                         VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1,
                         &memory, 0, NULL, 0, NULL);
}

/* What run_level writes to LAYER first. */
enum source
{
    NOTHING,
    BLOCK_COLORS,
    OTHER_LAYER
};

/* Write the blocks of <level> or the level of layer 0 to all of the level in
 * LAYER. Then sample the level in <layer>, and copy it back from there. */
static bool run_level(const struct image *image, uint32_t level, uint32_t layer, enum source source)
{
    VkCommandBufferAllocateInfo allocate_info = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = command_pool,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
        .commandBufferCount = 1
    };
    VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                       .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    VkFenceCreateInfo fence_info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    uint32_t blocks = level_blocks(level), size = SIZE >> level, x, y;
    struct params params = { blocks, blocks, level, layer };
    VkBufferImageCopy copy = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, level, LAYER, 1 },
                               .imageExtent = { size, size, 1 } };
    VkImageCopy layer_copy = { .srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, level, 0, 1 },
                               .dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, level, LAYER, 1 },
                               .extent = { size, size, 1 } };
    VkCommandBuffer cmd;
    VkFence fence;

    for (y = 0; source == BLOCK_COLORS && y < blocks; y++)
        for (x = 0; x < blocks; x++)
            encode_block(image->format->block_size, block_color(level, x, y),
                         upload_map + (y * blocks + x) * image->format->block_size);
    memset(readback_map, 0xff, blocks * blocks * image->format->block_size);
    memset(samples_map, 0xff, blocks * blocks * sizeof(*samples_map));

    if (!ok(vkAllocateCommandBuffers(device, &allocate_info, &cmd), "vkAllocateCommandBuffers") ||
        !ok(vkBeginCommandBuffer(cmd, &begin), "vkBeginCommandBuffer"))
        return false;
    if (source == BLOCK_COLORS)
        vkCmdCopyBufferToImage(cmd, upload, image->image, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
    if (source == OTHER_LAYER)
        vkCmdCopyImage(cmd, image->image, VK_IMAGE_LAYOUT_GENERAL, image->image,
                       VK_IMAGE_LAYOUT_GENERAL, 1, &layer_copy);
    barrier(cmd);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_layout, 0, 1, &image->set,
                            0, NULL);
    vkCmdPushConstants(cmd, pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(params),
                       &params);
    vkCmdDispatch(cmd, (blocks + 7) / 8, (blocks + 7) / 8, 1);
    copy.imageSubresource.baseArrayLayer = layer;
    vkCmdCopyImageToBuffer(cmd, image->image, VK_IMAGE_LAYOUT_GENERAL, readback, 1, &copy);
    barrier(cmd);
    if (!ok(vkEndCommandBuffer(cmd), "vkEndCommandBuffer") ||
        !ok(vkCreateFence(device, &fence_info, NULL, &fence), "vkCreateFence"))
        return false;
    VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                            .commandBufferCount = 1,
                            .pCommandBuffers = &cmd };
    return ok(vkQueueSubmit(queue, 1, &submit, fence), "vkQueueSubmit") &&
           wait_fence(fence, "vkWaitForFences");
}

/* The image layout every step uses. */
static bool to_general(const struct image *image)
{
    VkCommandBufferAllocateInfo allocate_info = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = command_pool,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
        .commandBufferCount = 1
    };
    VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                       .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    VkImageMemoryBarrier transition = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                        .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                                        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                                        .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                        .image = image->image,
                                        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, LEVELS,
                                                              0, LAYERS } };
    VkCommandBuffer cmd;

    if (!ok(vkAllocateCommandBuffers(device, &allocate_info, &cmd), "vkAllocateCommandBuffers") ||
        !ok(vkBeginCommandBuffer(cmd, &begin), "vkBeginCommandBuffer"))
        return false;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                         0, NULL, 0, NULL, 1, &transition);
    if (!ok(vkEndCommandBuffer(cmd), "vkEndCommandBuffer")) return false;
    VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                            .commandBufferCount = 1,
                            .pCommandBuffers = &cmd };
    return ok(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE), "vkQueueSubmit");
}

struct counts
{
    uint32_t color, code, copied, checked;
};

/* Count what the last run_level got wrong. Block <x>, <y> has the color of
 * block <x> + dx, <y> + dy of the level when it is in the rectangle at
 * <left>, <top> of <width> x <height> blocks, and no memory otherwise. */
static void compare(const struct format *format, uint32_t level, uint32_t left, uint32_t top,
                    uint32_t width, uint32_t height, uint32_t dx, uint32_t dy, struct counts *wrong)
{
    uint32_t blocks = level_blocks(level), x, y;

    for (y = 0; y < blocks; y++)
        for (x = 0; x < blocks; x++)
        {
            bool mapped = x - left < width && y - top < height;
            const struct texel *got = &samples_map[y * blocks + x];
            struct texel want = { 0 };
            uint8_t block[16] = { 0 };

            if (mapped)
            {
                uint32_t color = block_color(level, x + dx, y + dy);
                want = decoded_color(format->block_size, color);
                encode_block(format->block_size, color, block);
            }
            wrong->color += !(fabsf(got->r - want.r) < 0.003f && fabsf(got->g - want.g) < 0.003f &&
                              fabsf(got->b - want.b) < 0.003f);
            wrong->code += got->resident != want.resident;
            wrong->copied += memcmp(readback_map + (y * blocks + x) * format->block_size, block,
                                    format->block_size) != 0;
            wrong->checked++;
        }
}

/* Count the blocks of the last run_level that are not zero, or have no memory. */
static void compare_zero(const struct format *format, uint32_t level, struct counts *wrong)
{
    static const uint8_t zero[16];
    uint32_t blocks = level_blocks(level), i;

    for (i = 0; i < blocks * blocks; i++)
    {
        const struct texel *got = &samples_map[i];

        wrong->color += got->r != 0.0f || got->g != 0.0f || got->b != 0.0f;
        wrong->code += !got->resident;
        wrong->copied +=
            memcmp(readback_map + i * format->block_size, zero, format->block_size) != 0;
        wrong->checked++;
    }
}

/* Prints the result line of a case; returns whether it passed. */
static bool report(const struct format *format, const char *name, const struct counts *wrong)
{
    if (!wrong->color && !wrong->code && !wrong->copied)
    {
        printf("vksparsebc: %s %s: ok\n", format->name, name);
        return true;
    }
    printf("vksparsebc: %s %s: of %u blocks, %u sampled a wrong color, %u a wrong residency code, "
           "%u copied wrong\n",
           format->name, name, wrong->checked, wrong->color, wrong->code, wrong->copied);
    return false;
}

/* The cases of one format; adds those that failed to <failed>. */
static bool run_format(const struct format *format, int *failed)
{
    uint32_t width = format->tile_width / 4, height = format->tile_height / 4, level;
    struct counts tile = { 0 }, tail = { 0 }, copy = { 0 }, move = { 0 };
    struct image image;

    if (!create_image(format, &image) || !to_general(&image)) return false;

    if (!bind(&image, false, TILE_X, TILE_Y, image.memory, 0) ||
        !run_level(&image, 0, LAYER, BLOCK_COLORS))
        return false;
    compare(format, 0, TILE_X * width, TILE_Y * height, width, height, 0, 0, &tile);
    if (!run_level(&image, 0, 0, NOTHING)) return false;
    compare(format, 0, 0, 0, 0, 0, 0, 0, &tile);
    *failed += !report(format, "tile", &tile);

    if (!bind(&image, true, 0, 0, image.memory, PAGE)) return false;
    for (level = image.sparse.imageMipTailFirstLod; level < LEVELS; level++)
    {
        if (!run_level(&image, level, LAYER, BLOCK_COLORS)) return false;
        compare(format, level, 0, 0, BLOCKS, BLOCKS, 0, 0, &tail);
        if (!run_level(&image, level, 0, NOTHING)) return false;
        compare(format, level, 0, 0, 0, 0, 0, 0, &tail);
    }
    *failed += !report(format, "tail", &tail);

    for (level = image.sparse.imageMipTailFirstLod; level < LEVELS; level++)
    {
        if (!run_level(&image, level, LAYER, OTHER_LAYER)) return false;
        compare_zero(format, level, &copy);
    }
    *failed += !report(format, "copy", &copy);

    if (!bind(&image, false, TILE_X, TILE_Y, VK_NULL_HANDLE, 0) ||
        !bind(&image, false, 0, 0, image.memory, 0) || !run_level(&image, 0, LAYER, NOTHING))
        return false;
    compare(format, 0, 0, 0, width, height, TILE_X * width, TILE_Y * height, &move);
    *failed += !report(format, "move", &move);
    return true;
}

int main(int argc, char **argv)
{
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                              .pApplicationName = "mach9 vksparsebc",
                              .apiVersion = VK_API_VERSION_1_3 };
    VkInstanceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                                  .pApplicationInfo = &app };
    PFN_vkGetInstanceProcAddr get_instance_proc;
    PFN_vkCreateInstance create_instance;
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
        printf("vksparsebc: cannot load %s: %s\n", argv[1], dlerror());
        return 2;
    }
    get_instance_proc = (PFN_vkGetInstanceProcAddr)dlsym(loader, "vkGetInstanceProcAddr");
    if (!get_instance_proc)
    {
        printf("vksparsebc: %s has no vkGetInstanceProcAddr\n", argv[1]);
        return 2;
    }
    create_instance = (PFN_vkCreateInstance)get_instance_proc(NULL, "vkCreateInstance");
    if (!create_instance || !ok(create_instance(&info, NULL, &instance), "vkCreateInstance"))
        return 2;
#define LOAD(name)                                                                                 \
    if (!(name = (PFN_##name)get_instance_proc(instance, #name)))                                  \
    {                                                                                              \
        printf("vksparsebc: the loader has no %s\n", #name);                                       \
        return 2;                                                                                  \
    }
    FUNCS(LOAD)
#undef LOAD
    if (!create_device()) return 2;
    if (!check_shapes())
    {
        /* No image of a format without a shape can be created. */
        printf("vksparsebc: FAIL, no sparse images of BC formats\n");
        return 1;
    }
    if (!create_buffer(BLOCKS * BLOCKS * 16, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &upload,
                       (void **)&upload_map) ||
        !create_buffer(BLOCKS * BLOCKS * 16, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &readback,
                       (void **)&readback_map) ||
        !create_buffer(BLOCKS * BLOCKS * sizeof(struct texel), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                       &samples, (void **)&samples_map) ||
        !create_pipeline())
        return 2;
    for (i = 0; i < sizeof(formats) / sizeof(formats[0]); i++)
        if (!run_format(&formats[i], &failed)) return 2;
    if (failed)
        printf("vksparsebc: FAIL, %d cases failed\n", failed);
    else
        printf("vksparsebc: PASS\n");
    /* The process exits without destroying anything. */
    return failed ? 1 : 0;
}
