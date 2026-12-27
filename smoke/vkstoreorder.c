/*
 * vkstoreorder <libvulkan.1.dylib> [cache|robust]: check that the last of a
 * shader invocation's stores to a texel stays, with no barrier between them, and
 * that a read after a store gets its value, in compute, fragment, vertex and
 * tessellation evaluation shaders. Vulkan orders an invocation's accesses to
 * one location by program order. Metal can keep the first of two such stores,
 * and a read can miss a store, unless a texture fence is between them (#417,
 * #491), so KosmicKrisp has to put one there.
 *
 * Every invocation of vkstoreorder.comp stores one value and then another to
 * eight texels of its own: with one loop after another, with one store in a
 * loop, with stores in a row, with the first ones in a branch, with two loops
 * on an image of an array and with the first ones in a loop in a loop in a
 * branch. Each shape runs ROUNDS dispatches of 256x256 invocations on an image
 * of each of four formats, and as many draws for each other stage. Only "views"
 * runs on the fifth image, which has two views, and on no other.
 *
 * "ahead" has both stores in one loop, the first one to the texel of the next
 * turn, so the driver must not go by the texels of one turn. "exit" is the same
 * with the second store behind the loop, and does so to one of the eight texels
 * only. "views" stores one value through two views of an image whose formats
 * make other bits of it, so the driver must not take the second store for a
 * repetition of the first.
 *
 * The four with "read" are on an image the shader also reads, in the first
 * format only. "read" reads the texel it stored to in the same turn of a loop,
 * and "read-behind" in a loop behind that of the stores. Both store what they
 * read to another texel, so a read that misses the store leaves the clear value
 * there. "read-loops" is "loops" with a read in a branch that is not taken. Its
 * loops need no fence in vertex functions, see below, and one there makes a
 * long loop lose the device (#498). So the program checks that the MSL has a
 * fence for each store but the last there too, and none inside a loop.
 * "read-ahead" is "ahead" with such a read. There the driver has to keep the
 * order in vertex functions too, with a fence inside the loop, which the program
 * looks for in the MSL of every stage.
 *
 * Metal kept the order of "exit" without a fence too, in this form and in four
 * others, with up to 56 stores in the loop. So the program also counts the
 * fences in the MSL of its shaders, one for each store but the last. It
 * compares the totals, not where the fences are.
 *
 * "buffer" and "buffer-row" store to a texel buffer, in two loops and in a row,
 * in the first two formats. A texel buffer is a texture to Metal too (#504).
 * Without the fences each of these cases lost stores, but other Metal programs
 * lost them only while another process kept the GPU busy. So the fences of these
 * shapes are counted as well.
 *
 * Run it with MESA_KK_DEBUG=msl and MESA_LOG_FILE set, for KosmicKrisp to write
 * the MSL into that file, and with MESA_SHADER_CACHE_DISABLE=true, as a cached
 * shader has no MSL text.
 *
 * The last two stages run as Metal vertex functions, which Metal aborts when
 * they take long. So KosmicKrisp puts no fence into their loops for the order
 * of two stores to an image the shader only writes, and "repeat" passes there
 * only because Metal keeps that order on its own. A fence in the outer loop of
 * "nested" would pass here too:
 * only loops long enough for Metal to abort them would show it. For "branch"
 * and "nested" only the vertex stage shows a missing fence reliably: in
 * tessellation evaluation shaders "nested" passed 14 of 20 cases without it.
 * "ahead" does not run in these stages, as only a fence in the loop orders it.
 *
 * Prints a line per case. Exits with 2 as soon as a case cannot run (a
 * missing feature, no MSL in MESA_LOG_FILE, a failed setup, submit or wait),
 * else with 1 when a texel does not hold the last value or a fence is missing,
 * 0 otherwise. A watchdog ends a run that hangs with 2. Build it against the
 * Vulkan headers (-I) the loader was built with.
 *
 * A run that got through every case destroys the device and the instance:
 * KosmicKrisp then prints the statistics of its disk cache, which the bundle
 * step reads after more runs. The program creates SHAPES pipelines for each of
 * the STAGES and passes no pipeline cache. It also blits one image to another
 * and checks the texels, since KosmicKrisp blits with shaders of its own, which
 * are in that cache too. "cache" and "robust" are the runs on that cache. They
 * count no fences and take no MESA_LOG_FILE, as a cached shader has no MSL to
 * count them in. With "robust" the device has robustBufferAccess2, with which
 * KosmicKrisp translates all of the shaders anew.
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
#include <sys/stat.h>
#include <unistd.h>

#include "vkstoreorder.comp.h"
#include "vkstoreorder.frag.h"
#include "vkstoreorder.points.h"
#include "vkstoreorder.tesc.h"
#include "vkstoreorder.tese.h"
#include "vkstoreorder.vert.h"

#define WIDTH 256u
#define HEIGHT 2048u /* 256 rows of invocations, eight texels each */
#define ROUNDS 4
#define SHAPES 15u
#define AHEAD 6u
#define VIEWS 7u
#define READ 8u
#define READ_LOOPS 10u
#define READ_AHEAD 11u
#define EXIT 12u
#define BUFFER 13u /* the first shape on a texel buffer */
#define STAGES 4u
#define FORMATS 5u
#define BUFFER_FORMATS 2u
/* KosmicKrisp loses the device after 10 s in one submit. A longer wait has a
 * hang reported as that, and leaves time for the GPU's other work. */
#define FENCE_TIMEOUT_NS 12000000000ull
#define WATCHDOG_SECONDS 20

#define FUNCS(X)                                                                                   \
    X(vkEnumeratePhysicalDevices)                                                                  \
    X(vkGetPhysicalDeviceProperties)                                                               \
    X(vkGetPhysicalDeviceFeatures)                                                                 \
    X(vkGetPhysicalDeviceFormatProperties)                                                         \
    X(vkGetPhysicalDeviceMemoryProperties)                                                         \
    X(vkGetPhysicalDeviceQueueFamilyProperties)                                                    \
    X(vkCreateDevice)                                                                              \
    X(vkGetDeviceQueue)                                                                            \
    X(vkCreateBuffer)                                                                              \
    X(vkGetBufferMemoryRequirements)                                                               \
    X(vkBindBufferMemory)                                                                          \
    X(vkCreateBufferView)                                                                          \
    X(vkCreateImage)                                                                               \
    X(vkGetImageMemoryRequirements)                                                                \
    X(vkBindImageMemory)                                                                           \
    X(vkCreateImageView)                                                                           \
    X(vkAllocateMemory)                                                                            \
    X(vkMapMemory)                                                                                 \
    X(vkCreateShaderModule)                                                                        \
    X(vkCreateDescriptorSetLayout)                                                                 \
    X(vkCreatePipelineLayout)                                                                      \
    X(vkCreateComputePipelines)                                                                    \
    X(vkCreateGraphicsPipelines)                                                                   \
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
    X(vkCmdBeginRendering)                                                                         \
    X(vkCmdDraw)                                                                                   \
    X(vkCmdEndRendering)                                                                           \
    X(vkCmdPipelineBarrier)                                                                        \
    X(vkCmdClearColorImage)                                                                        \
    X(vkCmdBlitImage)                                                                              \
    X(vkCmdFillBuffer)                                                                             \
    X(vkCmdCopyImageToBuffer)                                                                      \
    X(vkDestroyPipeline)                                                                           \
    X(vkDestroyPipelineLayout)                                                                     \
    X(vkDestroyShaderModule)                                                                       \
    X(vkDestroyDescriptorPool)                                                                     \
    X(vkDestroyDescriptorSetLayout)                                                                \
    X(vkDestroyImageView)                                                                          \
    X(vkDestroyImage)                                                                              \
    X(vkDestroyBufferView)                                                                         \
    X(vkDestroyBuffer)                                                                             \
    X(vkFreeMemory)                                                                                \
    X(vkDestroyFence)                                                                              \
    X(vkDestroyCommandPool)                                                                        \
    X(vkDestroyDevice)                                                                             \
    X(vkDestroyInstance)

#define DECLARE(name) static PFN_##name name;
FUNCS(DECLARE)
#undef DECLARE

/* The SHAPE values of vkstoreorder.comp. */
static const char *const shapes[SHAPES] = { "loops",   "repeat", "straight", "branch",
                                            "indexed", "nested", "ahead",    "views",
                                            "read",    "read-behind", "read-loops",
                                            "read-ahead", "exit", "buffer", "buffer-row" };

enum stage
{
    COMPUTE,
    FRAGMENT,
    VERTEX,
    TESS_EVAL
};
static const char *const stages[STAGES] = { "compute", "fragment", "vertex", "tess_eval" };

/* What a texel holds after FIRST and after LAST of vkstoreorder.comp. The
 * third and fourth are not on Metal's list of formats for read_write textures.
 * An image with a second view is for "views", and holds first after ONE through
 * the first view and last after ONE through the second. */
static const struct format
{
    const char *name;
    VkFormat format;
    uint32_t first, last;
    VkFormat second_view;
} formats[FORMATS] = {
    { "R32_SFLOAT", VK_FORMAT_R32_SFLOAT, 0x3f800000u, 0, VK_FORMAT_UNDEFINED },
    { "R8G8B8A8_UNORM", VK_FORMAT_R8G8B8A8_UNORM, 0x00ff00ffu, 0xff00ff00u,
      VK_FORMAT_UNDEFINED },
    { "R16G16_SFLOAT", VK_FORMAT_R16G16_SFLOAT, 0x00003c00u, 0x3c000000u, VK_FORMAT_UNDEFINED },
    { "B10G11R11_UFLOAT", VK_FORMAT_B10G11R11_UFLOAT_PACK32, 0x780003c0u, 0x001e0000u,
      VK_FORMAT_UNDEFINED },
    { "R8G8B8A8_UNORM+SNORM", VK_FORMAT_R8G8B8A8_UNORM, 0xffffffffu, 0x7f7f7f7fu,
      VK_FORMAT_R8G8B8A8_SNORM },
};

static VkPhysicalDevice physical;
static VkPhysicalDeviceMemoryProperties memory_properties;
static VkDevice device;
static VkQueue queue;
static VkCommandPool command_pool;
static VkCommandBuffer cmd;
static VkFence fence;
static VkDescriptorSetLayout set_layout;
static VkDescriptorPool descriptor_pool;
static VkPipelineLayout pipeline_layout;
static VkPipeline pipelines[STAGES][SHAPES];
static const char *msl_path;
static bool fence_missing, fence_in_loop;
static VkImage images[FORMATS];
static VkImageView views[FORMATS][2];
static VkDescriptorSet sets[FORMATS];
static VkBuffer readback;
static VkBufferView buffer_views[BUFFER_FORMATS];
/* Of the images and the buffer. */
static VkDeviceMemory memories[FORMATS + 1];
static uint32_t memory_count;
/* A fragment for each of the 256x256 invocations of a fragment shader. */
static const VkRect2D draw_area = { { 0, 0 }, { WIDTH, 256 } };
static const VkShaderStageFlags store_stages =
    VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_VERTEX_BIT |
    VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT;
static const uint32_t *texels;

static bool ok(VkResult result, const char *what)
{
    if (result == VK_SUCCESS) return true;
    printf("vkstoreorder: %s failed: %d\n", what, (int)result);
    return false;
}

static void watchdog(int sig)
{
    static const char message[] = "vkstoreorder: no result within the watchdog's limit\n";

    (void)sig;
    (void)write(STDOUT_FILENO, message, sizeof(message) - 1);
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
        printf("vkstoreorder: no memory type with flags %#x in %#x\n", flags, req.memoryTypeBits);
        return false;
    }
    info.memoryTypeIndex = i;
    if (!ok(vkAllocateMemory(device, &info, NULL, out), "vkAllocateMemory")) return false;
    memories[memory_count++] = *out;
    return true;
}

static bool create_device(bool robust)
{
    static const char *const robustness2 = VK_EXT_ROBUSTNESS_2_EXTENSION_NAME;
    VkPhysicalDeviceFeatures features;
    VkPhysicalDeviceFeatures enable = { .tessellationShader = VK_TRUE,
                                        .vertexPipelineStoresAndAtomics = VK_TRUE,
                                        .fragmentStoresAndAtomics = VK_TRUE,
                                        .shaderStorageImageWriteWithoutFormat = VK_TRUE,
                                        .shaderStorageImageArrayDynamicIndexing = VK_TRUE };
    VkPhysicalDeviceVulkan13Features enable13 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
        .dynamicRendering = VK_TRUE
    };
    VkPhysicalDeviceRobustness2FeaturesEXT enable_robust = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT,
        .robustBufferAccess2 = VK_TRUE
    };
    VkPhysicalDeviceProperties props;
    float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                           .queueCount = 1,
                                           .pQueuePriorities = &priority };
    VkDeviceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                .pNext = &enable13,
                                .queueCreateInfoCount = 1,
                                .pQueueCreateInfos = &queue_info,
                                .pEnabledFeatures = &enable };
    VkCommandPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                          .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT };
    VkCommandBufferAllocateInfo cmd_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                             .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                             .commandBufferCount = 1 };
    VkFenceCreateInfo fence_info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkQueueFamilyProperties families[16];
    uint32_t count = 16, i;

    vkGetPhysicalDeviceProperties(physical, &props);
    vkGetPhysicalDeviceFeatures(physical, &features);
    vkGetPhysicalDeviceMemoryProperties(physical, &memory_properties);
    printf("vkstoreorder: device %s, driverVersion %#x\n", props.deviceName, props.driverVersion);
    if (props.limits.maxTexelBufferElements < WIDTH * HEIGHT)
    {
        printf("vkstoreorder: a texel buffer has at most %u elements\n",
               props.limits.maxTexelBufferElements);
        return false;
    }
    if (!features.shaderStorageImageWriteWithoutFormat || !features.fragmentStoresAndAtomics ||
        !features.vertexPipelineStoresAndAtomics || !features.tessellationShader ||
        !features.shaderStorageImageArrayDynamicIndexing)
    {
        printf("vkstoreorder: the device lacks shaderStorageImageWriteWithoutFormat, "
               "fragmentStoresAndAtomics, vertexPipelineStoresAndAtomics, tessellationShader or "
               "shaderStorageImageArrayDynamicIndexing\n");
        return false;
    }
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    for (i = 0; i < count; i++)
        if ((families[i].queueFlags & VK_QUEUE_COMPUTE_BIT) &&
            (families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT))
            break;
    if (i == count)
    {
        printf("vkstoreorder: no queue family with compute and graphics\n");
        return false;
    }
    queue_info.queueFamilyIndex = pool_info.queueFamilyIndex = i;
    if (robust)
    {
        enable.robustBufferAccess = VK_TRUE;
        enable13.pNext = &enable_robust;
        info.enabledExtensionCount = 1;
        info.ppEnabledExtensionNames = &robustness2;
    }
    if (!ok(vkCreateDevice(physical, &info, NULL, &device), "vkCreateDevice")) return false;
    vkGetDeviceQueue(device, i, 0, &queue);
    if (!ok(vkCreateCommandPool(device, &pool_info, NULL, &command_pool), "vkCreateCommandPool"))
        return false;
    cmd_info.commandPool = command_pool;
    return ok(vkAllocateCommandBuffers(device, &cmd_info, &cmd), "vkAllocateCommandBuffers") &&
           ok(vkCreateFence(device, &fence_info, NULL, &fence), "vkCreateFence");
}

/* The host-visible buffer the images are copied to, which also is the texel
 * buffer of the shapes that store to one, and its views. */
static bool create_readback(void)
{
    VkBufferCreateInfo info = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                .size = WIDTH * HEIGHT * sizeof(uint32_t),
                                .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                         VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT,
                                .sharingMode = VK_SHARING_MODE_EXCLUSIVE };
    VkBufferViewCreateInfo view_info = { .sType = VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO,
                                         .range = VK_WHOLE_SIZE };
    VkFormatProperties properties;
    VkMemoryRequirements req;
    VkDeviceMemory memory;
    uint32_t i;
    void *map;

    if (!ok(vkCreateBuffer(device, &info, NULL, &readback), "vkCreateBuffer")) return false;
    vkGetBufferMemoryRequirements(device, readback, &req);
    if (!allocate(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                  &memory) ||
        !ok(vkBindBufferMemory(device, readback, memory, 0), "vkBindBufferMemory") ||
        !ok(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, &map), "vkMapMemory"))
        return false;
    texels = map;
    view_info.buffer = readback;
    for (i = 0; i < BUFFER_FORMATS; i++)
    {
        view_info.format = formats[i].format;
        vkGetPhysicalDeviceFormatProperties(physical, formats[i].format, &properties);
        if (!(properties.bufferFeatures & VK_FORMAT_FEATURE_STORAGE_TEXEL_BUFFER_BIT))
        {
            printf("vkstoreorder: %s is no format of storage texel buffers\n", formats[i].name);
            return false;
        }
        if (!ok(vkCreateBufferView(device, &view_info, NULL, &buffer_views[i]),
                "vkCreateBufferView"))
            return false;
    }
    return true;
}

static bool stores_to(VkFormat format, const char *name)
{
    VkFormatProperties properties;

    vkGetPhysicalDeviceFormatProperties(physical, format, &properties);
    if (properties.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) return true;
    printf("vkstoreorder: %s is no format of storage images\n", name);
    return false;
}

/* The image of formats[i], and its two views in sets[i]: the same view twice
 * if the format has no second one. Every set has a texel buffer, as every
 * shader names it, but no shape stores to that of a format without one. */
static bool create_image(uint32_t i)
{
    VkImageCreateInfo info = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                               .imageType = VK_IMAGE_TYPE_2D,
                               .format = formats[i].format,
                               .extent = { WIDTH, HEIGHT, 1 },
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
                                        .format = formats[i].format,
                                        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0,
                                                              1 } };
    VkDescriptorImageInfo image_infos[2] = { { .imageLayout = VK_IMAGE_LAYOUT_GENERAL },
                                             { .imageLayout = VK_IMAGE_LAYOUT_GENERAL } };
    VkWriteDescriptorSet writes[2] = {
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
          .dstSet = sets[i],
          .descriptorCount = 2,
          .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
          .pImageInfo = image_infos },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
          .dstSet = sets[i],
          .dstBinding = 1,
          .descriptorCount = 1,
          .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER,
          .pTexelBufferView = &buffer_views[i < BUFFER_FORMATS ? i : 0] },
    };
    VkMemoryRequirements req;
    VkDeviceMemory memory;

    if (!stores_to(formats[i].format, formats[i].name)) return false;
    if (formats[i].second_view)
    {
        if (!stores_to(formats[i].second_view, formats[i].name)) return false;
        info.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    }
    if (!ok(vkCreateImage(device, &info, NULL, &images[i]), "vkCreateImage")) return false;
    vkGetImageMemoryRequirements(device, images[i], &req);
    view_info.image = images[i];
    if (!allocate(req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &memory) ||
        !ok(vkBindImageMemory(device, images[i], memory, 0), "vkBindImageMemory") ||
        !ok(vkCreateImageView(device, &view_info, NULL, &views[i][0]), "vkCreateImageView"))
        return false;
    if (formats[i].second_view)
    {
        view_info.format = formats[i].second_view;
        if (!ok(vkCreateImageView(device, &view_info, NULL, &views[i][1]), "vkCreateImageView"))
            return false;
    }
    image_infos[0].imageView = views[i][0];
    image_infos[1].imageView = views[i][formats[i].second_view ? 1 : 0];
    vkUpdateDescriptorSets(device, 2, writes, 0, NULL);
    return true;
}

static bool create_module(const uint32_t *code, size_t size, VkShaderModule *module)
{
    VkShaderModuleCreateInfo info = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                      .codeSize = size,
                                      .pCode = code };

    return ok(vkCreateShaderModule(device, &info, NULL, module), "vkCreateShaderModule");
}

/* The pipeline of a draw without attachments whose shader of the stage has the
 * stores and the specialization spec: a triangle for a fragment shader, a point
 * for each invocation of a vertex shader, a patch for each four invocations of
 * a tessellation evaluation shader. The points are clipped, not dropped by
 * rasterizer discard: with it "straight" lost about 800 texels in a vertex
 * shader that has no fence, clipped it loses about 75000. */
static bool create_draw_pipeline(enum stage stage, const VkSpecializationInfo *spec,
                                 VkPipeline *pipeline)
{
#define SHADER(bit, name, specialization)                                                          \
    {                                                                                              \
        VK_SHADER_STAGE_##bit##_BIT, name, sizeof(name), specialization                            \
    }
    static const VkPrimitiveTopology topologies[STAGES] = {
        [FRAGMENT] = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
        [VERTEX] = VK_PRIMITIVE_TOPOLOGY_POINT_LIST,
        [TESS_EVAL] = VK_PRIMITIVE_TOPOLOGY_PATCH_LIST,
    };
    const struct
    {
        VkShaderStageFlagBits bit;
        const uint32_t *code;
        size_t size;
        const VkSpecializationInfo *spec;
    } sources[STAGES][3] = {
        [FRAGMENT] = { SHADER(VERTEX, vkstoreorder_vert, NULL),
                       SHADER(FRAGMENT, vkstoreorder_frag, spec) },
        [VERTEX] = { SHADER(VERTEX, vkstoreorder_points, spec) },
        [TESS_EVAL] = { SHADER(VERTEX, vkstoreorder_vert, NULL),
                        SHADER(TESSELLATION_CONTROL, vkstoreorder_tesc, NULL),
                        SHADER(TESSELLATION_EVALUATION, vkstoreorder_tese, spec) },
    };
#undef SHADER
    VkPipelineShaderStageCreateInfo shaders[3];
    VkPipelineTessellationStateCreateInfo tessellation = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_STATE_CREATE_INFO,
        .patchControlPoints = 1
    };
    VkPipelineVertexInputStateCreateInfo vertex_input = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO
    };
    VkPipelineInputAssemblyStateCreateInfo assembly = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = topologies[stage]
    };
    VkViewport viewport = { 0.0f, 0.0f, WIDTH, 256.0f, 0.0f, 1.0f };
    VkPipelineViewportStateCreateInfo viewport_state = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1,
        .pViewports = &viewport,
        .scissorCount = 1,
        .pScissors = &draw_area
    };
    VkPipelineRasterizationStateCreateInfo raster = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .polygonMode = VK_POLYGON_MODE_FILL,
        .cullMode = VK_CULL_MODE_NONE,
        .lineWidth = 1.0f
    };
    VkPipelineMultisampleStateCreateInfo multisample = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT
    };
    VkPipelineRenderingCreateInfo rendering = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO
    };
    VkGraphicsPipelineCreateInfo info = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
                                          .pNext = &rendering,
                                          .pStages = shaders,
                                          .pVertexInputState = &vertex_input,
                                          .pInputAssemblyState = &assembly,
                                          .pTessellationState = &tessellation,
                                          .pViewportState = &viewport_state,
                                          .pRasterizationState = &raster,
                                          .pMultisampleState = &multisample,
                                          .layout = pipeline_layout };
    uint32_t count;

    for (count = 0; count < 3 && sources[stage][count].code; count++)
    {
        shaders[count] = (VkPipelineShaderStageCreateInfo){
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = sources[stage][count].bit,
            .pName = "main",
            .pSpecializationInfo = sources[stage][count].spec
        };
        if (!create_module(sources[stage][count].code, sources[stage][count].size,
                           &shaders[count].module))
            return false;
    }
    info.stageCount = count;
    if (!ok(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, NULL, pipeline),
            "vkCreateGraphicsPipelines"))
        return false;
    while (count) vkDestroyShaderModule(device, shaders[--count].module, NULL);
    return true;
}

static long msl_size(void)
{
    struct stat st;

    return !msl_path || stat(msl_path, &st) ? 0 : (long)st.st_size;
}

static uint32_t count_in(const char *text, const char *word)
{
    uint32_t count = 0;

    while ((text = strstr(text, word)))
    {
        text++;
        count++;
    }
    return count;
}

/* The fences inside of loops, all of which the driver writes with for. */
static uint32_t count_in_loops(const char *msl)
{
    uint32_t depth = 0, loop = 0, count = 0;

    for (; *msl; msl++)
    {
        if (!loop && !strncmp(msl, "for (", 5)) loop = depth + 1;
        if (loop && !strncmp(msl, ".fence()", 8)) count++;
        if (*msl == '{') depth++;
        if (*msl == '}' && --depth < loop) loop = 0;
    }
    return count;
}

/* Checks that each store but the last has a fence in the MSL that the driver
 * wrote for the shape from start on, and for "read-loops" that none is in a
 * loop. For "read-ahead" only that one is in the loop. False if there is no
 * MSL. */
static bool check_fences(enum stage stage, uint32_t shape, long start)
{
    static char msl[1 << 20];
    FILE *file = fopen(msl_path, "rb");
    uint32_t stores, fences, in_loops;

    msl[0] = 0;
    if (file)
    {
        fseek(file, start, SEEK_SET);
        msl[fread(msl, 1, sizeof(msl) - 1, file)] = 0;
        fclose(file);
    }
    stores = count_in(msl, ".write(");
    fences = count_in(msl, ".fence()");
    if (stores < 2)
    {
        printf("vkstoreorder: %s %s: MESA_LOG_FILE has the MSL of %u stores\n", stages[stage],
               shapes[shape], stores);
        return false;
    }
    if (shape == READ_AHEAD)
    {
        in_loops = count_in_loops(msl);
        printf("vkstoreorder: %s %s: %u fences in the loop: %s\n", stages[stage], shapes[shape],
               in_loops, in_loops ? "ok" : "none between the stores of two turns");
        fence_missing |= !in_loops;
        return true;
    }
    printf("vkstoreorder: %s %s: %u stores and %u fences: %s\n", stages[stage], shapes[shape],
           stores, fences, fences + 1 == stores ? "ok" : "not one for each store but the last");
    fence_missing |= fences + 1 != stores;
    in_loops = shape == READ_LOOPS ? count_in_loops(msl) : 0;
    if (in_loops)
    {
        printf("vkstoreorder: %s %s: %u fences in a loop\n", stages[stage], shapes[shape],
               in_loops);
        fence_in_loop = true;
    }
    return true;
}

static bool create_pipelines(void)
{
    VkDescriptorSetLayoutBinding bindings[2] = {
        { 0, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 2, store_stages, NULL },
        { 1, VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, 1, store_stages, NULL },
    };
    VkDescriptorSetLayoutCreateInfo set_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 2,
        .pBindings = bindings
    };
    VkPushConstantRange push = { store_stages, 0, 2 * sizeof(int32_t) };
    VkDescriptorSetLayout set_layouts[FORMATS];
    VkPipelineLayoutCreateInfo layout_info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                               .setLayoutCount = 1,
                                               .pSetLayouts = &set_layout,
                                               .pushConstantRangeCount = 1,
                                               .pPushConstantRanges = &push };
    VkDescriptorPoolSize sizes[2] = { { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 2 * FORMATS },
                                      { VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, FORMATS } };
    VkDescriptorPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                             .maxSets = FORMATS,
                                             .poolSizeCount = 2,
                                             .pPoolSizes = sizes };
    VkDescriptorSetAllocateInfo alloc = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                          .descriptorSetCount = FORMATS,
                                          .pSetLayouts = set_layouts };
    uint32_t stage, shape, i;
    VkSpecializationMapEntry entry = { 0, 0, sizeof(uint32_t) };
    VkSpecializationInfo spec = { 1, &entry, sizeof(uint32_t), &shape };
    VkComputePipelineCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                   .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                   .pName = "main",
                   .pSpecializationInfo = &spec },
    };

    if (!ok(vkCreateDescriptorSetLayout(device, &set_info, NULL, &set_layout),
            "vkCreateDescriptorSetLayout") ||
        !ok(vkCreatePipelineLayout(device, &layout_info, NULL, &pipeline_layout),
            "vkCreatePipelineLayout") ||
        !ok(vkCreateDescriptorPool(device, &pool_info, NULL, &descriptor_pool),
            "vkCreateDescriptorPool") ||
        !create_module(vkstoreorder_comp, sizeof(vkstoreorder_comp), &info.stage.module))
        return false;
    alloc.descriptorPool = descriptor_pool;
    for (i = 0; i < FORMATS; i++) set_layouts[i] = set_layout;
    if (!ok(vkAllocateDescriptorSets(device, &alloc, sets), "vkAllocateDescriptorSets"))
        return false;
    info.layout = pipeline_layout;
    for (shape = 0; shape < SHAPES; shape++)
    {
        for (stage = COMPUTE; stage < STAGES; stage++)
        {
            const long start = msl_size();

            if (stage == COMPUTE
                    ? !ok(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &info, NULL,
                                                   &pipelines[COMPUTE][shape]),
                          "vkCreateComputePipelines")
                    : !create_draw_pipeline(stage, &spec, &pipelines[stage][shape]))
                return false;
            if ((shape >= READ_AHEAD || (shape == READ_LOOPS && stage >= VERTEX)) && msl_path &&
                !check_fences(stage, shape, start))
                return false;
        }
    }
    vkDestroyShaderModule(device, info.stage.module, NULL);
    return true;
}

static void destroy_all(VkInstance instance)
{
    uint32_t stage, i;

    for (stage = 0; stage < STAGES; stage++)
        for (i = 0; i < SHAPES; i++) vkDestroyPipeline(device, pipelines[stage][i], NULL);
    for (i = 0; i < FORMATS; i++)
    {
        vkDestroyImageView(device, views[i][0], NULL);
        vkDestroyImageView(device, views[i][1], NULL);
        vkDestroyImage(device, images[i], NULL);
    }
    for (i = 0; i < BUFFER_FORMATS; i++) vkDestroyBufferView(device, buffer_views[i], NULL);
    vkDestroyBuffer(device, readback, NULL);
    for (i = 0; i < memory_count; i++) vkFreeMemory(device, memories[i], NULL);
    vkDestroyPipelineLayout(device, pipeline_layout, NULL);
    vkDestroyDescriptorPool(device, descriptor_pool, NULL);
    vkDestroyDescriptorSetLayout(device, set_layout, NULL);
    vkDestroyFence(device, fence, NULL);
    vkDestroyCommandPool(device, command_pool, NULL);
    vkDestroyDevice(device, NULL);
    vkDestroyInstance(instance, NULL);
}

/* A barrier over everything before and after it. */
static void barrier(void)
{
    VkMemoryBarrier memory = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                               .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                               .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT |
                                                VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_HOST_READ_BIT };

    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                         VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1,
                         &memory, 0, NULL, 0, NULL);
}

static bool begin_commands(void)
{
    VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                       .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };

    return ok(vkResetCommandBuffer(cmd, 0), "vkResetCommandBuffer") &&
           ok(vkBeginCommandBuffer(cmd, &begin), "vkBeginCommandBuffer");
}

/* Clears the image of formats[i], whatever it held. */
static void clear_image(uint32_t i, float value)
{
    const VkClearColorValue clear = { .float32 = { value, value, value, value } };
    static const VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    VkImageMemoryBarrier to_general = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                        .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                                        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                                        .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                        .image = images[i],
                                        .subresourceRange = range };

    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                         0, NULL, 0, NULL, 1, &to_general);
    vkCmdClearColorImage(cmd, images[i], VK_IMAGE_LAYOUT_GENERAL, &clear, 1, &range);
    barrier();
}

/* Copies the image of formats[i] to the readback buffer. */
static void copy_image(uint32_t i)
{
    VkBufferImageCopy region = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                                 .imageExtent = { WIDTH, HEIGHT, 1 } };

    barrier();
    vkCmdCopyImageToBuffer(cmd, images[i], VK_IMAGE_LAYOUT_GENERAL, readback, 1, &region);
}

/* Makes the readback buffer visible to the host, and runs it all. */
static bool finish_commands(void)
{
    VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                            .commandBufferCount = 1,
                            .pCommandBuffers = &cmd };

    barrier();
    return ok(vkEndCommandBuffer(cmd), "vkEndCommandBuffer") &&
           ok(vkResetFences(device, 1, &fence), "vkResetFences") &&
           ok(vkQueueSubmit(queue, 1, &submit, fence), "vkQueueSubmit") &&
           ok(vkWaitForFences(device, 1, &fence, VK_TRUE, FENCE_TIMEOUT_NS), "vkWaitForFences");
}

/* One dispatch or draw of a shape on the image of formats[i], cleared to a
 * value no store has, and the image copied to the readback buffer. Or the same
 * on the readback buffer itself. */
static bool run_round(enum stage stage, uint32_t shape, uint32_t i)
{
    static const uint32_t vertices[STAGES] = {
        [FRAGMENT] = 3, [VERTEX] = WIDTH * 256, [TESS_EVAL] = WIDTH * 256 / 4
    };
    const VkPipelineBindPoint point =
        stage == COMPUTE ? VK_PIPELINE_BIND_POINT_COMPUTE : VK_PIPELINE_BIND_POINT_GRAPHICS;
    VkRenderingInfo rendering = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                                  .renderArea = draw_area,
                                  .layerCount = 1 };
    static const int32_t push[2] = { 0, 1 };

    if (!begin_commands()) return false;
    if (shape >= BUFFER)
    {
        vkCmdFillBuffer(cmd, readback, 0, VK_WHOLE_SIZE, 0x80808080u);
        barrier();
    }
    else
        clear_image(i, 0.5f);
    vkCmdBindPipeline(cmd, point, pipelines[stage][shape]);
    vkCmdBindDescriptorSets(cmd, point, pipeline_layout, 0, 1, &sets[i], 0, NULL);
    vkCmdPushConstants(cmd, pipeline_layout, store_stages, 0, sizeof(push), push);
    if (stage == COMPUTE)
        vkCmdDispatch(cmd, WIDTH / 8, 256 / 8, 1);
    else
    {
        vkCmdBeginRendering(cmd, &rendering);
        vkCmdDraw(cmd, vertices[stage], 1, 0, 0);
        vkCmdEndRendering(cmd);
    }
    if (shape < BUFFER) copy_image(i);
    return finish_commands();
}

/* A blit of 1.0 from the R32_SFLOAT image to the R8G8B8A8_UNORM one, which
 * holds 0.0 before. Sets *wrong to the texels that are not red after it. */
static bool run_blit(uint32_t *wrong)
{
    static const VkImageSubresourceLayers layers = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
    const VkImageBlit blit = { layers, { { 0, 0, 0 }, { WIDTH, HEIGHT, 1 } },
                               layers, { { 0, 0, 0 }, { WIDTH, HEIGHT, 1 } } };
    uint32_t texel;

    if (!begin_commands()) return false;
    clear_image(0, 1.0f);
    clear_image(1, 0.0f);
    vkCmdBlitImage(cmd, images[0], VK_IMAGE_LAYOUT_GENERAL, images[1], VK_IMAGE_LAYOUT_GENERAL, 1,
                   &blit, VK_FILTER_NEAREST);
    copy_image(1);
    if (!finish_commands()) return false;
    *wrong = 0;
    for (texel = 0; texel < WIDTH * HEIGHT; texel++) *wrong += texels[texel] != 0xff0000ffu;
    return true;
}

int main(int argc, char **argv)
{
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                              .apiVersion = VK_API_VERSION_1_3 };
    VkInstanceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                                  .pApplicationInfo = &app };
    PFN_vkGetInstanceProcAddr get_proc;
    PFN_vkCreateInstance create_instance;
    VkInstance instance;
    uint32_t count = 1, stage, shape, i, round, texel, wrong;
    bool failed = false;
    void *loader;
    VkResult res;

    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc != 2 && (argc != 3 || (strcmp(argv[2], "cache") && strcmp(argv[2], "robust"))))
    {
        printf("usage: vkstoreorder <libvulkan.1.dylib> [cache|robust]\n");
        return 2;
    }
    if (argc == 2 && (!(msl_path = getenv("MESA_LOG_FILE")) || !getenv("MESA_KK_DEBUG")))
    {
        printf("vkstoreorder: run it with MESA_KK_DEBUG=msl and MESA_LOG_FILE set\n");
        return 2;
    }
    signal(SIGALRM, watchdog);
    alarm(WATCHDOG_SECONDS);
    if (!(loader = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL)))
    {
        printf("vkstoreorder: %s\n", dlerror());
        return 2;
    }
    get_proc = (PFN_vkGetInstanceProcAddr)dlsym(loader, "vkGetInstanceProcAddr");
    create_instance = get_proc ? (PFN_vkCreateInstance)get_proc(NULL, "vkCreateInstance") : NULL;
    if (!create_instance)
    {
        printf("vkstoreorder: the loader has no vkCreateInstance\n");
        return 2;
    }
    if (!ok(create_instance(&info, NULL, &instance), "vkCreateInstance")) return 2;
#define LOAD(name)                                                                                 \
    if (!(name = (PFN_##name)get_proc(instance, #name)))                                           \
    {                                                                                              \
        printf("vkstoreorder: no " #name "\n");                                                    \
        return 2;                                                                                  \
    }
    FUNCS(LOAD)
#undef LOAD
    res = vkEnumeratePhysicalDevices(instance, &count, &physical);
    if ((res != VK_SUCCESS && res != VK_INCOMPLETE) || !count)
    {
        printf("vkstoreorder: no Vulkan device, result %d\n", (int)res);
        return 2;
    }
    if (!create_device(argc == 3 && !strcmp(argv[2], "robust")) || !create_readback() ||
        !create_pipelines())
        return 2;
    for (i = 0; i < FORMATS; i++)
        if (!create_image(i)) return 2;

    for (stage = 0; stage < STAGES; stage++)
        for (i = 0; i < FORMATS; i++)
            for (shape = 0; shape < SHAPES; shape++)
            {
                uint32_t first = 0, other = 0;

                if ((shape == VIEWS) != (formats[i].second_view != VK_FORMAT_UNDEFINED) ||
                    (shape == AHEAD && stage >= VERTEX) ||
                    (shape >= READ && shape <= READ_AHEAD && i) ||
                    (shape >= BUFFER && i >= BUFFER_FORMATS))
                    continue;
                for (round = 0; round < ROUNDS; round++)
                {
                    if (!run_round(stage, shape, i)) return 2;
                    for (texel = 0; texel < WIDTH * HEIGHT; texel++)
                        if (texels[texel] == formats[i].first)
                            first++;
                        else if (texels[texel] != formats[i].last)
                            other++;
                }
                printf("vkstoreorder: %s %s %s: ", stages[stage], formats[i].name, shapes[shape]);
                if (first || other)
                {
                    printf("of %u texels %u hold the first store and %u neither\n",
                           ROUNDS * WIDTH * HEIGHT, first, other);
                    failed = true;
                }
                else
                    printf("ok\n");
            }
    if (!run_blit(&wrong)) return 2;
    if (wrong)
    {
        printf("vkstoreorder: blit: %u of %u texels are wrong\n", wrong, WIDTH * HEIGHT);
        failed = true;
    }
    destroy_all(instance);
    return failed || fence_missing || fence_in_loop;
}
