/*
 * vkclipcache <libvulkan.1.dylib> [save|load <file>]: check that two pipelines
 * that differ only in their depth clip state do not get each other's shaders
 * from a pipeline cache. Metal has one switch for depth clipping and clamping,
 * so KosmicKrisp adds code to the shaders when both are on (the fragment
 * shader clamps the depth it writes) or both are off (the vertex shader keeps
 * the depth from being clamped). A driver that leaves this state out of the
 * key it caches shaders under builds the second pipeline from the first one's
 * shaders.
 *
 * Each case creates a first pipeline and then a second one that differs from
 * it only in depthClipEnable, and draws with the second one: a triangle that
 * covers the target, into a D32_SFLOAT attachment cleared to CLEAR_DEPTH, with
 * a viewport whose depth range is [MIN_DEPTH, MAX_DEPTH]:
 *
 *   clip-and-clamp  first clamping alone, then clipping and clamping. The
 *                   fragment shader writes a depth beyond the range, which
 *                   has to come out as MAX_DEPTH
 *   neither         first clipping alone, then neither. There is no fragment
 *                   shader, and the triangle lies beyond the far plane: its
 *                   depth has to come out beyond the range as well
 *
 * It draws each case three times, with the second pipeline created
 *
 *   alone   in a cache of its own, which shows that the driver has the state
 *           right without a hit
 *   shared  in the cache the first pipeline was created in
 *   saved   in a new cache made from vkGetPipelineCacheData of a cache that
 *           holds the first pipeline alone, as when a program starts again
 *
 * For shared and saved it also creates the first pipeline again, which has to
 * be a cache hit by its creation feedback: a driver that takes nothing from
 * the cache cannot give the second pipeline the wrong shaders either.
 *
 * Then it changes each byte of the first pipeline's cache data in turn, and a
 * create that must not compile has to find nothing in a cache made from that: a
 * program keeps the data in a file of its own, and Vulkan has no checksum for
 * it. A driver that trusts a damaged entry draws wrong, or hands Metal a value
 * that makes it abort (#713).
 *
 * With "save" it draws nothing. It creates the first pipeline of the first
 * case and writes the data of its cache to the file. With "load" it makes a
 * cache from that file, creates the pipeline again, which has to be a hit, and
 * destroys the instance. The caller then checks what the driver put into its
 * disk cache.
 *
 * Prints a line per draw with the depth read back. Exits with 2 as soon as a
 * draw could not run, a failed setup, submit or wait or a missing cache hit
 * included, or when a draw is wrong with the second pipeline alone, else with
 * 1 when any pixel of another draw has the wrong depth, or 3 when an entry with a
 * changed byte was used, 0 otherwise. A driver can also abort at one. A
 * watchdog ends a run that hangs with 2 after a few seconds. Build it against
 * the Vulkan headers (-I) the loader was built with.
 */
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <dlfcn.h>
#include <math.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "vkclipcache.frag.h"
#include "vkclipcache.vert.h"

#define SIZE 16
#define WATCHDOG_SECONDS 5
#define FENCE_TIMEOUT_NS 3000000000ull
#define CLEAR_DEPTH 0.0f
#define MIN_DEPTH 0.25f
#define MAX_DEPTH 0.75f
#define TOLERANCE 0.001f

#define FUNCS(X)                                                                                   \
    X(vkEnumeratePhysicalDevices)                                                                  \
    X(vkGetPhysicalDeviceProperties)                                                               \
    X(vkGetPhysicalDeviceFeatures2)                                                                \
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
    X(vkCreatePipelineLayout)                                                                      \
    X(vkCreatePipelineCache)                                                                       \
    X(vkDestroyDevice)                                                                             \
    X(vkDestroyInstance)                                                                           \
    X(vkGetPipelineCacheData)                                                                      \
    X(vkDestroyPipelineCache)                                                                      \
    X(vkCreateGraphicsPipelines)                                                                   \
    X(vkDestroyPipeline)                                                                           \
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
    X(vkCmdPushConstants)                                                                          \
    X(vkCmdDraw)                                                                                   \
    X(vkCmdPipelineBarrier2)                                                                       \
    X(vkCmdBeginRendering)                                                                         \
    X(vkCmdEndRendering)                                                                           \
    X(vkCmdCopyImageToBuffer)

#define DECLARE(name) static PFN_##name name;
FUNCS(DECLARE)
#undef DECLARE

struct clip_case
{
    const char *name;
    bool clamp;      /* depthClampEnable of both pipelines */
    bool first_clip; /* depthClipEnable of the first; the second's is the other */
    bool fragment;   /* whether the pipelines have the fragment shader */
    float vertex_depth;
    float expected;
};

static const struct clip_case cases[] = {
    { "clip-and-clamp", true, false, true, 0.5f, MAX_DEPTH },
    { "neither", false, true, false, 1.2f, MIN_DEPTH + 1.2f * (MAX_DEPTH - MIN_DEPTH) },
};

enum source { ALONE, SHARED, SAVED, SOURCES };

static const char *const source_names[SOURCES] = { "alone", "shared", "saved" };

static VkInstance instance;
static VkPhysicalDevice physical;
static VkPhysicalDeviceMemoryProperties memory_properties;
static VkDevice device;
static VkQueue queue;
static uint32_t queue_family;
static VkCommandBuffer cmd;
static VkFence fence;
static VkPipelineLayout pipeline_layout;
static VkShaderModule vert_module, frag_module;
static VkImage depth_image;
static VkImageView depth_view;
static VkBuffer readback;
static const float *readback_data;

static bool ok(VkResult result, const char *what)
{
    if (result == VK_SUCCESS) return true;
    printf("vkclipcache: %s failed: %d\n", what, (int)result);
    return false;
}

static void watchdog(int sig)
{
    static const char message[] = "vkclipcache: no result within the watchdog's limit\n";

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

static bool allocate(VkMemoryRequirements req, VkMemoryPropertyFlags flags, VkDeviceMemory *out)
{
    VkMemoryAllocateInfo info = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                  .allocationSize = req.size };
    uint32_t i;

    for (i = 0; i < memory_properties.memoryTypeCount; i++)
        if ((req.memoryTypeBits & (1u << i)) &&
            (memory_properties.memoryTypes[i].propertyFlags & flags) == flags)
        {
            info.memoryTypeIndex = i;
            return ok(vkAllocateMemory(device, &info, NULL, out), "vkAllocateMemory");
        }
    printf("vkclipcache: no memory type with flags %#x in %#x\n", flags, req.memoryTypeBits);
    return false;
}

static bool create_device(void)
{
    static const char *const extension = VK_EXT_DEPTH_CLIP_ENABLE_EXTENSION_NAME;
    VkPhysicalDeviceDepthClipEnableFeaturesEXT clip = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_ENABLE_FEATURES_EXT
    };
    VkPhysicalDeviceVulkan13Features features13 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
        .pNext = &clip
    };
    VkPhysicalDeviceFeatures2 features = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
                                           .pNext = &features13 };
    float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                           .queueCount = 1,
                                           .pQueuePriorities = &priority };
    VkDeviceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                .pNext = &features,
                                .queueCreateInfoCount = 1,
                                .pQueueCreateInfos = &queue_info,
                                .enabledExtensionCount = 1,
                                .ppEnabledExtensionNames = &extension };
    VkQueueFamilyProperties families[16];
    VkPhysicalDeviceProperties props;
    uint32_t count = 1, i;
    VkResult res;

    res = vkEnumeratePhysicalDevices(instance, &count, &physical);
    if ((res != VK_SUCCESS && res != VK_INCOMPLETE) || !count)
    {
        printf("vkclipcache: no Vulkan device, result %d\n", (int)res);
        return false;
    }
    vkGetPhysicalDeviceProperties(physical, &props);
    vkGetPhysicalDeviceMemoryProperties(physical, &memory_properties);
    vkGetPhysicalDeviceFeatures2(physical, &features);
    printf("vkclipcache: device %s, driverVersion %#x\n", props.deviceName, props.driverVersion);
    if (!features13.synchronization2 || !features13.dynamicRendering || !clip.depthClipEnable ||
        !features13.pipelineCreationCacheControl || !features.features.depthClamp)
    {
        printf("vkclipcache: the device lacks synchronization2, dynamicRendering, "
               "pipelineCreationCacheControl, depthClipEnable or depthClamp\n");
        return false;
    }
    count = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    for (i = 0; i < count; i++)
        if (families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) break;
    if (i == count)
    {
        printf("vkclipcache: no queue family with graphics\n");
        return false;
    }
    queue_family = queue_info.queueFamilyIndex = i;
    if (!ok(vkCreateDevice(physical, &info, NULL, &device), "vkCreateDevice")) return false;
    vkGetDeviceQueue(device, queue_family, 0, &queue);
    return true;
}

static bool create_depth_image(void)
{
    VkImageCreateInfo info = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                               .imageType = VK_IMAGE_TYPE_2D,
                               .format = VK_FORMAT_D32_SFLOAT,
                               .extent = { SIZE, SIZE, 1 },
                               .mipLevels = 1,
                               .arrayLayers = 1,
                               .samples = VK_SAMPLE_COUNT_1_BIT,
                               .tiling = VK_IMAGE_TILING_OPTIMAL,
                               .usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
                                        VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                               .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
                               .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED };
    VkImageViewCreateInfo view = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                   .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                   .format = VK_FORMAT_D32_SFLOAT,
                                   .subresourceRange = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1 } };
    VkMemoryRequirements req;
    VkDeviceMemory memory;

    if (!ok(vkCreateImage(device, &info, NULL, &depth_image), "vkCreateImage")) return false;
    vkGetImageMemoryRequirements(device, depth_image, &req);
    if (!allocate(req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &memory) ||
        !ok(vkBindImageMemory(device, depth_image, memory, 0), "vkBindImageMemory"))
        return false;
    view.image = depth_image;
    return ok(vkCreateImageView(device, &view, NULL, &depth_view), "vkCreateImageView");
}

static bool create_readback(void)
{
    VkBufferCreateInfo info = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                .size = SIZE * SIZE * sizeof(float),
                                .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                .sharingMode = VK_SHARING_MODE_EXCLUSIVE };
    VkMemoryRequirements req;
    VkDeviceMemory memory;
    void *map;

    if (!ok(vkCreateBuffer(device, &info, NULL, &readback), "vkCreateBuffer")) return false;
    vkGetBufferMemoryRequirements(device, readback, &req);
    if (!allocate(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                  &memory) ||
        !ok(vkBindBufferMemory(device, readback, memory, 0), "vkBindBufferMemory") ||
        !ok(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, &map), "vkMapMemory"))
        return false;
    readback_data = map;
    return true;
}

static bool create_module(const uint32_t *code, size_t size, VkShaderModule *out)
{
    VkShaderModuleCreateInfo info = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                      .codeSize = size,
                                      .pCode = code };

    return ok(vkCreateShaderModule(device, &info, NULL, out), "vkCreateShaderModule");
}

static bool create_objects(void)
{
    VkCommandPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                          .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
                                          .queueFamilyIndex = queue_family };
    VkCommandBufferAllocateInfo cmd_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                             .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                             .commandBufferCount = 1 };
    VkFenceCreateInfo fence_info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkPushConstantRange push = { VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(float) };
    VkPipelineLayoutCreateInfo layout_info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                               .pushConstantRangeCount = 1,
                                               .pPushConstantRanges = &push };

    return ok(vkCreateCommandPool(device, &pool_info, NULL, &cmd_info.commandPool),
              "vkCreateCommandPool") &&
           ok(vkAllocateCommandBuffers(device, &cmd_info, &cmd), "vkAllocateCommandBuffers") &&
           ok(vkCreateFence(device, &fence_info, NULL, &fence), "vkCreateFence") &&
           ok(vkCreatePipelineLayout(device, &layout_info, NULL, &pipeline_layout),
              "vkCreatePipelineLayout") &&
           create_module(vkclipcache_vert, sizeof(vkclipcache_vert), &vert_module) &&
           create_module(vkclipcache_frag, sizeof(vkclipcache_frag), &frag_module) &&
           create_depth_image() && create_readback();
}

static bool create_cache(const void *data, size_t size, VkPipelineCache *out)
{
    VkPipelineCacheCreateInfo info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO,
                                       .initialDataSize = size,
                                       .pInitialData = data };

    return ok(vkCreatePipelineCache(device, &info, NULL, out), "vkCreatePipelineCache");
}

static VkResult try_pipeline(const struct clip_case *c, bool clip, VkPipelineCache cache,
                             VkPipelineCreateFlags flags, VkPipelineCreationFeedback *feedback,
                             VkPipeline *out)
{
    VkPipelineCreationFeedbackCreateInfo feedback_info = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO,
        .pPipelineCreationFeedback = feedback
    };
    VkPipelineRenderingCreateInfo rendering = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
        .pNext = feedback ? &feedback_info : NULL,
        .depthAttachmentFormat = VK_FORMAT_D32_SFLOAT
    };
    VkPipelineShaderStageCreateInfo stages[2] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_VERTEX_BIT,
          .module = vert_module,
          .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
          .module = frag_module,
          .pName = "main" },
    };
    VkPipelineVertexInputStateCreateInfo input = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO
    };
    VkPipelineInputAssemblyStateCreateInfo assembly = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST
    };
    VkViewport viewport = { 0.0f, 0.0f, SIZE, SIZE, MIN_DEPTH, MAX_DEPTH };
    VkRect2D scissor = { { 0, 0 }, { SIZE, SIZE } };
    VkPipelineViewportStateCreateInfo viewport_state = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1,
        .pViewports = &viewport,
        .scissorCount = 1,
        .pScissors = &scissor
    };
    VkPipelineRasterizationDepthClipStateCreateInfoEXT clip_state = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_DEPTH_CLIP_STATE_CREATE_INFO_EXT,
        .depthClipEnable = clip
    };
    VkPipelineRasterizationStateCreateInfo raster = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .pNext = &clip_state,
        .depthClampEnable = c->clamp,
        .polygonMode = VK_POLYGON_MODE_FILL,
        .cullMode = VK_CULL_MODE_NONE,
        .lineWidth = 1.0f
    };
    VkPipelineMultisampleStateCreateInfo multisample = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT
    };
    VkPipelineDepthStencilStateCreateInfo depth_state = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
        .depthTestEnable = VK_TRUE,
        .depthWriteEnable = VK_TRUE,
        .depthCompareOp = VK_COMPARE_OP_ALWAYS
    };
    VkGraphicsPipelineCreateInfo info = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
                                          .pNext = &rendering,
                                          .flags = flags,
                                          .stageCount = c->fragment ? 2 : 1,
                                          .pStages = stages,
                                          .pVertexInputState = &input,
                                          .pInputAssemblyState = &assembly,
                                          .pViewportState = &viewport_state,
                                          .pRasterizationState = &raster,
                                          .pMultisampleState = &multisample,
                                          .pDepthStencilState = &depth_state,
                                          .layout = pipeline_layout };

    return vkCreateGraphicsPipelines(device, cache, 1, &info, NULL, out);
}

static bool create_pipeline(const struct clip_case *c, bool clip, VkPipelineCache cache,
                            VkPipelineCreationFeedback *feedback, VkPipeline *out)
{
    return ok(try_pipeline(c, clip, cache, 0, feedback, out), "vkCreateGraphicsPipelines");
}

/* Replaces *cache with a new one made from its data. */
static bool save_and_load(VkPipelineCache *cache)
{
    VkPipelineCache loaded = VK_NULL_HANDLE;
    size_t size = 0;
    void *data;
    bool done;

    if (!ok(vkGetPipelineCacheData(device, *cache, &size, NULL), "vkGetPipelineCacheData"))
        return false;
    if (!(data = malloc(size)))
    {
        printf("vkclipcache: out of memory for %zu bytes of cache data\n", size);
        return false;
    }
    done = ok(vkGetPipelineCacheData(device, *cache, &size, data), "vkGetPipelineCacheData") &&
           create_cache(data, size, &loaded);
    free(data);
    if (!done) return false;
    vkDestroyPipelineCache(device, *cache, NULL);
    *cache = loaded;
    return true;
}

static bool save_file(const char *path)
{
    static char data[1 << 20];
    size_t size = sizeof(data);
    VkPipelineCache cache;
    VkPipeline pipeline;
    FILE *file;

    if (!create_cache(NULL, 0, &cache) ||
        !create_pipeline(&cases[0], cases[0].first_clip, cache, NULL, &pipeline) ||
        !ok(vkGetPipelineCacheData(device, cache, &size, data), "vkGetPipelineCacheData"))
        return false;
    if ((file = fopen(path, "wb")) && fwrite(data, 1, size, file) == size && !fclose(file))
        return true;
    printf("vkclipcache: cannot write %zu bytes to %s\n", size, path);
    return false;
}

/* Creates the first pipeline of a case again and returns whether it came from
 * the cache. */
static bool first_is_cached(const struct clip_case *c, enum source source, VkPipelineCache cache)
{
    VkPipelineCreationFeedback feedback = { 0 };
    VkPipeline again;

    if (!create_pipeline(c, c->first_clip, cache, &feedback, &again)) return false;
    vkDestroyPipeline(device, again, NULL);
    if (feedback.flags & VK_PIPELINE_CREATION_FEEDBACK_APPLICATION_PIPELINE_CACHE_HIT_BIT)
        return true;
    printf("vkclipcache: %s, %s: the first pipeline created again was no cache hit, "
           "feedback flags %#x\n",
           c->name, source_names[source], feedback.flags);
    return false;
}

static bool load_file(const char *path)
{
    static char data[1 << 20];
    FILE *file = fopen(path, "rb");
    size_t size = file ? fread(data, 1, sizeof(data), file) : 0;
    VkPipelineCache cache;
    bool cached;

    if (!size)
    {
        printf("vkclipcache: cannot read %s\n", path);
        return false;
    }
    fclose(file);
    if (!create_cache(data, size, &cache)) return false;
    cached = first_is_cached(&cases[0], SAVED, cache);
    vkDestroyPipelineCache(device, cache, NULL);
    vkDestroyDevice(device, NULL);
    vkDestroyInstance(instance, NULL);
    return cached;
}

/* Creates the second pipeline of a case with the cache source says. The first
 * pipeline is destroyed again before that for SAVED, as in another process,
 * and after it for SHARED. */
static bool create_second(const struct clip_case *c, enum source source, VkPipeline *out)
{
    VkPipeline first = VK_NULL_HANDLE;
    VkPipelineCache cache = VK_NULL_HANDLE;
    bool done = create_cache(NULL, 0, &cache);

    if (done && source != ALONE) done = create_pipeline(c, c->first_clip, cache, NULL, &first);
    if (done && source == SAVED)
    {
        vkDestroyPipeline(device, first, NULL);
        first = VK_NULL_HANDLE;
        done = save_and_load(&cache);
    }
    if (done && source != ALONE) done = first_is_cached(c, source, cache);
    done = done && create_pipeline(c, !c->first_clip, cache, NULL, out);
    if (first) vkDestroyPipeline(device, first, NULL);
    if (cache) vkDestroyPipelineCache(device, cache, NULL);
    return done;
}

static void depth_barrier(VkPipelineStageFlags2 src_stage, VkAccessFlags2 src_access,
                          VkPipelineStageFlags2 dst_stage, VkAccessFlags2 dst_access,
                          VkImageLayout old_layout, VkImageLayout new_layout)
{
    VkImageMemoryBarrier2 barrier = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                                      .srcStageMask = src_stage,
                                      .srcAccessMask = src_access,
                                      .dstStageMask = dst_stage,
                                      .dstAccessMask = dst_access,
                                      .oldLayout = old_layout,
                                      .newLayout = new_layout,
                                      .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                      .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                      .image = depth_image,
                                      .subresourceRange = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0,
                                                            1 } };
    VkDependencyInfo dep = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                             .imageMemoryBarrierCount = 1,
                             .pImageMemoryBarriers = &barrier };

    vkCmdPipelineBarrier2(cmd, &dep);
}

static void record(const struct clip_case *c, VkPipeline pipeline)
{
    const VkPipelineStageFlags2 depth_stages = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
                                               VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
    const VkAccessFlags2 depth_access = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                                        VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    VkRenderingAttachmentInfo attachment = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
        .imageView = depth_view,
        .imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        .clearValue.depthStencil = { CLEAR_DEPTH, 0 }
    };
    VkRenderingInfo info = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                             .renderArea = { { 0, 0 }, { SIZE, SIZE } },
                             .layerCount = 1,
                             .pDepthAttachment = &attachment };
    VkBufferImageCopy region = { .imageSubresource = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1 },
                                 .imageExtent = { SIZE, SIZE, 1 } };
    VkMemoryBarrier2 host = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                              .srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                              .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
                              .dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT,
                              .dstAccessMask = VK_ACCESS_2_HOST_READ_BIT };
    VkDependencyInfo host_dep = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                                  .memoryBarrierCount = 1,
                                  .pMemoryBarriers = &host };

    depth_barrier(VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT, depth_stages,
                  depth_access, VK_IMAGE_LAYOUT_UNDEFINED,
                  VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL);
    vkCmdBeginRendering(cmd, &info);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdPushConstants(cmd, pipeline_layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(float),
                       &c->vertex_depth);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    vkCmdEndRendering(cmd);
    depth_barrier(depth_stages, depth_access, VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                  VK_ACCESS_2_TRANSFER_READ_BIT, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
                  VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    vkCmdCopyImageToBuffer(cmd, depth_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback, 1,
                           &region);
    vkCmdPipelineBarrier2(cmd, &host_dep);
}

static bool draw(const struct clip_case *c, VkPipeline pipeline)
{
    VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                       .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    VkSubmitInfo info = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                          .commandBufferCount = 1,
                          .pCommandBuffers = &cmd };

    if (!ok(vkResetCommandBuffer(cmd, 0), "vkResetCommandBuffer") ||
        !ok(vkBeginCommandBuffer(cmd, &begin), "vkBeginCommandBuffer"))
        return false;
    record(c, pipeline);
    return ok(vkEndCommandBuffer(cmd), "vkEndCommandBuffer") &&
           ok(vkResetFences(device, 1, &fence), "vkResetFences") &&
           ok(vkQueueSubmit(queue, 1, &info, fence), "vkQueueSubmit") &&
           ok(vkWaitForFences(device, 1, &fence, VK_TRUE, FENCE_TIMEOUT_NS), "vkWaitForFences");
}

/* Draws one case with one source; returns 0 when every pixel has the depth
 * the case expects, 1 when one has not, 2 when the draw could not run. */
static int run(const struct clip_case *c, enum source source)
{
    VkPipeline pipeline = VK_NULL_HANDLE;
    uint32_t i, wrong = 0;
    float depth = c->expected;
    bool drawn = create_second(c, source, &pipeline) && draw(c, pipeline);

    if (pipeline) vkDestroyPipeline(device, pipeline, NULL);
    if (!drawn) return 2;
    for (i = 0; i < SIZE * SIZE; i++)
    {
        if (fabsf(readback_data[i] - c->expected) <= TOLERANCE) continue;
        if (!wrong++) depth = readback_data[i];
    }
    printf("vkclipcache: %s, %s: depth %.3f, expected %.3f, %u of %u pixels wrong: %s\n", c->name,
           source_names[source], depth, c->expected, wrong, SIZE * SIZE, wrong ? "FAIL" : "ok");
    return wrong ? 1 : 0;
}

/* Returns whether a cache made from the data has all shaders of the first
 * pipeline of the first case, or exits when it cannot tell. */
static bool has_first(const void *data, size_t size)
{
    VkPipelineCache cache;
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkResult result;

    if (!create_cache(data, size, &cache)) exit(2);
    result = try_pipeline(&cases[0], cases[0].first_clip, cache,
                          VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT, NULL, &pipeline);
    if (result != VK_PIPELINE_COMPILE_REQUIRED && !ok(result, "vkCreateGraphicsPipelines")) exit(2);
    if (pipeline) vkDestroyPipeline(device, pipeline, NULL);
    vkDestroyPipelineCache(device, cache, NULL);
    return result == VK_SUCCESS;
}

/* Changes each byte after the header that Vulkan defines. Mesa has the number of
 * entries there, and for each entry a type, which KosmicKrisp does not use, the
 * sizes of its key and data, the key and, at a multiple of 8, the data. */
static int run_damaged(void)
{
    static unsigned char data[1 << 20];
    static bool inside[sizeof(data)]; /* an entry's data */
    size_t size = sizeof(data), at, start, used = 0, entries = 0, bytes = 0;
    VkPipelineCache cache;
    VkPipeline pipeline;

    if (!create_cache(NULL, 0, &cache) ||
        !create_pipeline(&cases[0], cases[0].first_clip, cache, NULL, &pipeline) ||
        !ok(vkGetPipelineCacheData(device, cache, &size, data), "vkGetPipelineCacheData"))
        return 2;
    vkDestroyPipeline(device, pipeline, NULL);
    vkDestroyPipelineCache(device, cache, NULL);
    for (at = 36; at + 12 <= size; at = (start + 3) & ~(size_t)3)
    {
        uint32_t sizes[2];

        memcpy(sizes, data + at + 4, sizeof(sizes));
        start = (at + 12 + sizes[0] + 7) & ~(size_t)7;
        if (start > size || sizes[1] > size - start) break;
        memset(inside + start, true, sizes[1]);
        start += sizes[1];
        bytes += sizes[1];
        entries++;
    }
    if (entries != 2 || !has_first(data, size))
    {
        printf("vkclipcache: %zu entries in the first pipeline's cache data, or not its shaders\n",
               entries);
        return 2;
    }
    for (at = 32; at < size; at++)
    {
        bool found;

        data[at] ^= 0x55;
        found = has_first(data, size);
        data[at] ^= 0x55;
        if (found && inside[at] && !used++)
            printf("vkclipcache: damaged: byte %zu of %zu is the first that is not noticed\n", at, size);
    }
    printf("vkclipcache: damaged: %zu of %zu changed bytes in %zu entries not noticed: %s\n", used,
           bytes, entries, used ? "FAIL" : "ok");
    return used ? 3 : 0;
}

int main(int argc, char **argv)
{
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                              .pApplicationName = "mach9 vkclipcache",
                              .apiVersion = VK_API_VERSION_1_3 };
    VkInstanceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                                  .pApplicationInfo = &app };
    PFN_vkGetInstanceProcAddr get_instance_proc;
    PFN_vkCreateInstance create_instance;
    int status = 0;
    size_t i;
    void *loader;

    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc != 2 && (argc != 4 || (strcmp(argv[2], "save") && strcmp(argv[2], "load"))))
    {
        printf("usage: %s <libvulkan.1.dylib> [save|load <file>]\n", argv[0]);
        return 2;
    }
    /* A Mesa driver with a disk cache looks there for what an application's
     * pipeline cache lacks, and reports that as a hit too. The shaders the
     * alone draw stored would then hide both a wrong key and an unused
     * cache. */
    if (argc == 2 && setenv("MESA_SHADER_CACHE_DISABLE", "true", 1))
    {
        printf("vkclipcache: cannot set MESA_SHADER_CACHE_DISABLE\n");
        return 2;
    }
    start_watchdog();
    if (!(loader = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL)))
    {
        printf("vkclipcache: cannot load %s: %s\n", argv[1], dlerror());
        return 2;
    }
    get_instance_proc = (PFN_vkGetInstanceProcAddr)dlsym(loader, "vkGetInstanceProcAddr");
    if (!get_instance_proc)
    {
        printf("vkclipcache: %s has no vkGetInstanceProcAddr\n", argv[1]);
        return 2;
    }
    create_instance = (PFN_vkCreateInstance)get_instance_proc(NULL, "vkCreateInstance");
    if (!create_instance || !ok(create_instance(&info, NULL, &instance), "vkCreateInstance"))
        return 2;
#define LOAD(name)                                                                                 \
    if (!(name = (PFN_##name)get_instance_proc(instance, #name)))                                  \
    {                                                                                              \
        printf("vkclipcache: the loader has no %s\n", #name);                                      \
        return 2;                                                                                  \
    }
    FUNCS(LOAD)
#undef LOAD
    if (!create_device() || !create_objects()) return 2;
    if (argc == 4 && !strcmp(argv[2], "save")) return save_file(argv[3]) ? 0 : 2;
    if (argc == 4) return load_file(argv[3]) ? 0 : 2;

    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
    {
        enum source source;

        for (source = ALONE; source < SOURCES; source++)
        {
            int result = run(&cases[i], source);

            if (result == 2 || (result == 1 && source == ALONE)) return 2;
            if (result == 1) status = 1;
        }
    }
    return status ? status : run_damaged();
}
