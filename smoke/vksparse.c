/*
 * vksparse <libvulkan.1.dylib>: check that a shader can use the texel and
 * the residency code of a sparse read after the branch that made the read
 * (#439). vksparse.comp reads a sparse R32_SFLOAT image as a sampled and as
 * a storage image, and compares against an ordinary D32_SFLOAT image, whose
 * texels are always resident. Only the first of the sparse image's two tiles
 * has memory; its first texels are 1 and 2, the depth image holds 0.5.
 *
 * The case runs on two devices, with nullDescriptor off and on. With it on,
 * KosmicKrisp puts every read into a branch of its own, whose end merges the
 * texel and the code as one vector, for which MSL has no type: Metal refused
 * the shader. With it off the shader compiled.
 *
 * Four invocations have to give, for a read of the first tile, the texel and
 * "resident", for one of the second, red 0 and "not resident", and for the
 * comparison 1 (0.25 < 0.5) or 0 (0.75 < 0.5) and "resident".
 *
 * The bind that gives the image its memory does so for a second storage image
 * and a sparse buffer too, as vkd3d-proton does for D3D12 tile mappings of
 * several resources in a row. KosmicKrisp has a read-only texture along with
 * each storage image. Metal stalls for 4 s, longer than WAIT_NS, when that is
 * mapped between the two images or between an image and the buffer.
 *
 * A third run reads a sparse image of 11x37 texels, all with memory, on a
 * device with nullDescriptor off. Metal's command queue timed out there on an
 * M5 Max with macOS 27.3, and the results stayed unwritten (#463).
 *
 * A fourth run reads a small level of two sparse images of 1x4097 texels with
 * all their levels and memory: one without storage usage as a sampled image,
 * one with it as a storage image. The smallest levels of such a Metal texture
 * are not resident when it has no shader write usage, on an M5 Max with macOS
 * 27.3.1 (#483): the sampled texels were 0 and both codes "not resident".
 *
 * A fifth run gives the tall images no memory. Copy, barrier and read share a
 * Metal encoder, where a barrier with device visibility alone let the read
 * return what was copied to a texture with shader write usage; the
 * residencyNonResidentStrict property promises 0.
 *
 * Prints a line per run and exits with 0 when all gave these values, 1 when
 * one gave another value or refused the shader, 2 when a case could not run.
 * A watchdog ends a run that has not finished within WATCHDOG_SECONDS with 2.
 * Build it against the Vulkan headers (-I) the loader was built with.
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

#include "vksparse.comp.h"

#define WATCHDOG_SECONDS 5
#define WAIT_NS 3000000000ull
#define INVOCATIONS 4
#define SMALL_WIDTH 11
#define SMALL_HEIGHT 37
#define TALL_HEIGHT 4097
#define TALL_LEVELS 13
#define TALL_LEVEL 10
#define FORMAT VK_FORMAT_R32_SFLOAT
#define USAGE                                                                                      \
    (VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)

#define SPARSE_FLAGS                                                                               \
    (VK_IMAGE_CREATE_SPARSE_BINDING_BIT | VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT)

#define FUNCS(X)                                                                                   \
    X(vkEnumeratePhysicalDevices)                                                                  \
    X(vkGetPhysicalDeviceProperties)                                                               \
    X(vkGetPhysicalDeviceMemoryProperties)                                                         \
    X(vkGetPhysicalDeviceQueueFamilyProperties)                                                    \
    X(vkGetPhysicalDeviceSparseImageFormatProperties)                                              \
    X(vkCreateDevice)                                                                              \
    X(vkGetDeviceQueue)                                                                            \
    X(vkCreateBuffer)                                                                              \
    X(vkGetBufferMemoryRequirements)                                                               \
    X(vkBindBufferMemory)                                                                          \
    X(vkCreateImage)                                                                               \
    X(vkGetImageMemoryRequirements)                                                                \
    X(vkGetImageSparseMemoryRequirements)                                                          \
    X(vkBindImageMemory)                                                                           \
    X(vkCreateImageView)                                                                           \
    X(vkCreateSampler)                                                                             \
    X(vkAllocateMemory)                                                                            \
    X(vkMapMemory)                                                                                 \
    X(vkCreateShaderModule)                                                                        \
    X(vkCreateDescriptorSetLayout)                                                                 \
    X(vkCreatePipelineLayout)                                                                      \
    X(vkCreateComputePipelines)                                                                    \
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
    X(vkQueueBindSparse)                                                                           \
    X(vkQueueSubmit)                                                                               \
    X(vkCmdPipelineBarrier)                                                                        \
    X(vkCmdCopyBufferToImage)                                                                      \
    X(vkCmdClearDepthStencilImage)                                                                 \
    X(vkCmdBindPipeline)                                                                           \
    X(vkCmdBindDescriptorSets)                                                                     \
    X(vkCmdPushConstants)                                                                          \
    X(vkCmdDispatch)

#define DECLARE(name) static PFN_##name name;
FUNCS(DECLARE)
#undef DECLARE

/* One Result of vksparse.comp. */
struct result
{
    float fetched[4], loaded[4], compared;
    uint32_t resident, bits, pad;
};

/* The sparse images a run reads. */
enum images
{
    TILES,
    SMALL,
    TALL,
    TALL_UNBOUND
};

/* The push constants of vksparse.comp. */
struct params
{
    int32_t second[2], tile_width;
};

static VkInstance instance;
static VkPhysicalDevice physical;
static VkPhysicalDeviceMemoryProperties memory_properties;
static uint32_t queue_family;
static VkExtent3D tile;
static VkDevice device;
static VkQueue queue;

static bool ok(VkResult result, const char *what)
{
    if (result == VK_SUCCESS) return true;
    printf("vksparse: %s failed: %d\n", what, (int)result);
    return false;
}

static void watchdog(int sig)
{
    static const char message[] = "vksparse: no result within the watchdog's limit\n";

    (void)sig;
    (void)write(STDOUT_FILENO, message, sizeof(message) - 1);
    _exit(2);
}

/* Picks the first device, a queue family with compute and sparse binding and
 * the tile size of the sparse image. */
static bool pick_device(void)
{
    const VkQueueFlags want = VK_QUEUE_COMPUTE_BIT | VK_QUEUE_SPARSE_BINDING_BIT;
    VkSparseImageFormatProperties sparse;
    VkPhysicalDeviceProperties props;
    VkQueueFamilyProperties families[16];
    uint32_t count = 1;
    VkResult res;

    res = vkEnumeratePhysicalDevices(instance, &count, &physical);
    if ((res != VK_SUCCESS && res != VK_INCOMPLETE) || !count)
    {
        printf("vksparse: no Vulkan device, result %d\n", (int)res);
        return false;
    }
    vkGetPhysicalDeviceProperties(physical, &props);
    vkGetPhysicalDeviceMemoryProperties(physical, &memory_properties);
    printf("vksparse: device %s, driverVersion %#x\n", props.deviceName, props.driverVersion);
    count = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    for (queue_family = 0; queue_family < count; queue_family++)
        if ((families[queue_family].queueFlags & want) == want) break;
    if (queue_family == count)
    {
        printf("vksparse: no queue family with compute and sparse binding\n");
        return false;
    }
    count = 1;
    vkGetPhysicalDeviceSparseImageFormatProperties(physical, FORMAT, VK_IMAGE_TYPE_2D,
                                                   VK_SAMPLE_COUNT_1_BIT, USAGE,
                                                   VK_IMAGE_TILING_OPTIMAL, &count, &sparse);
    if (!count)
    {
        printf("vksparse: no sparse R32_SFLOAT images\n");
        return false;
    }
    tile = sparse.imageGranularity;
    return true;
}

static bool create_device(bool null_descriptor)
{
    float priority = 1.0f;
    VkPhysicalDeviceRobustness2FeaturesEXT robustness = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT,
        .nullDescriptor = VK_TRUE
    };
    VkPhysicalDeviceFeatures features = { .shaderResourceResidency = VK_TRUE,
                                          .sparseBinding = VK_TRUE,
                                          .sparseResidencyImage2D = VK_TRUE };
    const char *extension = VK_EXT_ROBUSTNESS_2_EXTENSION_NAME;
    VkDeviceQueueCreateInfo queue_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                           .queueFamilyIndex = queue_family,
                                           .queueCount = 1,
                                           .pQueuePriorities = &priority };
    VkDeviceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                .pNext = null_descriptor ? &robustness : NULL,
                                .queueCreateInfoCount = 1,
                                .pQueueCreateInfos = &queue_info,
                                .enabledExtensionCount = null_descriptor ? 1 : 0,
                                .ppEnabledExtensionNames = &extension,
                                .pEnabledFeatures = &features };

    if (!ok(vkCreateDevice(physical, &info, NULL, &device), "vkCreateDevice")) return false;
    vkGetDeviceQueue(device, queue_family, 0, &queue);
    return true;
}

static bool allocate(const VkMemoryRequirements *req, VkDeviceSize size, VkMemoryPropertyFlags flags,
                     VkDeviceMemory *memory)
{
    VkMemoryAllocateInfo alloc = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                   .allocationSize = size };
    uint32_t i;

    for (i = 0; i < memory_properties.memoryTypeCount; i++)
        if ((req->memoryTypeBits & (1u << i)) &&
            (memory_properties.memoryTypes[i].propertyFlags & flags) == flags)
            break;
    if (i == memory_properties.memoryTypeCount)
    {
        printf("vksparse: no memory type with flags %#x in %#x\n", flags, req->memoryTypeBits);
        return false;
    }
    alloc.memoryTypeIndex = i;
    return ok(vkAllocateMemory(device, &alloc, NULL, memory), "vkAllocateMemory");
}

/* A host-visible, coherent buffer of <size> bytes, mapped at *map. */
static bool create_host_buffer(VkDeviceSize size, VkBufferUsageFlags usage, VkBuffer *buffer,
                               void **map)
{
    VkBufferCreateInfo info = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                .size = size,
                                .usage = usage,
                                .sharingMode = VK_SHARING_MODE_EXCLUSIVE };
    VkMemoryRequirements req;
    VkDeviceMemory memory;

    if (!ok(vkCreateBuffer(device, &info, NULL, buffer), "vkCreateBuffer")) return false;
    vkGetBufferMemoryRequirements(device, *buffer, &req);
    return allocate(&req, req.size,
                    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                    &memory) &&
           ok(vkBindBufferMemory(device, *buffer, memory, 0), "vkBindBufferMemory") &&
           ok(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, map), "vkMapMemory");
}

static bool create_image(VkImageCreateFlags flags, VkFormat format, uint32_t width, uint32_t height,
                         uint32_t levels, VkImageUsageFlags usage, VkImage *image)
{
    VkImageCreateInfo info = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                               .flags = flags,
                               .imageType = VK_IMAGE_TYPE_2D,
                               .format = format,
                               .extent = { width, height, 1 },
                               .mipLevels = levels,
                               .arrayLayers = 1,
                               .samples = VK_SAMPLE_COUNT_1_BIT,
                               .tiling = VK_IMAGE_TILING_OPTIMAL,
                               .usage = usage,
                               .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
                               .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED };

    return ok(vkCreateImage(device, &info, NULL, image), "vkCreateImage");
}

static bool create_view(VkImage image, VkFormat format, VkImageAspectFlags aspect, uint32_t level,
                        VkImageView *view)
{
    VkImageViewCreateInfo info = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                   .image = image,
                                   .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                   .format = format,
                                   .subresourceRange = { aspect, level, 1, 0, 1 } };

    return ok(vkCreateImageView(device, &info, NULL, view), "vkCreateImageView");
}

static bool bind_sparse(const VkBindSparseInfo *info, VkFence fence)
{
    return ok(vkQueueBindSparse(queue, 1, info, fence), "vkQueueBindSparse") &&
           ok(vkWaitForFences(device, 1, &fence, VK_TRUE, WAIT_NS),
              "the bind, which stalls Metal for 4 s when the driver maps in the wrong order (#448),") &&
           ok(vkResetFences(device, 1, &fence), "vkResetFences");
}

/* A sparse image of two tiles side by side, memory bound to the first. The
 * same call binds memory to another such image and to a sparse buffer. */
static bool create_sparse_image(VkFence fence, VkImage *image)
{
    VkSparseImageMemoryBind binds[2];
    VkSparseImageMemoryBindInfo image_binds[2];
    VkBufferCreateInfo buffer_info = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                       .flags = VK_BUFFER_CREATE_SPARSE_BINDING_BIT,
                                       .size = 1,
                                       .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                       .sharingMode = VK_SHARING_MODE_EXCLUSIVE };
    VkSparseMemoryBind memory_bind = { 0 };
    VkSparseBufferMemoryBindInfo buffer_bind = { .bindCount = 1, .pBinds = &memory_bind };
    VkBindSparseInfo info = { .sType = VK_STRUCTURE_TYPE_BIND_SPARSE_INFO,
                              .bufferBindCount = 1,
                              .pBufferBinds = &buffer_bind,
                              .imageBindCount = 2,
                              .pImageBinds = image_binds };
    VkMemoryRequirements req;
    uint32_t i;

    for (i = 0; i < 2; i++)
    {
        binds[i] = (VkSparseImageMemoryBind){ .subresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0 },
                                              .extent = tile };
        image_binds[i] = (VkSparseImageMemoryBindInfo){ .bindCount = 1, .pBinds = &binds[i] };
        if (!create_image(SPARSE_FLAGS, FORMAT, 2 * tile.width, tile.height, 1, USAGE,
                          &image_binds[i].image))
            return false;
        vkGetImageMemoryRequirements(device, image_binds[i].image, &req);
        /* The alignment of a sparse image is the size of its tiles. */
        if (!allocate(&req, req.alignment, 0, &binds[i].memory)) return false;
    }
    *image = image_binds[0].image;
    if (!ok(vkCreateBuffer(device, &buffer_info, NULL, &buffer_bind.buffer), "vkCreateBuffer"))
        return false;
    vkGetBufferMemoryRequirements(device, buffer_bind.buffer, &req);
    memory_bind.size = req.size;
    return allocate(&req, req.size, 0, &memory_bind.memory) && bind_sparse(&info, fence);
}

/* A sparse image that is all mip tail, because a side is smaller than a tile's,
 * and the memory for it in *bind. */
static bool create_tail_image(uint32_t width, uint32_t height, uint32_t levels,
                              VkImageUsageFlags usage, VkImage *image, VkSparseMemoryBind *bind)
{
    VkSparseImageMemoryRequirements sparse;
    VkMemoryRequirements req;
    uint32_t count = 1;

    if (!create_image(SPARSE_FLAGS, FORMAT, width, height, levels, usage, image)) return false;
    vkGetImageMemoryRequirements(device, *image, &req);
    vkGetImageSparseMemoryRequirements(device, *image, &count, &sparse);
    if (!count || sparse.imageMipTailFirstLod)
    {
        printf("vksparse: the %ux%u image is not all mip tail\n", width, height);
        return false;
    }
    *bind = (VkSparseMemoryBind){ .resourceOffset = sparse.imageMipTailOffset,
                                  .size = sparse.imageMipTailSize };
    return allocate(&req, req.size, 0, &bind->memory);
}

/* The small image, and with <sampled> also the two tall ones, all with memory
 * from one bind unless <fence> is null. The small one comes first: KosmicKrisp
 * has a read-only texture along with it, which Metal must not map before a tall
 * image's (see above). */
static bool create_tail_images(VkFence fence, VkImage *sampled, VkImage *storage)
{
    VkSparseMemoryBind binds[3];
    VkSparseImageOpaqueMemoryBindInfo image_binds[3];
    VkBindSparseInfo info = { .sType = VK_STRUCTURE_TYPE_BIND_SPARSE_INFO,
                              .imageOpaqueBindCount = sampled ? 3 : 1,
                              .pImageOpaqueBinds = image_binds };
    uint32_t i;

    for (i = 0; i < 3; i++)
        image_binds[i] = (VkSparseImageOpaqueMemoryBindInfo){ .bindCount = 1, .pBinds = &binds[i] };
    if (!create_tail_image(SMALL_WIDTH, SMALL_HEIGHT, 1, USAGE, &image_binds[0].image, &binds[0]))
        return false;
    *storage = image_binds[0].image;
    if (sampled)
    {
        if (!create_tail_image(1, TALL_HEIGHT, TALL_LEVELS, USAGE & ~VK_IMAGE_USAGE_STORAGE_BIT,
                               &image_binds[1].image, &binds[1]) ||
            !create_tail_image(1, TALL_HEIGHT, TALL_LEVELS, USAGE, &image_binds[2].image, &binds[2]))
            return false;
        *sampled = image_binds[1].image;
        *storage = image_binds[2].image;
    }
    return !fence || bind_sparse(&info, fence);
}

static void image_barrier(VkCommandBuffer cmd, VkImage image, VkImageAspectFlags aspect, bool upload)
{
    VkImageMemoryBarrier barrier = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = upload ? 0 : VK_ACCESS_TRANSFER_WRITE_BIT,
        .dstAccessMask = upload ? VK_ACCESS_TRANSFER_WRITE_BIT : VK_ACCESS_SHADER_READ_BIT,
        .oldLayout = upload ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_GENERAL,
        .newLayout = VK_IMAGE_LAYOUT_GENERAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = image,
        .subresourceRange = { aspect, 0, VK_REMAINING_MIP_LEVELS, 0, 1 }
    };

    vkCmdPipelineBarrier(
        cmd, upload ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : VK_PIPELINE_STAGE_TRANSFER_BIT,
        upload ? VK_PIPELINE_STAGE_TRANSFER_BIT : VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, NULL,
        0, NULL, 1, &barrier);
}

static bool check(const char *name, enum images images, uint32_t i, const struct result *r)
{
    const bool bound = images == TILES ? !(i & 1) : images != TALL_UNBOUND, first = !(i & 2);
    const float red = bound ? (first ? 1.0f : 2.0f) : 0.0f;
    const float compared = first ? 1.0f : 0.0f;
    const uint32_t resident = bound ? 7 : 4;
    uint32_t bits;
    bool good;

    memcpy(&bits, &red, sizeof(bits));
    bits++;
    good = r->fetched[0] == red && r->loaded[0] == red && r->compared == compared &&
           r->resident == resident && r->bits == bits;
    /* The other components of a texel without memory are not specified. */
    if (bound)
        good = good && r->fetched[1] == 0.0f && r->fetched[2] == 0.0f && r->fetched[3] == 1.0f &&
               r->loaded[1] == 0.0f && r->loaded[2] == 0.0f && r->loaded[3] == 1.0f;
    if (!good)
        printf("vksparse: %s: invocation %u: fetched %g %g %g %g, loaded %g %g %g %g, compared %g, "
               "resident %#x, bits %#x, want red %g, compared %g, resident %#x, bits %#x\n",
               name, i, r->fetched[0], r->fetched[1], r->fetched[2], r->fetched[3], r->loaded[0],
               r->loaded[1], r->loaded[2], r->loaded[3], r->compared, r->resident, r->bits, red,
               compared, resident, bits);
    return good;
}

/* Returns the exit status of one run. */
static int run(bool null_descriptor, enum images images)
{
    const char *name = images == SMALL  ? "small image"
                       : images == TALL ? "tall images"
                       : images == TALL_UNBOUND ? "tall images without memory"
                       : null_descriptor ? "nullDescriptor on" : "nullDescriptor off";
    const bool tall = images == TALL || images == TALL_UNBOUND;
    const uint32_t level = tall ? TALL_LEVEL : 0;
    /* What the upload fills: a whole level, or the tile with memory. */
    const VkExtent3D bound = images == SMALL  ? (VkExtent3D){ SMALL_WIDTH, SMALL_HEIGHT, 1 }
                             : tall           ? (VkExtent3D){ 1, TALL_HEIGHT >> TALL_LEVEL, 1 }
                                              : tile;
    const VkDescriptorType types[4] = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                        VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                        VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                                        VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER };
    const VkDescriptorPoolSize pool_sizes[3] = { { types[0], 1 }, { types[1], 2 }, { types[2], 1 } };
    VkDescriptorSetLayoutBinding bindings[4];
    VkDescriptorSetLayoutCreateInfo set_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 4,
        .pBindings = bindings
    };
    VkPushConstantRange push = { VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(struct params) };
    VkPipelineLayoutCreateInfo layout_info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                               .setLayoutCount = 1,
                                               .pushConstantRangeCount = 1,
                                               .pPushConstantRanges = &push };
    VkDescriptorPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                             .maxSets = 1,
                                             .poolSizeCount = 3,
                                             .pPoolSizes = pool_sizes };
    VkDescriptorSetAllocateInfo set_alloc = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                              .descriptorSetCount = 1 };
    VkSamplerCreateInfo sampler_info = { .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
                                         .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                         .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                         .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                         .compareEnable = VK_TRUE,
                                         .compareOp = VK_COMPARE_OP_LESS };
    VkShaderModuleCreateInfo module_info = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                             .codeSize = sizeof(vksparse_comp),
                                             .pCode = vksparse_comp };
    VkComputePipelineCreateInfo pipeline_info = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                   .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                   .pName = "main" }
    };
    VkCommandPoolCreateInfo cmd_pool_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                              .queueFamilyIndex = queue_family };
    VkCommandBufferAllocateInfo cmd_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                             .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                             .commandBufferCount = 1 };
    VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                       .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    VkFenceCreateInfo fence_info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkBufferImageCopy region = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, level, 0, 1 },
                                 .imageExtent = bound };
    VkClearDepthStencilValue half = { 0.5f, 0 };
    VkImageSubresourceRange depth_range = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1 };
    VkMemoryBarrier to_host = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                                .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
                                .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
    VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1 };
    /* The second texel is below the first in a level that is one texel wide. The
     * odd invocations read the tile without memory, or the same texels. */
    const struct params params = { .second = { bound.width > 1, bound.width == 1 },
                                   .tile_width = images == TILES ? (int32_t)tile.width : 0 };
    VkDescriptorBufferInfo buffer_desc = { .range = VK_WHOLE_SIZE };
    VkDescriptorImageInfo image_desc[4] = { { 0 } };
    VkWriteDescriptorSet writes[4];
    VkDescriptorSetLayout set_layout;
    VkDescriptorPool pool;
    VkDescriptorSet set;
    VkPipelineLayout layout;
    VkPipeline pipeline;
    VkSampler sampler;
    VkMemoryRequirements req;
    VkDeviceMemory depth_memory;
    VkImage sampled = VK_NULL_HANDLE, storage, depth;
    VkImageView sampled_view, storage_view, depth_view;
    VkBuffer upload, results;
    void *upload_map, *results_map;
    struct result copy[INVOCATIONS];
    VkCommandPool cmd_pool;
    VkCommandBuffer cmd;
    VkFence fence;
    VkResult res;
    uint32_t i;
    bool good = true;

    if (!create_device(null_descriptor) ||
        !ok(vkCreateFence(device, &fence_info, NULL, &fence), "vkCreateFence") ||
        !(images == TILES ? create_sparse_image(fence, &storage)
                          : create_tail_images(images == TALL_UNBOUND ? VK_NULL_HANDLE : fence,
                                               tall ? &sampled : NULL, &storage)) ||
        !create_view(sampled ? sampled : storage, FORMAT, VK_IMAGE_ASPECT_COLOR_BIT, level,
                     &sampled_view) ||
        !create_view(storage, FORMAT, VK_IMAGE_ASPECT_COLOR_BIT, level, &storage_view) ||
        !create_image(0, VK_FORMAT_D32_SFLOAT, 4, 4, 1,
                      VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, &depth))
        return 2;
    vkGetImageMemoryRequirements(device, depth, &req);
    if (!allocate(&req, req.size, 0, &depth_memory) ||
        !ok(vkBindImageMemory(device, depth, depth_memory, 0), "vkBindImageMemory") ||
        !create_view(depth, VK_FORMAT_D32_SFLOAT, VK_IMAGE_ASPECT_DEPTH_BIT, 0, &depth_view) ||
        !ok(vkCreateSampler(device, &sampler_info, NULL, &sampler), "vkCreateSampler") ||
        !create_host_buffer((VkDeviceSize)bound.width * bound.height * sizeof(float),
                            VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &upload, &upload_map) ||
        !create_host_buffer(sizeof(copy), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &results,
                            &results_map))
        return 2;
    for (i = 0; i < bound.width * bound.height; i++)
        ((float *)upload_map)[i] = 1.0f + (float)i;
    memset(results_map, 0xff, sizeof(copy));

    for (i = 0; i < 4; i++)
        bindings[i] = (VkDescriptorSetLayoutBinding){ i, types[i], 1, VK_SHADER_STAGE_COMPUTE_BIT,
                                                      NULL };
    if (!ok(vkCreateDescriptorSetLayout(device, &set_info, NULL, &set_layout),
            "vkCreateDescriptorSetLayout"))
        return 2;
    layout_info.pSetLayouts = &set_layout;
    set_alloc.pSetLayouts = &set_layout;
    if (!ok(vkCreatePipelineLayout(device, &layout_info, NULL, &layout), "vkCreatePipelineLayout") ||
        !ok(vkCreateDescriptorPool(device, &pool_info, NULL, &pool), "vkCreateDescriptorPool"))
        return 2;
    set_alloc.descriptorPool = pool;
    if (!ok(vkAllocateDescriptorSets(device, &set_alloc, &set), "vkAllocateDescriptorSets"))
        return 2;
    buffer_desc.buffer = results;
    for (i = 0; i < 4; i++)
    {
        image_desc[i] = (VkDescriptorImageInfo){
            sampler, i == 3 ? depth_view : i == 2 ? storage_view : sampled_view, VK_IMAGE_LAYOUT_GENERAL
        };
        writes[i] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                            .dstSet = set,
                                            .dstBinding = i,
                                            .descriptorCount = 1,
                                            .descriptorType = types[i],
                                            .pImageInfo = &image_desc[i],
                                            .pBufferInfo = &buffer_desc };
    }
    vkUpdateDescriptorSets(device, 4, writes, 0, NULL);

    if (!ok(vkCreateShaderModule(device, &module_info, NULL, &pipeline_info.stage.module),
            "vkCreateShaderModule"))
        return 2;
    pipeline_info.layout = layout;
    res = vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipeline_info, NULL, &pipeline);
    if (res != VK_SUCCESS)
    {
        printf("vksparse: %s: vkCreateComputePipelines failed: %d\n", name, (int)res);
        return 1;
    }

    if (!ok(vkCreateCommandPool(device, &cmd_pool_info, NULL, &cmd_pool), "vkCreateCommandPool"))
        return 2;
    cmd_info.commandPool = cmd_pool;
    if (!ok(vkAllocateCommandBuffers(device, &cmd_info, &cmd), "vkAllocateCommandBuffers") ||
        !ok(vkBeginCommandBuffer(cmd, &begin), "vkBeginCommandBuffer"))
        return 2;
    image_barrier(cmd, depth, VK_IMAGE_ASPECT_DEPTH_BIT, true);
    /* A render pass in KosmicKrisp: before the copies, to keep these in the
     * encoder of the dispatch. */
    vkCmdClearDepthStencilImage(cmd, depth, VK_IMAGE_LAYOUT_GENERAL, &half, 1, &depth_range);
    image_barrier(cmd, depth, VK_IMAGE_ASPECT_DEPTH_BIT, false);
    image_barrier(cmd, storage, VK_IMAGE_ASPECT_COLOR_BIT, true);
    if (sampled) image_barrier(cmd, sampled, VK_IMAGE_ASPECT_COLOR_BIT, true);
    vkCmdCopyBufferToImage(cmd, upload, storage, VK_IMAGE_LAYOUT_GENERAL, 1, &region);
    if (sampled) vkCmdCopyBufferToImage(cmd, upload, sampled, VK_IMAGE_LAYOUT_GENERAL, 1, &region);
    image_barrier(cmd, storage, VK_IMAGE_ASPECT_COLOR_BIT, false);
    if (sampled) image_barrier(cmd, sampled, VK_IMAGE_ASPECT_COLOR_BIT, false);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, NULL);
    vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(params), &params);
    vkCmdDispatch(cmd, INVOCATIONS, 1, 1);
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0,
                         1, &to_host, 0, NULL, 0, NULL);
    submit.pCommandBuffers = &cmd;
    if (!ok(vkEndCommandBuffer(cmd), "vkEndCommandBuffer") ||
        !ok(vkQueueSubmit(queue, 1, &submit, fence), "vkQueueSubmit") ||
        !ok(vkWaitForFences(device, 1, &fence, VK_TRUE, WAIT_NS), "vkWaitForFences"))
        return 2;
    memcpy(copy, results_map, sizeof(copy));
    for (i = 0; i < INVOCATIONS; i++) good = check(name, images, i, &copy[i]) && good;
    if (good) printf("vksparse: %s: ok\n", name);
    return good ? 0 : 1;
}

int main(int argc, char **argv)
{
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                              .pApplicationName = "mach9 vksparse",
                              .apiVersion = VK_API_VERSION_1_3 };
    VkInstanceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                                  .pApplicationInfo = &app };
    struct sigaction action = { .sa_handler = watchdog };
    PFN_vkGetInstanceProcAddr get_instance_proc;
    PFN_vkCreateInstance create_instance;
    void *loader;
    int status, worst;

    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc != 2)
    {
        printf("usage: %s <libvulkan.1.dylib>\n", argv[0]);
        return 2;
    }
    sigemptyset(&action.sa_mask);
    sigaction(SIGALRM, &action, NULL);
    alarm(WATCHDOG_SECONDS);
    if (!(loader = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL)))
    {
        printf("vksparse: cannot load %s: %s\n", argv[1], dlerror());
        return 2;
    }
    get_instance_proc = (PFN_vkGetInstanceProcAddr)dlsym(loader, "vkGetInstanceProcAddr");
    if (!get_instance_proc)
    {
        printf("vksparse: %s has no vkGetInstanceProcAddr\n", argv[1]);
        return 2;
    }
    create_instance = (PFN_vkCreateInstance)get_instance_proc(NULL, "vkCreateInstance");
    if (!create_instance || !ok(create_instance(&info, NULL, &instance), "vkCreateInstance"))
        return 2;
#define LOAD(name)                                                                                 \
    if (!(name = (PFN_##name)get_instance_proc(instance, #name)))                                  \
    {                                                                                              \
        printf("vksparse: the loader has no %s\n", #name);                                         \
        return 2;                                                                                  \
    }
    FUNCS(LOAD)
#undef LOAD
    if (!pick_device()) return 2;
    worst = run(false, TILES);
    if ((status = run(true, TILES)) > worst) worst = status;
    if ((status = run(false, SMALL)) > worst) worst = status;
    if ((status = run(false, TALL)) > worst) worst = status;
    if ((status = run(false, TALL_UNBOUND)) > worst) worst = status;
    /* The process exit frees what the devices hold. */
    fflush(stdout);
    _exit(worst);
}
