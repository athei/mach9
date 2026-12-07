/*
 * vkatomic64umax <libvulkan.1.dylib>: check both branches KosmicKrisp
 * compiles a 64-bit image umax with an unused result to, the form of
 * Unreal Engine 5's Nanite rasterizers: native when no 64-bit image atomic
 * of the device takes its lock and the texture has Metal atomic usage,
 * locked otherwise (lower_atomic in kk_nir_lower_atomic64.c). Both images
 * run the same shader; the device's lock flag and the image's atomic usage,
 * both read at run time, pick the branch.
 *
 * The device is this program's own, and its only pipeline with a 64-bit
 * atomic is vkatomic64umax.comp, an imageAtomicMax whose result is unused,
 * which takes no lock class: KosmicKrisp's device-wide flag stays clear, so
 * the branch depends on the image alone. Two 4x4 mutable storage images get
 * an R64_UINT view each: one of R32G32_UINT, which gets Metal's atomic usage
 * (int64_views in kk_image_layout_init), and one of R32G32_SINT, which does
 * not. The program writes the descriptor of the first, prints
 * MARKER, then writes the descriptor of the second: KosmicKrisp warns once
 * per device when it writes the descriptor of an R64_UINT view of an image
 * without atomic usage, from the same bit the shader reads, so the caller
 * requires no warning before MARKER and one after it.
 *
 * The cases, each on texel (0, 0) of its image:
 *
 *   atomic-usage     the R32G32_UINT image; the native branch
 *   no-atomic-usage  the R32G32_SINT image; the locked branch
 *
 * Each case runs ROUNDS dispatches of INVOCATIONS invocations, every lane of
 * each subgroup with its own value, on a texel set to 0 by a copy before it,
 * and reads the texel back after it; the texel has to hold the largest
 * value. Then it times TIMED_RUNS dispatches of TIMED_INVOCATIONS
 * invocations, from submit to fence, and prints the median: a reported
 * number, not a check.
 *
 * Prints a line per step and per case. Exits with 2 as soon as a case
 * cannot run, a missing feature, a failed setup, submit or wait included,
 * else with 1 when a round left another value than the maximum, 0
 * otherwise. A watchdog ends a run that hangs with 2 after a few seconds.
 * Build it against the Vulkan headers (-I) the loader was built with.
 */
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <dlfcn.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "vkatomic64umax.comp.h"

#define GROUP_SIZE 64 /* local_size_x of vkatomic64umax.comp */
#define INVOCATIONS (1u << 12)
#define ROUNDS 10
#define TIMED_INVOCATIONS (1u << 16)
#define TIMED_RUNS 5
#define WATCHDOG_SECONDS 5
#define FENCE_TIMEOUT_NS 3000000000ull
#define MARKER "vkatomic64umax: wrote the descriptor of the image with atomic usage"

#define FUNCS(X)                                                                                   \
    X(vkEnumeratePhysicalDevices)                                                                  \
    X(vkGetPhysicalDeviceProperties)                                                               \
    X(vkGetPhysicalDeviceFeatures2)                                                                \
    X(vkGetPhysicalDeviceFormatProperties)                                                         \
    X(vkGetPhysicalDeviceMemoryProperties)                                                         \
    X(vkGetPhysicalDeviceQueueFamilyProperties)                                                    \
    X(vkCreateDevice)                                                                              \
    X(vkGetDeviceQueue)                                                                            \
    X(vkCreateBuffer)                                                                              \
    X(vkGetBufferMemoryRequirements)                                                               \
    X(vkBindBufferMemory)                                                                          \
    X(vkCreateImage)                                                                               \
    X(vkGetImageMemoryRequirements)                                                                \
    X(vkBindImageMemory)                                                                           \
    X(vkCreateImageView)                                                                           \
    X(vkAllocateMemory)                                                                            \
    X(vkMapMemory)                                                                                 \
    X(vkCreateShaderModule)                                                                        \
    X(vkDestroyShaderModule)                                                                       \
    X(vkCreateDescriptorSetLayout)                                                                 \
    X(vkCreatePipelineLayout)                                                                      \
    X(vkCreateComputePipelines)                                                                    \
    X(vkCreateDescriptorPool)                                                                      \
    X(vkAllocateDescriptorSets)                                                                    \
    X(vkUpdateDescriptorSets)                                                                      \
    X(vkCreateCommandPool)                                                                         \
    X(vkAllocateCommandBuffers)                                                                    \
    X(vkResetCommandBuffer)                                                                        \
    X(vkBeginCommandBuffer)                                                                        \
    X(vkEndCommandBuffer)                                                                          \
    X(vkCreateFence)                                                                               \
    X(vkResetFences)                                                                               \
    X(vkWaitForFences)                                                                             \
    X(vkQueueSubmit)                                                                               \
    X(vkCmdBindPipeline)                                                                           \
    X(vkCmdBindDescriptorSets)                                                                     \
    X(vkCmdPushConstants)                                                                          \
    X(vkCmdDispatch)                                                                               \
    X(vkCmdPipelineBarrier2)                                                                       \
    X(vkCmdCopyBufferToImage)                                                                      \
    X(vkCmdCopyImageToBuffer)

#define DECLARE(name) static PFN_##name name;
FUNCS(DECLARE)
#undef DECLARE

struct umax_case
{
    const char *name;
    /* The format of the image the R64_UINT view is of. */
    VkFormat format;
    VkImage image;
    VkDescriptorSet set;
};

/* Written in this order: the descriptor of the image with atomic usage
 * comes before MARKER. */
static struct umax_case cases[] = {
    { .name = "atomic-usage", .format = VK_FORMAT_R32G32_UINT },
    { .name = "no-atomic-usage", .format = VK_FORMAT_R32G32_SINT },
};

struct buffer
{
    VkBuffer handle;
    void *map;
};

static VkInstance instance;
static VkPhysicalDevice physical;
static VkPhysicalDeviceMemoryProperties memory_properties;
static VkDevice device;
static VkQueue queue;
static uint32_t queue_family;
static VkCommandBuffer cmd;
static VkFence fence;
static VkDescriptorSetLayout set_layout;
static VkPipelineLayout pipeline_layout;
static VkPipeline pipeline;
static struct buffer zero, readback;

static bool ok(VkResult result, const char *what)
{
    if (result == VK_SUCCESS) return true;
    printf("vkatomic64umax: %s failed: %d\n", what, (int)result);
    return false;
}

static void watchdog(int sig)
{
    static const char message[] = "vkatomic64umax: no result within the watchdog's limit\n";

    (void)sig;
    (void)write(STDOUT_FILENO, message, sizeof(message) - 1);
    _exit(2);
}

static void start_watchdog(void)
{
    struct sigaction action = { .sa_handler = watchdog };

    sigemptyset(&action.sa_mask);
    sigaction(SIGALRM, &action, NULL);
    alarm(WATCHDOG_SECONDS);
}

/* mix32() and the value of an invocation, as vkatomic64umax.comp computes
 * them. */
static uint32_t mix32(uint32_t h)
{
    h ^= h >> 16;
    h *= 0x7feb352du;
    h ^= h >> 15;
    h *= 0x846ca68bu;
    h ^= h >> 16;
    return h;
}

static uint64_t value(uint32_t invocation, uint32_t seed)
{
    uint32_t h = mix32(invocation ^ (seed * 0x9e3779b9u));

    return ((uint64_t)(h & 0x8000000fu) << 32) | mix32(h);
}

static uint64_t maximum(uint32_t invocations, uint32_t seed)
{
    uint64_t max = 0;
    uint32_t i;

    for (i = 0; i < invocations; i++)
        if (value(i, seed) > max) max = value(i, seed);
    return max;
}

static int find_memory_type(uint32_t bits, VkMemoryPropertyFlags flags)
{
    uint32_t i;

    for (i = 0; i < memory_properties.memoryTypeCount; i++)
        if ((bits & (1u << i)) &&
            (memory_properties.memoryTypes[i].propertyFlags & flags) == flags)
            return (int)i;
    return -1;
}

static bool allocate(VkMemoryRequirements req, VkMemoryPropertyFlags flags, VkDeviceMemory *out)
{
    int type = find_memory_type(req.memoryTypeBits, flags);
    VkMemoryAllocateInfo info = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                  .allocationSize = req.size };

    if (type < 0)
    {
        printf("vkatomic64umax: no memory type with flags %#x in %#x\n", flags,
               req.memoryTypeBits);
        return false;
    }
    info.memoryTypeIndex = (uint32_t)type;
    return ok(vkAllocateMemory(device, &info, NULL, out), "vkAllocateMemory");
}

/* A host-visible, mapped, zeroed buffer with memory of its own. */
static bool create_buffer(VkDeviceSize size, VkBufferUsageFlags usage, struct buffer *out)
{
    VkBufferCreateInfo info = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                .size = size,
                                .usage = usage,
                                .sharingMode = VK_SHARING_MODE_EXCLUSIVE };
    VkMemoryRequirements req;
    VkDeviceMemory memory;

    if (!ok(vkCreateBuffer(device, &info, NULL, &out->handle), "vkCreateBuffer")) return false;
    vkGetBufferMemoryRequirements(device, out->handle, &req);
    if (!allocate(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                  &memory) ||
        !ok(vkBindBufferMemory(device, out->handle, memory, 0), "vkBindBufferMemory") ||
        !ok(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, &out->map), "vkMapMemory"))
        return false;
    memset(out->map, 0, size);
    return true;
}

static bool create_device(void)
{
    static const char *const extensions[] = { VK_EXT_SHADER_IMAGE_ATOMIC_INT64_EXTENSION_NAME };
    VkPhysicalDeviceShaderImageAtomicInt64FeaturesEXT image_int64 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_IMAGE_ATOMIC_INT64_FEATURES_EXT
    };
    VkPhysicalDeviceVulkan13Features features13 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
        .pNext = &image_int64
    };
    VkPhysicalDeviceFeatures2 features = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
                                           .pNext = &features13 };
    VkPhysicalDeviceShaderImageAtomicInt64FeaturesEXT enable_image_int64 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_IMAGE_ATOMIC_INT64_FEATURES_EXT,
        .shaderImageInt64Atomics = VK_TRUE
    };
    VkPhysicalDeviceVulkan13Features enable13 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
        .pNext = &enable_image_int64,
        .synchronization2 = VK_TRUE
    };
    VkPhysicalDeviceFeatures2 enable = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
                                         .pNext = &enable13,
                                         .features.shaderInt64 = VK_TRUE };
    float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                           .queueCount = 1,
                                           .pQueuePriorities = &priority };
    VkDeviceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                .pNext = &enable,
                                .queueCreateInfoCount = 1,
                                .pQueueCreateInfos = &queue_info,
                                .enabledExtensionCount = 1,
                                .ppEnabledExtensionNames = extensions };
    VkQueueFamilyProperties families[16];
    VkPhysicalDeviceProperties props;
    VkFormatProperties format;
    uint32_t count = 1, i;
    VkResult res;

    res = vkEnumeratePhysicalDevices(instance, &count, &physical);
    if ((res != VK_SUCCESS && res != VK_INCOMPLETE) || !count)
    {
        printf("vkatomic64umax: no Vulkan device, result %d\n", (int)res);
        return false;
    }
    vkGetPhysicalDeviceProperties(physical, &props);
    vkGetPhysicalDeviceMemoryProperties(physical, &memory_properties);
    vkGetPhysicalDeviceFeatures2(physical, &features);
    vkGetPhysicalDeviceFormatProperties(physical, VK_FORMAT_R64_UINT, &format);
    printf("vkatomic64umax: device %s, driverVersion %#x\n", props.deviceName,
           props.driverVersion);
    if (!features.features.shaderInt64 || !features13.synchronization2 ||
        !image_int64.shaderImageInt64Atomics)
    {
        printf("vkatomic64umax: the device lacks shaderInt64, synchronization2 or "
               "shaderImageInt64Atomics\n");
        return false;
    }
    if (!(format.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_ATOMIC_BIT))
    {
        printf("vkatomic64umax: R64_UINT has no storage image atomics\n");
        return false;
    }
    count = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    for (i = 0; i < count; i++)
        if (families[i].queueFlags & VK_QUEUE_COMPUTE_BIT) break;
    if (i == count)
    {
        printf("vkatomic64umax: no queue family with compute\n");
        return false;
    }
    queue_family = queue_info.queueFamilyIndex = i;
    if (!ok(vkCreateDevice(physical, &info, NULL, &device), "vkCreateDevice")) return false;
    vkGetDeviceQueue(device, queue_family, 0, &queue);
    return true;
}

/* A mutable 4x4 storage image of c->format and the set of an R64_UINT view
 * of it; the descriptor is written later, by write_set(). */
static bool create_image(struct umax_case *c, VkImageView *view)
{
    VkFormat formats[2] = { c->format, VK_FORMAT_R64_UINT };
    VkImageFormatListCreateInfo list = { .sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO,
                                         .viewFormatCount = 2,
                                         .pViewFormats = formats };
    VkImageCreateInfo image_info = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                                     .pNext = &list,
                                     .flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT,
                                     .imageType = VK_IMAGE_TYPE_2D,
                                     .format = c->format,
                                     .extent = { 4, 4, 1 },
                                     .mipLevels = 1,
                                     .arrayLayers = 1,
                                     .samples = VK_SAMPLE_COUNT_1_BIT,
                                     .tiling = VK_IMAGE_TILING_OPTIMAL,
                                     .usage = VK_IMAGE_USAGE_STORAGE_BIT |
                                              VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                              VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                                     .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
                                     .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED };
    VkImageViewCreateInfo view_info = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                        .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                        .format = VK_FORMAT_R64_UINT,
                                        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0,
                                                              1 } };
    VkMemoryRequirements req;
    VkDeviceMemory memory;

    if (!ok(vkCreateImage(device, &image_info, NULL, &c->image), "vkCreateImage")) return false;
    vkGetImageMemoryRequirements(device, c->image, &req);
    if (!allocate(req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &memory) ||
        !ok(vkBindImageMemory(device, c->image, memory, 0), "vkBindImageMemory"))
        return false;
    view_info.image = c->image;
    return ok(vkCreateImageView(device, &view_info, NULL, view), "vkCreateImageView");
}

static void write_set(VkDescriptorSet set, VkImageView view)
{
    VkDescriptorImageInfo image = { VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL };
    VkWriteDescriptorSet write = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                   .dstSet = set,
                                   .dstBinding = 0,
                                   .descriptorCount = 1,
                                   .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                                   .pImageInfo = &image };

    vkUpdateDescriptorSets(device, 1, &write, 0, NULL);
}

/* The pipeline, the device's only one, and a set per case. */
static bool create_pipeline(void)
{
    VkDescriptorSetLayoutBinding binding = { 0, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1,
                                             VK_SHADER_STAGE_COMPUTE_BIT, NULL };
    VkDescriptorSetLayoutCreateInfo set_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 1,
        .pBindings = &binding
    };
    VkPushConstantRange push = { VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(uint32_t) };
    VkPipelineLayoutCreateInfo layout_info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                               .setLayoutCount = 1,
                                               .pSetLayouts = &set_layout,
                                               .pushConstantRangeCount = 1,
                                               .pPushConstantRanges = &push };
    VkDescriptorPoolSize size = { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 2 };
    VkDescriptorPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                             .maxSets = 2,
                                             .poolSizeCount = 1,
                                             .pPoolSizes = &size };
    VkDescriptorSetLayout set_layouts[2];
    VkDescriptorSetAllocateInfo alloc = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                          .descriptorSetCount = 2,
                                          .pSetLayouts = set_layouts };
    VkShaderModuleCreateInfo module_info = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                             .codeSize = sizeof(vkatomic64umax_comp),
                                             .pCode = vkatomic64umax_comp };
    VkComputePipelineCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                   .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                   .pName = "main" },
    };
    VkDescriptorSet sets[2];
    VkDescriptorPool pool;
    bool created;

    if (!ok(vkCreateDescriptorSetLayout(device, &set_info, NULL, &set_layout),
            "vkCreateDescriptorSetLayout") ||
        !ok(vkCreatePipelineLayout(device, &layout_info, NULL, &pipeline_layout),
            "vkCreatePipelineLayout") ||
        !ok(vkCreateDescriptorPool(device, &pool_info, NULL, &pool), "vkCreateDescriptorPool"))
        return false;
    set_layouts[0] = set_layouts[1] = set_layout;
    alloc.descriptorPool = pool;
    if (!ok(vkAllocateDescriptorSets(device, &alloc, sets), "vkAllocateDescriptorSets"))
        return false;
    cases[0].set = sets[0];
    cases[1].set = sets[1];

    if (!ok(vkCreateShaderModule(device, &module_info, NULL, &info.stage.module),
            "vkCreateShaderModule"))
        return false;
    info.layout = pipeline_layout;
    created = ok(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &info, NULL, &pipeline),
                 "vkCreateComputePipelines");
    vkDestroyShaderModule(device, info.stage.module, NULL);
    return created;
}

/* Everything but the descriptors, then the descriptors in the order the
 * caller checks the driver's warning against. */
static bool create_objects(void)
{
    VkCommandPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                          .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
                                          .queueFamilyIndex = queue_family };
    VkCommandBufferAllocateInfo cmd_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                             .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                             .commandBufferCount = 1 };
    VkFenceCreateInfo fence_info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkCommandPool command_pool;
    VkImageView views[2];

    if (!ok(vkCreateCommandPool(device, &pool_info, NULL, &command_pool), "vkCreateCommandPool"))
        return false;
    cmd_info.commandPool = command_pool;
    if (!ok(vkAllocateCommandBuffers(device, &cmd_info, &cmd), "vkAllocateCommandBuffers") ||
        !ok(vkCreateFence(device, &fence_info, NULL, &fence), "vkCreateFence") ||
        !create_buffer(sizeof(uint64_t), VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &zero) ||
        !create_buffer(sizeof(uint64_t), VK_BUFFER_USAGE_TRANSFER_DST_BIT, &readback) ||
        !create_image(&cases[0], &views[0]) || !create_image(&cases[1], &views[1]) ||
        !create_pipeline())
        return false;

    write_set(cases[0].set, views[0]);
    printf("%s\n", MARKER);
    write_set(cases[1].set, views[1]);
    printf("vkatomic64umax: wrote the descriptor of the image without atomic usage\n");
    return true;
}

static void barrier(VkPipelineStageFlags2 src_stage, VkAccessFlags2 src_access,
                    VkPipelineStageFlags2 dst_stage, VkAccessFlags2 dst_access)
{
    VkMemoryBarrier2 memory = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                                .srcStageMask = src_stage,
                                .srcAccessMask = src_access,
                                .dstStageMask = dst_stage,
                                .dstAccessMask = dst_access };
    VkDependencyInfo dep = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                             .memoryBarrierCount = 1,
                             .pMemoryBarriers = &memory };

    vkCmdPipelineBarrier2(cmd, &dep);
}

/* Both images to VK_IMAGE_LAYOUT_GENERAL, once. */
static void to_general(void)
{
    VkImageMemoryBarrier2 images[2];
    VkDependencyInfo dep = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                             .imageMemoryBarrierCount = 2,
                             .pImageMemoryBarriers = images };
    uint32_t i;

    for (i = 0; i < 2; i++)
        images[i] = (VkImageMemoryBarrier2){
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
            .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
            .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            .newLayout = VK_IMAGE_LAYOUT_GENERAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = cases[i].image,
            .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }
        };
    vkCmdPipelineBarrier2(cmd, &dep);
}

static bool begin(void)
{
    VkCommandBufferBeginInfo info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                      .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };

    return ok(vkResetCommandBuffer(cmd, 0), "vkResetCommandBuffer") &&
           ok(vkBeginCommandBuffer(cmd, &info), "vkBeginCommandBuffer");
}

/* Submits cmd and waits for it; <ms>, when given, gets the time from the
 * submit to the signaled fence. */
static bool submit(double *ms)
{
    VkSubmitInfo info = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                          .commandBufferCount = 1,
                          .pCommandBuffers = &cmd };
    struct timespec start, end;

    if (!ok(vkEndCommandBuffer(cmd), "vkEndCommandBuffer") ||
        !ok(vkResetFences(device, 1, &fence), "vkResetFences"))
        return false;
    clock_gettime(CLOCK_MONOTONIC, &start);
    if (!ok(vkQueueSubmit(queue, 1, &info, fence), "vkQueueSubmit") ||
        !ok(vkWaitForFences(device, 1, &fence, VK_TRUE, FENCE_TIMEOUT_NS), "vkWaitForFences"))
        return false;
    clock_gettime(CLOCK_MONOTONIC, &end);
    if (ms)
        *ms = (double)(end.tv_sec - start.tv_sec) * 1e3 +
              (double)(end.tv_nsec - start.tv_nsec) / 1e6;
    return true;
}

static void dispatch(const struct umax_case *c, uint32_t invocations, uint32_t seed)
{
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_layout, 0, 1, &c->set,
                            0, NULL);
    vkCmdPushConstants(cmd, pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(seed), &seed);
    vkCmdDispatch(cmd, invocations / GROUP_SIZE, 1, 1);
}

/* One round of <c>: the texel set to 0, INVOCATIONS maximums with <seed>,
 * the texel read back into <texel>. */
static bool run_round(const struct umax_case *c, bool first, uint32_t seed, uint64_t *texel)
{
    VkBufferImageCopy region = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                                 .imageExtent = { 1, 1, 1 } };

    memset(readback.map, 0xff, sizeof(uint64_t));
    if (!begin()) return false;
    if (first) to_general();
    barrier(VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT |
                                                      VK_ACCESS_2_MEMORY_WRITE_BIT,
            VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
    vkCmdCopyBufferToImage(cmd, zero.handle, c->image, VK_IMAGE_LAYOUT_GENERAL, 1, &region);
    barrier(VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
            VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
    dispatch(c, INVOCATIONS, seed);
    barrier(VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
            VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
    vkCmdCopyImageToBuffer(cmd, c->image, VK_IMAGE_LAYOUT_GENERAL, readback.handle, 1, &region);
    barrier(VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
    if (!submit(NULL)) return false;
    memcpy(texel, readback.map, sizeof(*texel));
    return true;
}

static int compare_ms(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;

    return (x > y) - (x < y);
}

/* The median time of TIMED_RUNS dispatches of TIMED_INVOCATIONS on <c>,
 * each alone in its command buffer, from submit to fence. */
static bool time_case(const struct umax_case *c, double *median)
{
    double ms[TIMED_RUNS];
    uint32_t run;

    for (run = 0; run < TIMED_RUNS; run++)
    {
        if (!begin()) return false;
        barrier(VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
        dispatch(c, TIMED_INVOCATIONS, ROUNDS + run);
        if (!submit(&ms[run])) return false;
    }
    qsort(ms, TIMED_RUNS, sizeof(ms[0]), compare_ms);
    *median = ms[TIMED_RUNS / 2];
    return true;
}

/* Runs the rounds of one case, then times it; returns 0 when every round
 * left the maximum, 1 when one did not, 2 when a round could not run. */
static int run_case(const struct umax_case *c, bool first)
{
    unsigned wrong = 0, round;
    uint64_t texel, want, bad = 0, bad_want = 0;
    double median;

    for (round = 0; round < ROUNDS; round++)
    {
        if (!run_round(c, first && !round, round, &texel)) return 2;
        want = maximum(INVOCATIONS, round);
        if (texel != want && !wrong++)
        {
            bad = texel;
            bad_want = want;
        }
    }
    if (!time_case(c, &median)) return 2;
    if (wrong)
    {
        printf("vkatomic64umax: %s: %u of %u rounds of %u maximums left another value, the first "
               "%#llx instead of %#llx\n",
               c->name, wrong, ROUNDS, INVOCATIONS, (unsigned long long)bad,
               (unsigned long long)bad_want);
        return 1;
    }
    printf("vkatomic64umax: %s: ok, %u rounds of %u maximums; %u invocations take %.3f ms from "
           "submit to fence, the median of %u\n",
           c->name, ROUNDS, INVOCATIONS, TIMED_INVOCATIONS, median, TIMED_RUNS);
    return 0;
}

int main(int argc, char **argv)
{
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                              .pApplicationName = "mach9 vkatomic64umax",
                              .apiVersion = VK_API_VERSION_1_3 };
    VkInstanceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                                  .pApplicationInfo = &app };
    PFN_vkGetInstanceProcAddr get_instance_proc;
    PFN_vkCreateInstance create_instance;
    int status = 0;
    size_t i;
    void *loader;

    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc != 2)
    {
        printf("usage: %s <libvulkan.1.dylib>\n", argv[0]);
        return 2;
    }
    start_watchdog();
    if (!(loader = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL)))
    {
        printf("vkatomic64umax: cannot load %s: %s\n", argv[1], dlerror());
        return 2;
    }
    get_instance_proc = (PFN_vkGetInstanceProcAddr)dlsym(loader, "vkGetInstanceProcAddr");
    if (!get_instance_proc)
    {
        printf("vkatomic64umax: %s has no vkGetInstanceProcAddr\n", argv[1]);
        return 2;
    }
    create_instance = (PFN_vkCreateInstance)get_instance_proc(NULL, "vkCreateInstance");
    if (!create_instance || !ok(create_instance(&info, NULL, &instance), "vkCreateInstance"))
        return 2;
#define LOAD(name)                                                                                 \
    if (!(name = (PFN_##name)get_instance_proc(instance, #name)))                                  \
    {                                                                                              \
        printf("vkatomic64umax: the loader has no %s\n", #name);                                   \
        return 2;                                                                                  \
    }
    FUNCS(LOAD)
#undef LOAD
    if (!create_device() || !create_objects()) return 2;

    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
    {
        int result = run_case(&cases[i], !i);

        if (result == 2) return 2;
        if (result == 1) status = 1;
    }
    return status;
}
