/*
 * vksplit <libvulkan.1.dylib>: check that what a render pass draws, and the
 * occlusion and pipeline statistics queries active in it, come out the same
 * when vkCmdWriteTimestamp2 is called inside the render pass: before its
 * first draw and between its draws. KosmicKrisp ends the Metal render encoder
 * for such a timestamp and starts a new one at the next draw, so the
 * attachments have to be stored and loaded again, a DONT_CARE depth buffer
 * and a multisample color buffer with a resolve included.
 *
 * Each scenario records, in one command buffer, a render pass that clears a
 * W x H color buffer to red and its depth buffer to 1, then:
 *
 *   timestamp 0 at ALL_COMMANDS, the first command of the render pass
 *   vkCmdBeginQuery of a precise occlusion query and a fragment shader
 *   invocations query
 *   draw A over x in [0, W/2) at depth 0.5 in green
 *   timestamp 1
 *   draw B over x in [W/4, 3W/4) at depth 0.7 in blue, depth test LESS
 *   timestamp 2
 *   vkCmdEndQuery of both
 *
 * and copies the color buffer (the resolve target for 4 samples) to the host.
 * The single-sample color and depth-stencil images, which the 4-sample
 * scenarios resolve into, are cleared to zero before the render pass, so a
 * resolve that does not happen fails the scenario. KosmicKrisp stores and
 * resolves the attachments at each split: Metal takes no other store action
 * for an attachment with a resolve texture, and its API validation, which
 * check_vksplit_host runs this under too, ends the program on one.
 * Along y = H/2 the pixels at x = W/8, 3W/8, 5W/8 and 7W/8 have to be green,
 * green (draw B fails the depth test there), blue and red. The occlusion
 * query has to count 3/4 of W x H samples per view, the invocations query
 * at least 3/4 of W x H and at most W x H times the sample count per view,
 * and the timestamps have to be non-zero and not go back in time.
 *
 *   single               one sample, no multiview
 *   msaa-resolve         4 samples, color stored DONT_CARE and resolved with
 *                        AVERAGE into the read buffer
 *   multiview            view mask 0b11 into two layers
 *   suspend-resume       the render pass suspended after timestamp 1 and
 *                        resumed for draw B, queries begun and ended outside
 *   msaa-suspend-resume  both
 *   ds-resolve           msaa-resolve with a 4-sample D32_SFLOAT_S8_UINT
 *                        attachment stored DONT_CARE and resolved with
 *                        SAMPLE_ZERO, its stencil cleared to 7 and replaced
 *                        with 1 by draw A and 2 by draw B where they pass;
 *                        the resolved depth has to be 0.5, 0.5, 0.7 and 1 and
 *                        the resolved stencil 1, 1, 2 and 7 at those pixels,
 *                        exactly
 *
 * The next scenario, depth-sampled-split, covers the split that no
 * application barrier orders: a D32_SFLOAT_S8_UINT image whose depth is
 * copied from a pattern of distinct values is the depth attachment of a
 * render pass in VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_STENCIL_ATTACHMENT_OPTIMAL
 * (depth loaded, stencil cleared to 0) and is sampled in the same pass
 * through a depth view (vksplit_sample.frag writes the texel into an
 * R32_SFLOAT color target).
 * Three draws with depth test ALWAYS, depth writes off and stencil REPLACE
 * cover x in [0, W/3), [W/3, 2W/3) and [2W/3, W) with stencil references 1,
 * 2 and 3; the middle one is a vkCmdDrawIndirectCount, which KosmicKrisp
 * runs after a predicate kernel that splits the pass, so the depth attachment
 * is stored and the draws after it sample what the store wrote. Every pixel
 * of the color target has to hold the pattern's depth, the stencil 1, 2 or 3
 * and the depth the pattern, exactly.
 *
 * The scenario unroll-after-geometry covers the draws whose indices
 * KosmicKrisp unrolls with a compute kernel, which it can run in a command
 * buffer committed before the render encoder instead of splitting the pass.
 * One command buffer draws into a W x H color buffer, in this order:
 *
 *   R1  in a render pass that clears the buffer to black, 1024 triangles
 *       over x in [0, W/3) in blue, an indexed triangle list with primitive
 *       restart, a restart index after every triangle; the first unroll of a
 *       command buffer lets KosmicKrisp give each later render pass a Metal
 *       command buffer of its own
 *   D   in a second render pass that loads the buffer, R1's first triangle
 *       again without indices, which KosmicKrisp draws as it is: its render
 *       encoder starts there, and the heap of the first pass is free again
 *   G   in that pass, one triangle over x in [W/3, 2W/3) in green through
 *       vksplit.geom, an indirect draw: KosmicKrisp runs its vertex and
 *       geometry stages in a compute pass that resets the geometry heap and
 *       allocates their output there, and the draw reads it from the heap
 *   R2  in that pass, 4096 triangles as R1 over x in [2W/3, W) in yellow,
 *       through vertices 256 to 258, which vksplit.vert places where it
 *       places 0 to 2
 *
 * R2's unroll must not reset the heap under G's output before the render
 * encoder that draws G has read it. The same command buffer with restart off
 * and the restart indices left out runs second, and both have to give every
 * pixel the color of its third, exactly.
 *
 * The last scenarios cover what KosmicKrisp does with shaders of its own
 * between two draws, for which it pushes descriptors to set 0. An R32_SFLOAT
 * texture of distinct values is pushed to four descriptors of set 0 once. One
 * render pass draws its texels to the left half of an R32_SFLOAT target with
 * vksplit_push.frag, which reads all four, and a second one draws the right
 * half without another push. In between runs:
 *
 *   push-blit     a vkCmdBlitImage2 from a texture of other values
 *   push-resolve  a render pass that clears a part of a 4-sample color buffer
 *                 and resolves it. Metal's store action resolves the whole
 *                 attachment, so KosmicKrisp resolves the part with a shader.
 *
 * Every pixel of the target has to hold the texel of the pushed texture,
 * exactly.
 *
 * Prints a line per scenario and a last line with the result, and exits with
 * 0 when every scenario passed, 1 when one failed, 2 when one could not run,
 * a fence not signaled within FENCE_TIMEOUT_NS included. A watchdog ends a
 * run that has not finished within WATCHDOG_SECONDS with 2. Build it against
 * the Vulkan headers (-I) the loader was built with.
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
#include <unistd.h>

#include "vksplit.frag.h"
#include "vksplit.geom.h"
#include "vksplit.vert.h"
#include "vksplit_push.frag.h"
#include "vksplit_sample.frag.h"

#define W 64
#define H 64
#define WATCHDOG_SECONDS 5
#define FENCE_TIMEOUT_NS 3000000000ull
/* The readback buffer: two layers of color, then the resolved depth (32-bit
 * floats) and stencil (bytes). */
#define DEPTH_OFFSET (W * H * 4 * 2)
#define STENCIL_OFFSET (DEPTH_OFFSET + W * H * 4)
#define READBACK_SIZE (STENCIL_OFFSET + W * H)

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
    X(vkCreateGraphicsPipelines)                                                                   \
    X(vkCreateCommandPool)                                                                         \
    X(vkAllocateCommandBuffers)                                                                    \
    X(vkResetCommandBuffer)                                                                        \
    X(vkBeginCommandBuffer)                                                                        \
    X(vkEndCommandBuffer)                                                                          \
    X(vkCreateFence)                                                                               \
    X(vkResetFences)                                                                               \
    X(vkWaitForFences)                                                                             \
    X(vkQueueSubmit)                                                                               \
    X(vkCreateQueryPool)                                                                           \
    X(vkResetQueryPool)                                                                            \
    X(vkGetQueryPoolResults)                                                                       \
    X(vkCmdBindPipeline)                                                                           \
    X(vkCmdPushConstants)                                                                          \
    X(vkCmdSetViewport)                                                                            \
    X(vkCmdSetScissor)                                                                             \
    X(vkCmdSetStencilReference)                                                                    \
    X(vkCmdDraw)                                                                                   \
    X(vkCmdPipelineBarrier2)                                                                       \
    X(vkCmdBeginRendering)                                                                         \
    X(vkCmdEndRendering)                                                                           \
    X(vkCmdBeginQuery)                                                                             \
    X(vkCmdEndQuery)                                                                               \
    X(vkCmdWriteTimestamp2)                                                                        \
    X(vkCmdCopyImageToBuffer)                                                                      \
    X(vkCmdCopyBufferToImage)                                                                      \
    X(vkCmdBlitImage2)                                                                             \
    X(vkCmdPushDescriptorSetKHR)                                                                   \
    X(vkCmdClearColorImage)                                                                        \
    X(vkCmdClearDepthStencilImage)                                                                 \
    X(vkCmdDrawIndirectCount)                                                                      \
    X(vkCmdBindDescriptorSets)                                                                     \
    X(vkCreateDescriptorSetLayout)                                                                 \
    X(vkCreateDescriptorPool)                                                                      \
    X(vkAllocateDescriptorSets)                                                                    \
    X(vkUpdateDescriptorSets)                                                                      \
    X(vkCreateSampler)                                                                             \
    X(vkCmdBindIndexBuffer)                                                                        \
    X(vkCmdDrawIndexed)                                                                            \
    X(vkCmdDrawIndirect)

#define DECLARE(name) static PFN_##name name;
FUNCS(DECLARE)
#undef DECLARE

struct scenario
{
    const char *name;
    VkSampleCountFlagBits samples;
    uint32_t view_mask;
    bool suspend;
    bool ds_resolve;
};

static const struct scenario scenarios[] = {
    { "single", VK_SAMPLE_COUNT_1_BIT, 0, false, false },
    { "msaa-resolve", VK_SAMPLE_COUNT_4_BIT, 0, false, false },
    { "multiview", VK_SAMPLE_COUNT_1_BIT, 3, false, false },
    { "suspend-resume", VK_SAMPLE_COUNT_1_BIT, 0, true, false },
    { "msaa-suspend-resume", VK_SAMPLE_COUNT_4_BIT, 0, true, false },
    { "ds-resolve", VK_SAMPLE_COUNT_4_BIT, 0, false, true },
};

struct push
{
    float color[4];
    float z;
};

static VkInstance instance;
static VkPhysicalDevice physical;
static VkPhysicalDeviceMemoryProperties memory_properties;
static VkDevice device;
static VkQueue queue;
static uint32_t queue_family;
static VkCommandBuffer cmd;
static VkFence fence;
static VkPipelineLayout layout;
static VkImage color1, depth1, color4, depth4, ds4, ds1;
static VkImageView color1_l0, color1_arr, depth1_l0, depth1_arr, color4_v, depth4_v, ds4_v, ds1_v;
static VkBuffer readback;
static uint8_t *readback_map;
static VkQueryPool occlusion, stats, stamps;

static bool ok(VkResult result, const char *what)
{
    if (result == VK_SUCCESS) return true;
    printf("vksplit: %s failed: %d\n", what, (int)result);
    return false;
}

static void watchdog(int sig)
{
    static const char message[] =
        "vksplit: COULD NOT RUN, no result within the watchdog's limit\n";

    (void)sig;
    (void)write(STDOUT_FILENO, message, sizeof(message) - 1);
    _exit(2);
}

/* Arms the watchdog once for the whole run, which takes a fraction of
 * WATCHDOG_SECONDS. */
static void start_watchdog(void)
{
    struct sigaction action = { .sa_handler = watchdog };

    sigemptyset(&action.sa_mask);
    sigaction(SIGALRM, &action, NULL);
    alarm(WATCHDOG_SECONDS);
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
        printf("vksplit: no memory type with %#x in %#x\n", flags, req.memoryTypeBits);
        return false;
    }
    info.memoryTypeIndex = (uint32_t)type;
    return ok(vkAllocateMemory(device, &info, NULL, out), "vkAllocateMemory");
}

static bool create_device(void)
{
    VkPhysicalDevicePrimitiveTopologyListRestartFeaturesEXT list_restart = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRIMITIVE_TOPOLOGY_LIST_RESTART_FEATURES_EXT
    };
    VkPhysicalDeviceVulkan11Features features11 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES,
        .pNext = &list_restart
    };
    VkPhysicalDeviceVulkan12Features features12 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
        .pNext = &features11
    };
    VkPhysicalDeviceVulkan13Features features13 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
        .pNext = &features12
    };
    VkPhysicalDeviceFeatures2 features = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
                                           .pNext = &features13 };
    VkPhysicalDevicePrimitiveTopologyListRestartFeaturesEXT enable_list_restart = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRIMITIVE_TOPOLOGY_LIST_RESTART_FEATURES_EXT,
        .primitiveTopologyListRestart = VK_TRUE
    };
    VkPhysicalDeviceVulkan11Features enable11 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES,
        .pNext = &enable_list_restart,
        .multiview = VK_TRUE
    };
    VkPhysicalDeviceVulkan12Features enable12 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
        .pNext = &enable11,
        .hostQueryReset = VK_TRUE,
        .drawIndirectCount = VK_TRUE
    };
    VkPhysicalDeviceVulkan13Features enable13 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
        .pNext = &enable12,
        .synchronization2 = VK_TRUE,
        .dynamicRendering = VK_TRUE
    };
    VkPhysicalDeviceFeatures enable = { .pipelineStatisticsQuery = VK_TRUE,
                                        .occlusionQueryPrecise = VK_TRUE,
                                        .geometryShader = VK_TRUE };
    const char *extensions[] = { VK_EXT_PRIMITIVE_TOPOLOGY_LIST_RESTART_EXTENSION_NAME,
                                 VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME };
    float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                           .queueCount = 1,
                                           .pQueuePriorities = &priority };
    VkDeviceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                .pNext = &enable13,
                                .queueCreateInfoCount = 1,
                                .pQueueCreateInfos = &queue_info,
                                .enabledExtensionCount = 2,
                                .ppEnabledExtensionNames = extensions,
                                .pEnabledFeatures = &enable };
    VkQueueFamilyProperties families[16];
    VkPhysicalDeviceProperties props;
    uint32_t count = 1, i;
    VkResult res;

    res = vkEnumeratePhysicalDevices(instance, &count, &physical);
    if ((res != VK_SUCCESS && res != VK_INCOMPLETE) || !count)
    {
        printf("vksplit: no Vulkan device, result %d\n", (int)res);
        return false;
    }
    vkGetPhysicalDeviceProperties(physical, &props);
    vkGetPhysicalDeviceMemoryProperties(physical, &memory_properties);
    vkGetPhysicalDeviceFeatures2(physical, &features);
    printf("vksplit: device %s, driverVersion %#x\n", props.deviceName, props.driverVersion);
    if (!features13.synchronization2 || !features13.dynamicRendering ||
        !features12.hostQueryReset || !features12.drawIndirectCount || !features11.multiview ||
        !features.features.pipelineStatisticsQuery || !features.features.occlusionQueryPrecise ||
        !features.features.geometryShader || !list_restart.primitiveTopologyListRestart)
    {
        printf("vksplit: the device lacks a feature this test needs\n");
        return false;
    }
    count = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    for (i = 0; i < count; i++)
        if ((families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && families[i].timestampValidBits)
            break;
    if (i == count)
    {
        printf("vksplit: no queue family with graphics and timestamps\n");
        return false;
    }
    queue_family = queue_info.queueFamilyIndex = i;
    if (!ok(vkCreateDevice(physical, &info, NULL, &device), "vkCreateDevice")) return false;
    vkGetDeviceQueue(device, queue_family, 0, &queue);
    return true;
}

static bool create_image(VkFormat format, uint32_t layers, VkSampleCountFlagBits samples,
                         VkImageUsageFlags usage, VkImage *image)
{
    VkImageCreateInfo info = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                               .imageType = VK_IMAGE_TYPE_2D,
                               .format = format,
                               .extent = { W, H, 1 },
                               .mipLevels = 1,
                               .arrayLayers = layers,
                               .samples = samples,
                               .tiling = VK_IMAGE_TILING_OPTIMAL,
                               .usage = usage,
                               .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
                               .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED };
    VkMemoryRequirements req;
    VkDeviceMemory memory;

    if (!ok(vkCreateImage(device, &info, NULL, image), "vkCreateImage")) return false;
    vkGetImageMemoryRequirements(device, *image, &req);
    return allocate(req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &memory) &&
           ok(vkBindImageMemory(device, *image, memory, 0), "vkBindImageMemory");
}

static bool create_view(VkImage image, VkFormat format, VkImageAspectFlags aspect,
                        VkImageViewType type, uint32_t layers, VkImageView *view)
{
    VkImageViewCreateInfo info = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                   .image = image,
                                   .viewType = type,
                                   .format = format,
                                   .subresourceRange = { aspect, 0, 1, 0, layers } };

    return ok(vkCreateImageView(device, &info, NULL, view), "vkCreateImageView");
}

static bool create_images(void)
{
    const VkFormat c = VK_FORMAT_R8G8B8A8_UNORM, d = VK_FORMAT_D32_SFLOAT,
                   ds = VK_FORMAT_D32_SFLOAT_S8_UINT;
    const VkImageAspectFlags ca = VK_IMAGE_ASPECT_COLOR_BIT, da = VK_IMAGE_ASPECT_DEPTH_BIT,
                             dsa = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    VkBufferCreateInfo buffer_info = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                       .size = READBACK_SIZE,
                                       .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                       .sharingMode = VK_SHARING_MODE_EXCLUSIVE };
    VkMemoryRequirements req;
    VkDeviceMemory memory;

    return create_image(c, 2, VK_SAMPLE_COUNT_1_BIT,
                        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                            VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                        &color1) &&
           create_image(d, 2, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                        &depth1) &&
           create_image(c, 1, VK_SAMPLE_COUNT_4_BIT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
                        &color4) &&
           create_image(d, 1, VK_SAMPLE_COUNT_4_BIT, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                        &depth4) &&
           create_view(color1, c, ca, VK_IMAGE_VIEW_TYPE_2D, 1, &color1_l0) &&
           create_view(color1, c, ca, VK_IMAGE_VIEW_TYPE_2D_ARRAY, 2, &color1_arr) &&
           create_view(depth1, d, da, VK_IMAGE_VIEW_TYPE_2D, 1, &depth1_l0) &&
           create_view(depth1, d, da, VK_IMAGE_VIEW_TYPE_2D_ARRAY, 2, &depth1_arr) &&
           create_view(color4, c, ca, VK_IMAGE_VIEW_TYPE_2D, 1, &color4_v) &&
           create_view(depth4, d, da, VK_IMAGE_VIEW_TYPE_2D, 1, &depth4_v) &&
           create_image(ds, 1, VK_SAMPLE_COUNT_4_BIT, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                        &ds4) &&
           create_image(ds, 1, VK_SAMPLE_COUNT_1_BIT,
                        VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
                            VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                        &ds1) &&
           create_view(ds4, ds, dsa, VK_IMAGE_VIEW_TYPE_2D, 1, &ds4_v) &&
           create_view(ds1, ds, dsa, VK_IMAGE_VIEW_TYPE_2D, 1, &ds1_v) &&
           ok(vkCreateBuffer(device, &buffer_info, NULL, &readback), "vkCreateBuffer") &&
           (vkGetBufferMemoryRequirements(device, readback, &req),
            allocate(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                     &memory)) &&
           ok(vkBindBufferMemory(device, readback, memory, 0), "vkBindBufferMemory") &&
           ok(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, (void **)&readback_map),
              "vkMapMemory");
}

static bool create_pipeline(VkSampleCountFlagBits samples, uint32_t view_mask, bool stencil,
                            VkPipeline *out)
{
    VkShaderModuleCreateInfo vert_info = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                           .codeSize = sizeof(vksplit_vert),
                                           .pCode = vksplit_vert };
    VkShaderModuleCreateInfo frag_info = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                           .codeSize = sizeof(vksplit_frag),
                                           .pCode = vksplit_frag };
    VkShaderModule vert, frag;
    VkPipelineShaderStageCreateInfo stages[2] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_VERTEX_BIT,
          .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
          .pName = "main" },
    };
    VkPipelineVertexInputStateCreateInfo vertex_input = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO
    };
    VkPipelineInputAssemblyStateCreateInfo input_assembly = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST
    };
    VkPipelineViewportStateCreateInfo viewport = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1,
        .scissorCount = 1
    };
    VkPipelineRasterizationStateCreateInfo raster = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .polygonMode = VK_POLYGON_MODE_FILL,
        .cullMode = VK_CULL_MODE_NONE,
        .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE,
        .lineWidth = 1.0f
    };
    VkPipelineMultisampleStateCreateInfo multisample = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = samples
    };
    /* With a stencil buffer, every fragment that passes the depth test
     * replaces the stencil value with the reference. */
    const VkStencilOpState replace = { .failOp = VK_STENCIL_OP_KEEP,
                                       .passOp = VK_STENCIL_OP_REPLACE,
                                       .depthFailOp = VK_STENCIL_OP_KEEP,
                                       .compareOp = VK_COMPARE_OP_ALWAYS,
                                       .compareMask = 0xff,
                                       .writeMask = 0xff };
    VkPipelineDepthStencilStateCreateInfo depth = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
        .depthTestEnable = VK_TRUE,
        .depthWriteEnable = VK_TRUE,
        .depthCompareOp = VK_COMPARE_OP_LESS,
        .stencilTestEnable = stencil,
        .front = replace,
        .back = replace
    };
    VkPipelineColorBlendAttachmentState blend_attachment = { .colorWriteMask = 0xf };
    VkPipelineColorBlendStateCreateInfo blend = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = 1,
        .pAttachments = &blend_attachment
    };
    VkDynamicState dynamic_states[3] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR,
                                         VK_DYNAMIC_STATE_STENCIL_REFERENCE };
    VkPipelineDynamicStateCreateInfo dynamic = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
        .dynamicStateCount = 3,
        .pDynamicStates = dynamic_states
    };
    VkFormat format = VK_FORMAT_R8G8B8A8_UNORM;
    VkPipelineRenderingCreateInfo rendering = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
        .viewMask = view_mask,
        .colorAttachmentCount = 1,
        .pColorAttachmentFormats = &format,
        .depthAttachmentFormat = stencil ? VK_FORMAT_D32_SFLOAT_S8_UINT : VK_FORMAT_D32_SFLOAT,
        .stencilAttachmentFormat = stencil ? VK_FORMAT_D32_SFLOAT_S8_UINT : VK_FORMAT_UNDEFINED
    };
    VkGraphicsPipelineCreateInfo info = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
                                          .pNext = &rendering,
                                          .stageCount = 2,
                                          .pStages = stages,
                                          .pVertexInputState = &vertex_input,
                                          .pInputAssemblyState = &input_assembly,
                                          .pViewportState = &viewport,
                                          .pRasterizationState = &raster,
                                          .pMultisampleState = &multisample,
                                          .pDepthStencilState = &depth,
                                          .pColorBlendState = &blend,
                                          .pDynamicState = &dynamic,
                                          .layout = layout };

    if (!ok(vkCreateShaderModule(device, &vert_info, NULL, &vert), "vkCreateShaderModule") ||
        !ok(vkCreateShaderModule(device, &frag_info, NULL, &frag), "vkCreateShaderModule"))
        return false;
    stages[0].module = vert;
    stages[1].module = frag;
    return ok(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, NULL, out),
              "vkCreateGraphicsPipelines");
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
    VkPushConstantRange push = { VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                                 sizeof(struct push) };
    VkPipelineLayoutCreateInfo layout_info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                               .pushConstantRangeCount = 1,
                                               .pPushConstantRanges = &push };
    VkQueryPoolCreateInfo occlusion_info = { .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
                                             .queryType = VK_QUERY_TYPE_OCCLUSION,
                                             .queryCount = 2 };
    VkQueryPoolCreateInfo stats_info = {
        .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
        .queryType = VK_QUERY_TYPE_PIPELINE_STATISTICS,
        .queryCount = 2,
        .pipelineStatistics = VK_QUERY_PIPELINE_STATISTIC_FRAGMENT_SHADER_INVOCATIONS_BIT
    };
    VkQueryPoolCreateInfo stamps_info = { .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
                                          .queryType = VK_QUERY_TYPE_TIMESTAMP,
                                          .queryCount = 6 };
    VkCommandPool pool;

    if (!ok(vkCreateCommandPool(device, &pool_info, NULL, &pool), "vkCreateCommandPool"))
        return false;
    cmd_info.commandPool = pool;
    return ok(vkAllocateCommandBuffers(device, &cmd_info, &cmd), "vkAllocateCommandBuffers") &&
           ok(vkCreateFence(device, &fence_info, NULL, &fence), "vkCreateFence") &&
           ok(vkCreatePipelineLayout(device, &layout_info, NULL, &layout),
              "vkCreatePipelineLayout") &&
           ok(vkCreateQueryPool(device, &occlusion_info, NULL, &occlusion), "vkCreateQueryPool") &&
           ok(vkCreateQueryPool(device, &stats_info, NULL, &stats), "vkCreateQueryPool") &&
           ok(vkCreateQueryPool(device, &stamps_info, NULL, &stamps), "vkCreateQueryPool") &&
           create_images();
}

static void image_barrier(VkImage image, VkImageAspectFlags aspect, uint32_t layers,
                          VkPipelineStageFlags2 src, VkAccessFlags2 src_access,
                          VkPipelineStageFlags2 dst, VkAccessFlags2 dst_access,
                          VkImageLayout old_layout)
{
    VkImageMemoryBarrier2 barrier = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                                      .srcStageMask = src,
                                      .srcAccessMask = src_access,
                                      .dstStageMask = dst,
                                      .dstAccessMask = dst_access,
                                      .oldLayout = old_layout,
                                      .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                      .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                      .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                      .image = image,
                                      .subresourceRange = { aspect, 0, 1, 0, layers } };
    VkDependencyInfo dependency = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                                    .imageMemoryBarrierCount = 1,
                                    .pImageMemoryBarriers = &barrier };

    vkCmdPipelineBarrier2(cmd, &dependency);
}

static void draw(int x0, int x1, float r, float g, float b, float z, uint32_t stencil)
{
    struct push push = { { r, g, b, 1.0f }, z };
    VkRect2D scissor = { { x0, 0 }, { (uint32_t)(x1 - x0), H } };

    vkCmdSetScissor(cmd, 0, 1, &scissor);
    vkCmdSetStencilReference(cmd, VK_STENCIL_FACE_FRONT_AND_BACK, stencil);
    vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                       sizeof(push), &push);
    vkCmdDraw(cmd, 3, 1, 0, 0);
}

static void begin_queries(void)
{
    vkCmdBeginQuery(cmd, occlusion, 0, VK_QUERY_CONTROL_PRECISE_BIT);
    vkCmdBeginQuery(cmd, stats, 0, 0);
}

static void end_queries(void)
{
    vkCmdEndQuery(cmd, occlusion, 0);
    vkCmdEndQuery(cmd, stats, 0);
}

static bool record(const struct scenario *s, VkPipeline pipeline, uint32_t views)
{
    VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                       .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    bool msaa = s->samples != VK_SAMPLE_COUNT_1_BIT;
    VkRenderingAttachmentInfo color = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
        .imageView = msaa ? color4_v : s->view_mask ? color1_arr : color1_l0,
        .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
        .resolveMode = msaa ? VK_RESOLVE_MODE_AVERAGE_BIT : VK_RESOLVE_MODE_NONE,
        .resolveImageView = msaa ? color1_l0 : VK_NULL_HANDLE,
        .resolveImageLayout = VK_IMAGE_LAYOUT_GENERAL,
        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
        .storeOp = msaa ? VK_ATTACHMENT_STORE_OP_DONT_CARE : VK_ATTACHMENT_STORE_OP_STORE,
        .clearValue = { .color = { .float32 = { 1.0f, 0.0f, 0.0f, 1.0f } } }
    };
    VkRenderingAttachmentInfo depth = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
        .imageView = s->ds_resolve ? ds4_v
                     : msaa        ? depth4_v
                     : s->view_mask ? depth1_arr
                                    : depth1_l0,
        .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
        .resolveMode = s->ds_resolve ? VK_RESOLVE_MODE_SAMPLE_ZERO_BIT : VK_RESOLVE_MODE_NONE,
        .resolveImageView = s->ds_resolve ? ds1_v : VK_NULL_HANDLE,
        .resolveImageLayout = VK_IMAGE_LAYOUT_GENERAL,
        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
        .storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
        .clearValue = { .depthStencil = { 1.0f, 7 } }
    };
    VkRenderingInfo rendering = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                                  .flags = s->suspend ? VK_RENDERING_SUSPENDING_BIT : 0,
                                  .renderArea = { { 0, 0 }, { W, H } },
                                  .layerCount = 1,
                                  .viewMask = s->view_mask,
                                  .colorAttachmentCount = 1,
                                  .pColorAttachments = &color,
                                  .pDepthAttachment = &depth,
                                  .pStencilAttachment = s->ds_resolve ? &depth : NULL };
    VkViewport viewport = { 0.0f, 0.0f, W, H, 0.0f, 1.0f };
    VkBufferImageCopy copy = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, views },
                               .imageExtent = { W, H, 1 } };
    VkBufferImageCopy copy_depth = { .bufferOffset = DEPTH_OFFSET,
                                     .imageSubresource = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1 },
                                     .imageExtent = { W, H, 1 } };
    VkBufferImageCopy copy_stencil = { .bufferOffset = STENCIL_OFFSET,
                                       .imageSubresource = { VK_IMAGE_ASPECT_STENCIL_BIT, 0, 0, 1 },
                                       .imageExtent = { W, H, 1 } };
    const VkImageAspectFlags dsa = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    const VkPipelineStageFlags2 all = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    /* What the resolve targets hold before the render pass: values no check
     * accepts, so a resolve that does not happen fails the scenario instead
     * of leaving what an earlier scenario wrote. */
    const VkClearColorValue no_color = { .float32 = { 0.0f, 0.0f, 0.0f, 0.0f } };
    const VkClearDepthStencilValue no_depth = { 0.0f, 0 };
    const VkImageSubresourceRange color1_range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 2 },
                                  ds1_range = { dsa, 0, 1, 0, 1 };

    if (!ok(vkResetCommandBuffer(cmd, 0), "vkResetCommandBuffer") ||
        !ok(vkBeginCommandBuffer(cmd, &begin), "vkBeginCommandBuffer"))
        return false;
    image_barrier(color1, VK_IMAGE_ASPECT_COLOR_BIT, 2, all, VK_ACCESS_2_MEMORY_READ_BIT, all,
                  VK_ACCESS_2_MEMORY_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED);
    image_barrier(depth1, VK_IMAGE_ASPECT_DEPTH_BIT, 2, all, 0, all, VK_ACCESS_2_MEMORY_WRITE_BIT,
                  VK_IMAGE_LAYOUT_UNDEFINED);
    image_barrier(color4, VK_IMAGE_ASPECT_COLOR_BIT, 1, all, 0, all, VK_ACCESS_2_MEMORY_WRITE_BIT,
                  VK_IMAGE_LAYOUT_UNDEFINED);
    image_barrier(depth4, VK_IMAGE_ASPECT_DEPTH_BIT, 1, all, 0, all, VK_ACCESS_2_MEMORY_WRITE_BIT,
                  VK_IMAGE_LAYOUT_UNDEFINED);
    image_barrier(ds4, dsa, 1, all, 0, all, VK_ACCESS_2_MEMORY_WRITE_BIT,
                  VK_IMAGE_LAYOUT_UNDEFINED);
    image_barrier(ds1, dsa, 1, all, VK_ACCESS_2_MEMORY_READ_BIT, all,
                  VK_ACCESS_2_MEMORY_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED);
    vkCmdClearColorImage(cmd, color1, VK_IMAGE_LAYOUT_GENERAL, &no_color, 1, &color1_range);
    vkCmdClearDepthStencilImage(cmd, ds1, VK_IMAGE_LAYOUT_GENERAL, &no_depth, 1, &ds1_range);
    image_barrier(color1, VK_IMAGE_ASPECT_COLOR_BIT, 2, VK_PIPELINE_STAGE_2_CLEAR_BIT,
                  VK_ACCESS_2_TRANSFER_WRITE_BIT, all, VK_ACCESS_2_MEMORY_WRITE_BIT,
                  VK_IMAGE_LAYOUT_GENERAL);
    image_barrier(ds1, dsa, 1, VK_PIPELINE_STAGE_2_CLEAR_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, all,
                  VK_ACCESS_2_MEMORY_WRITE_BIT, VK_IMAGE_LAYOUT_GENERAL);
    if (s->suspend) begin_queries();
    vkCmdBeginRendering(cmd, &rendering);
    vkCmdWriteTimestamp2(cmd, all, stamps, 0);
    if (!s->suspend) begin_queries();
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    draw(0, W / 2, 0.0f, 1.0f, 0.0f, 0.5f, 1);
    vkCmdWriteTimestamp2(cmd, all, stamps, 2);
    if (s->suspend)
    {
        vkCmdEndRendering(cmd);
        rendering.flags = VK_RENDERING_RESUMING_BIT;
        vkCmdBeginRendering(cmd, &rendering);
    }
    draw(W / 4, 3 * W / 4, 0.0f, 0.0f, 1.0f, 0.7f, 2);
    vkCmdWriteTimestamp2(cmd, all, stamps, 4);
    if (!s->suspend) end_queries();
    vkCmdEndRendering(cmd);
    if (s->suspend) end_queries();
    image_barrier(color1, VK_IMAGE_ASPECT_COLOR_BIT, 2,
                  VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                  VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_COPY_BIT,
                  VK_ACCESS_2_TRANSFER_READ_BIT, VK_IMAGE_LAYOUT_GENERAL);
    vkCmdCopyImageToBuffer(cmd, color1, VK_IMAGE_LAYOUT_GENERAL, readback, 1, &copy);
    if (s->ds_resolve)
    {
        image_barrier(ds1, dsa, 1, all, VK_ACCESS_2_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_2_COPY_BIT,
                      VK_ACCESS_2_TRANSFER_READ_BIT, VK_IMAGE_LAYOUT_GENERAL);
        vkCmdCopyImageToBuffer(cmd, ds1, VK_IMAGE_LAYOUT_GENERAL, readback, 1, &copy_depth);
        vkCmdCopyImageToBuffer(cmd, ds1, VK_IMAGE_LAYOUT_GENERAL, readback, 1, &copy_stencil);
    }
    return ok(vkEndCommandBuffer(cmd), "vkEndCommandBuffer");
}

/* Returns 0 when the scenario passed, 1 when it failed, 2 when it could not
 * run. */
static int run(const struct scenario *s)
{
    static const struct
    {
        int x;
        uint8_t rgba[4];
        const char *name;
        float depth;
        uint8_t stencil;
    } expect[] = {
        { W / 8, { 0, 255, 0, 255 }, "green", 0.5f, 1 },
        { 3 * W / 8, { 0, 255, 0, 255 }, "green", 0.5f, 1 },
        { 5 * W / 8, { 0, 0, 255, 255 }, "blue", 0.7f, 2 },
        { 7 * W / 8, { 255, 0, 0, 255 }, "red", 1.0f, 7 },
    };
    uint32_t views = s->view_mask ? 2 : 1;
    uint64_t occ[2] = { 0 }, inv[2] = { 0 }, ts[6] = { 0 }, occ_sum, inv_sum;
    uint64_t occ_expect = (uint64_t)views * s->samples * (3 * W / 4) * H;
    /* KosmicKrisp counts more than one invocation per covered pixel with 4
     * samples, with or without the split, so the bound scales with them. */
    uint64_t inv_min = (uint64_t)views * (3 * W / 4) * H,
             inv_max = (uint64_t)views * s->samples * W * H;
    VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                            .commandBufferCount = 1,
                            .pCommandBuffers = &cmd };
    VkPipeline pipeline;
    char colors[512] = "";
    bool colors_ok = true, stamps_ok;
    uint32_t v, i;

    if (!create_pipeline(s->samples, s->view_mask, s->ds_resolve, &pipeline)) return 2;
    vkResetQueryPool(device, occlusion, 0, 2);
    vkResetQueryPool(device, stats, 0, 2);
    vkResetQueryPool(device, stamps, 0, 6);
    memset(readback_map, 0, READBACK_SIZE);
    if (!ok(vkResetFences(device, 1, &fence), "vkResetFences") || !record(s, pipeline, views) ||
        !ok(vkQueueSubmit(queue, 1, &submit, fence), "vkQueueSubmit") ||
        !ok(vkWaitForFences(device, 1, &fence, VK_TRUE, FENCE_TIMEOUT_NS), "vkWaitForFences") ||
        !ok(vkGetQueryPoolResults(device, occlusion, 0, views, sizeof(occ), occ, sizeof(occ[0]),
                                  VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT),
            "vkGetQueryPoolResults") ||
        !ok(vkGetQueryPoolResults(device, stats, 0, views, sizeof(inv), inv, sizeof(inv[0]),
                                  VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT),
            "vkGetQueryPoolResults"))
        return 2;
    /* Slots 1, 3 and 5 are written only with two views. */
    for (i = 0; i < 6; i += 2)
        if (!ok(vkGetQueryPoolResults(device, stamps, i, views, views * sizeof(ts[0]), &ts[i],
                                      sizeof(ts[0]),
                                      VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT),
                "vkGetQueryPoolResults"))
            return 2;
    for (v = 0; v < views; v++)
        for (i = 0; i < sizeof(expect) / sizeof(expect[0]); i++)
        {
            const uint8_t *p = readback_map + ((size_t)v * W * H + (size_t)(H / 2) * W + expect[i].x) * 4;
            if (memcmp(p, expect[i].rgba, 4))
            {
                colors_ok = false;
                snprintf(colors + strlen(colors), sizeof(colors) - strlen(colors),
                         " view %u x %d: %u,%u,%u,%u not %s;", v, expect[i].x, p[0], p[1], p[2],
                         p[3], expect[i].name);
            }
        }
    for (i = 0; s->ds_resolve && i < sizeof(expect) / sizeof(expect[0]); i++)
    {
        size_t texel = (size_t)(H / 2) * W + expect[i].x;
        float d;
        uint8_t st = readback_map[STENCIL_OFFSET + texel];

        memcpy(&d, readback_map + DEPTH_OFFSET + texel * 4, sizeof(d));
        if (d != expect[i].depth || st != expect[i].stencil)
        {
            colors_ok = false;
            snprintf(colors + strlen(colors), sizeof(colors) - strlen(colors),
                     " x %d: depth %.9g stencil %u, not %.9g and %u;", expect[i].x, d, st,
                     expect[i].depth, expect[i].stencil);
        }
    }
    occ_sum = occ[0] + occ[1];
    inv_sum = inv[0] + inv[1];
    stamps_ok = ts[0] && ts[2] && ts[4] && ts[0] <= ts[2] && ts[2] <= ts[4];
    printf("vksplit: %s: attachments %s%s, occlusion %llu of %llu, invocations %llu in [%llu, %llu], "
           "timestamps +%lld +%lld ticks: %s\n",
           s->name, colors_ok ? "ok" : "wrong:", colors, (unsigned long long)occ_sum,
           (unsigned long long)occ_expect, (unsigned long long)inv_sum,
           (unsigned long long)inv_min, (unsigned long long)inv_max,
           (long long)(ts[2] - ts[0]), (long long)(ts[4] - ts[2]),
           colors_ok && occ_sum == occ_expect && inv_sum >= inv_min && inv_sum <= inv_max &&
                   stamps_ok
               ? "ok"
               : "FAIL");
    return colors_ok && occ_sum == occ_expect && inv_sum >= inv_min && inv_sum <= inv_max &&
                   stamps_ok
               ? 0
               : 1;
}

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
    return allocate(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                    &memory) &&
           ok(vkBindBufferMemory(device, *buffer, memory, 0), "vkBindBufferMemory") &&
           ok(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, map), "vkMapMemory");
}

static void layout_barrier(VkImage image, VkImageAspectFlags aspect, VkPipelineStageFlags2 src,
                           VkAccessFlags2 src_access, VkPipelineStageFlags2 dst,
                           VkAccessFlags2 dst_access, VkImageLayout old_layout,
                           VkImageLayout new_layout)
{
    VkImageMemoryBarrier2 barrier = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                                      .srcStageMask = src,
                                      .srcAccessMask = src_access,
                                      .dstStageMask = dst,
                                      .dstAccessMask = dst_access,
                                      .oldLayout = old_layout,
                                      .newLayout = new_layout,
                                      .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                      .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                      .image = image,
                                      .subresourceRange = { aspect, 0, 1, 0, 1 } };
    VkDependencyInfo dependency = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                                    .imageMemoryBarrierCount = 1,
                                    .pImageMemoryBarriers = &barrier };

    vkCmdPipelineBarrier2(cmd, &dependency);
}

/* A pipeline into an R32_SFLOAT target: vksplit_sample.frag with depth test
 * ALWAYS without depth writes and stencil REPLACE for depth-sampled-split, or
 * vksplit_push.frag without depth and stencil for the push scenarios. */
static bool create_sample_pipeline(VkPipelineLayout sample_layout, bool depth_stencil,
                                   VkPipeline *out)
{
    VkShaderModuleCreateInfo vert_info = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                           .codeSize = sizeof(vksplit_vert),
                                           .pCode = vksplit_vert };
    VkShaderModuleCreateInfo frag_info = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                           .codeSize = depth_stencil ? sizeof(vksplit_sample_frag)
                                                                      : sizeof(vksplit_push_frag),
                                           .pCode = depth_stencil ? vksplit_sample_frag
                                                                  : vksplit_push_frag };
    VkShaderModule vert, frag;
    VkPipelineShaderStageCreateInfo stages[2] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_VERTEX_BIT,
          .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
          .pName = "main" },
    };
    VkPipelineVertexInputStateCreateInfo vertex_input = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO
    };
    VkPipelineInputAssemblyStateCreateInfo input_assembly = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST
    };
    VkPipelineViewportStateCreateInfo viewport = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1,
        .scissorCount = 1
    };
    VkPipelineRasterizationStateCreateInfo raster = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .polygonMode = VK_POLYGON_MODE_FILL,
        .cullMode = VK_CULL_MODE_NONE,
        .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE,
        .lineWidth = 1.0f
    };
    VkPipelineMultisampleStateCreateInfo multisample = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT
    };
    const VkStencilOpState replace = { .failOp = VK_STENCIL_OP_KEEP,
                                       .passOp = VK_STENCIL_OP_REPLACE,
                                       .depthFailOp = VK_STENCIL_OP_KEEP,
                                       .compareOp = VK_COMPARE_OP_ALWAYS,
                                       .compareMask = 0xff,
                                       .writeMask = 0xff };
    VkPipelineDepthStencilStateCreateInfo depth = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
        .depthTestEnable = depth_stencil,
        .depthWriteEnable = VK_FALSE,
        .depthCompareOp = VK_COMPARE_OP_ALWAYS,
        .stencilTestEnable = depth_stencil,
        .front = replace,
        .back = replace
    };
    VkPipelineColorBlendAttachmentState blend_attachment = { .colorWriteMask = 0xf };
    VkPipelineColorBlendStateCreateInfo blend = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = 1,
        .pAttachments = &blend_attachment
    };
    VkDynamicState dynamic_states[3] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR,
                                         VK_DYNAMIC_STATE_STENCIL_REFERENCE };
    VkPipelineDynamicStateCreateInfo dynamic = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
        .dynamicStateCount = 3,
        .pDynamicStates = dynamic_states
    };
    VkFormat format = VK_FORMAT_R32_SFLOAT;
    VkPipelineRenderingCreateInfo rendering = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
        .colorAttachmentCount = 1,
        .pColorAttachmentFormats = &format,
        .depthAttachmentFormat = depth_stencil ? VK_FORMAT_D32_SFLOAT_S8_UINT : VK_FORMAT_UNDEFINED,
        .stencilAttachmentFormat =
            depth_stencil ? VK_FORMAT_D32_SFLOAT_S8_UINT : VK_FORMAT_UNDEFINED
    };
    VkGraphicsPipelineCreateInfo info = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
                                          .pNext = &rendering,
                                          .stageCount = 2,
                                          .pStages = stages,
                                          .pVertexInputState = &vertex_input,
                                          .pInputAssemblyState = &input_assembly,
                                          .pViewportState = &viewport,
                                          .pRasterizationState = &raster,
                                          .pMultisampleState = &multisample,
                                          .pDepthStencilState = &depth,
                                          .pColorBlendState = &blend,
                                          .pDynamicState = &dynamic,
                                          .layout = sample_layout };

    if (!ok(vkCreateShaderModule(device, &vert_info, NULL, &vert), "vkCreateShaderModule") ||
        !ok(vkCreateShaderModule(device, &frag_info, NULL, &frag), "vkCreateShaderModule"))
        return false;
    stages[0].module = vert;
    stages[1].module = frag;
    return ok(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, NULL, out),
              "vkCreateGraphicsPipelines");
}

/* depth-sampled-split, described at the top. Returns 0 when it passed, 1
 * when it failed, 2 when it could not run. */
static int run_depth_sampled_split(void)
{
    const VkFormat ds = VK_FORMAT_D32_SFLOAT_S8_UINT;
    const VkImageAspectFlags dsa = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    const VkImageLayout read_only = VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_STENCIL_ATTACHMENT_OPTIMAL;
    const VkPipelineStageFlags2 tests = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
                                        VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
    VkDescriptorSetLayoutBinding binding = { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1,
                                             VK_SHADER_STAGE_FRAGMENT_BIT, NULL };
    VkDescriptorSetLayoutCreateInfo set_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 1,
        .pBindings = &binding
    };
    VkDescriptorPoolSize pool_size = { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1 };
    VkDescriptorPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                             .maxSets = 1,
                                             .poolSizeCount = 1,
                                             .pPoolSizes = &pool_size };
    VkPushConstantRange push_range = { VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                                       0, sizeof(struct push) };
    VkSamplerCreateInfo sampler_info = { .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
                                         .magFilter = VK_FILTER_NEAREST,
                                         .minFilter = VK_FILTER_NEAREST,
                                         .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                         .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                         .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE };
    VkDescriptorSetLayout set_layout;
    VkPipelineLayoutCreateInfo layout_info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                               .setLayoutCount = 1,
                                               .pSetLayouts = &set_layout,
                                               .pushConstantRangeCount = 1,
                                               .pPushConstantRanges = &push_range };
    VkDescriptorSetAllocateInfo set_alloc = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                              .descriptorSetCount = 1,
                                              .pSetLayouts = &set_layout };
    VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                       .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                            .commandBufferCount = 1,
                            .pCommandBuffers = &cmd };
    VkPipelineLayout sample_layout;
    VkDescriptorPool pool;
    VkDescriptorSet set;
    VkSampler sampler;
    VkPipeline pipeline;
    VkImage image, target;
    VkImageView ds_view, depth_view, target_view;
    VkBuffer pattern, indirect, count;
    float *pattern_map;
    uint32_t *indirect_map, *count_map;
    VkViewport viewport = { 0.0f, 0.0f, W, H, 0.0f, 1.0f };
    VkRenderingAttachmentInfo color = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
        .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        .clearValue = { .color = { .float32 = { -1.0f, 0.0f, 0.0f, 0.0f } } }
    };
    VkRenderingAttachmentInfo depth = { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                        .imageLayout = read_only,
                                        .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
                                        .storeOp = VK_ATTACHMENT_STORE_OP_NONE };
    VkRenderingAttachmentInfo stencil = { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                          .imageLayout = read_only,
                                          .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
                                          .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
                                          .clearValue = { .depthStencil = { 0.0f, 0 } } };
    VkRenderingInfo rendering = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                                  .renderArea = { { 0, 0 }, { W, H } },
                                  .layerCount = 1,
                                  .colorAttachmentCount = 1,
                                  .pColorAttachments = &color,
                                  .pDepthAttachment = &depth,
                                  .pStencilAttachment = &stencil };
    VkBufferImageCopy depth_region = { .imageSubresource = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1 },
                                       .imageExtent = { W, H, 1 } };
    VkBufferImageCopy copy_color = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                                     .imageExtent = { W, H, 1 } };
    VkBufferImageCopy copy_depth = { .bufferOffset = DEPTH_OFFSET,
                                     .imageSubresource = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1 },
                                     .imageExtent = { W, H, 1 } };
    VkBufferImageCopy copy_stencil = { .bufferOffset = STENCIL_OFFSET,
                                       .imageSubresource = { VK_IMAGE_ASPECT_STENCIL_BIT, 0, 0, 1 },
                                       .imageExtent = { W, H, 1 } };
    const VkPipelineStageFlags2 all = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    uint32_t i, wrong_color = 0, wrong_depth = 0, wrong_stencil = 0;
    char first[160] = "";

    if (!ok(vkCreateDescriptorSetLayout(device, &set_info, NULL, &set_layout),
            "vkCreateDescriptorSetLayout") ||
        !ok(vkCreatePipelineLayout(device, &layout_info, NULL, &sample_layout),
            "vkCreatePipelineLayout") ||
        !ok(vkCreateDescriptorPool(device, &pool_info, NULL, &pool), "vkCreateDescriptorPool") ||
        !ok(vkCreateSampler(device, &sampler_info, NULL, &sampler), "vkCreateSampler") ||
        !create_image(ds, 1, VK_SAMPLE_COUNT_1_BIT,
                      VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                          VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                      &image) ||
        !create_image(VK_FORMAT_R32_SFLOAT, 1, VK_SAMPLE_COUNT_1_BIT,
                      VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                      &target) ||
        !create_view(image, ds, dsa, VK_IMAGE_VIEW_TYPE_2D, 1, &ds_view) ||
        !create_view(image, ds, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_VIEW_TYPE_2D, 1,
                     &depth_view) ||
        !create_view(target, VK_FORMAT_R32_SFLOAT, VK_IMAGE_ASPECT_COLOR_BIT,
                     VK_IMAGE_VIEW_TYPE_2D, 1, &target_view) ||
        !create_host_buffer(W * H * sizeof(float), VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &pattern,
                            (void **)&pattern_map) ||
        !create_host_buffer(4 * sizeof(uint32_t), VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT, &indirect,
                            (void **)&indirect_map) ||
        !create_host_buffer(sizeof(uint32_t), VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT, &count,
                            (void **)&count_map) ||
        !create_sample_pipeline(sample_layout, true, &pipeline))
        return 2;
    set_alloc.descriptorPool = pool;
    if (!ok(vkAllocateDescriptorSets(device, &set_alloc, &set), "vkAllocateDescriptorSets"))
        return 2;
    {
        VkDescriptorImageInfo image_info = { sampler, depth_view, read_only };
        VkWriteDescriptorSet write = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                       .dstSet = set,
                                       .descriptorCount = 1,
                                       .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                       .pImageInfo = &image_info };
        vkUpdateDescriptorSets(device, 1, &write, 0, NULL);
    }
    /* Distinct depths in (0, 1), exact in 32-bit floats. */
    for (i = 0; i < W * H; i++)
        pattern_map[i] = (float)(i + 1) / (float)(W * H + 1);
    indirect_map[0] = 3; /* vertexCount */
    indirect_map[1] = 1; /* instanceCount */
    indirect_map[2] = 0;
    indirect_map[3] = 0;
    *count_map = 1;
    memset(readback_map, 0, READBACK_SIZE);
    color.imageView = target_view;
    depth.imageView = ds_view;
    stencil.imageView = ds_view;

    if (!ok(vkResetCommandBuffer(cmd, 0), "vkResetCommandBuffer") ||
        !ok(vkBeginCommandBuffer(cmd, &begin), "vkBeginCommandBuffer"))
        return 2;
    layout_barrier(image, dsa, all, 0, VK_PIPELINE_STAGE_2_COPY_BIT,
                   VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    vkCmdCopyBufferToImage(cmd, pattern, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                           &depth_region);
    layout_barrier(image, dsa, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                   tests | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                   VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                       VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
                       VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, read_only);
    image_barrier(target, VK_IMAGE_ASPECT_COLOR_BIT, 1, all, 0,
                  VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                  VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED);
    vkCmdBeginRendering(cmd, &rendering);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, sample_layout, 0, 1, &set, 0,
                            NULL);
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    {
        struct push push = { { 0.0f, 0.0f, 0.0f, 1.0f }, 0.5f };
        VkRect2D scissor = { { 0, 0 }, { W / 3, H } };

        vkCmdPushConstants(cmd, sample_layout,
                           VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                           sizeof(push), &push);
        vkCmdSetScissor(cmd, 0, 1, &scissor);
        vkCmdSetStencilReference(cmd, VK_STENCIL_FACE_FRONT_AND_BACK, 1);
        vkCmdDraw(cmd, 3, 1, 0, 0);
        /* Splits the pass: a predicate kernel runs before the draw. */
        scissor = (VkRect2D){ { W / 3, 0 }, { 2 * W / 3 - W / 3, H } };
        vkCmdSetScissor(cmd, 0, 1, &scissor);
        vkCmdSetStencilReference(cmd, VK_STENCIL_FACE_FRONT_AND_BACK, 2);
        vkCmdDrawIndirectCount(cmd, indirect, 0, count, 0, 1, 4 * sizeof(uint32_t));
        scissor = (VkRect2D){ { 2 * W / 3, 0 }, { W - 2 * W / 3, H } };
        vkCmdSetScissor(cmd, 0, 1, &scissor);
        vkCmdSetStencilReference(cmd, VK_STENCIL_FACE_FRONT_AND_BACK, 3);
        vkCmdDraw(cmd, 3, 1, 0, 0);
    }
    vkCmdEndRendering(cmd);
    image_barrier(target, VK_IMAGE_ASPECT_COLOR_BIT, 1,
                  VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                  VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_COPY_BIT,
                  VK_ACCESS_2_TRANSFER_READ_BIT, VK_IMAGE_LAYOUT_GENERAL);
    layout_barrier(image, dsa, tests, VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                   VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT, read_only,
                   VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    vkCmdCopyImageToBuffer(cmd, target, VK_IMAGE_LAYOUT_GENERAL, readback, 1, &copy_color);
    vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback, 1,
                           &copy_depth);
    vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback, 1,
                           &copy_stencil);
    if (!ok(vkEndCommandBuffer(cmd), "vkEndCommandBuffer") ||
        !ok(vkResetFences(device, 1, &fence), "vkResetFences") ||
        !ok(vkQueueSubmit(queue, 1, &submit, fence), "vkQueueSubmit") ||
        !ok(vkWaitForFences(device, 1, &fence, VK_TRUE, FENCE_TIMEOUT_NS), "vkWaitForFences"))
        return 2;

    for (i = 0; i < W * H; i++)
    {
        uint32_t x = i % W;
        uint8_t want_stencil = x < W / 3 ? 1 : x < 2 * W / 3 ? 2 : 3;
        float sampled, depth_value;
        uint8_t stencil_value = readback_map[STENCIL_OFFSET + i];

        memcpy(&sampled, readback_map + (size_t)i * 4, sizeof(sampled));
        memcpy(&depth_value, readback_map + DEPTH_OFFSET + (size_t)i * 4, sizeof(depth_value));
        if (sampled != pattern_map[i])
        {
            if (!wrong_color)
                snprintf(first, sizeof(first), " first at (%u, %u): sampled %.9g, not %.9g;", x,
                         i / W, sampled, pattern_map[i]);
            wrong_color++;
        }
        if (depth_value != pattern_map[i]) wrong_depth++;
        if (stencil_value != want_stencil) wrong_stencil++;
    }
    printf("vksplit: depth-sampled-split: %u of %u texels sampled wrong,%s %u depths and %u "
           "stencils changed: %s\n",
           wrong_color, W * H, first, wrong_depth, wrong_stencil,
           wrong_color || wrong_depth || wrong_stencil ? "FAIL" : "ok");
    return wrong_color || wrong_depth || wrong_stencil ? 1 : 0;
}

/* The pipelines of unroll-after-geometry: a triangle list into an
 * R8G8B8A8_UNORM target without depth, through vksplit.geom when `geometry`
 * is set, with primitive restart when `restart` is. */
static bool create_unroll_pipeline(bool geometry, bool restart, VkPipeline *out)
{
    VkShaderModuleCreateInfo vert_info = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                           .codeSize = sizeof(vksplit_vert),
                                           .pCode = vksplit_vert };
    VkShaderModuleCreateInfo geom_info = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                           .codeSize = sizeof(vksplit_geom),
                                           .pCode = vksplit_geom };
    VkShaderModuleCreateInfo frag_info = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                           .codeSize = sizeof(vksplit_frag),
                                           .pCode = vksplit_frag };
    VkShaderModule vert, geom, frag;
    VkPipelineShaderStageCreateInfo stages[3] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_VERTEX_BIT,
          .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
          .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_GEOMETRY_BIT,
          .pName = "main" },
    };
    VkPipelineVertexInputStateCreateInfo vertex_input = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO
    };
    VkPipelineInputAssemblyStateCreateInfo input_assembly = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
        .primitiveRestartEnable = restart
    };
    VkPipelineViewportStateCreateInfo viewport = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1,
        .scissorCount = 1
    };
    VkPipelineRasterizationStateCreateInfo raster = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .polygonMode = VK_POLYGON_MODE_FILL,
        .cullMode = VK_CULL_MODE_NONE,
        .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE,
        .lineWidth = 1.0f
    };
    VkPipelineMultisampleStateCreateInfo multisample = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT
    };
    VkPipelineColorBlendAttachmentState blend_attachment = { .colorWriteMask = 0xf };
    VkPipelineColorBlendStateCreateInfo blend = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = 1,
        .pAttachments = &blend_attachment
    };
    VkDynamicState dynamic_states[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dynamic = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
        .dynamicStateCount = 2,
        .pDynamicStates = dynamic_states
    };
    VkFormat format = VK_FORMAT_R8G8B8A8_UNORM;
    VkPipelineRenderingCreateInfo rendering = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
        .colorAttachmentCount = 1,
        .pColorAttachmentFormats = &format
    };
    VkGraphicsPipelineCreateInfo info = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
                                          .pNext = &rendering,
                                          .stageCount = geometry ? 3 : 2,
                                          .pStages = stages,
                                          .pVertexInputState = &vertex_input,
                                          .pInputAssemblyState = &input_assembly,
                                          .pViewportState = &viewport,
                                          .pRasterizationState = &raster,
                                          .pMultisampleState = &multisample,
                                          .pColorBlendState = &blend,
                                          .pDynamicState = &dynamic,
                                          .layout = layout };

    if (!ok(vkCreateShaderModule(device, &vert_info, NULL, &vert), "vkCreateShaderModule") ||
        !ok(vkCreateShaderModule(device, &geom_info, NULL, &geom), "vkCreateShaderModule") ||
        !ok(vkCreateShaderModule(device, &frag_info, NULL, &frag), "vkCreateShaderModule"))
        return false;
    stages[0].module = vert;
    stages[1].module = frag;
    stages[2].module = geom;
    return ok(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, NULL, out),
              "vkCreateGraphicsPipelines");
}

#define R1_TRIANGLES 1024
#define R2_TRIANGLES 4096
/* vksplit.vert takes the corner from the low two bits of the vertex index,
 * so R2's vertices 256 to 258 are the corners of 0 to 2; an unrolled copy of
 * them written over G's data in the heap does not look like it. */
#define R2_FIRST_VERTEX 256
/* The index buffer of unroll-after-geometry: R1's and R2's indices with a
 * restart index after every triangle, then the same without them. */
#define RESTART_R1 0
#define RESTART_R2 (RESTART_R1 + R1_TRIANGLES * 4)
#define PLAIN_R1 (RESTART_R2 + R2_TRIANGLES * 4)
#define PLAIN_R2 (PLAIN_R1 + R1_TRIANGLES * 3)
#define UNROLL_INDICES (PLAIN_R2 + R2_TRIANGLES * 3)

/* Sets the scissor to x in [x0, x1) and the push constants to the color. */
static void draw_setup(int x0, int x1, float r, float g, float b)
{
    struct push push = { { r, g, b, 1.0f }, 0.5f };
    VkRect2D scissor = { { x0, 0 }, { (uint32_t)(x1 - x0), H } };

    vkCmdSetScissor(cmd, 0, 1, &scissor);
    vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                       sizeof(push), &push);
}

/* Records and runs one pass of unroll-after-geometry, with restart or
 * without, and compares the color buffer. Returns 0 when it passed, 1 when it
 * failed, 2 when it could not run. */
static int run_unroll_pass(bool restart, VkPipeline list, VkPipeline geometry, VkBuffer indices,
                           VkBuffer indirect)
{
    static const struct
    {
        uint8_t rgba[4];
        const char *name;
    } expect[3] = {
        { { 0, 0, 255, 255 }, "blue" },
        { { 0, 255, 0, 255 }, "green" },
        { { 255, 255, 0, 255 }, "yellow" },
    };
    VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                       .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                            .commandBufferCount = 1,
                            .pCommandBuffers = &cmd };
    VkRenderingAttachmentInfo color = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
        .imageView = color1_l0,
        .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        .clearValue = { .color = { .float32 = { 0.0f, 0.0f, 0.0f, 1.0f } } }
    };
    VkRenderingInfo rendering = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                                  .renderArea = { { 0, 0 }, { W, H } },
                                  .layerCount = 1,
                                  .colorAttachmentCount = 1,
                                  .pColorAttachments = &color };
    VkBufferImageCopy copy = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                               .imageExtent = { W, H, 1 } };
    VkViewport viewport = { 0.0f, 0.0f, W, H, 0.0f, 1.0f };
    const char *name = restart ? "unroll-after-geometry" : "unroll-after-geometry-no-restart";
    uint32_t wrong[3] = { 0 }, i;
    char first[160] = "";

    memset(readback_map, 0, READBACK_SIZE);
    if (!ok(vkResetCommandBuffer(cmd, 0), "vkResetCommandBuffer") ||
        !ok(vkBeginCommandBuffer(cmd, &begin), "vkBeginCommandBuffer"))
        return 2;
    image_barrier(color1, VK_IMAGE_ASPECT_COLOR_BIT, 1, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0,
                  VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                  VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED);
    vkCmdBeginRendering(cmd, &rendering);
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdBindIndexBuffer(cmd, indices, 0, VK_INDEX_TYPE_UINT16);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, list);
    draw_setup(0, W / 3, 0.0f, 0.0f, 1.0f);
    if (restart)
        vkCmdDrawIndexed(cmd, R1_TRIANGLES * 4, 1, RESTART_R1, 0, 0);
    else
        vkCmdDrawIndexed(cmd, R1_TRIANGLES * 3, 1, PLAIN_R1, 0, 0);
    vkCmdEndRendering(cmd);
    image_barrier(color1, VK_IMAGE_ASPECT_COLOR_BIT, 1,
                  VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                  VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                  VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                  VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                  VK_IMAGE_LAYOUT_GENERAL);
    color.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    vkCmdBeginRendering(cmd, &rendering);
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdBindIndexBuffer(cmd, indices, 0, VK_INDEX_TYPE_UINT16);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, list);
    draw_setup(0, W / 3, 0.0f, 0.0f, 1.0f);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, geometry);
    draw_setup(W / 3, 2 * W / 3, 0.0f, 1.0f, 0.0f);
    vkCmdDrawIndirect(cmd, indirect, 0, 1, 0);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, list);
    draw_setup(2 * W / 3, W, 1.0f, 1.0f, 0.0f);
    if (restart)
        vkCmdDrawIndexed(cmd, R2_TRIANGLES * 4, 1, RESTART_R2, 0, 0);
    else
        vkCmdDrawIndexed(cmd, R2_TRIANGLES * 3, 1, PLAIN_R2, 0, 0);
    vkCmdEndRendering(cmd);
    image_barrier(color1, VK_IMAGE_ASPECT_COLOR_BIT, 1,
                  VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                  VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_COPY_BIT,
                  VK_ACCESS_2_TRANSFER_READ_BIT, VK_IMAGE_LAYOUT_GENERAL);
    vkCmdCopyImageToBuffer(cmd, color1, VK_IMAGE_LAYOUT_GENERAL, readback, 1, &copy);
    if (!ok(vkEndCommandBuffer(cmd), "vkEndCommandBuffer") ||
        !ok(vkResetFences(device, 1, &fence), "vkResetFences") ||
        !ok(vkQueueSubmit(queue, 1, &submit, fence), "vkQueueSubmit") ||
        !ok(vkWaitForFences(device, 1, &fence, VK_TRUE, FENCE_TIMEOUT_NS), "vkWaitForFences"))
        return 2;

    for (i = 0; i < W * H; i++)
    {
        uint32_t x = i % W, third = x < W / 3 ? 0 : x < 2 * W / 3 ? 1 : 2;
        const uint8_t *p = readback_map + (size_t)i * 4;

        if (!memcmp(p, expect[third].rgba, 4)) continue;
        if (!wrong[0] && !wrong[1] && !wrong[2])
            snprintf(first, sizeof(first), " first at (%u, %u): %u,%u,%u,%u, not %s;", x, i / W,
                     p[0], p[1], p[2], p[3], expect[third].name);
        wrong[third]++;
    }
    printf("vksplit: %s: wrong pixels %u in R1, %u in G, %u in R2,%s %s\n", name, wrong[0],
           wrong[1], wrong[2], first, wrong[0] || wrong[1] || wrong[2] ? "FAIL" : "ok");
    return wrong[0] || wrong[1] || wrong[2] ? 1 : 0;
}

/* unroll-after-geometry, described at the top. Returns 0 when both passes
 * passed, 1 when one failed, 2 when one could not run. */
static int run_unroll_after_geometry(void)
{
    static const VkDrawIndirectCommand draw = { 3, 1, 0, 0 };
    VkPipeline list_restart, list_plain, geometry;
    VkBuffer indices, indirect;
    uint16_t *map;
    void *draw_map;
    int result, worst;
    uint32_t t;

    if (!create_unroll_pipeline(false, true, &list_restart) ||
        !create_unroll_pipeline(false, false, &list_plain) ||
        !create_unroll_pipeline(true, false, &geometry) ||
        !create_host_buffer(UNROLL_INDICES * sizeof(uint16_t), VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
                            &indices, (void **)&map) ||
        !create_host_buffer(sizeof(draw), VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT, &indirect,
                            &draw_map))
        return 2;
    memcpy(draw_map, &draw, sizeof(draw));
    /* Vertices 0, 1 and 2 of vksplit.vert cover the target; the scissor
     * gives each draw its third. */
    for (t = 0; t < R1_TRIANGLES + R2_TRIANGLES; t++)
    {
        uint16_t *restart = map + RESTART_R1 + t * 4, *plain = map + PLAIN_R1 + t * 3;
        uint16_t first = t < R1_TRIANGLES ? 0 : R2_FIRST_VERTEX;

        restart[0] = plain[0] = first;
        restart[1] = plain[1] = first + 1;
        restart[2] = plain[2] = first + 2;
        restart[3] = 0xffff;
    }
    worst = run_unroll_pass(true, list_restart, geometry, indices, indirect);
    if (worst == 2) return 2;
    result = run_unroll_pass(false, list_plain, geometry, indices, indirect);
    return result > worst ? result : worst;
}

/* What the push scenarios share. */
struct push_objects
{
    VkPipelineLayout layout;
    VkPipeline pipeline;
    VkSampler sampler;
    /* The pushed texture, the source and the destination of the blit, and the
     * target of the draws. */
    VkImage texture, other, blitted, target;
    VkImageView texture_view, target_view;
    /* The texels of `texture`, then those of `other`. */
    VkBuffer patterns;
    float *patterns_map;
};

static bool create_push_objects(struct push_objects *o)
{
    const VkFormat format = VK_FORMAT_R32_SFLOAT;
    const VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    const VkImageUsageFlags src = VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                            dst = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkDescriptorSetLayoutBinding binding = { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 4,
                                             VK_SHADER_STAGE_FRAGMENT_BIT, NULL };
    VkDescriptorSetLayoutCreateInfo set_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR,
        .bindingCount = 1,
        .pBindings = &binding
    };
    VkPushConstantRange range = { VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                                  sizeof(struct push) };
    VkDescriptorSetLayout set_layout;
    VkPipelineLayoutCreateInfo layout_info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                               .setLayoutCount = 1,
                                               .pSetLayouts = &set_layout,
                                               .pushConstantRangeCount = 1,
                                               .pPushConstantRanges = &range };
    VkSamplerCreateInfo sampler_info = { .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
                                         .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                         .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                         .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE };
    uint32_t i;

    if (!ok(vkCreateDescriptorSetLayout(device, &set_info, NULL, &set_layout),
            "vkCreateDescriptorSetLayout") ||
        !ok(vkCreatePipelineLayout(device, &layout_info, NULL, &o->layout),
            "vkCreatePipelineLayout") ||
        !ok(vkCreateSampler(device, &sampler_info, NULL, &o->sampler), "vkCreateSampler") ||
        !create_image(format, 1, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_USAGE_SAMPLED_BIT | dst,
                      &o->texture) ||
        !create_image(format, 1, VK_SAMPLE_COUNT_1_BIT, src | dst, &o->other) ||
        !create_image(format, 1, VK_SAMPLE_COUNT_1_BIT, dst, &o->blitted) ||
        !create_image(format, 1, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | src,
                      &o->target) ||
        !create_view(o->texture, format, aspect, VK_IMAGE_VIEW_TYPE_2D, 1, &o->texture_view) ||
        !create_view(o->target, format, aspect, VK_IMAGE_VIEW_TYPE_2D, 1, &o->target_view) ||
        !create_host_buffer(2 * W * H * sizeof(float), VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                            &o->patterns, (void **)&o->patterns_map) ||
        !create_sample_pipeline(o->layout, false, &o->pipeline))
        return false;
    for (i = 0; i < W * H; i++)
    {
        o->patterns_map[i] = (float)(i + 1);
        o->patterns_map[W * H + i] = -(float)(i + 1);
    }
    return true;
}

/* Draws the texels of the pushed texture to one half of the target. */
static void record_push_draw(const struct push_objects *o, bool right)
{
    const VkPipelineStageFlags2 output = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    const VkAccessFlags2 write = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
    const struct push push = { { 0.0f, 0.0f, 0.0f, 1.0f }, 0.5f };
    const VkViewport viewport = { 0.0f, 0.0f, W, H, 0.0f, 1.0f };
    const VkRect2D scissor = { { right ? W / 2 : 0, 0 }, { W / 2, H } };
    VkRenderingAttachmentInfo color = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
        .imageView = o->target_view,
        .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
        .loadOp = right ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE
    };
    VkRenderingInfo rendering = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                                  .renderArea = { { 0, 0 }, { W, H } },
                                  .layerCount = 1,
                                  .colorAttachmentCount = 1,
                                  .pColorAttachments = &color };

    image_barrier(o->target, VK_IMAGE_ASPECT_COLOR_BIT, 1,
                  right ? output : VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, right ? write : 0, output,
                  write | VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT,
                  right ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_UNDEFINED);
    vkCmdBeginRendering(cmd, &rendering);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, o->pipeline);
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdSetScissor(cmd, 0, 1, &scissor);
    vkCmdSetStencilReference(cmd, VK_STENCIL_FACE_FRONT_AND_BACK, 0);
    vkCmdPushConstants(cmd, o->layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                       sizeof(push), &push);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    vkCmdEndRendering(cmd);
}

static void record_push_blit(const struct push_objects *o)
{
    VkImageBlit2 region = { .sType = VK_STRUCTURE_TYPE_IMAGE_BLIT_2,
                            .srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                            .srcOffsets = { { 0, 0, 0 }, { W, H, 1 } },
                            .dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                            .dstOffsets = { { 0, 0, 0 }, { W, H, 1 } } };
    VkBlitImageInfo2 blit = { .sType = VK_STRUCTURE_TYPE_BLIT_IMAGE_INFO_2,
                              .srcImage = o->other,
                              .srcImageLayout = VK_IMAGE_LAYOUT_GENERAL,
                              .dstImage = o->blitted,
                              .dstImageLayout = VK_IMAGE_LAYOUT_GENERAL,
                              .regionCount = 1,
                              .pRegions = &region,
                              .filter = VK_FILTER_NEAREST };

    image_barrier(o->blitted, VK_IMAGE_ASPECT_COLOR_BIT, 1, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0,
                  VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                  VK_IMAGE_LAYOUT_UNDEFINED);
    vkCmdBlitImage2(cmd, &blit);
}

static void record_push_resolve(void)
{
    const VkPipelineStageFlags2 output = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkRenderingAttachmentInfo color = { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                        .imageView = color4_v,
                                        .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
                                        .resolveMode = VK_RESOLVE_MODE_AVERAGE_BIT,
                                        .resolveImageView = color1_l0,
                                        .resolveImageLayout = VK_IMAGE_LAYOUT_GENERAL,
                                        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
                                        .storeOp = VK_ATTACHMENT_STORE_OP_STORE };
    VkRenderingInfo rendering = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                                  .renderArea = { { 8, 8 }, { W / 2, H / 2 } },
                                  .layerCount = 1,
                                  .colorAttachmentCount = 1,
                                  .pColorAttachments = &color };

    image_barrier(color4, VK_IMAGE_ASPECT_COLOR_BIT, 1, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0,
                  output, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED);
    image_barrier(color1, VK_IMAGE_ASPECT_COLOR_BIT, 2, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0,
                  output, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED);
    vkCmdBeginRendering(cmd, &rendering);
    vkCmdEndRendering(cmd);
}

/* push-blit or push-resolve, described at the top. Returns 0 when it passed, 1
 * when it failed, 2 when it could not run. */
static int run_push(const struct push_objects *o, bool resolve)
{
    const VkPipelineStageFlags2 all = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                copy = VK_PIPELINE_STAGE_2_COPY_BIT;
    const VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    const char *name = resolve ? "push-resolve" : "push-blit";
    VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                       .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                            .commandBufferCount = 1,
                            .pCommandBuffers = &cmd };
    VkBufferImageCopy region = { .imageSubresource = { aspect, 0, 0, 1 },
                                 .imageExtent = { W, H, 1 } };
    const VkDescriptorImageInfo pushed = { o->sampler, o->texture_view, VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo image_infos[4] = { pushed, pushed, pushed, pushed };
    VkWriteDescriptorSet write = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                   .descriptorCount = 4,
                                   .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                   .pImageInfo = image_infos };
    uint32_t i, wrong[2] = { 0, 0 };
    char first[160] = "";

    memset(readback_map, 0, READBACK_SIZE);
    if (!ok(vkResetCommandBuffer(cmd, 0), "vkResetCommandBuffer") ||
        !ok(vkBeginCommandBuffer(cmd, &begin), "vkBeginCommandBuffer"))
        return 2;
    image_barrier(o->texture, aspect, 1, all, 0, copy, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                  VK_IMAGE_LAYOUT_UNDEFINED);
    image_barrier(o->other, aspect, 1, all, 0, copy, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                  VK_IMAGE_LAYOUT_UNDEFINED);
    vkCmdCopyBufferToImage(cmd, o->patterns, o->texture, VK_IMAGE_LAYOUT_GENERAL, 1, &region);
    region.bufferOffset = W * H * sizeof(float);
    vkCmdCopyBufferToImage(cmd, o->patterns, o->other, VK_IMAGE_LAYOUT_GENERAL, 1, &region);
    region.bufferOffset = 0;
    image_barrier(o->texture, aspect, 1, copy, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                  VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                  VK_IMAGE_LAYOUT_GENERAL);
    image_barrier(o->other, aspect, 1, copy, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                  VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_READ_BIT,
                  VK_IMAGE_LAYOUT_GENERAL);
    vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, o->layout, 0, 1, &write);
    record_push_draw(o, false);
    if (resolve)
        record_push_resolve();
    else
        record_push_blit(o);
    record_push_draw(o, true);
    image_barrier(o->target, aspect, 1, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                  VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, copy, VK_ACCESS_2_TRANSFER_READ_BIT,
                  VK_IMAGE_LAYOUT_GENERAL);
    vkCmdCopyImageToBuffer(cmd, o->target, VK_IMAGE_LAYOUT_GENERAL, readback, 1, &region);
    if (!ok(vkEndCommandBuffer(cmd), "vkEndCommandBuffer") ||
        !ok(vkResetFences(device, 1, &fence), "vkResetFences") ||
        !ok(vkQueueSubmit(queue, 1, &submit, fence), "vkQueueSubmit") ||
        !ok(vkWaitForFences(device, 1, &fence, VK_TRUE, FENCE_TIMEOUT_NS), "vkWaitForFences"))
        return 2;

    for (i = 0; i < W * H; i++)
    {
        float got;

        memcpy(&got, readback_map + (size_t)i * 4, sizeof(got));
        if (got == o->patterns_map[i]) continue;
        if (!wrong[0] && !wrong[1])
            snprintf(first, sizeof(first), " first at (%u, %u): %.9g, not %.9g;", i % W, i / W, got,
                     o->patterns_map[i]);
        wrong[i % W >= W / 2]++;
    }
    printf("vksplit: %s: wrong pixels %u before and %u after,%s %s\n", name, wrong[0], wrong[1],
           first, wrong[0] || wrong[1] ? "FAIL" : "ok");
    return wrong[0] || wrong[1] ? 1 : 0;
}

/* Returns the worse result of push-blit and push-resolve. */
static int run_pushed_descriptors(void)
{
    struct push_objects objects;
    int blit, resolve;

    if (!create_push_objects(&objects)) return 2;
    blit = run_push(&objects, false);
    if (blit == 2) return 2;
    resolve = run_push(&objects, true);
    return resolve > blit ? resolve : blit;
}

int main(int argc, char **argv)
{
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                              .pApplicationName = "mach9 vksplit",
                              .apiVersion = VK_API_VERSION_1_3 };
    VkInstanceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                                  .pApplicationInfo = &app };
    PFN_vkGetInstanceProcAddr get_instance_proc;
    PFN_vkCreateInstance create_instance;
    int status, result, failed = 0, not_run = 0;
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
        printf("vksplit: cannot load %s: %s\n", argv[1], dlerror());
        return 2;
    }
    get_instance_proc = (PFN_vkGetInstanceProcAddr)dlsym(loader, "vkGetInstanceProcAddr");
    if (!get_instance_proc)
    {
        printf("vksplit: %s has no vkGetInstanceProcAddr\n", argv[1]);
        return 2;
    }
    create_instance = (PFN_vkCreateInstance)get_instance_proc(NULL, "vkCreateInstance");
    if (!create_instance || !ok(create_instance(&info, NULL, &instance), "vkCreateInstance"))
        return 2;
#define LOAD(name)                                                                                 \
    if (!(name = (PFN_##name)get_instance_proc(instance, #name)))                                  \
    {                                                                                              \
        printf("vksplit: the loader has no %s\n", #name);                                          \
        return 2;                                                                                  \
    }
    FUNCS(LOAD)
#undef LOAD
    if (!create_device() || !create_objects())
    {
        printf("vksplit: COULD NOT RUN, no device\n");
        return 2;
    }

    for (i = 0; i < sizeof(scenarios) / sizeof(scenarios[0]); i++)
    {
        result = run(&scenarios[i]);
        if (result == 1) failed++;
        if (result == 2)
        {
            /* A failed submit or wait leaves the device unusable. */
            not_run++;
            break;
        }
    }
    if (!not_run)
    {
        result = run_depth_sampled_split();
        if (result == 1) failed++;
        if (result == 2) not_run++;
    }
    if (!not_run)
    {
        result = run_unroll_after_geometry();
        if (result == 1) failed++;
        if (result == 2) not_run++;
    }
    if (!not_run)
    {
        result = run_pushed_descriptors();
        if (result == 1) failed++;
        if (result == 2) not_run++;
    }
    status = failed ? 1 : not_run ? 2 : 0;
    if (failed)
        printf("vksplit: FAIL, %d scenarios failed\n", failed);
    else if (not_run)
        printf("vksplit: COULD NOT RUN, a scenario could not run\n");
    else
        printf("vksplit: PASS\n");
    return status;
}
